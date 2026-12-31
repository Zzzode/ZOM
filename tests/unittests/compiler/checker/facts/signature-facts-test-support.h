// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/type/core-distribution.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/encoding.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::signature {
namespace test {

using namespace tests::test_identity_detail;

inline bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

class PatternAuthorityFixture final {
public:
  PatternAuthorityFixture()
      : session(R"zom(class RecoveryOwner {}
interface PatternInterface { type Associated; }
class PatternNominal {}
interface PatternMarker {}
fn PatternGeneric<T>(value: T) {}
)zom"_zc) {
    const auto& inventory = userBoundModule().definitions();
    interfaceDefinition = findDefinition(inventory, "PatternInterface"_zc);
    nominalDefinition = findDefinition(inventory, "PatternNominal"_zc);
    markerDefinition = findDefinition(inventory, "PatternMarker"_zc);
    genericDefinition = findDefinition(inventory, "PatternGeneric"_zc);
    associatedDefinition = findDefinition(inventory, "Associated"_zc);
    genericParameterKey =
        zc::heap<identity::GenericParameterKey>(findGenericParameter(inventory, genericDefinition));
    registries = zc::heap<CheckerIdentityAuthority>(session.identityAuthority().clone());
  }

  const CheckerIdentityAuthority& identities() const { return *registries; }
  identity::DefId definition(identity::DefinitionKind kind) const {
    switch (kind) {
      case identity::DefinitionKind::Class:
        return nominalDefinition;
      case identity::DefinitionKind::Interface:
        return interfaceDefinition;
      case identity::DefinitionKind::AssociatedType:
        return associatedDefinition;
      case identity::DefinitionKind::TypeAlias:
        return markerDefinition;
      default:
        ZC_FAIL_REQUIRE("missing pattern authority definition kind");
    }
  }
  identity::DefId interface() const noexcept { return interfaceDefinition; }
  identity::DefId nominal() const noexcept { return nominalDefinition; }
  identity::DefId marker() const noexcept { return markerDefinition; }
  identity::DefId associated() const noexcept { return associatedDefinition; }
  const identity::GenericParameterKey& genericParameter() const noexcept {
    return *genericParameterKey;
  }

  zc::Own<CheckerIdentityAuthority> registries;

private:
  const checker::CheckerBoundModuleView& userBoundModule() const {
    auto module = session.identityAuthority().boundModule(session.module());
    ZC_REQUIRE(module != zc::none);
    return ZC_REQUIRE_NONNULL(module);
  }

  static identity::DefId findDefinition(const binder::ImmutableDefinitionInventory& inventory,
                                        zc::StringPtr name) {
    for (const auto& definition : inventory.definitions()) {
      if (definition.record.name() == name) { return definition.definition; }
    }
    ZC_FAIL_REQUIRE("missing pattern authority definition");
  }

  static identity::GenericParameterKey findGenericParameter(
      const binder::ImmutableDefinitionInventory& inventory, identity::DefId owner) {
    auto ownerEntry = inventory.definition(owner);
    ZC_REQUIRE(ownerEntry != zc::none);
    ZC_IF_SOME(definition, ownerEntry) {
      for (const auto& parameter : inventory.genericParameters()) {
        auto parameterOwner = parameter.record.owner().definitionKey();
        ZC_IF_SOME(expected, parameterOwner) {
          if (expected == definition.key()) { return parameter.key.clone(); }
        }
      }
    }
    ZC_FAIL_REQUIRE("missing pattern authority generic parameter");
  }

  tests::checker_fixture::CheckerAuthoritySession session;
  identity::DefId interfaceDefinition;
  identity::DefId nominalDefinition;
  identity::DefId markerDefinition;
  identity::DefId genericDefinition;
  identity::DefId associatedDefinition;
  zc::Own<identity::GenericParameterKey> genericParameterKey;
};

struct DefinitionFixture final {
  identity::DefinitionKind kind;
  identity::DefinitionKey key;
  identity::DefId id;
};

