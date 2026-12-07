// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/query/query-database.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"
#include "compiler/workspace/query/module-graph/module-dependency-provenance-query.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input-internal.h"
#include "query-descriptor-inventory.generated.h"
#include "zc/core/debug.h"
#include "zc/core/encoding.h"
#include "zc/core/map.h"

namespace zomlang::compiler::workspace::module_graph_query {

using detail::decodeCrate;
using detail::decodeModule;
using detail::decodeSource;
using detail::isCoreCrate;
using detail::sameCrate;
using detail::sameModule;
using detail::sameSource;

namespace {

identity::ModuleResolutionPolicyKey moduleResolutionPolicy() {
  auto result = identity::ModuleResolutionPolicyKey::from(
      identity::UnicodeNormalizationPolicy::Nfc, identity::CaseComparisonPolicy::CaseSensitive,
      identity::SymlinkHandlingPolicy::ResolveThenConfine,
      identity::ModuleContainmentPolicy::DeclaredRootsOnly,
      identity::LocalModuleLookupPolicy::RequesterAncestryAndCrateRoot,
      identity::DependencyAliasLookupPolicy::ExactFirstSegment,
      identity::PreludeLookupPolicy::ConfiguredCratePrelude,
      identity::ModuleCandidateSelectionPolicy::AllDistinctMatchesNoPrecedence);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::ModuleDependencyKind dependencyKind(DetachedModuleDependencySiteKind kind) {
  switch (kind) {
    case DetachedModuleDependencySiteKind::Import:
      return identity::ModuleDependencyKind::Import;
    case DetachedModuleDependencySiteKind::ForeignReexport:
      return identity::ModuleDependencyKind::ForeignReexport;
    case DetachedModuleDependencySiteKind::ModuleAlias:
      return identity::ModuleDependencyKind::ModuleAlias;
  }
  ZC_UNREACHABLE;
}

zc::Vector<identity::ModulePathSegment> clonePath(
    zc::ArrayPtr<const identity::ModulePathSegment> path) {
  zc::Vector<identity::ModulePathSegment> result(path.size());
  for (const auto& segment : path) { result.add(segment.clone()); }
  return result;
}

zc::Maybe<identity::ModuleResolutionKey> sourceRequest(query::QueryContext& context,
                                                       const identity::ModuleKey& requester,
                                                       const DetachedModuleDependencySite& site) {
  zc::Maybe<identity::DependencyAlias> dependencyAlias;
  auto alias = identity::DependencyAlias::fromCanonical(site.normalizedPath().front().text());
  ZC_IF_SOME(aliasValue, alias) {
    auto inputKey = incremental_module_resolution_query::DependencyAliasRootQueryKey::from(
        requester.crate().clone(), aliasValue.clone());
    if (inputKey == zc::none) { return zc::none; }
    auto configured = context.get<incremental_module_resolution_query::DependencyAliasRootInput>(
        ZC_ASSERT_NONNULL(inputKey));
    if (configured.isRuntimeFailure() || configured.kind() != query::QueryValueKind::Value) {
      return zc::none;
    }
    if (configured.value().target() != zc::none) { dependencyAlias = zc::mv(aliasValue); }
  }
  zc::Maybe<zc::Vector<identity::ModulePathSegment>> path(clonePath(site.normalizedPath()));
  return identity::ModuleResolutionKey::from(requester.clone(), dependencyKind(site.kind()),
                                             zc::mv(path), zc::mv(dependencyAlias),
                                             moduleResolutionPolicy());
}

zc::Maybe<ModuleDependencyRequestSetRecord> buildRequests(
    query::QueryContext& context, const identity::ModuleKey& requester,
    const DetachedModuleDependencySiteSet& sites) {
  zc::Vector<identity::ModuleResolutionKey> requests(sites.sites().size() + 1);
  for (const auto& site : sites.sites()) {
    auto request = sourceRequest(context, requester, site);
    if (request == zc::none) { return zc::none; }
    requests.add(zc::mv(ZC_ASSERT_NONNULL(request)));
  }
  auto configured =
      context.get<incremental_module_resolution_query::ConfiguredPreludeInput>(requester.crate());
  if (configured.isRuntimeFailure() || configured.kind() != query::QueryValueKind::Value) {
    return zc::none;
  }
  ZC_IF_SOME(target, configured.value().target()) {
    zc::Maybe<zc::Vector<identity::ModulePathSegment>> noPath;
    zc::Maybe<identity::DependencyAlias> noAlias;
    auto request = identity::ModuleResolutionKey::from(
        requester.clone(), identity::ModuleDependencyKind::Prelude, zc::mv(noPath), zc::mv(noAlias),
        moduleResolutionPolicy());
    if (request == zc::none || !isCoreCrate(target.crate())) { return zc::none; }
    requests.add(zc::mv(ZC_ASSERT_NONNULL(request)));
  }
  return ModuleDependencyRequestSetRecord::from(zc::mv(requests));
}

zc::Maybe<ModuleDependencyRequestSetRecord> rebuildVerifierRequests(
    query::QueryContext& context, const identity::ModuleKey& requester,
    const DetachedModuleDependencySiteSet& sites) {
  zc::Vector<identity::ModuleResolutionKey> requests(sites.sites().size() + 1);
  for (size_t index = sites.sites().size(); index != 0; --index) {
    const auto& site = sites.sites()[index - 1];
    identity::ModuleDependencyKind kind;
    switch (site.kind()) {
      case DetachedModuleDependencySiteKind::Import:
        kind = identity::ModuleDependencyKind::Import;
        break;
      case DetachedModuleDependencySiteKind::ForeignReexport:
        kind = identity::ModuleDependencyKind::ForeignReexport;
        break;
      case DetachedModuleDependencySiteKind::ModuleAlias:
        kind = identity::ModuleDependencyKind::ModuleAlias;
        break;
    }
    zc::Maybe<identity::DependencyAlias> dependencyAlias;
    auto alias = identity::DependencyAlias::fromCanonical(site.normalizedPath().front().text());
    ZC_IF_SOME(aliasValue, alias) {
      auto aliasKey = incremental_module_resolution_query::DependencyAliasRootQueryKey::from(
          requester.crate().clone(), aliasValue.clone());
      if (aliasKey == zc::none) { return zc::none; }
      auto configured = context.get<incremental_module_resolution_query::DependencyAliasRootInput>(
          ZC_ASSERT_NONNULL(aliasKey));
      if (configured.isRuntimeFailure() || configured.kind() != query::QueryValueKind::Value) {
        return zc::none;
      }
      if (configured.value().target() != zc::none) { dependencyAlias = zc::mv(aliasValue); }
    }
    zc::Vector<identity::ModulePathSegment> path(site.normalizedPath().size());
    for (const auto& segment : site.normalizedPath()) { path.add(segment.clone()); }
    zc::Maybe<zc::Vector<identity::ModulePathSegment>> normalizedPath(zc::mv(path));
    auto policy = identity::ModuleResolutionPolicyKey::from(
        identity::UnicodeNormalizationPolicy::Nfc, identity::CaseComparisonPolicy::CaseSensitive,
        identity::SymlinkHandlingPolicy::ResolveThenConfine,
        identity::ModuleContainmentPolicy::DeclaredRootsOnly,
        identity::LocalModuleLookupPolicy::RequesterAncestryAndCrateRoot,
        identity::DependencyAliasLookupPolicy::ExactFirstSegment,
        identity::PreludeLookupPolicy::ConfiguredCratePrelude,
        identity::ModuleCandidateSelectionPolicy::AllDistinctMatchesNoPrecedence);
    if (policy == zc::none) { return zc::none; }
    auto request = identity::ModuleResolutionKey::from(
        requester.clone(), kind, zc::mv(normalizedPath), zc::mv(dependencyAlias),
        zc::mv(ZC_ASSERT_NONNULL(policy)));
    if (request == zc::none) { return zc::none; }
    requests.add(zc::mv(ZC_ASSERT_NONNULL(request)));
  }
  auto configured =
      context.get<incremental_module_resolution_query::ConfiguredPreludeInput>(requester.crate());
  if (configured.isRuntimeFailure() || configured.kind() != query::QueryValueKind::Value) {
    return zc::none;
  }
  ZC_IF_SOME(target, configured.value().target()) {
    if (target.crate().unit().kind() != identity::CompilationUnitKind::Toolchain ||
        target.crate().unit().toolchain().component() != identity::ToolchainComponent::Core) {
      return zc::none;
    }
    zc::Maybe<zc::Vector<identity::ModulePathSegment>> noPath;
    zc::Maybe<identity::DependencyAlias> noAlias;
    auto policy = identity::ModuleResolutionPolicyKey::from(
        identity::UnicodeNormalizationPolicy::Nfc, identity::CaseComparisonPolicy::CaseSensitive,
        identity::SymlinkHandlingPolicy::ResolveThenConfine,
        identity::ModuleContainmentPolicy::DeclaredRootsOnly,
        identity::LocalModuleLookupPolicy::RequesterAncestryAndCrateRoot,
        identity::DependencyAliasLookupPolicy::ExactFirstSegment,
        identity::PreludeLookupPolicy::ConfiguredCratePrelude,
        identity::ModuleCandidateSelectionPolicy::AllDistinctMatchesNoPrecedence);
    if (policy == zc::none) { return zc::none; }
    auto request = identity::ModuleResolutionKey::from(
        requester.clone(), identity::ModuleDependencyKind::Prelude, zc::mv(noPath), zc::mv(noAlias),
        zc::mv(ZC_ASSERT_NONNULL(policy)));
    if (request == zc::none) { return zc::none; }
    requests.add(zc::mv(ZC_ASSERT_NONNULL(request)));
  }
  return ModuleDependencyRequestSetRecord::from(zc::mv(requests));
}

query::TypedQueryResult<ModuleDependencySetRecord> resolveDependencies(
    query::QueryContext& context, const identity::ModuleKey& requester,
    const ModuleDependencyRequestSetRecord& requests) {
  zc::Vector<identity::ModuleKey> dependencies(requests.requests().size());
  for (const auto& request : requests.requests()) {
    auto candidates =
        context.get<incremental_module_resolution_query::ResolveModuleRequest>(request);
    if (candidates.isRuntimeFailure()) {
      return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
          candidates.runtimeFailure());
    }
    if (candidates.kind() != query::QueryValueKind::Value) {
      return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
          query::QueryRuntimeFailure::ProviderRejected);
    }
    if (request.dependencyKind() == identity::ModuleDependencyKind::Prelude) {
      auto configured = context.get<incremental_module_resolution_query::ConfiguredPreludeInput>(
          requester.crate());
      if (configured.isRuntimeFailure()) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            configured.runtimeFailure());
      }
      auto target = configured.kind() == query::QueryValueKind::Value
                        ? configured.value().target()
                        : zc::Maybe<const identity::ModuleKey&>();
      if (target == zc::none || candidates.value().candidates().size() != 1) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            query::QueryRuntimeFailure::ProviderRejected);
      }
      ZC_IF_SOME(expected, target) {
        if (!sameModule(expected, candidates.value().candidates()[0])) {
          return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
              query::QueryRuntimeFailure::ProviderRejected);
        }
        dependencies.add(expected.clone());
      }
      continue;
    }
    if (candidates.value().candidates().size() == 0) {
      auto failure = ModuleDependencyFailureRecord::missing(request.clone());
      if (failure == zc::none) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            query::QueryRuntimeFailure::ProviderRejected);
      }
      return query::TypedQueryResult<ModuleDependencySetRecord>::semanticFailure(
          ZC_ASSERT_NONNULL(failure).encodeCanonical());
    }
    if (candidates.value().candidates().size() != 1) {
      zc::Vector<identity::ModuleKey> values(candidates.value().candidates().size());
      for (const auto& candidate : candidates.value().candidates()) {
        values.add(candidate.clone());
      }
      auto failure = ModuleDependencyFailureRecord::ambiguous(request.clone(), zc::mv(values));
      if (failure == zc::none) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            query::QueryRuntimeFailure::ProviderRejected);
      }
      return query::TypedQueryResult<ModuleDependencySetRecord>::semanticFailure(
          ZC_ASSERT_NONNULL(failure).encodeCanonical());
    }
    dependencies.add(candidates.value().candidates()[0].clone());
  }
  auto result = ModuleDependencySetRecord::from(zc::mv(dependencies));
  if (result == zc::none) {
    return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  return query::TypedQueryResult<ModuleDependencySetRecord>::value(
      zc::mv(ZC_ASSERT_NONNULL(result)));
}

