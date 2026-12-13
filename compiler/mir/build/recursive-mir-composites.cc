// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"

namespace zomlang::compiler::mir::detail {

bool FunctionBuilder::tupleAggregate(const hir::HirTupleAggregateExpression& value,
                                     MirPlace destination, MirInitializationKind initialization,
                                     CompactSpan source) {
  auto elements = orderedOperands(value.elements.asPtr());
  if (elements == zc::none) return !fallsThrough;
  assign(zc::mv(destination),
         MirRvalue::tupleAggregate(value.type, zc::mv(ZC_ASSERT_NONNULL(elements))), initialization,
         source);
  return true;
}

bool FunctionBuilder::arrayAggregate(const hir::HirArrayAggregateExpression& value,
                                     MirPlace destination, MirInitializationKind initialization,
                                     CompactSpan source) {
  auto elements = orderedOperands(value.elements.asPtr());
  if (elements == zc::none) return !fallsThrough;
  assign(zc::mv(destination),
         MirRvalue::arrayAggregate(value.type, zc::mv(ZC_ASSERT_NONNULL(elements))), initialization,
         source);
  return true;
}

zc::Maybe<zc::Vector<MirOperand>> FunctionBuilder::orderedOperands(
    zc::ArrayPtr<const HirNodeId> nodes) {
  auto lastEffectful = nodes.size();
  while (lastEffectful != 0 && !hasEvaluationEffects(nodes[lastEffectful - 1])) { --lastEffectful; }
  zc::Vector<MirOperand> elements(nodes.size());
  for (const auto node : nodes) {
    const auto type = expressionType(node);
    auto element = operand(node, type);
    if (element == zc::none) return zc::none;
    if ((elements.size() + 1 < lastEffectful ||
         ZC_ASSERT_NONNULL(element).kind() == MirOperandKind::Move) &&
        module.borrows(node) == zc::none) {
      element = capture(zc::mv(ZC_ASSERT_NONNULL(element)), type, span(node));
      if (element == zc::none) return zc::none;
    }
    elements.add(zc::mv(ZC_ASSERT_NONNULL(element)));
  }
  return zc::mv(elements);
}

bool FunctionBuilder::tupleProjection(const hir::HirTupleProjectionExpression& value,
                                      MirPlace destination, MirInitializationKind initialization,
                                      CompactSpan source) {
  // Moving a component must leave sibling carriers available.
  const auto needsDrop = proofs.hasDropComponent(value.tupleType);
  if (needsDrop == zc::none) return false;
  if (guardAliases.size() != 0 || ZC_ASSERT_NONNULL(needsDrop)) {
    ZC_IF_SOME(projected, place(value.node)) {
      auto field = read(zc::mv(projected));
      if (field == zc::none) return false;
      assign(zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(field))), initialization,
             source);
      return true;
    }
    if (!fallsThrough) return true;
  }
  auto base = operand(value.object, value.tupleType);
  if (base == zc::none) return !fallsThrough;
  assign(zc::mv(destination),
         MirRvalue::extractField(zc::mv(ZC_ASSERT_NONNULL(base)), value.index, value.type),
         initialization, source);
  return true;
}

bool FunctionBuilder::enumConstruction(const hir::HirEnumConstructionExpression& value,
                                       MirPlace destination, MirInitializationKind initialization,
                                       CompactSpan source) {
  auto lastEffectful = value.elements.size();
  while (lastEffectful != 0 &&
         !hasEvaluationEffects(value.elements[lastEffectful - 1].expression)) {
    --lastEffectful;
  }
  zc::Vector<MirNominalAggregateElement> elements(value.elements.size() + 1);
  elements.add(MirNominalAggregateElement{value.variant,
                                          MirOperand::constant(value.tagType, value.tag.clone())});
  for (const auto& field : value.elements) {
    auto argument = operand(field.expression, field.type);
    if (argument == zc::none) return !fallsThrough;
    if ((elements.size() < lastEffectful ||
         ZC_ASSERT_NONNULL(argument).kind() == MirOperandKind::Move) &&
        module.borrows(field.expression) == zc::none) {
      argument = capture(zc::mv(ZC_ASSERT_NONNULL(argument)), field.type, field.sourceSpan);
      if (argument == zc::none) return false;
    }
    elements.add(MirNominalAggregateElement{value.definition, zc::mv(ZC_ASSERT_NONNULL(argument))});
  }
  assign(zc::mv(destination),
         MirRvalue::nominalAggregate(value.definition, value.type, zc::mv(elements)),
         initialization, source);
  return true;
}

}  // namespace zomlang::compiler::mir::detail
