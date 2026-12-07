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

#include "compiler/checker/facts/signature-facts.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/admission/surface-admission.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/encoding.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::signature {
namespace {

using namespace tests::test_identity_detail;

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

uint8_t hexNibble(char value) {
  if (value >= '0' && value <= '9') return static_cast<uint8_t>(value - '0');
  if (value >= 'a' && value <= 'f') return static_cast<uint8_t>(value - 'a' + 10);
  ZC_FAIL_REQUIRE("invalid signature-facts hexadecimal fixture");
}

identity::Sha256Digest digestFromHex(zc::StringPtr text) {
  ZC_REQUIRE(text.size() == 64);
  uint8_t bytes[32];
  for (size_t index = 0; index < 32; ++index) {
    bytes[index] =
        static_cast<uint8_t>((hexNibble(text[index * 2]) << 4) | hexNibble(text[index * 2 + 1]));
  }
  auto result = identity::Sha256Digest::fromBytes(zc::arrayPtr(bytes));
  ZC_IF_SOME(value, result) { return value; }
  ZC_FAIL_REQUIRE("invalid signature-facts digest fixture");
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

zc::Array<uint8_t> bytesFromHex(zc::StringPtr text) {
  ZC_REQUIRE(text.size() % 2 == 0);
  auto bytes = zc::heapArray<uint8_t>(text.size() / 2);
  for (size_t index = 0; index < bytes.size(); ++index) {
    bytes[index] =
        static_cast<uint8_t>((hexNibble(text[index * 2]) << 4) | hexNibble(text[index * 2 + 1]));
  }
  return bytes;
}

void expectTypeKeyPatternOracle(TypeKeyPattern&& pattern,
                                const CheckerIdentityAuthority& registries,
                                zc::StringPtr expectedHex, zc::StringPtr expectedDigest) {
  auto key = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(pattern, registries);
  ZC_REQUIRE(key != zc::none);
  ZC_IF_SOME(value, key) {
    ZC_EXPECT(zc::encodeHex(value.bytes()) == expectedHex);
    auto digest = identity::sha256(value.bytes());
    ZC_REQUIRE(digest != zc::none);
    ZC_IF_SOME(actual, digest) { ZC_EXPECT(zc::encodeHex(actual.bytes()) == expectedDigest); }
    ZC_EXPECT(SignatureFactsCanonicalCodec::typeKeyPatternKeyIsCanonical(value, registries));
    const auto clone = value.clone();
    ZC_EXPECT(clone.bytes() == value.bytes());
    auto decoded = SignatureFactsCanonicalCodec::decodeTypeKeyPatternKey(value.bytes(), registries);
    ZC_REQUIRE(decoded != zc::none);
    ZC_IF_SOME(decodedValue, decoded) { ZC_EXPECT(decodedValue.bytes() == value.bytes()); }
  }
}

void expectRawOracle(zc::StringPtr expectedHex, zc::StringPtr expectedDigest) {
  auto bytes = bytesFromHex(expectedHex);
  auto digest = identity::sha256(bytes.asPtr());
  ZC_REQUIRE(digest != zc::none);
  ZC_IF_SOME(actual, digest) { ZC_EXPECT(zc::encodeHex(actual.bytes()) == expectedDigest); }
}

void expectTypeKeyDecodeRejected(zc::Array<uint8_t>&& bytes,
                                 const CheckerIdentityAuthority& registries) {
  ZC_EXPECT(SignatureFactsCanonicalCodec::decodeTypeKeyPatternKey(bytes.asPtr(), registries) ==
            zc::none);
}

void expectImplPatternRoundTrip(const ImplPattern& pattern,
                                const CheckerIdentityAuthority& registries) {
  auto key = SignatureFactsCanonicalCodec::makeImplPatternKey(pattern, registries);
  ZC_REQUIRE(key != zc::none);
  ZC_IF_SOME(value, key) {
    ZC_EXPECT(SignatureFactsCanonicalCodec::implPatternKeyIsCanonical(value, registries));
    auto decoded = SignatureFactsCanonicalCodec::decodeImplPatternKey(value.bytes(), registries);
    ZC_REQUIRE(decoded != zc::none);
    ZC_IF_SOME(decodedValue, decoded) { ZC_EXPECT(decodedValue.bytes() == value.bytes()); }
  }
}

void expectImplKeyDecodeRejected(zc::Array<uint8_t>&& bytes,
                                 const CheckerIdentityAuthority& registries) {
  ZC_EXPECT(SignatureFactsCanonicalCodec::decodeImplPatternKey(bytes.asPtr(), registries) ==
            zc::none);
}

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
                                                zc::mv(constantValue), zc::mv(noValueAbi)}),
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

const CheckerInvariantFact& checkerFailure(const SignatureFactsVerificationResult& result) {
  ZC_REQUIRE(result.is<SignatureFactsInvariantRejected>());
  const auto& rejected = result.get<SignatureFactsInvariantRejected>();
  ZC_REQUIRE(rejected.failures.size() == 1);
  ZC_REQUIRE(rejected.failures[0].variant().is<CheckerInvariantFact>());
  return rejected.failures[0].variant().get<CheckerInvariantFact>();
}

const identity::IdentityInvariant& identityFailure(const SignatureFactsVerificationResult& result) {
  ZC_REQUIRE(result.is<SignatureFactsInvariantRejected>());
  const auto& rejected = result.get<SignatureFactsInvariantRejected>();
  ZC_REQUIRE(rejected.failures.size() == 1);
  ZC_REQUIRE(rejected.failures[0].variant().is<identity::IdentityInvariant>());
  return rejected.failures[0].variant().get<identity::IdentityInvariant>();
}

// Drives the production SignatureFactsBuilder over a real source module and
// exposes the published facts. The declared-field tests use a struct whose
// field names make the canonical digest order differ from source order; the
// enum tests use a variant list with the same property. Both refuse to pass
// unless that reordering actually happens, so they stay falsifiable rather than
// trivially green.
class SourceFactsFixture final {
public:
  explicit SourceFactsFixture(zc::StringPtr sourceText) : session(sourceText) {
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

    const auto configuration = MarkerPolicyConfiguration::explicitOnly();
    zc::Vector<identity::ModuleId> noPreludeModules;
    auto policyResult = MarkerPolicyRegistryBuilder::build(session.module(), configuration, *shapes,
                                                           noPreludeModules.asPtr(), identities);
    ZC_REQUIRE(policyResult.is<VerifiedMarkerPolicyRegistry>());
    policies = zc::heap<VerifiedMarkerPolicyRegistry>(
        zc::mv(policyResult).get<VerifiedMarkerPolicyRegistry>());

    ZC_IF_SOME(value, userIndex) {
      auto factsResult = SignatureFactsBuilder::build(SignatureFactsBuildInput{
          admitted[value], session.semanticTypes(), *shapes, *policies, identities});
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

// Source-order field list chosen so the canonical digest sort reorders it.
constexpr zc::StringPtr kDeclaredOrderSource = R"zom(class RecoveryOwner {}
struct DeclaredOrder {
  zulu: unit;
  alpha: unit;
  mike: unit;
  bravo: unit;
  quebec: unit;
  delta: unit;
}
)zom"_zc;

// Same field set as kDeclaredOrderSource, declared in a different source order.
constexpr zc::StringPtr kReorderedDeclaredOrderSource = R"zom(class RecoveryOwner {}
struct DeclaredOrder {
  delta: unit;
  quebec: unit;
  bravo: unit;
  mike: unit;
  alpha: unit;
  zulu: unit;
}
)zom"_zc;

}  // namespace

ZC_TEST("SignatureFactsRevision.MatchesNormativeNonEmptyFramingOracle") {
  const auto zero = digest(0x00);
  const auto sourceDigest = digest(0x22);
  const auto surfaceDigest = digest(0x33);
  const auto policyDigest = digest(0x77);
  const uint8_t moduleBytes[] = {0xa1};
  const uint8_t signatureBytes[] = {0xb2, 0x01, 0x03};
  const zc::ArrayPtr<const uint8_t> signatures[] = {zc::arrayPtr(signatureBytes)};
  zc::Vector<zc::ArrayPtr<const uint8_t>> noRecords;

  auto revision = SignatureFactsRevision::computeFramed(zero, moduleBytes, sourceDigest,
                                                        surfaceDigest, policyDigest, signatures,
                                                        noRecords.asPtr(), noRecords.asPtr());

  ZC_REQUIRE(revision != zc::none);
  ZC_IF_SOME(value, revision) {
    ZC_EXPECT(zc::encodeHex(value.digest().bytes()) ==
              "df372823d5f51543118268c3ebf4345fcfefee34104389bb269d0ba17771d39d"_zc);
  }
}

ZC_TEST("MarkerShapeInventoryRevision.MatchesNormativeNonEmptyFramingOracle") {
  const auto zero = digest(0x00);
  const uint8_t shapeBytes[] = {0xa1, 0x03};
  const zc::ArrayPtr<const uint8_t> shapeRecords[] = {zc::arrayPtr(shapeBytes)};

  auto revision = MarkerShapeInventoryRevision::computeFramed(zero, shapeRecords);

  ZC_REQUIRE(revision != zc::none);
  ZC_IF_SOME(value, revision) {
    ZC_EXPECT(zc::encodeHex(value.digest().bytes()) ==
              "1e1aa7ddd2c702f9febc3d07f3353849a697b377c9589fe68536d30fe465d7f9"_zc);
  }
}

ZC_TEST("MarkerPolicyRegistryRevision.MatchesNormativeNonEmptyFramingOracle") {
  const auto zero = digest(0x00);
  const uint8_t shapeBytes[] = {0xa1, 0x03};
  const zc::ArrayPtr<const uint8_t> shapeRecords[] = {zc::arrayPtr(shapeBytes)};
  auto shapeRevision = MarkerShapeInventoryRevision::computeFramed(zero, shapeRecords);
  ZC_REQUIRE(shapeRevision != zc::none);
  const auto configurationRevision =
      digestFromHex("7b17b923e4931f81d8fc06e17db18786d8e665623e83c87093aeba9493fc1dba"_zc);
  const auto entry =
      bytesFromHex("a100000000000000020104000000000000000103000000000000000101b2"_zc);
  const zc::ArrayPtr<const uint8_t> entryRecords[] = {entry.asPtr()};

  ZC_IF_SOME(shape, shapeRevision) {
    auto revision = MarkerPolicyRegistryRevision::computeFramed(zero, configurationRevision, shape,
                                                                entryRecords);
    ZC_REQUIRE(revision != zc::none);
    ZC_IF_SOME(value, revision) {
      ZC_EXPECT(zc::encodeHex(value.digest().bytes()) ==
                "5cb8da449247154b7dee5d3b6269f5a30dab11f1b1f032561590d590e24c2475"_zc);
    }
  }
}

ZC_TEST("SignatureFactsVerifier validates a 4096-deep scope chain and rejects a cycle") {
  constexpr size_t count = 4096;
  const auto ids = tests::makeTestDefinitionIds(count);
  auto snapshot = identity::ImmutableSourceSnapshot::from(tests::test_identity_detail::source(),
                                                          zc::heapArray<uint8_t>(1));
  ZC_REQUIRE(snapshot != zc::none);
  const auto span = ZC_ASSERT_NONNULL(snapshot).span(0, 1);
  ZC_REQUIRE(span != zc::none);
  zc::Vector<SemanticSignature> signatures(count);
  for (size_t index = 0; index < count; ++index) {
    auto scope = index + 1 == count ? SignatureScope(ModuleDefinitionSignatureScope{})
                                    : SignatureScope(EnclosedSignatureScope{ids[index + 1]});
    signatures.add(SemanticSignature{ids[index],
                                     identity::DefinitionKind::TypeAlias,
                                     zc::mv(scope),
                                     {},
                                     {},
                                     SemanticSignaturePayload(TypeAliasSignature{{}, {}}),
                                     ZC_ASSERT_NONNULL(span).clone()});
  }

  const auto& clock = zc::systemPreciseMonotonicClock();
  const auto start = clock.now();
  ZC_EXPECT(detail::scopeGraphIsValid(signatures.asPtr()));
  signatures.back().scope = SignatureScope(EnclosedSignatureScope{ids[0]});
  ZC_EXPECT(!detail::scopeGraphIsValid(signatures.asPtr()));
  const auto elapsed = clock.now() - start;
  ZC_LOG(INFO, "Scope graph validation elapsed in microseconds", elapsed / zc::MICROSECONDS);
  ZC_EXPECT(elapsed < 250 * zc::MILLISECONDS);

  signatures.back().scope = SignatureScope(EnclosedSignatureScope{identity::DefId{}});
  ZC_EXPECT(!detail::scopeGraphIsValid(signatures.asPtr()));
  signatures.back().scope = SignatureScope(MemberSignatureScope{ids[0], MemberVisibility::Public});
  ZC_EXPECT(!detail::scopeGraphIsValid(signatures.asPtr()));
}