class SignatureFixture final {
public:
  SignatureFixture()
      : session(R"zom(class RecoveryOwner {}
fn signature0(value: unit) -> unit {}
class Signature1 {}
interface Signature2 { type Signature4; }
alias Signature3 = unit;
enum SignatureEnum { Signature5 }
const SIGNATURE6: unit = ();
)zom"_zc) {
    const auto& inventory = boundModule().definitions();
    definitions.add(findDefinition(inventory, identity::DefinitionKind::Function, "signature0"_zc));
    definitions.add(findDefinition(inventory, identity::DefinitionKind::Class, "Signature1"_zc));
    definitions.add(
        findDefinition(inventory, identity::DefinitionKind::Interface, "Signature2"_zc));
    definitions.add(
        findDefinition(inventory, identity::DefinitionKind::TypeAlias, "Signature3"_zc));
    definitions.add(
        findDefinition(inventory, identity::DefinitionKind::AssociatedType, "Signature4"_zc));
    definitions.add(
        findDefinition(inventory, identity::DefinitionKind::EnumVariant, "Signature5"_zc));
    definitions.add(findDefinition(inventory, identity::DefinitionKind::Constant, "SIGNATURE6"_zc));
    callableParameterKey = zc::heap<identity::CallableParameterKey>(
        findCallableParameter(inventory, definition(identity::DefinitionKind::Function)));

