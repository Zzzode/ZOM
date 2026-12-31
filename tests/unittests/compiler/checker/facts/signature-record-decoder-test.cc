// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/canonical/canonical-scalar.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "tests/unittests/compiler/checker/facts/signature-facts-test-support.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::signature {
namespace {

using namespace test;

ZC_TEST("SignatureFactsCanonicalCodec.DecodesAllValueSignatureRecordShapes") {
  tests::checker_fixture::CheckerAuthoritySession session(
      "class RecoveryOwner {}\n"
      "struct Pair { value: i32 }\n"
      "const fixed: i32 = 3;\n"
      "mut const_image: i32 = 1;\n"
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
  identity::DefId recoveryOwnerDefinition;
  for (const auto& entry : session.boundModule().definitions().definitions()) {
    if (entry.record.name() == "fixed"_zc) { fixedDefinition = entry.definition; }
    if (entry.record.name() == "const_image"_zc) { constImageDefinition = entry.definition; }
    if (entry.record.name() == "mirrored"_zc) { mirroredDefinition = entry.definition; }
    if (entry.record.name() == "RecoveryOwner"_zc) { recoveryOwnerDefinition = entry.definition; }
  }
  ZC_REQUIRE(fixedDefinition != identity::DefId{});
  ZC_REQUIRE(constImageDefinition != identity::DefId{});
  ZC_REQUIRE(mirroredDefinition != identity::DefId{});
  ZC_REQUIRE(recoveryOwnerDefinition != identity::DefId{});
  auto typeLookup = session.semanticTypes().get(i32Type);
  ZC_REQUIRE(typeLookup.is<type::SemanticTypeLookup>());
  const auto typeKeyBytes = typeLookup.get<type::SemanticTypeLookup>().key().bytes();
  constexpr zc::StringPtr typeDomain = "zom.semantic-type-key\0"_zcc;
  ZC_REQUIRE(typeKeyBytes.size() > typeDomain.size());
  const auto rawType = typeKeyBytes.slice(typeDomain.size(), typeKeyBytes.size());

  const auto encodeBytes = [](auto&& write) {
    identity::CanonicalEncoder encoder;
    write(encoder);
    return encoder.finish();
  };
  const auto encodeConst = [&](uint64_t magnitude) {
    auto constant = CanonicalConstValue::integer(
        CanonicalInteger::fromScalar(IntegerSign::NonNegative, magnitude));
    auto bytes = SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
        constant, session.module(), identities, session.semanticTypes());
    ZC_REQUIRE(bytes != zc::none);
    return zc::mv(ZC_ASSERT_NONNULL(bytes));
  };
  const auto integerBytes = encodeConst(1);
  const auto mirrorBytes = encodeConst(2);
  auto fieldName = identity::SemanticIdentifier::fromCanonical("field"_zc);
  ZC_REQUIRE(fieldName != zc::none);
  auto fieldNameBytes = encodeBytes([&](identity::CanonicalEncoder& encoder) {
    ZC_IF_SOME(name, fieldName) { name.encode(encoder); }
  });

  struct Parts final {
    identity::DefId definition = identity::DefId{};
    uint8_t kind = static_cast<uint8_t>(identity::DefinitionKind::Static);
    zc::ArrayPtr<const uint8_t> typeBytes;
    uint8_t mutability = static_cast<uint8_t>(Mutability::Mutable);
    bool hasInitializer = true;
    bool hasConstant = false;
    zc::ArrayPtr<const uint8_t> constantBytes;
    bool hasAbi = false;
    uint8_t abi = static_cast<uint8_t>(ExternAbi::Cdecl);
    bool hasMirror = false;
    zc::ArrayPtr<const uint8_t> mirrorBytes;
    uint8_t scopeMode = 0;
    uint8_t modifierMode = 0;
    uint8_t attributeMode = 0;
    uint8_t payloadTag = 0x06;
    bool trailing = false;
  };
  const auto encodeParts = [&](const Parts& parts) {
    identity::CanonicalEncoder encoder;
    auto definitionEntry = identities.definition(parts.definition);
    ZC_REQUIRE(definitionEntry != zc::none);
    ZC_IF_SOME(entry, definitionEntry) { entry.key().encode(encoder); }
    encoder.encodeUint8(parts.kind);
    if (parts.scopeMode == 0) {
      encoder.encodeUint8(0x01);
    } else if (parts.scopeMode == 1) {
      encoder.encodeUint8(0x02);
      encoder.encodeDigest(digest(0x31));
      encoder.encodeUint8(static_cast<uint8_t>(MemberVisibility::Public));
    } else if (parts.scopeMode == 2) {
      encoder.encodeUint8(0x03);
      encoder.encodeDigest(digest(0x31));
    } else {
      encoder.encodeUint8(0x7f);
    }
    if (parts.modifierMode == 0) {
      encoder.encodeSequenceSize(0);
    } else if (parts.modifierMode == 1) {
      encoder.encodeSequenceSize(1);
      encoder.encodeUint8(static_cast<uint8_t>(SignatureModifier::Static));
    } else {
      encoder.encodeSequenceSize(1);
      encoder.encodeUint8(0xff);
    }
    if (parts.attributeMode == 0) {
      encoder.encodeSequenceSize(0);
    } else {
      encoder.encodeSequenceSize(1);
      encoder.encodeDigest(digest(0x41));
      if (parts.attributeMode == 1) {
        encoder.encodeUint8(static_cast<uint8_t>(NormalizedAttribute::MoveReceiver));
      } else {
        encoder.encodeUint8(0xff);
      }
      session.span(0, 1).encode(encoder);
    }
    encoder.encodeUint8(parts.payloadTag);
    const auto typeBytes = parts.typeBytes.size() == 0 ? rawType : parts.typeBytes;
    detail::encodeRaw(encoder, typeBytes);
    encoder.encodeUint8(parts.mutability);
    encoder.encodeBool(parts.hasInitializer);
    if (parts.hasConstant) {
      encoder.encodeSome();
      detail::encodeRaw(encoder, parts.constantBytes);
    } else {
      encoder.encodeNone();
    }
    if (parts.hasAbi) {
      encoder.encodeSome();
      encoder.encodeUint8(parts.abi);
    } else {
      encoder.encodeNone();
    }
    if (parts.hasMirror) {
      encoder.encodeSome();
      detail::encodeRaw(encoder, parts.mirrorBytes);
    } else {
      encoder.encodeNone();
    }
    session.span(0, 1).encode(encoder);
    if (parts.trailing) { encoder.encodeUint8(0x00); }
    return encoder.finish();
  };
  const auto decodeParts = [&](const Parts& parts) {
    auto bytes = encodeParts(parts);
    return SignatureFactsCanonicalCodec::decodeValueSignatureRecord(bytes.asPtr(), session.module(),
                                                                    identities);
  };

  zc::Vector<zc::Array<uint8_t>> typeKeys;
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x01);
    e.encodeUint8(0x01);
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x02);
    e.encodeSequenceSize(1);
    e.encodeDigest(digest(0x22));
  }));
  typeKeys.add(encodeBytes([&](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x03);
    e.encodeSequenceSize(1);
    detail::encodeRaw(e, fieldNameBytes.asPtr());
    e.encodeDigest(digest(0x22));
    e.encodeUint8(0x01);
    e.encodeUint8(0x01);
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x04);
    e.encodeDigest(digest(0x22));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x05);
    e.encodeDigest(digest(0x22));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x06);
    e.encodeDigest(digest(0x22));
    e.encodeUint64(4);
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x07);
    e.encodeSequenceSize(1);
    e.encodeDigest(digest(0x22));
    e.encodeDigest(digest(0x23));
    e.encodeUint8(0x00);
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x07);
    e.encodeSequenceSize(0);
    e.encodeDigest(digest(0x23));
    e.encodeUint8(0x01);
    e.encodeDigest(digest(0x24));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x08);
    e.encodeDigest(digest(0x22));
    e.encodeSequenceSize(1);
    e.encodeDigest(digest(0x23));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x09);
    e.encodeDigest(digest(0x22));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0a);
    e.encodeSequenceSize(2);
    e.encodeDigest(digest(0x22));
    e.encodeDigest(digest(0x23));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0b);
    e.encodeSequenceSize(2);
    e.encodeDigest(digest(0x22));
    e.encodeDigest(digest(0x23));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0c);
    e.encodeUint8(0x01);
    e.encodeDigest(digest(0x22));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0d);
    e.encodeUint8(0x02);
    e.encodeDigest(digest(0x22));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0e);
    e.encodeDigest(digest(0x21));
    e.encodeSequenceSize(0);
    e.encodeSequenceSize(1);
    e.encodeDigest(digest(0x22));
    e.encodeSequenceSize(0);
    e.encodeSequenceSize(1);
    e.encodeDigest(digest(0x23));
    e.encodeSequenceSize(1);
    e.encodeDigest(digest(0x24));
    e.encodeDigest(digest(0x25));
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0f);
    e.encodeDigest(digest(0x21));
    e.encodeSequenceSize(0);
  }));
  typeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x10);
    e.encodeDigest(digest(0x22));
  }));

  Parts base;
  base.definition = mirroredDefinition;
  base.hasMirror = true;
  base.mirrorBytes = mirrorBytes.asPtr();
  for (const auto& typeBytes : typeKeys) {
    Parts parts = base;
    parts.typeBytes = typeBytes.asPtr();
    ZC_EXPECT(decodeParts(parts) != zc::none);
  }

  zc::Vector<zc::Array<uint8_t>> invalidTypeKeys;
  invalidTypeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) { e.encodeUint8(0x01); }));
  invalidTypeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x01);
    e.encodeUint8(0x00);
  }));
  invalidTypeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) { e.encodeUint8(0x02); }));
  invalidTypeKeys.add(encodeBytes([&](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x03);
    e.encodeSequenceSize(1);
    detail::encodeRaw(e, fieldNameBytes.asPtr());
    e.encodeDigest(digest(0x22));
    e.encodeUint8(0x03);
    e.encodeUint8(0x01);
  }));
  invalidTypeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x07);
    e.encodeSequenceSize(0);
    e.encodeDigest(digest(0x23));
    e.encodeUint8(0x02);
  }));
  invalidTypeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0a);
    e.encodeSequenceSize(1);
    e.encodeDigest(digest(0x22));
  }));
  invalidTypeKeys.add(encodeBytes([](identity::CanonicalEncoder& e) { e.encodeUint8(0xff); }));
  for (const auto& typeBytes : invalidTypeKeys) {
    Parts parts = base;
    parts.typeBytes = typeBytes.asPtr();
    ZC_EXPECT(decodeParts(parts) == zc::none);
  }

  zc::Vector<zc::Array<uint8_t>> constValues;
  constValues.add(encodeBytes(
      [&](identity::CanonicalEncoder& e) { detail::encodeRaw(e, integerBytes.asPtr()); }));
  constValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x02);
    e.encodeUint8(0x01);
    e.encodeUint32(0);
  }));
  constValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x02);
    e.encodeUint8(0x02);
    e.encodeUint64(0);
  }));
  constValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x03);
    e.encodeBool(true);
  }));
  constValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x04);
    e.encodeUint32('A');
  }));
  constValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x05);
    e.encodeByteString("hi"_zc.asBytes());
  }));
  constValues.add(encodeBytes([](identity::CanonicalEncoder& e) { e.encodeUint8(0x06); }));
  constValues.add(encodeBytes([](identity::CanonicalEncoder& e) { e.encodeUint8(0x07); }));
  constValues.add(encodeBytes([&](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x08);
    e.encodeSequenceSize(1);
    detail::encodeRaw(e, integerBytes.asPtr());
  }));
  constValues.add(encodeBytes([&](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x09);
    e.encodeSequenceSize(1);
    detail::encodeRaw(e, integerBytes.asPtr());
  }));
  constValues.add(encodeBytes([&](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0a);
    e.encodeSequenceSize(1);
    detail::encodeRaw(e, fieldNameBytes.asPtr());
    detail::encodeRaw(e, integerBytes.asPtr());
  }));
  constValues.add(encodeBytes([&](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x0b);
    e.encodeDigest(digest(0x22));
    e.encodeSequenceSize(1);
    detail::encodeRaw(e, integerBytes.asPtr());
  }));
  for (const auto& constBytes : constValues) {
    Parts parts;
    parts.definition = fixedDefinition;
    parts.kind = static_cast<uint8_t>(identity::DefinitionKind::Constant);
    parts.mutability = static_cast<uint8_t>(Mutability::Const);
    parts.hasConstant = true;
    parts.constantBytes = constBytes.asPtr();
    ZC_EXPECT(decodeParts(parts) != zc::none);
  }

  zc::Vector<zc::Array<uint8_t>> invalidConstValues;
  invalidConstValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x01);
    e.encodeUint8(0x03);
    e.encodeByteString(zc::ArrayPtr<const uint8_t>());
  }));
  invalidConstValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x01);
    e.encodeUint8(0x02);
    e.encodeByteString(zc::ArrayPtr<const uint8_t>());
  }));
  invalidConstValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x01);
    e.encodeUint8(0x01);
    const uint8_t zeroByte[] = {0x00};
    e.encodeByteString(zc::arrayPtr(zeroByte));
  }));
  invalidConstValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x02);
    e.encodeUint8(0x03);
  }));
  invalidConstValues.add(encodeBytes([](identity::CanonicalEncoder& e) {
    e.encodeUint8(0x04);
    e.encodeUint32(0xd800);
  }));
  invalidConstValues.add(encodeBytes([](identity::CanonicalEncoder& e) { e.encodeUint8(0xff); }));
  for (const auto& constBytes : invalidConstValues) {
    Parts parts;
    parts.definition = fixedDefinition;
    parts.kind = static_cast<uint8_t>(identity::DefinitionKind::Constant);
    parts.mutability = static_cast<uint8_t>(Mutability::Const);
    parts.hasConstant = true;
    parts.constantBytes = constBytes.asPtr();
    ZC_EXPECT(decodeParts(parts) == zc::none);
    Parts mirrored = base;
    mirrored.hasAbi = true;
    mirrored.mirrorBytes = constBytes.asPtr();
    ZC_EXPECT(decodeParts(mirrored) == zc::none);
  }

  for (const uint8_t scopeMode : {uint8_t{1}, uint8_t{2}}) {
    Parts parts = base;
    parts.scopeMode = scopeMode;
    ZC_EXPECT(decodeParts(parts) != zc::none);
  }
  {
    Parts parts = base;
    parts.scopeMode = 3;
    ZC_EXPECT(decodeParts(parts) == zc::none);
  }
  {
    Parts parts = base;
    parts.modifierMode = 1;
    ZC_EXPECT(decodeParts(parts) != zc::none);
  }
  {
    Parts parts = base;
    parts.modifierMode = 2;
    ZC_EXPECT(decodeParts(parts) == zc::none);
  }
  {
    Parts parts = base;
    parts.attributeMode = 1;
    ZC_EXPECT(decodeParts(parts) != zc::none);
  }
  {
    Parts parts = base;
    parts.attributeMode = 2;
    ZC_EXPECT(decodeParts(parts) == zc::none);
  }
  {
    Parts parts = base;
    parts.hasAbi = true;
    parts.abi = static_cast<uint8_t>(ExternAbi::Cdecl);
    ZC_EXPECT(decodeParts(parts) != zc::none);
  }
  {
    Parts parts = base;
    parts.hasAbi = true;
    parts.abi = 0xff;
    ZC_EXPECT(decodeParts(parts) == zc::none);
    parts = base;
    parts.mutability = 0x03;
    ZC_EXPECT(decodeParts(parts) == zc::none);
    parts = base;
    parts.payloadTag = 0x05;
    ZC_EXPECT(decodeParts(parts) == zc::none);
    parts = base;
    parts.trailing = true;
    ZC_EXPECT(decodeParts(parts) == zc::none);
    parts = base;
    parts.kind = static_cast<uint8_t>(identity::DefinitionKind::Struct);
    ZC_EXPECT(decodeParts(parts) == zc::none);
  }
  {
    auto unknownDefinition =
        encodeBytes([](identity::CanonicalEncoder& e) { e.encodeDigest(digest(0x99)); });
    ZC_EXPECT(SignatureFactsCanonicalCodec::decodeValueSignatureRecord(
                  unknownDefinition.asPtr(), session.module(), identities) == zc::none);
    auto validBytes = encodeParts(base);
    ZC_EXPECT(SignatureFactsCanonicalCodec::decodeValueSignatureRecord(
                  validBytes.asPtr(), identity::ModuleId{}, identities) == zc::none);
  }
  {
    Parts parts;
    parts.definition = constImageDefinition;
    parts.kind = static_cast<uint8_t>(identity::DefinitionKind::Static);
    parts.mutability = static_cast<uint8_t>(Mutability::Mutable);
    parts.hasConstant = true;
    parts.constantBytes = integerBytes.asPtr();
    ZC_EXPECT(decodeParts(parts) != zc::none);
  }
  {
    Parts parts;
    parts.definition = recoveryOwnerDefinition;
    parts.kind = static_cast<uint8_t>(identity::DefinitionKind::Class);
    ZC_EXPECT(decodeParts(parts) != zc::none);
    parts.hasConstant = true;
    parts.constantBytes = integerBytes.asPtr();
    parts.mutability = static_cast<uint8_t>(Mutability::Const);
    ZC_EXPECT(decodeParts(parts) == zc::none);
  }
}

}  // namespace

}  // namespace zomlang::compiler::checker::signature
