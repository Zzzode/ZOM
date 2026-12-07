// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/ast/schema-verifier.h"
#include "compiler/binder/graph/module-resolution.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/query/query-database.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input-internal.h"
#include "zc/core/debug.h"
#include "zc/core/encoding.h"
#include "zc/core/map.h"
#include "zc/core/string.h"

namespace zomlang::compiler::workspace::module_graph_query {

using detail::compareBytes;
using detail::decodeCrate;
using detail::frame;
using detail::isCoreCrate;
using detail::kMaximumCanonicalInputSequenceRecords;
using detail::kMaximumCanonicalInputValueBytes;
using detail::sameCrate;
using detail::sameModule;
using detail::sameSource;
using detail::sortByBytes;
using detail::unframeCanonicalInput;

namespace {

constexpr zc::StringPtr kModuleStructureTransactionDomain =
    "zom.query.input-transaction.module-structure"_zc;

constexpr uint64_t kMaximumLedgerEntries = 8 * 1024 * 1024;

zc::Maybe<zc::Vector<uint32_t>> verifierSchemaOrdinals(const ast::Tree& tree) {
  if (!ast::verifySchema(tree) || !tree.contains(tree.root()) || tree.nodeCount() > UINT32_MAX) {
    return zc::none;
  }
  zc::Vector<uint32_t> ordinals;
  ordinals.resize(tree.nodeCount() + 1);
  for (auto& ordinal : ordinals) { ordinal = UINT32_MAX; }
  size_t next = 0;
  bool valid = true;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    if (!tree.contains(node) || node.value >= ordinals.size() ||
        ordinals[node.value] != UINT32_MAX || next >= tree.nodeCount() || next > UINT32_MAX) {
      valid = false;
      return;
    }
    ordinals[node.value] = static_cast<uint32_t>(next++);
  });
  if (!valid || next != tree.nodeCount()) { return zc::none; }
  return zc::mv(ordinals);
}

zc::Maybe<zc::Vector<identity::ModulePathSegment>> verifierModulePath(const ast::Tree& tree,
                                                                      ast::NodeId path) {
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) {
    return zc::none;
  }
  const auto& syntax = tree.node(path);
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (segments.empty() || !tree.contains(segments)) { return zc::none; }
  zc::Vector<identity::ModulePathSegment> result(segments.size);
  for (const auto segment : tree.identList(segments)) {
    auto canonical = identity::ModulePathSegment::fromSource(tree.ident(segment));
    if (canonical == zc::none) { return zc::none; }
    result.add(zc::mv(ZC_ASSERT_NONNULL(canonical)));
  }
  return zc::mv(result);
}

zc::Vector<identity::ModulePathSegment> cloneVerifierPath(
    zc::ArrayPtr<const identity::ModulePathSegment> path) {
  zc::Vector<identity::ModulePathSegment> result(path.size());
  for (const auto& segment : path) { result.add(segment.clone()); }
  return result;
}

bool verifierPathEquals(zc::ArrayPtr<const identity::ModulePathSegment> left,
                        zc::ArrayPtr<const identity::ModulePathSegment> right) {
  if (left.size() != right.size()) { return false; }
  for (size_t index = 0; index < left.size(); ++index) {
    if (left[index].text() != right[index].text()) { return false; }
  }
  return true;
}

zc::Maybe<DetachedModuleDependencySiteSet> reconstructVerifierSites(
    const identity::ModuleKey& module, const binder::VerifiedParsedModule& parsed) {
  const auto& tree = parsed.tree();
  auto ordinals = verifierSchemaOrdinals(tree);
  if (ordinals == zc::none) { return zc::none; }
  bool valid = true;
  zc::Vector<DetachedModuleDependencySite> sites;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (!valid) { return; }
    DetachedModuleDependencySiteKind kind = DetachedModuleDependencySiteKind::Import;
    ast::NodeId path;
    if (syntax.kind == ast::SyntaxKind::ImportDeclaration) {
      path = ast::NodeId(syntax.payload.words[ast::kImportDeclarationPathWord]);
    } else if (syntax.kind == ast::SyntaxKind::ExportDeclaration) {
      path = ast::NodeId(syntax.payload.words[ast::kExportDeclarationPathWord]);
      if (!tree.contains(path)) { return; }
      kind = DetachedModuleDependencySiteKind::ForeignReexport;
    } else if (syntax.kind == ast::SyntaxKind::ModuleDeclaration &&
               static_cast<ast::ModuleDeclarationForm>(
                   syntax.payload.words[ast::kModuleDeclarationFormWord]) ==
                   ast::ModuleDeclarationForm::Alias) {
      path = ast::NodeId(syntax.payload.words[ast::kModuleDeclarationAliasTargetWord]);
      kind = DetachedModuleDependencySiteKind::ModuleAlias;
    } else {
      return;
    }
    if (!tree.contains(node) || node.value >= ZC_ASSERT_NONNULL(ordinals).size() ||
        ZC_ASSERT_NONNULL(ordinals)[node.value] == UINT32_MAX) {
      valid = false;
      return;
    }
    auto normalized = verifierModulePath(tree, path);
    if (normalized == zc::none) {
      valid = false;
      return;
    }
    auto site = DetachedModuleDependencySite::from(kind, zc::mv(ZC_ASSERT_NONNULL(normalized)),
                                                   ZC_ASSERT_NONNULL(ordinals)[node.value]);
    if (site == zc::none) {
      valid = false;
      return;
    }
    sites.add(zc::mv(ZC_ASSERT_NONNULL(site)));
  });
  if (!valid) { return zc::none; }
  return DetachedModuleDependencySiteSet::from(module.clone(), parsed.source().clone(),
                                               parsed.contentDigest(), zc::mv(sites));
}

template <typename T, typename Decode>
zc::Maybe<zc::Vector<T>> decodeCanonicalSequence(identity::CanonicalDecoder& decoder,
                                                 Decode decodeValue) {
  auto count = decoder.decodeSequenceSize(kMaximumCanonicalInputSequenceRecords);
  if (count == zc::none) { return zc::none; }
  zc::Vector<T> values;
  values.reserve(ZC_ASSERT_NONNULL(count));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto valueBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (valueBytes == zc::none) { return zc::none; }
    auto value = decodeValue(ZC_ASSERT_NONNULL(valueBytes).asPtr());
    if (value == zc::none) { return zc::none; }
    values.add(zc::mv(ZC_ASSERT_NONNULL(value)));
  }
  return zc::mv(values);
}

bool isSelected(zc::ArrayPtr<const SelectedModuleCatalog> catalogs,
                const identity::ModuleKey& module) {
  const auto moduleBytes = module.encode();
  for (const auto& catalog : catalogs) {
    for (const auto& entry : catalog.entries()) {
      if (entry.module().encode().asPtr() == moduleBytes.asPtr()) { return true; }
    }
  }
  return false;
}

bool isSelected(zc::ArrayPtr<const SelectedModuleCatalog> catalogs,
                const identity::ModuleKey& module, const identity::SourceFileKey& source) {
  const auto moduleBytes = module.encode();
  for (const auto& catalog : catalogs) {
    for (const auto& entry : catalog.entries()) {
      if (entry.module().encode().asPtr() == moduleBytes.asPtr() &&
          sameSource(entry.source(), source)) {
        return true;
      }
    }
  }
  return false;
}

bool ledgerContains(zc::ArrayPtr<const ModuleGraphInputLedgerEntry> entries,
                    const ModuleGraphInputLedgerEntry& value) {
  for (const auto& entry : entries) {
    if (entry == value) { return true; }
  }
  return false;
}

bool validLedgerKey(ModuleGraphInputFamily family, zc::ArrayPtr<const uint8_t> bytes) {
  switch (family) {
    case ModuleGraphInputFamily::SelectedModuleCatalog:
      return SelectedModuleCatalogInput::decodeKey(bytes) != zc::none;
    case ModuleGraphInputFamily::ModuleDependencySite:
      return ModuleDependencySiteInput::decodeKey(bytes) != zc::none;
    case ModuleGraphInputFamily::ModuleCatalogPathBucket:
      return incremental_module_resolution_query::ModuleCatalogPathBucketInput::decodeKey(bytes) !=
             zc::none;
    case ModuleGraphInputFamily::RequesterModuleAncestry:
      return incremental_module_resolution_query::RequesterModuleAncestryInput::decodeKey(bytes) !=
             zc::none;
    case ModuleGraphInputFamily::ModuleSearchRoots:
      return incremental_module_resolution_query::ModuleSearchRootsInput::decodeKey(bytes) !=
             zc::none;
    case ModuleGraphInputFamily::DependencyAliasRoot:
      return incremental_module_resolution_query::DependencyAliasRootInput::decodeKey(bytes) !=
             zc::none;
    case ModuleGraphInputFamily::ConfiguredPrelude:
      return incremental_module_resolution_query::ConfiguredPreludeInput::decodeKey(bytes) !=
             zc::none;
  }
  return false;
}

