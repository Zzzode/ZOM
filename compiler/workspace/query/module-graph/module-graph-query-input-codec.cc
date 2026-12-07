// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input-internal.h"
#include "zc/core/debug.h"
#include "zc/core/string.h"

namespace zomlang::compiler::workspace::module_graph_query {

using detail::compareBytes;
using detail::decodeCrate;
using detail::decodeModule;
using detail::decodeSource;
using detail::frame;
using detail::sameCrate;
using detail::sameModule;
using detail::sameSource;
using detail::sortByBytes;

namespace {

constexpr zc::StringPtr kSelectedCatalogValueDomain = "zom.query.selected-module-catalog-value"_zc;
constexpr zc::StringPtr kDependencySiteValueDomain =
    "zom.query.module-dependency-site-input-value"_zc;
constexpr zc::StringPtr kActiveModulesValueDomain = "zom.query.active-modules-value"_zc;
constexpr zc::StringPtr kDependencyRequestsValueDomain =
    "zom.query.module-dependency-requests-value"_zc;
constexpr zc::StringPtr kDependenciesValueDomain = "zom.query.module-dependencies-value"_zc;
constexpr zc::StringPtr kDependencyFailureDomain = "zom.query.module-dependency-failure"_zc;

constexpr zc::StringPtr kInputTransactionDigestDomain = "zom.query.input-transaction-digest"_zc;

constexpr uint64_t kMaximumCrateKeyBytes = 2 * 1024 * 1024;
constexpr uint64_t kMaximumModuleKeyBytes = 64 * 1024;
constexpr uint64_t kMaximumSourceKeyBytes = 64 * 1024;
constexpr uint64_t kMaximumPathSegmentBytes = 4096;
constexpr uint64_t kMaximumModules = 4096;
constexpr uint64_t kMaximumDependencySites = 1024 * 1024;
constexpr uint64_t kMaximumValueBytes = 64 * 1024 * 1024;

zc::Maybe<zc::ArrayPtr<const uint8_t>> unframe(zc::StringPtr domain,
                                               zc::ArrayPtr<const uint8_t> bytes) {
  const size_t prefixSize = domain.size() + 1;
  if (bytes.size() <= prefixSize || bytes.size() > kMaximumValueBytes ||
      bytes.slice(0, domain.size()) != domain.asBytes() || bytes[domain.size()] != 0) {
    return zc::none;
  }
  return bytes.slice(prefixSize, bytes.size());
}

zc::Array<uint8_t> encodePath(zc::ArrayPtr<const identity::ModulePathSegment> path) {
  identity::CanonicalEncoder encoder;
  encoder.encodeSequenceSize(path.size());
  for (const auto& segment : path) {
    identity::CanonicalEncoder element;
    segment.encode(element);
    const auto bytes = element.finish();
    encoder.encodeByteString(bytes.asPtr());
  }
  return encoder.finish();
}

zc::Maybe<zc::Vector<identity::ModulePathSegment>> decodePath(zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto count = decoder.decodeSequenceSize(256);
  if (count == zc::none || ZC_ASSERT_NONNULL(count) == 0) { return zc::none; }
  zc::Vector<identity::ModulePathSegment> result(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto encoded = decoder.decodeByteString(kMaximumPathSegmentBytes);
    if (encoded == zc::none) { return zc::none; }
    identity::CanonicalDecoder elementDecoder(ZC_ASSERT_NONNULL(encoded).asPtr());
    auto segment = identity::ModulePathSegment::decodeCanonical(elementDecoder);
    if (segment == zc::none || !elementDecoder.finished()) { return zc::none; }
    ZC_IF_SOME(value, segment) {
      identity::CanonicalEncoder elementEncoder;
      value.encode(elementEncoder);
      if (elementEncoder.finish().asPtr() != ZC_ASSERT_NONNULL(encoded).asPtr()) {
        return zc::none;
      }
      result.add(zc::mv(value));
    }
  }
  if (!decoder.finished()) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<DetachedModuleDependencySite> decodeSite(zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto kindValue = decoder.decodeUint8();
  auto pathBytes = decoder.decodeByteString(256 * (8 + kMaximumPathSegmentBytes));
  auto ordinal = decoder.decodeUint32();
  if (kindValue == zc::none || pathBytes == zc::none || ordinal == zc::none ||
      !decoder.finished()) {
    return zc::none;
  }
  const auto rawKind = ZC_ASSERT_NONNULL(kindValue);
  if (rawKind < static_cast<uint8_t>(DetachedModuleDependencySiteKind::Import) ||
      rawKind > static_cast<uint8_t>(DetachedModuleDependencySiteKind::ModuleAlias)) {
    return zc::none;
  }
  auto path = decodePath(ZC_ASSERT_NONNULL(pathBytes).asPtr());
  if (path == zc::none) { return zc::none; }
  auto result = DetachedModuleDependencySite::from(
      static_cast<DetachedModuleDependencySiteKind>(rawKind), zc::mv(ZC_ASSERT_NONNULL(path)),
      ZC_ASSERT_NONNULL(ordinal));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

}  // namespace

namespace detail {

int compareBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] < right[index]) { return -1; }
    if (left[index] > right[index]) { return 1; }
  }
  if (left.size() < right.size()) { return -1; }
  if (left.size() > right.size()) { return 1; }
  return 0;
}

