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
// See the License for the specific language governing permissions and
// limitations under the License.

#include <cstdint>

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-scalar.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/identity/key/source-key.h"

namespace zomlang::compiler::checker::signature {
namespace {

constexpr uint64_t kMaximumDecodedSequence = 4096;
constexpr uint64_t kMaximumDecodedBytes = 1024 * 1024;
constexpr uint32_t kMaximumDecodedConstDepth = 64;

bool decodeDigest(identity::CanonicalDecoder& decoder) {
  return decoder.decodeDigest() != zc::none;
}

bool decodeDigestSequence(identity::CanonicalDecoder& decoder) {
  auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
  if (count == zc::none) return false;
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    if (!decodeDigest(decoder)) return false;
  }
  return true;
}

bool decodeTypeInterface(identity::CanonicalDecoder& decoder) {
  return decodeDigest(decoder) && decodeDigestSequence(decoder);
}

bool decodeTypeKey(identity::CanonicalDecoder& decoder) {
  auto tagValue = decoder.decodeUint8();
  if (tagValue == zc::none) return false;
  const auto tag = ZC_ASSERT_NONNULL(tagValue);
  switch (tag) {
    case 0x01: {
      auto kind = decoder.decodeUint8();
      if (kind == zc::none) return false;
      const auto value = ZC_ASSERT_NONNULL(kind);
      return value >= 0x01 && value <= 0x13;
    }
    case 0x02:
      return decodeDigestSequence(decoder);
    case 0x0a:
    case 0x0b: {
      auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
      if (count == zc::none || ZC_ASSERT_NONNULL(count) < 2) return false;
      for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
        if (!decodeDigest(decoder)) return false;
      }
      return true;
    }
    case 0x03: {
      auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
      if (count == zc::none) return false;
      for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
        auto name = identity::SemanticIdentifier::decodeCanonical(decoder);
        if (name == zc::none || !decodeDigest(decoder)) return false;
        auto mutability = decoder.decodeUint8();
        auto presence = decoder.decodeUint8();
        if (mutability == zc::none || presence == zc::none) return false;
        const auto mutabilityByte = ZC_ASSERT_NONNULL(mutability);
        const auto presenceByte = ZC_ASSERT_NONNULL(presence);
        if ((mutabilityByte != 0x01 && mutabilityByte != 0x02) ||
            (presenceByte != 0x01 && presenceByte != 0x02)) {
          return false;
        }
      }
      return true;
    }
    case 0x04:
    case 0x05:
      return decodeDigest(decoder);
    case 0x06:
      return decodeDigest(decoder) && decoder.decodeUint64() != zc::none;
    case 0x07: {
      if (!decodeDigestSequence(decoder) || !decodeDigest(decoder)) return false;
      auto raises = decoder.decodeUint8();
      if (raises == zc::none) return false;
      const auto raisesByte = ZC_ASSERT_NONNULL(raises);
      if (raisesByte == 0x00) return true;
      return raisesByte == 0x01 && decodeDigest(decoder);
    }
    case 0x08:
      return decodeDigest(decoder) && decodeDigestSequence(decoder);
    case 0x09:
    case 0x10:
      return decodeDigest(decoder);
    case 0x0c:
    case 0x0d: {
      auto mutability = decoder.decodeUint8();
      if (mutability == zc::none) return false;
      const auto byte = ZC_ASSERT_NONNULL(mutability);
      return (byte == 0x01 || byte == 0x02) && decodeDigest(decoder);
    }
    case 0x0e: {
      if (!decodeTypeInterface(decoder)) return false;
      auto additional = decoder.decodeSequenceSize(kMaximumDecodedSequence);
      if (additional == zc::none) return false;
      for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(additional); ++index) {
        if (!decodeTypeInterface(decoder)) return false;
      }
      if (!decodeDigestSequence(decoder)) return false;
      auto bindings = decoder.decodeSequenceSize(kMaximumDecodedSequence);
      if (bindings == zc::none) return false;
      for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(bindings); ++index) {
        if (!decodeDigest(decoder) || !decodeDigest(decoder)) return false;
      }
      return true;
    }
    case 0x0f:
      return decodeTypeInterface(decoder);
    default:
      return false;
  }
}

