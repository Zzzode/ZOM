// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"

namespace zomlang::compiler::hir::detail {

HirNodeId HirBuildContext::RecursiveBodyBuilder::arrayAggregate(
    ast::NodeId source, const checker::checked::CheckedAggregateFact& aggregate) {
  const auto type = aggregate.resultType;
  const auto shape = hirType<type::semantic::FixedArrayTypeData>(context.checkedTypes, type);
  if (shape == zc::none || ZC_ASSERT_NONNULL(shape).length != aggregate.elements.size()) {
    return {};
  }
  const auto elementType = ZC_ASSERT_NONNULL(shape).element;
  bool allLiteral = true;
  for (size_t index = 0; index < aggregate.elements.size(); ++index) {
    const auto& element = aggregate.elements[index];
    if (element.index != index || element.field != zc::none || element.adjustment != zc::none ||
        element.sourceType != elementType || element.destinationType != elementType ||
        nodeType(element.sourceNode) != elementType) {
      return {};
    }
    const auto literal = checked.literals().entryFor(element.sourceNode);
    allLiteral &= literal != zc::none && ZC_ASSERT_NONNULL(literal).value.type == elementType;
  }
  if (allLiteral) {
    zc::Vector<checker::checked::CanonicalConstValue> elements(aggregate.elements.size());
    for (const auto& element : aggregate.elements) {
      elements.add(
          ZC_ASSERT_NONNULL(checked.literals().entryFor(element.sourceNode)).value.literal.clone());
    }
    return constant(source, type, checker::checked::CanonicalConstValue::array(zc::mv(elements)),
                    span(source));
  }

  const auto node = output.allocNode(source);
  zc::Vector<HirNodeId> elements(aggregate.elements.size());
  for (const auto& element : aggregate.elements) {
    const auto lowered = expression(element.sourceNode);
    if (!lowered.isValid()) return {};
    elements.add(lowered);
  }
  output.add(HirArrayAggregateExpression{node, type, zc::mv(elements), span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::forIn(ast::NodeId source) {
  const auto collectionSource = child(source, ast::kForInStatementExpressionWord);
  const auto arrayType = nodeType(collectionSource);
  const auto array = hirType<type::semantic::FixedArrayTypeData>(context.checkedTypes, arrayType);
  if (array == zc::none) return {};
  const auto indexType = primitive(type::semantic::PrimitiveKind::Usize);
  const auto boolType = primitive(type::semantic::PrimitiveKind::Bool);
  if (!indexType.isValid() || !boolType.isValid()) return {};

  const auto node = output.allocNode(source);
  const auto collection = expression(collectionSource);
  if (!collection.isValid()) return {};
  const auto patternSource = child(source, ast::kForInStatementBindingWord);
  const bool mutableBinding = context.bound.parsedModule().forInBindingIsMutable(source);
  auto pattern = matchPattern(patternSource, ZC_ASSERT_NONNULL(array).element, mutableBinding);
  if (pattern == zc::none) return {};

  activeControlTargets.add(source);
  ++loopDepth;
  const auto bodySource = child(source, ast::kForInStatementBodyWord);
  const auto body = scopeStatement(bodySource, bodySource);
  --loopDepth;
  activeControlTargets.removeLast();
  if (!body.isValid()) return {};
  output.add(HirForInStatement{node, collection, arrayType, indexType, boolType,
                               zc::mv(ZC_ASSERT_NONNULL(pattern)), body, span(source)});
  return node;
}

}  // namespace zomlang::compiler::hir::detail
