// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/graph/module-skeleton-query.h"
#include "compiler/binder/stable/stable-binding-codec.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"

namespace zomlang::compiler::binder {

namespace {

constexpr uint64_t kMaximumProjectionValueBytes = 134217728;

bool hasProjectionDomain(zc::ArrayPtr<const uint8_t> bytes, zc::StringPtr domain) {
  return bytes.size() > domain.size() && bytes[domain.size()] == 0x00 &&
         bytes.first(domain.size()) == domain.asBytes();
}

zc::Array<uint8_t> withProjectionDomain(zc::StringPtr domain, zc::ArrayPtr<const uint8_t> record) {
  zc::Vector<uint8_t> result(domain.size() + 1 + record.size());
  result.addAll(domain.asBytes());
  result.add(0x00);
  result.addAll(record);
  return result.releaseAsArray();
}

template <typename T>
zc::Array<uint8_t> encodeProjectionValue(zc::StringPtr domain, const T& value) {
  identity::CanonicalEncoder record;
  const auto encoded = StableBindingCodec<T>::encode(value);
  record.encodeByteString(encoded.asPtr());
  return withProjectionDomain(domain, record.finish().asPtr());
}

template <typename T>
zc::Maybe<T> decodeProjectionValue(zc::StringPtr domain, zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() > kMaximumProjectionValueBytes || !hasProjectionDomain(bytes, domain)) {
    return zc::none;
  }
  identity::CanonicalDecoder decoder(bytes.slice(domain.size() + 1, bytes.size()));
  auto encoded = decoder.decodeByteString(kMaximumProjectionValueBytes);
  if (encoded == zc::none || !decoder.finished()) { return zc::none; }
  auto value = StableBindingCodec<T>::decode(ZC_ASSERT_NONNULL(encoded).asPtr());
  return value != zc::none &&
                 encodeProjectionValue(domain, ZC_ASSERT_NONNULL(value)).asPtr() == bytes
             ? zc::mv(value)
             : zc::none;
}

zc::Array<uint8_t> encodeBindingVisibilityValue(const zc::Maybe<MemberVisibility>& value) {
  identity::CanonicalEncoder record;
  ZC_IF_SOME(visibility, value) {
    record.encodeSome();
    record.encodeUint8(static_cast<uint8_t>(visibility));
  } else {
    record.encodeNone();
  }
  return withProjectionDomain("zom.query.binding-visibility-value"_zcc, record.finish().asPtr());
}

zc::Maybe<zc::Maybe<MemberVisibility>> decodeBindingVisibilityValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  constexpr auto domain = "zom.query.binding-visibility-value"_zcc;
  if (bytes.size() > kMaximumProjectionValueBytes || !hasProjectionDomain(bytes, domain)) {
    return zc::none;
  }
  identity::CanonicalDecoder decoder(bytes.slice(domain.size() + 1, bytes.size()));
  auto tag = decoder.decodeUint8();
  if (tag == zc::none) { return zc::none; }
  zc::Maybe<MemberVisibility> result;
  if (ZC_ASSERT_NONNULL(tag) == 0x01) {
    auto encoded = decoder.decodeUint8();
    if (encoded == zc::none) { return zc::none; }
    const auto visibility = static_cast<MemberVisibility>(ZC_ASSERT_NONNULL(encoded));
    if (visibility < MemberVisibility::Public || visibility > MemberVisibility::Protected) {
      return zc::none;
    }
    result = visibility;
  } else if (ZC_ASSERT_NONNULL(tag) != 0x00) {
    return zc::none;
  }
  return decoder.finished() && encodeBindingVisibilityValue(result).asPtr() == bytes
             ? zc::Maybe<zc::Maybe<MemberVisibility>>(zc::mv(result))
             : zc::none;
}