bool decodeConstValue(identity::CanonicalDecoder& decoder, uint32_t depth) {
  if (depth > kMaximumDecodedConstDepth) return false;
  auto tagValue = decoder.decodeUint8();
  if (tagValue == zc::none) return false;
  switch (ZC_ASSERT_NONNULL(tagValue)) {
    case 0x01: {
      auto sign = decoder.decodeUint8();
      auto magnitude = decoder.decodeByteString(64);
      if (sign == zc::none || magnitude == zc::none) return false;
      const auto signByte = ZC_ASSERT_NONNULL(sign);
      if (signByte != 0x01 && signByte != 0x02) return false;
      const auto& bytes = ZC_ASSERT_NONNULL(magnitude);
      if (signByte == 0x02 && bytes.size() == 0) return false;
      return bytes.size() == 0 || bytes[0] != 0;
    }
    case 0x02: {
      auto width = decoder.decodeUint8();
      if (width == zc::none) return false;
      const auto widthByte = ZC_ASSERT_NONNULL(width);
      if (widthByte == 0x01) return decoder.decodeUint32() != zc::none;
      return widthByte == 0x02 && decoder.decodeUint64() != zc::none;
    }
    case 0x03:
      return decoder.decodeBool() != zc::none;
    case 0x04: {
      auto scalar = decoder.decodeUint32();
      if (scalar == zc::none) return false;
      const auto value = ZC_ASSERT_NONNULL(scalar);
      return value <= 0x10ffff && !(value >= 0xd800 && value <= 0xdfff);
    }
    case 0x05:
      return decoder.decodeByteString(kMaximumDecodedBytes) != zc::none;
    case 0x06:
    case 0x07:
      return true;
    case 0x08:
    case 0x09: {
      auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
      if (count == zc::none) return false;
      for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
        if (!decodeConstValue(decoder, depth + 1)) return false;
      }
      return true;
    }
    case 0x0a: {
      auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
      if (count == zc::none) return false;
      for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
        auto name = identity::SemanticIdentifier::decodeCanonical(decoder);
        if (name == zc::none || !decodeConstValue(decoder, depth + 1)) return false;
      }
      return true;
    }
    case 0x0b: {
      if (!decodeDigest(decoder)) return false;
      auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
      if (count == zc::none) return false;
      for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
        if (!decodeConstValue(decoder, depth + 1)) return false;
      }
      return true;
    }
    default:
      return false;
  }
}

bool decodeOptionTag(identity::CanonicalDecoder& decoder, bool& present) {
  auto tag = decoder.decodeUint8();
  if (tag == zc::none) return false;
  const auto value = ZC_ASSERT_NONNULL(tag);
  if (value == 0x00) {
    present = false;
    return true;
  }
  if (value == 0x01) {
    present = true;
    return true;
  }
  return false;
}

bool decodeScope(identity::CanonicalDecoder& decoder) {
  auto tag = decoder.decodeUint8();
  if (tag == zc::none) return false;
  switch (ZC_ASSERT_NONNULL(tag)) {
    case 0x01:
      return true;
    case 0x02: {
      if (!decodeDigest(decoder)) return false;
      auto visibility = decoder.decodeUint8();
      if (visibility == zc::none) return false;
      const auto byte = ZC_ASSERT_NONNULL(visibility);
      return byte == static_cast<uint8_t>(MemberVisibility::Public) ||
             byte == static_cast<uint8_t>(MemberVisibility::Private);
    }
    case 0x03:
      return decodeDigest(decoder);
    default:
      return false;
  }
}

bool decodeModifiers(identity::CanonicalDecoder& decoder) {
  auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
  if (count == zc::none) return false;
  uint8_t previous = 0;
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto tag = decoder.decodeUint8();
    if (tag == zc::none) return false;
    const auto byte = ZC_ASSERT_NONNULL(tag);
    if (byte <= previous ||
        !detail::isKnownEnum(static_cast<SignatureModifier>(byte), SignatureModifier::Static,
                             SignatureModifier::Abstract)) {
      return false;
    }
    previous = byte;
  }
  return true;
}

bool decodeSpan(identity::CanonicalDecoder& decoder, const identity::ModuleKey& moduleKey) {
  auto source = identity::SourceFileKey::decodeCanonical(decoder);
  if (source == zc::none) return false;
  auto start = decoder.decodeUint64();
  auto end = decoder.decodeUint64();
  if (start == zc::none || end == zc::none) return false;
  if (ZC_ASSERT_NONNULL(start) > ZC_ASSERT_NONNULL(end)) return false;
  const auto moduleCrate = moduleKey.crate().encode();
  const auto sourceCrate = ZC_ASSERT_NONNULL(source).crate().encode();
  return moduleCrate.asPtr() == sourceCrate.asPtr();
}

bool decodeAttributes(identity::CanonicalDecoder& decoder, const identity::ModuleKey& moduleKey) {
  auto count = decoder.decodeSequenceSize(kMaximumDecodedSequence);
  if (count == zc::none) return false;
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    if (!decodeDigest(decoder)) return false;
    auto attribute = decoder.decodeUint8();
    if (attribute == zc::none) return false;
    const auto byte = ZC_ASSERT_NONNULL(attribute);
    if (!detail::isKnownEnum(static_cast<NormalizedAttribute>(byte),
                             NormalizedAttribute::MoveReceiver,
                             NormalizedAttribute::MoveReceiver)) {
      return false;
    }
    if (!decodeSpan(decoder, moduleKey)) return false;
  }
  return true;
}

}  // namespace