ZC_TEST("CanonicalConstValue preserves inline and arbitrary-width integer magnitudes") {
  const auto scalar =
      CanonicalConstValue::integer(CanonicalInteger::fromScalar(IntegerSign::Negative, UINT64_MAX));
  const auto scalarCopy = scalar.clone();
  const auto integer = scalarCopy.integerValue();
  ZC_REQUIRE(integer != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(integer).sign == IntegerSign::Negative);
  const uint8_t expectedScalar[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  ZC_EXPECT(ZC_ASSERT_NONNULL(integer).magnitude.asPtr() == zc::arrayPtr(expectedScalar));

  const uint8_t expectedWide[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  const auto wide = CanonicalConstValue::integer(
      CanonicalInteger(IntegerSign::NonNegative, zc::arrayPtr(expectedWide)));
  const auto wideCopy = wide.clone();
  const auto wideInteger = wideCopy.integerValue();
  ZC_REQUIRE(wideInteger != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(wideInteger).magnitude.asPtr() == zc::arrayPtr(expectedWide));
}

ZC_TEST("SignatureFactsVerifier.VerifiesAndRejectsAuthorityBackedSignatures") {
  SignatureFixture fixture;
  auto accepted = fixture.verify(fixture.candidate(fixture.completeSignatures()));

  ZC_REQUIRE(accepted.is<VerifiedSignatureFacts>());
  const auto& facts = accepted.get<VerifiedSignatureFacts>();
  ZC_EXPECT(facts.semanticContext() == fixture.session.semanticContext());
  ZC_EXPECT(facts.module() == fixture.session.module());
  ZC_EXPECT(facts.signatures().size() == 7);
  ZC_EXPECT(facts.revision().digest() != identity::Sha256Digest());

  auto missing = fixture.completeSignatures();
  missing.removeLast();
  auto missingResult = fixture.verify(fixture.candidate(zc::mv(missing)));
  ZC_EXPECT(checkerFailure(missingResult).kind == CheckerInvariantKind::MissingRequiredFact);

  auto mismatched = fixture.completeSignatures();
  mismatched[0].definitionKind = identity::DefinitionKind::Class;
  auto mismatchResult = fixture.verify(fixture.candidate(zc::mv(mismatched)));
  ZC_EXPECT(checkerFailure(mismatchResult).kind == CheckerInvariantKind::InvalidFact);

  auto candidateSignatures = fixture.completeSignatures();
  candidateSignatures.removeLast();
  auto recordSignatures = fixture.completeSignatures();
  recordSignatures.removeLast();
  auto censusSignatures = fixture.completeSignatures();

  auto omissionResult = fixture.verifyAgainst(fixture.candidate(zc::mv(candidateSignatures)),
                                              recordSignatures.asPtr(), censusSignatures.asPtr());

  ZC_EXPECT(checkerFailure(omissionResult).kind == CheckerInvariantKind::MissingRequiredFact);

  auto reorderedSignatures = fixture.completeSignatures();
  auto first = zc::mv(reorderedSignatures[0]);
  reorderedSignatures[0] = zc::mv(reorderedSignatures[1]);
  reorderedSignatures[1] = zc::mv(first);

  auto reorderedResult = fixture.verify(fixture.candidate(zc::mv(reorderedSignatures)));

  ZC_EXPECT(checkerFailure(reorderedResult).kind == CheckerInvariantKind::CanonicalCodecMismatch);

  auto labelMismatch = fixture.completeSignatures();
  for (size_t index = 0; index < labelMismatch.size(); ++index) {
    if (labelMismatch[index].definitionKind == identity::DefinitionKind::Function) {
      labelMismatch[index] = fixture.functionSignature("renamed"_zc, false, fixture.unitType);
      break;
    }
  }
  auto labelResult = fixture.verify(fixture.candidate(zc::mv(labelMismatch)));
  ZC_EXPECT(checkerFailure(labelResult).kind == CheckerInvariantKind::CanonicalCodecMismatch);

  auto defaultMismatch = fixture.completeSignatures();
  for (size_t index = 0; index < defaultMismatch.size(); ++index) {
    if (defaultMismatch[index].definitionKind == identity::DefinitionKind::Function) {
      defaultMismatch[index] = fixture.functionSignature("value"_zc, true, fixture.unitType);
      break;
    }
  }
  auto defaultResult = fixture.verify(fixture.candidate(zc::mv(defaultMismatch)));
  ZC_EXPECT(checkerFailure(defaultResult).kind == CheckerInvariantKind::CanonicalCodecMismatch);

  auto interfaceReplacement = fixture.completeSignatures();
  for (size_t index = 0; index < interfaceReplacement.size(); ++index) {
    if (interfaceReplacement[index].definitionKind == identity::DefinitionKind::Interface) {
      interfaceReplacement[index] = fixture.interfaceSignature(true);
      break;
    }
  }

  auto interfaceReplacementResult = fixture.verify(fixture.candidate(zc::mv(interfaceReplacement)));

  ZC_EXPECT(checkerFailure(interfaceReplacementResult).kind ==
            CheckerInvariantKind::CanonicalCodecMismatch);

  auto invalidTypeSignatures = fixture.completeSignatures();
  size_t functionIndex = invalidTypeSignatures.size();
  for (size_t index = 0; index < invalidTypeSignatures.size(); ++index) {
    if (invalidTypeSignatures[index].definitionKind == identity::DefinitionKind::Function) {
      functionIndex = index;
      break;
    }
  }
  ZC_REQUIRE(functionIndex < invalidTypeSignatures.size());
  invalidTypeSignatures[functionIndex] =
      fixture.functionSignature("value"_zc, false, identity::SemanticTypeId());

  auto invalidTypeResult = fixture.verify(fixture.candidate(zc::mv(invalidTypeSignatures)));

  ZC_EXPECT(identityFailure(invalidTypeResult).kind() ==
            identity::IdentityInvariantKind::InvalidHandle);
  ZC_EXPECT(identityFailure(invalidTypeResult).phase() ==
            identity::IdentityAllocationPhase::SemanticType);

  // A published variant discriminant is re-derived from the declaration, so a
  // record that disagrees with the source is rejected instead of published and
  // later compared against the wrong constant. SignatureEnum.Signature5 is the
  // only variant, so its value is the source index 0 and it has no written
  // discriminant.
  auto discriminantValue = fixture.completeSignatures();
  for (auto& signature : discriminantValue) {
    if (signature.definitionKind != identity::DefinitionKind::EnumVariant) continue;
    zc::Array<uint8_t> one = zc::heapArray<uint8_t>(1);
    one[0] = 1;
    signature = fixture.enumVariantSignature(
        EnumVariantDiscriminant{CanonicalInteger{IntegerSign::NonNegative, zc::mv(one)}, false});
    break;
  }
  auto discriminantValueResult = fixture.verify(fixture.candidate(zc::mv(discriminantValue)));
  ZC_EXPECT(checkerFailure(discriminantValueResult).kind == CheckerInvariantKind::InvalidFact);

  auto discriminantOrigin = fixture.completeSignatures();
  for (auto& signature : discriminantOrigin) {
    if (signature.definitionKind != identity::DefinitionKind::EnumVariant) continue;
    signature = fixture.enumVariantSignature(EnumVariantDiscriminant{
        CanonicalInteger{IntegerSign::NonNegative, zc::heapArray<uint8_t>(0)}, true});
    break;
  }
  auto discriminantOriginResult = fixture.verify(fixture.candidate(zc::mv(discriminantOrigin)));
  ZC_EXPECT(checkerFailure(discriminantOriginResult).kind == CheckerInvariantKind::InvalidFact);
}

ZC_TEST("SignatureFactsCanonicalCodec.EncodesClosedMarkerInterfacesWithoutTypeStore") {
  SignatureFixture fixture;
  auto marker = fixture.interfaceSignature(true);

  auto typeFree = SignatureFactsCanonicalCodec::encodeTypeFreeInterfaceSignature(
      marker, fixture.session.module(), fixture.session.identityAuthority());
  auto standard = SignatureFactsCanonicalCodec::encodeSignature(marker, fixture.session.module(),
                                                                fixture.session.identityAuthority(),
                                                                fixture.session.semanticTypes());

  ZC_REQUIRE(typeFree != zc::none);
  ZC_REQUIRE(standard != zc::none);
  ZC_IF_SOME(typeFreeBytes, typeFree) {
    ZC_IF_SOME(standardBytes, standard) { ZC_EXPECT(typeFreeBytes == standardBytes); }
  }

  auto nonMarker = fixture.interfaceSignature(false);
  ZC_EXPECT(SignatureFactsCanonicalCodec::encodeTypeFreeInterfaceSignature(
                nonMarker, fixture.session.module(), fixture.session.identityAuthority()) ==
            zc::none);
}

ZC_TEST("SignatureFactsCanonicalCodec.PatternFixtureRetainsMaterializedIdentityAuthority") {
  PatternAuthorityFixture fixture;
  ZC_EXPECT(fixture.identities().definition(fixture.interface()) != zc::none);
  ZC_EXPECT(fixture.identities().definition(fixture.nominal()) != zc::none);
  ZC_EXPECT(fixture.identities().definition(fixture.marker()) != zc::none);
  ZC_EXPECT(fixture.identities().definition(fixture.associated()) != zc::none);
  ZC_EXPECT(fixture.identities().genericParameter(fixture.genericParameter()) != zc::none);
}

ZC_TEST("SignatureFactsCanonicalCodec.MatchesIdentityFreePatternGoldenVectors") {
  PatternAuthorityFixture fixture;
  expectTypeKeyPatternOracle(TypeKeyPattern::parameter(0), *fixture.registries,
                             "7a6f6d2e747970652d6b65792d7061747465726e001100000000"_zc,
                             "96bd577588d6b8551392c23a61a2135ddf7f29b564d37c2b7e5ede52fafe8581"_zc);
  expectTypeKeyPatternOracle(
      TypeKeyPattern::reference(Mutability::Const, TypeKeyPattern::parameter(0)),
      *fixture.registries, "7a6f6d2e747970652d6b65792d7061747465726e000c011100000000"_zc,
      "bbd2d487bb1eef06c4a0177a71fbccb6a296d22a002e3fa8b296d121f36e0b19"_zc);
}

ZC_TEST("SignatureFactsCanonicalCodec.MatchesRemainingNormativeRawPatternVectors") {
  expectRawOracle("7a6f6d2e747970652d6b65792d7061747465726e0010a1"_zc,
                  "0f5e0bc5f6db8f233e6c5e9428718ac9538513fc5e9bc22338b1bfaed0a92f1c"_zc);
  expectRawOracle("7a6f6d2e747970652d6b65792d7061747465726e0008a100000000000000011100000000"_zc,
                  "9f347b5d6fa3d7faa247f06754e7992c7cc4fb2af8a475cb20c53152f3377a26"_zc);
  expectRawOracle("7a6f6d2e696d706c2d7061747465726e00a100000000000000001100000000"_zc,
                  "b203dbd1a3fae2885b4eef6963584363e134690f50b3f8f396100a8e7f319443"_zc);
  expectRawOracle(
      "7a6f6d2e696d706c2d7061747465726e00a10000000000000001110000000008b200000000000000011100000000"_zc,
      "4801c959691fe5a8ef7f7bf667205df514df9d792fa2cebf4c940447af11f9b2"_zc);
}

ZC_TEST("SignatureFactsCanonicalCodec.EncodesNonEmptyRecursivePatternFamilies") {
  PatternAuthorityFixture fixture;
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto nominal = fixture.definition(identity::DefinitionKind::Class);
  const auto associated = fixture.definition(identity::DefinitionKind::AssociatedType);
  const auto marker = fixture.definition(identity::DefinitionKind::TypeAlias);

  zc::Vector<TypeKeyPattern> patterns;

  zc::Vector<PatternObjectField> fields;
  fields.add(PatternObjectField{scalar<identity::SemanticIdentifier>("field"_zc),
                                TypeKeyPattern::primitive(PrimitiveKind::Unit), Mutability::Const,
                                FieldPresence::Required});
  patterns.add(TypeKeyPattern::object(zc::mv(fields)));

  patterns.add(TypeKeyPattern::dynamicArray(TypeKeyPattern::primitive(PrimitiveKind::Bool)));
  patterns.add(TypeKeyPattern::slice(TypeKeyPattern::primitive(PrimitiveKind::Unit)));
  patterns.add(TypeKeyPattern::fixedArray(TypeKeyPattern::primitive(PrimitiveKind::Null), 4));
  patterns.add(TypeKeyPattern::typeParameter(fixture.genericParameter().clone()));

  zc::Vector<TypeKeyPattern> parameters;
  parameters.add(TypeKeyPattern::parameter(0));
  zc::Maybe<TypeKeyPattern> raises;
  raises = TypeKeyPattern::primitive(PrimitiveKind::Null);
  patterns.add(TypeKeyPattern::function(PatternFunctionType{
      zc::mv(parameters), TypeKeyPattern::primitive(PrimitiveKind::Bool), zc::mv(raises)}));

  zc::Vector<TypeKeyPattern> principalArguments;
  principalArguments.add(TypeKeyPattern::parameter(0));
  zc::Vector<PatternExistentialInterface> additionalInterfaces;
  zc::Vector<TypeKeyPattern> additionalArguments;
  additionalArguments.add(TypeKeyPattern::primitive(PrimitiveKind::Unit));
  additionalInterfaces.add(PatternExistentialInterface{nominal, zc::mv(additionalArguments)});
  zc::Vector<identity::DefId> markers;
  markers.add(marker);
  zc::Vector<PatternAssociatedTypeBinding> associatedBindings;
  associatedBindings.add(
      PatternAssociatedTypeBinding{associated, TypeKeyPattern::primitive(PrimitiveKind::Bool)});
  patterns.add(TypeKeyPattern::existential(PatternExistentialType{
      PatternExistentialInterface{interface, zc::mv(principalArguments)},
      zc::mv(additionalInterfaces), zc::mv(markers), zc::mv(associatedBindings)}));

  zc::Vector<TypeKeyPattern> boundArguments;
  boundArguments.add(TypeKeyPattern::parameter(0));
  patterns.add(TypeKeyPattern::interfaceBound(
      PatternInterfaceInstantiation{interface, zc::mv(boundArguments)}));

  zc::Vector<TypeKeyPattern> alternatives;
  alternatives.add(TypeKeyPattern::primitive(PrimitiveKind::Unit));
  alternatives.add(TypeKeyPattern::parameter(0));
  patterns.add(TypeKeyPattern::unionOf(zc::mv(alternatives)));

  zc::Vector<TypeKeyPattern> conjuncts;
  conjuncts.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  conjuncts.add(TypeKeyPattern::parameter(1));
  patterns.add(TypeKeyPattern::intersection(zc::mv(conjuncts)));

  for (const auto& pattern : patterns) {
    auto key = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(pattern, *fixture.registries);
    ZC_REQUIRE(key != zc::none);
    ZC_IF_SOME(value, key) {
      ZC_EXPECT(
          SignatureFactsCanonicalCodec::typeKeyPatternKeyIsCanonical(value, *fixture.registries));
      auto decoded =
          SignatureFactsCanonicalCodec::decodeTypeKeyPatternKey(value.bytes(), *fixture.registries);
      ZC_REQUIRE(decoded != zc::none);
      ZC_IF_SOME(decodedValue, decoded) { ZC_EXPECT(decodedValue.bytes() == value.bytes()); }
    }
  }
}

ZC_TEST("SignatureFactsCanonicalCodec.RejectsMalformedEncodedPatternKeys") {
  PatternAuthorityFixture fixture;
  const auto payloadOffset = zc::StringPtr("zom.type-key-pattern").size() + 1;

  auto parameter = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(TypeKeyPattern::parameter(0),
                                                                       *fixture.registries);
  ZC_REQUIRE(parameter != zc::none);
  ZC_IF_SOME(value, parameter) {
    auto wrongDomain = zc::heapArray<uint8_t>(value.bytes());
    wrongDomain[0] ^= 0x01;
    expectTypeKeyDecodeRejected(zc::mv(wrongDomain), *fixture.registries);

    auto wrongDelimiter = zc::heapArray<uint8_t>(value.bytes());
    wrongDelimiter[payloadOffset - 1] = 0x01;
    expectTypeKeyDecodeRejected(zc::mv(wrongDelimiter), *fixture.registries);

    auto unknownTag = zc::heapArray<uint8_t>(value.bytes());
    unknownTag[payloadOffset] = 0xff;
    expectTypeKeyDecodeRejected(zc::mv(unknownTag), *fixture.registries);

    auto truncated = zc::heapArray<uint8_t>(value.bytes().slice(0, value.bytes().size() - 1));
    expectTypeKeyDecodeRejected(zc::mv(truncated), *fixture.registries);

    zc::Vector<uint8_t> trailing(value.bytes().size() + 1);
    trailing.addAll(value.bytes());
    trailing.add(0x00);
    expectTypeKeyDecodeRejected(trailing.releaseAsArray(), *fixture.registries);
  }

  zc::Vector<TypeKeyPattern> tupleElements;
  tupleElements.add(TypeKeyPattern::parameter(0));
  auto tuple = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::tuple(zc::mv(tupleElements)), *fixture.registries);
  ZC_REQUIRE(tuple != zc::none);
  ZC_IF_SOME(value, tuple) {
    auto invalidCount = zc::heapArray<uint8_t>(value.bytes());
    invalidCount[payloadOffset + 8] = 0x02;
    expectTypeKeyDecodeRejected(zc::mv(invalidCount), *fixture.registries);
  }

  auto function = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::function(PatternFunctionType{zc::Vector<TypeKeyPattern>(),
                                                   TypeKeyPattern::primitive(PrimitiveKind::Bool),
                                                   zc::Maybe<TypeKeyPattern>()}),
      *fixture.registries);
  ZC_REQUIRE(function != zc::none);
  ZC_IF_SOME(value, function) {
    auto invalidOptional = zc::heapArray<uint8_t>(value.bytes());
    invalidOptional[invalidOptional.size() - 1] = 0x02;
    expectTypeKeyDecodeRejected(zc::mv(invalidOptional), *fixture.registries);
  }

  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  auto interfaceSelf = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::interfaceSelf(interface), *fixture.registries);
  ZC_REQUIRE(interfaceSelf != zc::none);
  ZC_IF_SOME(value, interfaceSelf) {
    auto unknownIdentity = zc::heapArray<uint8_t>(value.bytes());
    unknownIdentity[payloadOffset + 1] ^= 0xff;
    expectTypeKeyDecodeRejected(zc::mv(unknownIdentity), *fixture.registries);
  }

  zc::Vector<TypeKeyPattern> alternatives;
  alternatives.add(TypeKeyPattern::primitive(PrimitiveKind::I8));
  alternatives.add(TypeKeyPattern::primitive(PrimitiveKind::I16));
  auto unionKey = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::unionOf(zc::mv(alternatives)), *fixture.registries);
  ZC_REQUIRE(unionKey != zc::none);
  ZC_IF_SOME(value, unionKey) {
    const size_t recordsOffset = payloadOffset + 1 + 8;
    auto duplicate = zc::heapArray<uint8_t>(value.bytes());
    duplicate[recordsOffset + 3] = duplicate[recordsOffset + 1];
    expectTypeKeyDecodeRejected(zc::mv(duplicate), *fixture.registries);

    auto reversed = zc::heapArray<uint8_t>(value.bytes());
    const auto firstTag = reversed[recordsOffset];
    const auto firstKind = reversed[recordsOffset + 1];
    reversed[recordsOffset] = reversed[recordsOffset + 2];
    reversed[recordsOffset + 1] = reversed[recordsOffset + 3];
    reversed[recordsOffset + 2] = firstTag;
    reversed[recordsOffset + 3] = firstKind;
    expectTypeKeyDecodeRejected(zc::mv(reversed), *fixture.registries);
  }

  zc::Vector<PatternObjectField> fields;
  fields.add(PatternObjectField{scalar<identity::SemanticIdentifier>("a"_zc),
                                TypeKeyPattern::primitive(PrimitiveKind::Bool), Mutability::Const,
                                FieldPresence::Required});
  fields.add(PatternObjectField{scalar<identity::SemanticIdentifier>("b"_zc),
                                TypeKeyPattern::primitive(PrimitiveKind::Bool), Mutability::Const,
                                FieldPresence::Required});
  auto object = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::object(zc::mv(fields)), *fixture.registries);
  ZC_REQUIRE(object != zc::none);
  ZC_IF_SOME(value, object) {
    const size_t recordsOffset = payloadOffset + 1 + 8;
    constexpr size_t recordSize = 13;
    auto invalidLength = zc::heapArray<uint8_t>(value.bytes());
    invalidLength[recordsOffset + 7] = 0x02;
    expectTypeKeyDecodeRejected(zc::mv(invalidLength), *fixture.registries);

    auto reversed = zc::heapArray<uint8_t>(value.bytes());
    for (size_t index = 0; index < recordSize; ++index) {
      const auto first = reversed[recordsOffset + index];
      reversed[recordsOffset + index] = reversed[recordsOffset + recordSize + index];
      reversed[recordsOffset + recordSize + index] = first;
    }
    expectTypeKeyDecodeRejected(zc::mv(reversed), *fixture.registries);
  }
}