bool sameCrate(const identity::CrateKey& left, const identity::CrateKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

bool sameSource(const identity::SourceFileKey& left, const identity::SourceFileKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

zc::Array<uint8_t> frame(zc::StringPtr domain, zc::ArrayPtr<const uint8_t> payload) {
  auto result = zc::heapArray<uint8_t>(domain.size() + 1 + payload.size());
  size_t cursor = 0;
  for (const auto byte : domain.asBytes()) { result[cursor++] = byte; }
  result[cursor++] = 0;
  for (const auto byte : payload) { result[cursor++] = byte; }
  return result;
}

zc::Maybe<zc::ArrayPtr<const uint8_t>> unframeCanonicalInput(zc::StringPtr domain,
                                                             zc::ArrayPtr<const uint8_t> bytes) {
  const size_t prefixSize = domain.size() + 1;
  if (bytes.size() <= prefixSize || bytes.slice(0, domain.size()) != domain.asBytes() ||
      bytes[domain.size()] != 0) {
    return zc::none;
  }
  return bytes.slice(prefixSize, bytes.size());
}

zc::Maybe<identity::CrateKey> decodeCrate(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumCrateKeyBytes) { return zc::none; }
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::CrateKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished()) { return zc::none; }
  ZC_IF_SOME(crate, value) {
    if (crate.encode().asPtr() != bytes) { return zc::none; }
    return zc::mv(crate);
  }
  return zc::none;
}

zc::Maybe<identity::ModuleKey> decodeModule(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumModuleKeyBytes) { return zc::none; }
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::ModuleKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished()) { return zc::none; }
  ZC_IF_SOME(module, value) {
    if (module.encode().asPtr() != bytes) { return zc::none; }
    return zc::mv(module);
  }
  return zc::none;
}

zc::Maybe<identity::SourceFileKey> decodeSource(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumSourceKeyBytes) { return zc::none; }
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::SourceFileKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished()) { return zc::none; }
  ZC_IF_SOME(source, value) {
    if (source.encode().asPtr() != bytes) { return zc::none; }
    return zc::mv(source);
  }
  return zc::none;
}

bool isCoreCrate(const identity::CrateKey& crate) {
  return crate.unit().kind() == identity::CompilationUnitKind::Toolchain &&
         crate.unit().toolchain().component() == identity::ToolchainComponent::Core;
}

}  // namespace detail

SelectedModuleRecord::SelectedModuleRecord(identity::ModuleKey&& module,
                                           identity::SourceFileKey&& source) noexcept
    : moduleValue(zc::mv(module)), sourceValue(zc::mv(source)) {}

SelectedModuleRecord SelectedModuleRecord::clone() const {
  return SelectedModuleRecord(moduleValue.clone(), sourceValue.clone());
}

const identity::ModuleKey& SelectedModuleRecord::module() const noexcept { return moduleValue; }

const identity::SourceFileKey& SelectedModuleRecord::source() const noexcept { return sourceValue; }

zc::Array<uint8_t> SelectedModuleRecord::encodeCanonical() const {
  identity::CanonicalEncoder encoder;
  const auto moduleBytes = moduleValue.encode();
  const auto sourceBytes = sourceValue.encode();
  encoder.encodeByteString(moduleBytes.asPtr());
  encoder.encodeByteString(sourceBytes.asPtr());
  return encoder.finish();
}

SelectedModuleCatalog::SelectedModuleCatalog(identity::CrateKey&& crate,
                                             zc::Vector<SelectedModuleRecord>&& entries) noexcept
    : crateValue(zc::mv(crate)), entryValues(zc::mv(entries)) {}