bool eraseLedgerEntry(query::InputTransaction& transaction,
                      const ModuleGraphInputLedgerEntry& entry) {
  switch (entry.family()) {
    case ModuleGraphInputFamily::SelectedModuleCatalog: {
      auto key = SelectedModuleCatalogInput::decodeKey(entry.keyBytes());
      return key != zc::none &&
             transaction.erase<SelectedModuleCatalogInput>(ZC_ASSERT_NONNULL(key)).isApplied();
    }
    case ModuleGraphInputFamily::ModuleDependencySite: {
      auto key = ModuleDependencySiteInput::decodeKey(entry.keyBytes());
      return key != zc::none &&
             transaction.erase<ModuleDependencySiteInput>(ZC_ASSERT_NONNULL(key)).isApplied();
    }
    case ModuleGraphInputFamily::ModuleCatalogPathBucket: {
      auto key = incremental_module_resolution_query::ModuleCatalogPathBucketInput::decodeKey(
          entry.keyBytes());
      return key != zc::none &&
             transaction
                 .erase<incremental_module_resolution_query::ModuleCatalogPathBucketInput>(
                     ZC_ASSERT_NONNULL(key))
                 .isApplied();
    }
    case ModuleGraphInputFamily::RequesterModuleAncestry: {
      auto key = incremental_module_resolution_query::RequesterModuleAncestryInput::decodeKey(
          entry.keyBytes());
      return key != zc::none &&
             transaction
                 .erase<incremental_module_resolution_query::RequesterModuleAncestryInput>(
                     ZC_ASSERT_NONNULL(key))
                 .isApplied();
    }
    case ModuleGraphInputFamily::ModuleSearchRoots: {
      auto key =
          incremental_module_resolution_query::ModuleSearchRootsInput::decodeKey(entry.keyBytes());
      return key != zc::none &&
             transaction
                 .erase<incremental_module_resolution_query::ModuleSearchRootsInput>(
                     ZC_ASSERT_NONNULL(key))
                 .isApplied();
    }
    case ModuleGraphInputFamily::DependencyAliasRoot: {
      auto key = incremental_module_resolution_query::DependencyAliasRootInput::decodeKey(
          entry.keyBytes());
      return key != zc::none &&
             transaction
                 .erase<incremental_module_resolution_query::DependencyAliasRootInput>(
                     ZC_ASSERT_NONNULL(key))
                 .isApplied();
    }
    case ModuleGraphInputFamily::ConfiguredPrelude: {
      auto key =
          incremental_module_resolution_query::ConfiguredPreludeInput::decodeKey(entry.keyBytes());
      return key != zc::none &&
             transaction
                 .erase<incremental_module_resolution_query::ConfiguredPreludeInput>(
                     ZC_ASSERT_NONNULL(key))
                 .isApplied();
    }
  }
  return false;
}

}  // namespace

ModuleGraphInputLedgerEntry::ModuleGraphInputLedgerEntry(ModuleGraphInputFamily family,
                                                         zc::Array<uint8_t>&& keyBytes) noexcept
    : familyValue(family), keyBytesValue(zc::mv(keyBytes)) {}

zc::Maybe<ModuleGraphInputLedgerEntry> ModuleGraphInputLedgerEntry::from(
    ModuleGraphInputFamily family, zc::Array<uint8_t>&& keyBytes) {
  if (!validLedgerKey(family, keyBytes.asPtr())) { return zc::none; }
  return ModuleGraphInputLedgerEntry(family, zc::mv(keyBytes));
}

ModuleGraphInputLedgerEntry ModuleGraphInputLedgerEntry::clone() const {
  return ModuleGraphInputLedgerEntry(familyValue, zc::heapArray<uint8_t>(keyBytesValue.asPtr()));
}

ModuleGraphInputFamily ModuleGraphInputLedgerEntry::family() const noexcept { return familyValue; }

zc::ArrayPtr<const uint8_t> ModuleGraphInputLedgerEntry::keyBytes() const noexcept {
  return keyBytesValue.asPtr();
}

zc::Array<uint8_t> ModuleGraphInputLedgerEntry::encodeCanonical() const {
  identity::CanonicalEncoder encoder;
  encoder.encodeUint8(static_cast<uint8_t>(familyValue));
  encoder.encodeByteString(keyBytesValue.asPtr());
  return encoder.finish();
}

bool ModuleGraphInputLedgerEntry::operator==(
    const ModuleGraphInputLedgerEntry& other) const noexcept {
  return familyValue == other.familyValue && keyBytesValue.asPtr() == other.keyBytesValue.asPtr();
}

bool ModuleGraphInputLedgerEntry::operator<(
    const ModuleGraphInputLedgerEntry& other) const noexcept {
  if (familyValue != other.familyValue) {
    return static_cast<uint8_t>(familyValue) < static_cast<uint8_t>(other.familyValue);
  }
  return compareBytes(keyBytesValue.asPtr(), other.keyBytesValue.asPtr()) < 0;
}

VerifiedModuleGraphInputLedger::VerifiedModuleGraphInputLedger(
    zc::Vector<ModuleGraphInputLedgerEntry>&& entries) noexcept
    : entryValues(zc::mv(entries)) {}

VerifiedModuleGraphInputLedger VerifiedModuleGraphInputLedger::empty() {
  zc::Vector<ModuleGraphInputLedgerEntry> entries;
  return VerifiedModuleGraphInputLedger(zc::mv(entries));
}

zc::Maybe<VerifiedModuleGraphInputLedger> VerifiedModuleGraphInputLedger::from(
    zc::Vector<ModuleGraphInputLedgerEntry>&& entries) {
  if (entries.size() > kMaximumLedgerEntries) { return zc::none; }
  basic::stableSort(entries.asPtr(),
                    [](const auto& left, const auto& right) { return left < right; });
  for (size_t index = 1; index < entries.size(); ++index) {
    if (entries[index - 1] == entries[index]) { return zc::none; }
  }
  return VerifiedModuleGraphInputLedger(zc::mv(entries));
}

VerifiedModuleGraphInputLedger VerifiedModuleGraphInputLedger::clone() const {
  zc::Vector<ModuleGraphInputLedgerEntry> entries(entryValues.size());
  for (const auto& entry : entryValues) { entries.add(entry.clone()); }
  return VerifiedModuleGraphInputLedger(zc::mv(entries));
}

zc::ArrayPtr<const ModuleGraphInputLedgerEntry> VerifiedModuleGraphInputLedger::entries()
    const noexcept {
  return entryValues.asPtr();
}

zc::Array<uint8_t> VerifiedModuleGraphInputLedger::encodeCanonical() const {
  identity::CanonicalEncoder encoder;
  encoder.encodeSequenceSize(entryValues.size());
  for (const auto& entry : entryValues) {
    const auto bytes = entry.encodeCanonical();
    encoder.encodeByteString(bytes.asPtr());
  }
  return encoder.finish();
}

bool VerifiedModuleGraphInputLedger::operator==(
    const VerifiedModuleGraphInputLedger& other) const noexcept {
  return encodeCanonical().asPtr() == other.encodeCanonical().asPtr();
}

struct VerifiedModuleGraphInputPayload::Impl final {
  Impl(incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
       zc::Vector<identity::CrateKey>&& projectedCoreCrates,
       zc::Vector<SelectedModuleCatalog>&& selectedModuleCatalogs,
       zc::Vector<DetachedModuleDependencySiteSet>&& dependencySiteSets,
       zc::Vector<identity::RequesterModuleAncestry>&& requesterAncestries,
       zc::Vector<incremental_module_resolution_query::CanonicalModuleCatalogBucket>&&
           catalogBuckets,
       zc::Vector<incremental_module_resolution_query::CanonicalModuleSearchRoots>&& searchRoots,
       zc::Vector<ConfiguredDependencyAlias>&& dependencyAliases,
       zc::Vector<ConfiguredCratePrelude>&& configuredPreludes) noexcept
      : contextRoots(zc::mv(contextRoots)),
        projectedCoreCrates(zc::mv(projectedCoreCrates)),
        catalogs(zc::mv(selectedModuleCatalogs)),
        dependencySites(zc::mv(dependencySiteSets)),
        requesterAncestries(zc::mv(requesterAncestries)),
        catalogBuckets(zc::mv(catalogBuckets)),
        searchRoots(zc::mv(searchRoots)),
        dependencyAliases(zc::mv(dependencyAliases)),
        configuredPreludes(zc::mv(configuredPreludes)) {}

  incremental_binding_query::CompilationRootSetQueryKey contextRoots;
  zc::Vector<identity::CrateKey> projectedCoreCrates;
  zc::Vector<SelectedModuleCatalog> catalogs;
  zc::Vector<DetachedModuleDependencySiteSet> dependencySites;
  zc::Vector<identity::RequesterModuleAncestry> requesterAncestries;
  zc::Vector<incremental_module_resolution_query::CanonicalModuleCatalogBucket> catalogBuckets;
  zc::Vector<incremental_module_resolution_query::CanonicalModuleSearchRoots> searchRoots;
  zc::Vector<ConfiguredDependencyAlias> dependencyAliases;
  zc::Vector<ConfiguredCratePrelude> configuredPreludes;
};