ZC_TEST("SignatureFactsCanonicalCodec.RejectsNonCanonicalPatternCandidates") {
  PatternAuthorityFixture fixture;

  auto invalidPrimitive = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::primitive(static_cast<PrimitiveKind>(0xff)), *fixture.registries);
  ZC_EXPECT(invalidPrimitive == zc::none);

  auto invalidIdentity = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::interfaceSelf(identity::DefId()), *fixture.registries);
  ZC_EXPECT(invalidIdentity == zc::none);

  zc::Vector<TypeKeyPattern> duplicateAlternatives;
  duplicateAlternatives.add(TypeKeyPattern::primitive(PrimitiveKind::Unit));
  duplicateAlternatives.add(TypeKeyPattern::primitive(PrimitiveKind::Unit));
  auto duplicateUnion = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::unionOf(zc::mv(duplicateAlternatives)), *fixture.registries);
  ZC_EXPECT(duplicateUnion == zc::none);

  zc::Vector<TypeKeyPattern> reorderedConjuncts;
  reorderedConjuncts.add(TypeKeyPattern::parameter(0));
  reorderedConjuncts.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  auto reorderedIntersection = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::intersection(zc::mv(reorderedConjuncts)), *fixture.registries);
  ZC_EXPECT(reorderedIntersection == zc::none);

  zc::Vector<PatternObjectField> duplicateFields;
  duplicateFields.add(PatternObjectField{scalar<identity::SemanticIdentifier>("field"_zc),
                                         TypeKeyPattern::primitive(PrimitiveKind::Bool),
                                         Mutability::Const, FieldPresence::Required});
  duplicateFields.add(PatternObjectField{scalar<identity::SemanticIdentifier>("field"_zc),
                                         TypeKeyPattern::primitive(PrimitiveKind::Unit),
                                         Mutability::Const, FieldPresence::Required});
  auto duplicateObject = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::object(zc::mv(duplicateFields)), *fixture.registries);
  ZC_EXPECT(duplicateObject == zc::none);

  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto associated = fixture.definition(identity::DefinitionKind::AssociatedType);
  zc::Vector<PatternAssociatedTypeBinding> duplicateBindings;
  duplicateBindings.add(
      PatternAssociatedTypeBinding{associated, TypeKeyPattern::primitive(PrimitiveKind::Bool)});
  duplicateBindings.add(
      PatternAssociatedTypeBinding{associated, TypeKeyPattern::primitive(PrimitiveKind::Unit)});
  auto duplicateAssociatedBinding = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
      TypeKeyPattern::existential(PatternExistentialType{
          PatternExistentialInterface{interface, zc::Vector<TypeKeyPattern>()},
          zc::Vector<PatternExistentialInterface>(), zc::Vector<identity::DefId>(),
          zc::mv(duplicateBindings)}),
      *fixture.registries);
  ZC_EXPECT(duplicateAssociatedBinding == zc::none);
}

ZC_TEST("SignatureFactsCanonicalCodec.RejectsMalformedEncodedImplPatternKeys") {
  PatternAuthorityFixture fixture;
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const ImplPattern pattern{PatternInterfaceInstantiation{interface, zc::Vector<TypeKeyPattern>()},
                            TypeKeyPattern::parameter(0)};
  auto key = SignatureFactsCanonicalCodec::makeImplPatternKey(pattern, *fixture.registries);
  ZC_REQUIRE(key != zc::none);
  ZC_IF_SOME(value, key) {
    const auto payloadOffset = zc::StringPtr("zom.impl-pattern").size() + 1;

    auto wrongDomain = zc::heapArray<uint8_t>(value.bytes());
    wrongDomain[0] ^= 0x01;
    expectImplKeyDecodeRejected(zc::mv(wrongDomain), *fixture.registries);

    auto wrongDelimiter = zc::heapArray<uint8_t>(value.bytes());
    wrongDelimiter[payloadOffset - 1] = 0x01;
    expectImplKeyDecodeRejected(zc::mv(wrongDelimiter), *fixture.registries);

    auto unknownInterface = zc::heapArray<uint8_t>(value.bytes());
    unknownInterface[payloadOffset] ^= 0xff;
    expectImplKeyDecodeRejected(zc::mv(unknownInterface), *fixture.registries);

    auto invalidArgumentCount = zc::heapArray<uint8_t>(value.bytes());
    invalidArgumentCount[payloadOffset + 39] = 0x01;
    expectImplKeyDecodeRejected(zc::mv(invalidArgumentCount), *fixture.registries);

    auto invalidSelfTag = zc::heapArray<uint8_t>(value.bytes());
    invalidSelfTag[payloadOffset + 40] = 0xff;
    expectImplKeyDecodeRejected(zc::mv(invalidSelfTag), *fixture.registries);

    auto truncated = zc::heapArray<uint8_t>(value.bytes().slice(0, value.bytes().size() - 1));
    expectImplKeyDecodeRejected(zc::mv(truncated), *fixture.registries);

    zc::Vector<uint8_t> trailing(value.bytes().size() + 1);
    trailing.addAll(value.bytes());
    trailing.add(0x00);
    expectImplKeyDecodeRejected(trailing.releaseAsArray(), *fixture.registries);

    auto differentParameter = zc::heapArray<uint8_t>(value.bytes());
    differentParameter[differentParameter.size() - 1] = 0x01;
    auto decoded = SignatureFactsCanonicalCodec::decodeImplPatternKey(differentParameter.asPtr(),
                                                                      *fixture.registries);
    ZC_REQUIRE(decoded != zc::none);
    ZC_IF_SOME(decodedValue, decoded) {
      ZC_EXPECT(decodedValue.bytes() == differentParameter.asPtr());
      ZC_EXPECT(decodedValue.bytes() != value.bytes());
    }
  }
}

ZC_TEST("SignatureFactsCanonicalCodec.UnifiesCompleteImplPatternsWithDisjointParameters") {
  PatternAuthorityFixture fixture;
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto nominal = fixture.definition(identity::DefinitionKind::Class);
  const auto makeInterface = [&]() {
    return PatternInterfaceInstantiation{interface, zc::Vector<TypeKeyPattern>()};
  };

  zc::Vector<TypeKeyPattern> genericArguments;
  genericArguments.add(TypeKeyPattern::parameter(0));
  ImplPattern generic{makeInterface(), TypeKeyPattern::nominal(nominal, zc::mv(genericArguments))};
  zc::Vector<TypeKeyPattern> concreteArguments;
  concreteArguments.add(TypeKeyPattern::primitive(PrimitiveKind::Unit));
  ImplPattern concrete{makeInterface(),
                       TypeKeyPattern::nominal(nominal, zc::mv(concreteArguments))};
  expectImplPatternRoundTrip(generic, *fixture.registries);
  expectImplPatternRoundTrip(concrete, *fixture.registries);

  auto genericKey = SignatureFactsCanonicalCodec::makeImplPatternKey(generic, *fixture.registries);
  auto concreteKey =
      SignatureFactsCanonicalCodec::makeImplPatternKey(concrete, *fixture.registries);
  ZC_REQUIRE(genericKey != zc::none);
  ZC_REQUIRE(concreteKey != zc::none);
  ZC_IF_SOME(genericValue, genericKey) {
    ZC_IF_SOME(concreteValue, concreteKey) {
      auto overlap = SignatureFactsCanonicalCodec::implPatternsOverlap(genericValue, concreteValue,
                                                                       *fixture.registries);
      ZC_REQUIRE(overlap != zc::none);
      ZC_IF_SOME(value, overlap) { ZC_EXPECT(value); }
      ZC_EXPECT(SignatureFactsCanonicalCodec::implPatternIsPublishable(genericValue, 1));
      ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(genericValue, 0));
    }
  }

  ImplPattern integer{makeInterface(), TypeKeyPattern::primitive(PrimitiveKind::I32)};
  ImplPattern boolean{makeInterface(), TypeKeyPattern::primitive(PrimitiveKind::Bool)};
  auto integerKey = SignatureFactsCanonicalCodec::makeImplPatternKey(integer, *fixture.registries);
  auto booleanKey = SignatureFactsCanonicalCodec::makeImplPatternKey(boolean, *fixture.registries);
  ZC_REQUIRE(integerKey != zc::none);
  ZC_REQUIRE(booleanKey != zc::none);
  ZC_IF_SOME(integerValue, integerKey) {
    ZC_IF_SOME(booleanValue, booleanKey) {
      auto disjoint = SignatureFactsCanonicalCodec::implPatternsOverlap(integerValue, booleanValue,
                                                                        *fixture.registries);
      ZC_REQUIRE(disjoint != zc::none);
      ZC_IF_SOME(value, disjoint) { ZC_EXPECT(!value); }
    }
  }
}

ZC_TEST("SignatureFactsCanonicalCodec.ComparesEquivalentConcreteTypeHeads") {
  PatternAuthorityFixture fixture;
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto nominal = fixture.definition(identity::DefinitionKind::Class);
  const auto makeInterface = [&]() {
    return PatternInterfaceInstantiation{interface, zc::Vector<TypeKeyPattern>()};
  };
  const auto expectOverlap = [&](TypeKeyPattern&& left, TypeKeyPattern&& right) {
    auto leftKey = SignatureFactsCanonicalCodec::makeImplPatternKey(
        ImplPattern{makeInterface(), zc::mv(left)}, *fixture.registries);
    auto rightKey = SignatureFactsCanonicalCodec::makeImplPatternKey(
        ImplPattern{makeInterface(), zc::mv(right)}, *fixture.registries);
    ZC_REQUIRE(leftKey != zc::none);
    ZC_REQUIRE(rightKey != zc::none);
    ZC_IF_SOME(leftValue, leftKey) {
      ZC_IF_SOME(rightValue, rightKey) {
        auto overlap = SignatureFactsCanonicalCodec::implPatternsOverlap(leftValue, rightValue,
                                                                         *fixture.registries);
        ZC_REQUIRE(overlap != zc::none);
        ZC_IF_SOME(value, overlap) { ZC_EXPECT(value); }
      }
    }
  };

  expectOverlap(TypeKeyPattern::primitive(PrimitiveKind::I32),
                TypeKeyPattern::primitive(PrimitiveKind::I32));

  zc::Vector<TypeKeyPattern> leftTuple;
  leftTuple.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  leftTuple.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  zc::Vector<TypeKeyPattern> rightTuple;
  rightTuple.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  rightTuple.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  expectOverlap(TypeKeyPattern::tuple(zc::mv(leftTuple)),
                TypeKeyPattern::tuple(zc::mv(rightTuple)));

  zc::Vector<PatternObjectField> leftFields;
  leftFields.add(PatternObjectField{scalar<identity::SemanticIdentifier>("field"_zc),
                                    TypeKeyPattern::primitive(PrimitiveKind::I32),
                                    Mutability::Const, FieldPresence::Required});
  zc::Vector<PatternObjectField> rightFields;
  rightFields.add(PatternObjectField{scalar<identity::SemanticIdentifier>("field"_zc),
                                     TypeKeyPattern::primitive(PrimitiveKind::I32),
                                     Mutability::Const, FieldPresence::Required});
  expectOverlap(TypeKeyPattern::object(zc::mv(leftFields)),
                TypeKeyPattern::object(zc::mv(rightFields)));

  zc::Vector<TypeKeyPattern> leftUnion;
  leftUnion.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  leftUnion.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  zc::Vector<TypeKeyPattern> rightUnion;
  rightUnion.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  rightUnion.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  expectOverlap(TypeKeyPattern::unionOf(zc::mv(leftUnion)),
                TypeKeyPattern::unionOf(zc::mv(rightUnion)));

  zc::Vector<TypeKeyPattern> leftIntersection;
  leftIntersection.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  leftIntersection.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  zc::Vector<TypeKeyPattern> rightIntersection;
  rightIntersection.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  rightIntersection.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  expectOverlap(TypeKeyPattern::intersection(zc::mv(leftIntersection)),
                TypeKeyPattern::intersection(zc::mv(rightIntersection)));

  expectOverlap(TypeKeyPattern::function(PatternFunctionType{
                    zc::Vector<TypeKeyPattern>(), TypeKeyPattern::primitive(PrimitiveKind::Unit),
                    zc::Maybe<TypeKeyPattern>()}),
                TypeKeyPattern::function(PatternFunctionType{
                    zc::Vector<TypeKeyPattern>(), TypeKeyPattern::primitive(PrimitiveKind::Unit),
                    zc::Maybe<TypeKeyPattern>()}));
  expectOverlap(TypeKeyPattern::nominal(nominal, zc::Vector<TypeKeyPattern>()),
                TypeKeyPattern::nominal(nominal, zc::Vector<TypeKeyPattern>()));
  expectOverlap(
      TypeKeyPattern::reference(Mutability::Const, TypeKeyPattern::primitive(PrimitiveKind::Bool)),
      TypeKeyPattern::reference(Mutability::Const, TypeKeyPattern::primitive(PrimitiveKind::Bool)));
  expectOverlap(TypeKeyPattern::rawPointer(Mutability::Mutable,
                                           TypeKeyPattern::primitive(PrimitiveKind::I32)),
                TypeKeyPattern::rawPointer(Mutability::Mutable,
                                           TypeKeyPattern::primitive(PrimitiveKind::I32)));
  expectOverlap(TypeKeyPattern::dynamicArray(TypeKeyPattern::primitive(PrimitiveKind::I32)),
                TypeKeyPattern::dynamicArray(TypeKeyPattern::primitive(PrimitiveKind::I32)));
  expectOverlap(TypeKeyPattern::slice(TypeKeyPattern::primitive(PrimitiveKind::I32)),
                TypeKeyPattern::slice(TypeKeyPattern::primitive(PrimitiveKind::I32)));
  expectOverlap(TypeKeyPattern::fixedArray(TypeKeyPattern::primitive(PrimitiveKind::I32), 4),
                TypeKeyPattern::fixedArray(TypeKeyPattern::primitive(PrimitiveKind::I32), 4));

  expectOverlap(TypeKeyPattern::existential(PatternExistentialType{
                    PatternExistentialInterface{interface, zc::Vector<TypeKeyPattern>()},
                    zc::Vector<PatternExistentialInterface>(), zc::Vector<identity::DefId>(),
                    zc::Vector<PatternAssociatedTypeBinding>()}),
                TypeKeyPattern::existential(PatternExistentialType{
                    PatternExistentialInterface{interface, zc::Vector<TypeKeyPattern>()},
                    zc::Vector<PatternExistentialInterface>(), zc::Vector<identity::DefId>(),
                    zc::Vector<PatternAssociatedTypeBinding>()}));
}

