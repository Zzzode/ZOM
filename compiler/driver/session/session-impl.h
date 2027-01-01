// Copyright (c) 2024-2025 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include "compiler/basic/incident/compiler-incident.h"
#include "compiler/basic/string-pool.h"
#include "compiler/basic/thread-pool.h"
#include "compiler/binder/diagnostics/module-graph-diagnostic-projector.h"
#include "compiler/binder/graph/parsed-module-graph-input.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/module-initialization-analysis.h"
#include "compiler/diagnostics/incident/diagnostic-incident-projector.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/identity/initialization-plan.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/query/query-database.h"
#include "compiler/source/manager.h"
#include "compiler/workspace/graph/module-discovery.h"
#include "compiler/workspace/query/binding/incremental-binding-query-adapter.h"
#include "zc/core/map.h"

namespace zomlang::compiler::driver {

namespace session {
class CompilerSessionSemanticContextResources;
struct InitializedSemanticContextResources;
}  // namespace session

void appendImportedDefinition(identity::DefId definition, zc::Vector<identity::DefId>& definitions);
void collectImportedDefinitions(const checker::cross_module::ImportedSignatureView& imported,
                                zc::Vector<identity::DefId>& definitions);

struct CompilerSession::Impl final {
  Impl(identity::SemanticContextFactory& contextFactory, const basic::LangOptions& opts,
       const basic::CompilerOptions& compOpts);
  Impl(session::InitializedSemanticContextResources&& initializedContext,
       const basic::LangOptions& opts, const basic::CompilerOptions& compOpts);
  ~Impl() noexcept(false);
  ZC_DISALLOW_COPY_AND_MOVE(Impl);

  struct PackageWorkspace final {
    PackageWorkspace();
    bool discoverDependencies(
        const source::BufferId& requesterBuffer,
        zc::ArrayPtr<const workspace::StructuralModuleDependencyRequest> requests, bool& addedAny);
    bool discoverModuleSourceCandidate(const identity::CrateKey& crate,
                                       zc::ArrayPtr<const identity::ModulePathSegment> selectedPath,
                                       bool& addedAny);
    zc::Maybe<const package::ResolvedPackageSourceSnapshot&> packageSnapshot(
        const identity::PackageKey& package) const;
    zc::Maybe<const package::FinalizedCompilationRoot&> compilationRoot(
        const identity::CrateKey& crate) const;
    bool installInstalledInputs(package::InstalledPackageInputs&& inputs);
    zc::Maybe<source::BufferId> registerSource(
        identity::SourceFileKey&& sourceKey,
        zc::ArrayPtr<const identity::ModulePathSegment> modulePath, zc::Array<zc::byte>&& bytes,
        zc::String&& identifier, bool& added);
    zc::Maybe<source::BufferId> registerGeneratedSource(
        const identity::CrateKey& crate, const package::VerifiedBuildScriptResult& result,
        identity::BuildScriptProducerKey producer,
        const identity::CanonicalRelativePath& sourcePath,
        zc::ArrayPtr<const identity::ModulePathSegment> modulePath, bool& added);
    zc::Maybe<source::BufferId> registerVerifiedSource(
        const identity::CrateKey& crate, const identity::CanonicalRelativePath& sourcePath,
        zc::ArrayPtr<const identity::ModulePathSegment> modulePath, bool& added);
    bool stageParseSourceInputs(query::QueryDatabase& queryDatabase);
    /// Stable source-input keys retained to replace the complete source snapshot root.
    zc::Vector<identity::source_query::StableSourceQueryKey> stagedSourceSnapshots;
    /// Complete crate keys retained to replace crate-keyed compilation options.
    zc::Vector<identity::CrateKey> stagedCompilationOptions;
    /// Toolchain-core crate keys retained to replace the active-source family before parsing.
    zc::Vector<workspace::incremental_binding_query::StableCrateQueryKey> stagedCoreSourceCrates;
    /// User-package crate keys retained to replace the active-source family before parsing.
    zc::Vector<workspace::incremental_binding_query::StableCrateQueryKey> stagedUserSourceCrates;
    /// Package-root-set key retained to replace the package-graph input root.
    zc::Maybe<workspace::incremental_binding_query::PackageRootSetKey> stagedPackageRoots;
    /// Complete compilation context retained until snapshot verification.
    zc::Maybe<workspace::incremental_binding_query::CompilationRootSetQueryKey>
        stagedCompilationRoots;
    /// Explicit storage owner for resolver inputs and the retained resolution output.
    zc::MemoryResource packageResolutionMemory;
    /// Workspace-verified package roots and their semantic identities.
    zc::Maybe<package::VerifiedPackageCompilationRequest> packageRequest;
    zc::Maybe<target::VerifiedTargetSelection> verifiedHostTarget;
    zc::Maybe<target::VerifiedTargetSelection> verifiedTarget;
    zc::Maybe<package::ResolutionOutput> packageGraph;
    zc::Maybe<package::VerifiedCrateGraph> crateGraph;
    zc::Vector<package::VerifiedPreparatoryCrateGraph> preparatoryCrateGraphs;
    zc::Vector<package::ResolvedPackageSourceSnapshot> packageSnapshots;
    zc::Maybe<package::VerifiedBuildScriptPlan> buildScriptPlan;
    zc::Maybe<package::VerifiedBuildScriptResultSet> buildScriptResults;
    /// Core library source files installed before parsing begins.
    zc::Vector<CoreSourceInput> coreSourceInputs;
    /// Projected toolchain-core crate keys retained from installation until graph staging.
    zc::Vector<identity::CrateKey> projectedCoreCrates;
    /// Compiler-side marker policy template retained from installation until graph staging.
    zc::Maybe<source::core::CoreStandardMarkerPolicyTemplate> corePolicyTemplate;
    /// Canonical source identities retained from package admission until source freeze.
    zc::HashMap<source::BufferId, identity::SourceFileKey> pendingSourceIdentities;
    /// Structurally selected non-empty module paths retained until module identity freeze.
    zc::HashMap<source::BufferId, zc::Vector<identity::ModulePathSegment>> pendingModulePaths;
    struct ModuleKeyBinding final {
      source::BufferId buffer;
      ast::NodeId node;
      identity::ModuleKey key;
    };
    /// Canonical module keys indexed by one tree-local node, with node zero denoting an implicit
    /// root. Module handles are resolved only at the immediate consumer boundary.
    zc::Vector<ModuleKeyBinding> moduleKeys;
    /// String pool to manage interned strings.
    zc::Own<basic::StringPool> stringPool;
    /// Source manager to manage source files.
    zc::Own<source::SourceManager> sourceManager;
  };