zc::Maybe<SelectedModuleCatalog> SelectedModuleCatalog::from(
    identity::CrateKey&& crate, zc::Vector<SelectedModuleRecord>&& entries) {
  if (entries.size() == 0 || entries.size() > kMaximumModules) { return zc::none; }
  sortByBytes(entries, [](const SelectedModuleRecord& entry) { return entry.module().encode(); });
  for (size_t index = 0; index < entries.size(); ++index) {
    if (!sameCrate(entries[index].module().crate(), crate) ||
        !entries[index].source().belongsTo(crate)) {
      return zc::none;
    }
    if (index != 0 && sameModule(entries[index - 1].module(), entries[index].module())) {
      return zc::none;
    }
    for (size_t prior = 0; prior < index; ++prior) {
      if (sameSource(entries[prior].source(), entries[index].source())) { return zc::none; }
    }
  }
  SelectedModuleCatalog result(zc::mv(crate), zc::mv(entries));
  if (result.encodeCanonical().size() > kMaximumValueBytes) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<SelectedModuleCatalog> SelectedModuleCatalog::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kSelectedCatalogValueDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto crateBytes = decoder.decodeByteString(kMaximumCrateKeyBytes);
  auto count = decoder.decodeSequenceSize(kMaximumModules);
  if (crateBytes == zc::none || count == zc::none || ZC_ASSERT_NONNULL(count) == 0) {
    return zc::none;
  }
  auto crate = decodeCrate(ZC_ASSERT_NONNULL(crateBytes).asPtr());
  if (crate == zc::none) { return zc::none; }
  zc::Vector<SelectedModuleRecord> entries(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto recordBytes =
        decoder.decodeByteString(kMaximumModuleKeyBytes + kMaximumSourceKeyBytes + 16);
    if (recordBytes == zc::none) { return zc::none; }
    identity::CanonicalDecoder recordDecoder(ZC_ASSERT_NONNULL(recordBytes).asPtr());
    auto moduleBytes = recordDecoder.decodeByteString(kMaximumModuleKeyBytes);
    auto sourceBytes = recordDecoder.decodeByteString(kMaximumSourceKeyBytes);
    if (moduleBytes == zc::none || sourceBytes == zc::none || !recordDecoder.finished()) {
      return zc::none;
    }
    auto module = decodeModule(ZC_ASSERT_NONNULL(moduleBytes).asPtr());
    auto source = decodeSource(ZC_ASSERT_NONNULL(sourceBytes).asPtr());
    if (module == zc::none || source == zc::none) { return zc::none; }
    SelectedModuleRecord record(zc::mv(ZC_ASSERT_NONNULL(module)),
                                zc::mv(ZC_ASSERT_NONNULL(source)));
    if (record.encodeCanonical().asPtr() != ZC_ASSERT_NONNULL(recordBytes).asPtr()) {
      return zc::none;
    }
    entries.add(zc::mv(record));
  }
  if (!decoder.finished()) { return zc::none; }
  auto result = from(zc::mv(ZC_ASSERT_NONNULL(crate)), zc::mv(entries));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

SelectedModuleCatalog SelectedModuleCatalog::clone() const {
  zc::Vector<SelectedModuleRecord> entries(entryValues.size());
  for (const auto& entry : entryValues) { entries.add(entry.clone()); }
  return SelectedModuleCatalog(crateValue.clone(), zc::mv(entries));
}

const identity::CrateKey& SelectedModuleCatalog::crate() const noexcept { return crateValue; }

zc::ArrayPtr<const SelectedModuleRecord> SelectedModuleCatalog::entries() const noexcept {
  return entryValues.asPtr();
}

zc::Array<uint8_t> SelectedModuleCatalog::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  const auto crateBytes = crateValue.encode();
  payload.encodeByteString(crateBytes.asPtr());
  payload.encodeSequenceSize(entryValues.size());
  for (const auto& entry : entryValues) {
    const auto bytes = entry.encodeCanonical();
    payload.encodeByteString(bytes.asPtr());
  }
  return frame(kSelectedCatalogValueDomain, payload.finish().asPtr());
}

DetachedModuleDependencySite::DetachedModuleDependencySite(
    DetachedModuleDependencySiteKind kind, zc::Vector<identity::ModulePathSegment>&& normalizedPath,
    uint32_t schemaPreorderOrdinal) noexcept
    : kindValue(kind),
      normalizedPathValue(zc::mv(normalizedPath)),
      schemaPreorderOrdinalValue(schemaPreorderOrdinal) {}