ZC_TEST("SignatureFactsCanonicalCodec.EnforcesImplPatternPublicationRestrictions") {
  PatternAuthorityFixture fixture;
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto nominal = fixture.definition(identity::DefinitionKind::Class);
  const auto makeInterface = [&]() {
    return PatternInterfaceInstantiation{interface, zc::Vector<TypeKeyPattern>()};
  };
  const auto requireKey = [&](const ImplPattern& pattern) {
    auto key = SignatureFactsCanonicalCodec::makeImplPatternKey(pattern, *fixture.registries);
    ZC_REQUIRE(key != zc::none);
    ZC_IF_SOME(value, key) { return zc::mv(value); }
    ZC_UNREACHABLE
  };

  zc::Vector<TypeKeyPattern> nominalArguments;
  nominalArguments.add(TypeKeyPattern::parameter(0));
  const ImplPattern valid{makeInterface(),
                          TypeKeyPattern::nominal(nominal, zc::mv(nominalArguments))};
  auto validKey = requireKey(valid);
  ZC_EXPECT(SignatureFactsCanonicalCodec::implPatternIsPublishable(validKey, 1));
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(validKey, 2));
  auto nominalHead = SignatureFactsCanonicalCodec::implPatternHead(validKey);
  ZC_REQUIRE(nominalHead != zc::none);
  ZC_IF_SOME(value, nominalHead) {
    ZC_EXPECT(value.variant().is<NominalTypeHead>());
    ZC_EXPECT(value.variant().get<NominalTypeHead>().definition == nominal);
  }

  const ImplPattern unused{makeInterface(), TypeKeyPattern::primitive(PrimitiveKind::Bool)};
  auto unusedKey = requireKey(unused);
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(unusedKey, 1));

  const ImplPattern outOfRange{makeInterface(), TypeKeyPattern::parameter(0)};
  auto outOfRangeKey = requireKey(outOfRange);
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(outOfRangeKey, 0));
  ZC_EXPECT(SignatureFactsCanonicalCodec::implPatternIsPublishable(outOfRangeKey, 1));
  auto blanketHead = SignatureFactsCanonicalCodec::implPatternHead(outOfRangeKey);
  ZC_REQUIRE(blanketHead != zc::none);
  ZC_IF_SOME(value, blanketHead) { ZC_EXPECT(value.variant().is<BlanketTypeHead>()); }

  zc::Vector<TypeKeyPattern> unionMembers;
  unionMembers.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  unionMembers.add(TypeKeyPattern::parameter(0));
  const ImplPattern normalizedCollection{makeInterface(),
                                         TypeKeyPattern::unionOf(zc::mv(unionMembers))};
  auto normalizedCollectionKey = requireKey(normalizedCollection);
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(normalizedCollectionKey, 1));

  const ImplPattern unresolvedSelf{makeInterface(), TypeKeyPattern::interfaceSelf(interface)};
  auto unresolvedSelfKey = requireKey(unresolvedSelf);
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(unresolvedSelfKey, 0));
  ZC_EXPECT(SignatureFactsCanonicalCodec::implPatternHead(unresolvedSelfKey) == zc::none);

  const ImplPattern rigidParameter{
      makeInterface(), TypeKeyPattern::typeParameter(fixture.genericParameter().clone())};
  auto rigidParameterKey = requireKey(rigidParameter);
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(rigidParameterKey, 0));

  zc::Vector<TypeKeyPattern> principalArguments;
  principalArguments.add(TypeKeyPattern::parameter(0));
  zc::Vector<PatternExistentialInterface> repeatedAdditional;
  zc::Vector<TypeKeyPattern> repeatedArguments;
  repeatedArguments.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  repeatedAdditional.add(PatternExistentialInterface{interface, zc::mv(repeatedArguments)});
  const ImplPattern repeatedPrincipal{
      makeInterface(), TypeKeyPattern::existential(PatternExistentialType{
                           PatternExistentialInterface{interface, zc::mv(principalArguments)},
                           zc::mv(repeatedAdditional), zc::Vector<identity::DefId>(),
                           zc::Vector<PatternAssociatedTypeBinding>()})};
  auto repeatedPrincipalKey = requireKey(repeatedPrincipal);
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(repeatedPrincipalKey, 1));

  zc::Vector<TypeKeyPattern> distinctPrincipalArguments;
  distinctPrincipalArguments.add(TypeKeyPattern::parameter(0));
  zc::Vector<PatternExistentialInterface> distinctAdditional;
  zc::Vector<TypeKeyPattern> distinctArguments;
  distinctArguments.add(TypeKeyPattern::primitive(PrimitiveKind::Bool));
  distinctAdditional.add(PatternExistentialInterface{nominal, zc::mv(distinctArguments)});
  const ImplPattern distinctPrincipal{
      makeInterface(),
      TypeKeyPattern::existential(PatternExistentialType{
          PatternExistentialInterface{interface, zc::mv(distinctPrincipalArguments)},
          zc::mv(distinctAdditional), zc::Vector<identity::DefId>(),
          zc::Vector<PatternAssociatedTypeBinding>()})};
  auto distinctPrincipalKey = requireKey(distinctPrincipal);
  ZC_EXPECT(SignatureFactsCanonicalCodec::implPatternIsPublishable(distinctPrincipalKey, 1));

  zc::Vector<PatternExistentialInterface> parameterizedAdditional;
  zc::Vector<TypeKeyPattern> parameterizedArguments;
  parameterizedArguments.add(TypeKeyPattern::parameter(0));
  parameterizedAdditional.add(PatternExistentialInterface{nominal, zc::mv(parameterizedArguments)});
  const ImplPattern parameterizedAdditionalPattern{
      makeInterface(), TypeKeyPattern::existential(PatternExistentialType{
                           PatternExistentialInterface{interface, zc::Vector<TypeKeyPattern>()},
                           zc::mv(parameterizedAdditional), zc::Vector<identity::DefId>(),
                           zc::Vector<PatternAssociatedTypeBinding>()})};
  auto parameterizedAdditionalKey = requireKey(parameterizedAdditionalPattern);
  ZC_EXPECT(!SignatureFactsCanonicalCodec::implPatternIsPublishable(parameterizedAdditionalKey, 1));
}

ZC_TEST("SignatureFactsCanonicalCodec.RejectsCyclicFirstOrderUnification") {
  PatternAuthorityFixture fixture;
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);

  zc::Vector<TypeKeyPattern> leftInterfaceArguments;
  leftInterfaceArguments.add(TypeKeyPattern::parameter(0));
  zc::Vector<TypeKeyPattern> leftTupleElements;
  leftTupleElements.add(TypeKeyPattern::parameter(0));
  ImplPattern left{PatternInterfaceInstantiation{interface, zc::mv(leftInterfaceArguments)},
                   TypeKeyPattern::tuple(zc::mv(leftTupleElements))};

  zc::Vector<TypeKeyPattern> nestedRightParameter;
  nestedRightParameter.add(TypeKeyPattern::parameter(0));
  zc::Vector<TypeKeyPattern> rightInterfaceArguments;
  rightInterfaceArguments.add(TypeKeyPattern::tuple(zc::mv(nestedRightParameter)));
  ImplPattern right{PatternInterfaceInstantiation{interface, zc::mv(rightInterfaceArguments)},
                    TypeKeyPattern::parameter(0)};

  auto leftKey = SignatureFactsCanonicalCodec::makeImplPatternKey(left, *fixture.registries);
  auto rightKey = SignatureFactsCanonicalCodec::makeImplPatternKey(right, *fixture.registries);
  ZC_REQUIRE(leftKey != zc::none);
  ZC_REQUIRE(rightKey != zc::none);
  ZC_IF_SOME(leftValue, leftKey) {
    ZC_IF_SOME(rightValue, rightKey) {
      auto overlap = SignatureFactsCanonicalCodec::implPatternsOverlap(leftValue, rightValue,
                                                                       *fixture.registries);
      ZC_REQUIRE(overlap != zc::none);
      ZC_IF_SOME(value, overlap) { ZC_EXPECT(!value); }
    }
  }
}

ZC_TEST("SignatureFactsBuilder retains declared field order as a permutation of canonical fields") {
  SourceFactsFixture fixture(kDeclaredOrderSource);
  const auto& nominal = fixture.nominal();

  // Canonical `fields` and non-canonical `declaredFields` describe the same set.
  ZC_REQUIRE(nominal.fields.size() == 6);
  ZC_REQUIRE(nominal.declaredFields.size() == nominal.fields.size());

  // `declaredFields` must reproduce the exact source declaration order.
  const zc::StringPtr expectedOrder[] = {"zulu"_zc,  "alpha"_zc,  "mike"_zc,
                                         "bravo"_zc, "quebec"_zc, "delta"_zc};
  for (size_t index = 0; index < nominal.declaredFields.size(); ++index) {
    ZC_EXPECT(fixture.fieldName(nominal.declaredFields[index]) == expectedOrder[index]);
  }

  // `declaredFields` is a permutation of `fields`: same set, each present once.
  for (const auto declared : nominal.declaredFields) {
    size_t occurrences = 0;
    for (const auto field : nominal.fields) {
      if (field == declared) { ++occurrences; }
    }
    ZC_EXPECT(occurrences == 1);
  }
  for (const auto field : nominal.fields) {
    size_t occurrences = 0;
    for (const auto declared : nominal.declaredFields) {
      if (declared == field) { ++occurrences; }
    }
    ZC_EXPECT(occurrences == 1);
  }

  // Falsifiability guard: the canonical digest sort must actually reorder the
  // stored fields relative to source order. If `fields` happened to equal
  // `declaredFields`, this fixture would prove nothing, so it fails loudly.
  bool reordered = false;
  for (size_t index = 0; index < nominal.fields.size(); ++index) {
    if (fixture.fieldName(nominal.fields[index]) !=
        fixture.fieldName(nominal.declaredFields[index])) {
      reordered = true;
      break;
    }
  }
  ZC_EXPECT(reordered);
}

ZC_TEST("SignatureFactsCanonicalCodec ignores declared field order in the canonical encoding") {
  SourceFactsFixture declared(kDeclaredOrderSource);
  SourceFactsFixture reordered(kReorderedDeclaredOrderSource);

  // Precondition: the two modules genuinely differ in declaration order, so a
  // matching canonical encoding proves the encoder ignores `declaredFields`
  // rather than the two orders coinciding by accident.
  auto declaredNames = declared.declaredFieldNames();
  auto reorderedNames = reordered.declaredFieldNames();
  ZC_REQUIRE(declaredNames.size() == reorderedNames.size());
  bool orderDiffers = false;
  for (size_t index = 0; index < declaredNames.size(); ++index) {
    if (declaredNames[index] != reorderedNames[index]) {
      orderDiffers = true;
      break;
    }
  }
  ZC_EXPECT(orderDiffers);

  // Same field set + same containing struct => identical canonical bytes despite
  // the differing declaration order, because the encoder reads only `fields`.
  auto declaredBytes = declared.encodeNominal();
  auto reorderedBytes = reordered.encodeNominal();
  ZC_REQUIRE(declaredBytes != zc::none);
  ZC_REQUIRE(reorderedBytes != zc::none);
  ZC_IF_SOME(left, declaredBytes) {
    ZC_IF_SOME(right, reorderedBytes) { ZC_EXPECT(left.asPtr() == right.asPtr()); }
  }
}

// The published discriminant is the value the declaring module resolved from
// source: a written literal where the source has one, the zero-based source
// position otherwise. Importers cannot re-derive either value, because the
// canonical variant list is sorted by identity digest. This test therefore pins
// both the values and the fact that the digest order really differs from source
// order, so it cannot pass by accident.
ZC_TEST("SignatureFactsBuilder publishes source-order enum variant discriminants") {
  // The variant names are chosen so the canonical digest order differs from
  // source order; the test asserts that this really happens, so it cannot pass
  // by coincidence.
  SourceFactsFixture fixture(R"zom(class RecoveryOwner {}
enum Order { zulu, alpha, mike, bravo, quebec, delta }
enum Explicit { echo = 10, foxtrot }
)zom"_zc);
  const auto& facts = fixture.signatureFacts();

  struct Published final {
    zc::StringPtr name;
    uint64_t value;
    bool explicitValue;
  };
  const Published expected[] = {{"zulu"_zc, 0, false},   {"alpha"_zc, 1, false},
                                {"mike"_zc, 2, false},   {"bravo"_zc, 3, false},
                                {"quebec"_zc, 4, false}, {"delta"_zc, 5, false},
                                {"echo"_zc, 10, true},   {"foxtrot"_zc, 1, false}};
  auto publishedValue = [](const SemanticSignature& signature) -> zc::Maybe<uint64_t> {
    if (!signature.payload.variant().is<EnumVariantSignature>()) return zc::none;
    const auto& discriminant = signature.payload.variant().get<EnumVariantSignature>().discriminant;
    if (discriminant.value.magnitude.size() > 8) return zc::none;
    uint64_t magnitude = 0;
    for (const uint8_t byte : discriminant.value.magnitude.asPtr()) {
      magnitude = (magnitude << 8) | byte;
    }
    return magnitude;
  };
  size_t checked = 0;
  for (const auto& signature : facts.signatures()) {
    if (!signature.payload.variant().is<EnumVariantSignature>()) continue;
    const auto& discriminant = signature.payload.variant().get<EnumVariantSignature>().discriminant;
    const auto name = fixture.fieldName(signature.definition);
    for (const auto& value : expected) {
      if (value.name != name) continue;
      auto magnitude = publishedValue(signature);
      ZC_REQUIRE(magnitude != zc::none);
      ZC_EXPECT(ZC_ASSERT_NONNULL(magnitude) == value.value);
      ZC_EXPECT(discriminant.value.sign == IntegerSign::NonNegative);
      ZC_EXPECT(discriminant.explicitValue == value.explicitValue);
      ++checked;
    }
  }
  ZC_EXPECT(checked == 8);

  // The published nominal signature lists variants in canonical digest order. If
  // that order were still source order, the test would pass without exercising
  // the reason the value has to be published at all.
  bool sawNominal = false;
  zc::Vector<uint64_t> digestOrder;
  for (const auto& signature : facts.signatures()) {
    if (!signature.payload.variant().is<NominalSignature>()) continue;
    const auto& nominal = signature.payload.variant().get<NominalSignature>();
    if (nominal.variants.size() != 6) continue;
    bool isOrder = false;
    for (const auto variant : nominal.variants) {
      if (fixture.fieldName(variant) == "zulu"_zc) isOrder = true;
    }
    if (!isOrder) continue;
    sawNominal = true;
    for (const auto variant : nominal.variants) {
      uint64_t value = 0;
      for (const auto& candidate : facts.signatures()) {
        if (candidate.definition != variant) continue;
        auto magnitude = publishedValue(candidate);
        if (magnitude != zc::none) { value = ZC_ASSERT_NONNULL(magnitude); }
      }
      digestOrder.add(value);
    }
  }
  ZC_EXPECT(sawNominal);
  ZC_REQUIRE(digestOrder.size() == 6);
  bool digestOrderIsSourceOrder = true;
  for (size_t index = 0; index < digestOrder.size(); ++index) {
    if (digestOrder[index] != index) digestOrderIsSourceOrder = false;
  }
  ZC_EXPECT(!digestOrderIsSourceOrder);
}

ZC_TEST("SignatureFactsVerifier accepts a faithful declared field permutation") {
  SourceFactsFixture fixture(kDeclaredOrderSource);
  auto accepted = fixture.verifyWithDeclaredFields(zc::Vector<identity::DefId>(), false);
  ZC_EXPECT(accepted.is<VerifiedSignatureFacts>());
}

ZC_TEST("SignatureFactsVerifier fail-closes on a declared field set that is not a permutation") {
  SourceFactsFixture fixture(kDeclaredOrderSource);
  const auto& fields = fixture.nominal().fields;
  ZC_REQUIRE(fields.size() >= 2);

  // Missing: drop the last field so `declaredFields` is a strict subset of `fields`.
  {
    zc::Vector<identity::DefId> missing(fields.size() - 1);
    for (size_t index = 0; index + 1 < fields.size(); ++index) { missing.add(fields[index]); }
    auto result = fixture.verifyWithDeclaredFields(zc::mv(missing), true);
    ZC_EXPECT(checkerFailure(result).kind == CheckerInvariantKind::InvalidFact);
  }

  // Duplicate: repeat the first field so the set has the right size but a duplicate
  // and a missing member.
  {
    zc::Vector<identity::DefId> duplicated(fields.size());
    duplicated.add(fields[0]);
    for (size_t index = 1; index < fields.size(); ++index) { duplicated.add(fields[0]); }
    auto result = fixture.verifyWithDeclaredFields(zc::mv(duplicated), true);
    ZC_EXPECT(checkerFailure(result).kind == CheckerInvariantKind::InvalidFact);
  }
}