  struct FrontendPipeline final {
    bool check(CompilerSession& session);
    /// Verified revision used for retained materialization.
    using VerifiedCompilationSnapshot =
        query::SealedQuerySnapshot<workspace::incremental_binding_query::CompilationRootSetQueryKey,
                                   identity::Sha256Digest>;
    zc::Maybe<VerifiedCompilationSnapshot> compilationSnapshot;
    /// Session-owned append-only checked evidence publication root.
    zc::Own<checker::checked::CheckedFactsRepository> checkedFactsRepository;
    /// Session-owned append-only RFC 0013 borrow-evidence publication root.
    zc::Own<interface::borrow_evidence::BorrowEvidenceRepository> borrowEvidenceRepository;
    /// Parser results retained only while constructing the verified compilation snapshot.
    zc::Vector<ParsedModuleRecord> parsedModules;
    /// True only after every discovered source publishes a promoted immutable parser result.
    bool verifiedParsedSyntax = false;
    zc::Maybe<checker::signature::VerifiedMarkerShapeInventory> markerShapes;
    zc::Maybe<checker::signature::VerifiedMarkerPolicyRegistry> markerPolicies;
    zc::Maybe<checker::core::VerifiedCoreStandardMarkerAuthority> standardMarkerAuthority;
    zc::Vector<checker::signature::VerifiedSignatureFacts> signatureFacts;
    // Session-scoped role -> intrinsic DefId map. Occupied while core modules are
    // signature-checked and read by later body/HIR stages when a user `spawn`
    // keyword resolves to the core task intrinsic without a user-visible name.
    checker::signature::IntrinsicRoleRegistry intrinsicRoleRegistry;
    zc::Vector<checker::cross_module::ImportedSignatureView> importedSignatureViews;
    zc::Vector<checker::body::VerifiedBodyFactRequirementInventory> bodyRequirements;
    zc::Vector<interface::VerifiedModuleInterface> moduleInterfaces;
    zc::Maybe<checker::CheckerIdentityAuthority> checkerIdentityAuthority;
    zc::Maybe<checker::coherence::FrozenCoherenceView> coherenceView;
    zc::Vector<checker::checked::CheckedEvidenceLease> checkedEvidence;
    zc::Vector<checker::dispatch::VerifiedDispatchFacts> dispatchFacts;
    /// Supported task constructs collected per module for initialization capability.
    zc::Vector<zc::Vector<checker::ModuleInitializationTaskConstruct>> moduleTaskConstructs;
    /// Immutable crate-wide initialization plans published for HIR/MIR/LIR.
    zc::Vector<identity::InitializationPlan> initializationPlans;
    bool verifiedCheckedSources = false;
    /// Closed Checker invariant rejection retained when no complete publication exists.
    zc::Vector<checker::signature::CheckerVerificationFailure> checkerFailures;
  };