query::TypedQueryResult<ModuleDependencySetRecord> resolveVerifierDependencies(
    query::QueryContext& context, const identity::ModuleKey& requester,
    const ModuleDependencyRequestSetRecord& requests) {
  zc::TreeMap<zc::String, identity::ModuleKey> resolved;
  size_t cursor = 0;
  while (cursor < requests.requests().size()) {
    const auto& request = requests.requests()[cursor++];
    auto candidates =
        context.get<incremental_module_resolution_query::ResolveModuleRequest>(request);
    if (candidates.isRuntimeFailure()) {
      return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
          candidates.runtimeFailure());
    }
    if (candidates.kind() != query::QueryValueKind::Value) {
      return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
          query::QueryRuntimeFailure::ProviderRejected);
    }
    if (request.dependencyKind() == identity::ModuleDependencyKind::Prelude) {
      auto configured = context.get<incremental_module_resolution_query::ConfiguredPreludeInput>(
          requester.crate());
      if (configured.isRuntimeFailure()) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            configured.runtimeFailure());
      }
      auto target = configured.kind() == query::QueryValueKind::Value
                        ? configured.value().target()
                        : zc::Maybe<const identity::ModuleKey&>();
      if (target == zc::none || candidates.value().candidates().size() != 1 ||
          ZC_ASSERT_NONNULL(target).encode().asPtr() !=
              candidates.value().candidates()[0].encode().asPtr()) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            query::QueryRuntimeFailure::ProviderRejected);
      }
      auto bytes = zc::encodeHex(ZC_ASSERT_NONNULL(target).encode().asPtr());
      if (resolved.find(bytes) == zc::none) {
        resolved.insert(zc::mv(bytes), ZC_ASSERT_NONNULL(target).clone());
      }
      continue;
    }
    if (candidates.value().candidates().size() == 0) {
      auto failure = ModuleDependencyFailureRecord::missing(request.clone());
      if (failure == zc::none) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            query::QueryRuntimeFailure::ProviderRejected);
      }
      return query::TypedQueryResult<ModuleDependencySetRecord>::semanticFailure(
          ZC_ASSERT_NONNULL(failure).encodeCanonical());
    }
    if (candidates.value().candidates().size() > 1) {
      zc::Vector<identity::ModuleKey> ambiguous(candidates.value().candidates().size());
      for (const auto& candidate : candidates.value().candidates()) {
        ambiguous.add(candidate.clone());
      }
      auto failure = ModuleDependencyFailureRecord::ambiguous(request.clone(), zc::mv(ambiguous));
      if (failure == zc::none) {
        return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
            query::QueryRuntimeFailure::ProviderRejected);
      }
      return query::TypedQueryResult<ModuleDependencySetRecord>::semanticFailure(
          ZC_ASSERT_NONNULL(failure).encodeCanonical());
    }
    const auto& selected = candidates.value().candidates()[0];
    auto bytes = zc::encodeHex(selected.encode().asPtr());
    if (resolved.find(bytes) == zc::none) { resolved.insert(zc::mv(bytes), selected.clone()); }
  }
  zc::Vector<identity::ModuleKey> dependencies(resolved.size());
  for (auto& entry : resolved) { dependencies.add(zc::mv(entry.value)); }
  auto result = ModuleDependencySetRecord::from(zc::mv(dependencies));
  if (result == zc::none) {
    return query::TypedQueryResult<ModuleDependencySetRecord>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  return query::TypedQueryResult<ModuleDependencySetRecord>::value(
      zc::mv(ZC_ASSERT_NONNULL(result)));
}

}  // namespace