namespace {
constexpr zc::StringPtr kSafeInheritanceSource = R"zom(class RecoveryOwner {}
interface Base {
    fn ping(this);
}

interface Child : Base {
    fn draw(this);
}
)zom"_zc;

const InterfaceSignature* findInterfaceSignature(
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
}  // namespace

// A safe child interface that inherits a locally-defined, object-safe parent
// publishes a verified InterfaceSignature carrying the parent instantiation.
// Before the heritage name was resolved outside detached bodies this source
// failed signature (and marker-shape) publication as a compiler invariant.
ZC_TEST("SignatureFactsBuilder publishes a safe interface inheriting a local parent") {
  SourceFactsFixture fixture(kSafeInheritanceSource);
  const auto& facts = fixture.signatureFacts();

  const InterfaceSignature* base = findInterfaceSignature(facts, fixture.session, "Base"_zc);
  const InterfaceSignature* child = findInterfaceSignature(facts, fixture.session, "Child"_zc);
  ZC_REQUIRE(base != nullptr);
  ZC_REQUIRE(child != nullptr);

  // Neither interface is object unsafe.
  ZC_EXPECT(base->objectSafetyCauses.size() == 0);
  ZC_EXPECT(child->objectSafetyCauses.size() == 0);

  // The child carries exactly one parent instantiation naming Base.
  ZC_REQUIRE(child->parents.size() == 1);
  bool parentIsBase = false;
  for (const auto& entry : fixture.session.boundModule().definitions().definitions()) {
    if (entry.record.kind() == identity::DefinitionKind::Interface &&
        entry.record.name() == "Base"_zc && child->parents[0].interface == entry.definition) {
      parentIsBase = true;
    }
  }
  ZC_EXPECT(parentIsBase);
}

namespace {
constexpr zc::StringPtr kBehaviorCycleSource = R"zom(class RecoveryOwner {}
interface CycleA : CycleB {
    fn a(this);
}

interface CycleB : CycleA {}
)zom"_zc;

constexpr zc::StringPtr kSelfCycleSource = R"zom(class RecoveryOwner {}
interface SelfI : SelfI {
    fn f(this);
}
)zom"_zc;

// Drives only the marker-shape inventory over a source and reports whether it
// published a verified inventory. Acyclic sources publish; a parent cycle must
// be rejected regardless of whether the cycle carries a behavior member.
bool markerShapeInventoryPublishes(zc::StringPtr sourceText) {
  tests::checker_fixture::CheckerAuthoritySession session(sourceText);
  const auto& identities = session.identityAuthority();
  zc::Vector<ownership::AdmittedBoundModule> admitted(identities.modules().size());
  zc::Vector<MarkerShapeModuleInput> shapeInputs(identities.modules().size());
  for (size_t index = 0; index < identities.modules().size(); ++index) {
    auto admission =
        ownership::SurfaceAdmissionBuilder::admit(identities.modules()[index].retain());
    ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
    admitted.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
    shapeInputs.add(MarkerShapeModuleInput{admitted.back()});
  }
  auto result =
      MarkerShapeInventoryBuilder::build(session.semanticContext(), identities.fingerprint(),
                                         session.module(), shapeInputs.asPtr(), identities);
  return result.is<VerifiedMarkerShapeInventory>();
}

// Drives the production marker and signature stages over a source and returns
// the raw signature build result so source-level rejections can be asserted
// structurally (diagnostic enum, site node, typed arguments).
SignatureFactsBuildResult buildSignatures(zc::StringPtr sourceText,
                                          zc::Maybe<PrimitiveKind> builtinCopy = zc::none) {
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
  ZC_IF_SOME(primitive, builtinCopy) {
    auto standardMarkers = driver::core_library_test::standardMarkerAuthority(
        identities, session.semanticContext(), identities.fingerprint().clone());
    ZC_REQUIRE(standardMarkers != zc::none);
    const auto copyDefinition =
        ZC_ASSERT_NONNULL(standardMarkers).definition(source::core::CoreSemanticRole::Copy);
    auto copy = identities.definition(copyDefinition);
    ZC_REQUIRE(copy != zc::none);
    auto owner = identities.module(ZC_ASSERT_NONNULL(copy).record().module());
    ZC_REQUIRE(owner != zc::none);
    authorizedPreludeModules.add(ZC_ASSERT_NONNULL(owner).handle());
    zc::Vector<PrimitiveKind> primitives;
    primitives.add(primitive);
    zc::Vector<MarkerPolicyConfigurationEntry> entries;
    entries.add(MarkerPolicyConfigurationEntry{
        ZC_ASSERT_NONNULL(copy).key().clone(), {}, zc::mv(primitives), {}, {}});
    auto builtin = MarkerPolicyConfiguration::from(zc::mv(entries));
    ZC_REQUIRE(builtin != zc::none);
    configuration = zc::mv(ZC_ASSERT_NONNULL(builtin));
  }
  auto policyResult = MarkerPolicyRegistryBuilder::build(
      session.module(), configuration, shapes, authorizedPreludeModules.asPtr(), identities);
  ZC_REQUIRE(policyResult.is<VerifiedMarkerPolicyRegistry>());
  auto policies = zc::mv(policyResult).get<VerifiedMarkerPolicyRegistry>();
  ZC_IF_SOME(value, userIndex) {
    return SignatureFactsBuilder::build(SignatureFactsBuildInput{
        admitted[value], session.semanticTypes(), zc::mv(shapes), zc::mv(policies), identities});
  }
  ZC_UNREACHABLE
}

ZC_TEST("SignatureFactsBuilder orders compound union patterns by their own canonical keys") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
interface ArraySet<T> {
    type Output;
}
struct ArrayReceiver {}
impl ArraySet<[i32] | [bool]> for ArrayReceiver {
    type Output = i32;
}
)zom"_zc);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

constexpr zc::StringPtr kUnknownAssociatedBindingSource = R"zom(class RecoveryOwner {}
interface I {
    fn f(this);
}

let x: dyn I<Bogus = i32>;
)zom"_zc;

constexpr zc::StringPtr kInheritedAssociatedBindingSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}

interface Child : Iterator {}

let child: dyn Child<Item = u8>;
)zom"_zc;

constexpr zc::StringPtr kUnknownBindingParameterSource = R"zom(class RecoveryOwner {}
interface I {
    fn f(this);
}

fn g(x: dyn I<Bogus = i32>) -> i32 {
    return 1;
}
)zom"_zc;

constexpr zc::StringPtr kNonInterfacePrincipalSource = R"zom(class RecoveryOwner {}
struct NotAnInterface {
    value: u8,
}

let x: dyn NotAnInterface;
)zom"_zc;
// Drives InterfaceHeritageValidator over one user module and returns the
// source failures (asserting the invariant arm is not taken).
zc::Vector<SignatureSourceFailureRef> validateHeritage(zc::StringPtr sourceText) {
  tests::checker_fixture::CheckerAuthoritySession session(sourceText);
  const auto& identities = session.identityAuthority();
  auto admission = ownership::SurfaceAdmissionBuilder::admit(identities.modules()[0].retain());
  ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
  auto result = InterfaceHeritageValidator::validate(
      zc::mv(admission).get<ownership::AdmittedBoundModule>(), identities);
  ZC_REQUIRE(result.is<ValidatedInterfaceHeritage>());
  return zc::mv(result.get<ValidatedInterfaceHeritage>().failures);
}

constexpr zc::StringPtr kHeritageUndefinedSource = R"zom(class RecoveryOwner {}
interface Child : Missing {}
)zom"_zc;

constexpr zc::StringPtr kHeritageNonInterfaceSource = R"zom(class RecoveryOwner {}
struct Parent {
    value: u8,
}
interface Child : Parent {}
)zom"_zc;

constexpr zc::StringPtr kHeritageDuplicateSource = R"zom(class RecoveryOwner {}
interface Base {}
interface Child : Base + Base {}
)zom"_zc;

constexpr zc::StringPtr kHeritageTypeParameterSource = R"zom(class RecoveryOwner {}
interface Child<T> : T {}
)zom"_zc;

constexpr zc::StringPtr kHeritageValidChainSource = R"zom(class RecoveryOwner {}
interface A {}
interface B : A {}
interface C : B {}
)zom"_zc;

// An interface-parent cycle must not be classified and published. The readiness
// fixpoint pre-classifies member-bearing interfaces as Behavior and skips them,
// so the marker builder still rejects through the heritage source rail (4115)
// for both a two-node cycle that carries a member and a self-inheriting
// interface.
ZC_TEST("MarkerShapeInventoryBuilder rejects a behavior-bearing inheritance cycle") {
  const auto behaviorFailures = validateHeritage(kBehaviorCycleSource);
  ZC_REQUIRE(behaviorFailures.size() >= 1);
  ZC_EXPECT(behaviorFailures[0].diagnostic == SignatureSourceDiagnostic::HeritageCycle);
  const auto selfFailures = validateHeritage(kSelfCycleSource);
  ZC_REQUIRE(selfFailures.size() == 1);
  ZC_EXPECT(selfFailures[0].diagnostic == SignatureSourceDiagnostic::HeritageCycle);
  ZC_EXPECT(!markerShapeInventoryPublishes(kBehaviorCycleSource));
  ZC_EXPECT(!markerShapeInventoryPublishes(kSelfCycleSource));
}

#define ZOM_EXPECT_HERITAGE_FAILURE(SOURCE, DIAGNOSTIC)                         \
  do {                                                                          \
    const auto failures = validateHeritage(SOURCE);                             \
    ZC_REQUIRE(failures.size() == 1);                                           \
    ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DIAGNOSTIC); \
  } while (false)

ZC_TEST("InterfaceHeritageValidator rejects an unresolved super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageUndefinedSource, HeritageParentNotFound);
}

ZC_TEST("InterfaceHeritageValidator rejects a non-interface super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageNonInterfaceSource, HeritageParentNotInterface);
}

ZC_TEST("InterfaceHeritageValidator rejects a duplicated super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageDuplicateSource, HeritageDuplicateParent);
}

ZC_TEST("InterfaceHeritageValidator rejects a generic parameter super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageTypeParameterSource, HeritageParentIsTypeParameter);
}

// An acyclic chain, including a transitive three-level chain, publishes no
// heritage failures.
ZC_TEST("InterfaceHeritageValidator publishes a valid inheritance chain") {
  ZC_EXPECT(validateHeritage(kSafeInheritanceSource).size() == 0);
  ZC_EXPECT(validateHeritage(kHeritageValidChainSource).size() == 0);
}

#undef ZOM_EXPECT_HERITAGE_FAILURE
}  // namespace

// An unknown binding name in a dyn head is a source malformation, not a
// compiler invariant: the signature stage source-rejects with ZOM4108 at the
// binding site and carries the written name plus the principal interface as
// typed arguments.
ZC_TEST("SignatureFactsBuilder source-rejects an unknown dyn associated type binding") {
  auto result = buildSignatures(kUnknownAssociatedBindingSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  const auto& failure = failures[0];
  ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::DynUnknownAssociatedTypeBinding);
  ZC_REQUIRE(failure.arguments.size() == 2);
  ZC_REQUIRE(failure.arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(failure.arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
            "Bogus"_zc);
  ZC_REQUIRE(failure.arguments[1].variant().is<SignatureDefinitionDisplayArg>());
}

// An inherited associated-type name is reported with the dedicated 4109
// unsupported diagnostic rather than mislabeled unknown (4108) and never as an
// invariant; the parameter position drains through the same sink.
ZC_TEST("SignatureFactsBuilder source-rejects an inherited dyn associated type binding") {
  auto result = buildSignatures(kInheritedAssociatedBindingSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::DynInheritedAssociatedTypeBindingUnsupported);
  ZC_REQUIRE(failures[0].arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(
      failures[0].arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
      "Item"_zc);
}

ZC_TEST("SignatureFactsBuilder source-rejects an unknown dyn binding in a parameter type") {
  auto result = buildSignatures(kUnknownBindingParameterSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DynUnknownAssociatedTypeBinding);
}

// RFC 0066 D281 fail-closed component gate: the buildSignatures fixture is a
// user (non-core) package, so an intrinsic declaration there must be rejected
// with IntrinsicDeclarationOutsideCore rather than silently admitted. There is
// no default-allow path that a later change could loosen.
ZC_TEST("SignatureFactsBuilder rejects an intrinsic declaration outside the core component") {
  const zc::StringPtr kUserIntrinsicSource = R"zom(
class RecoveryOwner {}
#[zom::intrinsic(role = task_spawn)]
fn __zom_task_spawn(handle: i64) -> i64;
)zom";
  auto result = buildSignatures(kUserIntrinsicSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  bool sawGate = false;
  for (const auto& failure : failures) {
    if (failure.diagnostic == SignatureSourceDiagnostic::IntrinsicDeclarationOutsideCore) {
      sawGate = true;
    }
  }
  ZC_EXPECT(sawGate);
}

// RFC 0066 D281 conflict gate code path: in a user (non-core) package every
// intrinsic declaration fails the component gate before role occupancy is
// recorded, so two same-role declarations must each be fail-closed rejected.
// The session-scoped occupancy branch that rejects two admitted core
// declarations (including across modules) is covered by the
// CompilerSession cross-module role conflict integration test.
ZC_TEST("SignatureFactsBuilder rejects every non-core intrinsic declaration") {
  const zc::StringPtr kDuplicateRoleSource = R"zom(
class RecoveryOwner {}
#[zom::intrinsic(role = task_join)]
fn first_intrinsic(handle: i64) -> i64;
#[zom::intrinsic(role = task_join)]
fn second_intrinsic(handle: i64) -> i64;
)zom";
  auto result = buildSignatures(kDuplicateRoleSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  size_t gateCount = 0;
  for (const auto& failure : failures) {
    if (failure.diagnostic == SignatureSourceDiagnostic::IntrinsicDeclarationOutsideCore) {
      ++gateCount;
    }
  }
  ZC_EXPECT(gateCount == 2);
}

// A dyn principal that resolves to a non-interface definition is source
// rejected at the principal node rather than surfacing as an invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a non-interface dyn principal") {
  auto result = buildSignatures(kNonInterfacePrincipalSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  const auto& failure = failures[0];
  ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::DynPrincipalNotInterface);
  ZC_REQUIRE(failure.arguments.size() == 1);
  ZC_REQUIRE(failure.arguments[0].variant().is<SignatureDefinitionDisplayArg>());
}

constexpr zc::StringPtr kMemberConstantSource = R"zom(class RecoveryOwner {}
class Holder {
    const y: i32 = 1;
}
)zom"_zc;

constexpr zc::StringPtr kModuleDestructuringSource = R"zom(class RecoveryOwner {}
let [a, b] = [1, 2];
)zom"_zc;

// A class-body `const` member is grammar the parser and binder accept, but the
// signature stage has no producer for a member-scoped compile-time constant.
// It must drain as ZOM4134 on the source rail, not surface as an invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a member-scoped const") {
  auto result = buildSignatures(kMemberConstantSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::MemberConstantSemanticsUnavailable);
}

// A module-scope destructuring binding carries a non-empty pattern path and a
// non-identifier leaf. One declarator introduces both leaves, so the
// declaration drains once as ZOM4135 rather than once per leaf.
ZC_TEST("SignatureFactsBuilder source-rejects a module-scope destructuring binding") {
  auto result = buildSignatures(kModuleDestructuringSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::DestructuringBindingSemanticsUnavailable);
}

constexpr zc::StringPtr kTypeExpressionUnsupportedSource = R"zom(class RecoveryOwner {}
let x: i32 = 10;
let y: typeof x = 20;
)zom"_zc;

constexpr zc::StringPtr kFunctionTypeBoundSource = R"zom(class RecoveryOwner {}
fn constrained<T: fn(i32, i32) -> i32>(value: T) -> T {
    return value;
}
)zom"_zc;

// A `typeof` type annotation has no producer at the signature stage. It must
// drain as ZOM4136 rather than reaching a MissingRequiredFact invariant.
ZC_TEST("SignatureFactsBuilder source-rejects an unsupported type expression") {
  auto result = buildSignatures(kTypeExpressionUnsupportedSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable);
}

// A function-type generic bound has no interface meaning. buildGenericBound
// promises every rejected bound is a registered source failure, so this must
// drain as ZOM4136 instead of returning zc::none silently.
ZC_TEST("SignatureFactsBuilder source-rejects a function-type generic bound") {
  auto result = buildSignatures(kFunctionTypeBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable);
}