zc::Maybe<DetachedModuleDependencySite> DetachedModuleDependencySite::from(
    DetachedModuleDependencySiteKind kind, zc::Vector<identity::ModulePathSegment>&& normalizedPath,
    uint32_t schemaPreorderOrdinal) {
  if (normalizedPath.size() == 0 || normalizedPath.size() > 256 ||
      (kind != DetachedModuleDependencySiteKind::Import &&
       kind != DetachedModuleDependencySiteKind::ForeignReexport &&
       kind != DetachedModuleDependencySiteKind::ModuleAlias)) {
    return zc::none;
  }
  DetachedModuleDependencySite result(kind, zc::mv(normalizedPath), schemaPreorderOrdinal);
  if (result.encodeCanonical().size() > kMaximumModuleKeyBytes) { return zc::none; }
  return zc::mv(result);
}

DetachedModuleDependencySite DetachedModuleDependencySite::clone() const {
  zc::Vector<identity::ModulePathSegment> path(normalizedPathValue.size());
  for (const auto& segment : normalizedPathValue) { path.add(segment.clone()); }
  return DetachedModuleDependencySite(kindValue, zc::mv(path), schemaPreorderOrdinalValue);
}

DetachedModuleDependencySiteKind DetachedModuleDependencySite::kind() const noexcept {
  return kindValue;
}

zc::ArrayPtr<const identity::ModulePathSegment> DetachedModuleDependencySite::normalizedPath()
    const noexcept {
  return normalizedPathValue.asPtr();
}

uint32_t DetachedModuleDependencySite::schemaPreorderOrdinal() const noexcept {
  return schemaPreorderOrdinalValue;
}

zc::Array<uint8_t> DetachedModuleDependencySite::encodeCanonical() const {
  identity::CanonicalEncoder encoder;
  encoder.encodeUint8(static_cast<uint8_t>(kindValue));
  const auto pathBytes = encodePath(normalizedPathValue.asPtr());
  encoder.encodeByteString(pathBytes.asPtr());
  encoder.encodeUint32(schemaPreorderOrdinalValue);
  return encoder.finish();
}

DetachedModuleDependencySiteSet::DetachedModuleDependencySiteSet(
    identity::ModuleKey&& module, identity::SourceFileKey&& source,
    const identity::Sha256Digest& sourceDigest,
    zc::Vector<DetachedModuleDependencySite>&& sites) noexcept
    : moduleValue(zc::mv(module)),
      sourceValue(zc::mv(source)),
      sourceDigestValue(sourceDigest),
      siteValues(zc::mv(sites)) {}

zc::Maybe<DetachedModuleDependencySiteSet> DetachedModuleDependencySiteSet::from(
    identity::ModuleKey&& module, identity::SourceFileKey&& source,
    const identity::Sha256Digest& sourceDigest, zc::Vector<DetachedModuleDependencySite>&& sites) {
  if (!source.belongsTo(module.crate()) || sites.size() > kMaximumDependencySites) {
    return zc::none;
  }
  struct SiteKey final {
    uint32_t ordinal;
    zc::Array<uint8_t> bytes;
  };
  basic::stableSortByKey(
      sites,
      [](const auto& site) {
        return SiteKey{site.schemaPreorderOrdinal(), site.encodeCanonical()};
      },
      [](const SiteKey& left, const SiteKey& right) {
        return left.ordinal < right.ordinal ||
               (left.ordinal == right.ordinal &&
                compareBytes(left.bytes.asPtr(), right.bytes.asPtr()) < 0);
      });
  for (size_t index = 1; index < sites.size(); ++index) {
    if (sites[index - 1].schemaPreorderOrdinal() == sites[index].schemaPreorderOrdinal()) {
      return zc::none;
    }
  }
  DetachedModuleDependencySiteSet result(zc::mv(module), zc::mv(source), sourceDigest,
                                         zc::mv(sites));
  if (result.encodeCanonical().size() > kMaximumValueBytes) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<DetachedModuleDependencySiteSet> DetachedModuleDependencySiteSet::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kDependencySiteValueDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto moduleBytes = decoder.decodeByteString(kMaximumModuleKeyBytes);
  auto sourceBytes = decoder.decodeByteString(kMaximumSourceKeyBytes);
  auto digest = decoder.decodeDigest();
  auto count = decoder.decodeSequenceSize(kMaximumDependencySites);
  if (moduleBytes == zc::none || sourceBytes == zc::none || digest == zc::none ||
      count == zc::none) {
    return zc::none;
  }
  auto module = decodeModule(ZC_ASSERT_NONNULL(moduleBytes).asPtr());
  auto source = decodeSource(ZC_ASSERT_NONNULL(sourceBytes).asPtr());
  if (module == zc::none || source == zc::none) { return zc::none; }
  zc::Vector<DetachedModuleDependencySite> sites(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto siteBytes = decoder.decodeByteString(kMaximumModuleKeyBytes);
    if (siteBytes == zc::none) { return zc::none; }
    auto site = decodeSite(ZC_ASSERT_NONNULL(siteBytes).asPtr());
    if (site == zc::none) { return zc::none; }
    sites.add(zc::mv(ZC_ASSERT_NONNULL(site)));
  }
  if (!decoder.finished()) { return zc::none; }
  auto result = from(zc::mv(ZC_ASSERT_NONNULL(module)), zc::mv(ZC_ASSERT_NONNULL(source)),
                     ZC_ASSERT_NONNULL(digest), zc::mv(sites));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

DetachedModuleDependencySiteSet DetachedModuleDependencySiteSet::clone() const {
  zc::Vector<DetachedModuleDependencySite> sites(siteValues.size());
  for (const auto& site : siteValues) { sites.add(site.clone()); }
  return DetachedModuleDependencySiteSet(moduleValue.clone(), sourceValue.clone(),
                                         sourceDigestValue, zc::mv(sites));
}

const identity::ModuleKey& DetachedModuleDependencySiteSet::module() const noexcept {
  return moduleValue;
}

const identity::SourceFileKey& DetachedModuleDependencySiteSet::source() const noexcept {
  return sourceValue;
}

const identity::Sha256Digest& DetachedModuleDependencySiteSet::sourceDigest() const noexcept {
  return sourceDigestValue;
}

zc::ArrayPtr<const DetachedModuleDependencySite> DetachedModuleDependencySiteSet::sites()
    const noexcept {
  return siteValues.asPtr();
}

zc::Array<uint8_t> DetachedModuleDependencySiteSet::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  const auto moduleBytes = moduleValue.encode();
  const auto sourceBytes = sourceValue.encode();
  payload.encodeByteString(moduleBytes.asPtr());
  payload.encodeByteString(sourceBytes.asPtr());
  payload.encodeDigest(sourceDigestValue);
  payload.encodeSequenceSize(siteValues.size());
  for (const auto& site : siteValues) {
    const auto bytes = site.encodeCanonical();
    payload.encodeByteString(bytes.asPtr());
  }
  return frame(kDependencySiteValueDomain, payload.finish().asPtr());
}

