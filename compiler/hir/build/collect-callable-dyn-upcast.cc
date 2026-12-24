// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/tuple-projection.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::hir::detail {
namespace {

using checker::checked::CoercionAdjustment;
using checker::checked::CoercionSite;
using checker::checked::DynEraseStep;

HirErasureRecord eraseRecord(const CoercionAdjustment& adjustment) {
  const auto& step = adjustment.steps[0].variant().get<DynEraseStep>();
  return HirErasureRecord{adjustment.source, adjustment.destination, step.impl,
                          step.interface.interface, adjustment.site};
}

zc::Maybe<ast::NodeId> statementItem(const ast::Tree& tree, ast::NodeId statement) {
  if (!tree.contains(statement)) return zc::none;
  if (tree.node(statement).kind != ast::SyntaxKind::StatementListItem) return statement;
  const ast::NodeId item(tree.node(statement).payload.words[ast::kStatementListItemItemWord]);
  return tree.contains(item) ? zc::Maybe<ast::NodeId>(item) : zc::none;
}

zc::Maybe<ast::NodeId> localDeclarator(const ast::Tree& tree, ast::NodeId statement) {
  if (tree.node(statement).kind != ast::SyntaxKind::LetStmt) return zc::none;
  const ast::NodeId list(tree.node(statement).payload.words[ast::kLetStmtDeclarationsWord]);
  if (!tree.contains(list) || tree.node(list).kind != ast::SyntaxKind::VariableDeclaratorList) {
    return zc::none;
  }
  const auto& declarationList = tree.node(list);
  const ast::NodeList declarators{
      declarationList.payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
      declarationList.payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
  if (!tree.contains(declarators) || declarators.size != 1) return zc::none;
  const auto declarator = tree.list(declarators)[0];
  if (!tree.contains(declarator) ||
      tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
    return zc::none;
  }
  return declarator;
}

ast::NodeList statementList(const ast::Node& block) {
  return {block.payload.words[ast::kBlockStmtStmtsFirstWord],
          block.payload.words[ast::kBlockStmtStmtsSizeWord]};
}

bool containsNode(zc::ArrayPtr<const ast::NodeId> nodes, ast::NodeId target) {
  for (const auto node : nodes) {
    if (node == target) return true;
  }
  return false;
}

bool isErasureLeaf(const PendingDynExpression& value) {
  return value.payload.is<HirLocalReferenceExpression>() ||
         value.payload.is<HirParameterReferenceExpression>() ||
         value.payload.is<HirScalarLiteralExpression>() ||
         value.payload.is<HirNominalAggregateExpression>() ||
         value.payload.is<HirEnumConstructionExpression>();
}

}  // namespace

struct HirBuildContext::DynBodyCollector final {
  HirBuildContext& context;
  const binder::MaterializedDefinitionInventoryEntry& definition;
  const ast::Tree& tree;
  PendingFunctionDeclaration function;
  zc::Maybe<ir::CompactSpan> unsupportedSpan = zc::none;
  bool hasUpcast = false;
  bool hasErasedArgument = false;