constexpr zc::StringPtr kImplAssociatedAssignmentSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {
    type Item = u8;
}
)zom"_zc;

constexpr zc::StringPtr kImplAssociatedNotMemberSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {
    type Item = u8;
    type Bogus = u8;
}
)zom"_zc;

constexpr zc::StringPtr kImplAssociatedMissingSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {}
)zom"_zc;

constexpr zc::StringPtr kAssociatedBoundUndefinedSource = R"zom(class RecoveryOwner {}
interface Collection {
    type Error : Missing;
}
)zom"_zc;

constexpr zc::StringPtr kAssociatedBoundNonInterfaceSource = R"zom(class RecoveryOwner {}
struct Bound {
    value: u8,
}
interface Collection {
    type Item : Bound;
}
)zom"_zc;

constexpr zc::StringPtr kTypeNameUnresolvedSource = R"zom(class RecoveryOwner {}
fn f(x: Missing) -> u8 {
    return 0;
}
)zom"_zc;

constexpr zc::StringPtr kDynTypeAsBoundSource = R"zom(class RecoveryOwner {}
interface I {}
fn g<T: dyn I>() -> u8 {
    return 0;
}
)zom"_zc;

constexpr zc::StringPtr kAssociatedMultiBoundSource = R"zom(class RecoveryOwner {}
interface Show {}
interface Hash {}
interface FullAssoc {
    type Element<T, U> : Show + Hash;
}
)zom"_zc;

constexpr zc::StringPtr kGenericParameterMultiBoundSource = R"zom(class RecoveryOwner {}
interface Show {}
interface Hash {}
fn g<T: Show + Hash>(x: T) -> u8 {
    return 0;
}
)zom"_zc;

constexpr zc::StringPtr kDuplicateInterfaceBoundSource = R"zom(class RecoveryOwner {}
interface Show {}
interface FullAssoc {
    type Element : Show + Show;
}
)zom"_zc;

constexpr zc::StringPtr kPrimitiveGenericBoundSource = R"zom(class RecoveryOwner {}
struct Holder<T: i32> {
    value: T,
}
)zom"_zc;

constexpr zc::StringPtr kNonInterfaceGenericBoundSource = R"zom(class RecoveryOwner {}
struct Plain {
    value: i32,
}
struct Holder<T: Plain> {
    value: T,
}
)zom"_zc;

constexpr zc::StringPtr kImplGenericAssociatedAssignmentSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Iter<T>;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {
    type Iter<T> = u8;
}
)zom"_zc;

// A well-formed impl assignment to an interface-declared associated type
// publishes through the impl head rather than crashing the signature or module
// interface stages.
ZC_TEST("SignatureFactsBuilder publishes an impl associated type assignment") {
  auto result = buildSignatures(kImplAssociatedAssignmentSource);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

ZC_TEST("SignatureFactsBuilder source-rejects an impl assignment to a non-member") {
  auto result = buildSignatures(kImplAssociatedNotMemberSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::ImplAssociatedTypeNotMember);
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(
      failures[0].arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
      "Bogus"_zc);
  ZC_EXPECT(failures[0].arguments[1].variant().is<SignatureDefinitionDisplayArg>());
}

ZC_TEST("SignatureFactsBuilder source-rejects an impl missing a required associated type") {
  auto result = buildSignatures(kImplAssociatedMissingSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::ImplMissingAssociatedType);
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureDefinitionDisplayArg>());
  ZC_EXPECT(failures[0].arguments[1].variant().is<SignatureDefinitionDisplayArg>());
}

ZC_TEST("SignatureFactsBuilder source-rejects an unresolved associated type bound") {
  auto result = buildSignatures(kAssociatedBoundUndefinedSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::AssociatedTypeBoundNotFound);
}

ZC_TEST("SignatureFactsBuilder source-rejects a non-interface associated type bound") {
  auto result = buildSignatures(kAssociatedBoundNonInterfaceSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::AssociatedTypeBoundNotInterface);
  ZC_REQUIRE(failures[0].arguments.size() == 1);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureDefinitionDisplayArg>());
}

// An unresolvable named type in a parameter signature is closed on the source
// rail at the shared type builder instead of a MissingRequiredFact invariant.
ZC_TEST("SignatureFactsBuilder source-rejects an unresolved named type") {
  auto result = buildSignatures(kTypeNameUnresolvedSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::TypeNameUnresolved);
  ZC_REQUIRE(failures[0].arguments.size() == 1);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(
      failures[0].arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
      "Missing"_zc);
}

// A dyn existential used as a generic parameter bound is rejected at the bound
// site rather than falling through to an invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a dyn type used as a bound") {
  auto result = buildSignatures(kDynTypeAsBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DynTypeNotAllowedAsBound);
}

// Multiple associated type bounds are canonicalized in ascending order, so a
// well-formed two-bound declaration publishes instead of failing canonical
// encoding.
ZC_TEST("SignatureFactsBuilder publishes an associated type with multiple bounds") {
  auto result = buildSignatures(kAssociatedMultiBoundSource);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

// Generic parameter behavior bounds are likewise canonicalized in ascending
// order; `T: Show + Hash` must publish rather than fail canonical encoding.
ZC_TEST("SignatureFactsBuilder publishes a generic parameter with multiple bounds") {
  auto result = buildSignatures(kGenericParameterMultiBoundSource);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

// Listing the same interface bound twice is a source malformation, not a
// canonical-encoding invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a duplicated interface bound") {
  auto result = buildSignatures(kDuplicateInterfaceBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DuplicateInterfaceBound);
  ZC_REQUIRE(failures[0].arguments.size() == 1);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureDefinitionDisplayArg>());
}

// A primitive type is not an interface trait; naming one in a generic
// parameter bound drains at the bound site with ZOM4130 instead of an
// invariant. The nominal build and each member's owner-generic rebuild share
// the same bound site, so the raw builder may list identical facts more than
// once; the publication pipeline deduplicates them.
ZC_TEST("SignatureFactsBuilder source-rejects a primitive type used as a generic bound") {
  auto result = buildSignatures(kPrimitiveGenericBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() >= 1);
  for (const auto& failure : failures) {
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported);
    ZC_REQUIRE(failure.arguments.size() == 1);
    ZC_EXPECT(failure.arguments[0].variant().is<SignaturePrimitiveTypeDisplayArg>());
    ZC_EXPECT(failure.arguments[0].variant().get<SignaturePrimitiveTypeDisplayArg>().kind ==
              type::semantic::PrimitiveKind::I32);
  }
}

// A bound name that resolves to a struct (a nominal that is not an interface)
// is rejected on the bound site with ZOM4129 and the offending definition.
ZC_TEST("SignatureFactsBuilder source-rejects a non-interface generic bound") {
  auto result = buildSignatures(kNonInterfaceGenericBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() >= 1);
  for (const auto& failure : failures) {
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::GenericBoundNotInterface);
    ZC_REQUIRE(failure.arguments.size() == 1);
    ZC_EXPECT(failure.arguments[0].variant().is<SignatureDefinitionDisplayArg>());
  }
}

// A GAT assignment in an impl block is grammatically admitted but its semantics
// are a later contract; it is refused on the source rail rather than ICEing.
ZC_TEST("SignatureFactsBuilder source-rejects an impl generic associated type assignment") {
  auto result = buildSignatures(kImplGenericAssociatedAssignmentSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::ImplGenericAssociatedTypeUnsupported);
}

// RFC 0057 slice 1b: a non-capturing closure with ordinary scalar value
// parameters publishes a parameterized callable signature on the closure
// definition rail. The parameter keys are synthesized content-addressed from
// the closure DefinitionKey at each ordinary position, so the canonical codec
// must accept the signature without a skeleton callable-parameter inventory
// record. VerifiedSignatureFacts means both publication and canonical
// verification passed.
ZC_TEST("SignatureFactsBuilder publishes a parameterized non-capturing closure signature") {
  constexpr zc::StringPtr source = R"zom(class RecoveryOwner {}
fn entry() -> i32 {
  let f = fn(n: i32) -> i32 { return n; };
  return f(42);
}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  const auto& facts = result.get<VerifiedSignatureFacts>();
  size_t closureSignatures = 0;
  for (const auto& signature : facts.signatures()) {
    if (signature.definitionKind != identity::DefinitionKind::Closure) { continue; }
    ++closureSignatures;
    ZC_REQUIRE(signature.payload.variant().is<CallableSignature>());
    const auto& callable = signature.payload.variant().get<CallableSignature>();
    ZC_EXPECT(callable.genericParameters.size() == 0);
    ZC_EXPECT(callable.receiver == zc::none);
    ZC_EXPECT(callable.raises == zc::none);
    ZC_REQUIRE(callable.parameters.size() == 1);
    ZC_EXPECT(callable.parameters[0].mode == ParameterMode::Value);
    ZC_EXPECT(!callable.parameters[0].hasDefault);
  }
  ZC_EXPECT(closureSignatures == 1);
}

// A two-parameter closure publishes two synthesized keys at ordinary positions
// zero and one.
ZC_TEST("SignatureFactsBuilder publishes a two-parameter non-capturing closure signature") {
  constexpr zc::StringPtr source = R"zom(class RecoveryOwner {}
fn entry() -> i32 {
  let f = fn(a: i32, b: i32) -> i32 { return a; };
  return f(40, 2);
}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  const auto& facts = result.get<VerifiedSignatureFacts>();
  size_t closureSignatures = 0;
  for (const auto& signature : facts.signatures()) {
    if (signature.definitionKind != identity::DefinitionKind::Closure) { continue; }
    ++closureSignatures;
    const auto& callable = signature.payload.variant().get<CallableSignature>();
    ZC_EXPECT(callable.parameters.size() == 2);
    for (const auto& parameter : callable.parameters) {
      ZC_EXPECT(parameter.mode == ParameterMode::Value);
      ZC_EXPECT(!parameter.hasDefault);
    }
  }
  ZC_EXPECT(closureSignatures == 1);
}

// RFC 0066 D281 codec tripwire: the intrinsic role field participates in the
// canonical signature encoding. The same role encodes deterministically, a
// present role adds the presence byte plus tag versus the none baseline, and
// two distinct roles cannot collide. This guards the field against silently
// dropping out of the codec (which would let the registry and signature
// encoding decouple).
ZC_TEST("SignatureFactsCanonicalCodec.IntrinsicRoleFieldIsDeterministicAndDistinct") {
  SignatureFixture fixture;
  // The hand-built callable must match the fixture's signature0 canonical
  // overload header (`fn signature0(value: unit) -> unit`) or the encoder
  // fail-closes at callableHeaderMatches; only the intrinsic field differs.
  auto baseline = fixture.functionSignature("value"_zc, false, fixture.unitType);
  auto spawn = fixture.intrinsicFunctionSignature(ast::CoreIntrinsicRole::TaskSpawn);
  auto join = fixture.intrinsicFunctionSignature(ast::CoreIntrinsicRole::TaskJoin);
  auto spawnAgain = fixture.intrinsicFunctionSignature(ast::CoreIntrinsicRole::TaskSpawn);

  auto encode = [&](const SemanticSignature& signature) -> zc::Array<uint8_t> {
    auto record = SignatureFactsCanonicalCodec::encodeSignature(
        signature, fixture.session.boundModule().module(), fixture.session.identityAuthority(),
        fixture.session.semanticTypes());
    ZC_REQUIRE(record != zc::none);
    return zc::mv(ZC_ASSERT_NONNULL(record));
  };

  const auto baselineBytes = encode(baseline);
  const auto spawnBytes = encode(spawn);
  const auto joinBytes = encode(join);
  const auto spawnAgainBytes = encode(spawnAgain);

  ZC_EXPECT(spawnBytes.asPtr() == spawnAgainBytes.asPtr());
  ZC_EXPECT(spawnBytes.asPtr() != baselineBytes.asPtr());
  ZC_EXPECT(joinBytes.asPtr() != baselineBytes.asPtr());
  ZC_EXPECT(spawnBytes.asPtr() != joinBytes.asPtr());
  // The optional field emits a one-byte none marker or a some marker plus a
  // uint8 tag, so a present role is exactly one byte longer than the none
  // baseline on the otherwise identical callable shape.
  ZC_EXPECT(spawnBytes.size() == baselineBytes.size() + 1);
  ZC_EXPECT(joinBytes.size() == baselineBytes.size() + 1);
  // The field sits inside the callable payload; the declaration span is encoded
  // after it, so the marker and tag are not at the record tail. Locate the first
  // divergence from the baseline instead of assuming the position.
  size_t divergence = baselineBytes.size();
  for (size_t index = 0; index < baselineBytes.size(); ++index) {
    if (spawnBytes[index] != baselineBytes[index]) {
      divergence = index;
      break;
    }
  }
  ZC_REQUIRE(divergence < baselineBytes.size());
  // The shared prefix is byte-identical, the baseline carries the none marker
  // at the divergence, and each present role carries the some marker followed
  // by its ast enum tag.
  for (size_t index = 0; index < divergence; ++index) {
    ZC_EXPECT(joinBytes[index] == baselineBytes[index]);
  }
  ZC_EXPECT(baselineBytes[divergence] == 0x00);
  ZC_EXPECT(spawnBytes[divergence] == 0x01);
  ZC_EXPECT(spawnBytes[divergence + 1] == static_cast<uint8_t>(ast::CoreIntrinsicRole::TaskSpawn));
  ZC_EXPECT(joinBytes[divergence] == 0x01);
  ZC_EXPECT(joinBytes[divergence + 1] == static_cast<uint8_t>(ast::CoreIntrinsicRole::TaskJoin));
}

// Builds verified signature facts while keeping the authority session alive so
// the test can resolve the published semantic types and read canonical generic
// parameter keys through the same stores.
VerifiedSignatureFacts buildVerifiedFactsForSession(
    const tests::checker_fixture::CheckerAuthoritySession& session) {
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
  const auto configuration = MarkerPolicyConfiguration::explicitOnly();
  zc::Vector<identity::ModuleId> noPreludeModules;
  auto policyResult = MarkerPolicyRegistryBuilder::build(session.module(), configuration, shapes,
                                                         noPreludeModules.asPtr(), identities);
  ZC_REQUIRE(policyResult.is<VerifiedMarkerPolicyRegistry>());
  auto policies = zc::mv(policyResult).get<VerifiedMarkerPolicyRegistry>();
  auto result = SignatureFactsBuilder::build(
      SignatureFactsBuildInput{admitted[ZC_ASSERT_NONNULL(userIndex)], session.semanticTypes(),
                               zc::mv(shapes), zc::mv(policies), identities});
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  return zc::mv(result).get<VerifiedSignatureFacts>();
}

identity::DefId findInventoryDefinition(const binder::ImmutableDefinitionInventory& inventory,
                                        identity::DefinitionKind kind, zc::StringPtr name) {
  for (const auto& entry : inventory.definitions()) {
    if (entry.record.kind() == kind && entry.record.name() == name) { return entry.definition; }
  }
  ZC_FAIL_REQUIRE("missing G1 inventory definition");
}

identity::GenericParameterKey findOwnerGenericParameter(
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
  ZC_FAIL_REQUIRE("missing G1 owner generic parameter");
}

