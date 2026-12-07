// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"

#include <algorithm>

#include "compiler/binder/query/binding-query-rejection.h"
#include "compiler/binder/stable/stable-binding-codec.h"
#include "compiler/binder/stable/stable-binding-facts.h"
#include "compiler/parser/query/parse-source-query.h"
#include "compiler/query/query-database.h"
#include "compiler/query/source-query-input.h"
#include "compiler/type/core-distribution.h"
#include "compiler/workspace/query/binding/incremental-package-graph-query-input.h"
#include "compiler/workspace/query/module-graph/incremental-module-resolution-query.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input.h"
#include "query-descriptor-inventory.generated.h"

namespace zomlang::compiler::workspace {
namespace {

constexpr zc::StringPtr kDependencyWitnessDomain = "zom.materialized-module-dependency-witness"_zc;
constexpr zc::StringPtr kGraphWitnessDomain = "zom.materialized-module-graph-witness"_zc;
constexpr zc::StringPtr kGraphRevisionDomain = "zom.module-dependency-graph"_zc;
constexpr zc::StringPtr kSemanticContextDomain = "zom.semantic-context"_zc;
constexpr uint64_t kMaximumModuleKeyBytes = 64 * 1024;
constexpr uint64_t kMaximumRequestBytes = 1024 * 1024;
constexpr uint64_t kMaximumRequestEdges = 1024 * 1024;
constexpr uint64_t kMaximumWitnessBytes = 128 * 1024 * 1024;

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

zc::Array<uint8_t> frame(zc::StringPtr domain, zc::ArrayPtr<const uint8_t> payload) {
  auto result = zc::heapArray<uint8_t>(domain.size() + 1 + payload.size());
  size_t cursor = 0;
  for (const auto byte : domain.asBytes()) { result[cursor++] = byte; }
  result[cursor++] = 0;
  for (const auto byte : payload) { result[cursor++] = byte; }
  return result;
}

zc::Maybe<zc::ArrayPtr<const uint8_t>> unframe(zc::StringPtr domain,
                                               zc::ArrayPtr<const uint8_t> bytes) {
  const size_t prefixSize = domain.size() + 1;
  if (bytes.size() <= prefixSize || bytes.size() > kMaximumWitnessBytes ||
      bytes.slice(0, domain.size()) != domain.asBytes() || bytes[domain.size()] != 0) {
    return zc::none;
  }
  return bytes.slice(prefixSize, bytes.size());
}

bool containsModule(zc::ArrayPtr<const identity::ModuleKey> modules,
                    const identity::ModuleKey& target) {
  for (const auto& module : modules) {
    if (module == target) { return true; }
  }
  return false;
}

zc::Maybe<identity::ModuleKey> decodeModule(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumModuleKeyBytes) { return zc::none; }
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::ModuleKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished() ||
      ZC_ASSERT_NONNULL(value).encode().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(value));
}

zc::Maybe<identity::SourceFileKey> decodeSource(zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::SourceFileKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished() ||
      ZC_ASSERT_NONNULL(value).encode().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(value));
}

zc::Maybe<identity::PackageDependencyEdgeKey> decodePackageEdge(zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::PackageDependencyEdgeKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished() ||
      ZC_ASSERT_NONNULL(value).encode().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(value));
}

zc::Maybe<identity::CrateDependencyEdgeKey> decodeCrateEdge(zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::CrateDependencyEdgeKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished() ||
      ZC_ASSERT_NONNULL(value).encode().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(value));
}

zc::Maybe<identity::ModuleResolutionKey> decodeRequest(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumRequestBytes) { return zc::none; }
  auto value = identity::ModuleResolutionKey::decodeCanonical(bytes);
  if (value == zc::none || ZC_ASSERT_NONNULL(value).encode().asPtr() != bytes) { return zc::none; }
  return zc::mv(ZC_ASSERT_NONNULL(value));
}

template <typename Value, typename Bytes>
void canonicalSort(zc::Vector<Value>& values, Bytes bytes) {
  if (values.size() < 2) { return; }
  struct Entry final {
    decltype(bytes(values[0])) orderKey;
    Value value;
  };
  zc::Vector<Entry> sorted(values.size());
  for (auto& value : values) { sorted.add(Entry{bytes(value), zc::mv(value)}); }
  // zc has no general sorting primitive.
  std::sort(sorted.begin(), sorted.end(), [](const Entry& left, const Entry& right) {
    return compareBytes(left.orderKey, right.orderKey) < 0;
  });
  for (size_t index = 0; index < values.size(); ++index) {
    values[index] = zc::mv(sorted[index].value);
  }
}

void appendUint64(zc::Vector<uint8_t>& bytes, uint64_t value) {
  for (uint32_t index = 0; index < 8; ++index) {
    const uint32_t shift = 56 - index * 8;
    bytes.add(static_cast<uint8_t>((value >> shift) & 0xffu));
  }
}

bool stableEdgesMatchGraph(
    const workspace::module_graph_query::ModuleGraphRecord& graph,
    zc::ArrayPtr<const workspace::module_graph_query::StableMaterializedDependencyWitness> edges) {
  for (const auto& edge : edges) {
    if (edge.requester() != edge.request().requester() ||
        !containsModule(graph.modules(), edge.requester()) ||
        !containsModule(graph.modules(), edge.dependency())) {
      return false;
    }
    bool projected = false;
    for (const auto& graphEdge : graph.edges()) {
      if (graphEdge.requester() == edge.requester() &&
          graphEdge.dependency() == edge.dependency()) {
        projected = true;
        break;
      }
    }
    if (!projected) { return false; }
  }
  for (const auto& graphEdge : graph.edges()) {
    bool represented = false;
    for (const auto& edge : edges) {
      if (graphEdge.requester() == edge.requester() &&
          graphEdge.dependency() == edge.dependency()) {
        represented = true;
        break;
      }
    }
    if (!represented) { return false; }
  }
  return true;
}

template <typename Entry>
bool entriesAreCanonical(zc::ArrayPtr<const Entry> entries,
                         identity::SemanticContextBrand context) {
  for (size_t index = 0; index < entries.size(); ++index) {
    const auto keyBytes = entries[index].key().encode();
    if (!entries[index].handle().belongsTo(context) ||
        entries[index].key() != entries[index].record()) {
      return false;
    }
    if (index != 0) {
      const auto priorBytes = entries[index - 1].key().encode();
      if (compareBytes(priorBytes.asPtr(), keyBytes.asPtr()) >= 0) { return false; }
    }
    for (size_t priorIndex = 0; priorIndex < index; ++priorIndex) {
      if (entries[priorIndex].handle() == entries[index].handle()) { return false; }
    }
  }
  return true;
}

template <typename Entry, typename Key>
bool containsEntryKey(zc::ArrayPtr<const Entry> entries, const Key& key) {
  for (const auto& entry : entries) {
    if (entry.key() == key) { return true; }
  }
  return false;
}

template <typename Key>
zc::Maybe<Key> decodeInputKey(zc::ArrayPtr<const uint8_t> bytes) {
  identity::CanonicalDecoder decoder(bytes);
  auto key = Key::decodeCanonical(decoder);
  if (key == zc::none || !decoder.finished()) { return zc::none; }
  return key;
}

bool rootsMatchMaterializedEntries(
    const workspace::incremental_binding_query::CompilationRootSetQueryKey& contextRoots,
    zc::ArrayPtr<const workspace::module_graph_query::MaterializedCompilationUnitEntry> units,
    zc::ArrayPtr<const workspace::module_graph_query::MaterializedCrateEntry> crates) {
  using workspace::incremental_binding_query::CompilationRootKind;
  size_t toolchainRoots = 0;
  for (const auto& root : contextRoots.roots()) {
    size_t matches = 0;
    if (root.kind() == CompilationRootKind::UserPackage) {
      auto package =
          decodeInputKey<identity::PackageKey>(root.userPackage().canonicalPackageBytes());
      if (package == zc::none) { return false; }
      for (const auto& unit : units) {
        if (unit.key().kind() == identity::CompilationUnitKind::UserPackage &&
            unit.key().userPackage() == ZC_ASSERT_NONNULL(package)) {
          ++matches;
        }
      }
    } else {
      auto core = decodeInputKey<identity::CrateKey>(root.toolchainCore().canonicalCrateBytes());
      if (core == zc::none) { return false; }
      for (const auto& crate : crates) {
        if (crate.key() == ZC_ASSERT_NONNULL(core)) { ++matches; }
      }
      ++toolchainRoots;
    }
    if (matches != 1) { return false; }
  }
  size_t toolchainCrates = 0;
  for (const auto& crate : crates) {
    if (crate.key().unit().kind() == identity::CompilationUnitKind::Toolchain) {
      ++toolchainCrates;
    }
  }
  return toolchainRoots == toolchainCrates;
}

