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
#include "compiler/basic/sort.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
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

ZC_TEST("SignatureFactsCanonicalCodec.ObjectSafetyCausesOrderByCanonicalBytes") {
  SignatureFixture fixture;
  // The fixture registers distinct definitions of these kinds; the cause
  // encoder only consumes the DefId key, so either kind stands in for methods.
  const auto first = fixture.definition(identity::DefinitionKind::Function);
  const auto second = fixture.definition(identity::DefinitionKind::Class);
  ZC_REQUIRE(first.isValid() && second.isValid() && first != second);
  const auto module = fixture.session.boundModule().module();
  const auto& identities = fixture.session.identityAuthority();
  const auto& types = fixture.session.semanticTypes();

  auto encodeCause = [&](identity::DefId def) {
    ObjectSafetyCause cause(GenericMethodCause{def});
    auto bytes =
        SignatureFactsCanonicalCodec::encodeObjectSafetyCause(cause, module, identities, types);
    ZC_REQUIRE(bytes != zc::none);
    return zc::mv(ZC_ASSERT_NONNULL(bytes));
  };
  auto firstBytes = encodeCause(first);
  auto secondBytes = encodeCause(second);
  ZC_EXPECT(firstBytes.asPtr() != secondBytes.asPtr());

  auto order = [](zc::Array<uint8_t> a, zc::Array<uint8_t> b) {
    zc::Vector<zc::Array<uint8_t>> values;
    values.add(zc::mv(a));
    values.add(zc::mv(b));
    basic::stableSort(values.asPtr(), [](const auto& left, const auto& right) {
      return lessBytes(left.asPtr(), right.asPtr());
    });
    ZC_EXPECT(lessBytes(values[0].asPtr(), values[1].asPtr()));
    return values;
  };
  auto forward = order(zc::mv(firstBytes), zc::mv(secondBytes));
  auto reversed = order(encodeCause(second), encodeCause(first));
  // Sorting is order-independent: reversing analyzer declaration order yields
  // the same strict canonical order the encoder requires.
  ZC_EXPECT(forward[0].asPtr() == reversed[0].asPtr());
  ZC_EXPECT(forward[1].asPtr() == reversed[1].asPtr());
}

ZC_TEST("SignatureFactsCanonicalCodec.EnforcesRuntimeConstantMirrorInvariants") {
  tests::checker_fixture::CheckerAuthoritySession session(
      "class RecoveryOwner {}\nstruct Pair { value: i32 }\n"
      "const fixed: i32 = 3;\nmut const_image: i32 = 1;\n"
      "mut mirrored: i32 = const_image + 1;\n"_zc);
  const auto& identities = session.identityAuthority();
  auto canonical = session.semanticTypes().canonicalizeClosed(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
  auto interned =
      session.semanticTypes().intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  const auto i32Type = interned.get<type::SemanticTypeInterned>().id;
  identity::DefId fixedDefinition;
  identity::DefId constImageDefinition;
  identity::DefId mirroredDefinition;
  for (const auto& entry : session.boundModule().definitions().definitions()) {
    if (entry.record.name() == "fixed"_zc) { fixedDefinition = entry.definition; }
    if (entry.record.name() == "const_image"_zc) { constImageDefinition = entry.definition; }
    if (entry.record.name() == "mirrored"_zc) { mirroredDefinition = entry.definition; }
  }
  ZC_REQUIRE(fixedDefinition != identity::DefId{});
  ZC_REQUIRE(constImageDefinition != identity::DefId{});
  ZC_REQUIRE(mirroredDefinition != identity::DefId{});
  const auto integerConstant = [](uint64_t magnitude) {
    return CanonicalConstValue::integer(
        CanonicalInteger::fromScalar(IntegerSign::NonNegative, magnitude));
  };
  const auto encode = [&](const SemanticSignature& signature) {
    return SignatureFactsCanonicalCodec::encodeSignature(signature, session.module(), identities,
                                                         session.semanticTypes());
  };
  const auto makeSignature = [&](identity::DefId definition, identity::DefinitionKind kind,
                                 Mutability mutability, bool hasInitializer,
                                 zc::Maybe<CanonicalConstValue> constantValue,
                                 zc::Maybe<CanonicalConstValue> mirror) {
    zc::Maybe<ExternAbi> noAbi;
    return SemanticSignature{definition,
                             kind,
                             SignatureScope(ModuleDefinitionSignatureScope{}),
                             zc::Vector<SignatureModifier>(),
                             zc::Vector<NormalizedAttributeFact>(),
                             SemanticSignaturePayload(ValueSignature{
                                 i32Type, mutability, hasInitializer, zc::mv(constantValue),
                                 zc::mv(noAbi), zc::mv(mirror)}),
                             session.span(0, 1)};
  };
  // A dynamic mutable initializer mirror encodes only with no constant image.
  ZC_EXPECT(encode(makeSignature(mirroredDefinition, identity::DefinitionKind::Static,
                                 Mutability::Mutable, true, zc::none, integerConstant(2))) !=
            zc::none);
  ZC_EXPECT(encode(makeSignature(constImageDefinition, identity::DefinitionKind::Static,
                                 Mutability::Mutable, true, integerConstant(1), zc::none)) !=
            zc::none);
  ZC_EXPECT(encode(makeSignature(fixedDefinition, identity::DefinitionKind::Constant,
                                 Mutability::Const, true, integerConstant(3), zc::none)) !=
            zc::none);
  // Separate constant image and mirror cannot coexist on one binding.
  ZC_EXPECT(encode(makeSignature(mirroredDefinition, identity::DefinitionKind::Static,
                                 Mutability::Mutable, true, integerConstant(1),
                                 integerConstant(2))) == zc::none);
  // Immutable static and constant bindings never carry a runtime mirror.
  ZC_EXPECT(encode(makeSignature(constImageDefinition, identity::DefinitionKind::Static,
                                 Mutability::Const, true, integerConstant(1),
                                 integerConstant(2))) == zc::none);
  ZC_EXPECT(
      encode(makeSignature(fixedDefinition, identity::DefinitionKind::Constant, Mutability::Const,
                           true, integerConstant(3), integerConstant(2))) == zc::none);
  // A mutable static mirror requires an initializer.
  ZC_EXPECT(encode(makeSignature(mirroredDefinition, identity::DefinitionKind::Static,
                                 Mutability::Mutable, false, zc::none, integerConstant(2))) ==
            zc::none);
}

}  // namespace