    auto canonical = session.semanticTypes().canonicalizeClosed(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Unit}));
    ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
    auto interned =
        session.semanticTypes().intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
    unitType = interned.get<type::SemanticTypeInterned>().id;

    zc::Vector<zc::ArrayPtr<const uint8_t>> noShapeRecords;
    auto shapeRevisionValue = MarkerShapeInventoryRevision::computeFramed(
        boundModule().semanticFingerprint().digest(), noShapeRecords.asPtr());
    ZC_REQUIRE(shapeRevisionValue != zc::none);
    ZC_IF_SOME(value, shapeRevisionValue) {
      shapeRevision = zc::heap<MarkerShapeInventoryRevision>(zc::mv(value));
    }
    const auto configuration = MarkerPolicyConfiguration::explicitOnly();
    auto policyRevisionValue = MarkerPolicyRegistryRevision::computeFramed(
        boundModule().semanticFingerprint().digest(), configuration.revision(), *shapeRevision,
        noShapeRecords.asPtr());
    ZC_REQUIRE(policyRevisionValue != zc::none);
    ZC_IF_SOME(value, policyRevisionValue) {
      policyRevision = zc::heap<MarkerPolicyRegistryRevision>(zc::mv(value));
    }
  }

  identity::DefId definition(identity::DefinitionKind kind) const {
    for (const auto& value : definitions) {
      if (value.kind == kind) return value.id;
    }
    ZC_FAIL_REQUIRE("missing signature-facts definition fixture");
  }

  identity::SourceSpan span() const { return session.span(0, 1); }

  const identity::CallableParameterKey& callableParameter() const { return *callableParameterKey; }

  SemanticSignature functionSignature(zc::StringPtr parameterLabel, bool hasDefault,
                                      identity::SemanticTypeId success,
                                      zc::Maybe<IntrinsicDeclaration> intrinsic = zc::none) const {
    zc::Vector<GenericParameterSignature> functionGenerics;
    zc::Maybe<ReceiverSignature> noReceiver;
    zc::Vector<ParameterSignature> functionParameters;
    functionParameters.add(ParameterSignature{callableParameter().clone(),
                                              scalar<identity::SemanticIdentifier>(parameterLabel),
                                              unitType, ParameterMode::Value, hasDefault});
    zc::Maybe<identity::SemanticTypeId> noRaises;
    zc::Maybe<ExternAbi> noAbi;
    return SemanticSignature{
        definition(identity::DefinitionKind::Function),
        identity::DefinitionKind::Function,
        SignatureScope(ModuleDefinitionSignatureScope{}),
        zc::Vector<SignatureModifier>(),
        zc::Vector<NormalizedAttributeFact>(),
        SemanticSignaturePayload(CallableSignature{
            zc::mv(functionGenerics), zc::mv(noReceiver), zc::mv(functionParameters), success,
            zc::mv(noRaises), zc::mv(noAbi), zc::mv(intrinsic)}),
        span()};
  }

  /// \brief A function signature carrying an intrinsic role, used to prove the
  /// trailing intrinsic field participates in the produce/verify codec symmetry.
  SemanticSignature intrinsicFunctionSignature(ast::CoreIntrinsicRole role) const {
    return functionSignature("value"_zc, false, unitType,
                             IntrinsicDeclaration{role, source::SourceRange{}});
  }

  SemanticSignature interfaceSignature(bool markerOnly) const {
    return SemanticSignature{
        definition(identity::DefinitionKind::Interface),
        identity::DefinitionKind::Interface,
        SignatureScope(ModuleDefinitionSignatureScope{}),
        zc::Vector<SignatureModifier>(),
        zc::Vector<NormalizedAttributeFact>(),
        SemanticSignaturePayload(InterfaceSignature{
            zc::Vector<GenericParameterSignature>(), zc::Vector<InterfaceInstantiation>(),
            zc::Vector<identity::DefId>(), zc::Vector<identity::DefId>(), markerOnly,
            zc::Vector<ObjectSafetyCause>()}),
        span()};
  }

  SemanticSignature enumVariantSignature(EnumVariantDiscriminant discriminant) const {
    return SemanticSignature{
        definition(identity::DefinitionKind::EnumVariant),
        identity::DefinitionKind::EnumVariant,
        SignatureScope(EnclosedSignatureScope{definition(identity::DefinitionKind::Class)}),
        zc::Vector<SignatureModifier>(),
        zc::Vector<NormalizedAttributeFact>(),
        SemanticSignaturePayload(
            EnumVariantSignature{zc::Vector<identity::SemanticTypeId>(), zc::mv(discriminant)}),
        span()};
  }

  zc::Vector<SemanticSignature> completeSignatures() const {
    zc::Vector<SemanticSignature> result;
    result.add(functionSignature("value"_zc, false, unitType));

    zc::Maybe<identity::SemanticTypeId> noBase;
    result.add(SemanticSignature{
        definition(identity::DefinitionKind::Class), identity::DefinitionKind::Class,
        SignatureScope(ModuleDefinitionSignatureScope{}), zc::Vector<SignatureModifier>(),
        zc::Vector<NormalizedAttributeFact>(),
        SemanticSignaturePayload(
            NominalSignature{zc::Vector<GenericParameterSignature>(), zc::mv(noBase),
                             zc::Vector<InterfaceInstantiation>(), zc::Vector<identity::DefId>(),
                             zc::Vector<identity::DefId>(), zc::Vector<identity::DefId>(),
                             zc::Vector<identity::DefId>()}),
        span()});

    result.add(interfaceSignature(false));

    result.add(SemanticSignature{
        definition(identity::DefinitionKind::TypeAlias), identity::DefinitionKind::TypeAlias,
        SignatureScope(ModuleDefinitionSignatureScope{}), zc::Vector<SignatureModifier>(),
        zc::Vector<NormalizedAttributeFact>(),
        SemanticSignaturePayload(
            TypeAliasSignature{zc::Vector<GenericParameterSignature>(), unitType}),
        span()});

    zc::Maybe<identity::SemanticTypeId> noDefault;
    result.add(SemanticSignature{
        definition(identity::DefinitionKind::AssociatedType),
        identity::DefinitionKind::AssociatedType,
        SignatureScope(EnclosedSignatureScope{definition(identity::DefinitionKind::Interface)}),
        zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
        SemanticSignaturePayload(AssociatedTypeSignature{
            zc::Vector<GenericParameterSignature>(), zc::Vector<InterfaceInstantiation>(),
            zc::Vector<identity::DefId>(), zc::mv(noDefault)}),
        span()});

    // Signature5 is the only variant of SignatureEnum, so the declaring module
    // resolves its discriminant to the zero-based source index 0.
    result.add(enumVariantSignature(EnumVariantDiscriminant{
        CanonicalInteger{IntegerSign::NonNegative, zc::heapArray<uint8_t>(0)}, false}));

    zc::Maybe<CanonicalConstValue> constantValue = CanonicalConstValue::integer(
        CanonicalInteger{IntegerSign::NonNegative, zc::heapArray<uint8_t>(0)});
    zc::Maybe<ExternAbi> noValueAbi;
    result.add(SemanticSignature{
        definition(identity::DefinitionKind::Constant), identity::DefinitionKind::Constant,
        SignatureScope(ModuleDefinitionSignatureScope{}), zc::Vector<SignatureModifier>(),
        zc::Vector<NormalizedAttributeFact>(),
        SemanticSignaturePayload(ValueSignature{unitType, Mutability::Const, true,
                                                zc::mv(constantValue), zc::mv(noValueAbi),
                                                zc::none}),
        span()});
    for (size_t index = 1; index < result.size(); ++index) {
      auto current = zc::mv(result[index]);
      size_t insertion = index;
      while (insertion > 0) {
        auto currentKey = session.identityAuthority().definition(current.definition);
        auto previousKey = session.identityAuthority().definition(result[insertion - 1].definition);
        ZC_REQUIRE(currentKey != zc::none);
        ZC_REQUIRE(previousKey != zc::none);
        bool currentBeforePrevious = false;
        ZC_IF_SOME(left, currentKey) {
          ZC_IF_SOME(right, previousKey) {
            currentBeforePrevious = lessBytes(left.key().bytes(), right.key().bytes());
          }
        }
        if (!currentBeforePrevious) break;
        result[insertion] = zc::mv(result[insertion - 1]);
        --insertion;
      }
      result[insertion] = zc::mv(current);
    }
    return result;
  }

  zc::Vector<SignatureDefinitionRequirement> requirements(
      zc::ArrayPtr<const SemanticSignature> signatures) const {
    zc::Vector<SignatureDefinitionRequirement> result;
    for (const auto& signature : signatures) {
      auto record = SignatureFactsCanonicalCodec::encodeSignature(
          signature, boundModule().module(), session.identityAuthority(), session.semanticTypes());
      ZC_REQUIRE(record != zc::none);
      ZC_IF_SOME(bytes, record) {
        result.add(SignatureDefinitionRequirement{signature.definition, signature.definitionKind,
                                                  zc::mv(bytes)});
      }
    }
    return result;
  }

  SignatureFactsCandidate candidate(zc::Vector<SemanticSignature>&& signatures) const {
    return SignatureFactsCandidate{session.semanticContext(),
                                   boundModule().semanticFingerprint(),
                                   boundModule().module(),
                                   boundModule().parsedModule().contentDigest(),
                                   boundModule().parsedModule().receipt(),
                                   boundModule().bindingSurface().revision(),
                                   *policyRevision,
                                   zc::mv(signatures),
                                   zc::Vector<ImplHead>(),
                                   zc::Vector<MarkerFact>()};
  }

  SignatureFactsVerificationResult verifyAgainst(
      SignatureFactsCandidate&& candidate, zc::ArrayPtr<const SemanticSignature> recordSignatures,
      zc::ArrayPtr<const SemanticSignature> censusSignatures) const {
    auto expected = requirements(recordSignatures);
    zc::Vector<SignatureDefinitionCensusEntry> sourceSignatureCensus;
    for (const auto& signature : censusSignatures) {
      sourceSignatureCensus.add(
          SignatureDefinitionCensusEntry{signature.definition, signature.definitionKind});
    }
    zc::Vector<ImplAuthorityCensusEntry> sourceImplCensus;
    zc::Vector<ImplHeadRequirement> noImpls;
    zc::Vector<MarkerFactRequirement> noMarkers;
    return SignatureFactsVerifier::verify(
        zc::mv(candidate),
        SignatureFactsVerificationInput{
            session.semanticContext(), boundModule().semanticFingerprint(), boundModule().module(),
            boundModule().parsedModule().source(), boundModule().parsedModule().contentDigest(),
            boundModule().parsedModule().receipt(), boundModule().bindingSurface().revision(),
            *policyRevision, sourceSignatureCensus.asPtr(), sourceImplCensus.asPtr(),
            expected.asPtr(), noImpls.asPtr(), noMarkers.asPtr(), session.semanticTypes(),
            session.identityAuthority(), &boundModule().tree(), &boundModule().definitions()});
  }

  SignatureFactsVerificationResult verify(SignatureFactsCandidate&& candidate) const {
    auto expectedSignatures = completeSignatures();
    return verifyAgainst(zc::mv(candidate), expectedSignatures.asPtr(), expectedSignatures.asPtr());
  }

  tests::checker_fixture::CheckerAuthoritySession session;
  identity::SemanticTypeId unitType;
  zc::Vector<DefinitionFixture> definitions;
  zc::Own<identity::CallableParameterKey> callableParameterKey;
  zc::Own<MarkerShapeInventoryRevision> shapeRevision;
  zc::Own<MarkerPolicyRegistryRevision> policyRevision;