  HirBuildResult unsupportedBody() const {
    return rejectHirCapability<HirModuleCandidate>(
        definition.definition, context.registries, ir::IrFailureKind::UnsupportedSourceConstruct,
        unsupportedSpan == zc::none
            ? definition.source.clone()
            : context.sourceFiles.expand(ZC_ASSERT_NONNULL(unsupportedSpan)));
  }
  bool matchesErasure(const CoercionAdjustment& adjustment, CoercionSite site,
                      const PendingDynExpression& expression) const;
  HirFactCollection collectDynBody();
  zc::Maybe<PendingDynWrite> collectDynWrite(
      ast::NodeId statement, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynConditionalWrite> collectDynConditionalWrite(
      ast::NodeId statement, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynExpression> collectDynExpression(
      ast::NodeId node, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings, bool discarded = false);
  zc::Maybe<PendingDynExpression> collectDynBodyAggregate(
      ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
      zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynExpression> collectDynBodyEnum(
      ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
      zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynExpression> collectDynBodyCall(
      ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
      zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings, bool discarded);
};

bool HirBuildContext::DynBodyCollector::matchesErasure(
    const CoercionAdjustment& adjustment, CoercionSite site,
    const PendingDynExpression& expression) const {
  return adjustment.site == site && adjustment.source == expression.type &&
         isSingleDynEraseAdjustment(adjustment) &&
         context.spanMatches(adjustment.sourceSpan, expression.sourceSpan);
}

ast::NodeId HirBuildContext::dynCarrierReturnValue(ast::NodeId body) const {
  const auto& tree = bound.tree();
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return {};
  const auto statements = statementList(tree.node(body));
  if (!tree.contains(statements) || statements.empty()) return {};
  const auto tail = statementItem(tree, tree.list(statements)[statements.size - 1]);
  if (tail == zc::none || tree.node(ZC_ASSERT_NONNULL(tail)).kind != ast::SyntaxKind::ReturnStmt) {
    return {};
  }
  return ast::NodeId(tree.node(ZC_ASSERT_NONNULL(tail)).payload.words[ast::kReturnStmtValueWord]);
}

HirFactCollection HirBuildContext::collectDynCarrierBody(const CallableSite& site) {
  auto header = collectCallableHeader(site);
  if (header.is<HirBuildResult>()) return zc::mv(header).get<HirBuildResult>();
  return DynBodyCollector{*this, site.definition, bound.tree(),
                          zc::mv(header).get<PendingFunctionDeclaration>()}
      .collectDynBody();
}

HirFactCollection HirBuildContext::DynBodyCollector::collectDynBody() {
  const auto& block = tree.node(function.bodyNode);
  if (block.kind != ast::SyntaxKind::BlockStmt) return unsupportedBody();
  const auto statements = statementList(block);
  if (!tree.contains(statements)) return unsupportedBody();
  zc::Vector<binder::OwnerLocalBindingId> bindingIds;
  zc::Vector<PendingDynLocal> bindings;
  zc::Vector<PendingDynStatement> prefix;
  for (size_t index = 0; index < statements.size; ++index) {
    const auto statement = tree.list(statements)[index];
    const auto item = statementItem(tree, statement);
    if (item == zc::none) return unsupportedBody();
    const auto sourceStatement = ZC_ASSERT_NONNULL(item);
    const auto& syntax = tree.node(sourceStatement);
    if (syntax.kind == ast::SyntaxKind::ReturnStmt) {
      if (index + 1 != statements.size) return unsupportedBody();
      const auto span = context.compactRange(syntax.range);
      if (span == zc::none) return unsupportedBody();
      function.returnNode = sourceStatement;
      function.returnSpan = ZC_ASSERT_NONNULL(span);
      function.returnValueNode = ast::NodeId(syntax.payload.words[ast::kReturnStmtValueWord]);
      break;
    }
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
      auto value = collectDynExpression(expression, bindingIds.asPtr(), bindings.asPtr(),
                                        /*discarded=*/true);
      if (value == zc::none) return unsupportedBody();
      auto& discarded = ZC_ASSERT_NONNULL(value);
      discarded.discard = primitiveKindOf(context.checkedTypes, discarded.type) !=
                          type::semantic::PrimitiveKind::Unit;
      prefix.add(PendingDynStatement(zc::mv(discarded)));
      continue;
    }
    const auto declarator = localDeclarator(tree, sourceStatement);
    if (declarator == zc::none) return unsupportedBody();
    const auto& declaration = tree.node(ZC_ASSERT_NONNULL(declarator));
    const ast::NodeId pattern(declaration.payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId source(declaration.payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern) {
      return unsupportedBody();
    }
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
      if (!isErasureLeaf(value)) return unsupportedBody();
      if (containsNode(context.deadEraseInitializers.asPtr(), source)) {
        if (context.isExtendedDynType(adjustment.destination)) {
          zc::Maybe<const PendingDynExpression&> concrete = value;
          while (ZC_ASSERT_NONNULL(concrete).payload.is<HirLocalReferenceExpression>()) {
            const auto local =
                ZC_ASSERT_NONNULL(concrete).payload.get<HirLocalReferenceExpression>().local;
            const auto& binding = bindings[local.ordinal() - 1];
            if (binding.binding.erasure != zc::none) return unsupportedBody();
            concrete = binding.initializer;
          }
          if (!isErasureLeaf(ZC_ASSERT_NONNULL(concrete))) return unsupportedBody();
        }
        continue;
      }
      if (!containsNode(context.devirtualizedEraseInitializers.asPtr(), source)) {
        bindingType = adjustment.destination;
        erasure = eraseRecord(adjustment);
      }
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
  zc::Maybe<PendingDynExpression> returned;
  zc::Maybe<HirErasureRecord> erasure;
  const auto returnValue = function.returnValueNode;
  if (returnValue) {
    returned = collectDynExpression(returnValue, bindingIds.asPtr(), bindings.asPtr());
    if (returned == zc::none) return unsupportedBody();
    const auto& result = ZC_ASSERT_NONNULL(returned);
    ZC_IF_SOME(coercion, context.facts.coercions().entryFor(returnValue)) {
      const auto& adjustment = coercion.value;
      if (!matchesErasure(adjustment, CoercionSite::Return, result) ||
          adjustment.destination != function.resultType ||
          (hasUpcast && result.payload.is<HirNominalAggregateExpression>())) {
        return unsupportedBody();
      }
      erasure = eraseRecord(adjustment);
    } else if (result.type != function.resultType) {
      return unsupportedBody();
    }
  } else if (primitiveKindOf(context.checkedTypes, function.resultType) !=
             type::semantic::PrimitiveKind::Unit) {
    return unsupportedBody();
  }
  if (hasUpcast && hasErasedArgument) return unsupportedBody();
  function.shape =
      DynCarrierBody{zc::mv(bindings), zc::mv(prefix), zc::mv(returned), zc::mv(erasure)};
  context.pendingFunctions.add(zc::mv(function));
  return CollectedHirFacts{};
}

zc::Maybe<PendingDynWrite> HirBuildContext::DynBodyCollector::collectDynWrite(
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

zc::Maybe<PendingDynConditionalWrite> HirBuildContext::DynBodyCollector::collectDynConditionalWrite(
    ast::NodeId statement, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings) {
  const auto& syntax = tree.node(statement);
  const ast::NodeId conditionNode(syntax.payload.words[ast::kIfStmtCondWord]);
  const ast::NodeId thenNode(syntax.payload.words[ast::kIfStmtThenStmtWord]);
  const ast::NodeId elseNode(syntax.payload.words[ast::kIfStmtElseStmtWord]);
  if (!tree.contains(conditionNode)) return zc::none;
  if (tree.node(conditionNode).kind == ast::SyntaxKind::BinaryExpr) return zc::none;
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

zc::Maybe<PendingDynExpression> HirBuildContext::DynBodyCollector::collectDynExpression(
    ast::NodeId node, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings, bool discarded) {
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
    hasUpcast = true;
    return PendingDynExpression{
        node, type, span, HirDynUpcastExpression{HirNodeId(), HirNodeId(), cast.source, type, span},
        zc::mv(operands)};
  }
  if ((syntax.kind == ast::SyntaxKind::TupleLiteral ||
       syntax.kind == ast::SyntaxKind::ArrayLiteral) &&
      context.facts.aggregates().entryFor(node) != zc::none) {
    const auto checked = context.facts.aggregates().entryFor(node);
    const auto& aggregate = ZC_ASSERT_NONNULL(checked).value;
    if (aggregate.resultType != type) return zc::none;
    if (syntax.kind == ast::SyntaxKind::TupleLiteral) {
      const auto& kind = aggregate.kind.variant();
      const auto tuple = hirType<type::semantic::TupleTypeData>(context.checkedTypes, type);
      if (!kind.is<checker::checked::TupleAggregate>() || tuple == zc::none ||
          ZC_ASSERT_NONNULL(tuple).elements.size() != aggregate.elements.size()) {
        return zc::none;
      }
      const auto& expected = ZC_ASSERT_NONNULL(tuple).elements;
      zc::Vector<PendingDynExpression> operands;
      for (size_t index = 0; index < aggregate.elements.size(); ++index) {
        const auto& element = aggregate.elements[index];
        if (element.index != index || element.field != zc::none || element.adjustment != zc::none ||
            element.sourceType != expected[index] || element.destinationType != expected[index]) {
          return zc::none;
        }
        auto value = collectDynExpression(element.sourceNode, bindingIds, bindings);
        if (value == zc::none || ZC_ASSERT_NONNULL(value).type != expected[index]) {
          return zc::none;
        }
        operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
      }
      return PendingDynExpression{node, type, span,
                                  HirTupleAggregateExpression{HirNodeId(), type, {}, span},
                                  zc::mv(operands)};
    }
    const auto& kind = aggregate.kind.variant();
    const auto array = hirType<type::semantic::FixedArrayTypeData>(context.checkedTypes, type);
    if (!kind.is<checker::checked::ArrayAggregate>() || array == zc::none ||
        ZC_ASSERT_NONNULL(array).length != aggregate.elements.size()) {
      return zc::none;
    }
    const auto elementType = ZC_ASSERT_NONNULL(array).element;
    zc::Vector<PendingDynExpression> operands;
    for (size_t index = 0; index < aggregate.elements.size(); ++index) {
      const auto& element = aggregate.elements[index];
      if (element.index != index || element.field != zc::none || element.adjustment != zc::none ||
          element.sourceType != elementType || element.destinationType != elementType) {
        return zc::none;
      }
      auto value = collectDynExpression(element.sourceNode, bindingIds, bindings);
      if (value == zc::none || ZC_ASSERT_NONNULL(value).type != elementType) { return zc::none; }
      operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
    }
    return PendingDynExpression{node, type, span,
                                HirArrayAggregateExpression{HirNodeId(), type, {}, span},
                                zc::mv(operands)};
  }
  if (syntax.kind == ast::SyntaxKind::IndexExpression && ast::tupleProjectionIndex(tree, node)) {
    const auto place = context.facts.places().entryFor(node);
    const ast::NodeId receiver(syntax.payload.words[ast::kIndexExpressionObjectWord]);
    const auto receiverType = context.facts.nodeTypes().entryFor(receiver);
    if (place == zc::none || receiverType == zc::none) return zc::none;
    const auto tuple = hirType<type::semantic::TupleTypeData>(
        context.checkedTypes, ZC_ASSERT_NONNULL(receiverType).value);
    const auto& fact = ZC_ASSERT_NONNULL(place).value;
    if (tuple == zc::none || fact.type != type || fact.projections.empty()) return zc::none;
    const auto& projection = fact.projections.back().variant();
    if (!projection.is<checker::checked::TupleIndexProjection>()) return zc::none;
    const auto index = projection.get<checker::checked::TupleIndexProjection>().index;
    const auto& elements = ZC_ASSERT_NONNULL(tuple).elements;
    if (index >= elements.size() || elements[index] != type) return zc::none;
    auto object = collectDynExpression(receiver, bindingIds, bindings);
    if (object == zc::none ||
        ZC_ASSERT_NONNULL(object).type != ZC_ASSERT_NONNULL(receiverType).value) {
      return zc::none;
    }
    zc::Vector<PendingDynExpression> operands;
    operands.add(zc::mv(ZC_ASSERT_NONNULL(object)));
    return PendingDynExpression{
        node, type, span,
        HirTupleProjectionExpression{HirNodeId(), HirNodeId(), index,
                                     ZC_ASSERT_NONNULL(receiverType).value, type, span},
        zc::mv(operands)};
  }
  if (syntax.kind == ast::SyntaxKind::IndexExpression) {
    const auto checked = context.facts.indexes().entryFor(node);
    if (checked == zc::none) return zc::none;
    const auto& fact = ZC_ASSERT_NONNULL(checked).value;
    const ast::NodeId object(syntax.payload.words[ast::kIndexExpressionObjectWord]);
    const ast::NodeId subscript(syntax.payload.words[ast::kIndexExpressionIndexWord]);
    const auto objectType = context.facts.nodeTypes().entryFor(object);
    const auto subscriptType = context.facts.nodeTypes().entryFor(subscript);
    const auto array =
        hirType<type::semantic::FixedArrayTypeData>(context.checkedTypes, fact.collectionType);
    if (fact.elementType != type || array == zc::none || objectType == zc::none ||
        subscriptType == zc::none || ZC_ASSERT_NONNULL(objectType).value != fact.collectionType ||
        ZC_ASSERT_NONNULL(subscriptType).value != fact.indexType) {
      return zc::none;
    }
    auto collection = collectDynExpression(object, bindingIds, bindings);
    auto index = collectDynExpression(subscript, bindingIds, bindings);
    if (collection == zc::none || index == zc::none ||
        ZC_ASSERT_NONNULL(collection).type != fact.collectionType ||
        ZC_ASSERT_NONNULL(index).type != fact.indexType) {
      return zc::none;
    }
    zc::Vector<PendingDynExpression> operands;
    operands.add(zc::mv(ZC_ASSERT_NONNULL(collection)));
    operands.add(zc::mv(ZC_ASSERT_NONNULL(index)));
    return PendingDynExpression{node, type, span,
                                HirIndexProjectionExpression{HirNodeId(), HirNodeId(), HirNodeId(),
                                                             fact.collectionType, type, span},
                                zc::mv(operands)};
  }
  if (syntax.kind == ast::SyntaxKind::CallExpression) {
    if (context.facts.aggregates().entryFor(node) != zc::none) {
      auto value = collectDynBodyEnum(node, type, span, bindingIds, bindings);
      if (value != zc::none) { return value; }
    }
    return collectDynBodyCall(node, type, span, bindingIds, bindings, discarded);
  }
  if (syntax.kind == ast::SyntaxKind::StructLiteralExpr) {
    return collectDynBodyAggregate(node, type, span, bindingIds, bindings);
  }
  if (syntax.kind == ast::SyntaxKind::MemberExpression &&
      static_cast<ast::MemberAccessKind>(syntax.payload.words[ast::kMemberExpressionAccessWord]) ==
          ast::MemberAccessKind::Qualified &&
      !containsNode(context.devirtualizedEraseInitializers.asPtr(), node) &&
      !containsNode(context.deadEraseInitializers.asPtr(), node)) {
    const auto nominal = hirType<type::semantic::NominalTypeData>(context.checkedTypes, type);
    const auto tag = context.facts.literals().entryFor(node);
    if (nominal == zc::none || tag == zc::none || ZC_ASSERT_NONNULL(tag).value.type != type ||
        type::semantic::containsOpenType(context.checkedTypes, type)) {
      return zc::none;
    }
    const auto definition = ZC_ASSERT_NONNULL(nominal).definition;
    const auto signature = context.lookupSignature(definition);
    if (signature == zc::none ||
        ZC_ASSERT_NONNULL(signature).definitionKind != identity::DefinitionKind::Enum) {
      return zc::none;
    }
    const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
    if (!payload.is<checker::signature::NominalSignature>()) return zc::none;
    const auto& nominalSignature = payload.get<checker::signature::NominalSignature>();
    if (nominalSignature.genericParameters.size() != ZC_ASSERT_NONNULL(nominal).arguments.size()) {
      return zc::none;
    }
    const auto name =
        tree.ident(ast::IdentId(syntax.payload.words[ast::kMemberExpressionPropertyWord]));
    auto canonicalTag = context.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
    if (!canonicalTag.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto tagType =
        context.semanticTypes.intern(zc::mv(canonicalTag).get<type::semantic::CanonicalTypeData>());
    if (!tagType.is<type::SemanticTypeInterned>()) return zc::none;
    const auto i32Type = tagType.get<type::SemanticTypeInterned>().id;
    for (const auto variant : nominalSignature.variants) {
      const auto record = context.registries.definition(variant);
      if (record == zc::none || ZC_ASSERT_NONNULL(record).record().name() != name) continue;
      const auto& tagLiteral = ZC_ASSERT_NONNULL(tag).value;
      return PendingDynExpression{node,
                                  type,
                                  span,
                                  HirEnumConstructionExpression{HirNodeId(),
                                                                definition,
                                                                variant,
                                                                type,
                                                                {},
                                                                i32Type,
                                                                tagLiteral.literal.clone(),
                                                                span},
                                  {}};
    }
    return zc::none;
  }
  if (syntax.kind == ast::SyntaxKind::MemberExpression &&
      static_cast<ast::MemberAccessKind>(syntax.payload.words[ast::kMemberExpressionAccessWord]) ==
          ast::MemberAccessKind::Dot) {
    const auto checked = context.facts.members().entryFor(node);
    const auto place = context.facts.places().entryFor(node);
    const ast::NodeId object(syntax.payload.words[ast::kMemberExpressionObjectWord]);
    auto receiver = collectDynExpression(object, bindingIds, bindings);
    if (checked == zc::none || place == zc::none || receiver == zc::none) return zc::none;
    const auto& member = ZC_ASSERT_NONNULL(checked).value;
    const auto& fact = ZC_ASSERT_NONNULL(place).value;
    if (member.receiverType != ZC_ASSERT_NONNULL(receiver).type || member.memberType != type ||
        member.adjustment != zc::none || fact.type != type || fact.projections.empty()) {
      return zc::none;
    }
    const auto& field = fact.projections.back().variant();
    if (!field.is<checker::checked::FieldProjection>() ||
        field.get<checker::checked::FieldProjection>().field != member.member) {
      return zc::none;
    }
    zc::Vector<PendingDynExpression> operands;
    operands.add(zc::mv(ZC_ASSERT_NONNULL(receiver)));
    return PendingDynExpression{
        node, type, span,
        HirFieldProjectionExpression{HirNodeId(), HirNodeId(), member.member, member.receiverType,
                                     type, span},
        zc::mv(operands)};
  }
  if (syntax.kind == ast::SyntaxKind::BinaryExpr) {
    using namespace checker::dispatch;
    const auto key = context.checkedNodeKey(tree, node);
    if (key == zc::none) return zc::none;
    const auto slot = context.findDispatchFact(ZC_ASSERT_NONNULL(key));
    if (slot == zc::none) return zc::none;
    const auto& dispatch = context.dispatchRows[ZC_ASSERT_NONNULL(slot)];
    const auto& fact = dispatch.fact;
    const auto& target = fact.target.variant();
    if (dispatch.owner != definition.definition || !target.is<PrimitiveTarget>() ||
        fact.resultType != type || fact.successType != type || fact.raises != zc::none ||
        fact.arguments.size() != 2 || fact.receiver != zc::none ||
        !fact.resultTransform.variant().is<IdentityResultTransform>()) {
      return zc::none;
    }
    const auto operation = target.get<PrimitiveTarget>().operation;
    auto left = collectDynExpression(ast::NodeId(syntax.payload.words[ast::kBinaryExprLhsWord]),
                                     bindingIds, bindings);
    auto right = collectDynExpression(ast::NodeId(syntax.payload.words[ast::kBinaryExprRhsWord]),
                                      bindingIds, bindings);
    if (left == zc::none || right == zc::none) return zc::none;
    const auto operandType = ZC_ASSERT_NONNULL(left).type;
    if (operandType != ZC_ASSERT_NONNULL(right).type ||
        (isScalarComparisonOperation(operation)
             ? !isBoolSemanticType(context.checkedTypes, type)
             : (!isScalarArithmeticOperation(operation) || operandType != type))) {
      return zc::none;
    }
    zc::Vector<PendingDynExpression> operands;
    operands.add(zc::mv(ZC_ASSERT_NONNULL(left)));
    operands.add(zc::mv(ZC_ASSERT_NONNULL(right)));
    return PendingDynExpression{
        node, type, span,
        HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), operandType, type,
                                     HirValueCategory::Value, operation, span},
        zc::mv(operands)};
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
      if (bindingIds[index] != id) continue;
      const auto& binding = bindings[index];
      const auto& local = binding.binding;
      if (local.type == type || containsNode(context.devirtualizedEraseInitializers.asPtr(),
                                             binding.initializer.anchor)) {
        return PendingDynExpression{
            node, local.type, span,
            HirLocalReferenceExpression{HirNodeId(), local.local, local.type,
                                        HirValueCategory::Place, span}};
      }
    }
    return zc::none;
  }
  ZC_IF_SOME(id, resolvedCallableParameter(context.bound.bindings(), node)) {
    ZC_IF_SOME(authority, context.registries.callableParameter(id)) {
      for (const auto& parameter : function.parameters) {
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

zc::Maybe<PendingDynExpression> HirBuildContext::DynBodyCollector::collectDynBodyAggregate(
    ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings) {
  const auto checked = context.facts.aggregates().entryFor(node);
  if (checked == zc::none) return zc::none;
  const auto& aggregate = ZC_ASSERT_NONNULL(checked).value;
  const auto& kind = aggregate.kind.variant();
  if (!kind.is<checker::checked::NominalAggregate>() || aggregate.resultType != type ||
      !context.spanMatches(aggregate.sourceSpan, span)) {
    return zc::none;
  }
  const auto definition = kind.get<checker::checked::NominalAggregate>().definition;
  bool hasErasure = false;
  bool allLiteral = true;
  for (const auto& field : aggregate.elements) {
    if (field.field == zc::none || !tree.contains(field.sourceNode)) return zc::none;
    const auto fieldSpan = context.compactRange(tree.node(field.sourceNode).range);
    if (fieldSpan == zc::none) return zc::none;
    if (field.adjustment != zc::none) {
      hasErasure = true;
      continue;
    }
    if (field.sourceType != field.destinationType) return zc::none;
    const auto literal = context.facts.literals().entryFor(field.sourceNode);
    if (literal == zc::none || ZC_ASSERT_NONNULL(literal).value.type != field.sourceType ||
        !context.spanMatches(ZC_ASSERT_NONNULL(literal).value.sourceSpan,
                             ZC_ASSERT_NONNULL(fieldSpan))) {
      allLiteral = false;
    }
  }
  if (hasErasure || allLiteral) {
    if (hasErasure && !allLiteral) return zc::none;
    zc::Vector<HirNominalAggregateElement> elements;
    for (const auto& field : aggregate.elements) {
      if (field.field == zc::none || !tree.contains(field.sourceNode)) return zc::none;
      const auto fieldSpan = context.compactRange(tree.node(field.sourceNode).range);
      if (fieldSpan == zc::none) return zc::none;
      ZC_IF_SOME(adjustment, field.adjustment) {
        if (!isSingleDynEraseAdjustment(adjustment) ||
            adjustment.site != CoercionSite::AggregateField ||
            adjustment.source != field.sourceType ||
            adjustment.destination != field.destinationType ||
            !context.spanMatches(adjustment.sourceSpan, ZC_ASSERT_NONNULL(fieldSpan))) {
          return zc::none;
        }
        if (field.sourceNode == node) return zc::none;
        auto concrete = collectDynBodyAggregate(field.sourceNode, field.sourceType,
                                                ZC_ASSERT_NONNULL(fieldSpan), bindingIds, bindings);
        if (concrete == zc::none) return zc::none;
        auto& nominal = ZC_ASSERT_NONNULL(concrete).payload.get<HirNominalAggregateExpression>();
        if (!nominal.evaluatedElements.empty() || !ZC_ASSERT_NONNULL(concrete).operands.empty()) {
          return zc::none;
        }
        auto erasure = eraseRecord(adjustment);
        erasure.concreteDefinition = nominal.definition;
        zc::Vector<HirConcreteAggregateElement> concreteElements;
        for (auto& element : nominal.elements) {
          if (element.erasure != zc::none) return zc::none;
          concreteElements.add(
              HirConcreteAggregateElement{element.field, element.type, zc::mv(element.value)});
        }
        elements.add(HirNominalAggregateElement{
            ZC_ASSERT_NONNULL(field.field), field.destinationType,
            checker::checked::CanonicalConstValue::null(), ZC_ASSERT_NONNULL(fieldSpan),
            zc::mv(erasure), zc::mv(concreteElements)});
        continue;
      }
      const auto literal = context.facts.literals().entryFor(field.sourceNode);
      if (literal == zc::none || field.sourceType != field.destinationType ||
          ZC_ASSERT_NONNULL(literal).value.type != field.sourceType) {
        return zc::none;
      }
      const auto& value = ZC_ASSERT_NONNULL(literal).value;
      if (!context.spanMatches(value.sourceSpan, ZC_ASSERT_NONNULL(fieldSpan))) return zc::none;
      elements.add(HirNominalAggregateElement{ZC_ASSERT_NONNULL(field.field), field.sourceType,
                                              value.literal.clone(),
                                              context.compactSpan(value.sourceSpan)});
    }
    return PendingDynExpression{
        node, type, span,
        HirNominalAggregateExpression{HirNodeId(), definition, type, zc::mv(elements),
                                      HirValueCategory::Value, span}};
  }
  zc::Vector<HirEvaluatedAggregateElement> evaluated;
  zc::Vector<PendingDynExpression> operands;
  for (const auto& field : aggregate.elements) {
    const auto fieldSpan = context.compactRange(tree.node(field.sourceNode).range);
    if (fieldSpan == zc::none) return zc::none;
    auto value = collectDynExpression(field.sourceNode, bindingIds, bindings);
    if (value == zc::none || ZC_ASSERT_NONNULL(value).type != field.destinationType) {
      return zc::none;
    }
    evaluated.add(HirEvaluatedAggregateElement{ZC_ASSERT_NONNULL(field.field),
                                               field.destinationType, HirNodeId(),
                                               ZC_ASSERT_NONNULL(fieldSpan)});
    operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
  }
  return PendingDynExpression{
      node, type, span,
      HirNominalAggregateExpression{
          HirNodeId(), definition, type, {}, HirValueCategory::Value, span, zc::mv(evaluated)},
      zc::mv(operands)};
}

zc::Maybe<PendingDynExpression> HirBuildContext::DynBodyCollector::collectDynBodyEnum(
    ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings) {
  if (type::semantic::containsOpenType(context.checkedTypes, type)) return zc::none;
  const auto entry = context.facts.aggregates().entryFor(node);
  const auto tag = context.facts.literals().entryFor(node);
  if (entry == zc::none || tag == zc::none) return zc::none;
  const auto& aggregate = ZC_ASSERT_NONNULL(entry).value;
  const auto& tagLiteral = ZC_ASSERT_NONNULL(tag).value;
  const auto& kind = aggregate.kind.variant();
  if (aggregate.resultType != type || !kind.is<checker::checked::NominalAggregate>() ||
      aggregate.elements.size() < 2 || !isI32SemanticType(context.checkedTypes, tagLiteral.type)) {
    return zc::none;
  }
  const auto definition = kind.get<checker::checked::NominalAggregate>().definition;
  const auto& tagElement = aggregate.elements[0];
  const auto owner = context.lookupSignature(definition);
  const auto subject = hirType<type::semantic::NominalTypeData>(context.checkedTypes, type);
  if (owner == zc::none || subject == zc::none ||
      ZC_ASSERT_NONNULL(subject).definition != definition ||
      ZC_ASSERT_NONNULL(owner).definitionKind != identity::DefinitionKind::Enum ||
      tagElement.field == zc::none || tagElement.index != 0 || tagElement.sourceNode != node ||
      tagElement.sourceType != tagLiteral.type || tagElement.destinationType != tagLiteral.type ||
      tagElement.adjustment != zc::none) {
    return zc::none;
  }
  const auto variant = ZC_ASSERT_NONNULL(tagElement.field);
  const auto signature = context.lookupSignature(variant);
  if (signature == zc::none) return zc::none;
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!payload.is<checker::signature::EnumVariantSignature>()) return zc::none;
  const auto& expected = payload.get<checker::signature::EnumVariantSignature>().payload;
  if (expected.size() + 1 != aggregate.elements.size()) return zc::none;
  const auto& nominal = ZC_ASSERT_NONNULL(owner).payload.variant();
  if (!nominal.is<checker::signature::NominalSignature>()) return zc::none;
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  if (!checker::signature::nominalTypeSubstitutions(
          context.registries, definition, nominal.get<checker::signature::NominalSignature>(),
          ZC_ASSERT_NONNULL(subject), substitutions)) {
    return zc::none;
  }
  zc::Vector<HirEvaluatedAggregateElement> elements;
  zc::Vector<PendingDynExpression> operands;
  for (const auto& element : aggregate.elements.asPtr().slice(1, aggregate.elements.size())) {
    const auto expectedType = element.destinationType;
    if (element.index != elements.size() + 1 || element.field != definition ||
        element.adjustment != zc::none || element.sourceType != expectedType ||
        type::semantic::findSubstitutedType(context.checkedTypes, expected[elements.size()],
                                            substitutions.asPtr()) != expectedType) {
      return zc::none;
    }
    if (!tree.contains(element.sourceNode)) return zc::none;
    const auto elementSpan = context.compactRange(tree.node(element.sourceNode).range);
    if (elementSpan == zc::none) return zc::none;
    auto value = collectDynExpression(element.sourceNode, bindingIds, bindings);
    if (value == zc::none || ZC_ASSERT_NONNULL(value).type != expectedType) return zc::none;
    elements.add(HirEvaluatedAggregateElement{definition, expectedType, HirNodeId(),
                                              ZC_ASSERT_NONNULL(elementSpan)});
    operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
  }
  return PendingDynExpression{
      node, type, span,
      HirEnumConstructionExpression{HirNodeId(), definition, variant, type, zc::mv(elements),
                                    tagLiteral.type, tagLiteral.literal.clone(), span},
      zc::mv(operands)};
}

zc::Maybe<PendingDynExpression> HirBuildContext::DynBodyCollector::collectDynBodyCall(
    ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
    zc::ArrayPtr<const PendingDynLocal> bindings, bool discarded) {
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
  bool existentialReceiver = selected.is<DynMethodCallable>();
  if (invocation.receiver != zc::none) {
    const auto& receiver = invocation.receiver;
    const auto receiverNode = ZC_ASSERT_NONNULL(receiver).sourceNode;
    ZC_IF_SOME(type, context.facts.nodeTypes().entryFor(receiverNode)) {
      existentialReceiver |= context.supportsNativeDynType(type.value);
    }
    auto value = collectDynExpression(receiverNode, bindingIds, bindings);
    if (value == zc::none ||
        ZC_ASSERT_NONNULL(value).type != ZC_ASSERT_NONNULL(receiver).sourceType) {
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
        plan.sourceType != argument.sourceType || plan.parameterType != argument.parameterType ||
        !context.sameNodeKey(plan.sourceNode, ZC_ASSERT_NONNULL(argumentKey))) {
      return zc::none;
    }
    if (existentialReceiver &&
        ZC_ASSERT_NONNULL(value).payload.is<HirPrimitiveBinaryExpression>()) {
      unsupportedSpan = ZC_ASSERT_NONNULL(value).sourceSpan;
      return zc::none;
    }
    ZC_IF_SOME(adjustment, argument.adjustment) {
      if (!target.is<DirectTarget>() || plan.adjustment == zc::none ||
          !matchesErasure(adjustment, CoercionSite::Argument, ZC_ASSERT_NONNULL(value)) ||
          !matchesErasure(ZC_ASSERT_NONNULL(plan.adjustment), CoercionSite::Argument,
                          ZC_ASSERT_NONNULL(value)) ||
          adjustment.destination != argument.parameterType ||
          ZC_ASSERT_NONNULL(plan.adjustment).destination != adjustment.destination) {
        return zc::none;
      }
      const auto source = eraseRecord(adjustment);
      const auto planned = eraseRecord(ZC_ASSERT_NONNULL(plan.adjustment));
      if (source.impl != planned.impl || source.interface != planned.interface) return zc::none;
      hasErasedArgument = true;
    } else if (plan.adjustment != zc::none || argument.sourceType != argument.parameterType) {
      return zc::none;
    }
    arguments.add(HirDirectCallArgument{argument.sourceType, zc::none, zc::none, zc::none, zc::none,
                                        zc::none, ZC_ASSERT_NONNULL(value).sourceSpan});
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
  if (invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
      invocation.receiverAdjustment == zc::none || fact.receiver == zc::none) {
    return zc::none;
  }
  identity::DefId method;
  zc::Maybe<identity::DefId> interface;
  if (selected.is<DynMethodCallable>() && target.is<DynMethodTarget>()) {
    const auto& callable = selected.get<DynMethodCallable>();
    const auto& planned = target.get<DynMethodTarget>();
    if (callable.method != planned.method || callable.interface != planned.interface)
      return zc::none;
    method = callable.method;
    interface = callable.interface;
  } else if (selected.is<ImplMethodCallable>() && target.is<ImplMethodTarget>()) {
    if (!existentialReceiver && !discarded) return zc::none;
    const auto& callable = selected.get<ImplMethodCallable>();
    const auto& planned = target.get<ImplMethodTarget>();
    if (callable.method != planned.method || callable.impl != planned.impl) return zc::none;
    method = callable.method;
  } else if (selected.is<ConcreteMethodCallable>() && target.is<ConcreteMethodTarget>()) {
    if (!discarded) return zc::none;
    method = selected.get<ConcreteMethodCallable>().method;
    if (method != target.get<ConcreteMethodTarget>().method) return zc::none;
  } else {
    return zc::none;
  }
  const auto& receiver = ZC_ASSERT_NONNULL(invocation.receiver);
  const auto mode = ZC_ASSERT_NONNULL(invocation.receiverMode);
  const auto& adjustment = ZC_ASSERT_NONNULL(invocation.receiverAdjustment);
  const auto& plan = ZC_ASSERT_NONNULL(fact.receiver);
  const auto receiverKey = context.checkedNodeKey(tree, receiver.sourceNode);
  if (receiver.adjustment != zc::none || plan.value.adjustment != zc::none ||
      plan.passing != mode || adjustment.source != receiver.sourceType ||
      adjustment.destination != receiver.parameterType ||
      plan.value.sourceType != receiver.sourceType ||
      plan.value.parameterType != receiver.parameterType || receiverKey == zc::none ||
      !context.sameNodeKey(plan.value.sourceNode, ZC_ASSERT_NONNULL(receiverKey))) {
    return zc::none;
  }
  if (interface != zc::none && (mode != ReceiverMode::Shared || adjustment.steps.size() != 1 ||
                                adjustment.steps[0] != ReceiverAdjustmentStep::BorrowShared)) {
    return zc::none;
  }
  zc::Vector<ReceiverAdjustmentStep> steps(zc::heapArray(adjustment.steps.asPtr()));
  return PendingDynExpression{
      node, type, span,
      HirReceiverCallExpression{HirNodeId(), HirNodeId(), method, invocation.calleeType,
                                receiver.sourceType, receiver.parameterType, mode, zc::mv(steps),
                                type, zc::mv(arguments), span, zc::mv(interface), zc::none,
                                zc::none},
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
    ZC_CASE_ONEOF(value, HirNominalAggregateExpression) {
      value.node = node;
      size_t next = 0;
      for (auto& element : value.evaluatedElements) {
        ZC_IREQUIRE(next < expression.operands.size(), "aggregate evaluated operand underflow");
        element.expression = lowerDynExpression(expression.operands[next++]);
      }
      ZC_IREQUIRE(next == expression.operands.size(), "aggregate evaluated operand overflow");
      add(zc::mv(value));
    }
    ZC_CASE_ONEOF(value, HirEnumConstructionExpression) {
      value.node = node;
      size_t next = 0;
      for (auto& element : value.elements) {
        ZC_IREQUIRE(next < expression.operands.size(), "enum construction operand underflow");
        element.expression = lowerDynExpression(expression.operands[next++]);
      }
      ZC_IREQUIRE(next == expression.operands.size(), "enum construction operand overflow");
      add(zc::mv(value));
    }
    ZC_CASE_ONEOF(value, HirTupleAggregateExpression) {
      value.node = node;
      for (auto& operand : expression.operands) { value.elements.add(lowerDynExpression(operand)); }
      add(zc::mv(value));
    }
    ZC_CASE_ONEOF(value, HirArrayAggregateExpression) {
      value.node = node;
      for (auto& operand : expression.operands) { value.elements.add(lowerDynExpression(operand)); }
      add(zc::mv(value));
    }
    ZC_CASE_ONEOF(value, HirTupleProjectionExpression) {
      value.object = lowerDynExpression(expression.operands[0]);
      leaf(value);
    }
    ZC_CASE_ONEOF(value, HirIndexProjectionExpression) {
      value.object = lowerDynExpression(expression.operands[0]);
      value.index = lowerDynExpression(expression.operands[1]);
      leaf(value);
    }
    ZC_CASE_ONEOF(value, HirDynUpcastExpression) {
      value.operand = lowerDynExpression(expression.operands[0]);
      leaf(value);
    }
    ZC_CASE_ONEOF(value, HirFieldProjectionExpression) {
      value.object = lowerDynExpression(expression.operands[0]);
      leaf(value);
    }
    ZC_CASE_ONEOF(value, HirPrimitiveBinaryExpression) {
      value.left = lowerDynExpression(expression.operands[0]);
      value.right = lowerDynExpression(expression.operands[1]);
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

void lowerDynCarrierFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  auto& body = function.shape.get<DynCarrierBody>();
  HirFunctionDeclaration declaration{functionId,
                                     function.definition,
                                     function.resultType,
                                     zc::mv(function.parameters),
                                     zc::mv(function.receiver),
                                     zc::mv(function.visibility),
                                     function.linkage,
                                     function.declarationSpan,
                                     bodyId,
                                     zc::none};
  declaration.returnErasure = zc::mv(body.returnErasure);
  ctx.add(zc::mv(declaration));
  const auto lowerWrite = [&](PendingDynWrite& pending) {
    const auto node = ctx.allocNode(pending.anchor);
    pending.write.node = node;
    pending.write.value = ctx.lowerDynExpression(pending.value);
    ctx.add(zc::mv(pending.write));
    return node;
  };
  zc::Vector<HirNodeId> statements;
  for (auto& statement : body.statements) {
    ZC_SWITCH_ONEOF(statement) {
      ZC_CASE_ONEOF(index, size_t) {
        auto& local = body.locals[index];
        statements.add(ctx.allocNode(local.declarator));
        local.binding.node = statements.back();
        local.binding.initializer = ctx.lowerDynExpression(local.initializer);
        ctx.add(zc::mv(local.binding));
      }
      ZC_CASE_ONEOF(write, PendingDynWrite) { statements.add(lowerWrite(write)); }
      ZC_CASE_ONEOF(conditional, PendingDynConditionalWrite) {
        const auto node = ctx.allocNode(conditional.anchor);
        const auto condition = ctx.lowerDynExpression(conditional.condition);
        const auto thenWrite = lowerWrite(conditional.thenWrite);
        HirNodeId elseWrite;
        ZC_IF_SOME(write, conditional.elseWrite) { elseWrite = lowerWrite(write); }
        ctx.add(HirConditionalLocalWriteStatement{node, condition, thenWrite, elseWrite,
                                                  conditional.condition.type,
                                                  HirValueCategory::Value, conditional.sourceSpan});
        statements.add(node);
      }
      ZC_CASE_ONEOF(expression, PendingDynExpression) {
        if (expression.discard) {
          const auto node = ctx.allocNode(expression.anchor);
          const auto value = ctx.lowerDynExpression(expression);
          ctx.add(HirDiscardStatement{node, value, expression.sourceSpan});
          statements.add(node);
        } else {
          statements.add(ctx.lowerDynExpression(expression));
        }
      }
    }
  }
  if (function.returnNode) {
    const auto returnId = ctx.allocNode(function.returnNode);
    HirNodeId result;
    ZC_IF_SOME(value, body.result) { result = ctx.lowerDynExpression(value); }
    statements.add(returnId);
    ctx.add(HirReturnStatement{returnId, function.resultType, result, function.returnSpan});
  }
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
}

}  // namespace zomlang::compiler::hir::detail