  struct BackendPipeline final {
    struct Input final {
      zc::ArrayPtr<const ownership::AdmittedBoundModule> modules;
      zc::ArrayPtr<const size_t> ordinaryModuleIndices;
      zc::ArrayPtr<const checker::signature::VerifiedSignatureFacts> signatures;
      zc::ArrayPtr<const interface::VerifiedModuleInterface> interfaces;
      zc::ArrayPtr<const checker::cross_module::ImportedSignatureView> importedSignatures;
      zc::ArrayPtr<const interface::VerifiedInterfaceSource> interfaceSources;
      zc::ArrayPtr<const checker::checked::CheckedEvidenceLease> checkedEvidence;
      zc::ArrayPtr<const checker::dispatch::VerifiedDispatchFacts> dispatchFacts;
      zc::ArrayPtr<const checker::body::VerifiedBodyFactRequirementInventory> bodyRequirements;
      const checker::checked::CheckedFactsRepository& checkedRepository;
      interface::borrow_evidence::BorrowEvidenceRepository& borrowRepository;
      const checker::CheckerIdentityAuthority& authority;
      const checker::core::VerifiedCoreStandardMarkerAuthority& standardMarkers;
      const checker::signature::VerifiedMarkerPolicyRegistry& markerPolicies;
      const checker::coherence::FrozenCoherenceView& coherence;
      zc::ArrayPtr<const identity::InitializationPlan> initializationPlans;
    };

    struct Products final {
      zc::Vector<ownership::AdmittedBoundModule> ownershipAdmittedModules;
      zc::Vector<hir::VerifiedHirModule> hirModules;
      zc::Vector<ownership::CheckedMir> ownershipCheckedMirModules;
      zc::Vector<ownership::VerifiedExecutableMir> verifiedExecutableMirModules;
      zc::Vector<mono::VerifiedMonoInstanceSet> monoInstanceSets;
    };

    bool lower(Impl& session, const Input& input, Products& staged);

    Products products;
    zc::Vector<ir::IrCapabilityFailureGroup> irCapabilityFailureGroups;
    zc::Vector<identity::IdentityInvariant> irIdentityInvariantFailures;
  };

  /// Language options
  const basic::LangOptions& langOpts;
  /// Compiler options
  const basic::CompilerOptions& compilerOpts;
  /// Exact semantic resources retained by every revision-local query capability lease.
  session::CompilerSessionSemanticContextResources& semanticContextResources;
  /// Session lifetime anchor shared by the query database and every snapshot.
  zc::Arc<query::SemanticContextCapabilityArena> semanticContextCapabilityArena;
  /// Sole session-owned scheduler for query dependency groups and future frontend work.
  basic::ThreadPool queryScheduler;
  /// Sole session-owned RFC 0017 input, memo, dependency, and flight authority.
  query::QueryDatabase queryDatabase;
  /// Process-unique identity retained inside the capability resource owner.
  identity::SemanticContextBrand& contextBrand;
  /// Sole RFC 0005 canonical semantic type store retained inside the capability resource owner.
  zc::Own<type::SemanticTypeStore>& semanticTypeStore;
  /// Context-local issuer retained inside the capability resource owner.
  zc::Maybe<identity::RegistryBrandIssuer>& factStoreBrands;

  PackageWorkspace workspace;
  FrontendPipeline frontend;
  BackendPipeline backend;

  /// Sole request-local owner for canonical facts and revision-local provenance.
  diagnostics::CompilationDiagnosticCollector diagnosticCollector;
  /// Exact non-source documents retained only for terminal presentation.
  zc::Vector<package::PackageDiagnosticDocument> diagnosticDocuments;
  /// Sealed authoritative diagnostics retained after terminal request publication.
  zc::Maybe<diagnostics::CompilationDiagnosticFacts> diagnosticFacts;
  zc::Maybe<diagnostics::DiagnosticPolicyResult> diagnosticPolicyResult;
  bool diagnosticsFinalized = false;
  basic::BoundedIncidentSet incidents;