private:
  const checker::CheckerBoundModuleView& boundModule() const { return session.boundModule(); }

  static DefinitionFixture findDefinition(const binder::ImmutableDefinitionInventory& inventory,
                                          identity::DefinitionKind kind, zc::StringPtr name) {
    for (const auto& entry : inventory.definitions()) {
      if (entry.record.kind() == kind && entry.record.name() == name) {
        return DefinitionFixture{kind, entry.key.clone(), entry.definition};
      }
    }
    ZC_FAIL_REQUIRE("missing signature-facts definition fixture");
  }

  static identity::CallableParameterKey findCallableParameter(
      const binder::ImmutableDefinitionInventory& inventory, identity::DefId owner) {
    auto ownerDefinition = inventory.definition(owner);
    ZC_REQUIRE(ownerDefinition != zc::none);
    ZC_IF_SOME(definition, ownerDefinition) {
      for (const auto& parameter : inventory.callableParameters()) {
        if (parameter.record.owner() == definition.key()) { return parameter.key.clone(); }
      }
    }
    ZC_FAIL_REQUIRE("missing signature-facts callable parameter fixture");
  }
};

// Drives the production SignatureFactsBuilder over a real source module and
// exposes the published facts. The declared-field tests use a struct whose
// field names make the canonical digest order differ from source order; the
// enum tests use a variant list with the same property. Both refuse to pass
// unless that reordering actually happens, so they stay falsifiable rather than
// trivially green.
class SourceFactsFixture final {
public:
  explicit SourceFactsFixture(zc::StringPtr sourceText, bool builtinMarkers = false)
      : session(sourceText) {
    const auto& identities = session.identityAuthority();
    zc::Vector<ownership::AdmittedBoundModule> admitted(identities.modules().size());
    zc::Vector<MarkerShapeModuleInput> shapeInputs(identities.modules().size());
    zc::Maybe<size_t> userIndex;
    for (size_t index = 0; index < identities.modules().size(); ++index) {
      const auto& candidate = identities.modules()[index];
      auto admission = ownership::SurfaceAdmissionBuilder::admit(candidate.retain());
      ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
      admitted.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
      shapeInputs.add(MarkerShapeModuleInput{admitted.back()});
      if (candidate.module() == session.module()) { userIndex = index; }
    }
    ZC_REQUIRE(userIndex != zc::none);

    auto shapeResult =
        MarkerShapeInventoryBuilder::build(session.semanticContext(), identities.fingerprint(),
                                           session.module(), shapeInputs.asPtr(), identities);
    ZC_REQUIRE(shapeResult.is<VerifiedMarkerShapeInventory>());
    shapes = zc::heap<VerifiedMarkerShapeInventory>(
        zc::mv(shapeResult).get<VerifiedMarkerShapeInventory>());

    auto configuration = MarkerPolicyConfiguration::explicitOnly();
    zc::Vector<identity::ModuleId> authorizedPreludeModules;
    identity::DefId copyMarker;
    identity::DefId linearMarker;
    if (builtinMarkers) {
      auto standardMarkers = driver::core_library_test::standardMarkerAuthority(
          identities, session.semanticContext(), identities.fingerprint().clone());
      ZC_REQUIRE(standardMarkers != zc::none);
      copyMarker =
          ZC_ASSERT_NONNULL(standardMarkers).definition(source::core::CoreSemanticRole::Copy);
      linearMarker =
          ZC_ASSERT_NONNULL(standardMarkers).definition(source::core::CoreSemanticRole::Linear);
      auto copy = identities.definition(copyMarker);
      ZC_REQUIRE(copy != zc::none);
      auto owner = identities.module(ZC_ASSERT_NONNULL(copy).record().module());
      ZC_REQUIRE(owner != zc::none);
      authorizedPreludeModules.add(ZC_ASSERT_NONNULL(owner).handle());
      auto builtin = core::buildMarkerPolicyConfiguration(
          ZC_REQUIRE_NONNULL(source::core::initialCoreMarkerPolicyTemplate()),
          ZC_REQUIRE_NONNULL(standardMarkers));
      ZC_REQUIRE(builtin != zc::none);
      configuration = zc::mv(ZC_ASSERT_NONNULL(builtin));
    }
    auto policyResult = MarkerPolicyRegistryBuilder::build(
        session.module(), configuration, *shapes, authorizedPreludeModules.asPtr(), identities);
    ZC_REQUIRE(policyResult.is<VerifiedMarkerPolicyRegistry>());
    policies = zc::heap<VerifiedMarkerPolicyRegistry>(
        zc::mv(policyResult).get<VerifiedMarkerPolicyRegistry>());

    ZC_IF_SOME(value, userIndex) {
      auto factsResult = SignatureFactsBuilder::build(
          SignatureFactsBuildInput{admitted[value], session.semanticTypes(), *shapes, *policies,
                                   identities, nullptr, nullptr, copyMarker, linearMarker});
      ZC_REQUIRE(factsResult.is<VerifiedSignatureFacts>());
      facts = zc::heap<VerifiedSignatureFacts>(zc::mv(factsResult).get<VerifiedSignatureFacts>());
    }
  }