zc::Array<uint8_t> encodeImportTargetValue(const zc::Maybe<StableImportFact>& value) {
  identity::CanonicalEncoder record;
  ZC_IF_SOME(import, value) {
    const auto encoded = StableBindingCodec<StableImportFact>::encode(import);
    record.encodeSome();
    record.encodeByteString(encoded.asPtr());
  } else {
    record.encodeNone();
  }
  return withProjectionDomain("zom.query.import-target-value"_zcc, record.finish().asPtr());
}

zc::Maybe<zc::Maybe<StableImportFact>> decodeImportTargetValue(zc::ArrayPtr<const uint8_t> bytes) {
  constexpr auto domain = "zom.query.import-target-value"_zcc;
  if (bytes.size() > kMaximumProjectionValueBytes || !hasProjectionDomain(bytes, domain)) {
    return zc::none;
  }
  identity::CanonicalDecoder decoder(bytes.slice(domain.size() + 1, bytes.size()));
  auto tag = decoder.decodeUint8();
  if (tag == zc::none) { return zc::none; }
  zc::Maybe<StableImportFact> result;
  if (ZC_ASSERT_NONNULL(tag) == 0x01) {
    auto encoded = decoder.decodeByteString(kMaximumProjectionValueBytes);
    if (encoded == zc::none) { return zc::none; }
    auto import = StableBindingCodec<StableImportFact>::decode(ZC_ASSERT_NONNULL(encoded).asPtr());
    if (import == zc::none) { return zc::none; }
    result = zc::mv(ZC_ASSERT_NONNULL(import));
  } else if (ZC_ASSERT_NONNULL(tag) != 0x00) {
    return zc::none;
  }
  return decoder.finished() && encodeImportTargetValue(result).asPtr() == bytes
             ? zc::Maybe<zc::Maybe<StableImportFact>>(zc::mv(result))
             : zc::none;
}

}  // namespace

bool BindingVisibility::isValidKey(const StableBindingTargetKey& key) {
  const auto& value = key.value();
  return !value.is<StableOwnerLocalBindingTarget>() &&
         !value.is<StableAnonymousOwnerBindingTarget>();
}

zc::Array<uint8_t> DefinitionHeaderSyntax::encodeKey(const Key& key) {
  return key.encodeCanonical();
}

zc::Maybe<DefinitionHeaderSyntax::Key> DefinitionHeaderSyntax::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return Key::decodeCanonical(bytes);
}

zc::Array<uint8_t> DefinitionHeaderSyntax::encodeValue(const Value& value) {
  return StableBindingCodec<Value>::encode(value);
}

zc::Maybe<DefinitionHeaderSyntax::Value> DefinitionHeaderSyntax::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Value>::decode(bytes);
}

zc::Array<uint8_t> ImplementationOccurrenceHeaderSyntax::encodeKey(const Key& key) {
  return key.encodeCanonical();
}

zc::Maybe<ImplementationOccurrenceHeaderSyntax::Key>
ImplementationOccurrenceHeaderSyntax::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return Key::decodeCanonical(bytes);
}

zc::Array<uint8_t> ImplementationOccurrenceHeaderSyntax::encodeValue(const Value& value) {
  return StableBindingCodec<Value>::encode(value);
}

zc::Maybe<ImplementationOccurrenceHeaderSyntax::Value>
ImplementationOccurrenceHeaderSyntax::decodeValue(zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Value>::decode(bytes);
}

zc::Array<uint8_t> BindModuleSkeleton::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<BindModuleSkeleton::Key> BindModuleSkeleton::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto key = identity::ModuleKey::decodeCanonical(decoder);
  if (key == zc::none || !decoder.finished()) { return zc::none; }
  return key;
}

zc::Array<uint8_t> BindModuleSkeleton::encodeValue(const Value& value) {
  return StableBindingCodec<Value>::encode(value);
}

zc::Maybe<BindModuleSkeleton::Value> BindModuleSkeleton::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Value>::decode(bytes);
}

zc::Array<uint8_t> ModuleExportNames::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<ModuleExportNames::Key> ModuleExportNames::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto key = identity::ModuleKey::decodeCanonical(decoder);
  if (key == zc::none || !decoder.finished()) { return zc::none; }
  return key;
}