// RFC 0066 G1: a method on a generic nominal sees the owner's type parameter in
// its signature types. `Task<T>::join` publishes a Move receiver and a
// parametric success type, while the method's own generic-parameter list stays
// empty because the owner parameter is visibility-only, not a method generic.
ZC_TEST("SignatureFactsBuilder publishes a Move-receiver parametric generic owner method") {
  const zc::StringPtr source = R"zom(class RecoveryOwner {}
struct Task<T> {
    public fn join(#[zom::param::move] this) -> T;
}
)zom";
  tests::checker_fixture::CheckerAuthoritySession session(source);
  const auto& inventory = session.boundModule().definitions();
  const auto taskDefinition =
      findInventoryDefinition(inventory, identity::DefinitionKind::Struct, "Task"_zc);
  const auto joinDefinition =
      findInventoryDefinition(inventory, identity::DefinitionKind::Method, "join"_zc);
  const auto ownerKey = findOwnerGenericParameter(inventory, taskDefinition);

  auto facts = buildVerifiedFactsForSession(session);
  const CallableSignature* join = nullptr;
  for (const auto& signature : facts.signatures()) {
    if (signature.definition != joinDefinition) { continue; }
    ZC_REQUIRE(signature.definitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(signature.payload.variant().is<CallableSignature>());
    join = &signature.payload.variant().get<CallableSignature>();
  }
  ZC_REQUIRE(join != nullptr);

  // The method declares no method-level type parameters; the owner's T is
  // threaded only into the type-builder visibility set.
  ZC_EXPECT(join->genericParameters.size() == 0);
  ZC_REQUIRE(join->receiver != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(join->receiver).mode == ReceiverMode::Move);

  auto lookup = session.semanticTypes().get(join->success);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& successData = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(successData.is<type::semantic::TypeParameterTypeData>());
  ZC_EXPECT(successData.get<type::semantic::TypeParameterTypeData>().parameter == ownerKey);
}

// RFC 0066 G1: the negative-Copy coherence fact uses a concrete instantiation
// of a generic nominal as its subject. The existing negative-impl fixtures use
// non-generic subjects; this pins that `impl !Copy for Task<i64>` parses,
// binds, and passes signature verification as one negative marker fact whose
// subject is the single-argument Task instantiation, while generic marker
// impls stay outside this slice.
ZC_TEST("SignatureFactsBuilder admits a negative Copy impl over an instantiated generic subject") {
  const zc::StringPtr source = R"zom(class RecoveryOwner {}
import core::marker::{Copy};
struct Task<T> { handle: i64, }
impl !Copy for Task<i64>;
)zom";
  tests::checker_fixture::CheckerAuthoritySession session(source);
  const auto taskDefinition = findInventoryDefinition(session.boundModule().definitions(),
                                                      identity::DefinitionKind::Struct, "Task"_zc);
  auto facts = buildVerifiedFactsForSession(session);

  size_t negativeTaskFacts = 0;
  for (const auto& fact : facts.markerFacts()) {
    if (fact.polarity != Polarity::Negative) { continue; }
    auto lookup = session.semanticTypes().get(fact.key.subject);
    ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
    const auto& subjectData = lookup.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(subjectData.is<type::semantic::NominalTypeData>());
    const auto& nominal = subjectData.get<type::semantic::NominalTypeData>();
    if (nominal.definition != taskDefinition) { continue; }
    ++negativeTaskFacts;
    ZC_EXPECT(nominal.arguments.size() == 1);
  }
  ZC_EXPECT(negativeTaskFacts == 1);
}

namespace {
void expectSignatureDiagnostics(zc::StringPtr source,
                                zc::ArrayPtr<const SignatureSourceDiagnostic> expected) {
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == expected.size());
  for (const auto diagnostic : expected) {
    size_t matches = 0;
    for (const auto& failure : failures) { matches += failure.diagnostic == diagnostic; }
    ZC_EXPECT(matches == 1, static_cast<uint16_t>(diagnostic));
  }
}
}  // namespace

ZC_TEST("SignatureFactsBuilder classifies unsupported and ill-typed module initializers") {
  constexpr auto source = R"zom(class RecoveryOwner {}
let comparison = false < true;
let arithmetic = false + true;
let logical = true && false;
let wellTyped = 1 + 2;
let mixed = [true, false, 1];
let noInit: i32;
let outOfRange: u8 = 256;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::InvalidComparisonOperands,
      SignatureSourceDiagnostic::InvalidBinaryOperands,
      SignatureSourceDiagnostic::BinaryOperatorSemanticsUnavailable,
      SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable,
      SignatureSourceDiagnostic::ArrayElementTypeMismatch,
      SignatureSourceDiagnostic::ModuleBindingInitializerRequired,
      SignatureSourceDiagnostic::BodyLiteralOutOfRange,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder publishes source types and nominal members") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Count = i32;
class Parent {}
class Child : Parent {
  public mut example: Count;
  protected static let enabled: bool = true;
}
error ParseError { code: u32; }
enum Event<T> { Idle, Payload(T), Ready = 10, }
interface Walk { fn step(this); }
interface Read { fn read(this); }
interface Mark {}
interface WithAssociated : Walk + Read {
  type Item<T> : Walk + Read + Mark = T;
}
)zom"_zc;
  SourceFactsFixture fixture(source);
  size_t aliases = 0;
  size_t derivedClasses = 0;
  size_t errors = 0;
  size_t protectedStaticFields = 0;
  size_t variants = 0;
  size_t associatedTypes = 0;
  for (const auto& signature : fixture.signatureFacts().signatures()) {
    const auto& payload = signature.payload.variant();
    if (payload.is<TypeAliasSignature>()) {
      ++aliases;
      const auto target = payload.get<TypeAliasSignature>().target;
      auto lookup = fixture.session.semanticTypes().get(target);
      ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
      const auto& data = lookup.get<type::SemanticTypeLookup>().data();
      ZC_REQUIRE(data.is<type::semantic::PrimitiveTypeData>());
      ZC_EXPECT(data.get<type::semantic::PrimitiveTypeData>().kind == PrimitiveKind::I32);
    } else if (payload.is<NominalSignature>() && payload.get<NominalSignature>().base != zc::none) {
      ++derivedClasses;
      ZC_EXPECT(payload.get<NominalSignature>().declaredFields.size() == 2);
    } else if (signature.definitionKind == identity::DefinitionKind::Error) {
      ++errors;
      ZC_REQUIRE(payload.is<NominalSignature>());
      ZC_EXPECT(payload.get<NominalSignature>().declaredFields.size() == 1);
    } else if (signature.definitionKind == identity::DefinitionKind::Field &&
               signature.scope.variant().is<MemberSignatureScope>() &&
               signature.scope.variant().get<MemberSignatureScope>().visibility ==
                   MemberVisibility::Protected) {
      ++protectedStaticFields;
      ZC_REQUIRE(signature.modifiers.size() == 1);
      ZC_EXPECT(signature.modifiers[0] == SignatureModifier::Static);
    } else if (payload.is<EnumVariantSignature>()) {
      ++variants;
    } else if (payload.is<AssociatedTypeSignature>()) {
      ++associatedTypes;
      const auto& item = payload.get<AssociatedTypeSignature>();
      ZC_EXPECT(item.genericParameters.size() == 1);
      ZC_EXPECT(item.bounds.size() == 2);
      ZC_EXPECT(item.markerBounds.size() == 1);
      ZC_EXPECT(item.defaultType != zc::none);
    }
  }
  ZC_EXPECT(aliases == 1);
  ZC_EXPECT(derivedClasses == 1);
  ZC_EXPECT(errors == 1);
  ZC_EXPECT(protectedStaticFields == 1);
  ZC_EXPECT(variants == 3);
  ZC_EXPECT(associatedTypes == 1);
  const auto* associated =
      findInterfaceSignature(fixture.signatureFacts(), fixture.session, "WithAssociated"_zc);
  ZC_REQUIRE(associated != nullptr);
  ZC_EXPECT(associated->parents.size() == 2);
}

ZC_TEST("SignatureFactsBuilder reports malformed type declarations at their source sites") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Unresolved = Missing;
interface Behavior { fn act(this); }
interface Duplicate {
  type Item : Behavior + Behavior;
}
interface MalformedBounds {
  type Dynamic : dyn Behavior;
  type Primitive : i32;
}
enum Invalid { Computed = 1 + 2, }
interface GenericMarker<T> {}
let length: i32 = 0;
class BadBase : typeof length {}
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::TypeNameUnresolved,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
      SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
      SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
      SignatureSourceDiagnostic::EnumDiscriminantSemanticsUnavailable,
      SignatureSourceDiagnostic::GenericMarkerInterfaceNotAllowed,
      SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder preserves object safety and associated binding diagnostics") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface GenericMethod { fn method<T>(this); }
interface SelfReturn { fn transform(this) -> Self; }
interface MoveSelf { fn consume(#[zom::param::move] this); }
interface StaticMethod { static fn create(); }
interface GenericAssociated { type Item<T>; }
interface UnsizedParam { fn write(this, bytes: [u8]); }
interface UnsafeChild : GenericMethod {}
interface Collection { type Item; }
alias DynGeneric = dyn GenericMethod;
alias DynSelf = dyn SelfReturn;
alias DynMove = dyn MoveSelf;
alias DynStatic = dyn StaticMethod;
alias DynGenericAssociated = dyn GenericAssociated;
alias DynUnsized = dyn UnsizedParam;
alias DynChild = dyn UnsafeChild;
alias DynMissing = dyn Collection;
alias DynDuplicate = dyn Collection<Item = u8, Item = i32>;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::DynGenericMethod,
      SignatureSourceDiagnostic::DynSelfReturn,
      SignatureSourceDiagnostic::DynMoveSelf,
      SignatureSourceDiagnostic::DynStaticMethod,
      SignatureSourceDiagnostic::DynGatNotAllowed,
      SignatureSourceDiagnostic::DynUnsizedParameter,
      SignatureSourceDiagnostic::DynSuperNotObjectSafe,
      SignatureSourceDiagnostic::DynUnassociatedType,
      SignatureSourceDiagnostic::DynDuplicateAssociatedTypeBinding,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder interns an existential with a bound associated type") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Collection { type Item; }
alias Bytes = dyn Collection<Item = u8>;
)zom"_zc;
  SourceFactsFixture fixture(source);
  zc::Maybe<identity::SemanticTypeId> target;
  for (const auto& signature : fixture.signatureFacts().signatures()) {
    const auto& payload = signature.payload.variant();
    if (payload.is<TypeAliasSignature>()) { target = payload.get<TypeAliasSignature>().target; }
  }
  ZC_REQUIRE(target != zc::none);
  auto lookup = fixture.session.semanticTypes().get(ZC_ASSERT_NONNULL(target));
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  ZC_EXPECT(data.get<type::semantic::ExistentialTypeData>().associatedBindings.size() == 1);
}

namespace {
const SemanticSignaturePayload& sourceSignaturePayload(const SourceFactsFixture& fixture,
                                                       identity::DefinitionKind kind,
                                                       zc::StringPtr name) {
  const auto definition =
      findInventoryDefinition(fixture.session.boundModule().definitions(), kind, name);
  for (const auto& signature : fixture.signatureFacts().signatures()) {
    if (signature.definition == definition) return signature.payload;
  }
  ZC_FAIL_REQUIRE("missing source signature", name);
}

const TypeAliasSignature& aliasSignature(const SourceFactsFixture& fixture, zc::StringPtr name) {
  const auto& payload =
      sourceSignaturePayload(fixture, identity::DefinitionKind::TypeAlias, name).variant();
  ZC_REQUIRE(payload.is<TypeAliasSignature>());
  return payload.get<TypeAliasSignature>();
}

identity::SemanticTypeId aliasTarget(const SourceFactsFixture& fixture, zc::StringPtr name) {
  return aliasSignature(fixture, name).target;
}

const CallableSignature& sourceCallable(const SourceFactsFixture& fixture, zc::StringPtr name) {
  const auto& payload =
      sourceSignaturePayload(fixture, identity::DefinitionKind::Function, name).variant();
  ZC_REQUIRE(payload.is<CallableSignature>());
  return payload.get<CallableSignature>();
}

zc::Vector<ast::NodeId> localTypeAnnotations(const ast::Tree& tree) {
  zc::Vector<ast::NodeId> annotations;
  for (uint32_t index = 1; index <= tree.nodeCount(); ++index) {
    const ast::NodeId node(index);
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const ast::NodeId type(tree.node(node).payload.words[ast::kVariableDeclaratorTyWord]);
    if (type) annotations.add(type);
  }
  return annotations;
}

void expectAliasArityFailure(const SignatureSourceFailureRef& failure, uint64_t expected,
                             uint64_t actual) {
  ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch);
  ZC_REQUIRE(failure.arguments.size() == 2);
  ZC_REQUIRE(failure.arguments[0].variant().is<SignatureCountDisplayArg>());
  ZC_REQUIRE(failure.arguments[1].variant().is<SignatureCountDisplayArg>());
  ZC_EXPECT(failure.arguments[0].variant().get<SignatureCountDisplayArg>().count == expected);
  ZC_EXPECT(failure.arguments[1].variant().get<SignatureCountDisplayArg>().count == actual);
}

const type::semantic::ExistentialTypeData& existentialType(const SourceFactsFixture& fixture,
                                                           identity::SemanticTypeId type) {
  const auto lookup = fixture.session.semanticTypes().get(type);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  return data.get<type::semantic::ExistentialTypeData>();
}

zc::Vector<identity::DefId> markerPairInCanonicalOrder(const SourceFactsFixture& fixture,
                                                       identity::DefId first,
                                                       identity::DefId second) {
  const auto& identities = fixture.session.identityAuthority();
  const auto firstKey = ZC_REQUIRE_NONNULL(identities.definition(first)).key().encode();
  const auto secondKey = ZC_REQUIRE_NONNULL(identities.definition(second)).key().encode();
  const bool firstIsLower = lessBytes(firstKey.asPtr(), secondKey.asPtr());
  zc::Vector<identity::DefId> markers;
  markers.add(firstIsLower ? first : second);
  markers.add(firstIsLower ? second : first);
  return markers;
}
}  // namespace

ZC_TEST("SignatureFactsBuilder publishes and transparently instantiates generic aliases") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Marker {}
struct Box<T> {}
alias Bounded<T: Marker> = T;
alias Pair<T> = (T, T);
alias Swap<A, B> = (B, A);
alias Dependent<A = i32, B = A, C = (A, B)> = (C, B);
alias Inner<T> = fn(Box<T>) -> (T | bool, T?, T & bool, T[], [T], [T; 3], &T, *const T,
                                { element: T });
alias Outer<T> = Inner<T>;
fn expanded(tuple: Pair<i32>, nested: Swap<Swap<u8, bool>, i32>, defaults: Dependent,
            overridden: Dependent<u8, bool>, chained: Outer<u8>) {}
fn canonical(tuple: (i32, i32), nested: (i32, (bool, u8)), defaults: ((i32, i32), i32),
             overridden: ((u8, bool), bool),
             chained: fn(Box<u8>) -> (u8 | bool, u8 | null, u8 & bool, u8[], [u8], [u8; 3],
                                      &u8, *const u8, { element: u8 })) {}
fn genericCaller<A, B>(swapped: Swap<B, A>, canonical: (A, B)) {}
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& expanded = sourceCallable(fixture, "expanded"_zc).parameters;
  const auto& canonical = sourceCallable(fixture, "canonical"_zc).parameters;
  ZC_REQUIRE(expanded.size() == 5 && canonical.size() == expanded.size());
  for (size_t index = 0; index < expanded.size(); ++index) {
    ZC_EXPECT(expanded[index].type == canonical[index].type, expanded[index].label.text());
  }
  const auto& caller = sourceCallable(fixture, "genericCaller"_zc);
  ZC_REQUIRE(caller.parameters.size() == 2);
  ZC_EXPECT(caller.parameters[0].type == caller.parameters[1].type);

  const auto& bounded = aliasSignature(fixture, "Bounded"_zc).genericParameters;
  ZC_REQUIRE(bounded.size() == 1);
  ZC_REQUIRE(bounded[0].markerBounds.size() == 1);
  const auto marker = findInventoryDefinition(fixture.session.boundModule().definitions(),
                                              identity::DefinitionKind::Interface, "Marker"_zc);
  ZC_EXPECT(bounded[0].markerBounds[0] == marker);
  const auto& parameters = aliasSignature(fixture, "Dependent"_zc).genericParameters;
  ZC_REQUIRE(parameters.size() == 3);
  for (size_t index = 0; index < parameters.size(); ++index) {
    ZC_EXPECT(parameters[index].index == index);
    ZC_EXPECT(parameters[index].defaultType != zc::none);
  }
  const auto lookup =
      fixture.session.semanticTypes().get(ZC_REQUIRE_NONNULL(parameters[1].defaultType));
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::TypeParameterTypeData>());
  ZC_EXPECT(data.get<type::semantic::TypeParameterTypeData>().parameter == parameters[0].parameter);
}

ZC_TEST("SignatureFactsBuilder normalizes generic alias targets in impl head patterns") {
  constexpr auto declarations = R"zom(class RecoveryOwner {}
interface Iterator { type Item; }
interface Marker {}
interface Use<T> { type Output; }
struct Holder {}
alias Erased<T> = dyn Iterator<Item = T> + Marker;
)zom"_zc;
  SourceFactsFixture expanded(
      zc::str(declarations, "impl Use<Erased<i32>> for Holder { type Output = i32; }\n"_zc));
  SourceFactsFixture canonical(zc::str(
      declarations,
      "impl Use<dyn Iterator<Item = i32> + Marker> for Holder { type Output = i32; }\n"_zc));
  const auto expandedHeads = expanded.signatureFacts().implHeads();
  const auto canonicalHeads = canonical.signatureFacts().implHeads();
  ZC_REQUIRE(expandedHeads.size() == 1 && canonicalHeads.size() == 1);
  ZC_EXPECT(expandedHeads[0].pattern.bytes() == canonicalHeads[0].pattern.bytes());
}