zc::Array<uint8_t> SelectedModuleCatalogInput::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<SelectedModuleCatalogInput::Key> SelectedModuleCatalogInput::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeCrate(bytes);
}

zc::Array<uint8_t> SelectedModuleCatalogInput::encodeValue(const Value& value) {
  return value.encodeCanonical();
}

zc::Maybe<SelectedModuleCatalogInput::Value> SelectedModuleCatalogInput::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return SelectedModuleCatalog::decodeCanonical(bytes);
}

zc::Array<uint8_t> ModuleDependencySiteInput::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<ModuleDependencySiteInput::Key> ModuleDependencySiteInput::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeModule(bytes);
}

zc::Array<uint8_t> ModuleDependencySiteInput::encodeValue(const Value& value) {
  return value.encodeCanonical();
}

zc::Maybe<ModuleDependencySiteInput::Value> ModuleDependencySiteInput::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return DetachedModuleDependencySiteSet::decodeCanonical(bytes);
}

ActiveModuleSetRecord::ActiveModuleSetRecord(zc::Vector<identity::ModuleKey>&& modules) noexcept
    : moduleValues(zc::mv(modules)) {}

zc::Maybe<ActiveModuleSetRecord> ActiveModuleSetRecord::from(
    zc::Vector<identity::ModuleKey>&& modules) {
  if (modules.size() == 0 || modules.size() > kMaximumModules) { return zc::none; }
  sortByBytes(modules, [](const identity::ModuleKey& module) { return module.encode(); });
  for (size_t index = 1; index < modules.size(); ++index) {
    if (sameModule(modules[index - 1], modules[index])) { return zc::none; }
  }
  ActiveModuleSetRecord result(zc::mv(modules));
  if (result.encodeCanonical().size() > kMaximumValueBytes) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<ActiveModuleSetRecord> ActiveModuleSetRecord::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kActiveModulesValueDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto count = decoder.decodeSequenceSize(kMaximumModules);
  if (count == zc::none || ZC_ASSERT_NONNULL(count) == 0) { return zc::none; }
  zc::Vector<identity::ModuleKey> modules(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto encoded = decoder.decodeByteString(kMaximumModuleKeyBytes);
    if (encoded == zc::none) { return zc::none; }
    auto module = decodeModule(ZC_ASSERT_NONNULL(encoded).asPtr());
    if (module == zc::none) { return zc::none; }
    modules.add(zc::mv(ZC_ASSERT_NONNULL(module)));
  }
  if (!decoder.finished()) { return zc::none; }
  auto result = from(zc::mv(modules));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

ActiveModuleSetRecord ActiveModuleSetRecord::clone() const {
  zc::Vector<identity::ModuleKey> modules(moduleValues.size());
  for (const auto& module : moduleValues) { modules.add(module.clone()); }
  return ActiveModuleSetRecord(zc::mv(modules));
}

zc::ArrayPtr<const identity::ModuleKey> ActiveModuleSetRecord::modules() const noexcept {
  return moduleValues.asPtr();
}

zc::Array<uint8_t> ActiveModuleSetRecord::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  payload.encodeSequenceSize(moduleValues.size());
  for (const auto& module : moduleValues) {
    const auto bytes = module.encode();
    payload.encodeByteString(bytes.asPtr());
  }
  return frame(kActiveModulesValueDomain, payload.finish().asPtr());
}