VerifiedModuleGraphInputPayload::VerifiedModuleGraphInputPayload(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedModuleGraphInputPayload::~VerifiedModuleGraphInputPayload() noexcept(false) = default;
VerifiedModuleGraphInputPayload::VerifiedModuleGraphInputPayload(
    VerifiedModuleGraphInputPayload&&) noexcept = default;
VerifiedModuleGraphInputPayload& VerifiedModuleGraphInputPayload::operator=(
    VerifiedModuleGraphInputPayload&&) noexcept = default;

zc::Maybe<VerifiedModuleGraphInputPayload> VerifiedModuleGraphInputPayload::from(
    incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
    zc::Vector<identity::CrateKey>&& projectedCoreCrates,
    zc::Vector<SelectedModuleCatalog>&& selectedModuleCatalogs,
    zc::Vector<DetachedModuleDependencySiteSet>&& dependencySiteSets,
    zc::Vector<identity::RequesterModuleAncestry>&& requesterAncestries,
    zc::Vector<incremental_module_resolution_query::CanonicalModuleCatalogBucket>&& catalogBuckets,
    zc::Vector<incremental_module_resolution_query::CanonicalModuleSearchRoots>&& searchRoots,
    zc::Vector<ConfiguredDependencyAlias>&& dependencyAliases,
    zc::Vector<ConfiguredCratePrelude>&& configuredPreludes) {
  if (projectedCoreCrates.empty() || selectedModuleCatalogs.empty() ||
      selectedModuleCatalogs.size() != searchRoots.size() ||
      selectedModuleCatalogs.size() != configuredPreludes.size()) {
    return zc::none;
  }
  sortByBytes(projectedCoreCrates, [](const identity::CrateKey& value) { return value.encode(); });
  sortByBytes(selectedModuleCatalogs,
              [](const SelectedModuleCatalog& value) { return value.crate().encode(); });
  sortByBytes(dependencySiteSets,
              [](const DetachedModuleDependencySiteSet& value) { return value.module().encode(); });
  sortByBytes(requesterAncestries, [](const identity::RequesterModuleAncestry& value) {
    return value.requester().encode();
  });
  sortByBytes(catalogBuckets,
              [](const incremental_module_resolution_query::CanonicalModuleCatalogBucket& value) {
                return value.key().encode();
              });
  sortByBytes(searchRoots,
              [](const incremental_module_resolution_query::CanonicalModuleSearchRoots& value) {
                return value.crate().encode();
              });
  sortByBytes(dependencyAliases,
              [](const ConfiguredDependencyAlias& value) { return value.key.encode(); });
  sortByBytes(configuredPreludes,
              [](const ConfiguredCratePrelude& value) { return value.crate.encode(); });
  const auto duplicates = [](const auto& values, const auto& bytes) {
    for (size_t index = 1; index < values.size(); ++index) {
      if (bytes(values[index - 1]).asPtr() == bytes(values[index]).asPtr()) { return true; }
    }
    return false;
  };
  if (duplicates(projectedCoreCrates,
                 [](const identity::CrateKey& value) { return value.encode(); }) ||
      duplicates(selectedModuleCatalogs,
                 [](const SelectedModuleCatalog& value) { return value.crate().encode(); }) ||
      duplicates(
          dependencySiteSets,
          [](const DetachedModuleDependencySiteSet& value) { return value.module().encode(); }) ||
      duplicates(requesterAncestries,
                 [](const identity::RequesterModuleAncestry& value) {
                   return value.requester().encode();
                 }) ||
      duplicates(
          catalogBuckets,
          [](const incremental_module_resolution_query::CanonicalModuleCatalogBucket& value) {
            return value.key().encode();
          }) ||
      duplicates(searchRoots,
                 [](const incremental_module_resolution_query::CanonicalModuleSearchRoots& value) {
                   return value.crate().encode();
                 }) ||
      duplicates(dependencyAliases,
                 [](const ConfiguredDependencyAlias& value) { return value.key.encode(); }) ||
      duplicates(configuredPreludes,
                 [](const ConfiguredCratePrelude& value) { return value.crate.encode(); })) {
    return zc::none;
  }
  return VerifiedModuleGraphInputPayload(zc::heap<Impl>(
      zc::mv(contextRoots), zc::mv(projectedCoreCrates), zc::mv(selectedModuleCatalogs),
      zc::mv(dependencySiteSets), zc::mv(requesterAncestries), zc::mv(catalogBuckets),
      zc::mv(searchRoots), zc::mv(dependencyAliases), zc::mv(configuredPreludes)));
}

VerifiedModuleGraphInputPayload VerifiedModuleGraphInputPayload::clone() const {
  zc::Vector<identity::CrateKey> projected(impl->projectedCoreCrates.size());
  for (const auto& value : impl->projectedCoreCrates) { projected.add(value.clone()); }
  zc::Vector<SelectedModuleCatalog> catalogs(impl->catalogs.size());
  for (const auto& value : impl->catalogs) { catalogs.add(value.clone()); }
  zc::Vector<DetachedModuleDependencySiteSet> sites(impl->dependencySites.size());
  for (const auto& value : impl->dependencySites) { sites.add(value.clone()); }
  zc::Vector<identity::RequesterModuleAncestry> ancestries(impl->requesterAncestries.size());
  for (const auto& value : impl->requesterAncestries) { ancestries.add(value.clone()); }
  zc::Vector<incremental_module_resolution_query::CanonicalModuleCatalogBucket> buckets(
      impl->catalogBuckets.size());
  for (const auto& value : impl->catalogBuckets) { buckets.add(value.clone()); }
  zc::Vector<incremental_module_resolution_query::CanonicalModuleSearchRoots> roots(
      impl->searchRoots.size());
  for (const auto& value : impl->searchRoots) { roots.add(value.clone()); }
  zc::Vector<ConfiguredDependencyAlias> aliases(impl->dependencyAliases.size());
  for (const auto& value : impl->dependencyAliases) {
    aliases.add(ConfiguredDependencyAlias{value.key.clone(), value.target.clone()});
  }
  zc::Vector<ConfiguredCratePrelude> preludes(impl->configuredPreludes.size());
  for (const auto& value : impl->configuredPreludes) {
    preludes.add(ConfiguredCratePrelude{value.crate.clone(), value.target.clone()});
  }
  return VerifiedModuleGraphInputPayload(zc::heap<Impl>(
      impl->contextRoots.clone(), zc::mv(projected), zc::mv(catalogs), zc::mv(sites),
      zc::mv(ancestries), zc::mv(buckets), zc::mv(roots), zc::mv(aliases), zc::mv(preludes)));
}

const incremental_binding_query::CompilationRootSetQueryKey&
VerifiedModuleGraphInputPayload::contextRoots() const noexcept {
  return impl->contextRoots;
}
zc::ArrayPtr<const identity::CrateKey> VerifiedModuleGraphInputPayload::projectedCoreCrates()
    const noexcept {
  return impl->projectedCoreCrates.asPtr();
}
zc::ArrayPtr<const SelectedModuleCatalog> VerifiedModuleGraphInputPayload::selectedModuleCatalogs()
    const noexcept {
  return impl->catalogs.asPtr();
}
zc::ArrayPtr<const DetachedModuleDependencySiteSet>
VerifiedModuleGraphInputPayload::dependencySiteSets() const noexcept {
  return impl->dependencySites.asPtr();
}
zc::ArrayPtr<const identity::RequesterModuleAncestry>
VerifiedModuleGraphInputPayload::requesterAncestries() const noexcept {
  return impl->requesterAncestries.asPtr();
}
zc::ArrayPtr<const incremental_module_resolution_query::CanonicalModuleCatalogBucket>
VerifiedModuleGraphInputPayload::catalogBuckets() const noexcept {
  return impl->catalogBuckets.asPtr();
}
zc::ArrayPtr<const incremental_module_resolution_query::CanonicalModuleSearchRoots>
VerifiedModuleGraphInputPayload::searchRoots() const noexcept {
  return impl->searchRoots.asPtr();
}
zc::ArrayPtr<const ConfiguredDependencyAlias> VerifiedModuleGraphInputPayload::dependencyAliases()
    const noexcept {
  return impl->dependencyAliases.asPtr();
}
zc::ArrayPtr<const ConfiguredCratePrelude> VerifiedModuleGraphInputPayload::configuredPreludes()
    const noexcept {
  return impl->configuredPreludes.asPtr();
}

zc::Array<uint8_t> VerifiedModuleGraphInputPayload::encodeCanonical() const {
  identity::CanonicalEncoder encoder;
  encoder.encodeByteString(impl->contextRoots.encodeCanonical().asPtr());
  encoder.encodeSequenceSize(impl->projectedCoreCrates.size());
  for (const auto& value : impl->projectedCoreCrates) {
    encoder.encodeByteString(value.encode().asPtr());
  }
  encoder.encodeSequenceSize(impl->catalogs.size());
  for (const auto& value : impl->catalogs) {
    encoder.encodeByteString(value.encodeCanonical().asPtr());
  }
  encoder.encodeSequenceSize(impl->dependencySites.size());
  for (const auto& value : impl->dependencySites) {
    encoder.encodeByteString(value.encodeCanonical().asPtr());
  }
  encoder.encodeSequenceSize(impl->requesterAncestries.size());
  for (const auto& value : impl->requesterAncestries) {
    encoder.encodeByteString(value.encode().asPtr());
  }
  encoder.encodeSequenceSize(impl->catalogBuckets.size());
  for (const auto& value : impl->catalogBuckets) {
    encoder.encodeByteString(value.encode().asPtr());
  }
  encoder.encodeSequenceSize(impl->searchRoots.size());
  for (const auto& value : impl->searchRoots) { encoder.encodeByteString(value.encode().asPtr()); }
  encoder.encodeSequenceSize(impl->dependencyAliases.size());
  for (const auto& value : impl->dependencyAliases) {
    encoder.encodeByteString(value.key.encode().asPtr());
    encoder.encodeByteString(value.target.encode().asPtr());
  }
  encoder.encodeSequenceSize(impl->configuredPreludes.size());
  for (const auto& value : impl->configuredPreludes) {
    encoder.encodeByteString(value.crate.encode().asPtr());
    encoder.encodeByteString(value.target.encode().asPtr());
  }
  return frame(kModuleStructureTransactionDomain, encoder.finish().asPtr());
}

bool VerifiedModuleGraphInputPayload::operator==(
    const VerifiedModuleGraphInputPayload& other) const {
  return encodeCanonical().asPtr() == other.encodeCanonical().asPtr();
}

zc::Maybe<VerifiedModuleGraphInputPayload> VerifiedModuleGraphInputPayload::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframeCanonicalInput(kModuleStructureTransactionDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto contextBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
  if (contextBytes == zc::none) { return zc::none; }
  auto contextRoots = incremental_binding_query::CompilationRootSetQueryKey::decodeCanonical(
      ZC_ASSERT_NONNULL(contextBytes).asPtr());
  if (contextRoots == zc::none) { return zc::none; }
  auto projected = decodeCanonicalSequence<identity::CrateKey>(
      decoder, [](zc::ArrayPtr<const uint8_t> value) { return decodeCrate(value); });
  auto catalogs = decodeCanonicalSequence<SelectedModuleCatalog>(
      decoder, [](zc::ArrayPtr<const uint8_t> value) {
        return SelectedModuleCatalog::decodeCanonical(value);
      });
  auto sites = decodeCanonicalSequence<DetachedModuleDependencySiteSet>(
      decoder, [](zc::ArrayPtr<const uint8_t> value) {
        return DetachedModuleDependencySiteSet::decodeCanonical(value);
      });
  auto ancestries = decodeCanonicalSequence<identity::RequesterModuleAncestry>(
      decoder, [](zc::ArrayPtr<const uint8_t> value) {
        return identity::RequesterModuleAncestry::decodeCanonical(value);
      });
  auto buckets =
      decodeCanonicalSequence<incremental_module_resolution_query::CanonicalModuleCatalogBucket>(
          decoder, [](zc::ArrayPtr<const uint8_t> value) {
            return incremental_module_resolution_query::ModuleCatalogPathBucketInput::decodeValue(
                value);
          });
  auto roots =
      decodeCanonicalSequence<incremental_module_resolution_query::CanonicalModuleSearchRoots>(
          decoder, [](zc::ArrayPtr<const uint8_t> value) {
            return incremental_module_resolution_query::ModuleSearchRootsInput::decodeValue(value);
          });
  if (projected == zc::none || catalogs == zc::none || sites == zc::none ||
      ancestries == zc::none || buckets == zc::none || roots == zc::none) {
    return zc::none;
  }
  auto aliasCount = decoder.decodeSequenceSize(kMaximumCanonicalInputSequenceRecords);
  if (aliasCount == zc::none) { return zc::none; }
  zc::Vector<ConfiguredDependencyAlias> aliases;
  aliases.reserve(ZC_ASSERT_NONNULL(aliasCount));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(aliasCount); ++index) {
    auto keyBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    auto targetBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (keyBytes == zc::none || targetBytes == zc::none) { return zc::none; }
    auto key = incremental_module_resolution_query::DependencyAliasRootInput::decodeKey(
        ZC_ASSERT_NONNULL(keyBytes).asPtr());
    auto target = incremental_module_resolution_query::DependencyAliasRootInput::decodeValue(
        ZC_ASSERT_NONNULL(targetBytes).asPtr());
    if (key == zc::none || target == zc::none) { return zc::none; }
    aliases.add(ConfiguredDependencyAlias{zc::mv(ZC_ASSERT_NONNULL(key)),
                                          zc::mv(ZC_ASSERT_NONNULL(target))});
  }
  auto preludeCount = decoder.decodeSequenceSize(kMaximumCanonicalInputSequenceRecords);
  if (preludeCount == zc::none) { return zc::none; }
  zc::Vector<ConfiguredCratePrelude> preludes;
  preludes.reserve(ZC_ASSERT_NONNULL(preludeCount));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(preludeCount); ++index) {
    auto crateBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    auto targetBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (crateBytes == zc::none || targetBytes == zc::none) { return zc::none; }
    auto crate = decodeCrate(ZC_ASSERT_NONNULL(crateBytes).asPtr());
    auto target = incremental_module_resolution_query::ConfiguredPreludeInput::decodeValue(
        ZC_ASSERT_NONNULL(targetBytes).asPtr());
    if (crate == zc::none || target == zc::none) { return zc::none; }
    preludes.add(ConfiguredCratePrelude{zc::mv(ZC_ASSERT_NONNULL(crate)),
                                        zc::mv(ZC_ASSERT_NONNULL(target))});
  }
  if (!decoder.finished()) { return zc::none; }
  auto result = from(zc::mv(ZC_ASSERT_NONNULL(contextRoots)), zc::mv(ZC_ASSERT_NONNULL(projected)),
                     zc::mv(ZC_ASSERT_NONNULL(catalogs)), zc::mv(ZC_ASSERT_NONNULL(sites)),
                     zc::mv(ZC_ASSERT_NONNULL(ancestries)), zc::mv(ZC_ASSERT_NONNULL(buckets)),
                     zc::mv(ZC_ASSERT_NONNULL(roots)), zc::mv(aliases), zc::mv(preludes));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

