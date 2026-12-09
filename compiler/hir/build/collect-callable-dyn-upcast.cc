// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/hir/build/collect-callable-body-internal.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::hir::detail {

HirFactCollection HirBuildContext::collectDynUpcastBody(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    zc::Maybe<const checker::signature::SemanticSignature&> signature, uint32_t ordinal,
    size_t rootSlot, bool isMethod) {
  const auto& tree = bound.tree();
  const auto& declaration = tree.node(definition.node);
  const auto word = isMethod ? ast::kMethodDeclBodyWord : ast::kFunctionDeclBodyWord;
  const ast::NodeId body(declaration.payload.words[word]);
  const auto unsupported = [&] {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  };
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) {
    return unsupported();
  }
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.empty()) return unsupported();
  const auto tail = statementItem(tree, tree.list(statements)[statements.size - 1]);
  if (tail == zc::none || tree.node(ZC_ASSERT_NONNULL(tail)).kind != ast::SyntaxKind::ReturnStmt) {
    return unsupported();
  }
  const auto returned = ZC_ASSERT_NONNULL(tail);
  const ast::NodeId result(tree.node(returned).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(result)) return unsupported();
  FunctionReturnShape shape;
  shape.body = body;
  shape.returnStatement = returned;
  shape.value = result;
  const CallableSite site{definition, shape, signature, ordinal, rootSlot, isMethod};
  return CallableBodyCollector(*this, site).collectDynBody();
}