ModuleDependencyRequestSetRecord::ModuleDependencyRequestSetRecord(
    zc::Vector<identity::ModuleResolutionKey>&& requests) noexcept
    : requestValues(zc::mv(requests)) {}

zc::Maybe<ModuleDependencyRequestSetRecord> ModuleDependencyRequestSetRecord::from(
    zc::Vector<identity::ModuleResolutionKey>&& requests) {
  if (requests.size() > kMaximumDependencySites) { return zc::none; }
  sortByBytes(requests,
              [](const identity::ModuleResolutionKey& request) { return request.encode(); });
  for (size_t index = 1; index < requests.size(); ++index) {
    if (requests[index - 1].encode().asPtr() == requests[index].encode().asPtr()) {
      return zc::none;
    }
  }
  ModuleDependencyRequestSetRecord result(zc::mv(requests));
  if (result.encodeCanonical().size() > kMaximumValueBytes) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<ModuleDependencyRequestSetRecord> ModuleDependencyRequestSetRecord::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kDependencyRequestsValueDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto count = decoder.decodeSequenceSize(kMaximumDependencySites);
  if (count == zc::none) { return zc::none; }
  zc::Vector<identity::ModuleResolutionKey> requests(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto encoded = decoder.decodeByteString(kMaximumModuleKeyBytes);
    if (encoded == zc::none) { return zc::none; }
    auto request =
        identity::ModuleResolutionKey::decodeCanonical(ZC_ASSERT_NONNULL(encoded).asPtr());
    if (request == zc::none) { return zc::none; }
    requests.add(zc::mv(ZC_ASSERT_NONNULL(request)));
  }
  if (!decoder.finished()) { return zc::none; }
  auto result = from(zc::mv(requests));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

ModuleDependencyRequestSetRecord ModuleDependencyRequestSetRecord::clone() const {
  zc::Vector<identity::ModuleResolutionKey> requests(requestValues.size());
  for (const auto& request : requestValues) { requests.add(request.clone()); }
  return ModuleDependencyRequestSetRecord(zc::mv(requests));
}

zc::ArrayPtr<const identity::ModuleResolutionKey> ModuleDependencyRequestSetRecord::requests()
    const noexcept {
  return requestValues.asPtr();
}

zc::Array<uint8_t> ModuleDependencyRequestSetRecord::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  payload.encodeSequenceSize(requestValues.size());
  for (const auto& request : requestValues) {
    const auto bytes = request.encode();
    payload.encodeByteString(bytes.asPtr());
  }
  return frame(kDependencyRequestsValueDomain, payload.finish().asPtr());
}

ModuleDependencySetRecord::ModuleDependencySetRecord(
    zc::Vector<identity::ModuleKey>&& dependencies) noexcept
    : dependencyValues(zc::mv(dependencies)) {}