struct VerifiedModuleGraphInputTransaction::Impl final {
  Impl(query::DatabaseRevision expectedPreviousRevision, VerifiedModuleGraphInputPayload&& payload,
       VerifiedModuleGraphInputLedger&& priorLedger, VerifiedModuleGraphInputLedger&& nextLedger,
       binder::CanonicalInputPayloadDigest&& payloadDigest) noexcept
      : expectedPreviousRevision(expectedPreviousRevision),
        payload(zc::mv(payload)),
        priorLedger(zc::mv(priorLedger)),
        nextLedger(zc::mv(nextLedger)),
        payloadDigest(zc::mv(payloadDigest)) {}

  query::DatabaseRevision expectedPreviousRevision;
  VerifiedModuleGraphInputPayload payload;
  VerifiedModuleGraphInputLedger priorLedger;
  VerifiedModuleGraphInputLedger nextLedger;
  binder::CanonicalInputPayloadDigest payloadDigest;
  bool committed = false;
};

VerifiedModuleGraphInputTransaction::VerifiedModuleGraphInputTransaction(
    zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

VerifiedModuleGraphInputTransaction::VerifiedModuleGraphInputTransaction(
    VerifiedModuleGraphInputTransaction&&) noexcept = default;
VerifiedModuleGraphInputTransaction& VerifiedModuleGraphInputTransaction::operator=(
    VerifiedModuleGraphInputTransaction&&) noexcept = default;
VerifiedModuleGraphInputTransaction::~VerifiedModuleGraphInputTransaction() noexcept(false) =
    default;

bool ModuleGraphInputTransactionVerifier::verify(
    const ModuleGraphInputTransactionAuthority& authority,
    const VerifiedModuleGraphInputTransaction& candidate) {
  if (candidate.impl.get() == nullptr) { return false; }
  const auto& value = *candidate.impl->payload.impl;
  if (authority.resolver.catalog().size() == 0 ||
      authority.parsedModules.size() != authority.resolver.catalog().size()) {
    return false;
  }
  zc::Vector<identity::CrateKey> expectedCoreCrates(value.projectedCoreCrates.size());
  for (const auto& crate : value.projectedCoreCrates) { expectedCoreCrates.add(crate.clone()); }
  sortByBytes(expectedCoreCrates, [](const identity::CrateKey& crate) { return crate.encode(); });
  auto expectedRoots = incremental_binding_query::CompilationRootSetQueryKey::fromVerified(
      authority.packageRequest, expectedCoreCrates.asPtr());
  if (expectedRoots == zc::none ||
      ZC_ASSERT_NONNULL(expectedRoots).encodeCanonical().asPtr() !=
          value.contextRoots.encodeCanonical().asPtr() ||
      expectedCoreCrates.size() != value.projectedCoreCrates.size()) {
    return false;
  }
  for (size_t index = 0; index < expectedCoreCrates.size(); ++index) {
    if (!sameCrate(expectedCoreCrates[index], value.projectedCoreCrates[index])) { return false; }
  }
  if (value.catalogs.size() == 0 || value.catalogs.size() != value.searchRoots.size() ||
      value.catalogs.size() != value.configuredPreludes.size()) {
    return false;
  }

  zc::TreeMap<zc::String, identity::CrateKey> coreRoots;
  size_t userRootCount = 0;
  for (const auto& root : value.contextRoots.roots()) {
    if (root.kind() == incremental_binding_query::CompilationRootKind::UserPackage) {
      ++userRootCount;
      continue;
    }
    identity::CanonicalDecoder decoder(root.toolchainCore().canonicalCrateBytes());
    auto crate = identity::CrateKey::decodeCanonical(decoder);
    if (crate == zc::none || !decoder.finished() ||
        ZC_ASSERT_NONNULL(crate).encode().asPtr() != root.toolchainCore().canonicalCrateBytes()) {
      return false;
    }
    auto key = zc::encodeHex(ZC_ASSERT_NONNULL(crate).encode().asPtr());
    if (coreRoots.find(key) != zc::none) { return false; }
    coreRoots.insert(zc::mv(key), zc::mv(ZC_ASSERT_NONNULL(crate)));
  }
  if (userRootCount == 0 || coreRoots.size() != value.projectedCoreCrates.size()) { return false; }
  for (const auto& projected : value.projectedCoreCrates) {
    auto key = zc::encodeHex(projected.encode().asPtr());
    auto expected = coreRoots.find(key);
    if (expected == zc::none ||
        ZC_ASSERT_NONNULL(expected).encode().asPtr() != projected.encode().asPtr()) {
      return false;
    }
  }

  zc::TreeMap<zc::String, const SelectedModuleRecord*> selectedModules;
  zc::TreeMap<zc::String, const SelectedModuleCatalog*> selectedCrates;
  for (const auto& catalog : value.catalogs) {
    auto crateKey = zc::encodeHex(catalog.crate().encode().asPtr());
    if (selectedCrates.find(crateKey) != zc::none) { return false; }
    selectedCrates.insert(zc::mv(crateKey), &catalog);
    for (const auto& selected : catalog.entries()) {
      if (selected.module().crate().encode().asPtr() != catalog.crate().encode().asPtr() ||
          !selected.source().belongsTo(catalog.crate())) {
        return false;
      }
      auto moduleKey = zc::encodeHex(selected.module().encode().asPtr());
      if (selectedModules.find(moduleKey) != zc::none) { return false; }
      selectedModules.insert(zc::mv(moduleKey), &selected);
    }
  }
  zc::TreeMap<zc::String, const binder::StructuralModuleCatalogEntry*> expectedCrates;
  for (const auto& expected : authority.resolver.catalog()) {
    auto crateKey = zc::encodeHex(expected.key.crate().encode().asPtr());
    if (expectedCrates.find(crateKey) == zc::none) {
      expectedCrates.insert(zc::mv(crateKey), &expected);
    }
  }
  if (selectedCrates.size() != expectedCrates.size()) { return false; }
  for (const auto& expected : authority.resolver.catalog()) {
    auto crateKey = zc::encodeHex(expected.key.crate().encode().asPtr());
    if (selectedCrates.find(crateKey) == zc::none) { return false; }
  }
  if (selectedModules.size() != authority.resolver.catalog().size()) { return false; }
  zc::TreeMap<zc::String, ConfiguredDependencyAlias> expectedAliases;
  for (const auto& expected : authority.resolver.catalog()) {
    auto key = zc::encodeHex(expected.key.encode().asPtr());
    auto selected = selectedModules.find(key);
    if (selected == zc::none ||
        ZC_ASSERT_NONNULL(selected)->module().encode().asPtr() != expected.key.encode().asPtr() ||
        ZC_ASSERT_NONNULL(selected)->source().encode().asPtr() !=
            expected.source.encode().asPtr()) {
      return false;
    }
    zc::Maybe<const binder::ParsedModuleGraphInput&> parsed;
    for (const auto& candidateParsed : authority.parsedModules) {
      if (candidateParsed.module != expected.module) { continue; }
      if (parsed != zc::none) { return false; }
      parsed = candidateParsed;
    }
    if (parsed == zc::none || ZC_ASSERT_NONNULL(parsed).parsedModule.source().encode().asPtr() !=
                                  expected.source.encode().asPtr()) {
      return false;
    }
    zc::Maybe<const DetachedModuleDependencySiteSet&> candidateSites;
    for (const auto& sites : value.dependencySites) {
      if (!sameModule(sites.module(), expected.key)) { continue; }
      if (candidateSites != zc::none) { return false; }
      candidateSites = sites;
    }
    auto reconstructed =
        reconstructVerifierSites(expected.key, ZC_ASSERT_NONNULL(parsed).parsedModule);
    if (candidateSites == zc::none || reconstructed == zc::none ||
        ZC_ASSERT_NONNULL(candidateSites).encodeCanonical().asPtr() !=
            ZC_ASSERT_NONNULL(reconstructed).encodeCanonical().asPtr()) {
      return false;
    }
    for (const auto& site : ZC_ASSERT_NONNULL(reconstructed).sites()) {
      auto alias = identity::DependencyAlias::fromCanonical(site.normalizedPath().front().text());
      if (alias == zc::none) { continue; }
      auto aliasKey = incremental_module_resolution_query::DependencyAliasRootQueryKey::from(
          expected.key.crate().clone(), ZC_ASSERT_NONNULL(alias).clone());
      if (aliasKey == zc::none) { return false; }
      zc::Maybe<const identity::ModuleKey&> aliasTarget;
      for (const auto& root : authority.resolver.dependencyAliasRootInputs()) {
        if (!sameCrate(root.requester, expected.key.crate()) ||
            root.alias.text() != ZC_ASSERT_NONNULL(alias).text()) {
          continue;
        }
        if (aliasTarget != zc::none) { return false; }
        aliasTarget = root.target;
      }
      auto target = aliasTarget == zc::none
                        ? incremental_module_resolution_query::ExplicitModuleTarget::absent()
                        : incremental_module_resolution_query::ExplicitModuleTarget::present(
                              ZC_ASSERT_NONNULL(aliasTarget).clone());
      if (ZC_ASSERT_NONNULL(alias).text() == "core"_zc) {
        if (isCoreCrate(expected.key.crate())) {
          if (aliasTarget != zc::none) { return false; }
        } else {
          auto projected = identity::projectToolchainCoreCrate(expected.key.crate());
          if (projected == zc::none || aliasTarget == zc::none ||
              !sameCrate(ZC_ASSERT_NONNULL(aliasTarget).crate(), ZC_ASSERT_NONNULL(projected)) ||
              ZC_ASSERT_NONNULL(aliasTarget).path().size() != 1 ||
              ZC_ASSERT_NONNULL(aliasTarget).path()[0].text() != "core"_zc) {
            return false;
          }
        }
      }
      auto encoded = ZC_ASSERT_NONNULL(aliasKey).encode();
      auto sortKey = zc::encodeHex(encoded.asPtr());
      auto prior = expectedAliases.find(sortKey);
      if (prior == zc::none) {
        expectedAliases.insert(
            zc::mv(sortKey),
            ConfiguredDependencyAlias{zc::mv(ZC_ASSERT_NONNULL(aliasKey)), zc::mv(target)});
      } else if (ZC_ASSERT_NONNULL(prior).target.encode().asPtr() != target.encode().asPtr()) {
        return false;
      }
    }
  }
  zc::TreeMap<zc::String, incremental_module_resolution_query::CanonicalModuleCatalogBucket>
      expectedBuckets;
  const auto addExpectedBucket = [&](const identity::CrateKey& crate,
                                     zc::ArrayPtr<const identity::ModulePathSegment> path) {
    auto bucketKey =
        identity::ModuleCatalogPathBucketKey::from(crate.clone(), cloneVerifierPath(path));
    if (bucketKey == zc::none) { return false; }
    zc::Maybe<const identity::ModuleKey&> selected;
    for (const auto& entry : authority.resolver.catalog()) {
      if (!sameCrate(entry.key.crate(), crate) || !verifierPathEquals(entry.key.path(), path)) {
        continue;
      }
      if (selected != zc::none) { return false; }
      selected = entry.key;
    }
    auto bucket =
        selected == zc::none
            ? identity::ModuleCatalogPathBucket::absent(zc::mv(ZC_ASSERT_NONNULL(bucketKey)))
            : identity::ModuleCatalogPathBucket::present(zc::mv(ZC_ASSERT_NONNULL(bucketKey)),
                                                         ZC_ASSERT_NONNULL(selected).clone());
    if (bucket == zc::none) { return false; }
    auto canonical =
        incremental_module_resolution_query::CanonicalModuleCatalogBucket::fromVerified(
            ZC_ASSERT_NONNULL(bucket));
    const auto encoded = canonical.key().encode();
    auto sortKey = zc::encodeHex(encoded.asPtr());
    auto prior = expectedBuckets.find(sortKey);
    if (prior == zc::none) {
      expectedBuckets.insert(zc::mv(sortKey), zc::mv(canonical));
      return true;
    }
    return ZC_ASSERT_NONNULL(prior).encode().asPtr() == canonical.encode().asPtr();
  };
  for (const auto& entry : authority.resolver.catalog()) {
    if (!addExpectedBucket(entry.key.crate(), entry.key.path())) { return false; }
    zc::Maybe<const binder::ParsedModuleGraphInput&> parsed;
    zc::Maybe<const identity::RequesterModuleAncestry&> ancestry;
    for (const auto& candidateParsed : authority.parsedModules) {
      if (candidateParsed.module == entry.module) { parsed = candidateParsed; }
    }
    for (const auto& candidateAncestry : authority.resolver.requesterAncestryInputs()) {
      if (candidateAncestry.requester().encode().asPtr() == entry.key.encode().asPtr()) {
        ancestry = candidateAncestry;
      }
    }
    if (parsed == zc::none || ancestry == zc::none) { return false; }
    auto sites = reconstructVerifierSites(entry.key, ZC_ASSERT_NONNULL(parsed).parsedModule);
    if (sites == zc::none) { return false; }
    for (const auto& site : ZC_ASSERT_NONNULL(sites).sites()) {
      for (const auto& ancestor : ZC_ASSERT_NONNULL(ancestry).ancestry()) {
        auto candidatePath = cloneVerifierPath(ancestor.path());
        for (const auto& segment : site.normalizedPath()) { candidatePath.add(segment.clone()); }
        if (!addExpectedBucket(entry.key.crate(), candidatePath.asPtr())) { return false; }
      }
      if (!addExpectedBucket(entry.key.crate(), site.normalizedPath())) { return false; }
      auto alias = identity::DependencyAlias::fromCanonical(site.normalizedPath().front().text());
      if (alias == zc::none) { continue; }
      auto aliasKey = incremental_module_resolution_query::DependencyAliasRootQueryKey::from(
          entry.key.crate().clone(), zc::mv(ZC_ASSERT_NONNULL(alias)));
      if (aliasKey == zc::none) { return false; }
      auto configured =
          expectedAliases.find(zc::encodeHex(ZC_ASSERT_NONNULL(aliasKey).encode().asPtr()));
      if (configured == zc::none) { return false; }
      ZC_IF_SOME(target, ZC_ASSERT_NONNULL(configured).target.target()) {
        auto candidatePath = cloneVerifierPath(target.path());
        for (size_t index = 1; index < site.normalizedPath().size(); ++index) {
          candidatePath.add(site.normalizedPath()[index].clone());
        }
        if (!addExpectedBucket(target.crate(), candidatePath.asPtr())) { return false; }
      }
    }
  }
  for (const auto& catalog : value.catalogs) {
    if (isCoreCrate(catalog.crate())) { continue; }
    auto projected = identity::projectToolchainCoreCrate(catalog.crate());
    if (projected == zc::none) { return false; }
    zc::Vector<identity::ModulePathSegment> preludePath;
    auto coreSegment = identity::ModulePathSegment::fromCanonical("core"_zc);
    auto preludeSegment = identity::ModulePathSegment::fromCanonical("prelude"_zc);
    if (coreSegment == zc::none || preludeSegment == zc::none) { return false; }
    preludePath.add(zc::mv(ZC_ASSERT_NONNULL(coreSegment)));
    preludePath.add(zc::mv(ZC_ASSERT_NONNULL(preludeSegment)));
    if (!addExpectedBucket(ZC_ASSERT_NONNULL(projected), preludePath.asPtr())) { return false; }
  }
  if (selectedModules.size() != value.dependencySites.size() ||
      selectedModules.size() != value.requesterAncestries.size() ||
      authority.resolver.requesterAncestryInputs().size() != value.requesterAncestries.size()) {
    return false;
  }

  for (const auto& sites : value.dependencySites) {
    auto key = zc::encodeHex(sites.module().encode().asPtr());
    auto selected = selectedModules.find(key);
    if (selected == zc::none ||
        ZC_ASSERT_NONNULL(selected)->source().encode().asPtr() != sites.source().encode().asPtr()) {
      return false;
    }
  }
  for (const auto& ancestry : value.requesterAncestries) {
    auto key = zc::encodeHex(ancestry.requester().encode().asPtr());
    if (selectedModules.find(key) == zc::none || ancestry.ancestry().size() == 0 ||
        ancestry.ancestry().front().encode().asPtr() != ancestry.requester().encode().asPtr()) {
      return false;
    }
    size_t matches = 0;
    for (const auto& expected : authority.resolver.requesterAncestryInputs()) {
      if (expected.requester().encode().asPtr() != ancestry.requester().encode().asPtr()) {
        continue;
      }
      if (expected.encode().asPtr() != ancestry.encode().asPtr()) { return false; }
      ++matches;
    }
    if (matches != 1) { return false; }
  }

  for (const auto& roots : value.searchRoots) {
    auto key = zc::encodeHex(roots.crate().encode().asPtr());
    if (selectedCrates.find(key) == zc::none || roots.roots().size() == 0) { return false; }
    auto expected = incremental_module_resolution_query::CanonicalModuleSearchRoots::fromVerified(
        roots.crate(), authority.resolver.searchRootInputs());
    if (expected == zc::none ||
        ZC_ASSERT_NONNULL(expected).encode().asPtr() != roots.encode().asPtr()) {
      return false;
    }
  }
  for (const auto& prelude : value.configuredPreludes) {
    auto crateKey = zc::encodeHex(prelude.crate.encode().asPtr());
    if (selectedCrates.find(crateKey) == zc::none) { return false; }
    const bool core =
        prelude.crate.unit().kind() == identity::CompilationUnitKind::Toolchain &&
        prelude.crate.unit().toolchain().component() == identity::ToolchainComponent::Core;
    auto target = prelude.target.target();
    if (core != (target == zc::none)) { return false; }
    ZC_IF_SOME(module, target) {
      auto projected = identity::projectToolchainCoreCrate(prelude.crate);
      auto moduleKey = zc::encodeHex(module.encode().asPtr());
      if (projected == zc::none ||
          module.crate().encode().asPtr() != ZC_ASSERT_NONNULL(projected).encode().asPtr() ||
          selectedModules.find(moduleKey) == zc::none || module.path().size() != 2 ||
          module.path()[0].text() != "core"_zc || module.path()[1].text() != "prelude"_zc) {
        return false;
      }
    }
  }
  if (expectedAliases.size() != value.dependencyAliases.size()) { return false; }
  for (const auto& alias : value.dependencyAliases) {
    auto expectedAlias = expectedAliases.find(zc::encodeHex(alias.key.encode().asPtr()));
    if (expectedAlias == zc::none ||
        ZC_ASSERT_NONNULL(expectedAlias).target.encode().asPtr() != alias.target.encode().asPtr()) {
      return false;
    }
    ZC_IF_SOME(target, alias.target.target()) {
      auto key = zc::encodeHex(target.encode().asPtr());
      if (selectedModules.find(key) == zc::none) { return false; }
    }
  }
  if (expectedBuckets.size() != value.catalogBuckets.size()) { return false; }
  for (const auto& bucket : value.catalogBuckets) {
    auto expectedBucket = expectedBuckets.find(zc::encodeHex(bucket.key().encode().asPtr()));
    if (expectedBucket == zc::none ||
        ZC_ASSERT_NONNULL(expectedBucket).encode().asPtr() != bucket.encode().asPtr()) {
      return false;
    }
    ZC_IF_SOME(target, bucket.module()) {
      auto key = zc::encodeHex(target.encode().asPtr());
      if (selectedModules.find(key) == zc::none) { return false; }
    }
  }

  zc::Vector<ModuleGraphInputLedgerEntry> entries(
      value.catalogs.size() + value.dependencySites.size() + value.requesterAncestries.size() +
      value.catalogBuckets.size() + value.searchRoots.size() + value.dependencyAliases.size() +
      value.configuredPreludes.size());
  const auto appendEntry = [&](ModuleGraphInputFamily family, zc::Array<uint8_t>&& keyBytes) {
    auto entry = ModuleGraphInputLedgerEntry::from(family, zc::mv(keyBytes));
    if (entry == zc::none) { return false; }
    entries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
    return true;
  };
  for (const auto& catalog : value.catalogs) {
    if (!appendEntry(ModuleGraphInputFamily::SelectedModuleCatalog, catalog.crate().encode())) {
      return false;
    }
  }
  for (const auto& sites : value.dependencySites) {
    if (!appendEntry(ModuleGraphInputFamily::ModuleDependencySite, sites.module().encode())) {
      return false;
    }
  }
  for (const auto& ancestry : value.requesterAncestries) {
    if (!appendEntry(ModuleGraphInputFamily::RequesterModuleAncestry,
                     ancestry.requester().encode())) {
      return false;
    }
  }
  for (const auto& bucket : value.catalogBuckets) {
    if (!appendEntry(ModuleGraphInputFamily::ModuleCatalogPathBucket, bucket.key().encode())) {
      return false;
    }
  }
  for (const auto& roots : value.searchRoots) {
    if (!appendEntry(ModuleGraphInputFamily::ModuleSearchRoots, roots.crate().encode())) {
      return false;
    }
  }
  for (const auto& alias : value.dependencyAliases) {
    if (!appendEntry(ModuleGraphInputFamily::DependencyAliasRoot, alias.key.encode())) {
      return false;
    }
  }
  for (const auto& prelude : value.configuredPreludes) {
    if (!appendEntry(ModuleGraphInputFamily::ConfiguredPrelude, prelude.crate.encode())) {
      return false;
    }
  }
  auto expectedLedger = VerifiedModuleGraphInputLedger::from(zc::mv(entries));
  if (expectedLedger == zc::none || ZC_ASSERT_NONNULL(expectedLedger).encodeCanonical().asPtr() !=
                                        candidate.impl->nextLedger.encodeCanonical().asPtr()) {
    return false;
  }
  zc::Vector<ModuleGraphInputLedgerEntry> priorEntries(
      candidate.impl->priorLedger.entries().size());
  for (const auto& entry : candidate.impl->priorLedger.entries()) {
    priorEntries.add(entry.clone());
  }
  auto reconstructedPrior = VerifiedModuleGraphInputLedger::from(zc::mv(priorEntries));
  return reconstructedPrior != zc::none &&
         ZC_ASSERT_NONNULL(reconstructedPrior).encodeCanonical().asPtr() ==
             candidate.impl->priorLedger.encodeCanonical().asPtr();
}

bool VerifiedModuleGraphInputVerifier::verify(const ModuleGraphInputTransactionAuthority& authority,
                                              const VerifiedModuleGraphInputPayload& candidate) {
  if (candidate.impl.get() == nullptr) { return false; }
  auto decoded = VerifiedModuleGraphInputPayload::decodeCanonical(candidate.encodeCanonical());
  if (decoded == zc::none || ZC_ASSERT_NONNULL(decoded) != candidate) { return false; }

  zc::Vector<ModuleGraphInputLedgerEntry> entries(
      candidate.selectedModuleCatalogs().size() + candidate.dependencySiteSets().size() +
      candidate.requesterAncestries().size() + candidate.catalogBuckets().size() +
      candidate.searchRoots().size() + candidate.dependencyAliases().size() +
      candidate.configuredPreludes().size());
  const auto appendEntry = [&](ModuleGraphInputFamily family, zc::Array<uint8_t>&& keyBytes) {
    auto entry = ModuleGraphInputLedgerEntry::from(family, zc::mv(keyBytes));
    if (entry == zc::none) { return false; }
    entries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
    return true;
  };
  for (const auto& catalog : candidate.selectedModuleCatalogs()) {
    if (!appendEntry(ModuleGraphInputFamily::SelectedModuleCatalog, catalog.crate().encode())) {
      return false;
    }
  }
  for (const auto& sites : candidate.dependencySiteSets()) {
    if (!appendEntry(ModuleGraphInputFamily::ModuleDependencySite, sites.module().encode())) {
      return false;
    }
  }
  for (const auto& ancestry : candidate.requesterAncestries()) {
    if (!appendEntry(ModuleGraphInputFamily::RequesterModuleAncestry,
                     ancestry.requester().encode())) {
      return false;
    }
  }
  for (const auto& bucket : candidate.catalogBuckets()) {
    if (!appendEntry(ModuleGraphInputFamily::ModuleCatalogPathBucket, bucket.key().encode())) {
      return false;
    }
  }
  for (const auto& roots : candidate.searchRoots()) {
    if (!appendEntry(ModuleGraphInputFamily::ModuleSearchRoots, roots.crate().encode())) {
      return false;
    }
  }
  for (const auto& alias : candidate.dependencyAliases()) {
    if (!appendEntry(ModuleGraphInputFamily::DependencyAliasRoot, alias.key.encode())) {
      return false;
    }
  }
  for (const auto& prelude : candidate.configuredPreludes()) {
    if (!appendEntry(ModuleGraphInputFamily::ConfiguredPrelude, prelude.crate.encode())) {
      return false;
    }
  }
  auto nextLedger = VerifiedModuleGraphInputLedger::from(zc::mv(entries));
  auto payloadBytes = candidate.encodeCanonical();
  auto payloadDigest =
      computeCanonicalInputPayloadDigest(kModuleStructureTransactionDomain, payloadBytes.asPtr());
  if (nextLedger == zc::none || payloadDigest == zc::none) { return false; }
  auto transaction =
      VerifiedModuleGraphInputTransaction(zc::heap<VerifiedModuleGraphInputTransaction::Impl>(
          query::DatabaseRevision(), candidate.clone(), VerifiedModuleGraphInputLedger::empty(),
          zc::mv(ZC_ASSERT_NONNULL(nextLedger)), zc::mv(ZC_ASSERT_NONNULL(payloadDigest))));
  return ModuleGraphInputTransactionVerifier::verify(authority, transaction);
}

zc::Maybe<VerifiedModuleGraphInputTransaction> VerifiedModuleGraphInputTransaction::prepare(
    const ModuleGraphInputTransactionAuthority& authority,
    query::DatabaseRevision expectedPreviousRevision,
    incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
    zc::Vector<identity::CrateKey>&& projectedCoreCrates,
    zc::Vector<SelectedModuleCatalog>&& catalogs,
    zc::Vector<DetachedModuleDependencySiteSet>&& dependencySites,
    zc::Vector<identity::RequesterModuleAncestry>&& requesterAncestries,
    zc::Vector<incremental_module_resolution_query::CanonicalModuleCatalogBucket>&& catalogBuckets,
    zc::Vector<incremental_module_resolution_query::CanonicalModuleSearchRoots>&& searchRoots,
    zc::Vector<ConfiguredDependencyAlias>&& dependencyAliases,
    zc::Vector<ConfiguredCratePrelude>&& configuredPreludes,
    const VerifiedModuleGraphInputLedger& priorLedger) {
  if (catalogs.size() == 0 || searchRoots.size() != catalogs.size() ||
      configuredPreludes.size() != catalogs.size()) {
    return zc::none;
  }

  sortByBytes(projectedCoreCrates, [](const identity::CrateKey& crate) { return crate.encode(); });
  for (size_t index = 0; index < projectedCoreCrates.size(); ++index) {
    if (!isCoreCrate(projectedCoreCrates[index]) ||
        (index != 0 && sameCrate(projectedCoreCrates[index - 1], projectedCoreCrates[index]))) {
      return zc::none;
    }
  }

  sortByBytes(catalogs,
              [](const SelectedModuleCatalog& catalog) { return catalog.crate().encode(); });
  for (size_t index = 1; index < catalogs.size(); ++index) {
    if (sameCrate(catalogs[index - 1].crate(), catalogs[index].crate())) { return zc::none; }
  }

  sortByBytes(dependencySites,
              [](const DetachedModuleDependencySiteSet& sites) { return sites.module().encode(); });
  size_t selectedModuleCount = 0;
  for (const auto& catalog : catalogs) { selectedModuleCount += catalog.entries().size(); }
  if (dependencySites.size() != selectedModuleCount ||
      requesterAncestries.size() != selectedModuleCount) {
    return zc::none;
  }
  for (size_t index = 0; index < dependencySites.size(); ++index) {
    if (!isSelected(catalogs.asPtr(), dependencySites[index].module(),
                    dependencySites[index].source()) ||
        (index != 0 &&
         sameModule(dependencySites[index - 1].module(), dependencySites[index].module()))) {
      return zc::none;
    }
  }

  sortByBytes(requesterAncestries, [](const identity::RequesterModuleAncestry& ancestry) {
    return ancestry.requester().encode();
  });
  for (size_t index = 0; index < requesterAncestries.size(); ++index) {
    if (!isSelected(catalogs.asPtr(), requesterAncestries[index].requester()) ||
        (index != 0 && sameModule(requesterAncestries[index - 1].requester(),
                                  requesterAncestries[index].requester()))) {
      return zc::none;
    }
  }

  sortByBytes(searchRoots,
              [](const incremental_module_resolution_query::CanonicalModuleSearchRoots& roots) {
                return roots.crate().encode();
              });
  for (size_t index = 0; index < searchRoots.size(); ++index) {
    if (!sameCrate(searchRoots[index].crate(), catalogs[index].crate()) ||
        searchRoots[index].roots().size() == 0) {
      return zc::none;
    }
  }

  sortByBytes(configuredPreludes,
              [](const ConfiguredCratePrelude& prelude) { return prelude.crate.encode(); });
  for (size_t index = 0; index < configuredPreludes.size(); ++index) {
    const auto& prelude = configuredPreludes[index];
    if (!sameCrate(prelude.crate, catalogs[index].crate())) { return zc::none; }
    auto target = prelude.target.target();
    if (isCoreCrate(prelude.crate)) {
      if (target != zc::none) { return zc::none; }
    } else {
      if (target == zc::none) { return zc::none; }
      ZC_IF_SOME(value, target) {
        if (!isCoreCrate(value.crate()) || !isSelected(catalogs.asPtr(), value) ||
            value.path().size() != 2 || value.path()[0].text() != "core"_zc ||
            value.path()[1].text() != "prelude"_zc) {
          return zc::none;
        }
      }
    }
  }

  sortByBytes(catalogBuckets,
              [](const incremental_module_resolution_query::CanonicalModuleCatalogBucket& bucket) {
                return bucket.key().encode();
              });
  for (size_t index = 0; index < catalogBuckets.size(); ++index) {
    if (index != 0 && catalogBuckets[index - 1].key().encode().asPtr() ==
                          catalogBuckets[index].key().encode().asPtr()) {
      return zc::none;
    }
    ZC_IF_SOME(module, catalogBuckets[index].module()) {
      if (!isSelected(catalogs.asPtr(), module)) { return zc::none; }
    }
  }

  sortByBytes(dependencyAliases,
              [](const ConfiguredDependencyAlias& alias) { return alias.key.encode(); });
  for (size_t index = 0; index < dependencyAliases.size(); ++index) {
    if (index != 0 && dependencyAliases[index - 1].key.encode().asPtr() ==
                          dependencyAliases[index].key.encode().asPtr()) {
      return zc::none;
    }
    ZC_IF_SOME(target, dependencyAliases[index].target.target()) {
      if (!isSelected(catalogs.asPtr(), target)) { return zc::none; }
    }
  }

  zc::Vector<ModuleGraphInputLedgerEntry> nextEntries(
      catalogs.size() + dependencySites.size() + requesterAncestries.size() +
      catalogBuckets.size() + searchRoots.size() + dependencyAliases.size() +
      configuredPreludes.size());
  for (const auto& catalog : catalogs) {
    auto entry = ModuleGraphInputLedgerEntry::from(ModuleGraphInputFamily::SelectedModuleCatalog,
                                                   catalog.crate().encode());
    if (entry == zc::none) { return zc::none; }
    nextEntries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
  }
  for (const auto& sites : dependencySites) {
    auto entry = ModuleGraphInputLedgerEntry::from(ModuleGraphInputFamily::ModuleDependencySite,
                                                   sites.module().encode());
    if (entry == zc::none) { return zc::none; }
    nextEntries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
  }
  for (const auto& bucket : catalogBuckets) {
    auto entry = ModuleGraphInputLedgerEntry::from(ModuleGraphInputFamily::ModuleCatalogPathBucket,
                                                   bucket.key().encode());
    if (entry == zc::none) { return zc::none; }
    nextEntries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
  }
  for (const auto& ancestry : requesterAncestries) {
    auto entry = ModuleGraphInputLedgerEntry::from(ModuleGraphInputFamily::RequesterModuleAncestry,
                                                   ancestry.requester().encode());
    if (entry == zc::none) { return zc::none; }
    nextEntries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
  }
  for (const auto& roots : searchRoots) {
    auto entry = ModuleGraphInputLedgerEntry::from(ModuleGraphInputFamily::ModuleSearchRoots,
                                                   roots.crate().encode());
    if (entry == zc::none) { return zc::none; }
    nextEntries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
  }
  for (const auto& alias : dependencyAliases) {
    auto entry = ModuleGraphInputLedgerEntry::from(ModuleGraphInputFamily::DependencyAliasRoot,
                                                   alias.key.encode());
    if (entry == zc::none) { return zc::none; }
    nextEntries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
  }
  for (const auto& prelude : configuredPreludes) {
    auto entry = ModuleGraphInputLedgerEntry::from(ModuleGraphInputFamily::ConfiguredPrelude,
                                                   prelude.crate.encode());
    if (entry == zc::none) { return zc::none; }
    nextEntries.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
  }
  auto nextLedger = VerifiedModuleGraphInputLedger::from(zc::mv(nextEntries));
  if (nextLedger == zc::none) { return zc::none; }

  auto payload = VerifiedModuleGraphInputPayload::from(
      zc::mv(contextRoots), zc::mv(projectedCoreCrates), zc::mv(catalogs), zc::mv(dependencySites),
      zc::mv(requesterAncestries), zc::mv(catalogBuckets), zc::mv(searchRoots),
      zc::mv(dependencyAliases), zc::mv(configuredPreludes));
  if (payload == zc::none ||
      !VerifiedModuleGraphInputVerifier::verify(authority, ZC_ASSERT_NONNULL(payload))) {
    return zc::none;
  }
  auto payloadBytes = ZC_ASSERT_NONNULL(payload).encodeCanonical();
  auto payloadDigest =
      computeCanonicalInputPayloadDigest(kModuleStructureTransactionDomain, payloadBytes.asPtr());
  if (payloadDigest == zc::none) { return zc::none; }
  VerifiedModuleGraphInputTransaction candidate(zc::heap<Impl>(
      expectedPreviousRevision, zc::mv(ZC_ASSERT_NONNULL(payload)), priorLedger.clone(),
      zc::mv(ZC_ASSERT_NONNULL(nextLedger)), zc::mv(ZC_ASSERT_NONNULL(payloadDigest))));
  if (!ModuleGraphInputTransactionVerifier::verify(authority, candidate)) { return zc::none; }
  return zc::mv(candidate);
}

const incremental_binding_query::CompilationRootSetQueryKey&
VerifiedModuleGraphInputTransaction::contextRoots() const noexcept {
  return impl->payload.contextRoots();
}

const VerifiedModuleGraphInputPayload& VerifiedModuleGraphInputTransaction::payload()
    const noexcept {
  return impl->payload;
}

const VerifiedModuleGraphInputLedger& VerifiedModuleGraphInputTransaction::priorLedger()
    const noexcept {
  return impl->priorLedger;
}

const VerifiedModuleGraphInputLedger& VerifiedModuleGraphInputTransaction::nextLedger()
    const noexcept {
  return impl->nextLedger;
}

query::InputCommitResult VerifiedModuleGraphInputTransaction::commit(
    query::QueryDatabase& database) {
  if (impl.get() == nullptr || impl->committed) {
    return query::InputCommitResult::rejected(query::InputTransactionFailure::TransactionClosed);
  }
  auto pending = database.beginInputTransaction(impl->expectedPreviousRevision);
  if (!pending.isOpened()) { return query::InputCommitResult::rejected(pending.failure()); }
  auto transaction = zc::mv(pending).takeTransaction();
  for (const auto& prior : impl->priorLedger.entries()) {
    if (!ledgerContains(impl->nextLedger.entries(), prior) &&
        !eraseLedgerEntry(transaction, prior)) {
      transaction.abandon();
      return query::InputCommitResult::rejected(
          query::InputTransactionFailure::MissingInputForErase);
    }
  }
  for (const auto& catalog : impl->payload.selectedModuleCatalogs()) {
    auto mutation = transaction.set<SelectedModuleCatalogInput>(catalog.crate(), catalog);
    if (!mutation.isApplied()) {
      transaction.abandon();
      return query::InputCommitResult::rejected(mutation.failure());
    }
  }
  for (const auto& sites : impl->payload.dependencySiteSets()) {
    auto mutation = transaction.set<ModuleDependencySiteInput>(sites.module(), sites);
    if (!mutation.isApplied()) {
      transaction.abandon();
      return query::InputCommitResult::rejected(mutation.failure());
    }
  }
  for (const auto& ancestry : impl->payload.requesterAncestries()) {
    auto mutation =
        transaction.set<incremental_module_resolution_query::RequesterModuleAncestryInput>(
            ancestry.requester(), ancestry);
    if (!mutation.isApplied()) {
      transaction.abandon();
      return query::InputCommitResult::rejected(mutation.failure());
    }
  }
  for (const auto& bucket : impl->payload.catalogBuckets()) {
    auto mutation =
        transaction.set<incremental_module_resolution_query::ModuleCatalogPathBucketInput>(
            bucket.key(), bucket);
    if (!mutation.isApplied()) {
      transaction.abandon();
      return query::InputCommitResult::rejected(mutation.failure());
    }
  }
  for (const auto& roots : impl->payload.searchRoots()) {
    auto mutation = transaction.set<incremental_module_resolution_query::ModuleSearchRootsInput>(
        roots.crate(), roots);
    if (!mutation.isApplied()) {
      transaction.abandon();
      return query::InputCommitResult::rejected(mutation.failure());
    }
  }
  for (const auto& alias : impl->payload.dependencyAliases()) {
    auto mutation = transaction.set<incremental_module_resolution_query::DependencyAliasRootInput>(
        alias.key, alias.target);
    if (!mutation.isApplied()) {
      transaction.abandon();
      return query::InputCommitResult::rejected(mutation.failure());
    }
  }
  for (const auto& prelude : impl->payload.configuredPreludes()) {
    auto mutation = transaction.set<incremental_module_resolution_query::ConfiguredPreludeInput>(
        prelude.crate, prelude.target);
    if (!mutation.isApplied()) {
      transaction.abandon();
      return query::InputCommitResult::rejected(mutation.failure());
    }
  }
  auto witnessMutation = transaction.set<ModuleStructureTransactionWitnessInput>(
      impl->payload.contextRoots(), impl->payloadDigest);
  if (!witnessMutation.isApplied()) {
    transaction.abandon();
    return query::InputCommitResult::rejected(witnessMutation.failure());
  }
  auto result = transaction.commit();
  if (!result.isCommitted()) { return result; }
  impl->committed = true;
  return result;
}

}  // namespace zomlang::compiler::workspace::module_graph_query
