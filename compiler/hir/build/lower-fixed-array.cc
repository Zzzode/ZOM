// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

HirFactCollection HirBuildContext::lowerFixedArrayBody(PendingFunctionDeclaration& function,
                                                       HirFnCtx& ctx) {
  const auto& shape = function.shape.get<FixedArrayBody>();
  const auto& tree = bound.tree();
  const auto unsupported = [&](ast::NodeId node) {
    auto sourceSpan = function.declarationSpan;
    if (tree.contains(node)) {
      ZC_IF_SOME(span, compactRange(tree.node(node).range)) { sourceSpan = span; }
    }
    return rejectHirCapability<HirModuleCandidate>(function.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   sourceFiles.expand(sourceSpan));
  };
  const auto aggregate = facts.aggregates().entryFor(shape.initializer);
  if (aggregate == zc::none) return unsupported(shape.initializer);
  const auto& arrayFact = ZC_ASSERT_NONNULL(aggregate).value;
  const auto arrayType = arrayFact.resultType;
  auto lookup = checkedTypes.get(arrayType);
  if (!arrayFact.kind.variant().is<checker::checked::ArrayAggregate>() ||
      !lookup.is<type::SemanticTypeLookup>() ||
      !lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::FixedArrayTypeData>()) {
    return unsupported(shape.initializer);
  }
  const auto& array =
      lookup.get<type::SemanticTypeLookup>().data().get<type::semantic::FixedArrayTypeData>();
  const auto binding = ownerLocalBindingForPattern(bound.definitions(), shape.pattern, tree);
  auto patternSpan = compactRange(tree.node(shape.pattern).range);
  if (binding == zc::none || patternSpan == zc::none || arrayFact.elements.size() != array.length ||
      function.resultType != array.element) {
    return unsupported(shape.initializer);
  }
  const auto local = hirLocalId(1);
  zc::Vector<checker::checked::CanonicalConstValue> elements(arrayFact.elements.size());
  for (const auto& element : arrayFact.elements) {
    if (element.index != elements.size() || element.sourceType != array.element ||
        element.destinationType != array.element || element.adjustment != zc::none) {
      return unsupported(element.sourceNode);
    }
    const auto literal = facts.literals().entryFor(element.sourceNode);
    if (literal == zc::none || ZC_ASSERT_NONNULL(literal).value.type != array.element) {
      return unsupported(element.sourceNode);
    }
    elements.add(ZC_ASSERT_NONNULL(literal).value.literal.clone());
  }

  const auto functionNode = ctx.allocNode(function.sourceNode);
  const auto bodyNode = ctx.allocNode(function.bodyNode);
  const auto localNode = ctx.allocNode(shape.pattern);
  const auto initialNode = ctx.allocNode(shape.initializer);
  const auto initialSpan = compactSpan(arrayFact.sourceSpan);
  ctx.add(HirScalarLiteralExpression{initialNode, arrayType,
                                     checker::checked::CanonicalConstValue::array(zc::mv(elements)),
                                     HirValueCategory::Value, initialSpan});
  ctx.add(HirLocalBinding{localNode, local, arrayType, initialNode, ZC_ASSERT_NONNULL(patternSpan),
                          initialSpan});

  using IndexAccessMode = checker::checked::IndexAccessMode;
  const auto lowerIndex = [&](ast::NodeId access, IndexAccessMode mode) -> zc::Maybe<HirNodeId> {
    if (!tree.contains(access) || tree.node(access).kind != ast::SyntaxKind::IndexExpression) {
      return zc::none;
    }
    const auto checkedIndex = facts.indexes().entryFor(access);
    const auto place = facts.places().entryFor(access);
    if (checkedIndex == zc::none || place == zc::none) return zc::none;
    const auto& index = ZC_ASSERT_NONNULL(checkedIndex).value;
    const auto& root = ZC_ASSERT_NONNULL(place).value.root.variant();
    if (index.collectionType != arrayType || index.elementType != array.element ||
        index.accessMode != mode || !root.is<checker::checked::OwnerLocalPlaceRoot>() ||
        root.get<checker::checked::OwnerLocalPlaceRoot>().binding != ZC_ASSERT_NONNULL(binding)) {
      return zc::none;
    }
    const ast::NodeId subscript(tree.node(access).payload.words[ast::kIndexExpressionIndexWord]);
    const auto literal = facts.literals().entryFor(subscript);
    if (literal == zc::none || ZC_ASSERT_NONNULL(literal).value.type != index.indexType) {
      return zc::none;
    }
    const auto& fact = ZC_ASSERT_NONNULL(literal).value;
    const auto integer = fact.literal.integerValue();
    if (integer == zc::none) return zc::none;
    const auto& value = ZC_ASSERT_NONNULL(integer);
    const auto magnitude = value.magnitude.asPtr();
    if (value.sign != checker::signature::IntegerSign::NonNegative || magnitude.size() > 8) {
      return zc::none;
    }
    uint64_t offset = 0;
    for (const auto byte : magnitude) offset = (offset << 8) | byte;
    if (offset >= array.length) return zc::none;

    const auto node = ctx.allocNode(subscript);
    ctx.add(HirScalarLiteralExpression{node, index.indexType, fact.literal.clone(),
                                       HirValueCategory::Value, compactSpan(fact.sourceSpan)});
    return node;
  };

  const auto lowerOperand = [&](auto&& lower, ast::NodeId source,
                                identity::SemanticTypeId expected) -> zc::Maybe<HirNodeId> {
    const auto nodeType = facts.nodeTypes().entryFor(source);
    if (!tree.contains(source) || nodeType == zc::none ||
        ZC_ASSERT_NONNULL(nodeType).value != expected) {
      return zc::none;
    }
    const auto& syntax = tree.node(source);
    auto span = compactRange(syntax.range);
    if (span == zc::none) return zc::none;
    if (isScalarLiteral(syntax.kind)) {
      ZC_IF_SOME(literal, facts.literals().entryFor(source)) {
        if (literal.value.type != expected) return zc::none;
        const auto node = ctx.allocNode(source);
        ctx.add(HirScalarLiteralExpression{node, expected, literal.value.literal.clone(),
                                           HirValueCategory::Value, ZC_ASSERT_NONNULL(span)});
        return node;
      }
    } else if (syntax.kind == ast::SyntaxKind::IdentExpr) {
      ZC_IF_SOME(handle, resolvedCallableParameter(bound.bindings(), source)) {
        ZC_IF_SOME(entry, registries.callableParameter(handle)) {
          const auto node = ctx.allocNode(source);
          ctx.add(HirParameterReferenceExpression{node, entry.key().clone(), expected,
                                                  HirValueCategory::Place,
                                                  ZC_ASSERT_NONNULL(span)});
          return node;
        }
      }
    } else if (syntax.kind == ast::SyntaxKind::IndexExpression && expected == array.element) {
      ZC_IF_SOME(index, lowerIndex(source, IndexAccessMode::Read)) {
        const auto node = ctx.allocNode(source);
        ctx.add(HirLocalIndexExpression{node, local, index, arrayType, array.element,
                                        ZC_ASSERT_NONNULL(span)});
        return node;
      }
    } else if (syntax.kind == ast::SyntaxKind::BinaryExpr) {
      ZC_IF_SOME(call, facts.calls().entryFor(source)) {
        const auto& invocation = call.value.invocation;
        const auto& selected = invocation.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>() ||
            invocation.arguments.size() != 2) {
          return zc::none;
        }
        const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
        if (!isScalarComparisonOperation(operation) && !isScalarArithmeticOperation(operation)) {
          return zc::none;
        }
        const ast::NodeId lhs(syntax.payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId rhs(syntax.payload.words[ast::kBinaryExprRhsWord]);
        const auto operandType = invocation.calleeType;
        const auto left = lower(lower, lhs, operandType);
        const auto right = lower(lower, rhs, operandType);
        if (left == zc::none || right == zc::none) return zc::none;
        const auto node = ctx.allocNode(source);
        ctx.add(HirPrimitiveBinaryExpression{
            node, ZC_ASSERT_NONNULL(left), ZC_ASSERT_NONNULL(right), operandType, expected,
            HirValueCategory::Value, operation, ZC_ASSERT_NONNULL(span)});
        return node;
      }
    }
    return zc::none;
  };
  const auto lowerWrite = [&](ast::NodeId node) -> zc::Maybe<HirNodeId> {
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::ExpressionStatement)
      return zc::none;
    const ast::NodeId expr(tree.node(node).payload.words[ast::kExpressionStatementExpressionWord]);
    if (!tree.contains(expr) || tree.node(expr).kind != ast::SyntaxKind::AssignmentExpr)
      return zc::none;
    const auto& assignment = tree.node(expr);
    if (static_cast<ast::AssignmentOperatorKind>(
            assignment.payload.words[ast::kAssignmentExprOpWord]) !=
        ast::AssignmentOperatorKind::Assign)
      return zc::none;
    const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId source(assignment.payload.words[ast::kAssignmentExprRhsWord]);
    const auto index = lowerIndex(target, IndexAccessMode::MutablePlace);
    const auto value = lowerOperand(lowerOperand, source, array.element);
    if (index == zc::none || value == zc::none) return zc::none;
    auto span = compactRange(tree.node(node).range);
    auto valueSpan = compactRange(tree.node(source).range);
    if (span == zc::none || valueSpan == zc::none) return zc::none;
    const auto write = ctx.allocNode(node);
    ctx.add(HirLocalWriteStatement{write, local, zc::none, array.element, ZC_ASSERT_NONNULL(value),
                                   HirLocalWriteKind::Overwrite, ZC_ASSERT_NONNULL(span),
                                   ZC_ASSERT_NONNULL(valueSpan), ZC_ASSERT_NONNULL(index)});
    return write;
  };
  const auto blockStatements = [&](ast::NodeId node) -> zc::Maybe<ast::NodeList> {
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BlockStmt) return zc::none;
    const auto& block = tree.node(node);
    ast::NodeList list{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                       block.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(list)) return zc::none;
    return list;
  };
  const auto lowerOnlyWrite = [&](ast::NodeId node) -> zc::Maybe<HirNodeId> {
    ZC_IF_SOME(list, blockStatements(node)) {
      if (list.size != 1) return zc::none;
      ZC_IF_SOME(item, statementItem(tree, tree.list(list)[0])) { return lowerWrite(item); }
      return zc::none;
    }
    return lowerWrite(node);
  };
  const auto lowerStatement = [&](auto&& lower, ast::NodeId source) -> zc::Maybe<HirNodeId> {
    const auto& node = tree.node(source);
    auto span = compactRange(node.range);
    if (span == zc::none) return zc::none;
    if (node.kind != ast::SyntaxKind::IfStmt && node.kind != ast::SyntaxKind::WhileStmt &&
        node.kind != ast::SyntaxKind::DoWhileStatement) {
      return lowerWrite(source);
    }

    const bool isDoWhile = node.kind == ast::SyntaxKind::DoWhileStatement;
    const auto conditionWord = node.kind == ast::SyntaxKind::IfStmt ? ast::kIfStmtCondWord
                               : isDoWhile                          ? ast::kDoWhileStatementCondWord
                                                                    : ast::kWhileStmtCondWord;
    const ast::NodeId condition(node.payload.words[conditionWord]);
    const auto conditionType = facts.nodeTypes().entryFor(condition);
    if (conditionType == zc::none ||
        !isBoolSemanticType(checkedTypes, ZC_ASSERT_NONNULL(conditionType).value)) {
      return zc::none;
    }
    const auto boolType = ZC_ASSERT_NONNULL(conditionType).value;
    const auto loweredCondition = lowerOperand(lowerOperand, condition, boolType);
    if (loweredCondition == zc::none) return zc::none;
    if (node.kind == ast::SyntaxKind::IfStmt) {
      const auto thenWrite =
          lowerOnlyWrite(ast::NodeId(node.payload.words[ast::kIfStmtThenStmtWord]));
      const auto elseWrite =
          lowerOnlyWrite(ast::NodeId(node.payload.words[ast::kIfStmtElseStmtWord]));
      if (thenWrite == zc::none || elseWrite == zc::none) return zc::none;
      const auto id = ctx.allocNode(source);
      ctx.add(HirConditionalLocalWriteStatement{id, ZC_ASSERT_NONNULL(loweredCondition),
                                                ZC_ASSERT_NONNULL(thenWrite),
                                                ZC_ASSERT_NONNULL(elseWrite), boolType,
                                                HirValueCategory::Value, ZC_ASSERT_NONNULL(span)});
      return id;
    }

    const auto bodyWord = isDoWhile ? ast::kDoWhileStatementBodyWord : ast::kWhileStmtBodyWord;
    const auto body = blockStatements(ast::NodeId(node.payload.words[bodyWord]));
    if (body == zc::none) return zc::none;
    const auto list = tree.list(ZC_ASSERT_NONNULL(body));
    zc::Vector<HirNodeId> bodyStatements;
    zc::Maybe<ir::CompactSpan> breakSpan;
    zc::Maybe<ir::CompactSpan> continueSpan;
    for (size_t i = 0; i < list.size(); ++i) {
      const auto item = statementItem(tree, list[i]);
      if (item == zc::none) return zc::none;
      const auto statement = ZC_ASSERT_NONNULL(item);
      const auto& syntax = tree.node(statement);
      if (i + 1 == list.size() && syntax.kind == ast::SyntaxKind::BreakStmt &&
          syntax.payload.words[ast::kBreakStmtLabelWord] == 0) {
        breakSpan = compactRange(syntax.range);
        if (breakSpan == zc::none) return zc::none;
      } else if (i + 1 == list.size() && syntax.kind == ast::SyntaxKind::ContinueStatement &&
                 syntax.payload.words[ast::kContinueStatementLabelWord] == 0) {
        continueSpan = compactRange(syntax.range);
        if (continueSpan == zc::none) return zc::none;
      } else {
        const auto lowered = lower(lower, statement);
        if (lowered == zc::none) return zc::none;
        bodyStatements.add(ZC_ASSERT_NONNULL(lowered));
      }
    }
    const auto id = ctx.allocNode(source);
    HirLoopStatement loop{id,
                          ZC_ASSERT_NONNULL(loweredCondition),
                          zc::mv(bodyStatements),
                          boolType,
                          HirValueCategory::Value,
                          ZC_ASSERT_NONNULL(span),
                          breakSpan,
                          continueSpan};
    loop.isDoWhile = isDoWhile;
    ctx.add(zc::mv(loop));
    return id;
  };

  zc::Vector<HirNodeId> statements;
  statements.add(localNode);
  for (const auto item : tree.list(shape.statements)) {
    const auto source = statementItem(tree, item);
    if (source == zc::none) return unsupported(item);
    const auto lowered = lowerStatement(lowerStatement, ZC_ASSERT_NONNULL(source));
    if (lowered == zc::none) return unsupported(ZC_ASSERT_NONNULL(source));
    statements.add(ZC_ASSERT_NONNULL(lowered));
  }
  const auto returned = lowerOperand(lowerOperand, function.returnValueNode, function.resultType);
  if (returned == zc::none) return unsupported(function.returnValueNode);
  const auto returnNode = ctx.allocNode(function.returnNode);
  ctx.add(HirReturnStatement{returnNode, function.resultType, ZC_ASSERT_NONNULL(returned),
                             function.returnSpan});
  statements.add(returnNode);
  ctx.add(HirBlockStatement{bodyNode, zc::mv(statements), function.bodySpan});
  ctx.add(HirFunctionDeclaration{functionNode, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::mv(function.receiver),
                                 zc::mv(function.visibility), function.linkage,
                                 function.declarationSpan, bodyNode, zc::none});
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