zc::Array<uint8_t> SelectedModuleSource::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<SelectedModuleSource::Key> SelectedModuleSource::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeModule(bytes);
}

zc::Array<uint8_t> SelectedModuleSource::encodeValue(const Value& value) { return value.encode(); }

zc::Maybe<SelectedModuleSource::Value> SelectedModuleSource::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeSource(bytes);
}

query::TypedQueryResult<SelectedModuleSource::Value> SelectedModuleSource::provide(
    query::QueryContext& context, const Key& key) {
  auto catalog = context.get<SelectedModuleCatalogInput>(key.crate());
  if (catalog.isRuntimeFailure()) {
    return query::TypedQueryResult<Value>::runtimeFailure(catalog.runtimeFailure());
  }
  if (catalog.kind() != query::QueryValueKind::Value ||
      !sameCrate(catalog.value().crate(), key.crate())) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  for (const auto& entry : catalog.value().entries()) {
    if (sameModule(entry.module(), key)) {
      return query::TypedQueryResult<Value>::value(entry.source().clone());
    }
  }
  return query::TypedQueryResult<Value>::absence();
}

bool SelectedModuleSource::verify(query::QueryContext& context, const Key& key,
                                  const query::TypedQueryResult<Value>& result) {
  if (result.isRuntimeFailure()) { return false; }
  auto catalog = context.get<SelectedModuleCatalogInput>(key.crate());
  if (catalog.isRuntimeFailure() || catalog.kind() != query::QueryValueKind::Value ||
      !sameCrate(catalog.value().crate(), key.crate())) {
    return false;
  }
  const SelectedModuleRecord* found = nullptr;
  for (size_t offset = 0; offset < catalog.value().entries().size(); ++offset) {
    const size_t index = catalog.value().entries().size() - offset - 1;
    const auto& entry = catalog.value().entries()[index];
    if (sameModule(entry.module(), key)) {
      if (found != nullptr) { return false; }
      found = &entry;
    }
  }
  if (found == nullptr) { return result.kind() == query::QueryValueKind::Absence; }
  return result.kind() == query::QueryValueKind::Value &&
         sameSource(found->source(), result.value()) && result.value().belongsTo(key.crate());
}