  const VerifiedSignatureFacts& signatureFacts() const {
    ZC_REQUIRE(facts.get() != nullptr);
    return *facts;
  }

  // Resolves the source name of a stored field DefId through the bound-module
  // definition inventory.
  zc::StringPtr fieldName(identity::DefId field) const {
    for (const auto& entry : session.boundModule().definitions().definitions()) {
      if (entry.definition == field) { return entry.record.name(); }
    }
    ZC_FAIL_REQUIRE("missing declared-field-order definition fixture");
  }

  const NominalSignature& nominal() const {
    const auto& payload = nominalSignature().payload.variant();
    ZC_REQUIRE(payload.is<NominalSignature>());
    return payload.get<NominalSignature>();
  }

  const SemanticSignature& nominalSignature() const {
    for (const auto& signature : signatureFacts().signatures()) {
      if (signature.definitionKind == identity::DefinitionKind::Struct) { return signature; }
    }
    ZC_FAIL_REQUIRE("missing declared-field-order struct signature");
  }

  // The declared-order field-name sequence, used to assert two modules really do
  // differ in declaration order before comparing their canonical encodings.
  zc::Vector<zc::String> declaredFieldNames() const {
    zc::Vector<zc::String> names;
    for (const auto declared : nominal().declaredFields) {
      names.add(zc::str(fieldName(declared)));
    }
    return names;
  }