zc::Maybe<DecodedValueSignatureRecord> SignatureFactsCanonicalCodec::decodeValueSignatureRecord(
    zc::ArrayPtr<const uint8_t> bytes, identity::ModuleId owningModule,
    const CheckerIdentityAuthority& identities) {
  if (owningModule == identity::ModuleId{} || !owningModule.isValid()) return zc::none;
  auto moduleEntry = identities.module(owningModule);
  if (moduleEntry == zc::none) return zc::none;
  const auto& moduleKey = ZC_ASSERT_NONNULL(moduleEntry).key();

  identity::CanonicalDecoder decoder(bytes);
  auto definitionDigest = decoder.decodeDigest();
  if (definitionDigest == zc::none) return zc::none;
  identity::DefId definition;
  identity::DefinitionKind actualKind = identity::DefinitionKind::ModuleAlias;
  bool localDefinition = false;
  ZC_IF_SOME(digestValue, definitionDigest) {
    auto definitionKey = identity::DefinitionKey::fromBytes(digestValue.bytes());
    if (definitionKey == zc::none) return zc::none;
    auto definitionEntry = identities.definition(ZC_ASSERT_NONNULL(definitionKey));
    if (definitionEntry == zc::none) return zc::none;
    ZC_IF_SOME(entry, definitionEntry) {
      definition = entry.handle();
      actualKind = entry.record().kind();
      const auto ownerKey = entry.record().module().encode();
      const auto currentKey = moduleKey.encode();
      localDefinition = ownerKey.asPtr() == currentKey.asPtr();
    }
  }
  if (definition == identity::DefId{} || !localDefinition) return zc::none;

  auto kindByte = decoder.decodeUint8();
  if (kindByte == zc::none) return zc::none;
  const auto encodedKind = static_cast<identity::DefinitionKind>(ZC_ASSERT_NONNULL(kindByte));
  if (!identity::isDefinitionKindValue(encodedKind) || encodedKind != actualKind) return zc::none;
  if (!decodeScope(decoder) || !decodeModifiers(decoder) || !decodeAttributes(decoder, moduleKey)) {
    return zc::none;
  }
  auto payloadTag = decoder.decodeUint8();
  if (payloadTag == zc::none || ZC_ASSERT_NONNULL(payloadTag) != 0x06) return zc::none;
  if (!decodeTypeKey(decoder)) return zc::none;

  auto mutabilityByte = decoder.decodeUint8();
  if (mutabilityByte == zc::none) return zc::none;
  const auto mutabilityValue = ZC_ASSERT_NONNULL(mutabilityByte);
  if (mutabilityValue != static_cast<uint8_t>(Mutability::Const) &&
      mutabilityValue != static_cast<uint8_t>(Mutability::Mutable)) {
    return zc::none;
  }
  const auto mutability = static_cast<Mutability>(mutabilityValue);
  auto hasInitializerValue = decoder.decodeBool();
  if (hasInitializerValue == zc::none) return zc::none;
  const bool hasInitializer = ZC_ASSERT_NONNULL(hasInitializerValue);

  bool hasConstant = false;
  if (!decodeOptionTag(decoder, hasConstant)) return zc::none;
  if (hasConstant && !decodeConstValue(decoder, 0)) return zc::none;

  bool hasAbi = false;
  if (!decodeOptionTag(decoder, hasAbi)) return zc::none;
  if (hasAbi) {
    auto abi = decoder.decodeUint8();
    if (abi == zc::none) return zc::none;
    if (!detail::isKnownEnum(static_cast<ExternAbi>(ZC_ASSERT_NONNULL(abi)), ExternAbi::Cdecl,
                             ExternAbi::ZomNative)) {
      return zc::none;
    }
  }

  bool hasMirror = false;
  if (!decodeOptionTag(decoder, hasMirror)) return zc::none;
  if (hasMirror && !decodeConstValue(decoder, 0)) return zc::none;
  if (!decodeSpan(decoder, moduleKey) || !decoder.finished()) return zc::none;

  if (encodedKind == identity::DefinitionKind::Constant) {
    if (!hasInitializer || mutability != Mutability::Const || !hasConstant || hasMirror) {
      return zc::none;
    }
  } else if (encodedKind == identity::DefinitionKind::Static) {
    if (mutability == Mutability::Const) {
      if (hasInitializer != hasConstant || hasMirror) return zc::none;
    }
    if (hasMirror && (mutability != Mutability::Mutable || !hasInitializer || hasConstant)) {
      return zc::none;
    }
  } else if (hasConstant || hasMirror) {
    return zc::none;
  }

  return DecodedValueSignatureRecord{definition,     encodedKind, mutability,
                                     hasInitializer, hasConstant, hasMirror};
}

}  // namespace zomlang::compiler::checker::signature