zc::Array<uint8_t> ActiveModules::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<ActiveModules::Key> ActiveModules::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return decodeCrate(bytes);
}

zc::Array<uint8_t> ActiveModules::encodeValue(const Value& value) {
  return value.encodeCanonical();
}

zc::Maybe<ActiveModules::Value> ActiveModules::decodeValue(zc::ArrayPtr<const uint8_t> bytes) {
  return ActiveModuleSetRecord::decodeCanonical(bytes);
}

query::TypedQueryResult<ActiveModules::Value> ActiveModules::provide(query::QueryContext& context,
                                                                     const Key& key) {
  auto stable = incremental_binding_query::StableCrateQueryKey::fromVerified(key);
  if (stable == zc::none) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  auto sources = context.get<incremental_binding_query::ActiveSources>(ZC_ASSERT_NONNULL(stable));
  if (sources.isRuntimeFailure()) {
    return query::TypedQueryResult<Value>::runtimeFailure(sources.runtimeFailure());
  }
  auto catalog = context.get<SelectedModuleCatalogInput>(key);
  if (sources.kind() != query::QueryValueKind::Value || catalog.isRuntimeFailure() ||
      catalog.kind() != query::QueryValueKind::Value) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        catalog.isRuntimeFailure() ? catalog.runtimeFailure()
                                   : query::QueryRuntimeFailure::ProviderRejected);
  }
  zc::Vector<identity::ModuleKey> modules(catalog.value().entries().size());
  for (const auto& entry : catalog.value().entries()) {
    auto source = identity::source_query::StableSourceQueryKey::fromVerified(entry.source());
    if (source == zc::none || !sources.value().contains(ZC_ASSERT_NONNULL(source)) ||
        !sameCrate(entry.module().crate(), key)) {
      return query::TypedQueryResult<Value>::runtimeFailure(
          query::QueryRuntimeFailure::ProviderRejected);
    }
    modules.add(entry.module().clone());
  }
  auto value = ActiveModuleSetRecord::from(zc::mv(modules));
  if (value == zc::none) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  return query::TypedQueryResult<Value>::value(zc::mv(ZC_ASSERT_NONNULL(value)));
}