  zc::Maybe<zc::Array<uint8_t>> encodeNominal() const {
    return SignatureFactsCanonicalCodec::encodeSignature(
        nominalSignature(), session.module(), session.identityAuthority(), session.semanticTypes());
  }

  // Re-runs the signature-facts verifier over the produced signatures, optionally
  // replacing the struct signature's `declaredFields` with a caller-supplied set.
  // The canonical requirements and census are always built from the unmodified
  // signatures, so a rejection can only come from the substituted `declaredFields`.
  // The fixture struct is plain (no generics, base, interfaces, variants, or
  // members), so the rebuilt nominal payload carries only fields + declaredFields.
  SignatureFactsVerificationResult verifyWithDeclaredFields(
      zc::Vector<identity::DefId>&& replacementDeclaredFields, bool replace) const {
    zc::Vector<SemanticSignature> candidateSignatures;
    for (const auto& signature : signatureFacts().signatures()) {
      auto cloned = signature.clone();
      if (replace && signature.definitionKind == identity::DefinitionKind::Struct) {
        const auto& payload = cloned.payload.variant();
        ZC_REQUIRE(payload.is<NominalSignature>());
        const auto& original = payload.get<NominalSignature>();
        ZC_REQUIRE(original.genericParameters.size() == 0);
        ZC_REQUIRE(original.base == zc::none);
        ZC_REQUIRE(original.interfaces.size() == 0);
        ZC_REQUIRE(original.variants.size() == 0);
        ZC_REQUIRE(original.members.size() == 0);
        zc::Vector<identity::DefId> fields(original.fields.size());
        fields.addAll(original.fields.asPtr());
        zc::Maybe<identity::SemanticTypeId> noBase;
        cloned =
            SemanticSignature{signature.definition,
                              signature.definitionKind,
                              signature.scope.clone(),
                              zc::Vector<SignatureModifier>(),
                              zc::Vector<NormalizedAttributeFact>(),
                              SemanticSignaturePayload(NominalSignature{
                                  zc::Vector<GenericParameterSignature>(), zc::mv(noBase),
                                  zc::Vector<InterfaceInstantiation>(), zc::mv(fields),
                                  zc::mv(replacementDeclaredFields), zc::Vector<identity::DefId>(),
                                  zc::Vector<identity::DefId>()}),
                              signature.declarationSpan.clone()};
      }
      candidateSignatures.add(zc::mv(cloned));
    }

    zc::Vector<SignatureDefinitionRequirement> requirements;
    zc::Vector<SignatureDefinitionCensusEntry> census;
    for (const auto& signature : signatureFacts().signatures()) {
      auto record = SignatureFactsCanonicalCodec::encodeSignature(
          signature, session.module(), session.identityAuthority(), session.semanticTypes());
      ZC_REQUIRE(record != zc::none);
      ZC_IF_SOME(bytes, record) {
        requirements.add(SignatureDefinitionRequirement{signature.definition,
                                                        signature.definitionKind, zc::mv(bytes)});
      }
      census.add(SignatureDefinitionCensusEntry{signature.definition, signature.definitionKind});
    }

    const auto& bound = session.boundModule();
    SignatureFactsCandidate candidate{session.semanticContext(),
                                      session.identityAuthority().fingerprint(),
                                      session.module(),
                                      bound.parsedModule().contentDigest(),
                                      bound.parsedModule().receipt(),
                                      bound.bindingSurface().revision(),
                                      policies->revision(),
                                      zc::mv(candidateSignatures),
                                      zc::Vector<ImplHead>(),
                                      zc::Vector<MarkerFact>()};
    zc::Vector<ImplAuthorityCensusEntry> noImplCensus;
    zc::Vector<ImplHeadRequirement> noImpls;
    zc::Vector<MarkerFactRequirement> noMarkers;
    return SignatureFactsVerifier::verify(
        zc::mv(candidate),
        SignatureFactsVerificationInput{
            session.semanticContext(), session.identityAuthority().fingerprint(), session.module(),
            bound.parsedModule().source(), bound.parsedModule().contentDigest(),
            bound.parsedModule().receipt(), bound.bindingSurface().revision(), policies->revision(),
            census.asPtr(), noImplCensus.asPtr(), requirements.asPtr(), noImpls.asPtr(),
            noMarkers.asPtr(), session.semanticTypes(), session.identityAuthority(), &bound.tree(),
            &bound.definitions()});
  }

