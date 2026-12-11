// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/tuple-projection.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

zc::StringPtr memberName(const ast::Tree& tree, const ast::Node& member) {
  return tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
}

zc::Maybe<const signature::SemanticSignature&> enumSignature(
    zc::ArrayPtr<const signature::SemanticSignature> signatures,
    zc::Maybe<const cross_module::ImportedSignatureView&> imported, identity::DefId definition) {
  for (const auto& signature : signatures) {
    if (signature.definition == definition) return signature;
  }
  ZC_IF_SOME(view, imported) {
    ZC_IF_SOME(signature, view.lookupDefinition(definition)) { return signature; }
    return view.supportDefinition(definition);
  }
  return zc::none;
}

}  // namespace

CheckOutcome BodyCheckingContext::checkTupleProjection(const BodyProductionSite& site,
                                                       TypeHint& producedType) {
  const auto& member = syntaxTree.node(site.node);
  const ast::NodeId object(member.payload.words[ast::kIndexExpressionObjectWord]);
  const auto objectType = typeOf(object);
  if (objectType == zc::none) return rejectUnsupported(site);
  const auto data = lookupTypeData(input, ZC_ASSERT_NONNULL(objectType));
  if (data == zc::none) return rejectUnsupported(site);

  const auto& type = ZC_ASSERT_NONNULL(data);
  const auto selector = ast::tupleProjectionIndex(syntaxTree, site.node);
  const auto indexText = syntaxTree.bigInt(
      ast::BigIntId(syntaxTree.node(selector).payload.words[ast::kIntLiteralValueWord]));
  const auto index = indexText.tryParseAs<uint32_t>();
  if (!type.is<type::semantic::TupleTypeData>() || index == zc::none ||
      ZC_ASSERT_NONNULL(index) >= type.get<type::semantic::TupleTypeData>().elements.size()) {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(checked::CheckerDisplayArgument(checked::LiteralDisplayArg{
            signature::CanonicalConstValue::string(zc::heapArray(indexText.asBytes()))}));
        arguments.add(checked::CheckerDisplayArgument(
            checked::TypeDisplayArg{ZC_ASSERT_NONNULL(objectType), zc::none}));
        zc::Vector<checked::CheckerFailureRef> failures;
        failures.add(checked::CheckerFailureRef{
            checked::CheckerErrorId::MemberNotFound(),
            checked::CheckerDiagnosticStage::Body,
            site.node,
            site.key.sourceSpan.clone(),
            zc::mv(arguments),
            {},
            checked::CheckerDiagnosticProducer::Inference,
            checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
                checked::CheckerRecoveryClass::InvalidOperation, true}),
            checked::CheckerEmitterOrdinal{
                static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body), ordinal,
                site.key.schemaPreorder, 0},
            zc::none});
        return BodyCheckingResult(attachRecoveryLedger(
            checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}}, input, factStoreBrands));
      }
    }
    return rejectUnsupported(site);
  }

  const auto element = ZC_ASSERT_NONNULL(index);
  const auto elementType = type.get<type::semantic::TupleTypeData>().elements[element];
  zc::Vector<checked::PlaceProjection> projections;
  projections.add(checked::PlaceProjection(checked::TupleIndexProjection{element}));
  places.add(checked::PlaceFactMap::Entry{
      site.node,
      checked::CheckedPlaceFact{site.node, checked::PlaceRoot(checked::TemporaryPlaceRoot{object}),
                                zc::mv(projections), elementType, false, true},
      zc::Array<uint8_t>()});
  producedType = elementType;
  return {};
}

CheckOutcome BodyCheckingContext::checkTupleLiteral(const BodyProductionSite& site,
                                                    TypeHint& producedType) {
  const auto& literal = syntaxTree.node(site.node);
  const ast::NodeList elementList{literal.payload.words[ast::kTupleLiteralElemsFirstWord],
                                  literal.payload.words[ast::kTupleLiteralElemsSizeWord]};
  const auto nodes = syntaxTree.list(elementList);
  zc::Vector<identity::SemanticTypeId> types(nodes.size());
  zc::Vector<checked::AggregateElementFact> elements(nodes.size());
  for (uint32_t index = 0; index < nodes.size(); ++index) {
    const auto node = nodes[index];
    const auto type = typeOf(node);
    if (type == zc::none) return rejectUnsupported(site);
    const auto elementType = ZC_ASSERT_NONNULL(type);
    types.add(elementType);
    elements.add(
        checked::AggregateElementFact{node, zc::none, index, elementType, elementType, zc::none});
  }
  producedType =
      internTypeData(input, type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(types)}));
  if (producedType == zc::none) return rejectUnsupported(site);
  aggregates.add(checked::AggregateFactMap::Entry{
      site.node,
      checked::CheckedAggregateFact{site.node, checked::AggregateKind(checked::TupleAggregate{}),
                                    ZC_ASSERT_NONNULL(producedType), zc::mv(elements),
                                    site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});
  return {};
}