ZC_TEST("SignatureFactsBuilder canonicalizes union, intersection and optional alias uses") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Choice<T> = T | bool;
alias Both<T> = T & bool;
fn expanded(choice: Choice<u8> | str, both: Both<u8> & str,
            optional: Choice<u8>?, nested: Choice<u8>? | str, reduced: Choice<bool>) {}
fn canonical(choice: u8 | bool | str, both: u8 & bool & str,
             optional: u8 | bool | null, nested: u8 | bool | null | str, reduced: bool) {}
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& expanded = sourceCallable(fixture, "expanded"_zc).parameters;
  const auto& canonical = sourceCallable(fixture, "canonical"_zc).parameters;
  ZC_REQUIRE(expanded.size() == 5 && canonical.size() == expanded.size());
  for (size_t index = 0; index < expanded.size(); ++index) {
    ZC_EXPECT(expanded[index].type == canonical[index].type, expanded[index].label.text());
  }
}

ZC_TEST("resolveSourceType expands aliases in lexical body scope and validates arity") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Pair<A, B = A> = (A, B);
alias Middle<A = i32, B> = (A, B);
fn body<T>(value: (T, T)) {
    let expanded: Pair<T> = value;
    let canonical: (T, T) = value;
    let missing: Pair = value;
    let excess: Pair<T, i32, u8> = value;
    let missingAfterDefault: Middle<i32> = value;
}
)zom"_zc;
  SourceFactsFixture fixture(source);
  auto& session = fixture.session;
  const auto& bound = session.boundModule();
  const auto annotations = localTypeAnnotations(bound.tree());
  ZC_REQUIRE(annotations.size() == 5);
  const auto& parameters = sourceCallable(fixture, "body"_zc).parameters;
  ZC_REQUIRE(parameters.size() == 1);
  for (size_t index = 0; index < 2; ++index) {
    const auto resolved = resolveSourceType(bound, session.identityAuthority(),
                                            session.semanticTypes(), annotations[index]);
    ZC_EXPECT(resolved.failures.empty());
    ZC_EXPECT(ZC_REQUIRE_NONNULL(resolved.type) == parameters[0].type);
  }
  const uint64_t expectedCounts[] = {1, 2, 2};
  const uint64_t actualCounts[] = {0, 3, 1};
  for (size_t index = 0; index < zc::arrayPtr(expectedCounts).size(); ++index) {
    const auto syntax = annotations[index + 2];
    const auto resolved =
        resolveSourceType(bound, session.identityAuthority(), session.semanticTypes(), syntax);
    ZC_EXPECT(resolved.type == zc::none);
    ZC_REQUIRE(resolved.failures.size() == 1);
    ZC_EXPECT(resolved.failures[0].primaryNode == syntax);
    expectAliasArityFailure(resolved.failures[0], expectedCounts[index], actualCounts[index]);
  }
}

ZC_TEST("SignatureFactsBuilder validates alias arity in signatures") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
alias Pair<A, B = A> = (A, B);
alias Middle<A = i32, B> = (A, B);
fn missing(value: Pair) {}
fn excess(value: Pair<i32, bool, u8>) {}
fn missingAfterDefault(value: Middle<i32>) {}
)zom"_zc);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 3);
  expectAliasArityFailure(failures[0], 1, 0);
  expectAliasArityFailure(failures[1], 2, 3);
  expectAliasArityFailure(failures[2], 2, 1);
}

ZC_TEST("SignatureFactsBuilder limits alias defaults to preceding type parameters") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
alias Forward<T = U, U = i32> = T;
alias SelfDefault<T = T> = T;
)zom"_zc);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  const zc::StringPtr expectedNames[] = {"U"_zc, "T"_zc};
  ZC_REQUIRE(failures.size() == zc::arrayPtr(expectedNames).size());
  for (size_t index = 0; index < failures.size(); ++index) {
    const auto& failure = failures[index];
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::TypeNameUnresolved);
    ZC_REQUIRE(failure.arguments.size() == 1);
    const auto& argument = failure.arguments[0].variant();
    ZC_REQUIRE(argument.is<SignatureIdentifierDisplayArg>());
    ZC_EXPECT(argument.get<SignatureIdentifierDisplayArg>().identifier.text() ==
              expectedNames[index]);
  }
}

ZC_TEST("SignatureFactsBuilder anchors direct, mutual, generic and default cycles at aliases") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Direct = Direct;
alias Left = Right;
alias Right = Left;
alias Generic<T> = Generic<T>;
alias ViaDefault<T = ViaDefault> = T;
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  const zc::StringPtr declarations[] = {"alias Direct"_zc, "alias Left"_zc, "alias Right"_zc,
                                        "alias Generic"_zc, "alias ViaDefault"_zc};
  ZC_REQUIRE(failures.size() == zc::arrayPtr(declarations).size());
  for (size_t index = 0; index < failures.size(); ++index) {
    ZC_EXPECT(failures[index].diagnostic == SignatureSourceDiagnostic::RecursiveTypeAliasCycle);
    ZC_EXPECT(failures[index].primarySpan.byteStart() ==
              ZC_REQUIRE_NONNULL(source.find(declarations[index])));
    ZC_EXPECT(failures[index].arguments.empty());
  }
}

ZC_TEST("SignatureFactsBuilder rejects a type alias as a dyn principal") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Behavior { fn act(this); }
alias Direct = Behavior;
fn invalid(value: dyn Direct) {}
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::TypeAliasTargetUnsupported};
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder preserves and canonicalizes dyn marker sets") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface I { fn f(this); }
interface M1 {}
interface M2 : M1 {}
alias Plain = dyn I;
alias Single = dyn I + M1;
alias Qualified = dyn I + app::M1;
alias Forward = dyn I + M1 + M2;
alias Reverse = dyn I + M2 + M1;
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& inventory = fixture.session.boundModule().definitions();
  const auto marker1 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M1"_zc);
  const auto marker2 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M2"_zc);
  const auto plain = aliasTarget(fixture, "Plain"_zc);
  const auto single = aliasTarget(fixture, "Single"_zc);
  const auto forward = aliasTarget(fixture, "Forward"_zc);
  ZC_EXPECT(single != plain);
  ZC_EXPECT(forward != single);
  ZC_EXPECT(aliasTarget(fixture, "Qualified"_zc) == single);
  ZC_EXPECT(aliasTarget(fixture, "Reverse"_zc) == forward);
  const identity::DefId oneMarker[] = {marker1};
  const auto twoMarkers = markerPairInCanonicalOrder(fixture, marker1, marker2);
  ZC_EXPECT(existentialType(fixture, single).markers.asPtr() == zc::arrayPtr(oneMarker));
  ZC_EXPECT(existentialType(fixture, forward).markers.asPtr() == twoMarkers.asPtr());
}

ZC_TEST("SignatureFactsBuilder encodes dyn markers beside associated types in impl patterns") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Iterator { type Item; }
interface M1 {}
interface M2 {}
interface Use<T> { type Output; }
struct Holder {}
alias Erased = dyn Iterator<Item = i32> + M2 + M1;
impl Use<dyn Iterator<Item = i32> + M2 + M1> for Holder {
    type Output = i32;
}
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& inventory = fixture.session.boundModule().definitions();
  const auto principal =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "Iterator"_zc);
  const auto item =
      findInventoryDefinition(inventory, identity::DefinitionKind::AssociatedType, "Item"_zc);
  const auto marker1 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M1"_zc);
  const auto marker2 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M2"_zc);
  const auto use =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "Use"_zc);
  const auto holder =
      findInventoryDefinition(inventory, identity::DefinitionKind::Struct, "Holder"_zc);
  const auto& existential = existentialType(fixture, aliasTarget(fixture, "Erased"_zc));
  ZC_EXPECT(existential.principal.definition == principal);
  auto expectedMarkers = markerPairInCanonicalOrder(fixture, marker1, marker2);
  ZC_EXPECT(existential.markers.asPtr() == expectedMarkers.asPtr());
  ZC_REQUIRE(existential.associatedBindings.size() == 1);
  ZC_EXPECT(existential.associatedBindings[0].associated == item);
  const auto element = fixture.session.semanticTypes().get(existential.associatedBindings[0].type);
  ZC_REQUIRE(element.is<type::SemanticTypeLookup>());
  const auto& elementData = element.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(elementData.is<type::semantic::PrimitiveTypeData>());
  ZC_EXPECT(elementData.get<type::semantic::PrimitiveTypeData>().kind == PrimitiveKind::I32);

  zc::Vector<PatternAssociatedTypeBinding> bindings;
  bindings.add(PatternAssociatedTypeBinding{item, TypeKeyPattern::primitive(PrimitiveKind::I32)});
  zc::Vector<TypeKeyPattern> arguments;
  arguments.add(TypeKeyPattern::existential(
      {PatternExistentialInterface{principal, {}}, {}, zc::mv(expectedMarkers), zc::mv(bindings)}));
  const auto expectedPattern = SignatureFactsCanonicalCodec::makeImplPatternKey(
      ImplPattern{PatternInterfaceInstantiation{use, zc::mv(arguments)},
                  TypeKeyPattern::nominal(holder, {})},
      fixture.session.identityAuthority());
  ZC_REQUIRE(expectedPattern != zc::none);
  const auto heads = fixture.signatureFacts().implHeads();
  ZC_REQUIRE(heads.size() == 1);
  ZC_EXPECT(heads[0].pattern.bytes() == ZC_REQUIRE_NONNULL(expectedPattern).bytes());
}

ZC_TEST("SignatureFactsBuilder diagnoses all invalid entries in one dyn marker list") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface I { fn f(this); }
interface M {}
struct NotInterface {}
interface Behavior { fn f(this); }
interface InheritedBehavior : Behavior {}
interface Generic<T> { fn f(this); }
alias MarkerAlias = M;
alias Broken = dyn I + M + Missing + NotInterface + Behavior + InheritedBehavior + Generic
    + MarkerAlias + M + app::M;
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::TypeNameUnresolved,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::TypeAliasTargetUnsupported,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
  };
  ZC_REQUIRE(failures.size() == zc::arrayPtr(expected).size());
  for (size_t index = 0; index < failures.size(); ++index) {
    const auto& failure = failures[index];
    ZC_EXPECT(failure.diagnostic == expected[index]);
    ZC_EXPECT(static_cast<bool>(failure.primaryNode));
    if (failure.diagnostic == SignatureSourceDiagnostic::TypeAliasTargetUnsupported) {
      ZC_EXPECT(failure.arguments.empty());
      continue;
    }
    ZC_REQUIRE(failure.arguments.size() == 1);
    const auto& argument = failure.arguments[0].variant();
    if (failure.diagnostic == SignatureSourceDiagnostic::TypeNameUnresolved) {
      ZC_REQUIRE(argument.is<SignatureIdentifierDisplayArg>());
      ZC_EXPECT(argument.get<SignatureIdentifierDisplayArg>().identifier.text() == "Missing"_zc);
    } else {
      ZC_EXPECT(argument.is<SignatureDefinitionDisplayArg>());
    }
  }
}

ZC_TEST("SignatureFactsBuilder rejects a generic marker shape in a dyn marker list") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface I { fn f(this); }
interface GenericMarker<T> {}
alias Broken = dyn I + GenericMarker;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::GenericMarkerInterfaceNotAllowed,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("resolveSourceType checks local marker inheritance without signature facts") {
  constexpr auto source = R"zom(import core::marker::{Copy};
class RecoveryOwner {}
interface I { fn f(this); }
interface Root {}
interface Left : Root {}
interface Right : Root {}
interface Diamond : Left + Right {}
interface Behavior { fn f(this); }
interface InheritedBehavior : Behavior {}
interface Generic<T> {}
interface CycleA : CycleB {}
interface CycleB : CycleA {}
interface SelfCycle : SelfCycle {}
interface NonLocal : Copy {}
alias Valid = dyn I + Diamond;
alias BadBehavior = dyn I + InheritedBehavior;
alias BadGeneric = dyn I + Generic;
alias BadCycle = dyn I + CycleA;
alias BadSelfCycle = dyn I + SelfCycle;
alias BadNonLocal = dyn I + NonLocal;
)zom"_zc;
  tests::checker_fixture::CheckerAuthoritySession session(source);
  const auto& bound = session.boundModule();
  const auto resolveAlias = [&](zc::StringPtr name) {
    const auto alias =
        findInventoryDefinition(bound.definitions(), identity::DefinitionKind::TypeAlias, name);
    const auto index = bound.definitions().indexOf(alias);
    const auto& entry = bound.definitions().definitions()[ZC_REQUIRE_NONNULL(index)];
    const auto& syntax = bound.tree().node(entry.node);
    ZC_REQUIRE(syntax.kind == ast::SyntaxKind::AliasDecl);
    const ast::NodeId target(syntax.payload.words[ast::kAliasDeclTargetWord]);
    return resolveSourceType(bound, session.identityAuthority(), session.semanticTypes(), target);
  };
  const auto valid = resolveAlias("Valid"_zc);
  ZC_EXPECT(valid.type != zc::none);
  ZC_EXPECT(valid.failures.empty());
  const zc::StringPtr rejected[] = {"BadBehavior"_zc, "BadGeneric"_zc, "BadCycle"_zc,
                                    "BadSelfCycle"_zc, "BadNonLocal"_zc};
  for (const auto name : rejected) {
    const auto result = resolveAlias(name);
    ZC_EXPECT(result.type == zc::none);
    ZC_REQUIRE(result.failures.size() == 1);
    ZC_EXPECT(
        result.failures[0].diagnostic == SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
        name);
  }
}

ZC_TEST("SignatureFactsBuilder publishes distinct behavior and marker impl constraints") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface HasValue { fn value(this) -> i32; }
interface Valid { fn valid(this) -> bool; }
interface Marker {}
struct Plain {}
unsafe impl HasValue for Plain where Plain: Valid, Plain: Marker {}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  const auto heads = result.get<VerifiedSignatureFacts>().implHeads();
  ZC_REQUIRE(heads.size() == 1);
  ZC_EXPECT(heads[0].safety == ImplSafety::UnsafeAssertion);
  ZC_REQUIRE(heads[0].whereConstraints.size() == 2);
  size_t implementsCount = 0;
  size_t markerCount = 0;
  for (const auto& constraint : heads[0].whereConstraints) {
    if (constraint.variant().is<ImplementsConstraint>()) {
      ++implementsCount;
      ZC_EXPECT(constraint.variant().get<ImplementsConstraint>().subject == heads[0].selfType);
    }
    if (constraint.variant().is<MarkerConstraint>()) {
      ++markerCount;
      const auto& marker = constraint.variant().get<MarkerConstraint>();
      ZC_EXPECT(marker.subject == heads[0].selfType);
      ZC_EXPECT(marker.polarity == Polarity::Positive);
    }
  }
  ZC_EXPECT(implementsCount == 1);
  ZC_EXPECT(markerCount == 1);
}

ZC_TEST("SignatureFactsBuilder keeps impl predicate and marker shape failures on the source rail") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Behavior { fn action(this); }
interface Marker {}
struct Plain {}
impl<T> Behavior for Plain where Plain: i32 {}
impl Marker for Plain {}
impl Behavior for Plain;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported,
      SignatureSourceDiagnostic::MarkerInterfaceRequiresBodylessImpl,
      SignatureSourceDiagnostic::BehaviorInterfaceRequiresImplBody,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder rejects an explicit marker impl for an authorized builtin") {
  constexpr auto source = R"zom(class RecoveryOwner {}
import core::marker::{Copy};
unsafe impl Copy for i32;
)zom"_zc;
  auto result = buildSignatures(source, PrimitiveKind::I32);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::ExplicitImplConflictsWithBuiltinMarker);
}

ZC_TEST(
    "SignatureFactsBuilder suppresses impl facts for an interface with an invalid generic bound") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Invalid<T: i32> { type Item; }
struct Plain {}
impl Invalid<i32> for Plain {}
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

}  // namespace zomlang::compiler::checker::signature
