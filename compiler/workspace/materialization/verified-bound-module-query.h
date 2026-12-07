// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/metadata/immutable-binding-metadata.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/workspace/materialization/materialized-owner-body-query.h"

namespace zomlang::compiler::workspace::module_graph_query {

/// \brief Retained aggregate that owns the complete verified binding lease lineage.
class VerifiedBoundModule final {
public:
  using GraphLease = query::QueryCapabilityLease<const MaterializedModuleGraph>;
  using SkeletonLease = query::QueryCapabilityLease<const MaterializedModuleSkeleton>;
  using ParsedSourceLease = query::QueryCapabilityLease<const parser::CanonicalParsedSource>;
  using OwnerBodyLease = query::QueryCapabilityLease<const MaterializedOwnerBody>;

  ~VerifiedBoundModule() noexcept(false);
  VerifiedBoundModule(VerifiedBoundModule&&) noexcept;
  VerifiedBoundModule& operator=(VerifiedBoundModule&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedBoundModule);

  ZC_NODISCARD static zc::Maybe<VerifiedBoundModule> from(
      GraphLease&& graph, SkeletonLease&& skeleton, identity::SourceFileKey&& source,
      ParsedSourceLease&& parsedSource, zc::Vector<OwnerBodyLease>&& ownerBodies,
      zc::Vector<binder::MaterializedClosureDefinitionEntry>&& closureDefinitions);
  ZC_NODISCARD const incremental_binding_query::CompilationRootSetQueryKey& contextRoots()
      const noexcept;
  ZC_NODISCARD const identity::ModuleKey& module() const noexcept;
  ZC_NODISCARD identity::SemanticContextBrand context() const noexcept;
  ZC_NODISCARD query::DatabaseRevision revision() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& fingerprint() const noexcept;
  ZC_NODISCARD identity::CompilationUnitId compilationUnit() const noexcept;
  ZC_NODISCARD identity::CrateId crate() const noexcept;
  ZC_NODISCARD const identity::SourceFileKey& source() const noexcept;
  ZC_NODISCARD const GraphLease& graphLease() const noexcept;
  ZC_NODISCARD const SkeletonLease& skeletonLease() const noexcept;
  ZC_NODISCARD const ParsedSourceLease& parsedSourceLease() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const OwnerBodyLease> ownerBodyLeases() const noexcept;
  ZC_NODISCARD const binder::ImmutableDefinitionInventory& definitions() const noexcept;
  ZC_NODISCARD const binder::ImmutableBindingMetadata& bindings() const noexcept;
  ZC_NODISCARD const binder::VerifiedExportSurface& bindingSurface() const noexcept;

private:
  struct Impl;
  explicit VerifiedBoundModule(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

/// \brief Retained aggregation of the graph, skeleton, and owner-body leases.
struct VerifyBoundModule final {
  using Key = incremental_binding_query::ContextualModuleKey;
  using Capability = VerifiedBoundModule;
  using FailureAlternatives =
      query::CapabilityFailureList<query::SourceRejection<diagnostics::DiagnosticFact>,
                                   query::KeyRejection<binder::BinderKeyFailure>>;

  static constexpr query::CapabilityDescriptorMetadata descriptor{
      "VerifyBoundModule"_zcc,
      "zom.query.verify-bound-module"_zcc,
      query::RetentionClass::Retained,
      query::QueryCyclePolicy::Reject,
      query::QueryCostClass::Linear,
      query::CapabilityAdmission::FinalSealedSnapshot,
      query::FinalFailureProjection::SourceOrKey};
  ZC_NODISCARD static zc::Array<uint8_t> encodeKey(const Key& key);
  ZC_NODISCARD static zc::Maybe<Key> decodeKey(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static query::CapabilityProviderResult<VerifyBoundModule> provide(
      query::CapabilityQueryContext<VerifyBoundModule>& context, const Key& key);
  ZC_NODISCARD static bool verify(query::CapabilityQueryContext<VerifyBoundModule>& context,
                                  const Key& key, const Capability& candidate);
};

/// \brief Registers Binder's retained graph-backed query descriptors.
ZC_NODISCARD bool registerBoundModuleQueries(query::QueryDatabase& database);

}  // namespace zomlang::compiler::workspace::module_graph_query

namespace zomlang::compiler::query {

template <>
class CapabilityFailureContract<workspace::module_graph_query::VerifyBoundModule,
                                SourceRejection<diagnostics::DiagnosticFact>>
    final {
public:
  using Descriptor = workspace::module_graph_query::VerifyBoundModule;
  using Sequence = CanonicalNonEmptySequence<diagnostics::DiagnosticFact>;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const Sequence& diagnostics);
  ZC_NODISCARD static zc::Maybe<Sequence> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const Sequence& diagnostics);
};

template <>
class CapabilityFailureContract<workspace::module_graph_query::VerifyBoundModule,
                                KeyRejection<binder::BinderKeyFailure>>
    final {
public:
  using Descriptor = workspace::module_graph_query::VerifyBoundModule;
  ZC_NODISCARD static zc::Array<uint8_t> encode(const binder::BinderKeyFailure& failure);
  ZC_NODISCARD static zc::Maybe<binder::BinderKeyFailure> decode(zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD static CapabilityRejectionCheck verify(CapabilityQueryContext<Descriptor>& context,
                                                      const Descriptor::Key& key,
                                                      const binder::BinderKeyFailure& failure);
};

}  // namespace zomlang::compiler::query