zc::Array<uint8_t> ModuleExportNames::encodeValue(const Value& value) {
  return StableBindingCodec<Value>::encode(value);
}

zc::Maybe<ModuleExportNames::Value> ModuleExportNames::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Value>::decode(bytes);
}

zc::Array<uint8_t> ImplementationBindingHeader::encodeKey(const Key& key) {
  return key.encodeCanonical();
}

zc::Maybe<ImplementationBindingHeader::Key> ImplementationBindingHeader::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return Key::decodeCanonical(bytes);
}

zc::Array<uint8_t> ImplementationBindingHeader::encodeValue(const Value& value) {
  return StableBindingCodec<Value>::encode(value);
}

zc::Maybe<ImplementationBindingHeader::Value> ImplementationBindingHeader::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Value>::decode(bytes);
}

zc::Array<uint8_t> DefinitionBindingHeader::encodeKey(const Key& key) {
  return key.encodeCanonical();
}

zc::Maybe<DefinitionBindingHeader::Key> DefinitionBindingHeader::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return Key::decodeCanonical(bytes);
}

zc::Array<uint8_t> DefinitionBindingHeader::encodeValue(const Value& value) {
  return encodeProjectionValue("zom.query.definition-binding-header-value"_zcc, value);
}

zc::Maybe<DefinitionBindingHeader::Value> DefinitionBindingHeader::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeProjectionValue<Value>("zom.query.definition-binding-header-value"_zcc, bytes);
}

zc::Array<uint8_t> ExportedBinding::encodeKey(const Key& key) {
  return StableBindingCodec<Key>::encode(key);
}

zc::Maybe<ExportedBinding::Key> ExportedBinding::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Key>::decode(bytes);
}

zc::Array<uint8_t> ExportedBinding::encodeValue(const Value& value) {
  return encodeProjectionValue("zom.query.exported-binding-value"_zcc, value);
}

zc::Maybe<ExportedBinding::Value> ExportedBinding::decodeValue(zc::ArrayPtr<const uint8_t> bytes) {
  return decodeProjectionValue<Value>("zom.query.exported-binding-value"_zcc, bytes);
}

zc::Array<uint8_t> ScopeNameBucket::encodeKey(const Key& key) {
  return StableBindingCodec<Key>::encode(key);
}
zc::Maybe<ScopeNameBucket::Key> ScopeNameBucket::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Key>::decode(bytes);
}
zc::Array<uint8_t> ScopeNameBucket::encodeValue(const Value& value) {
  return StableBindingCodec<Value>::encode(value);
}
zc::Maybe<ScopeNameBucket::Value> ScopeNameBucket::decodeValue(zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Value>::decode(bytes);
}

zc::Array<uint8_t> ImportTarget::encodeKey(const Key& key) {
  return StableBindingCodec<Key>::encode(key);
}

zc::Maybe<ImportTarget::Key> ImportTarget::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return StableBindingCodec<Key>::decode(bytes);
}

zc::Array<uint8_t> ImportTarget::encodeValue(const Value& value) {
  return encodeImportTargetValue(value);
}

zc::Maybe<ImportTarget::Value> ImportTarget::decodeValue(zc::ArrayPtr<const uint8_t> bytes) {
  return decodeImportTargetValue(bytes);
}

zc::Array<uint8_t> BindingVisibility::encodeKey(const Key& key) {
  return StableBindingCodec<Key>::encode(key);
}

zc::Maybe<BindingVisibility::Key> BindingVisibility::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  auto key = StableBindingCodec<Key>::decode(bytes);
  return key != zc::none && isValidKey(ZC_ASSERT_NONNULL(key)) ? zc::mv(key) : zc::none;
}

zc::Array<uint8_t> BindingVisibility::encodeValue(const Value& value) {
  return encodeBindingVisibilityValue(value);
}

zc::Maybe<BindingVisibility::Value> BindingVisibility::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeBindingVisibilityValue(bytes);
}

}  // namespace zomlang::compiler::binder