zc::Maybe<ModuleDependencySetRecord> ModuleDependencySetRecord::from(
    zc::Vector<identity::ModuleKey>&& dependencies) {
  if (dependencies.size() > kMaximumModules) { return zc::none; }
  sortByBytes(dependencies, [](const identity::ModuleKey& module) { return module.encode(); });
  zc::Vector<identity::ModuleKey> unique(dependencies.size());
  for (auto& dependency : dependencies) {
    if (unique.size() == 0 || !sameModule(unique.back(), dependency)) {
      unique.add(zc::mv(dependency));
    }
  }
  ModuleDependencySetRecord result(zc::mv(unique));
  if (result.encodeCanonical().size() > kMaximumValueBytes) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<ModuleDependencySetRecord> ModuleDependencySetRecord::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kDependenciesValueDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto count = decoder.decodeSequenceSize(kMaximumModules);
  if (count == zc::none) { return zc::none; }
  zc::Vector<identity::ModuleKey> dependencies(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto encoded = decoder.decodeByteString(kMaximumModuleKeyBytes);
    if (encoded == zc::none) { return zc::none; }
    auto dependency = decodeModule(ZC_ASSERT_NONNULL(encoded).asPtr());
    if (dependency == zc::none) { return zc::none; }
    dependencies.add(zc::mv(ZC_ASSERT_NONNULL(dependency)));
  }
  if (!decoder.finished()) { return zc::none; }
  auto result = from(zc::mv(dependencies));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

ModuleDependencySetRecord ModuleDependencySetRecord::clone() const {
  zc::Vector<identity::ModuleKey> dependencies(dependencyValues.size());
  for (const auto& dependency : dependencyValues) { dependencies.add(dependency.clone()); }
  return ModuleDependencySetRecord(zc::mv(dependencies));
}

zc::ArrayPtr<const identity::ModuleKey> ModuleDependencySetRecord::dependencies() const noexcept {
  return dependencyValues.asPtr();
}

zc::Array<uint8_t> ModuleDependencySetRecord::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  payload.encodeSequenceSize(dependencyValues.size());
  for (const auto& dependency : dependencyValues) {
    const auto bytes = dependency.encode();
    payload.encodeByteString(bytes.asPtr());
  }
  return frame(kDependenciesValueDomain, payload.finish().asPtr());
}

ModuleDependencyFailureRecord::ModuleDependencyFailureRecord(
    ModuleDependencyFailureKind kind, identity::ModuleResolutionKey&& request,
    zc::Vector<identity::ModuleKey>&& candidates) noexcept
    : kindValue(kind), requestValue(zc::mv(request)), candidateValues(zc::mv(candidates)) {}

zc::Maybe<ModuleDependencyFailureRecord> ModuleDependencyFailureRecord::missing(
    identity::ModuleResolutionKey&& request) {
  if (request.dependencyKind() == identity::ModuleDependencyKind::Prelude) { return zc::none; }
  zc::Vector<identity::ModuleKey> candidates;
  return ModuleDependencyFailureRecord(ModuleDependencyFailureKind::Missing, zc::mv(request),
                                       zc::mv(candidates));
}

zc::Maybe<ModuleDependencyFailureRecord> ModuleDependencyFailureRecord::ambiguous(
    identity::ModuleResolutionKey&& request, zc::Vector<identity::ModuleKey>&& candidates) {
  if (request.dependencyKind() == identity::ModuleDependencyKind::Prelude ||
      candidates.size() < 2) {
    return zc::none;
  }
  sortByBytes(candidates, [](const identity::ModuleKey& module) { return module.encode(); });
  for (size_t index = 1; index < candidates.size(); ++index) {
    if (sameModule(candidates[index - 1], candidates[index])) { return zc::none; }
  }
  return ModuleDependencyFailureRecord(ModuleDependencyFailureKind::Ambiguous, zc::mv(request),
                                       zc::mv(candidates));
}

