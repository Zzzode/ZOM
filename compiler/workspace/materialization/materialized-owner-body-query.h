// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/graph/module-binding-allocation-plan.h"
#include "compiler/binder/surface/surface-owner-body-query.h"
#include "compiler/workspace/materialization/materialized-module-skeleton-query.h"

namespace zomlang::compiler::binder {
class OwnerBodyProvenance;
class OwnerBodySyntax;
}  // namespace zomlang::compiler::binder

namespace zomlang::compiler::workspace::module_graph_query {

/// \brief Retained owner-body fact expansion bound to one graph publication.
class MaterializedOwnerBody final {
public:
  using SkeletonLease = query::QueryCapabilityLease<const MaterializedModuleSkeleton>;
  using ProvenanceLease = query::QueryCapabilityLease<const binder::OwnerBodyProvenance>;

  ~MaterializedOwnerBody() noexcept(false);
  MaterializedOwnerBody(MaterializedOwnerBody&&) noexcept;
  MaterializedOwnerBody& operator=(MaterializedOwnerBody&&) noexcept;
  ZC_DISALLOW_COPY(MaterializedOwnerBody);

  ZC_NODISCARD static zc::Maybe<MaterializedOwnerBody> from(
      incremental_binding_query::ContextualBodyOwnerKey&& key,
      identity::SemanticContextBrand context, query::DatabaseRevision revision,
      identity::ContextFingerprint&& fingerprint, identity::ModuleId module,
      SkeletonLease&& skeleton, identity::SourceFileKey&& source, ProvenanceLease&& provenance,
      binder::BoundOwnerBody&& stableWitness, binder::OwnerAllocationRange&& allocation,
      const binder::OwnerBodySyntax& syntax,
      const MaterializedModuleSkeleton::ParsedSourceLease& parsedSource);
  ZC_NODISCARD const incremental_binding_query::CompilationRootSetQueryKey& contextRoots()
      const noexcept;
  ZC_NODISCARD const binder::StableOwnerBodyQueryKey& owner() const noexcept;
  ZC_NODISCARD identity::SemanticContextBrand context() const noexcept;
  ZC_NODISCARD query::DatabaseRevision revision() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& fingerprint() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD const identity::SourceFileKey& source() const noexcept;
  ZC_NODISCARD const SkeletonLease& skeletonLease() const noexcept;
  ZC_NODISCARD const ProvenanceLease& provenanceLease() const noexcept;
  ZC_NODISCARD const binder::BoundOwnerBody& stableWitness() const noexcept;
  ZC_NODISCARD const binder::OwnerAllocationRange& allocation() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ScopeId> scopeIdentities() const noexcept;
  ZC_NODISCARD zc::Maybe<binder::ScopeId> scopeFor(
      const binder::StableScopeOwnerKey& scope) const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::NodeScopeFact> materializedNodeScopes() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::OwnerLocalBindingFact> materializedOwnerLocalBindings()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::AnonymousEntityFact> materializedAnonymousEntities()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::BindingResolution> materializedResolutions()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::BoundSelfType> materializedSelfTypes() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::BoundThis> materializedThisBindings() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ShadowTargetFact> materializedShadowTargets()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::LabelFact> materializedLabels() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ControlTransferFact> materializedControlTransfers()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ClosureFreeVariableFact>
  materializedClosureFreeVariables() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ExplicitClosureCaptureFact>
  materializedExplicitClosureCaptures() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::MaterializedFailedLookupFact> materializedFailedLookups()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::MaterializedFailedControlTransferFact>
  materializedFailedControlTransfers() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::DeferredMemberFact> materializedDeferredMembers()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableBodyScopeFact>& scopes()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableBodyNodeScopeFact>& nodeScopes()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableOwnerLocalBindingFact>& bindings()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableResolutionFact>& resolutions()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableDeferredMemberFact>& deferredMembers()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableSelfTypeFact>& selfTypes()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableThisBindingFact>& thisBindings()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableShadowTargetFact>& shadowTargets()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableLabelFact>& labels() const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableControlTransferFact>&
  controlTransfers() const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableClosureFreeVariableFact>&
  closureFreeVariables() const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableExplicitClosureCaptureFact>&
  explicitClosureCaptures() const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableFailedLookupFact>& failedLookups()
      const noexcept;
  ZC_NODISCARD const binder::CanonicalSequence<binder::StableFailedControlTransferFact>&
  failedControlTransfers() const noexcept;

public:
  /// \brief Rebuilds materialized owner-body facts from retained stable evidence.
  ZC_NODISCARD static zc::Maybe<zc::Vector<binder::ScopeId>> materializeScopeIdentities(
      identity::ModuleId module, const binder::OwnerAllocationRange& allocation,
      const binder::BoundOwnerBody& stableWitness);
  ZC_NODISCARD static zc::Maybe<zc::Vector<binder::NodeScopeFact>> materializeNodeScopes(
      const MaterializedModuleSkeleton& skeleton, const binder::OwnerBodyProvenance& provenance,
      const binder::BoundOwnerBody& stableWitness,
      zc::ArrayPtr<const binder::ScopeId> scopeIdentities);
  ZC_NODISCARD static zc::Maybe<zc::Vector<binder::OwnerLocalBindingFact>>
  materializeOwnerLocalBindingFacts(const MaterializedModuleSkeleton& skeleton,
                                    const identity::SourceFileKey& source,
                                    const binder::OwnerBodyProvenance& provenance,
                                    const binder::BoundOwnerBody& stableWitness,
                                    zc::ArrayPtr<const binder::ScopeId> scopeIdentities,
                                    zc::ArrayPtr<const binder::OwnerLocalBindingId> identities,
                                    const binder::OwnerBodySyntax& syntax,
                                    const parser::CanonicalParsedSource& parsedSource);
  ZC_NODISCARD static zc::Maybe<zc::Vector<binder::AnonymousEntityFact>>
  materializeAnonymousEntities(identity::SemanticContextBrand context, identity::ModuleId module,
                               const binder::OwnerAllocationRange& allocation,
                               const identity::SourceFileKey& source,
                               const binder::OwnerBodyProvenance& provenance,
                               const binder::BoundOwnerBody& stableWitness,
                               const parser::CanonicalParsedSource& parsedSource);
  ZC_NODISCARD static zc::Maybe<zc::Vector<binder::LabelFact>> materializeLabels(
      identity::ModuleId module, const MaterializedModuleSkeleton& skeleton,
      const identity::SourceFileKey& source, const binder::OwnerBodyProvenance& provenance,
      const binder::BoundOwnerBody& stableWitness, const binder::OwnerAllocationRange& allocation,
      zc::ArrayPtr<const binder::ScopeId> scopeIdentities,
      const parser::CanonicalParsedSource& parsedSource);
  ZC_NODISCARD static zc::Maybe<zc::Vector<binder::ControlTransferFact>>
  materializeControlTransfers(const MaterializedModuleSkeleton& skeleton,
                              const identity::SourceFileKey& source,
                              const binder::OwnerBodyProvenance& provenance,
                              const binder::BoundOwnerBody& stableWitness,
                              zc::ArrayPtr<const binder::ScopeId> scopeIdentities,
                              zc::ArrayPtr<const binder::LabelFact> labels,
                              const parser::CanonicalParsedSource& parsedSource);

private:
  struct Impl;
  explicit MaterializedOwnerBody(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

/// \brief Retained materializer for one contextual owner body.
struct MaterializeOwnerBody final {
  using Key = incremental_binding_query::ContextualBodyOwnerKey;
  using Capability = MaterializedOwnerBody;
  using FailureAlternatives =
      query::CapabilityFailureList<query::SourceRejection<diagnostics::DiagnosticFact>,
                                   query::KeyRejection<binder::BinderKeyFailure>>;

  static constexpr query::CapabilityDescriptorMetadata descriptor{
      "MaterializeOwnerBody"_zcc,
      "zom.query.materialize-owner-body"_zcc,
      query::RetentionClass::Retained,
      query::QueryCyclePolicy::Reject,
      query::QueryCostClass::Linear,
      query::CapabilityAdmission::FinalSealedSnapshot,
      query::FinalFailureProjection::SourceOrKey};
  ZC_NODISCARD static zc::Array<uint8_t> encodeKey(const Key& key);
  ZC_NODISCARD static zc::Maybe<Key> decodeKey(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static query::CapabilityProviderResult<MaterializeOwnerBody> provide(
      query::CapabilityQueryContext<MaterializeOwnerBody>& context, const Key& key);
  ZC_NODISCARD static bool verify(query::CapabilityQueryContext<MaterializeOwnerBody>& context,
                                  const Key& key, const Capability& candidate);
};

/// \brief Retained aggregation of the graph, skeleton, and owner-body leases.
}  // namespace zomlang::compiler::workspace::module_graph_query

namespace zomlang::compiler::query {

template <>
class CapabilityFailureContract<workspace::module_graph_query::MaterializeOwnerBody,
                                SourceRejection<diagnostics::DiagnosticFact>>
    final {
public:
  using Descriptor = workspace::module_graph_query::MaterializeOwnerBody;
  using Sequence = CanonicalNonEmptySequence<diagnostics::DiagnosticFact>;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const Sequence& diagnostics);
  ZC_NODISCARD static zc::Maybe<Sequence> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const Sequence& diagnostics);
};

template <>
class CapabilityFailureContract<workspace::module_graph_query::MaterializeOwnerBody,
                                KeyRejection<binder::BinderKeyFailure>>
    final {
public:
  using Descriptor = workspace::module_graph_query::MaterializeOwnerBody;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const binder::BinderKeyFailure& failure);
  ZC_NODISCARD static zc::Maybe<binder::BinderKeyFailure> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const binder::BinderKeyFailure& failure);
};

#define ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(GlobalKey, Membership)                  \
  template <>                                                                                  \
  struct ActiveMaterializerPermission<workspace::module_graph_query::MaterializeOwnerBody,     \
                                      GlobalKey,                                               \
                                      workspace::incremental_binding_query::Membership##Query> \
      final {                                                                                  \
    static constexpr bool allowed = true;                                                      \
  }

ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::CompilationUnitIdentity,
                                               ActiveCompilationUnitMembership);
ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::CrateKey, ActiveCrateMembership);
ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::SourceFileKey, ActiveSourceMembership);
ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::ModuleKey, ActiveModuleMembership);
ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::DefinitionKey, ActiveDefinitionMembership);
ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::ImplKey, ActiveImplementationMembership);
ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::GenericParameterKey,
                                               ActiveGenericParameterMembership);
ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION(identity::CallableParameterKey,
                                               ActiveCallableParameterMembership);

#undef ZOM_DECLARE_OWNER_BODY_MATERIALIZER_PERMISSION

}  // namespace zomlang::compiler::query