bool ActiveModules::verify(query::QueryContext& context, const Key& key,
                           const query::TypedQueryResult<Value>& result) {
  if (result.isRuntimeFailure() || result.kind() != query::QueryValueKind::Value) { return false; }
  auto stable = incremental_binding_query::StableCrateQueryKey::fromVerified(key);
  if (stable == zc::none) { return false; }
  auto catalog = context.get<SelectedModuleCatalogInput>(key);
  auto sources = context.get<incremental_binding_query::ActiveSources>(ZC_ASSERT_NONNULL(stable));
  if (catalog.isRuntimeFailure() || sources.isRuntimeFailure() ||
      catalog.kind() != query::QueryValueKind::Value ||
      sources.kind() != query::QueryValueKind::Value ||
      result.value().modules().size() != catalog.value().entries().size()) {
    return false;
  }
  for (const auto& entry : catalog.value().entries()) {
    auto source = identity::source_query::StableSourceQueryKey::fromVerified(entry.source());
    if (source == zc::none || !sources.value().contains(ZC_ASSERT_NONNULL(source))) {
      return false;
    }
    size_t occurrences = 0;
    for (const auto& module : result.value().modules()) {
      if (sameModule(module, entry.module())) { ++occurrences; }
    }
    if (occurrences != 1) { return false; }
  }
  return true;
}

