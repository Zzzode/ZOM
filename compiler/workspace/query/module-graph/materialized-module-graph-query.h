// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/graph/module-graph-revision.h"
#include "compiler/binder/stable/stable-binding-facts-fwd.h"
#include "compiler/diagnostics/fact/diagnostic-fact.h"
#include "compiler/identity/canonical/identity-interner-set.h"
#include "compiler/identity/materialized-identity-entry.h"
#include "compiler/identity/semantic/context-fingerprint.h"
#include "compiler/query/query-database-fwd.h"
#include "compiler/query/query-types.h"
#include "compiler/workspace/query/binding/active-identity-membership-query.h"
#include "compiler/workspace/query/binding/named-identity-inventory-query.h"
#include "compiler/workspace/query/module-graph/module-dependency-provenance-query.h"
#include "compiler/workspace/query/module-graph/module-graph-query.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/memory.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::workspace::module_graph_query {

template <typename Key, typename Record, typename Handle>
using MaterializedIdentityEntry = identity::MaterializedIdentityEntry<Key, Record, Handle>;

/// \brief Stable request-level dependency authority retained by a materialized graph.
class StableMaterializedDependencyWitness final {
public:
  ~StableMaterializedDependencyWitness() noexcept(false);
  StableMaterializedDependencyWitness(StableMaterializedDependencyWitness&&) noexcept;
  StableMaterializedDependencyWitness& operator=(StableMaterializedDependencyWitness&&) noexcept;
  ZC_DISALLOW_COPY(StableMaterializedDependencyWitness);