HirFactCollection HirBuildContext::CallableBodyCollector::collectDynBody() {
  using checker::checked::CoercionSite;
  using checker::checked::DynEraseStep;
  const auto& block = tree.node(shape.body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  zc::Vector<binder::OwnerLocalBindingId> bindingIds;
  zc::Vector<PendingDynLocal> bindings;
  if (context.facts.coercions().indexOf(shape.value) != zc::none) return unsupportedBody();
  ZC_IF_SOME(failure, collectSignature(/*dynBody=*/true)) { return zc::mv(failure); }
  for (size_t index = 0; index + 1 < statements.size; ++index) {
    const auto declarator = localDeclarator(tree, tree.list(statements)[index]);
    if (declarator == zc::none) return unsupportedBody();
    const auto& declaration = tree.node(ZC_ASSERT_NONNULL(declarator));
    const ast::NodeId pattern(declaration.payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId source(declaration.payload.words[ast::kVariableDeclaratorInitWord]);
    const auto id = ownerLocalBindingForPattern(context.bound.definitions(), pattern, tree);
    const auto span = context.compactRange(tree.node(pattern).range);
    auto initializer = collectDynExpression(source, bindingIds.asPtr(), bindings.asPtr());
    if (id == zc::none || span == zc::none || initializer == zc::none) return unsupportedBody();
    auto& value = ZC_ASSERT_NONNULL(initializer);
    auto bindingType = value.type;
    zc::Maybe<HirErasureRecord> erasure;
    ZC_IF_SOME(coercion, context.facts.coercions().entryFor(source)) {
      const auto& adjustment = coercion.value;
      if (adjustment.site != CoercionSite::AnnotatedInitializer ||
          adjustment.source != bindingType || !isSingleDynEraseAdjustment(adjustment)) {
        return unsupportedBody();
      }
      const auto& step = adjustment.steps[0].variant().get<DynEraseStep>();
      bindingType = adjustment.destination;
      erasure =
          HirErasureRecord{adjustment.source, bindingType, step.impl, step.interface.interface};
    }
    bindingIds.add(ZC_ASSERT_NONNULL(id));
    bindings.add(PendingDynLocal{
        ZC_ASSERT_NONNULL(declarator),
        HirLocalBinding{HirNodeId(), hirLocalId(static_cast<uint32_t>(bindingIds.size())),
                        bindingType, zc::none, ZC_ASSERT_NONNULL(span), value.sourceSpan,
                        zc::mv(erasure)},
        zc::mv(value)});
  }
  auto returned = collectDynExpression(shape.value, bindingIds.asPtr(), bindings.asPtr());
  if (returned == zc::none || ZC_ASSERT_NONNULL(returned).type != resultType) {
    return unsupportedBody();
  }
  return publish(DynUpcastBody{zc::mv(bindings), zc::mv(ZC_ASSERT_NONNULL(returned))});
}

zc::Maybe<PendingDynExpression> HirBuildContext::CallableBodyCollector::collectDynExpression(
    ast::NodeId node, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings) {
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  const auto nodeType = context.facts.nodeTypes().entryFor(node);
  const auto spanValue = context.compactRange(syntax.range);
  if (nodeType == zc::none || spanValue == zc::none) return zc::none;
  const auto type = ZC_ASSERT_NONNULL(nodeType).value;
  const auto span = ZC_ASSERT_NONNULL(spanValue);
  if (type::semantic::containsOpenType(context.checkedTypes, type)) return zc::none;
  if (syntax.kind == ast::SyntaxKind::CastExpression) {
    const auto checked = context.facts.casts().entryFor(node);
    if (checked == zc::none) return zc::none;
    const auto& cast = ZC_ASSERT_NONNULL(checked).value;
    if (cast.kind != checker::checked::CastKind::DynUpcast || cast.target != type ||
        cast.result != type || !context.spanMatches(cast.sourceSpan, span)) {
      return zc::none;
    }
    const ast::NodeId inner(syntax.payload.words[ast::kCastExpressionExprWord]);
    auto operand = collectDynExpression(inner, bindingIds, bindings);
    if (operand == zc::none || ZC_ASSERT_NONNULL(operand).type != cast.source) return zc::none;
    zc::Vector<PendingDynExpression> operands;
    operands.add(zc::mv(ZC_ASSERT_NONNULL(operand)));
    return PendingDynExpression{
        node, type, span, HirDynUpcastExpression{HirNodeId(), HirNodeId(), cast.source, type, span},
        zc::mv(operands)};
  }
  if (syntax.kind == ast::SyntaxKind::CallExpression) {
    return collectDynBodyCall(node, type, span, bindingIds, bindings);
  }
  if (syntax.kind == ast::SyntaxKind::StructLiteralExpr) {
    return collectDynBodyAggregate(node, type, span);
  }
  ZC_IF_SOME(literal, context.facts.literals().entryFor(node)) {
    if (literal.value.type != type || !context.spanMatches(literal.value.sourceSpan, span)) {
      return zc::none;
    }
    return PendingDynExpression{
        node, type, span,
        HirScalarLiteralExpression{HirNodeId(), type, literal.value.literal.clone(),
                                   HirValueCategory::Value, span}};
  }
  if (syntax.kind != ast::SyntaxKind::IdentExpr) return zc::none;
  ZC_IF_SOME(id, resolvedOwnerLocal(context.bound.bindings(), node)) {
    for (size_t index = 0; index < bindingIds.size(); ++index) {
      const auto& local = bindings[index].binding;
      if (bindingIds[index] == id && local.type == type) {
        return PendingDynExpression{node, type, span,
                                    HirLocalReferenceExpression{HirNodeId(), local.local, type,
                                                                HirValueCategory::Place, span}};
      }
    }
    return zc::none;
  }
  ZC_IF_SOME(id, resolvedCallableParameter(context.bound.bindings(), node)) {
    ZC_IF_SOME(authority, context.registries.callableParameter(id)) {
      for (const auto& parameter : parameters) {
        if (parameter.key == authority.key() && parameter.type == type) {
          return PendingDynExpression{
              node, type, span,
              HirParameterReferenceExpression{HirNodeId(), parameter.key.clone(), type,
                                              HirValueCategory::Place, span}};
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<PendingDynExpression> HirBuildContext::CallableBodyCollector::collectDynBodyAggregate(
    ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span) const {
  const auto checked = context.facts.aggregates().entryFor(node);
  if (checked == zc::none) return zc::none;
  const auto& aggregate = ZC_ASSERT_NONNULL(checked).value;
  const auto& kind = aggregate.kind.variant();
  if (!kind.is<checker::checked::NominalAggregate>() || aggregate.resultType != type ||
      !context.spanMatches(aggregate.sourceSpan, span)) {
    return zc::none;
  }
  zc::Vector<HirNominalAggregateElement> elements;
  for (const auto& field : aggregate.elements) {
    const auto literal = context.facts.literals().entryFor(field.sourceNode);
    if (field.field == zc::none || literal == zc::none || field.adjustment != zc::none ||
        field.sourceType != field.destinationType ||
        ZC_ASSERT_NONNULL(literal).value.type != field.sourceType) {
      return zc::none;
    }
    const auto& value = ZC_ASSERT_NONNULL(literal).value;
    elements.add(HirNominalAggregateElement{ZC_ASSERT_NONNULL(field.field), field.sourceType,
                                            value.literal.clone(),
                                            context.compactSpan(value.sourceSpan)});
  }
  return PendingDynExpression{
      node, type, span,
      HirNominalAggregateExpression{HirNodeId(),
                                    kind.get<checker::checked::NominalAggregate>().definition, type,
                                    zc::mv(elements), HirValueCategory::Value, span}};
}

zc::Maybe<PendingDynExpression> HirBuildContext::CallableBodyCollector::collectDynBodyCall(
    ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings) {
  using namespace checker::checked;
  using namespace checker::dispatch;
  const auto checked = context.facts.calls().entryFor(node);
  const auto key = context.checkedNodeKey(tree, node);
  if (checked == zc::none || key == zc::none) return zc::none;
  const auto slot = context.findDispatchFact(ZC_ASSERT_NONNULL(key));
  if (slot == zc::none) return zc::none;
  const auto& dispatch = context.dispatchRows[ZC_ASSERT_NONNULL(slot)];
  const auto& fact = dispatch.fact;
  const auto& call = ZC_ASSERT_NONNULL(checked).value;
  const auto& invocation = call.invocation;
  const auto& selected = invocation.selected.variant();
  const auto& target = fact.target.variant();
  if (dispatch.owner != definition.definition || invocation.resultType != type ||
      invocation.successType != type || invocation.raises != zc::none ||
      invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
      fact.resultType != type || fact.successType != type || fact.raises != zc::none ||
      fact.substitutions != zc::none || fact.witnesses != zc::none ||
      !fact.resultTransform.variant().is<IdentityResultTransform>() ||
      !context.spanMatches(call.sourceSpan, span) || !context.spanMatches(fact.sourceSpan, span)) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const ast::NodeId callee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList argumentNodes{syntax.payload.words[ast::kCallExpressionArgsFirstWord],
                                    syntax.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || !tree.contains(argumentNodes) ||
      argumentNodes.size != invocation.arguments.size() ||
      argumentNodes.size != fact.arguments.size()) {
    return zc::none;
  }
  zc::Vector<PendingDynExpression> operands;
  if (selected.is<DynMethodCallable>()) {
    const auto& receiver = invocation.receiver;
    if (receiver == zc::none || !target.is<DynMethodTarget>()) return zc::none;
    const auto receiverNode = ZC_ASSERT_NONNULL(receiver).sourceNode;
    auto value = collectDynExpression(receiverNode, bindingIds, bindings);
    if (value == zc::none ||
        ZC_ASSERT_NONNULL(value).type != ZC_ASSERT_NONNULL(receiver).sourceType ||
        !isExistentialSemanticType(context.checkedTypes, ZC_ASSERT_NONNULL(value).type)) {
      return zc::none;
    }
    operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
  }
  zc::Vector<HirDirectCallArgument> arguments;
  for (size_t index = 0; index < argumentNodes.size; ++index) {
    const auto argumentNode = tree.list(argumentNodes)[index];
    const auto& argument = invocation.arguments[index];
    const auto& plan = fact.arguments[index];
    const auto argumentKey = context.checkedNodeKey(tree, argumentNode);
    auto value = collectDynExpression(argumentNode, bindingIds, bindings);
    if (value == zc::none || argumentKey == zc::none || argument.sourceNode != argumentNode ||
        argument.sourceType != ZC_ASSERT_NONNULL(value).type ||
        argument.sourceType != argument.parameterType || argument.adjustment != zc::none ||
        plan.sourceType != argument.sourceType || plan.parameterType != argument.parameterType ||
        plan.adjustment != zc::none ||
        !context.sameNodeKey(plan.sourceNode, ZC_ASSERT_NONNULL(argumentKey))) {
      return zc::none;
    }
    arguments.add(HirDirectCallArgument{argument.parameterType, zc::none, zc::none, zc::none,
                                        zc::none, zc::none, ZC_ASSERT_NONNULL(value).sourceSpan});
    operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
  }
  if (selected.is<DirectCallable>() && target.is<DirectTarget>()) {
    const auto definition = selected.get<DirectCallable>().callee;
    if (target.get<DirectTarget>().callee != definition ||
        context.bound.definitions().indexOf(definition) == zc::none ||
        invocation.receiver != zc::none || fact.receiver != zc::none) {
      return zc::none;
    }
    return PendingDynExpression{
        node, type, span,
        HirDirectCallExpression{HirNodeId(), definition, invocation.calleeType, type,
                                zc::mv(arguments), zc::none, zc::none, span},
        zc::mv(operands)};
  }
  if (!selected.is<DynMethodCallable>() || !target.is<DynMethodTarget>() ||
      invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
      invocation.receiverAdjustment == zc::none || fact.receiver == zc::none) {
    return zc::none;
  }
  const auto& method = selected.get<DynMethodCallable>();
  const auto& receiver = ZC_ASSERT_NONNULL(invocation.receiver);
  const auto mode = ZC_ASSERT_NONNULL(invocation.receiverMode);
  const auto& adjustment = ZC_ASSERT_NONNULL(invocation.receiverAdjustment);
  const auto& plan = ZC_ASSERT_NONNULL(fact.receiver);
  const auto receiverKey = context.checkedNodeKey(tree, receiver.sourceNode);
  const auto step = mode == ReceiverMode::Shared ? ReceiverAdjustmentStep::BorrowShared
                                                 : ReceiverAdjustmentStep::BorrowMutable;
  if (target.get<DynMethodTarget>().method != method.method ||
      target.get<DynMethodTarget>().interface != method.interface ||
      (mode != ReceiverMode::Shared && mode != ReceiverMode::Mutable) ||
      receiver.adjustment != zc::none || plan.passing != mode ||
      adjustment.source != receiver.sourceType ||
      adjustment.destination != receiver.parameterType || adjustment.steps.size() != 1 ||
      adjustment.steps[0] != step || plan.value.sourceType != receiver.sourceType ||
      plan.value.parameterType != receiver.parameterType || receiverKey == zc::none ||
      !context.sameNodeKey(plan.value.sourceNode, ZC_ASSERT_NONNULL(receiverKey))) {
    return zc::none;
  }
  zc::Vector<ReceiverAdjustmentStep> steps;
  steps.add(step);
  return PendingDynExpression{
      node, type, span,
      HirReceiverCallExpression{HirNodeId(), HirNodeId(), method.method, invocation.calleeType,
                                receiver.sourceType, receiver.parameterType, mode, zc::mv(steps),
                                type, zc::mv(arguments), span, method.interface},
      zc::mv(operands)};
}

HirNodeId HirFnCtx::lowerDynExpression(PendingDynExpression& expression) {
  const HirNodeId node = allocNode(expression.anchor);
  const auto leaf = [&](auto& record) {
    record.node = node;
    add(zc::mv(record));
  };
  const auto lowerArguments = [&](auto& call, size_t offset) {
    for (auto& argument : call.arguments) {
      argument.expression = lowerDynExpression(expression.operands[offset++]);
    }
    leaf(call);
  };
  ZC_SWITCH_ONEOF(expression.payload) {
    ZC_CASE_ONEOF(value, HirScalarLiteralExpression) { leaf(value); }
    ZC_CASE_ONEOF(value, HirLocalReferenceExpression) { leaf(value); }
    ZC_CASE_ONEOF(value, HirParameterReferenceExpression) { leaf(value); }
    ZC_CASE_ONEOF(value, HirNominalAggregateExpression) { leaf(value); }
    ZC_CASE_ONEOF(value, HirDynUpcastExpression) {
      value.operand = lowerDynExpression(expression.operands[0]);
      leaf(value);
    }
    ZC_CASE_ONEOF(call, HirDirectCallExpression) { lowerArguments(call, 0); }
    ZC_CASE_ONEOF(call, HirReceiverCallExpression) {
      call.receiver = lowerDynExpression(expression.operands[0]);
      lowerArguments(call, 1);
    }
  }
  return node;
}

}  // namespace zomlang::compiler::hir::detail