zc::Array<uint8_t> ModuleDependencySites::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<ModuleDependencySites::Key> ModuleDependencySites::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeModule(bytes);
}

zc::Array<uint8_t> ModuleDependencySites::encodeValue(const Value& value) {
  return value.encodeCanonical();
}

zc::Maybe<ModuleDependencySites::Value> ModuleDependencySites::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return DetachedModuleDependencySiteSet::decodeCanonical(bytes);
}

query::TypedQueryResult<ModuleDependencySites::Value> ModuleDependencySites::provide(
    query::QueryContext& context, const Key& key) {
  auto selected = context.get<SelectedModuleSource>(key);
  if (selected.isRuntimeFailure()) {
    return query::TypedQueryResult<Value>::runtimeFailure(selected.runtimeFailure());
  }
  if (selected.kind() == query::QueryValueKind::Absence) {
    return query::TypedQueryResult<Value>::absence();
  }
  if (selected.kind() != query::QueryValueKind::Value) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  auto sites = context.get<ModuleDependencySiteInput>(key);
  if (sites.isRuntimeFailure()) {
    return query::TypedQueryResult<Value>::runtimeFailure(sites.runtimeFailure());
  }
  auto snapshotKey = identity::source_query::StableSourceQueryKey::fromVerified(selected.value());
  if (sites.kind() != query::QueryValueKind::Value || snapshotKey == zc::none) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  auto snapshot =
      context.get<identity::source_query::SourceSnapshotInput>(ZC_ASSERT_NONNULL(snapshotKey));
  if (snapshot.isRuntimeFailure()) {
    return query::TypedQueryResult<Value>::runtimeFailure(snapshot.runtimeFailure());
  }
  if (snapshot.kind() != query::QueryValueKind::Value || !sameModule(sites.value().module(), key) ||
      !sameSource(sites.value().source(), selected.value()) ||
      sites.value().sourceDigest() != snapshot.value().contentDigest()) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  return query::TypedQueryResult<Value>::value(sites.value().clone());
}