  tests::checker_fixture::CheckerAuthoritySession session;

private:
  zc::Own<VerifiedMarkerShapeInventory> shapes;
  zc::Own<VerifiedMarkerPolicyRegistry> policies;
  zc::Own<VerifiedSignatureFacts> facts;
};

constexpr zc::StringPtr kSafeInheritanceSource = R"zom(class RecoveryOwner {}
interface Base {
    fn ping(this);
}

interface Child : Base {
    fn draw(this);
}
)zom"_zc;

// Drives the production marker and signature stages over a source and returns
// the raw signature build result so source-level rejections can be asserted
// structurally (diagnostic enum, site node, typed arguments).
inline SignatureFactsBuildResult buildSignatures(zc::StringPtr sourceText,
                                                 bool builtinMarkers = false) {
  tests::checker_fixture::CheckerAuthoritySession session(sourceText);
  const auto& identities = session.identityAuthority();
  zc::Vector<ownership::AdmittedBoundModule> admitted(identities.modules().size());
  zc::Vector<MarkerShapeModuleInput> shapeInputs(identities.modules().size());
  zc::Maybe<size_t> userIndex;
  for (size_t index = 0; index < identities.modules().size(); ++index) {
    auto admission =
        ownership::SurfaceAdmissionBuilder::admit(identities.modules()[index].retain());
    ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
    admitted.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
    shapeInputs.add(MarkerShapeModuleInput{admitted.back()});
    if (identities.modules()[index].module() == session.module()) { userIndex = index; }
  }
  ZC_REQUIRE(userIndex != zc::none);
  auto shapeResult =
      MarkerShapeInventoryBuilder::build(session.semanticContext(), identities.fingerprint(),
                                         session.module(), shapeInputs.asPtr(), identities);
  ZC_REQUIRE(shapeResult.is<VerifiedMarkerShapeInventory>());
  auto shapes = zc::mv(shapeResult).get<VerifiedMarkerShapeInventory>();
  auto configuration = MarkerPolicyConfiguration::explicitOnly();
  zc::Vector<identity::ModuleId> authorizedPreludeModules;
  identity::DefId copyMarker;
  identity::DefId linearMarker;
  if (builtinMarkers) {
    auto standardMarkers = driver::core_library_test::standardMarkerAuthority(
        identities, session.semanticContext(), identities.fingerprint().clone());
    ZC_REQUIRE(standardMarkers != zc::none);
    copyMarker =
        ZC_ASSERT_NONNULL(standardMarkers).definition(source::core::CoreSemanticRole::Copy);
    linearMarker =
        ZC_ASSERT_NONNULL(standardMarkers).definition(source::core::CoreSemanticRole::Linear);
    auto copy = identities.definition(copyMarker);
    ZC_REQUIRE(copy != zc::none);
    auto owner = identities.module(ZC_ASSERT_NONNULL(copy).record().module());
    ZC_REQUIRE(owner != zc::none);
    authorizedPreludeModules.add(ZC_ASSERT_NONNULL(owner).handle());
    auto builtin = core::buildMarkerPolicyConfiguration(
        ZC_REQUIRE_NONNULL(source::core::initialCoreMarkerPolicyTemplate()),
        ZC_REQUIRE_NONNULL(standardMarkers));
    ZC_REQUIRE(builtin != zc::none);
    configuration = zc::mv(ZC_ASSERT_NONNULL(builtin));
  }
  auto policyResult = MarkerPolicyRegistryBuilder::build(
      session.module(), configuration, shapes, authorizedPreludeModules.asPtr(), identities);
  ZC_REQUIRE(policyResult.is<VerifiedMarkerPolicyRegistry>());
  auto policies = zc::mv(policyResult).get<VerifiedMarkerPolicyRegistry>();
  ZC_IF_SOME(value, userIndex) {
    return SignatureFactsBuilder::build(SignatureFactsBuildInput{
        admitted[value], session.semanticTypes(), zc::mv(shapes), zc::mv(policies), identities,
        nullptr, nullptr, copyMarker, linearMarker});
  }
  ZC_UNREACHABLE
}

