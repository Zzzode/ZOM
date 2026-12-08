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

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/facts/signature-facts.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "tests/unittests/compiler/checker/facts/signature-facts-test-support.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/encoding.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::signature {
namespace {

using namespace test;
using namespace tests::test_identity_detail;

namespace {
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

}  // namespace
}  // namespace zomlang::compiler::checker::signature