zc::Maybe<ModuleDependencyFailureRecord> ModuleDependencyFailureRecord::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kDependencyFailureDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto kind = decoder.decodeUint8();
  auto requestBytes = decoder.decodeByteString(kMaximumModuleKeyBytes);
  if (kind == zc::none || requestBytes == zc::none) { return zc::none; }
  auto request =
      identity::ModuleResolutionKey::decodeCanonical(ZC_ASSERT_NONNULL(requestBytes).asPtr());
  if (request == zc::none) { return zc::none; }
  zc::Maybe<ModuleDependencyFailureRecord> result;
  if (ZC_ASSERT_NONNULL(kind) == static_cast<uint8_t>(ModuleDependencyFailureKind::Missing)) {
    result = missing(zc::mv(ZC_ASSERT_NONNULL(request)));
  } else if (ZC_ASSERT_NONNULL(kind) ==
             static_cast<uint8_t>(ModuleDependencyFailureKind::Ambiguous)) {
    auto count = decoder.decodeSequenceSize(kMaximumModules);
    if (count == zc::none || ZC_ASSERT_NONNULL(count) < 2) { return zc::none; }
    zc::Vector<identity::ModuleKey> candidates(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
    for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
      auto encoded = decoder.decodeByteString(kMaximumModuleKeyBytes);
      if (encoded == zc::none) { return zc::none; }
      auto candidate = decodeModule(ZC_ASSERT_NONNULL(encoded).asPtr());
      if (candidate == zc::none) { return zc::none; }
      candidates.add(zc::mv(ZC_ASSERT_NONNULL(candidate)));
    }
    result = ambiguous(zc::mv(ZC_ASSERT_NONNULL(request)), zc::mv(candidates));
  } else {
    return zc::none;
  }
  if (!decoder.finished() || result == zc::none ||
      ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

ModuleDependencyFailureRecord ModuleDependencyFailureRecord::clone() const {
  zc::Vector<identity::ModuleKey> candidates(candidateValues.size());
  for (const auto& candidate : candidateValues) { candidates.add(candidate.clone()); }
  return ModuleDependencyFailureRecord(kindValue, requestValue.clone(), zc::mv(candidates));
}

ModuleDependencyFailureKind ModuleDependencyFailureRecord::kind() const noexcept {
  return kindValue;
}

const identity::ModuleResolutionKey& ModuleDependencyFailureRecord::request() const noexcept {
  return requestValue;
}

zc::ArrayPtr<const identity::ModuleKey> ModuleDependencyFailureRecord::candidates() const noexcept {
  return candidateValues.asPtr();
}

zc::Array<uint8_t> ModuleDependencyFailureRecord::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  payload.encodeUint8(static_cast<uint8_t>(kindValue));
  const auto requestBytes = requestValue.encode();
  payload.encodeByteString(requestBytes.asPtr());
  if (kindValue == ModuleDependencyFailureKind::Ambiguous) {
    payload.encodeSequenceSize(candidateValues.size());
    for (const auto& candidate : candidateValues) {
      const auto bytes = candidate.encode();
      payload.encodeByteString(bytes.asPtr());
    }
  }
  return frame(kDependencyFailureDomain, payload.finish().asPtr());
}

zc::Maybe<binder::CanonicalInputPayloadDigest> computeCanonicalInputPayloadDigest(
    zc::StringPtr transactionDomain, zc::ArrayPtr<const uint8_t> payloadBytes) {
  if (transactionDomain.size() == 0 || payloadBytes.size() == 0) { return zc::none; }
  identity::CanonicalEncoder payload;
  payload.encodeByteString(transactionDomain.asBytes());
  payload.encodeByteString(payloadBytes);
  auto framed = frame(kInputTransactionDigestDomain, payload.finish().asPtr());
  auto digest = identity::sha256(framed.asPtr());
  if (digest == zc::none) { return zc::none; }
  return binder::CanonicalInputPayloadDigest::fromBytes(ZC_ASSERT_NONNULL(digest).bytes());
}

namespace {

zc::Array<uint8_t> encodeTransactionWitnessKey(
    const incremental_binding_query::CompilationRootSetQueryKey& key) {
  return key.encodeCanonical();
}

zc::Maybe<incremental_binding_query::CompilationRootSetQueryKey> decodeTransactionWitnessKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return incremental_binding_query::CompilationRootSetQueryKey::decodeCanonical(bytes);
}

zc::Array<uint8_t> encodeTransactionWitnessValue(const binder::CanonicalInputPayloadDigest& value) {
  return zc::heapArray<uint8_t>(value.bytes());
}

zc::Maybe<binder::CanonicalInputPayloadDigest> decodeTransactionWitnessValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return binder::CanonicalInputPayloadDigest::fromBytes(bytes);
}

}  // namespace

#define ZOM_DEFINE_TRANSACTION_WITNESS_INPUT(TypeName)                                  \
  zc::Array<uint8_t> TypeName::encodeKey(const Key& key) {                              \
    return encodeTransactionWitnessKey(key);                                            \
  }                                                                                     \
  zc::Maybe<TypeName::Key> TypeName::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {     \
    return decodeTransactionWitnessKey(bytes);                                          \
  }                                                                                     \
  zc::Array<uint8_t> TypeName::encodeValue(const Value& value) {                        \
    return encodeTransactionWitnessValue(value);                                        \
  }                                                                                     \
  zc::Maybe<TypeName::Value> TypeName::decodeValue(zc::ArrayPtr<const uint8_t> bytes) { \
    return decodeTransactionWitnessValue(bytes);                                        \
  }

ZOM_DEFINE_TRANSACTION_WITNESS_INPUT(ModuleStructureTransactionWitnessInput)
ZOM_DEFINE_TRANSACTION_WITNESS_INPUT(ContextualIdentityAuthorityTransactionWitnessInput)

#undef ZOM_DEFINE_TRANSACTION_WITNESS_INPUT

}  // namespace zomlang::compiler::workspace::module_graph_query