  identity::IdentityInternerSet& identityInterners() const;
  bool rejectChecker(identity::ModuleId module,
                     zc::Vector<checker::signature::CheckerVerificationFailure>&& failures);
  bool rejectOne(identity::ModuleId module, checker::signature::CheckerInvariantKind kind,
                 checker::signature::CheckerInvariantStage stage, uint32_t ordinal);
  void recordIdentityIncident(identity::IdentityInvariantKind kind,
                              identity::IdentityAllocationPhase phase,
                              identity::IdentityApiSite producer);
  bool rejectModuleGraph(binder::ModuleGraphIncidentPhase phase,
                         binder::ModuleGraphIncidentKind kind,
                         binder::ModuleGraphIncidentProducer producer, uint64_t occurrences = 1);
  bool recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase phase,
                                diagnostics::DiagnosticIncidentKind kind,
                                diagnostics::DiagnosticIncidentProducer producer);
  bool recordCoreIncident(core::CoreSessionInvariantKind kind);
  bool collectSourceDiagnostics(const identity::SourceFileKey& source,
                                zc::ArrayPtr<const diagnostics::DiagnosticFact> facts,
                                const diagnostics::SourceDiagnosticProvenanceMap& provenance,
                                diagnostics::DiagnosticIncidentProducer producer);
  bool collectSemanticDiagnostics(diagnostics::SemanticDiagnosticBatchProjectionResult&& projection,
                                  diagnostics::DiagnosticIncidentProducer producer);
  bool collectPackageDiagnostics(package::PackageDiagnosticProjectionResult&& projection,
                                 zc::ArrayPtr<const package::PackageDiagnosticDocument> documents);
  bool finishDiagnostics(diagnostics::DiagnosticIncidentProducer producer);
  void releaseSessionLeases() noexcept(false);
  bool internPackageAndCrateIdentities();
  bool internSourceIdentities();
  zc::Maybe<identity::ModuleId> moduleIdentity(const source::BufferId& buffer,
                                               ast::NodeId node) const;
  bool internModuleIdentities();
  bool stageVerifiedModuleGraphInputs(
      const binder::StructuralModuleResolver& resolver,
      zc::ArrayPtr<const binder::ModuleDependencyRequest> requests,
      zc::ArrayPtr<const binder::ParsedModuleGraphInput> parsedModuleInputs);
  bool verifyCompilationSnapshot();
  bool stageMaterializedModuleGraphInputs();
  bool reportModuleGraphSemanticFailure(
      const query::TypedQueryResult<workspace::module_graph_query::ModuleGraphRecord>& graph,
      const query::TypedQueryResult<workspace::module_graph_query::ModuleGraphSccRecord>& scc,
      zc::ArrayPtr<const binder::ModuleDependencyRequest> requests,
      zc::ArrayPtr<const ParsedModuleRecord> parsedModules);
  bool stageModuleInitializationAnalysis(const ownership::AdmittedBoundModule& boundView,
                                         const checker::CheckerIdentityAuthority& identities,
                                         bool rootCrate,
                                         zc::Maybe<checker::ModuleInitializationAnalysis>& output);
  zc::Vector<identity::CrateKey> requestedRootCrateKeys() const;
  bool collectModuleTaskConstructs(
      const zc::Vector<ownership::AdmittedBoundModule>& checkerModules,
      zc::ArrayPtr<const size_t> checkerFactIndexByModule,
      const checker::checked::CheckedFactsRepository& stagedCheckedFactsRepository,
      zc::ArrayPtr<const checker::checked::CheckedEvidenceLease> stagedCheckedEvidence,
      zc::Vector<bool>& moduleHasTaskConstructs);
  bool prepareInitializationPlans(
      const zc::Vector<ownership::AdmittedBoundModule>& checkerModules,
      zc::ArrayPtr<const size_t> ordinaryBoundModuleIndices,
      const workspace::module_graph_query::MaterializedModuleGraph& materializedGraph,
      zc::ArrayPtr<const zc::Maybe<checker::ModuleInitializationAnalysis>> analyses,
      zc::ArrayPtr<const bool> moduleHasTaskConstructs,
      const checker::CheckerIdentityAuthority& identities,
      zc::Vector<identity::InitializationPlan>& plans);
};

}  // namespace zomlang::compiler::driver
