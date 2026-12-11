// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

ArrayLiteralBuildResult buildArrayLiteral(
    const BodyCheckingInput& input, ast::NodeId node, TypeHint expectedType,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  const auto& literal = tree.node(node);
  const ast::NodeList elementList{literal.payload.words[ast::kArrayLiteralElemsFirstWord],
                                  literal.payload.words[ast::kArrayLiteralElemsSizeWord]};
  const auto nodes = tree.list(elementList);

  zc::Maybe<type::semantic::FixedArrayTypeData> array;
  ZC_IF_SOME(annotation, expectedType) {
    ZC_IF_SOME(data, lookupTypeData(input, annotation)) {
      if (data.is<type::semantic::SliceTypeData>()) return UnsupportedArrayLiteral{};
      if (data.is<type::semantic::FixedArrayTypeData>()) {
        array = data.get<type::semantic::FixedArrayTypeData>();
      }
    }
  }
  TypeHint elementType;
  ZC_IF_SOME(fixed, array) { elementType = fixed.element; }
  zc::Vector<checked::AggregateElementFact> elements(nodes.size());
  for (uint32_t index = 0; index < nodes.size(); ++index) {
    const auto element = nodes[index];
    const auto type = factEntry(nodeTypes, element);
    if (type == zc::none) return UnsupportedArrayLiteral{};
    const auto actual = ZC_ASSERT_NONNULL(type).value;
    if (elementType == zc::none) elementType = actual;
    if (actual != ZC_ASSERT_NONNULL(elementType)) {
      return ArrayLiteralElementMismatch{element, index, ZC_ASSERT_NONNULL(elementType), actual};
    }
    elements.add(checked::AggregateElementFact{element, zc::none, index, actual, actual, zc::none});
  }

  ZC_IF_SOME(fixed, array) {
    const auto type = ZC_ASSERT_NONNULL(expectedType);
    if (fixed.length != elementList.size) {
      return ArrayLiteralLengthMismatch{type, fixed.element, elementList.size};
    }
    return ArrayLiteralShape{type, fixed.element, zc::mv(elements)};
  }
  ZC_IF_SOME(element, elementType) {
    ZC_IF_SOME(type,
               internTypeData(input, type::semantic::TypeData(type::semantic::FixedArrayTypeData{
                                         element, elementList.size}))) {
      return ArrayLiteralShape{type, element, zc::mv(elements)};
    }
  }
  return UnsupportedArrayLiteral{};
}

}  // namespace

CheckOutcome BodyCheckingContext::checkArrayLiteral(const BodyProductionSite& site,
                                                    TypeHint expectedType, TypeHint& producedType) {
  auto result = buildArrayLiteral(input, site.node, expectedType, nodeTypes.asPtr());
  if (result.is<UnsupportedArrayLiteral>()) return rejectUnsupported(site);
  if (result.is<ArrayLiteralShape>()) {
    auto& value = result.get<ArrayLiteralShape>();
    aggregates.add(checked::AggregateFactMap::Entry{
        site.node,
        checked::CheckedAggregateFact{site.node, checked::AggregateKind(checked::ArrayAggregate{}),
                                      value.type, zc::mv(value.elements),
                                      site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
    producedType = value.type;
    return {};
  }
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      if (result.is<ArrayLiteralElementMismatch>()) {
        const auto& mismatch = result.get<ArrayLiteralElementMismatch>();
        ZC_IF_SOME(elementSite, siteFor(mismatch.element)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectArrayElementTypeMismatch(elementSite, ownerOrdinal, mismatch), input,
              factStoreBrands));
        }
      } else {
        const auto& mismatch = result.get<ArrayLiteralLengthMismatch>();
        auto actual =
            internTypeData(input, type::semantic::TypeData(type::semantic::FixedArrayTypeData{
                                      mismatch.elementType, mismatch.actualLength}));
        ZC_IF_SOME(actualType, actual) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectTypeMismatch(site, ownerOrdinal, mismatch.expected, actualType), input,
              factStoreBrands));
        }
      }
    }
  }
  return BodyCheckingResult(rejectInvariant(
      signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
      zc::none, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate)));
}

}  // namespace zomlang::compiler::checker::body::detail
