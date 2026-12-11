// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"

namespace zomlang::compiler::mir::detail {

bool FunctionBuilder::tupleAggregate(const hir::HirTupleAggregateExpression& value,
                                     MirPlace destination, MirInitializationKind initialization,
                                     CompactSpan source) {
  auto lastEffectful = value.elements.size();
  while (lastEffectful != 0 && !hasEvaluationEffects(value.elements[lastEffectful - 1])) {
    --lastEffectful;
  }
  zc::Vector<MirOperand> elements(value.elements.size());
  for (const auto node : value.elements) {
    const auto type = expressionType(node);
    auto element = operand(node, type);
    if (element == zc::none) return !fallsThrough;
    if ((elements.size() + 1 < lastEffectful ||
         ZC_ASSERT_NONNULL(element).kind() == MirOperandKind::Move) &&
        module.borrows(node) == zc::none) {
      element = capture(zc::mv(ZC_ASSERT_NONNULL(element)), type, span(node));
      if (element == zc::none) return false;
    }
    elements.add(zc::mv(ZC_ASSERT_NONNULL(element)));
  }
  assign(zc::mv(destination), MirRvalue::tupleAggregate(value.type, zc::mv(elements)),
         initialization, source);
  return true;
}

bool FunctionBuilder::tupleProjection(const hir::HirTupleProjectionExpression& value,
                                      MirPlace destination, MirInitializationKind initialization,
                                      CompactSpan source) {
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