zc::Maybe<const workspace::module_graph_query::MaterializedModuleEntry&> moduleEntryFor(
    zc::ArrayPtr<const workspace::module_graph_query::MaterializedModuleEntry> modules,
    identity::ModuleId handle) {
  zc::Maybe<const workspace::module_graph_query::MaterializedModuleEntry&> result;
  for (const auto& module : modules) {
    if (module.handle() != handle) { continue; }
    if (result != zc::none) { return zc::none; }
    result = module;
  }
  return result;
}

zc::Maybe<identity::Sha256Digest> computeGraphRevision(
    const identity::ContextFingerprint& fingerprint,
    const workspace::module_graph_query::ModuleGraphRecord& graph,
    zc::ArrayPtr<const workspace::module_graph_query::StableMaterializedDependencyWitness> edges) {
  zc::Vector<uint8_t> preimage;
  for (const auto byte : kGraphRevisionDomain.asBytes()) { preimage.add(byte); }
  preimage.add(0);
  preimage.addAll(fingerprint.digest().bytes());
  const auto graphBytes = graph.encodeCanonical();
  appendUint64(preimage, graphBytes.size());
  preimage.addAll(graphBytes.asPtr());
  appendUint64(preimage, edges.size());
  for (size_t index = 0; index < edges.size(); ++index) {
    const auto bytes = edges[index].encodeCanonical();
    if (index != 0) {
      const auto priorBytes = edges[index - 1].encodeCanonical();
      if (compareBytes(priorBytes.asPtr(), bytes.asPtr()) >= 0) { return zc::none; }
    }
    appendUint64(preimage, bytes.size());
    preimage.addAll(bytes.asPtr());
  }
  return identity::sha256(preimage.asPtr());
}

struct ProviderAcquisition final {
  ProviderAcquisition(
      workspace::incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
      zc::Vector<identity::CompilationUnitIdentity>&& units,
      zc::Vector<identity::ToolchainSemanticContextInput>&& toolchainInputs,
      zc::Vector<identity::PackageDependencyEdgeKey>&& packageEdges,
      zc::Vector<identity::CrateKey>&& crates,
      zc::Vector<identity::CrateDependencyEdgeKey>&& crateEdges,
      zc::Vector<identity::SourceFileKey>&& sources, zc::Vector<identity::ModuleKey>&& modules,
      workspace::module_graph_query::ModuleGraphRecord&& graph,
      workspace::module_graph_query::ModuleGraphSccRecord&& scc) noexcept
      : contextRoots(zc::mv(contextRoots)),
        units(zc::mv(units)),
        toolchainInputs(zc::mv(toolchainInputs)),
        packageEdges(zc::mv(packageEdges)),
        crates(zc::mv(crates)),
        crateEdges(zc::mv(crateEdges)),
        sources(zc::mv(sources)),
        modules(zc::mv(modules)),
        graph(zc::mv(graph)),
        scc(zc::mv(scc)) {}

  workspace::incremental_binding_query::CompilationRootSetQueryKey contextRoots;
  zc::Vector<identity::CompilationUnitIdentity> units;
  zc::Vector<identity::ToolchainSemanticContextInput> toolchainInputs;
  zc::Vector<identity::PackageDependencyEdgeKey> packageEdges;
  zc::Vector<identity::CrateKey> crates;
  zc::Vector<identity::CrateDependencyEdgeKey> crateEdges;
  zc::Vector<identity::SourceFileKey> sources;
  zc::Vector<identity::ModuleKey> modules;
  workspace::module_graph_query::ModuleGraphRecord graph;
  workspace::module_graph_query::ModuleGraphSccRecord scc;
};

struct ProviderSourceContent final {
  ProviderSourceContent(identity::SourceFileKey&& source,
                        const identity::Sha256Digest& digest) noexcept
      : source(zc::mv(source)), digest(digest) {}

  zc::Array<uint8_t> encode() const {
    identity::CanonicalEncoder encoder;
    source.encode(encoder);
    encoder.encodeDigest(digest);
    return encoder.finish();
  }

  identity::SourceFileKey source;
  identity::Sha256Digest digest;
};

struct ResolvedProviderAcquisition final {
  ResolvedProviderAcquisition(
      ProviderAcquisition&& acquisition, identity::ContextFingerprint&& fingerprint,
      zc::Vector<workspace::module_graph_query::StableMaterializedDependencyWitness>&&
          requestEdges) noexcept
      : acquisition(zc::mv(acquisition)),
        fingerprint(zc::mv(fingerprint)),
        requestEdges(zc::mv(requestEdges)) {}

  ProviderAcquisition acquisition;
  identity::ContextFingerprint fingerprint;
  zc::Vector<workspace::module_graph_query::StableMaterializedDependencyWitness> requestEdges;
};

struct MaterializedProviderAcquisition final {
  MaterializedProviderAcquisition(
      ResolvedProviderAcquisition&& resolved, identity::SemanticContextBrand context,
      zc::Vector<workspace::module_graph_query::MaterializedCompilationUnitEntry>&& units,
      zc::Vector<workspace::module_graph_query::MaterializedCrateEntry>&& crates,
      zc::Vector<workspace::module_graph_query::MaterializedSourceEntry>&& sources,
      zc::Vector<workspace::module_graph_query::MaterializedModuleEntry>&& modules) noexcept
      : resolved(zc::mv(resolved)),
        context(context),
        units(zc::mv(units)),
        crates(zc::mv(crates)),
        sources(zc::mv(sources)),
        modules(zc::mv(modules)) {}

  ResolvedProviderAcquisition resolved;
  identity::SemanticContextBrand context;
  zc::Vector<workspace::module_graph_query::MaterializedCompilationUnitEntry> units;
  zc::Vector<workspace::module_graph_query::MaterializedCrateEntry> crates;
  zc::Vector<workspace::module_graph_query::MaterializedSourceEntry> sources;
  zc::Vector<workspace::module_graph_query::MaterializedModuleEntry> modules;
};