ZC_TEST("SignatureFactsCanonicalCodec.RejectsMalformedRuntimeConstantMirrorBinaryRecords") {
  tests::checker_fixture::CheckerAuthoritySession session(
      "class RecoveryOwner {}\nstruct Pair { value: i32 }\n"
      "const fixed: i32 = 3;\nmut const_image: i32 = 1;\n"
      "mut mirrored: i32 = const_image + 1;\n"_zc);
  const auto& identities = session.identityAuthority();
  auto canonical = session.semanticTypes().canonicalizeClosed(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
  auto interned =
      session.semanticTypes().intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  const auto i32Type = interned.get<type::SemanticTypeInterned>().id;
  identity::DefId fixedDefinition;
  identity::DefId constImageDefinition;
  identity::DefId mirroredDefinition;
  for (const auto& entry : session.boundModule().definitions().definitions()) {
    if (entry.record.name() == "fixed"_zc) fixedDefinition = entry.definition;
    if (entry.record.name() == "const_image"_zc) constImageDefinition = entry.definition;
    if (entry.record.name() == "mirrored"_zc) mirroredDefinition = entry.definition;
  }
  ZC_REQUIRE(fixedDefinition != identity::DefId{});
  ZC_REQUIRE(constImageDefinition != identity::DefId{});
  ZC_REQUIRE(mirroredDefinition != identity::DefId{});
  auto typeLookup = session.semanticTypes().get(i32Type);
  ZC_REQUIRE(typeLookup.is<type::SemanticTypeLookup>());
  const auto typeKeyBytes = typeLookup.get<type::SemanticTypeLookup>().key().bytes();
  constexpr zc::StringPtr typeDomain = "zom.semantic-type-key\0"_zcc;
  ZC_REQUIRE(typeKeyBytes.size() > typeDomain.size());
  const auto rawType = typeKeyBytes.slice(typeDomain.size(), typeKeyBytes.size());

  const auto integerConstant = [](uint64_t magnitude) {
    return CanonicalConstValue::integer(
        CanonicalInteger::fromScalar(IntegerSign::NonNegative, magnitude));
  };
  const auto encodeConst = [&](uint64_t magnitude) {
    auto bytes = SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
        integerConstant(magnitude), session.module(), identities, session.semanticTypes());
    ZC_REQUIRE(bytes != zc::none);
    return zc::mv(ZC_ASSERT_NONNULL(bytes));
  };
  struct RecordSpec final {
    identity::DefId definition;
    identity::DefinitionKind kind;
    Mutability mutability;
    bool hasInitializer;
    bool hasConstant;
    bool hasMirror;
    bool corruptMirrorTag;
  };
  const auto encodeRecord = [&](const RecordSpec& spec) {
    identity::CanonicalEncoder encoder;
    auto definitionEntry = identities.definition(spec.definition);
    ZC_REQUIRE(definitionEntry != zc::none);
    ZC_IF_SOME(entry, definitionEntry) { entry.key().encode(encoder); }
    encoder.encodeUint8(static_cast<uint8_t>(spec.kind));
    encoder.encodeUint8(0x01);
    encoder.encodeSequenceSize(0);
    encoder.encodeSequenceSize(0);
    encoder.encodeUint8(0x06);
    detail::encodeRaw(encoder, rawType);
    encoder.encodeUint8(static_cast<uint8_t>(spec.mutability));
    encoder.encodeBool(spec.hasInitializer);
    if (spec.hasConstant) {
      encoder.encodeSome();
      auto bytes = encodeConst(1);
      detail::encodeRaw(encoder, bytes.asPtr());
    } else {
      encoder.encodeNone();
    }
    encoder.encodeNone();
    if (spec.hasMirror) {
      encoder.encodeSome();
      if (spec.corruptMirrorTag) {
        encoder.encodeUint8(0x7f);
      } else {
        auto bytes = encodeConst(2);
        detail::encodeRaw(encoder, bytes.asPtr());
      }
    } else {
      encoder.encodeNone();
    }
    session.span(0, 1).encode(encoder);
    return encoder.finish();
  };
  const auto decode = [&](zc::ArrayPtr<const uint8_t> bytes) {
    return SignatureFactsCanonicalCodec::decodeValueSignatureRecord(bytes, session.module(),
                                                                    identities);
  };
  const RecordSpec mirroredSpec{mirroredDefinition,
                                identity::DefinitionKind::Static,
                                Mutability::Mutable,
                                true,
                                false,
                                true,
                                false};
  auto validMirror = decode(encodeRecord(mirroredSpec).asPtr());
  ZC_REQUIRE(validMirror != zc::none);
  ZC_IF_SOME(decoded, validMirror) {
    ZC_EXPECT(decoded.definition == mirroredDefinition);
    ZC_EXPECT(decoded.definitionKind == identity::DefinitionKind::Static);
    ZC_EXPECT(decoded.mutability == Mutability::Mutable);
    ZC_EXPECT(decoded.hasInitializer);
    ZC_EXPECT(!decoded.hasConstantValue);
    ZC_EXPECT(decoded.hasRuntimeConstantMirror);
  }
  const RecordSpec constantImageSpec{constImageDefinition,
                                     identity::DefinitionKind::Static,
                                     Mutability::Mutable,
                                     true,
                                     true,
                                     false,
                                     false};
  ZC_EXPECT(decode(encodeRecord(constantImageSpec).asPtr()) != zc::none);
  // A mirror may never coexist with a stored constant image.
  const RecordSpec coexistSpec{mirroredDefinition,
                               identity::DefinitionKind::Static,
                               Mutability::Mutable,
                               true,
                               true,
                               true,
                               false};
  ZC_EXPECT(decode(encodeRecord(coexistSpec).asPtr()) == zc::none);
  // Constant and immutable static bindings never carry a runtime mirror.
  const RecordSpec constantMirrorSpec{fixedDefinition,
                                      identity::DefinitionKind::Constant,
                                      Mutability::Const,
                                      true,
                                      true,
                                      true,
                                      false};
  ZC_EXPECT(decode(encodeRecord(constantMirrorSpec).asPtr()) == zc::none);
  const RecordSpec immutableStaticMirrorSpec{constImageDefinition,
                                             identity::DefinitionKind::Static,
                                             Mutability::Const,
                                             true,
                                             true,
                                             true,
                                             false};
  ZC_EXPECT(decode(encodeRecord(immutableStaticMirrorSpec).asPtr()) == zc::none);
  const RecordSpec immutableStaticImagelessMirrorSpec{constImageDefinition,
                                                      identity::DefinitionKind::Static,
                                                      Mutability::Const,
                                                      true,
                                                      false,
                                                      true,
                                                      false};
  ZC_EXPECT(decode(encodeRecord(immutableStaticImagelessMirrorSpec).asPtr()) == zc::none);
  // A mutable static mirror requires an initializer.
  const RecordSpec uninitializedMirrorSpec{mirroredDefinition,
                                           identity::DefinitionKind::Static,
                                           Mutability::Mutable,
                                           false,
                                           false,
                                           true,
                                           false};
  ZC_EXPECT(decode(encodeRecord(uninitializedMirrorSpec).asPtr()) == zc::none);
  // The mirror constant kind tag must be a known canonical value tag.
  const RecordSpec invalidKindSpec{mirroredDefinition,
                                   identity::DefinitionKind::Static,
                                   Mutability::Mutable,
                                   true,
                                   false,
                                   true,
                                   true};
  ZC_EXPECT(decode(encodeRecord(invalidKindSpec).asPtr()) == zc::none);
  // The record definition-kind byte must be a known kind and match the identity.
  auto invalidDefinitionKind = encodeRecord(mirroredSpec);
  ZC_REQUIRE(invalidDefinitionKind.size() > 32);
  invalidDefinitionKind[32] = 0xff;
  ZC_EXPECT(decode(invalidDefinitionKind.asPtr()) == zc::none);
}

}  // namespace zomlang::compiler::checker::signature