bool ModuleDependencySites::verify(query::QueryContext& context, const Key& key,
                                   const query::TypedQueryResult<Value>& result) {
  if (result.isRuntimeFailure()) { return false; }
  auto selected = context.get<SelectedModuleSource>(key);
  if (selected.isRuntimeFailure()) { return false; }
  if (selected.kind() == query::QueryValueKind::Absence) {
    return result.kind() == query::QueryValueKind::Absence;
  }
  if (selected.kind() != query::QueryValueKind::Value ||
      result.kind() != query::QueryValueKind::Value) {
    return false;
  }
  auto snapshotKey = identity::source_query::StableSourceQueryKey::fromVerified(selected.value());
  if (snapshotKey == zc::none) { return false; }
  auto snapshot =
      context.get<identity::source_query::SourceSnapshotInput>(ZC_ASSERT_NONNULL(snapshotKey));
  auto input = context.get<ModuleDependencySiteInput>(key);
  return !snapshot.isRuntimeFailure() && !input.isRuntimeFailure() &&
         snapshot.kind() == query::QueryValueKind::Value &&
         input.kind() == query::QueryValueKind::Value && sameModule(result.value().module(), key) &&
         sameSource(result.value().source(), selected.value()) &&
         result.value().sourceDigest() == snapshot.value().contentDigest() &&
         result.value().encodeCanonical().asPtr() == input.value().encodeCanonical().asPtr();
}

zc::Array<uint8_t> ModuleDependencyRequests::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<ModuleDependencyRequests::Key> ModuleDependencyRequests::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeModule(bytes);
}

zc::Array<uint8_t> ModuleDependencyRequests::encodeValue(const Value& value) {
  return value.encodeCanonical();
}

zc::Maybe<ModuleDependencyRequests::Value> ModuleDependencyRequests::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return ModuleDependencyRequestSetRecord::decodeCanonical(bytes);
}

query::TypedQueryResult<ModuleDependencyRequests::Value> ModuleDependencyRequests::provide(
    query::QueryContext& context, const Key& key) {
  auto sites = context.get<ModuleDependencySites>(key);
  if (sites.isRuntimeFailure()) {
    return query::TypedQueryResult<Value>::runtimeFailure(sites.runtimeFailure());
  }
  if (sites.kind() == query::QueryValueKind::Absence) {
    return query::TypedQueryResult<Value>::absence();
  }
  if (sites.kind() != query::QueryValueKind::Value) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  auto value = buildRequests(context, key, sites.value());
  if (value == zc::none) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  return query::TypedQueryResult<Value>::value(zc::mv(ZC_ASSERT_NONNULL(value)));
}

bool ModuleDependencyRequests::verify(query::QueryContext& context, const Key& key,
                                      const query::TypedQueryResult<Value>& result) {
  if (result.isRuntimeFailure()) { return false; }
  auto sites = context.get<ModuleDependencySites>(key);
  if (sites.isRuntimeFailure()) { return false; }
  if (sites.kind() == query::QueryValueKind::Absence) {
    return result.kind() == query::QueryValueKind::Absence;
  }
  if (sites.kind() != query::QueryValueKind::Value ||
      result.kind() != query::QueryValueKind::Value) {
    return false;
  }
  auto expected = rebuildVerifierRequests(context, key, sites.value());
  return expected != zc::none && ZC_ASSERT_NONNULL(expected).encodeCanonical().asPtr() ==
                                     result.value().encodeCanonical().asPtr();
}

