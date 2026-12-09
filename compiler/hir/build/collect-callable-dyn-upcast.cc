// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/hir/build/collect-callable-body-internal.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::hir::detail {
namespace {

using checker::checked::CoercionAdjustment;
using checker::checked::CoercionSite;
using checker::checked::DynEraseStep;

HirErasureRecord eraseRecord(const CoercionAdjustment& adjustment) {
  const auto& step = adjustment.steps[0].variant().get<DynEraseStep>();
  return HirErasureRecord{adjustment.source, adjustment.destination, step.impl,
                          step.interface.interface};
}

}  // namespace

bool HirBuildContext::CallableBodyCollector::matchesErasure(
    const CoercionAdjustment& adjustment, CoercionSite site,
    const PendingDynExpression& expression) const {
  return adjustment.site == site && adjustment.source == expression.type &&
         isSingleDynEraseAdjustment(adjustment) &&
         context.spanMatches(adjustment.sourceSpan, expression.sourceSpan);
}

zc::Maybe<FunctionReturnShape> HirBuildContext::dynCarrierReturnShape(ast::NodeId declarationNode,
                                                                      bool isMethod) const {
  const auto& tree = bound.tree();
  if (!tree.contains(declarationNode)) return zc::none;
  const auto& declaration = tree.node(declarationNode);
  if (declaration.kind !=
      (isMethod ? ast::SyntaxKind::MethodDecl : ast::SyntaxKind::FunctionDecl)) {
    return zc::none;
  }
  const auto word = isMethod ? ast::kMethodDeclBodyWord : ast::kFunctionDeclBodyWord;
  const ast::NodeId body(declaration.payload.words[word]);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) {
    return zc::none;
  }
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.empty()) return zc::none;
  const auto tail = statementItem(tree, tree.list(statements)[statements.size - 1]);
  if (tail == zc::none || tree.node(ZC_ASSERT_NONNULL(tail)).kind != ast::SyntaxKind::ReturnStmt) {
    return zc::none;
  }
  const auto returned = ZC_ASSERT_NONNULL(tail);
  const ast::NodeId result(tree.node(returned).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(result)) return zc::none;
  FunctionReturnShape shape;
  shape.body = body;
  shape.returnStatement = returned;
  shape.value = result;
  return shape;
}

HirFactCollection HirBuildContext::collectDynCarrierBody(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    zc::Maybe<const checker::signature::SemanticSignature&> signature, uint32_t ordinal,
    size_t rootSlot, bool isMethod) {
  auto shape = dynCarrierReturnShape(definition.node, isMethod);
  if (shape == zc::none) {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  }
  const CallableSite site{definition, ZC_ASSERT_NONNULL(shape), signature, ordinal, rootSlot,
                          isMethod};
  return CallableBodyCollector(*this, site).collectDynBody();
}