  ZC_NODISCARD static zc::Maybe<StableMaterializedDependencyWitness> from(
      identity::ModuleKey&& requester, identity::ModuleResolutionKey&& request,
      identity::ModuleKey&& dependency);
  ZC_NODISCARD static zc::Maybe<StableMaterializedDependencyWitness> decodeCanonical(
      zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD StableMaterializedDependencyWitness clone() const;
  ZC_NODISCARD const identity::ModuleKey& requester() const noexcept;
  ZC_NODISCARD const identity::ModuleResolutionKey& request() const noexcept;
  ZC_NODISCARD const identity::ModuleKey& dependency() const noexcept;
  ZC_NODISCARD zc::Array<uint8_t> encodeCanonical() const;
  bool operator==(const StableMaterializedDependencyWitness& other) const;

private:
  struct Impl;
  explicit StableMaterializedDependencyWitness(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

using MaterializedCompilationUnitEntry =
    identity::MaterializedIdentityEntry<identity::CompilationUnitIdentity,
                                        identity::CompilationUnitIdentity,
                                        identity::CompilationUnitId>;
using MaterializedCrateEntry =
    identity::MaterializedIdentityEntry<identity::CrateKey, identity::CrateKey, identity::CrateId>;
using MaterializedSourceEntry =
    identity::MaterializedIdentityEntry<identity::SourceFileKey, identity::SourceFileKey,
                                        identity::SourceFileId>;
using MaterializedModuleEntry =
    identity::MaterializedIdentityEntry<identity::ModuleKey, identity::ModuleKey,
                                        identity::ModuleId>;

/// \brief Request-level dependency edge using arena-local module handles.
class MaterializedModuleDependencyEdge final {
public:
  MaterializedModuleDependencyEdge(identity::ModuleId requester,
                                   identity::ModuleResolutionKey&& request,
                                   identity::ModuleId dependency) noexcept;
  ~MaterializedModuleDependencyEdge() noexcept(false);
  MaterializedModuleDependencyEdge(MaterializedModuleDependencyEdge&&) noexcept;
  MaterializedModuleDependencyEdge& operator=(MaterializedModuleDependencyEdge&&) noexcept;
  ZC_DISALLOW_COPY(MaterializedModuleDependencyEdge);

  ZC_NODISCARD MaterializedModuleDependencyEdge clone() const;
  ZC_NODISCARD identity::ModuleId requester() const noexcept;
  ZC_NODISCARD const identity::ModuleResolutionKey& request() const noexcept;
  ZC_NODISCARD identity::ModuleId dependency() const noexcept;

private:
  struct Impl;
  explicit MaterializedModuleDependencyEdge(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

/// \brief Stable complete witness underlying one revision-local materialized graph.
class MaterializedModuleGraphWitness final {
public:
  ~MaterializedModuleGraphWitness() noexcept(false);
  MaterializedModuleGraphWitness(MaterializedModuleGraphWitness&&) noexcept;
  MaterializedModuleGraphWitness& operator=(MaterializedModuleGraphWitness&&) noexcept;
  ZC_DISALLOW_COPY(MaterializedModuleGraphWitness);

  ZC_NODISCARD static zc::Maybe<MaterializedModuleGraphWitness> from(
      incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
      identity::ContextFingerprint&& fingerprint, ModuleGraphRecord&& graph,
      ModuleGraphSccRecord&& scc, zc::Vector<StableMaterializedDependencyWitness>&& requestEdges,
      zc::Maybe<binder::ModuleGraphRevision> expectedRevision = zc::none);
  ZC_NODISCARD static zc::Maybe<MaterializedModuleGraphWitness> decodeCanonical(
      zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD MaterializedModuleGraphWitness clone() const;
  ZC_NODISCARD const incremental_binding_query::CompilationRootSetQueryKey& contextRoots()
      const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& fingerprint() const noexcept;
  ZC_NODISCARD const ModuleGraphRecord& graph() const noexcept;
  ZC_NODISCARD const ModuleGraphSccRecord& scc() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const StableMaterializedDependencyWitness> requestEdges()
      const noexcept;
  ZC_NODISCARD const binder::ModuleGraphRevision& graphRevision() const noexcept;
  ZC_NODISCARD zc::Array<uint8_t> encodeCanonical() const;

private:
  struct Impl;
  explicit MaterializedModuleGraphWitness(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

/// \brief Retained revision-local module graph with stable authority and typed handles.
class MaterializedModuleGraph final {
public:
  ~MaterializedModuleGraph() noexcept(false);
  MaterializedModuleGraph(MaterializedModuleGraph&&) noexcept;
  MaterializedModuleGraph& operator=(MaterializedModuleGraph&&) noexcept;
  ZC_DISALLOW_COPY(MaterializedModuleGraph);

  ZC_NODISCARD static zc::Maybe<MaterializedModuleGraph> from(
      identity::SemanticContextBrand context, query::DatabaseRevision revision,
      MaterializedModuleGraphWitness&& witness,
      zc::Vector<MaterializedCompilationUnitEntry>&& units,
      zc::Vector<MaterializedCrateEntry>&& crates, zc::Vector<MaterializedSourceEntry>&& sources,
      zc::Vector<MaterializedModuleEntry>&& modules,
      zc::Vector<MaterializedModuleDependencyEdge>&& requestEdges);
  ZC_NODISCARD MaterializedModuleGraph clone() const;
  ZC_NODISCARD identity::SemanticContextBrand context() const noexcept;
  ZC_NODISCARD query::DatabaseRevision revision() const noexcept;
  ZC_NODISCARD const MaterializedModuleGraphWitness& witness() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MaterializedCompilationUnitEntry> units() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MaterializedCrateEntry> crates() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MaterializedSourceEntry> sources() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MaterializedModuleEntry> modules() const noexcept;
  ZC_NODISCARD zc::Maybe<identity::ModuleId> moduleHandle(const identity::ModuleKey& key) const;
  ZC_NODISCARD zc::ArrayPtr<const MaterializedModuleDependencyEdge> requestEdges() const noexcept;

private:
  struct Impl;
  explicit MaterializedModuleGraph(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

/// \brief Logical-const eight-domain identity service retained by the capability arena.
class ModuleGraphIdentityMaterializationResources
    : public query::SemanticContextCapabilityResources {
public:
  ~ModuleGraphIdentityMaterializationResources() override = default;
  ZC_DISALLOW_COPY_AND_MOVE(ModuleGraphIdentityMaterializationResources);

  ZC_NODISCARD virtual identity::SemanticContextBrand semanticContext() const noexcept = 0;
  ZC_NODISCARD virtual identity::IdentityInternerSet& identityInterners() const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::CompilationUnitId>
  internCompilationUnit(identity::SemanticContextBrand context,
                        const identity::CompilationUnitIdentity& key) const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::CrateId> internCrate(
      identity::SemanticContextBrand context, const identity::CrateKey& key) const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::SourceFileId> internSourceFile(
      identity::SemanticContextBrand context, const identity::SourceFileKey& key) const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::ModuleId> internModule(
      identity::SemanticContextBrand context, const identity::ModuleKey& key) const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::DefId> internDefinition(
      identity::SemanticContextBrand context, const identity::DefinitionKey& key,
      const identity::DefinitionIdentityRecord& record) const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::ImplId> internImplementation(
      identity::SemanticContextBrand context, const identity::ImplKey& key,
      const identity::ImplIdentityRecord& record) const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::GenericParameterId>
  internGenericParameter(identity::SemanticContextBrand context,
                         const identity::GenericParameterKey& key,
                         const identity::GenericParameterIdentityRecord& record) const = 0;
  ZC_NODISCARD virtual identity::IdentityInternResult<identity::CallableParameterId>
  internCallableParameter(identity::SemanticContextBrand context,
                          const identity::CallableParameterKey& key,
                          const identity::CallableParameterIdentityRecord& record) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::CompilationUnitIdentityEntry> compilationUnit(
      identity::CompilationUnitId handle) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::CrateIdentityEntry> crate(
      identity::CrateId handle) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::SourceFileIdentityEntry> sourceFile(
      identity::SourceFileId handle) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::ModuleIdentityEntry> module(
      identity::ModuleId handle) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::DefinitionIdentityEntry> definition(
      identity::DefId handle) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::ImplementationIdentityEntry> implementation(
      identity::ImplId handle) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::GenericParameterIdentityEntry> genericParameter(
      identity::GenericParameterId handle) const = 0;
  ZC_NODISCARD virtual zc::Maybe<identity::CallableParameterIdentityEntry> callableParameter(
      identity::CallableParameterId handle) const = 0;

protected:
  ModuleGraphIdentityMaterializationResources() = default;
};

/// \brief Retained materializer for one complete compilation root set.
struct MaterializeModuleGraph final {
  using Key = incremental_binding_query::CompilationRootSetQueryKey;
  using Capability = MaterializedModuleGraph;
  using FailureAlternatives =
      query::CapabilityFailureList<query::SourceRejection<diagnostics::DiagnosticFact>,
                                   query::KeyRejection<binder::BinderKeyFailure>>;

  static constexpr query::CapabilityDescriptorMetadata descriptor{
      "MaterializeModuleGraph"_zcc,
      "zom.query.materialize-module-graph"_zcc,
      query::RetentionClass::Retained,
      query::QueryCyclePolicy::Reject,
      query::QueryCostClass::Linear,
      query::CapabilityAdmission::FinalSealedSnapshot,
      query::FinalFailureProjection::SourceOrKey};
  ZC_NODISCARD static zc::Array<uint8_t> encodeKey(const Key& key);
  ZC_NODISCARD static zc::Maybe<Key> decodeKey(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static query::CapabilityProviderResult<MaterializeModuleGraph> provide(
      query::CapabilityQueryContext<MaterializeModuleGraph>& context, const Key& key);
  ZC_NODISCARD static bool verify(query::CapabilityQueryContext<MaterializeModuleGraph>& context,
                                  const Key& key, const Capability& candidate);
};

/// \brief Retained materializer for one contextual module skeleton.
}  // namespace zomlang::compiler::workspace::module_graph_query

namespace zomlang::compiler::query {

template <>
class CapabilityFailureContract<workspace::module_graph_query::MaterializeModuleGraph,
                                SourceRejection<diagnostics::DiagnosticFact>>
    final {
public:
  using Descriptor = workspace::module_graph_query::MaterializeModuleGraph;
  using Sequence = CanonicalNonEmptySequence<diagnostics::DiagnosticFact>;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const Sequence& diagnostics);
  ZC_NODISCARD static zc::Maybe<Sequence> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const Sequence& diagnostics);
};

template <>
class CapabilityFailureContract<workspace::module_graph_query::MaterializeModuleGraph,
                                KeyRejection<binder::BinderKeyFailure>>
    final {
public:
  using Descriptor = workspace::module_graph_query::MaterializeModuleGraph;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const binder::BinderKeyFailure& failure);
  ZC_NODISCARD static zc::Maybe<binder::BinderKeyFailure> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const binder::BinderKeyFailure& failure);
};

template <>
struct ActiveMaterialization<identity::CompilationUnitIdentity> final {
  using Handle = identity::CompilationUnitId;
  using Record = workspace::incremental_binding_query::ActiveCompilationUnitMembership;
  using Resource = workspace::module_graph_query::ModuleGraphIdentityMaterializationResources;
  ZC_NODISCARD static TypedQueryResult<Handle> materialize(
      const Resource& resources, const identity::CompilationUnitIdentity& key,
      const Record& record);
};

template <>
struct ActiveMaterialization<identity::CrateKey> final {
  using Handle = identity::CrateId;
  using Record = identity::CrateKey;
  using Resource = workspace::module_graph_query::ModuleGraphIdentityMaterializationResources;
  ZC_NODISCARD static TypedQueryResult<Handle> materialize(const Resource& resources,
                                                           const identity::CrateKey& key,
                                                           const Record& record);
};

template <>
struct ActiveMaterialization<identity::SourceFileKey> final {
  using Handle = identity::SourceFileId;
  using Record = identity::SourceFileKey;
  using Resource = workspace::module_graph_query::ModuleGraphIdentityMaterializationResources;
  ZC_NODISCARD static TypedQueryResult<Handle> materialize(const Resource& resources,
                                                           const identity::SourceFileKey& key,
                                                           const Record& record);
};

template <>
struct ActiveMaterialization<identity::ModuleKey> final {
  using Handle = identity::ModuleId;
  using Record = identity::ModuleKey;
  using Resource = workspace::module_graph_query::ModuleGraphIdentityMaterializationResources;
  ZC_NODISCARD static TypedQueryResult<Handle> materialize(const Resource& resources,
                                                           const identity::ModuleKey& key,
                                                           const Record& record);
};

template <>
struct ActiveMaterialization<identity::DefinitionKey> final {
  using Handle = identity::DefId;
  using Record = identity::DefinitionIdentityRecord;
  using Resource = workspace::module_graph_query::ModuleGraphIdentityMaterializationResources;
  ZC_NODISCARD static TypedQueryResult<Handle> materialize(const Resource& resources,
                                                           const identity::DefinitionKey& key,
                                                           const Record& record);
};

#define ZOM_DECLARE_GRAPH_MATERIALIZER_PERMISSION(GlobalKey, Membership)                       \
  template <>                                                                                  \
  struct ActiveMaterializerPermission<workspace::module_graph_query::MaterializeModuleGraph,   \
                                      GlobalKey,                                               \
                                      workspace::incremental_binding_query::Membership##Query> \
      final {                                                                                  \
    static constexpr bool allowed = true;                                                      \
  }

ZOM_DECLARE_GRAPH_MATERIALIZER_PERMISSION(identity::CompilationUnitIdentity,
                                          ActiveCompilationUnitMembership);
ZOM_DECLARE_GRAPH_MATERIALIZER_PERMISSION(identity::CrateKey, ActiveCrateMembership);
ZOM_DECLARE_GRAPH_MATERIALIZER_PERMISSION(identity::SourceFileKey, ActiveSourceMembership);
ZOM_DECLARE_GRAPH_MATERIALIZER_PERMISSION(identity::ModuleKey, ActiveModuleMembership);

#undef ZOM_DECLARE_GRAPH_MATERIALIZER_PERMISSION

}  // namespace zomlang::compiler::query