inline identity::DefId findInventoryDefinition(
    const binder::ImmutableDefinitionInventory& inventory, identity::DefinitionKind kind,
    zc::StringPtr name) {
  for (const auto& entry : inventory.definitions()) {
    if (entry.record.kind() == kind && entry.record.name() == name) { return entry.definition; }
  }
  ZC_FAIL_REQUIRE("missing source inventory definition");
}

inline const InterfaceSignature* findInterfaceSignature(
    const VerifiedSignatureFacts& facts,
    const tests::checker_fixture::CheckerAuthoritySession& session, zc::StringPtr name) {
  for (const auto& entry : session.boundModule().definitions().definitions()) {
    if (entry.record.kind() != identity::DefinitionKind::Interface || entry.record.name() != name) {
      continue;
    }
    for (const auto& signature : facts.signatures()) {
      if (signature.definition == entry.definition) {
        const auto& payload = signature.payload.variant();
        ZC_REQUIRE(payload.is<InterfaceSignature>());
        return &payload.get<InterfaceSignature>();
      }
    }
  }
  return nullptr;
}

inline void expectSignatureDiagnostics(zc::StringPtr source,
                                       zc::ArrayPtr<const SignatureSourceDiagnostic> expected,
                                       bool builtinMarkers = false) {
  auto result = buildSignatures(source, builtinMarkers);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == expected.size());
  for (const auto diagnostic : expected) {
    size_t matches = 0;
    for (const auto& failure : failures) { matches += failure.diagnostic == diagnostic; }
    size_t wanted = 0;
    for (const auto candidate : expected) { wanted += candidate == diagnostic; }
    ZC_EXPECT(matches == wanted, static_cast<uint16_t>(diagnostic));
  }
}

inline void expectSignatureDiagnosticsRepeated(zc::StringPtr source,
                                               SignatureSourceDiagnostic diagnostic, size_t count,
                                               bool builtinMarkers = false) {
  zc::Vector<SignatureSourceDiagnostic> expected;
  for (size_t index = 0; index < count; ++index) { expected.add(diagnostic); }
  expectSignatureDiagnostics(source, expected.asPtr(), builtinMarkers);
}

}  // namespace test
}  // namespace zomlang::compiler::checker::signature