zc::Maybe<const signature::SemanticSignature&> enumPayloadConstructor(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    zc::ArrayPtr<const signature::SemanticSignature> signatures,
    zc::Maybe<const cross_module::ImportedSignatureView&> importedSignatures, ast::NodeId node) {
  const auto& tree = boundModule.tree();
  const auto& call = tree.node(node);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (member.payload.words[ast::kMemberExpressionAccessWord] !=
      static_cast<uint32_t>(ast::MemberAccessKind::Qualified)) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  const auto owner = resolvedDefinition(boundModule.bindings(), object);
  if (owner == zc::none) return zc::none;
  const auto signature = enumSignature(signatures, importedSignatures, ZC_ASSERT_NONNULL(owner));
  if (signature == zc::none ||
      !ZC_ASSERT_NONNULL(signature).payload.variant().is<signature::NominalSignature>()) {
    return zc::none;
  }
  const auto& nominal =
      ZC_ASSERT_NONNULL(signature).payload.variant().get<signature::NominalSignature>();
  const auto property = memberName(tree, member);
  for (const auto variant : nominal.variants) {
    ZC_IF_SOME(definition, identities.definition(variant)) {
      if (definition.record().name() != property) continue;
    } else {
      continue;
    }
    ZC_IF_SOME(variantSignature, enumSignature(signatures, importedSignatures, variant)) {
      const auto& payload = variantSignature.payload.variant();
      if (payload.is<signature::EnumVariantSignature>() &&
          !payload.get<signature::EnumVariantSignature>().payload.empty()) {
        return variantSignature;
      }
    }
    break;
  }
  return zc::none;
}

zc::Maybe<EnumVariantConstructionShape> enumVariantConstructionShape(const BodyCheckingInput& input,
                                                                     ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto constructor =
      enumPayloadConstructor(input.boundModule, input.identities, input.signatureFacts.signatures(),
                             input.importedSignatures, node);
  if (constructor == zc::none) return zc::none;
  const auto& signature = ZC_ASSERT_NONNULL(constructor);
  const auto& variant = signature.payload.variant().get<signature::EnumVariantSignature>();
  const ast::NodeId callee(tree.node(node).payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeId owner(tree.node(callee).payload.words[ast::kMemberExpressionObjectWord]);
  const auto enumDefinition =
      ZC_ASSERT_NONNULL(resolvedDefinition(input.boundModule.bindings(), owner));
  const auto type = internTypeData(
      input, type::semantic::TypeData(type::semantic::NominalTypeData{enumDefinition, {}}));
  const auto discriminant = resolvedVariantDiscriminant(variant.discriminant);
  if (type == zc::none || discriminant == zc::none) return zc::none;
  zc::Vector<identity::SemanticTypeId> payload(variant.payload.size());
  payload.addAll(variant.payload.asPtr());
  return EnumVariantConstructionShape{ZC_ASSERT_NONNULL(type), enumDefinition, signature.definition,
                                      ZC_ASSERT_NONNULL(discriminant), zc::mv(payload)};
}

CheckOutcome BodyCheckingContext::checkEnumVariantConstruction(const BodyProductionSite& site,
                                                               TypeHint& producedType) {
  const auto shape = enumVariantConstructionShape(input, site.node);
  if (shape == zc::none) return rejectUnsupported(site);
  const auto& value = ZC_ASSERT_NONNULL(shape);
  const auto& call = syntaxTree.node(site.node);
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  const auto nodes = syntaxTree.list(arguments);
  if (auto result = checkExactArguments(site, nodes, value.payload.asPtr()); !result.matched()) {
    return result;
  }

  const auto discriminantType = internPrimitiveKind(input, type::semantic::PrimitiveKind::I32);
  if (discriminantType == zc::none) {
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  const auto tagType = ZC_ASSERT_NONNULL(discriminantType);
  auto magnitude = signature::CanonicalInteger::fromScalar(signature::IntegerSign::NonNegative,
                                                           value.discriminant);
  literals.add(checked::LiteralFactMap::Entry{
      site.node,
      checked::CheckedLiteralFact{site.node,
                                  signature::CanonicalConstValue::integer(zc::mv(magnitude)),
                                  tagType, site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});

  zc::Vector<checked::AggregateElementFact> elements(nodes.size() + 1);
  elements.add(
      checked::AggregateElementFact{site.node, value.variant, 0, tagType, tagType, zc::none});
  for (size_t index = 0; index < nodes.size(); ++index) {
    elements.add(checked::AggregateElementFact{
        nodes[index], value.enumDefinition, static_cast<uint32_t>(index + 1), value.payload[index],
        value.payload[index], zc::none});
  }
  aggregates.add(checked::AggregateFactMap::Entry{
      site.node,
      checked::CheckedAggregateFact{
          site.node, checked::AggregateKind(checked::NominalAggregate{value.enumDefinition}),
          value.enumType, zc::mv(elements), site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});
  producedType = value.enumType;
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