HirFactCollection HirBuildContext::CallableBodyCollector::collectDynBody() {
  const auto& block = tree.node(shape.body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  zc::Vector<binder::OwnerLocalBindingId> bindingIds;
  zc::Vector<PendingDynLocal> bindings;
  zc::Vector<PendingDynStatement> prefix;
  ZC_IF_SOME(failure, collectSignature(/*dynBody=*/true)) { return zc::mv(failure); }
  for (size_t index = 0; index + 1 < statements.size; ++index) {
    const auto statement = tree.list(statements)[index];
    const auto item = statementItem(tree, statement);
    if (item == zc::none) return unsupportedBody();
    const auto sourceStatement = ZC_ASSERT_NONNULL(item);
    const auto& syntax = tree.node(sourceStatement);
    if (syntax.kind == ast::SyntaxKind::IfStmt) {
      auto write =
          collectDynConditionalWrite(sourceStatement, bindingIds.asPtr(), bindings.asPtr());
      if (write == zc::none) return unsupportedBody();
      prefix.add(PendingDynStatement(zc::mv(ZC_ASSERT_NONNULL(write))));
      continue;
    }
    if (syntax.kind == ast::SyntaxKind::ExpressionStatement) {
      const ast::NodeId expression(syntax.payload.words[ast::kExpressionStatementExpressionWord]);
      if (!tree.contains(expression)) return unsupportedBody();
      if (tree.node(expression).kind == ast::SyntaxKind::AssignmentExpr) {
        auto write = collectDynWrite(sourceStatement, bindingIds.asPtr(), bindings.asPtr());
        if (write == zc::none) return unsupportedBody();
        prefix.add(PendingDynStatement(zc::mv(ZC_ASSERT_NONNULL(write))));
        continue;
      }
      if (tree.node(expression).kind != ast::SyntaxKind::CallExpression) return unsupportedBody();
      auto call = collectDynExpression(expression, bindingIds.asPtr(), bindings.asPtr());
      if (call == zc::none) return unsupportedBody();
      prefix.add(PendingDynStatement(zc::mv(ZC_ASSERT_NONNULL(call))));
      continue;
    }
    const auto declarator = localDeclarator(tree, statement);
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
      if (!matchesErasure(adjustment, CoercionSite::AnnotatedInitializer, value)) {
        return unsupportedBody();
      }
      bindingType = adjustment.destination;
      erasure = eraseRecord(adjustment);
    }
    const bool isMutable =
        static_cast<ast::BindingDeclarationKind>(syntax.payload.words[ast::kLetStmtKindWord]) ==
        ast::BindingDeclarationKind::Mut;
    prefix.add(PendingDynStatement(bindings.size()));
    bindingIds.add(ZC_ASSERT_NONNULL(id));
    bindings.add(PendingDynLocal{
        ZC_ASSERT_NONNULL(declarator),
        HirLocalBinding{HirNodeId(), hirLocalId(static_cast<uint32_t>(bindingIds.size())),
                        bindingType, zc::none, ZC_ASSERT_NONNULL(span), value.sourceSpan,
                        zc::mv(erasure)},
        zc::mv(value), isMutable});
  }
  auto returned = collectDynExpression(shape.value, bindingIds.asPtr(), bindings.asPtr());
  if (returned == zc::none) return unsupportedBody();
  auto& result = ZC_ASSERT_NONNULL(returned);
  zc::Maybe<HirErasureRecord> erasure;
  ZC_IF_SOME(coercion, context.facts.coercions().entryFor(shape.value)) {
    const auto& adjustment = coercion.value;
    if (!matchesErasure(adjustment, CoercionSite::Return, result) ||
        adjustment.destination != resultType ||
        (!result.payload.is<HirLocalReferenceExpression>() &&
         !result.payload.is<HirParameterReferenceExpression>())) {
      return unsupportedBody();
    }
    erasure = eraseRecord(adjustment);
  } else if (result.type != resultType) {
    return unsupportedBody();
  }
  return publish(DynCarrierBody{zc::mv(bindings), zc::mv(prefix), zc::mv(result), zc::mv(erasure)});
}

