// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/graph/materialized-module-skeleton.h"
#include "compiler/binder/surface/materialized-export-surface-verifier.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"

namespace zomlang::compiler::binder {
class NamedItemProvenance;
class RevisionLocalDefinitionSites;
class RevisionLocalImplementationSites;
class StableIdentityAdmission;
}  // namespace zomlang::compiler::binder

namespace zomlang::compiler::workspace::module_graph_query {

/// \brief Retained module skeleton identity expansion bound to one graph publication.
class MaterializedModuleSkeleton final {
public:
  using GraphLease = query::QueryCapabilityLease<const MaterializedModuleGraph>;
  using ParsedSourceLease = query::QueryCapabilityLease<const parser::CanonicalParsedSource>;
  using DependencySkeletonLease = query::QueryCapabilityLease<const MaterializedModuleSkeleton>;
  using DependencyProvenanceLease =
      query::QueryCapabilityLease<const module_graph_query::ModuleDependencyProvenanceMap>;
  using IdentityAdmissionLease = query::QueryCapabilityLease<const binder::StableIdentityAdmission>;
  using DefinitionProvenanceLease = query::QueryCapabilityLease<const binder::NamedItemProvenance>;
  using DefinitionSitesLease =
      query::QueryCapabilityLease<const binder::RevisionLocalDefinitionSites>;
  using ImplementationSitesLease =
      query::QueryCapabilityLease<const binder::RevisionLocalImplementationSites>;

  ~MaterializedModuleSkeleton() noexcept(false);
  MaterializedModuleSkeleton(MaterializedModuleSkeleton&&) noexcept;
  MaterializedModuleSkeleton& operator=(MaterializedModuleSkeleton&&) noexcept;
  ZC_DISALLOW_COPY(MaterializedModuleSkeleton);