template <typename Descriptor>
query::TypedQueryResult<typename Descriptor::Value> requireValue(
    query::CapabilityQueryContext<workspace::module_graph_query::MaterializeModuleGraph>& context,
    const typename Descriptor::Key& key) {
  auto result = context.template get<Descriptor>(key);
  if (result.isRuntimeFailure()) {
    return query::TypedQueryResult<typename Descriptor::Value>::runtimeFailure(
        result.runtimeFailure());
  }
  if (result.kind() != query::QueryValueKind::Value) {
    return query::TypedQueryResult<typename Descriptor::Value>::runtimeFailure(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  return query::TypedQueryResult<typename Descriptor::Value>::value(result.value().clone());
}

template <typename Entry>
zc::Maybe<const Entry&> inputEntryFor(zc::ArrayPtr<const Entry> entries,
                                      const identity::CrateKey& crate) {
  zc::Maybe<const Entry&> result;
  for (const auto& entry : entries) {
    if (entry.key() != crate) { continue; }
    if (result != zc::none) { return zc::none; }
    result = entry;
  }
  return result;
}

using GraphContextAcquisition = zc::OneOf<ProviderAcquisition, query::QueryRuntimeFailure>;

GraphContextAcquisition acquireProviderContext(
    query::CapabilityQueryContext<workspace::module_graph_query::MaterializeModuleGraph>& context,
    const workspace::incremental_binding_query::CompilationRootSetQueryKey& key) {
  auto authority =
      requireValue<module_graph_query::CompleteCompilationContextAuthorityInput>(context, key);
  if (authority.isRuntimeFailure()) { return authority.runtimeFailure(); }
  if (authority.value().contextRoots() != key) {
    return query::QueryRuntimeFailure::InvariantViolation;
  }

  auto packageGraph = requireValue<incremental_binding_query::PackageGraphInput>(
      context, authority.value().packageRootSet());
  if (packageGraph.isRuntimeFailure()) { return packageGraph.runtimeFailure(); }
  if (packageGraph.value() != authority.value().packageGraph()) {
    return query::QueryRuntimeFailure::InvariantViolation;
  }

  zc::Vector<identity::CrateKey> crates(authority.value().completeCrates().size());
  zc::Vector<identity::CompilationUnitIdentity> units;
  for (const auto& crate : authority.value().completeCrates()) {
    crates.add(crate.clone());
    bool present = false;
    for (const auto& unit : units) {
      if (unit == crate.unit()) {
        present = true;
        break;
      }
    }
    if (!present) { units.add(crate.unit().clone()); }
  }
  canonicalSort(units, [](const identity::CompilationUnitIdentity& unit) { return unit.encode(); });

  if (authority.value().projectedCoreCrates().size() == 0) {
    return query::QueryRuntimeFailure::InvariantViolation;
  }
  const auto& projectedCore = authority.value().projectedCoreCrates()[0];
  if (projectedCore.unit().kind() != identity::CompilationUnitKind::Toolchain ||
      projectedCore.unit().toolchain().component() != identity::ToolchainComponent::Core) {
    return query::QueryRuntimeFailure::InvariantViolation;
  }
  for (const auto& crate : authority.value().projectedCoreCrates()) {
    if (crate.unit() != projectedCore.unit()) {
      return query::QueryRuntimeFailure::InvariantViolation;
    }
  }
  zc::Vector<identity::ToolchainSemanticContextInput> toolchainInputs;
  toolchainInputs.add(identity::ToolchainSemanticContextInput::from(
      projectedCore.unit().toolchain(), authority.value().corePolicyTemplateRevision()));

  for (const auto& crate : crates) {
    auto expectedOptions = inputEntryFor(authority.value().compilationOptions(), crate);
    auto expectedRoots = inputEntryFor(authority.value().moduleSearchRoots(), crate);
    if (expectedOptions == zc::none || expectedRoots == zc::none) {
      return query::QueryRuntimeFailure::InvariantViolation;
    }
    auto options = requireValue<identity::source_query::CompilationOptionsInput>(context, crate);
    auto roots =
        requireValue<incremental_module_resolution_query::ModuleSearchRootsInput>(context, crate);
    if (options.isRuntimeFailure() || roots.isRuntimeFailure()) {
      return options.isRuntimeFailure() ? options.runtimeFailure() : roots.runtimeFailure();
    }
    if (options.value() != ZC_ASSERT_NONNULL(expectedOptions).value() ||
        roots.value() != ZC_ASSERT_NONNULL(expectedRoots).value()) {
      return query::QueryRuntimeFailure::InvariantViolation;
    }
  }

  auto activeCrates = requireValue<incremental_binding_query::ActiveCrates>(context, key);
  if (activeCrates.isRuntimeFailure() || activeCrates.value().crates().size() != crates.size()) {
    return activeCrates.isRuntimeFailure() ? activeCrates.runtimeFailure()
                                           : query::QueryRuntimeFailure::InvariantViolation;
  }
  for (size_t index = 0; index < crates.size(); ++index) {
    auto active = decodeInputKey<identity::CrateKey>(
        activeCrates.value().crates()[index].canonicalCrateBytes());
    if (active == zc::none || ZC_ASSERT_NONNULL(active) != crates[index]) {
      return query::QueryRuntimeFailure::InvariantViolation;
    }
  }

  zc::Vector<identity::SourceFileKey> sources;
  zc::Vector<identity::ModuleKey> modules;
  for (const auto& crate : crates) {
    auto stableCrate = incremental_binding_query::StableCrateQueryKey::fromVerified(crate);
    if (stableCrate == zc::none) { return query::QueryRuntimeFailure::InvariantViolation; }
    auto activeSources = requireValue<incremental_binding_query::ActiveSources>(
        context, ZC_ASSERT_NONNULL(stableCrate));
    auto activeModules = requireValue<module_graph_query::ActiveModules>(context, crate);
    if (activeSources.isRuntimeFailure() || activeModules.isRuntimeFailure()) {
      return activeSources.isRuntimeFailure() ? activeSources.runtimeFailure()
                                              : activeModules.runtimeFailure();
    }
    for (const auto& sourceKey : activeSources.value().sources()) {
      auto source = decodeSource(sourceKey.canonicalSourceBytes());
      if (source == zc::none || !ZC_ASSERT_NONNULL(source).belongsTo(crate)) {
        return query::QueryRuntimeFailure::InvariantViolation;
      }
      sources.add(zc::mv(ZC_ASSERT_NONNULL(source)));
    }
    for (const auto& module : activeModules.value().modules()) {
      if (module.crate() != crate) { return query::QueryRuntimeFailure::InvariantViolation; }
      modules.add(module.clone());
    }
  }
  canonicalSort(sources, [](const identity::SourceFileKey& source) { return source.encode(); });
  canonicalSort(modules, [](const identity::ModuleKey& module) { return module.encode(); });

  auto graph = requireValue<module_graph_query::ModuleGraph>(context, key);
  auto scc = requireValue<module_graph_query::ModuleGraphScc>(context, key);
  if (graph.isRuntimeFailure() || scc.isRuntimeFailure() ||
      graph.value().modules().size() != modules.size()) {
    return graph.isRuntimeFailure()
               ? graph.runtimeFailure()
               : (scc.isRuntimeFailure() ? scc.runtimeFailure()
                                         : query::QueryRuntimeFailure::InvariantViolation);
  }
  for (size_t index = 0; index < modules.size(); ++index) {
    if (graph.value().modules()[index] != modules[index]) {
      return query::QueryRuntimeFailure::InvariantViolation;
    }
  }
  zc::Vector<module_graph_query::ModuleGraphSccComponent> components(
      scc.value().components().size());
  for (const auto& component : scc.value().components()) { components.add(component.clone()); }
  auto verifiedScc =
      module_graph_query::ModuleGraphSccRecord::fromVerified(graph.value(), zc::mv(components));
  if (verifiedScc == zc::none || ZC_ASSERT_NONNULL(verifiedScc) != scc.value() ||
      scc.value().hasCycle(graph.value())) {
    return query::QueryRuntimeFailure::InvariantViolation;
  }

  zc::Vector<identity::PackageDependencyEdgeKey> packageEdges;
  for (const auto& stable : packageGraph.value().selectedPackageEdges()) {
    auto edge = decodePackageEdge(stable.canonicalEdgeBytes());
    if (edge == zc::none) { return query::QueryRuntimeFailure::InvariantViolation; }
    packageEdges.add(zc::mv(ZC_ASSERT_NONNULL(edge)));
  }
  zc::Vector<identity::CrateDependencyEdgeKey> crateEdges;
  for (const auto& stable : packageGraph.value().crateEdges()) {
    auto edge = decodeCrateEdge(stable.canonicalEdgeBytes());
    if (edge == zc::none) { return query::QueryRuntimeFailure::InvariantViolation; }
    crateEdges.add(zc::mv(ZC_ASSERT_NONNULL(edge)));
  }
  return ProviderAcquisition(key.clone(), zc::mv(units), zc::mv(toolchainInputs),
                             zc::mv(packageEdges), zc::mv(crates), zc::mv(crateEdges),
                             zc::mv(sources), zc::mv(modules), graph.value().clone(),
                             scc.value().clone());
}

template <typename Value>
bool appendFingerprintSequence(zc::Vector<uint8_t>& bytes, zc::ArrayPtr<const Value> values) {
  zc::Vector<zc::Array<uint8_t>> encoded(values.size());
  for (const auto& value : values) { encoded.add(value.encode()); }
  canonicalSort(encoded, [](const zc::Array<uint8_t>& value) { return value.asPtr(); });
  for (size_t index = 1; index < encoded.size(); ++index) {
    if (encoded[index - 1].asPtr() == encoded[index].asPtr()) { return false; }
  }
  appendUint64(bytes, encoded.size());
  for (const auto& value : encoded) { bytes.addAll(value.asPtr()); }
  return true;
}

zc::Maybe<identity::ContextFingerprint> computeProviderFingerprint(
    const ProviderAcquisition& acquisition,
    zc::ArrayPtr<const ProviderSourceContent> sourceContents) {
  for (const auto& unit : acquisition.units) {
    if (unit.kind() != identity::CompilationUnitKind::Toolchain) { continue; }
    size_t matches = 0;
    for (const auto& input : acquisition.toolchainInputs) {
      if (input.toolchain().component() == unit.toolchain().component()) { ++matches; }
    }
    if (matches != 1) { return zc::none; }
  }
  for (const auto& input : acquisition.toolchainInputs) {
    size_t matches = 0;
    for (const auto& unit : acquisition.units) {
      if (unit.kind() == identity::CompilationUnitKind::Toolchain &&
          unit.toolchain().component() == input.toolchain().component()) {
        ++matches;
      }
    }
    if (matches != 1) { return zc::none; }
  }
  zc::Vector<uint8_t> bytes;
  bytes.addAll(kSemanticContextDomain.asBytes());
  bytes.add(0);
  if (!appendFingerprintSequence(bytes, acquisition.units.asPtr()) ||
      !appendFingerprintSequence(bytes, acquisition.toolchainInputs.asPtr()) ||
      !appendFingerprintSequence(bytes, acquisition.packageEdges.asPtr()) ||
      !appendFingerprintSequence(bytes, acquisition.crates.asPtr()) ||
      !appendFingerprintSequence(bytes, acquisition.crateEdges.asPtr()) ||
      !appendFingerprintSequence(bytes, sourceContents) ||
      !appendFingerprintSequence(bytes, acquisition.modules.asPtr())) {
    return zc::none;
  }
  auto digest = identity::sha256(bytes.asPtr());
  if (digest == zc::none) { return zc::none; }
  return identity::ContextFingerprint::fromCanonicalDigest(ZC_ASSERT_NONNULL(digest));
}

using MaterializerProviderResult =
    query::CapabilityProviderResult<workspace::module_graph_query::MaterializeModuleGraph>;
using ProviderModuleAcquisitionResult =
    zc::OneOf<ResolvedProviderAcquisition, MaterializerProviderResult>;

zc::Maybe<const ProviderSourceContent&> sourceContentFor(
    zc::ArrayPtr<const ProviderSourceContent> contents, const identity::SourceFileKey& source) {
  zc::Maybe<const ProviderSourceContent&> result;
  for (const auto& content : contents) {
    if (content.source != source) { continue; }
    if (result != zc::none) { return zc::none; }
    result = content;
  }
  return result;
}

ProviderModuleAcquisitionResult acquireProviderModules(
    query::CapabilityQueryContext<workspace::module_graph_query::MaterializeModuleGraph>& context,
    ProviderAcquisition&& acquisition) {
  zc::Vector<identity::SourceFileKey> moduleSources(acquisition.modules.size());
  zc::Vector<module_graph_query::ModuleDependencyRequestSetRecord> requestSets(
      acquisition.modules.size());
  zc::Vector<module_graph_query::StableMaterializedDependencyWitness> requestEdges;

  for (const auto& module : acquisition.modules) {
    auto selected = requireValue<module_graph_query::SelectedModuleSource>(context, module);
    if (selected.isRuntimeFailure()) {
      return MaterializerProviderResult::runtimeRejected(selected.runtimeFailure());
    }
    auto sites = requireValue<module_graph_query::ModuleDependencySites>(context, module);
    if (sites.isRuntimeFailure()) {
      return MaterializerProviderResult::runtimeRejected(sites.runtimeFailure());
    }
    auto requests = requireValue<module_graph_query::ModuleDependencyRequests>(context, module);
    if (requests.isRuntimeFailure()) {
      return MaterializerProviderResult::runtimeRejected(requests.runtimeFailure());
    }
    if (!selected.value().belongsTo(module.crate()) || sites.value().module() != module ||
        sites.value().source() != selected.value()) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }

    zc::Maybe<identity::ModuleKey> preludeTarget;
    for (const auto& request : requests.value().requests()) {
      if (request.requester() != module) {
        return MaterializerProviderResult::runtimeRejected(
            query::QueryRuntimeFailure::InvariantViolation);
      }
      auto resolution =
          requireValue<incremental_module_resolution_query::ResolveModuleRequest>(context, request);
      if (resolution.isRuntimeFailure()) {
        return MaterializerProviderResult::runtimeRejected(resolution.runtimeFailure());
      }
      if (resolution.value().candidates().size() != 1 ||
          !containsModule(acquisition.modules.asPtr(), resolution.value().candidates()[0])) {
        return MaterializerProviderResult::runtimeRejected(
            query::QueryRuntimeFailure::InvariantViolation);
      }
      const auto& dependency = resolution.value().candidates()[0];
      auto edge = module_graph_query::StableMaterializedDependencyWitness::from(
          module.clone(), request.clone(), dependency.clone());
      if (edge == zc::none) {
        return MaterializerProviderResult::runtimeRejected(
            query::QueryRuntimeFailure::InvariantViolation);
      }
      requestEdges.add(zc::mv(ZC_ASSERT_NONNULL(edge)));
      if (request.dependencyKind() == identity::ModuleDependencyKind::Prelude) {
        if (preludeTarget != zc::none) {
          return MaterializerProviderResult::runtimeRejected(
              query::QueryRuntimeFailure::InvariantViolation);
        }
        preludeTarget = dependency.clone();
      }
    }

    ZC_IF_SOME(expectedPrelude, preludeTarget) {
      auto configured = requireValue<incremental_module_resolution_query::ConfiguredPreludeInput>(
          context, module.crate());
      if (configured.isRuntimeFailure()) {
        return MaterializerProviderResult::runtimeRejected(configured.runtimeFailure());
      }
      auto actualPrelude = configured.value().target();
      if (actualPrelude == zc::none || ZC_ASSERT_NONNULL(actualPrelude) != expectedPrelude) {
        return MaterializerProviderResult::runtimeRejected(
            query::QueryRuntimeFailure::InvariantViolation);
      }
    }
    moduleSources.add(selected.value().clone());
    requestSets.add(requests.value().clone());
  }

  zc::Vector<identity::SourceFileKey> selectedSources(moduleSources.size());
  for (const auto& source : moduleSources) { selectedSources.add(source.clone()); }
  canonicalSort(selectedSources,
                [](const identity::SourceFileKey& source) { return source.encode(); });
  zc::Vector<identity::SourceFileKey> uniqueSources(selectedSources.size());
  for (const auto& source : selectedSources) {
    if (uniqueSources.size() == 0 || uniqueSources.back() != source) {
      uniqueSources.add(source.clone());
    }
  }
  if (uniqueSources.size() != acquisition.sources.size()) {
    return MaterializerProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  for (size_t index = 0; index < uniqueSources.size(); ++index) {
    if (uniqueSources[index] != acquisition.sources[index]) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
  }

  zc::Vector<ProviderSourceContent> sourceContents(uniqueSources.size());
  for (const auto& source : uniqueSources) {
    auto sourceKey = identity::source_query::StableSourceQueryKey::fromVerified(source);
    if (sourceKey == zc::none) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    auto parse = context.getCapability<parser::ParseSourceQuery>(ZC_ASSERT_NONNULL(sourceKey));
    if (parse.isRuntimeRejected()) {
      return MaterializerProviderResult::runtimeRejected(parse.runtimeFailure());
    }
    if (parse.isSourceRejected()) {
      return binder::forwardBindingSourceRejection<MaterializerProviderResult>(parse);
    }
    if (!parse.isPublished() || parse.lease().capability().canonicalSourceKey() !=
                                    ZC_ASSERT_NONNULL(sourceKey).canonicalSourceBytes()) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    sourceContents.add(
        ProviderSourceContent(source.clone(), parse.lease().capability().contentDigest()));
  }

  for (size_t index = 0; index < acquisition.modules.size(); ++index) {
    const auto& module = acquisition.modules[index];
    auto provenance = context.getCapability<module_graph_query::ModuleDependencyProvenance>(module);
    if (provenance.isRuntimeRejected()) {
      return MaterializerProviderResult::runtimeRejected(provenance.runtimeFailure());
    }
    if (provenance.isKeyRejected()) {
      return binder::forwardBindingKeyRejection<MaterializerProviderResult>(provenance);
    }
    if (provenance.isSourceRejected()) {
      return binder::forwardBindingSourceRejection<MaterializerProviderResult>(provenance);
    }
    if (!provenance.isPublished()) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    const auto& candidate = provenance.lease().capability();
    auto content = sourceContentFor(sourceContents.asPtr(), moduleSources[index]);
    if (content == zc::none || candidate.module() != module ||
        candidate.source() != moduleSources[index] ||
        candidate.sourceDigest() != ZC_ASSERT_NONNULL(content).digest ||
        candidate.entries().size() != requestSets[index].requests().size()) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    for (size_t requestIndex = 0; requestIndex < candidate.entries().size(); ++requestIndex) {
      if (candidate.entries()[requestIndex].request() !=
          requestSets[index].requests()[requestIndex]) {
        return MaterializerProviderResult::runtimeRejected(
            query::QueryRuntimeFailure::InvariantViolation);
      }
    }
  }

  auto fingerprint = computeProviderFingerprint(acquisition, sourceContents.asPtr());
  if (fingerprint == zc::none) {
    return MaterializerProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  return ResolvedProviderAcquisition(zc::mv(acquisition), zc::mv(ZC_ASSERT_NONNULL(fingerprint)),
                                     zc::mv(requestEdges));
}

using MaterializedProviderAcquisitionResult =
    zc::OneOf<MaterializedProviderAcquisition, MaterializerProviderResult>;

template <typename GlobalKey, typename MembershipDescriptor, typename Lookup>
query::TypedQueryResult<workspace::module_graph_query::MaterializedIdentityEntry<
    GlobalKey, GlobalKey, typename query::ActiveMaterialization<GlobalKey>::Handle>>
materializeProviderIdentity(
    query::CapabilityQueryContext<workspace::module_graph_query::MaterializeModuleGraph>& context,
    const workspace::module_graph_query::ModuleGraphIdentityMaterializationResources& resources,
    const workspace::incremental_binding_query::CompilationRootSetQueryKey& contextRoots,
    const GlobalKey& key, const typename MembershipDescriptor::Record& expectedAuthority,
    Lookup lookup) {
  using MembershipKey = typename MembershipDescriptor::Key;
  using Handle = typename query::ActiveMaterialization<GlobalKey>::Handle;
  using Entry =
      workspace::module_graph_query::MaterializedIdentityEntry<GlobalKey, GlobalKey, Handle>;
  auto membershipKey = MembershipKey::from(contextRoots.clone(), key.clone());
  auto handle = context.template materializeActive<GlobalKey, MembershipDescriptor>(
      membershipKey, expectedAuthority);
  if (handle.isRuntimeFailure()) {
    return query::TypedQueryResult<Entry>::runtimeFailure(handle.runtimeFailure());
  }
  if (handle.kind() != query::QueryValueKind::Value ||
      !handle.value().belongsTo(resources.semanticContext())) {
    return query::TypedQueryResult<Entry>::runtimeFailure(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto reverse = lookup(handle.value());
  if (reverse == zc::none || ZC_ASSERT_NONNULL(reverse).handle() != handle.value() ||
      ZC_ASSERT_NONNULL(reverse).key() != key || ZC_ASSERT_NONNULL(reverse).record() != key) {
    return query::TypedQueryResult<Entry>::runtimeFailure(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  return query::TypedQueryResult<Entry>::value(
      Entry::fromVerified(ZC_ASSERT_NONNULL(reverse).key().clone(),
                          ZC_ASSERT_NONNULL(reverse).record().clone(), handle.value()));
}

MaterializedProviderAcquisitionResult materializeProviderIdentities(
    query::CapabilityQueryContext<workspace::module_graph_query::MaterializeModuleGraph>& context,
    ResolvedProviderAcquisition&& resolved) {
  using Resource = module_graph_query::ModuleGraphIdentityMaterializationResources;
  auto resources = context.template semanticContextResources<Resource>();
  if (resources == zc::none) {
    return MaterializerProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  const auto& resource = ZC_ASSERT_NONNULL(resources);
  zc::Vector<module_graph_query::MaterializedCompilationUnitEntry> units(
      resolved.acquisition.units.size());
  zc::Vector<module_graph_query::MaterializedCrateEntry> crates(resolved.acquisition.crates.size());
  zc::Vector<module_graph_query::MaterializedSourceEntry> sources(
      resolved.acquisition.sources.size());
  zc::Vector<module_graph_query::MaterializedModuleEntry> modules(
      resolved.acquisition.modules.size());

  for (const auto& unit : resolved.acquisition.units) {
    zc::Vector<identity::CrateKey> activeCrates;
    for (const auto& crate : resolved.acquisition.crates) {
      if (crate.unit() == unit) { activeCrates.add(crate.clone()); }
    }
    auto authority = incremental_binding_query::ActiveCompilationUnitMembership::from(
        unit.clone(), zc::mv(activeCrates));
    if (authority == zc::none) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    auto entry = materializeProviderIdentity<
        identity::CompilationUnitIdentity,
        incremental_binding_query::ActiveCompilationUnitMembershipQuery>(
        context, resource, resolved.acquisition.contextRoots, unit, ZC_ASSERT_NONNULL(authority),
        [&](identity::CompilationUnitId handle) { return resource.compilationUnit(handle); });
    if (entry.isRuntimeFailure()) {
      return MaterializerProviderResult::runtimeRejected(entry.runtimeFailure());
    }
    units.add(entry.value().clone());
  }

  for (const auto& crate : resolved.acquisition.crates) {
    auto entry = materializeProviderIdentity<identity::CrateKey,
                                             incremental_binding_query::ActiveCrateMembershipQuery>(
        context, resource, resolved.acquisition.contextRoots, crate, crate,
        [&](identity::CrateId handle) { return resource.crate(handle); });
    if (entry.isRuntimeFailure()) {
      return MaterializerProviderResult::runtimeRejected(entry.runtimeFailure());
    }
    crates.add(entry.value().clone());
  }

  for (const auto& source : resolved.acquisition.sources) {
    auto entry =
        materializeProviderIdentity<identity::SourceFileKey,
                                    incremental_binding_query::ActiveSourceMembershipQuery>(
            context, resource, resolved.acquisition.contextRoots, source, source,
            [&](identity::SourceFileId handle) { return resource.sourceFile(handle); });
    if (entry.isRuntimeFailure()) {
      return MaterializerProviderResult::runtimeRejected(entry.runtimeFailure());
    }
    sources.add(entry.value().clone());
  }

  for (const auto& module : resolved.acquisition.modules) {
    auto entry =
        materializeProviderIdentity<identity::ModuleKey,
                                    incremental_binding_query::ActiveModuleMembershipQuery>(
            context, resource, resolved.acquisition.contextRoots, module, module,
            [&](identity::ModuleId handle) { return resource.module(handle); });
    if (entry.isRuntimeFailure()) {
      return MaterializerProviderResult::runtimeRejected(entry.runtimeFailure());
    }
    modules.add(entry.value().clone());
  }

  return MaterializedProviderAcquisition(zc::mv(resolved), resource.semanticContext(),
                                         zc::mv(units), zc::mv(crates), zc::mv(sources),
                                         zc::mv(modules));
}

zc::Maybe<identity::ModuleId> materializedModuleHandle(
    zc::ArrayPtr<const workspace::module_graph_query::MaterializedModuleEntry> modules,
    const identity::ModuleKey& key) {
  zc::Maybe<identity::ModuleId> result;
  for (const auto& module : modules) {
    if (module.key() != key) { continue; }
    if (result != zc::none) { return zc::none; }
    result = module.handle();
  }
  return result;
}

MaterializerProviderResult publishProviderCandidate(
    query::CapabilityQueryContext<workspace::module_graph_query::MaterializeModuleGraph>& context,
    MaterializedProviderAcquisition&& materialized) {
  using namespace workspace::module_graph_query;
  auto witness = MaterializedModuleGraphWitness::from(
      zc::mv(materialized.resolved.acquisition.contextRoots),
      zc::mv(materialized.resolved.fingerprint), zc::mv(materialized.resolved.acquisition.graph),
      zc::mv(materialized.resolved.acquisition.scc), zc::mv(materialized.resolved.requestEdges));
  if (witness == zc::none) {
    return MaterializerProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  const auto edges = ZC_ASSERT_NONNULL(witness).requestEdges();
  zc::Vector<MaterializedModuleDependencyEdge> handleEdges(edges.size());
  for (const auto& edge : edges) {
    auto requester = materializedModuleHandle(materialized.modules.asPtr(), edge.requester());
    auto dependency = materializedModuleHandle(materialized.modules.asPtr(), edge.dependency());
    if (requester == zc::none || dependency == zc::none) {
      return MaterializerProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    handleEdges.add(MaterializedModuleDependencyEdge(
        ZC_ASSERT_NONNULL(requester), edge.request().clone(), ZC_ASSERT_NONNULL(dependency)));
  }
  auto candidate = MaterializedModuleGraph::from(
      materialized.context, context.snapshotRevision(), zc::mv(ZC_ASSERT_NONNULL(witness)),
      zc::mv(materialized.units), zc::mv(materialized.crates), zc::mv(materialized.sources),
      zc::mv(materialized.modules), zc::mv(handleEdges));
  if (candidate == zc::none) {
    return MaterializerProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto owned = zc::heap<MaterializedModuleGraph>(zc::mv(ZC_ASSERT_NONNULL(candidate)));
  return MaterializerProviderResult::candidate(zc::mv(owned));
}

zc::Maybe<MaterializerProviderResult> acquireGraphRejection(
    query::CapabilityQueryContext<workspace::module_graph_query::MaterializeModuleGraph>& context,
    const workspace::incremental_binding_query::CompilationRootSetQueryKey& key) {
  auto acquisition = acquireProviderContext(context, key);
  if (acquisition.is<query::QueryRuntimeFailure>()) { return zc::none; }
  auto resolved = acquireProviderModules(context, zc::mv(acquisition).get<ProviderAcquisition>());
  if (!resolved.is<MaterializerProviderResult>()) { return zc::none; }
  return zc::mv(resolved).get<MaterializerProviderResult>();
}

template <typename Handle>
query::TypedQueryResult<Handle> mapIdentityInternResult(
    identity::IdentityInternResult<Handle>&& result) {
  if (result.template is<Handle>()) {
    return query::TypedQueryResult<Handle>::value(result.template get<Handle>());
  }
  switch (result.template get<identity::IdentityInternerFailure>()) {
    case identity::IdentityInternerFailure::AllocationFailure:
    case identity::IdentityInternerFailure::SlotOverflow:
      return query::TypedQueryResult<Handle>::runtimeFailure(
          query::QueryRuntimeFailure::AllocationFailure);
    case identity::IdentityInternerFailure::ForeignBrand:
    case identity::IdentityInternerFailure::MalformedRecord:
    case identity::IdentityInternerFailure::CanonicalCollision:
      return query::TypedQueryResult<Handle>::runtimeFailure(
          query::QueryRuntimeFailure::InvariantViolation);
  }
  return query::TypedQueryResult<Handle>::runtimeFailure(
      query::QueryRuntimeFailure::InvariantViolation);
}

}  // namespace
}  // namespace zomlang::compiler::workspace

namespace zomlang::compiler::workspace::module_graph_query {
struct StableMaterializedDependencyWitness::Impl final {
  Impl(identity::ModuleKey&& requester, identity::ModuleResolutionKey&& request,
       identity::ModuleKey&& dependency) noexcept
      : requester(zc::mv(requester)), request(zc::mv(request)), dependency(zc::mv(dependency)) {}

  identity::ModuleKey requester;
  identity::ModuleResolutionKey request;
  identity::ModuleKey dependency;
};

StableMaterializedDependencyWitness::StableMaterializedDependencyWitness(
    zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

StableMaterializedDependencyWitness::~StableMaterializedDependencyWitness() noexcept(false) =
    default;
StableMaterializedDependencyWitness::StableMaterializedDependencyWitness(
    StableMaterializedDependencyWitness&&) noexcept = default;
StableMaterializedDependencyWitness& StableMaterializedDependencyWitness::operator=(
    StableMaterializedDependencyWitness&&) noexcept = default;

StableMaterializedDependencyWitness StableMaterializedDependencyWitness::clone() const {
  return StableMaterializedDependencyWitness(
      zc::heap<Impl>(impl->requester.clone(), impl->request.clone(), impl->dependency.clone()));
}

const identity::ModuleKey& StableMaterializedDependencyWitness::requester() const noexcept {
  return impl->requester;
}

const identity::ModuleResolutionKey& StableMaterializedDependencyWitness::request() const noexcept {
  return impl->request;
}

const identity::ModuleKey& StableMaterializedDependencyWitness::dependency() const noexcept {
  return impl->dependency;
}

zc::Maybe<StableMaterializedDependencyWitness> StableMaterializedDependencyWitness::from(
    identity::ModuleKey&& requester, identity::ModuleResolutionKey&& request,
    identity::ModuleKey&& dependency) {
  if (requester != request.requester()) { return zc::none; }
  StableMaterializedDependencyWitness result(
      zc::heap<Impl>(zc::mv(requester), zc::mv(request), zc::mv(dependency)));
  if (result.encodeCanonical().size() > kMaximumWitnessBytes) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<StableMaterializedDependencyWitness> StableMaterializedDependencyWitness::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kDependencyWitnessDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto requesterBytes = decoder.decodeByteString(kMaximumModuleKeyBytes);
  auto requestBytes = decoder.decodeByteString(kMaximumRequestBytes);
  auto dependencyBytes = decoder.decodeByteString(kMaximumModuleKeyBytes);
  if (requesterBytes == zc::none || requestBytes == zc::none || dependencyBytes == zc::none ||
      !decoder.finished()) {
    return zc::none;
  }
  auto requester = decodeModule(ZC_ASSERT_NONNULL(requesterBytes).asPtr());
  auto request = decodeRequest(ZC_ASSERT_NONNULL(requestBytes).asPtr());
  auto dependency = decodeModule(ZC_ASSERT_NONNULL(dependencyBytes).asPtr());
  if (requester == zc::none || request == zc::none || dependency == zc::none) { return zc::none; }
  auto result = from(zc::mv(ZC_ASSERT_NONNULL(requester)), zc::mv(ZC_ASSERT_NONNULL(request)),
                     zc::mv(ZC_ASSERT_NONNULL(dependency)));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

zc::Array<uint8_t> StableMaterializedDependencyWitness::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  const auto requesterBytes = impl->requester.encode();
  const auto requestBytes = impl->request.encode();
  const auto dependencyBytes = impl->dependency.encode();
  payload.encodeByteString(requesterBytes.asPtr());
  payload.encodeByteString(requestBytes.asPtr());
  payload.encodeByteString(dependencyBytes.asPtr());
  return frame(kDependencyWitnessDomain, payload.finish().asPtr());
}

bool StableMaterializedDependencyWitness::operator==(
    const StableMaterializedDependencyWitness& other) const {
  return encodeCanonical().asPtr() == other.encodeCanonical().asPtr();
}

struct MaterializedModuleDependencyEdge::Impl final {
  Impl(identity::ModuleId requester, identity::ModuleResolutionKey&& request,
       identity::ModuleId dependency) noexcept
      : requester(requester), request(zc::mv(request)), dependency(dependency) {}

  identity::ModuleId requester;
  identity::ModuleResolutionKey request;
  identity::ModuleId dependency;
};

MaterializedModuleDependencyEdge::MaterializedModuleDependencyEdge(
    identity::ModuleId requester, identity::ModuleResolutionKey&& request,
    identity::ModuleId dependency) noexcept
    : impl(zc::heap<Impl>(requester, zc::mv(request), dependency)) {}

MaterializedModuleDependencyEdge::MaterializedModuleDependencyEdge(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

MaterializedModuleDependencyEdge::~MaterializedModuleDependencyEdge() noexcept(false) = default;
MaterializedModuleDependencyEdge::MaterializedModuleDependencyEdge(
    MaterializedModuleDependencyEdge&&) noexcept = default;
MaterializedModuleDependencyEdge& MaterializedModuleDependencyEdge::operator=(
    MaterializedModuleDependencyEdge&&) noexcept = default;

MaterializedModuleDependencyEdge MaterializedModuleDependencyEdge::clone() const {
  return MaterializedModuleDependencyEdge(
      zc::heap<Impl>(impl->requester, impl->request.clone(), impl->dependency));
}

identity::ModuleId MaterializedModuleDependencyEdge::requester() const noexcept {
  return impl->requester;
}

const identity::ModuleResolutionKey& MaterializedModuleDependencyEdge::request() const noexcept {
  return impl->request;
}

identity::ModuleId MaterializedModuleDependencyEdge::dependency() const noexcept {
  return impl->dependency;
}

struct MaterializedModuleGraphWitness::Impl final {
  Impl(incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
       identity::ContextFingerprint&& fingerprint, ModuleGraphRecord&& graph,
       ModuleGraphSccRecord&& scc, zc::Vector<StableMaterializedDependencyWitness>&& requestEdges,
       binder::ModuleGraphRevision&& graphRevision) noexcept
      : contextRoots(zc::mv(contextRoots)),
        fingerprint(zc::mv(fingerprint)),
        graph(zc::mv(graph)),
        scc(zc::mv(scc)),
        requestEdges(zc::mv(requestEdges)),
        graphRevision(zc::mv(graphRevision)) {}

  incremental_binding_query::CompilationRootSetQueryKey contextRoots;
  identity::ContextFingerprint fingerprint;
  ModuleGraphRecord graph;
  ModuleGraphSccRecord scc;
  zc::Vector<StableMaterializedDependencyWitness> requestEdges;
  binder::ModuleGraphRevision graphRevision;
};

MaterializedModuleGraphWitness::MaterializedModuleGraphWitness(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

MaterializedModuleGraphWitness::~MaterializedModuleGraphWitness() noexcept(false) = default;
MaterializedModuleGraphWitness::MaterializedModuleGraphWitness(
    MaterializedModuleGraphWitness&&) noexcept = default;
MaterializedModuleGraphWitness& MaterializedModuleGraphWitness::operator=(
    MaterializedModuleGraphWitness&&) noexcept = default;

MaterializedModuleGraphWitness MaterializedModuleGraphWitness::clone() const {
  zc::Vector<StableMaterializedDependencyWitness> requestEdges;
  for (const auto& edge : impl->requestEdges) requestEdges.add(edge.clone());
  return MaterializedModuleGraphWitness(zc::heap<Impl>(
      impl->contextRoots.clone(), impl->fingerprint.clone(), impl->graph.clone(), impl->scc.clone(),
      zc::mv(requestEdges), binder::ModuleGraphRevision(impl->graphRevision)));
}

const incremental_binding_query::CompilationRootSetQueryKey&
MaterializedModuleGraphWitness::contextRoots() const noexcept {
  return impl->contextRoots;
}

const identity::ContextFingerprint& MaterializedModuleGraphWitness::fingerprint() const noexcept {
  return impl->fingerprint;
}

const ModuleGraphRecord& MaterializedModuleGraphWitness::graph() const noexcept {
  return impl->graph;
}

const ModuleGraphSccRecord& MaterializedModuleGraphWitness::scc() const noexcept {
  return impl->scc;
}

zc::ArrayPtr<const StableMaterializedDependencyWitness>
MaterializedModuleGraphWitness::requestEdges() const noexcept {
  return impl->requestEdges.asPtr();
}

const binder::ModuleGraphRevision& MaterializedModuleGraphWitness::graphRevision() const noexcept {
  return impl->graphRevision;
}

zc::Maybe<MaterializedModuleGraphWitness> MaterializedModuleGraphWitness::from(
    incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
    identity::ContextFingerprint&& fingerprint, ModuleGraphRecord&& graph,
    ModuleGraphSccRecord&& scc, zc::Vector<StableMaterializedDependencyWitness>&& requestEdges,
    zc::Maybe<binder::ModuleGraphRevision> expectedRevision) {
  if (requestEdges.size() > kMaximumRequestEdges) { return zc::none; }
  canonicalSort(requestEdges, [](const StableMaterializedDependencyWitness& edge) {
    return edge.encodeCanonical();
  });
  for (size_t index = 1; index < requestEdges.size(); ++index) {
    if (requestEdges[index - 1] == requestEdges[index]) { return zc::none; }
  }
  zc::Vector<ModuleGraphSccComponent> components(scc.components().size());
  for (const auto& component : scc.components()) { components.add(component.clone()); }
  auto verifiedScc = ModuleGraphSccRecord::fromVerified(graph, zc::mv(components));
  if (verifiedScc == zc::none || ZC_ASSERT_NONNULL(verifiedScc) != scc || scc.hasCycle(graph) ||
      !stableEdgesMatchGraph(graph, requestEdges.asPtr())) {
    return zc::none;
  }
  auto revision = computeGraphRevision(fingerprint, graph, requestEdges.asPtr());
  if (revision == zc::none ||
      (expectedRevision != zc::none &&
       ZC_ASSERT_NONNULL(revision) != ZC_ASSERT_NONNULL(expectedRevision).digest())) {
    return zc::none;
  }
  return MaterializedModuleGraphWitness(zc::heap<Impl>(
      zc::mv(contextRoots), zc::mv(fingerprint), zc::mv(graph), zc::mv(scc), zc::mv(requestEdges),
      binder::ModuleGraphRevision::fromCanonicalDigest(ZC_ASSERT_NONNULL(revision))));
}

zc::Maybe<MaterializedModuleGraphWitness> MaterializedModuleGraphWitness::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframe(kGraphWitnessDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto rootsBytes = decoder.decodeByteString(kMaximumWitnessBytes);
  auto fingerprintDigest = decoder.decodeDigest();
  auto graphBytes = decoder.decodeByteString(kMaximumWitnessBytes);
  auto sccBytes = decoder.decodeByteString(kMaximumWitnessBytes);
  auto edgeCount = decoder.decodeSequenceSize(kMaximumRequestEdges);
  if (rootsBytes == zc::none || fingerprintDigest == zc::none || graphBytes == zc::none ||
      sccBytes == zc::none || edgeCount == zc::none) {
    return zc::none;
  }
  zc::Vector<StableMaterializedDependencyWitness> edges(
      static_cast<size_t>(ZC_ASSERT_NONNULL(edgeCount)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(edgeCount); ++index) {
    auto edgeBytes = decoder.decodeByteString(kMaximumWitnessBytes);
    if (edgeBytes == zc::none) { return zc::none; }
    auto edge =
        StableMaterializedDependencyWitness::decodeCanonical(ZC_ASSERT_NONNULL(edgeBytes).asPtr());
    if (edge == zc::none) { return zc::none; }
    edges.add(zc::mv(ZC_ASSERT_NONNULL(edge)));
  }
  auto revisionDigest = decoder.decodeDigest();
  if (revisionDigest == zc::none || !decoder.finished()) { return zc::none; }
  auto roots = incremental_binding_query::CompilationRootSetQueryKey::decodeCanonical(
      ZC_ASSERT_NONNULL(rootsBytes).asPtr());
  auto graph = ModuleGraphRecord::decodeCanonical(ZC_ASSERT_NONNULL(graphBytes).asPtr());
  auto scc = ModuleGraphSccRecord::decodeCanonical(ZC_ASSERT_NONNULL(sccBytes).asPtr());
  if (roots == zc::none || graph == zc::none || scc == zc::none) { return zc::none; }
  auto result =
      from(zc::mv(ZC_ASSERT_NONNULL(roots)),
           identity::ContextFingerprint::fromCanonicalDigest(ZC_ASSERT_NONNULL(fingerprintDigest)),
           zc::mv(ZC_ASSERT_NONNULL(graph)), zc::mv(ZC_ASSERT_NONNULL(scc)), zc::mv(edges),
           binder::ModuleGraphRevision::fromCanonicalDigest(ZC_ASSERT_NONNULL(revisionDigest)));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

zc::Array<uint8_t> MaterializedModuleGraphWitness::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  const auto rootsBytes = impl->contextRoots.encodeCanonical();
  const auto graphBytes = impl->graph.encodeCanonical();
  const auto sccBytes = impl->scc.encodeCanonical();
  payload.encodeByteString(rootsBytes.asPtr());
  payload.encodeDigest(impl->fingerprint.digest());
  payload.encodeByteString(graphBytes.asPtr());
  payload.encodeByteString(sccBytes.asPtr());
  payload.encodeSequenceSize(impl->requestEdges.size());
  for (const auto& edge : impl->requestEdges) {
    const auto edgeBytes = edge.encodeCanonical();
    payload.encodeByteString(edgeBytes.asPtr());
  }
  payload.encodeDigest(impl->graphRevision.digest());
  return frame(kGraphWitnessDomain, payload.finish().asPtr());
}

struct MaterializedModuleGraph::Impl final {
  Impl(identity::SemanticContextBrand context, query::DatabaseRevision revision,
       MaterializedModuleGraphWitness&& witness,
       zc::Vector<MaterializedCompilationUnitEntry>&& units,
       zc::Vector<MaterializedCrateEntry>&& crates, zc::Vector<MaterializedSourceEntry>&& sources,
       zc::Vector<MaterializedModuleEntry>&& modules,
       zc::Vector<MaterializedModuleDependencyEdge>&& requestEdges) noexcept
      : context(context),
        revision(revision),
        witness(zc::mv(witness)),
        units(zc::mv(units)),
        crates(zc::mv(crates)),
        sources(zc::mv(sources)),
        modules(zc::mv(modules)),
        requestEdges(zc::mv(requestEdges)) {}

  identity::SemanticContextBrand context;
  query::DatabaseRevision revision;
  MaterializedModuleGraphWitness witness;
  zc::Vector<MaterializedCompilationUnitEntry> units;
  zc::Vector<MaterializedCrateEntry> crates;
  zc::Vector<MaterializedSourceEntry> sources;
  zc::Vector<MaterializedModuleEntry> modules;
  zc::Vector<MaterializedModuleDependencyEdge> requestEdges;
};

MaterializedModuleGraph::MaterializedModuleGraph(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

MaterializedModuleGraph::~MaterializedModuleGraph() noexcept(false) = default;
MaterializedModuleGraph::MaterializedModuleGraph(MaterializedModuleGraph&&) noexcept = default;
MaterializedModuleGraph& MaterializedModuleGraph::operator=(MaterializedModuleGraph&&) noexcept =
    default;

zc::Maybe<MaterializedModuleGraph> MaterializedModuleGraph::from(
    identity::SemanticContextBrand context, query::DatabaseRevision revision,
    MaterializedModuleGraphWitness&& witness, zc::Vector<MaterializedCompilationUnitEntry>&& units,
    zc::Vector<MaterializedCrateEntry>&& crates, zc::Vector<MaterializedSourceEntry>&& sources,
    zc::Vector<MaterializedModuleEntry>&& modules,
    zc::Vector<MaterializedModuleDependencyEdge>&& requestEdges) {
  if (!context.isValid() || revision.value() == 0 ||
      !entriesAreCanonical<MaterializedCompilationUnitEntry>(units.asPtr(), context) ||
      !entriesAreCanonical<MaterializedCrateEntry>(crates.asPtr(), context) ||
      !entriesAreCanonical<MaterializedSourceEntry>(sources.asPtr(), context) ||
      !entriesAreCanonical<MaterializedModuleEntry>(modules.asPtr(), context) ||
      !rootsMatchMaterializedEntries(witness.contextRoots(), units.asPtr(), crates.asPtr()) ||
      modules.size() != witness.graph().modules().size() ||
      requestEdges.size() != witness.requestEdges().size()) {
    return zc::none;
  }
  for (size_t index = 0; index < modules.size(); ++index) {
    if (modules[index].key() != witness.graph().modules()[index] ||
        !containsEntryKey<MaterializedCrateEntry>(crates.asPtr(), modules[index].key().crate())) {
      return zc::none;
    }
  }
  for (const auto& crate : crates) {
    if (!containsEntryKey<MaterializedCompilationUnitEntry>(units.asPtr(), crate.key().unit())) {
      return zc::none;
    }
  }
  for (const auto& source : sources) {
    if (!containsEntryKey<MaterializedCrateEntry>(crates.asPtr(), source.key().crate())) {
      return zc::none;
    }
  }
  for (size_t index = 0; index < requestEdges.size(); ++index) {
    const auto& edge = requestEdges[index];
    if (!edge.requester().belongsTo(context) || !edge.dependency().belongsTo(context)) {
      return zc::none;
    }
    auto requester = moduleEntryFor(modules.asPtr(), edge.requester());
    auto dependency = moduleEntryFor(modules.asPtr(), edge.dependency());
    const auto& stable = witness.requestEdges()[index];
    if (requester == zc::none || dependency == zc::none ||
        ZC_ASSERT_NONNULL(requester).key() != stable.requester() ||
        ZC_ASSERT_NONNULL(dependency).key() != stable.dependency() ||
        edge.request() != stable.request()) {
      return zc::none;
    }
  }
  return MaterializedModuleGraph(zc::heap<Impl>(context, revision, zc::mv(witness), zc::mv(units),
                                                zc::mv(crates), zc::mv(sources), zc::mv(modules),
                                                zc::mv(requestEdges)));
}

MaterializedModuleGraph MaterializedModuleGraph::clone() const {
  zc::Vector<MaterializedCompilationUnitEntry> units;
  for (const auto& entry : impl->units) units.add(entry.clone());
  zc::Vector<MaterializedCrateEntry> crates;
  for (const auto& entry : impl->crates) crates.add(entry.clone());
  zc::Vector<MaterializedSourceEntry> sources;
  for (const auto& entry : impl->sources) sources.add(entry.clone());
  zc::Vector<MaterializedModuleEntry> modules;
  for (const auto& entry : impl->modules) modules.add(entry.clone());
  zc::Vector<MaterializedModuleDependencyEdge> requestEdges;
  for (const auto& edge : impl->requestEdges) requestEdges.add(edge.clone());
  return MaterializedModuleGraph(
      zc::heap<Impl>(impl->context, impl->revision, impl->witness.clone(), zc::mv(units),
                     zc::mv(crates), zc::mv(sources), zc::mv(modules), zc::mv(requestEdges)));
}

identity::SemanticContextBrand MaterializedModuleGraph::context() const noexcept {
  return impl->context;
}

query::DatabaseRevision MaterializedModuleGraph::revision() const noexcept {
  return impl->revision;
}

const MaterializedModuleGraphWitness& MaterializedModuleGraph::witness() const noexcept {
  return impl->witness;
}

zc::ArrayPtr<const MaterializedCompilationUnitEntry> MaterializedModuleGraph::units()
    const noexcept {
  return impl->units.asPtr();
}

zc::ArrayPtr<const MaterializedCrateEntry> MaterializedModuleGraph::crates() const noexcept {
  return impl->crates.asPtr();
}

zc::ArrayPtr<const MaterializedSourceEntry> MaterializedModuleGraph::sources() const noexcept {
  return impl->sources.asPtr();
}

zc::ArrayPtr<const MaterializedModuleEntry> MaterializedModuleGraph::modules() const noexcept {
  return impl->modules.asPtr();
}

zc::Maybe<identity::ModuleId> MaterializedModuleGraph::moduleHandle(
    const identity::ModuleKey& key) const {
  return materializedModuleHandle(modules(), key);
}

zc::ArrayPtr<const MaterializedModuleDependencyEdge> MaterializedModuleGraph::requestEdges()
    const noexcept {
  return impl->requestEdges.asPtr();
}

zc::Array<uint8_t> MaterializeModuleGraph::encodeKey(const Key& key) {
  return key.encodeCanonical();
}

zc::Maybe<MaterializeModuleGraph::Key> MaterializeModuleGraph::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return incremental_binding_query::CompilationRootSetQueryKey::decodeCanonical(bytes);
}

query::CapabilityProviderResult<MaterializeModuleGraph> MaterializeModuleGraph::provide(
    query::CapabilityQueryContext<MaterializeModuleGraph>& context, const Key& key) {
  auto acquisition = acquireProviderContext(context, key);
  if (acquisition.is<query::QueryRuntimeFailure>()) {
    return MaterializerProviderResult::runtimeRejected(
        acquisition.get<query::QueryRuntimeFailure>());
  }
  auto resolved = acquireProviderModules(context, zc::mv(acquisition).get<ProviderAcquisition>());
  if (resolved.is<MaterializerProviderResult>()) {
    return zc::mv(resolved).get<MaterializerProviderResult>();
  }
  auto materialized =
      materializeProviderIdentities(context, zc::mv(resolved).get<ResolvedProviderAcquisition>());
  if (materialized.is<MaterializerProviderResult>()) {
    return zc::mv(materialized).get<MaterializerProviderResult>();
  }
  return publishProviderCandidate(context,
                                  zc::mv(materialized).get<MaterializedProviderAcquisition>());
}

bool MaterializeModuleGraph::verify(query::CapabilityQueryContext<MaterializeModuleGraph>& context,
                                    const Key& key, const Capability& candidate) {
  auto resources = context.semanticContextResources<ModuleGraphIdentityMaterializationResources>();
  return resources != zc::none &&
         candidate.context() == ZC_ASSERT_NONNULL(resources).semanticContext() &&
         candidate.revision() == context.snapshotRevision() &&
         candidate.witness().contextRoots() == key;
}

}  // namespace zomlang::compiler::workspace::module_graph_query

namespace zomlang::compiler::query {

using MaterializeModuleGraphDescriptor = workspace::module_graph_query::MaterializeModuleGraph;

zc::Array<uint8_t> CapabilityFailureContract<
    MaterializeModuleGraphDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::encode(const Sequence& diagnostics) {
  auto encoded = binder::encodeStableBindingDiagnosticFacts(diagnostics.values());
  return zc::mv(ZC_ASSERT_NONNULL(encoded));
}

zc::Maybe<CapabilityFailureContract<MaterializeModuleGraphDescriptor,
                                    SourceRejection<diagnostics::DiagnosticFact>>::Sequence>
CapabilityFailureContract<
    MaterializeModuleGraphDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  auto facts = binder::decodeStableBindingDiagnosticFacts(bytes);
  if (facts == zc::none) { return zc::none; }
  return Sequence(zc::mv(ZC_ASSERT_NONNULL(facts)));
}

CapabilityRejectionCheck CapabilityFailureContract<MaterializeModuleGraphDescriptor,
                                                   SourceRejection<diagnostics::DiagnosticFact>>::
    verify(CapabilityQueryContext<MaterializeModuleGraphDescriptor>& context,
           const MaterializeModuleGraphDescriptor::Key& key, const Sequence& diagnostics) {
  auto rejected = workspace::acquireGraphRejection(context, key);
  return rejected != zc::none && ZC_ASSERT_NONNULL(rejected).isSourceRejected() &&
                 ZC_ASSERT_NONNULL(rejected).diagnostics().values() == diagnostics.values()
             ? CapabilityRejectionCheck::Verified
             : CapabilityRejectionCheck::Rejected;
}

zc::Array<uint8_t> CapabilityFailureContract<
    MaterializeModuleGraphDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::encode(const binder::BinderKeyFailure& failure) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::encode(failure);
}

zc::Maybe<binder::BinderKeyFailure> CapabilityFailureContract<
    MaterializeModuleGraphDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::decode(bytes);
}

CapabilityRejectionCheck CapabilityFailureContract<MaterializeModuleGraphDescriptor,
                                                   KeyRejection<binder::BinderKeyFailure>>::
    verify(CapabilityQueryContext<MaterializeModuleGraphDescriptor>& context,
           const MaterializeModuleGraphDescriptor::Key& key,
           const binder::BinderKeyFailure& failure) {
  auto rejected = workspace::acquireGraphRejection(context, key);
  return rejected != zc::none && ZC_ASSERT_NONNULL(rejected).isKeyRejected() &&
                 ZC_ASSERT_NONNULL(rejected).keyFailure() == failure
             ? CapabilityRejectionCheck::Verified
             : CapabilityRejectionCheck::Rejected;
}

TypedQueryResult<identity::CompilationUnitId>
ActiveMaterialization<identity::CompilationUnitIdentity>::materialize(
    const Resource& resources, const identity::CompilationUnitIdentity& key, const Record& record) {
  if (key != record.unit()) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  const auto context = resources.semanticContext();
  if (!context.isValid()) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  return workspace::mapIdentityInternResult(resources.internCompilationUnit(context, key));
}

TypedQueryResult<identity::CrateId> ActiveMaterialization<identity::CrateKey>::materialize(
    const Resource& resources, const identity::CrateKey& key, const Record& record) {
  if (key != record) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  const auto context = resources.semanticContext();
  if (!context.isValid()) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  return workspace::mapIdentityInternResult(resources.internCrate(context, key));
}

TypedQueryResult<identity::SourceFileId>
ActiveMaterialization<identity::SourceFileKey>::materialize(const Resource& resources,
                                                            const identity::SourceFileKey& key,
                                                            const Record& record) {
  if (key != record) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  const auto context = resources.semanticContext();
  if (!context.isValid()) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  return workspace::mapIdentityInternResult(resources.internSourceFile(context, key));
}

TypedQueryResult<identity::ModuleId> ActiveMaterialization<identity::ModuleKey>::materialize(
    const Resource& resources, const identity::ModuleKey& key, const Record& record) {
  if (key != record) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  const auto context = resources.semanticContext();
  if (!context.isValid()) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  return workspace::mapIdentityInternResult(resources.internModule(context, key));
}

TypedQueryResult<identity::DefId> ActiveMaterialization<identity::DefinitionKey>::materialize(
    const Resource& resources, const identity::DefinitionKey& key, const Record& record) {
  if (identity::DefinitionKey::compute(record) != key) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  const auto context = resources.semanticContext();
  if (!context.isValid()) {
    return TypedQueryResult<Handle>::runtimeFailure(QueryRuntimeFailure::InvariantViolation);
  }
  return workspace::mapIdentityInternResult(resources.internDefinition(context, key, record));
}

}  // namespace zomlang::compiler::query