zc::Maybe<PendingDynWrite> HirBuildContext::CallableBodyCollector::collectDynWrite(
    ast::NodeId statement, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings) {
  if (!tree.contains(statement) ||
      tree.node(statement).kind != ast::SyntaxKind::ExpressionStatement)
    return zc::none;
  const auto& syntax = tree.node(statement);
  const ast::NodeId assignment(syntax.payload.words[ast::kExpressionStatementExpressionWord]);
  if (!tree.contains(assignment)) return zc::none;
  const auto& write = tree.node(assignment);
  if (write.kind != ast::SyntaxKind::AssignmentExpr ||
      static_cast<ast::AssignmentOperatorKind>(write.payload.words[ast::kAssignmentExprOpWord]) !=
          ast::AssignmentOperatorKind::Assign) {
    return zc::none;
  }
  const ast::NodeId target(write.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId source(write.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::IdentExpr)
    return zc::none;
  const auto id = resolvedOwnerLocal(context.bound.bindings(), target);
  const auto targetType = context.facts.nodeTypes().entryFor(target);
  const auto writeType = context.facts.nodeTypes().entryFor(assignment);
  const auto span = context.compactRange(syntax.range);
  if (id == zc::none || targetType == zc::none || writeType == zc::none || span == zc::none) {
    return zc::none;
  }
  const auto destination = ZC_ASSERT_NONNULL(targetType).value;
  if (ZC_ASSERT_NONNULL(writeType).value != destination ||
      !context.supportsNativeDynType(destination)) {
    return zc::none;
  }
  for (size_t index = 0; index < bindingIds.size(); ++index) {
    if (bindingIds[index] != ZC_ASSERT_NONNULL(id)) continue;
    const auto& local = bindings[index];
    if (!local.mutableBinding || local.binding.type != destination) return zc::none;
    auto collected = collectDynExpression(source, bindingIds, bindings);
    if (collected == zc::none) return zc::none;
    auto& value = ZC_ASSERT_NONNULL(collected);
    zc::Maybe<HirErasureRecord> erasure;
    ZC_IF_SOME(coercion, context.facts.coercions().entryFor(source)) {
      const auto& adjustment = coercion.value;
      if (!matchesErasure(adjustment, CoercionSite::AssignmentRhs, value) ||
          adjustment.destination != destination) {
        return zc::none;
      }
      erasure = eraseRecord(adjustment);
    } else if (value.type != destination) {
      return zc::none;
    }
    return PendingDynWrite{statement,
                           HirLocalWriteStatement{HirNodeId(),
                                                  local.binding.local,
                                                  zc::none,
                                                  destination,
                                                  HirNodeId(),
                                                  HirLocalWriteKind::Overwrite,
                                                  ZC_ASSERT_NONNULL(span),
                                                  value.sourceSpan,
                                                  {},
                                                  zc::mv(erasure)},
                           zc::mv(value)};
  }
  return zc::none;
}

zc::Maybe<PendingDynConditionalWrite>
HirBuildContext::CallableBodyCollector::collectDynConditionalWrite(
    ast::NodeId statement, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings) {
  const auto& syntax = tree.node(statement);
  const ast::NodeId conditionNode(syntax.payload.words[ast::kIfStmtCondWord]);
  const ast::NodeId thenNode(syntax.payload.words[ast::kIfStmtThenStmtWord]);
  const ast::NodeId elseNode(syntax.payload.words[ast::kIfStmtElseStmtWord]);
  auto condition = collectDynExpression(conditionNode, bindingIds, bindings);
  const auto span = context.compactRange(syntax.range);
  if (condition == zc::none || span == zc::none ||
      !isBoolSemanticType(context.checkedTypes, ZC_ASSERT_NONNULL(condition).type)) {
    return zc::none;
  }
  const auto collectArm = [&](ast::NodeId arm) -> zc::Maybe<PendingDynWrite> {
    if (!tree.contains(arm) || tree.node(arm).kind != ast::SyntaxKind::BlockStmt) return zc::none;
    const auto& block = tree.node(arm);
    const ast::NodeList list{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                             block.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(list) || list.size != 1) return zc::none;
    ZC_IF_SOME(item, statementItem(tree, tree.list(list)[0])) {
      return collectDynWrite(item, bindingIds, bindings);
    }
    return zc::none;
  };
  auto thenWrite = collectArm(thenNode);
  if (thenWrite == zc::none) return zc::none;
  zc::Maybe<PendingDynWrite> elseWrite;
  if (elseNode) {
    elseWrite = collectArm(elseNode);
    if (elseWrite == zc::none ||
        ZC_ASSERT_NONNULL(elseWrite).write.local != ZC_ASSERT_NONNULL(thenWrite).write.local) {
      return zc::none;
    }
  }
  return PendingDynConditionalWrite{statement, ZC_ASSERT_NONNULL(span),
                                    zc::mv(ZC_ASSERT_NONNULL(condition)),
                                    zc::mv(ZC_ASSERT_NONNULL(thenWrite)), zc::mv(elseWrite)};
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
  const auto step = ReceiverAdjustmentStep::BorrowShared;
  // Mutable receiver calls need an activation plan for the erased carrier.
  if (target.get<DynMethodTarget>().method != method.method ||
      target.get<DynMethodTarget>().interface != method.interface || mode != ReceiverMode::Shared ||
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