  ZC_NODISCARD static zc::Maybe<MaterializedModuleSkeleton> from(
      incremental_binding_query::ContextualModuleKey&& key, GraphLease&& graph,
      zc::Vector<DependencySkeletonLease>&& dependencySkeletons, identity::SourceFileKey&& source,
      binder::ModuleBodyProvenance&& provenance, DependencyProvenanceLease&& dependencyProvenance,
      binder::MaterializedModuleSkeletonIdentities&& identities,
      IdentityAdmissionLease&& identityAdmission, DefinitionSitesLease&& definitionSites,
      ImplementationSitesLease&& implementationSites,
      zc::Vector<DefinitionProvenanceLease>&& definitionProvenances,
      ParsedSourceLease&& parsedSource);
  ZC_NODISCARD const incremental_binding_query::CompilationRootSetQueryKey& contextRoots()
      const noexcept;
  ZC_NODISCARD const identity::ModuleKey& module() const noexcept;
  ZC_NODISCARD identity::SemanticContextBrand context() const noexcept;
  ZC_NODISCARD query::DatabaseRevision revision() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& fingerprint() const noexcept;
  ZC_NODISCARD const identity::SourceFileKey& source() const noexcept;
  ZC_NODISCARD const binder::ModuleBodyProvenance& provenance() const noexcept;
  ZC_NODISCARD const DependencyProvenanceLease& dependencyProvenanceLease() const noexcept;
  ZC_NODISCARD const binder::MaterializedModuleSkeletonIdentities& identities() const noexcept;
  ZC_NODISCARD const IdentityAdmissionLease& identityAdmissionLease() const noexcept;
  ZC_NODISCARD const GraphLease& graphLease() const noexcept;
  ZC_NODISCARD const ParsedSourceLease& parsedSourceLease() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const DependencySkeletonLease> dependencySkeletonLeases()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::MaterializedDependencyExportSurface> dependencySurfaces()
      const noexcept;
  ZC_NODISCARD zc::Maybe<const binder::MaterializedDependencyExportSurface&> preludeSurface()
      const noexcept;
  ZC_NODISCARD const DefinitionSitesLease& definitionSitesLease() const noexcept;
  ZC_NODISCARD const ImplementationSitesLease& implementationSitesLease() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const DefinitionProvenanceLease> definitionProvenanceLeases()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::DefinitionFact> materializedDefinitions() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::GenericParameterFact> materializedGenericParameters()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::CallableParameterFact> materializedCallableParameters()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ModuleAliasBindingFact> materializedModuleAliases()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ImportBindingFact> materializedImports() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::LocalExportFact> materializedLocalExports()
      const noexcept;
  ZC_NODISCARD const binder::VerifiedExportSurface& bindingSurface() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ImplBindingFact> materializedImplementations()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ScopeRecord> materializedScopes() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::NodeScopeFact> materializedNodeScopes() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::MaterializedFailedLookupFact> materializedFailedLookups()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ScopeId> scopeIdentities() const noexcept;
  ZC_NODISCARD zc::Maybe<binder::ScopeId> scopeFor(
      const binder::StableScopeOwnerKey& scope) const noexcept;

private:
  ZC_NODISCARD static zc::Maybe<zc::Vector<binder::ScopeId>> materializeScopeIdentities(
      identity::ModuleId module, const binder::BoundModuleSkeleton& stableWitness);
  struct Impl;
  explicit MaterializedModuleSkeleton(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

/// \brief Retained materializer for one contextual module skeleton.
struct MaterializeModuleSkeleton final {
  using Key = incremental_binding_query::ContextualModuleKey;
  using Capability = MaterializedModuleSkeleton;
  using FailureAlternatives =
      query::CapabilityFailureList<query::SourceRejection<diagnostics::DiagnosticFact>,
                                   query::KeyRejection<binder::BinderKeyFailure>>;

  static constexpr query::CapabilityDescriptorMetadata descriptor{
      "MaterializeModuleSkeleton"_zcc,
      "zom.query.materialize-module-skeleton"_zcc,
      query::RetentionClass::Retained,
      query::QueryCyclePolicy::Reject,
      query::QueryCostClass::Linear,
      query::CapabilityAdmission::FinalSealedSnapshot,
      query::FinalFailureProjection::SourceOrKey};
  ZC_NODISCARD static zc::Array<uint8_t> encodeKey(const Key& key);
  ZC_NODISCARD static zc::Maybe<Key> decodeKey(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static query::CapabilityProviderResult<MaterializeModuleSkeleton> provide(
      query::CapabilityQueryContext<MaterializeModuleSkeleton>& context, const Key& key);
  ZC_NODISCARD static bool verify(query::CapabilityQueryContext<MaterializeModuleSkeleton>& context,
                                  const Key& key, const Capability& candidate);
};

}  // namespace zomlang::compiler::workspace::module_graph_query

namespace zomlang::compiler::query {

template <>
class CapabilityFailureContract<workspace::module_graph_query::MaterializeModuleSkeleton,
                                SourceRejection<diagnostics::DiagnosticFact>>
    final {
public:
  using Descriptor = workspace::module_graph_query::MaterializeModuleSkeleton;
  using Sequence = CanonicalNonEmptySequence<diagnostics::DiagnosticFact>;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const Sequence& diagnostics);
  ZC_NODISCARD static zc::Maybe<Sequence> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const Sequence& diagnostics);
};

template <>
class CapabilityFailureContract<workspace::module_graph_query::MaterializeModuleSkeleton,
                                KeyRejection<binder::BinderKeyFailure>>
    final {
public:
  using Descriptor = workspace::module_graph_query::MaterializeModuleSkeleton;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const binder::BinderKeyFailure& failure);
  ZC_NODISCARD static zc::Maybe<binder::BinderKeyFailure> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const binder::BinderKeyFailure& failure);
};

#define ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(GlobalKey, Membership)                     \
  template <>                                                                                   \
  struct ActiveMaterializerPermission<workspace::module_graph_query::MaterializeModuleSkeleton, \
                                      GlobalKey,                                                \
                                      workspace::incremental_binding_query::Membership##Query>  \
      final {                                                                                   \
    static constexpr bool allowed = true;                                                       \
  }

ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::CompilationUnitIdentity,
                                             ActiveCompilationUnitMembership);
ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::CrateKey, ActiveCrateMembership);
ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::SourceFileKey, ActiveSourceMembership);
ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::ModuleKey, ActiveModuleMembership);
ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::DefinitionKey, ActiveDefinitionMembership);
ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::ImplKey, ActiveImplementationMembership);
ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::GenericParameterKey,
                                             ActiveGenericParameterMembership);
ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION(identity::CallableParameterKey,
                                             ActiveCallableParameterMembership);

#undef ZOM_DECLARE_SKELETON_MATERIALIZER_PERMISSION

}  // namespace zomlang::compiler::query
