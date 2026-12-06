// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/hir/build/collect-callable-body-internal.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectEnumReturn() {
  // Single-statement enum construction return: `return Result::Ok(41);`.
  // The body checker produces an aggregate fact for the construction;
  // build the HirNominalAggregateExpression wired directly to the return
  // value (no intermediate local).
  auto aggregateIndex = context.facts.aggregates().indexOf(shape.value);
  if (aggregateIndex == zc::none) { return missingFact(); }
  size_t aggregateSlot = 0;
  ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
  const auto& sourceAggregate = context.facts.aggregates().entries()[aggregateSlot].value;
  if (sourceAggregate.node != shape.value ||
      !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
      sourceAggregate.resultType != valueType ||
      !context.spanMatches(sourceAggregate.sourceSpan, valueSpanValue)) {
    return invalidFact();
  }
  zc::Vector<HirNominalAggregateElement> elements;
  for (const auto& sourceElement : sourceAggregate.elements) {
    if (sourceElement.field == zc::none ||
        sourceElement.sourceType != sourceElement.destinationType ||
        sourceElement.adjustment != zc::none) {
      return invalidFact();
    }
    auto elementLiteral = context.facts.literals().indexOf(sourceElement.sourceNode);
    auto elementSpan = context.compactRange(tree.node(sourceElement.sourceNode).range);
    if (elementLiteral == zc::none || elementSpan == zc::none) { return missingFact(); }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
    const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
    if (literalFact.type != sourceElement.destinationType ||
        !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
      return invalidFact();
    }
    ZC_IF_SOME(field, sourceElement.field) {
      elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                              literalFact.literal.clone(),
                                              ZC_ASSERT_NONNULL(elementSpan)});
    }
  }
  aggregate = HirNominalAggregateExpression{
      HirNodeId(),
      sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
      valueType,
      zc::mv(elements),
      HirValueCategory::Value,
      valueSpanValue};
  aggregateIsEnumConstruction = true;
  return zc::none;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectAggregateReturn() {
  // Single-statement aggregate construction return:
  // `fn f() -> dyn I { return P { ..constants.. }; }`. The body checker
  // produces an aggregate fact for the construction and a DynErase
  // coercion from the concrete type to the existential return type.
  // Build the HirNominalAggregateExpression and attach a
  // HirErasureRecord to the function declaration.
  auto aggregateIndex = context.facts.aggregates().indexOf(shape.value);
  if (aggregateIndex == zc::none) { return missingFact(); }
  size_t aggregateSlot = 0;
  ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
  const auto& sourceAggregate = context.facts.aggregates().entries()[aggregateSlot].value;
  if (sourceAggregate.node != shape.value ||
      !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
      sourceAggregate.resultType != valueType ||
      !context.spanMatches(sourceAggregate.sourceSpan, valueSpanValue)) {
    return invalidFact();
  }
  zc::Vector<HirNominalAggregateElement> elements;
  for (const auto& sourceElement : sourceAggregate.elements) {
    if (sourceElement.field == zc::none) { return invalidFact(); }
    auto elementSpan = context.compactRange(tree.node(sourceElement.sourceNode).range);
    if (elementSpan == zc::none) { return missingFact(); }
    zc::Maybe<HirErasureRecord> elementErasure;
    zc::Vector<HirConcreteAggregateElement> concreteElements;
    zc::Maybe<checker::checked::CanonicalConstValue> elementValue;
    if (sourceElement.sourceType != sourceElement.destinationType) {
      // DynErase element: a concrete value erased to an existential
      // field type. The adjustment carries the witness-backed coercion.
      if (sourceElement.adjustment == zc::none ||
          !isSingleDynEraseAdjustment(ZC_ASSERT_NONNULL(sourceElement.adjustment))) {
        return invalidFact();
      }
      const auto& adj = ZC_ASSERT_NONNULL(sourceElement.adjustment);
      if (adj.site != checker::checked::CoercionSite::AggregateField ||
          adj.source != sourceElement.sourceType ||
          adj.destination != sourceElement.destinationType) {
        return invalidFact();
      }
      const auto& eraseStep = adj.steps[0].variant().get<checker::checked::DynEraseStep>();
      // Look up the inner aggregate fact (the concrete value's own
      // aggregate) so the MIR builder can construct the concrete
      // temporary without the semantic type store.
      auto innerIdx = context.facts.aggregates().indexOf(sourceElement.sourceNode);
      if (innerIdx == zc::none) { return missingFact(); }
      size_t innerSlot = 0;
      ZC_IF_SOME(index, innerIdx) { innerSlot = index; }
      const auto& inner = context.facts.aggregates().entries()[innerSlot].value;
      if (!inner.kind.variant().is<checker::checked::NominalAggregate>()) { return invalidFact(); }
      const auto& innerNominal = inner.kind.variant().get<checker::checked::NominalAggregate>();
      elementErasure = HirErasureRecord{adj.source, adj.destination, eraseStep.impl,
                                        eraseStep.interface.interface, innerNominal.definition};
      for (const auto& ie : inner.elements) {
        auto litIdx = context.facts.literals().indexOf(ie.sourceNode);
        if (litIdx == zc::none) { return missingFact(); }
        size_t litSlot = 0;
        ZC_IF_SOME(index, litIdx) { litSlot = index; }
        const auto& lit = context.facts.literals().entries()[litSlot].value;
        ZC_IF_SOME(f, ie.field) {
          concreteElements.add(HirConcreteAggregateElement{f, lit.type, lit.literal.clone()});
        }
      }
      elementValue = checker::checked::CanonicalConstValue::null();
    } else {
      if (sourceElement.adjustment != zc::none) { return invalidFact(); }
      auto elementLiteral = context.facts.literals().indexOf(sourceElement.sourceNode);
      if (elementLiteral == zc::none) { return missingFact(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
      const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
      if (literalFact.type != sourceElement.destinationType ||
          !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
        return invalidFact();
      }
      elementValue = literalFact.literal.clone();
    }
    ZC_IF_SOME(field, sourceElement.field) {
      elements.add(HirNominalAggregateElement{
          field, sourceElement.destinationType, zc::mv(ZC_ASSERT_NONNULL(elementValue)),
          ZC_ASSERT_NONNULL(elementSpan), zc::mv(elementErasure), zc::mv(concreteElements)});
    }
  }
  aggregate = HirNominalAggregateExpression{
      HirNodeId(),
      sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
      valueType,
      zc::mv(elements),
      HirValueCategory::Value,
      valueSpanValue};
  // Only existential returns require a return-site DynErase coercion.
  // Concrete aggregate returns (e.g. Zoo containing an erased field)
  // carry per-field erasures on the elements themselves.
  if (isExistentialSemanticType(context.checkedTypes, resultType)) {
    auto coercionIndex = context.facts.coercions().indexOf(shape.value);
    if (coercionIndex == zc::none) { return missingFact(); }
    size_t coercionSlot = 0;
    ZC_IF_SOME(index, coercionIndex) { coercionSlot = index; }
    const auto& coercion = context.facts.coercions().entries()[coercionSlot].value;
    if (!isSingleDynEraseAdjustment(coercion) ||
        coercion.site != checker::checked::CoercionSite::Return || coercion.source != valueType ||
        coercion.destination != resultType) {
      return invalidFact();
    }
    const auto& eraseStep = coercion.steps[0].variant().get<checker::checked::DynEraseStep>();
    returnErasure = HirErasureRecord{coercion.source, coercion.destination, eraseStep.impl,
                                     eraseStep.interface.interface};
  }
  return zc::none;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectValueFacts() {
  if (shape.returnsEnumConstruction) return collectEnumReturn();
  if (shape.returnsAggregateConstruction) return collectAggregateReturn();
  if (shape.returnsLiteralStringConcat) {
    literal = context.lowerLiteralConcatenation(shape.value, valueType);
    if (literal == zc::none) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     context.sourceFiles.expand(valueSpanValue));
    }
  } else if (shape.returnsLiteralFloatCast) {
    literal = context.lowerLiteralFloatCast(shape.value, valueType);
    if (literal == zc::none) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     context.sourceFiles.expand(valueSpanValue));
    }
  } else if (isScalarLiteral(tree.node(shape.value).kind)) {
    auto literalIndex = context.facts.literals().indexOf(shape.value);
    if (literalIndex == zc::none) { return missingFact(); }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& sourceLiteral = context.facts.literals().entries()[literalSlot].value;
    if (sourceLiteral.type != valueType ||
        !context.spanMatches(sourceLiteral.sourceSpan, valueSpanValue)) {
      return invalidFact();
    }
    literal = sourceLiteral.literal.clone();
    returnsStaticLength = shape.returnsStaticLength;
  } else if (shape.returnsRawDereference)
    return collectRawPointerReturn();
  else if (!shape.isForLoopAccumulator && !shape.isNestedForLoopAccumulator &&
           !shape.isForInLoopAccumulator &&
           tree.node(shape.value).kind == ast::SyntaxKind::IdentExpr) {
    auto parameter = resolvedCallableParameter(context.bound.bindings(), shape.value);
    if (parameter == zc::none) { return missingFact(); }
    ZC_IF_SOME(handle, parameter) {
      auto authority = context.registries.callableParameter(handle);
      if (authority == zc::none) { return missingFact(); }
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key() && candidate.type == valueType) { matches = true; }
        }
        if (!matches) { return invalidFact(); }
        parameterReference = HirParameterReferenceExpression{
            HirNodeId(), entry.key().clone(), valueType, HirValueCategory::Place, valueSpanValue};
      }
    }
  } else if (shape.returnsParameterField)
    return collectParameterFieldReturn();
  else if (shape.returnsReceiverField)
    return collectReceiverFieldReturn();
  else if (shape.returnsReceiverSelfCall)
    return collectReceiverSelfCall();
  else if (shape.returnsReceiverFieldArithmetic)
    return collectReceiverFieldArithmetic();
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