zc::Array<uint8_t> ModuleDependencies::encodeKey(const Key& key) { return key.encode(); }

zc::Maybe<ModuleDependencies::Key> ModuleDependencies::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return decodeModule(bytes);
}

zc::Array<uint8_t> ModuleDependencies::encodeValue(const Value& value) {
  return value.encodeCanonical();
}

zc::Maybe<ModuleDependencies::Value> ModuleDependencies::decodeValue(
    zc::ArrayPtr<const uint8_t> bytes) {
  return ModuleDependencySetRecord::decodeCanonical(bytes);
}

query::TypedQueryResult<ModuleDependencies::Value> ModuleDependencies::provide(
    query::QueryContext& context, const Key& key) {
  auto requests = context.get<ModuleDependencyRequests>(key);
  if (requests.isRuntimeFailure()) {
    return query::TypedQueryResult<Value>::runtimeFailure(requests.runtimeFailure());
  }
  if (requests.kind() == query::QueryValueKind::Absence) {
    return query::TypedQueryResult<Value>::absence();
  }
  if (requests.kind() != query::QueryValueKind::Value) {
    return query::TypedQueryResult<Value>::runtimeFailure(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  return resolveDependencies(context, key, requests.value());
}

bool ModuleDependencies::verify(query::QueryContext& context, const Key& key,
                                const query::TypedQueryResult<Value>& result) {
  if (result.isRuntimeFailure()) { return false; }
  auto requests = context.get<ModuleDependencyRequests>(key);
  if (requests.isRuntimeFailure()) { return false; }
  if (requests.kind() == query::QueryValueKind::Absence) {
    return result.kind() == query::QueryValueKind::Absence;
  }
  if (requests.kind() != query::QueryValueKind::Value) { return false; }
  auto expected = resolveVerifierDependencies(context, key, requests.value());
  if (expected.isRuntimeFailure() || expected.kind() != result.kind()) { return false; }
  switch (result.kind()) {
    case query::QueryValueKind::Value:
      return expected.value().encodeCanonical().asPtr() == result.value().encodeCanonical().asPtr();
    case query::QueryValueKind::Absence:
      return true;
    case query::QueryValueKind::SemanticFailure:
      return expected.semanticFailureBytes() == result.semanticFailureBytes() &&
             ModuleDependencyFailureRecord::decodeCanonical(result.semanticFailureBytes()) !=
                 zc::none;
  }
  return false;
}

bool registerModuleGraphQueries(query::QueryDatabase& database) {
  return database.registerDescriptor<ModuleStructureTransactionWitnessInput>().isRegistered() &&
         database.registerDescriptor<ContextualIdentityAuthorityTransactionWitnessInput>()
             .isRegistered() &&
         database.registerDescriptor<CompleteCompilationContextAuthorityInput>().isRegistered() &&
         database.registerDescriptor<SelectedModuleCatalogInput>().isRegistered() &&
         database.registerDescriptor<ModuleDependencySiteInput>().isRegistered() &&
         database.registerDescriptor<SelectedModuleSource>().isRegistered() &&
         database.registerDescriptor<ActiveModules>().isRegistered() &&
         database.registerDescriptor<ModuleDependencySites>().isRegistered() &&
         database.registerDescriptor<ModuleDependencyRequests>().isRegistered() &&
         database.registerDescriptor<ModuleDependencyProvenance>().isRegistered() &&
         database.registerDescriptor<ModuleDependencies>().isRegistered() &&
         database.registerDescriptor<MaterializeModuleGraph>().isRegistered();
}

}  // namespace zomlang::compiler::workspace::module_graph_query
