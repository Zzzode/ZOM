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

#include "compiler/binder/diagnostics/module-graph-diagnostic-projector.h"
#include "compiler/diagnostics/fact/diagnostic-materializer.h"
#include "compiler/diagnostics/incident/diagnostic-incident-projector.h"
#include "compiler/driver/session/session-impl.h"
#include "compiler/identity/canonical/identity-interner-set.h"
#include "compiler/identity/diagnostics/identity-diagnostic-projector.h"
#include "compiler/workspace/materialization/verified-bound-module-query.h"
#include "compiler/workspace/query/module-graph/module-graph-query.h"
#include "query-descriptor-inventory.generated.h"

namespace zomlang::compiler::driver {

namespace session {

enum class SemanticContextResourceFailure : uint8_t {
  None = 0,
  ContextBrandExhausted = 1,
  IdentityInternerUnavailable = 2,
  RegistryBrandIssuerUnavailable = 3,
  SemanticTypeStoreUnavailable = 4,
};

class CompilerSessionSemanticContextResources final
    : public workspace::module_graph_query::ModuleGraphIdentityMaterializationResources {
public:
  identity::SemanticContextBrand contextBrand;
  mutable zc::Maybe<identity::IdentityInternerSet> identityInternerSet;
  zc::Own<type::SemanticTypeStore> semanticTypeStore;
  zc::Maybe<identity::RegistryBrandIssuer> factStoreBrands;

  identity::SemanticContextBrand semanticContext() const noexcept override { return contextBrand; }

  identity::IdentityInternerSet& identityInterners() const override {
    return ZC_ASSERT_NONNULL(identityInternerSet);
  }

  identity::IdentityInternResult<identity::CompilationUnitId> internCompilationUnit(
      identity::SemanticContextBrand context,
      const identity::CompilationUnitIdentity& key) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internCompilationUnit(context, key);
  }

  identity::IdentityInternResult<identity::CrateId> internCrate(
      identity::SemanticContextBrand context, const identity::CrateKey& key) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internCrate(context, key);
  }

  identity::IdentityInternResult<identity::SourceFileId> internSourceFile(
      identity::SemanticContextBrand context, const identity::SourceFileKey& key) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internSourceFile(context, key);
  }

  identity::IdentityInternResult<identity::ModuleId> internModule(
      identity::SemanticContextBrand context, const identity::ModuleKey& key) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internModule(context, key);
  }

  identity::IdentityInternResult<identity::DefId> internDefinition(
      identity::SemanticContextBrand context, const identity::DefinitionKey& key,
      const identity::DefinitionIdentityRecord& record) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internDefinition(context, key, record);
  }

  identity::IdentityInternResult<identity::ImplId> internImplementation(
      identity::SemanticContextBrand context, const identity::ImplKey& key,
      const identity::ImplIdentityRecord& record) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internImplementation(context, key, record);
  }

  identity::IdentityInternResult<identity::GenericParameterId> internGenericParameter(
      identity::SemanticContextBrand context, const identity::GenericParameterKey& key,
      const identity::GenericParameterIdentityRecord& record) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internGenericParameter(context, key, record);
  }

  identity::IdentityInternResult<identity::CallableParameterId> internCallableParameter(
      identity::SemanticContextBrand context, const identity::CallableParameterKey& key,
      const identity::CallableParameterIdentityRecord& record) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).internCallableParameter(context, key, record);
  }

  zc::Maybe<identity::CompilationUnitIdentityEntry> compilationUnit(
      identity::CompilationUnitId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).compilationUnit(handle);
  }

  zc::Maybe<identity::CrateIdentityEntry> crate(identity::CrateId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).crate(handle);
  }

  zc::Maybe<identity::SourceFileIdentityEntry> sourceFile(
      identity::SourceFileId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).sourceFile(handle);
  }

  zc::Maybe<identity::ModuleIdentityEntry> module(identity::ModuleId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).module(handle);
  }

  zc::Maybe<identity::DefinitionIdentityEntry> definition(identity::DefId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).definition(handle);
  }

  zc::Maybe<identity::ImplementationIdentityEntry> implementation(
      identity::ImplId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).implementation(handle);
  }

  zc::Maybe<identity::GenericParameterIdentityEntry> genericParameter(
      identity::GenericParameterId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).genericParameter(handle);
  }

  zc::Maybe<identity::CallableParameterIdentityEntry> callableParameter(
      identity::CallableParameterId handle) const override {
    return ZC_ASSERT_NONNULL(identityInternerSet).callableParameter(handle);
  }
};

struct InitializedSemanticContextResources final {
  InitializedSemanticContextResources(zc::Own<CompilerSessionSemanticContextResources>&& resources,
                                      SemanticContextResourceFailure failure) noexcept
      : resources(zc::mv(resources)), failure(failure) {}
  InitializedSemanticContextResources(InitializedSemanticContextResources&&) noexcept = default;
  ZC_DISALLOW_COPY(InitializedSemanticContextResources);

  zc::Own<CompilerSessionSemanticContextResources> resources;
  SemanticContextResourceFailure failure;
};

InitializedSemanticContextResources initializeSemanticContextResources(
    identity::SemanticContextFactory& contextFactory) {
  auto resources = zc::heap<CompilerSessionSemanticContextResources>();
  auto issuedContext = contextFactory.issue();
  if (issuedContext == zc::none) {
    return InitializedSemanticContextResources(
        zc::mv(resources), SemanticContextResourceFailure::ContextBrandExhausted);
  }
  ZC_IF_SOME(context, issuedContext) { resources->contextBrand = context; }

  auto issuedInterners =
      identity::IdentityInternerSet::create(contextFactory, resources->contextBrand);
  if (issuedInterners == zc::none) {
    return InitializedSemanticContextResources(
        zc::mv(resources), SemanticContextResourceFailure::IdentityInternerUnavailable);
  }
  ZC_IF_SOME(interners, issuedInterners) { resources->identityInternerSet = zc::mv(interners); }

  auto issuedFactStoreBrands = contextFactory.issueRegistryBrandIssuer(resources->contextBrand);
  if (issuedFactStoreBrands == zc::none) {
    return InitializedSemanticContextResources(
        zc::mv(resources), SemanticContextResourceFailure::RegistryBrandIssuerUnavailable);
  }
  ZC_IF_SOME(issuer, issuedFactStoreBrands) { resources->factStoreBrands = zc::mv(issuer); }

  auto issuedTypeStoreToken =
      contextFactory.issueSemanticTypeStoreConstructionToken(resources->contextBrand);
  if (issuedTypeStoreToken == zc::none) {
    return InitializedSemanticContextResources(
        zc::mv(resources), SemanticContextResourceFailure::SemanticTypeStoreUnavailable);
  }
  ZC_IF_SOME(token, issuedTypeStoreToken) {
    ZC_IF_SOME(identities, resources->identityInternerSet) {
      resources->semanticTypeStore = zc::heap<type::SemanticTypeStore>(zc::mv(token), identities);
    }
  }
  if (resources->semanticTypeStore.get() == nullptr) {
    return InitializedSemanticContextResources(
        zc::mv(resources), SemanticContextResourceFailure::SemanticTypeStoreUnavailable);
  }
  return InitializedSemanticContextResources(zc::mv(resources),
                                             SemanticContextResourceFailure::None);
}

}  // namespace session

using session::InitializedSemanticContextResources;
using session::initializeSemanticContextResources;
using session::SemanticContextResourceFailure;

CompilerSession::Impl::Impl(identity::SemanticContextFactory& contextFactory,
                            const basic::LangOptions& opts, const basic::CompilerOptions& compOpts)
    : Impl(initializeSemanticContextResources(contextFactory), opts, compOpts) {}

CompilerSession::Impl::Impl(InitializedSemanticContextResources&& initializedContext,
                            const basic::LangOptions& opts, const basic::CompilerOptions& compOpts)
    : langOpts(opts),
      compilerOpts(compOpts),
      semanticContextResources(*initializedContext.resources),
      semanticContextCapabilityArena(
          zc::arc<query::SemanticContextCapabilityArena>(zc::mv(initializedContext.resources))),
      queryScheduler(4),
      queryDatabase(queryScheduler, query::productionQueryDescriptorInventory(),
                    semanticContextCapabilityArena.addRef()),
      contextBrand(semanticContextResources.contextBrand),
      semanticTypeStore(semanticContextResources.semanticTypeStore),
      factStoreBrands(semanticContextResources.factStoreBrands),
      workspace() {
  if (!workspace::incremental_binding_query::registerIncrementalBindingQueryAdapter(
          queryDatabase) ||
      !workspace::module_graph_query::registerModuleGraphQueries(queryDatabase) ||
      !workspace::module_graph_query::registerBoundModuleQueries(queryDatabase) ||
      !workspace::module_graph_query::registerStableModuleGraphQueries(queryDatabase)) {
    rejectModuleGraph(binder::ModuleGraphIncidentPhase::Initialization,
                      binder::ModuleGraphIncidentKind::RegistrationFailed,
                      binder::ModuleGraphIncidentProducer::QueryRuntime);
    return;
  }
  if (initializedContext.failure == SemanticContextResourceFailure::ContextBrandExhausted) {
    recordIdentityIncident(identity::IdentityInvariantKind::BrandExhausted,
                           identity::IdentityAllocationPhase::Context,
                           identity::IdentityApiSite::ContextBrandIssue);
    return;
  }
  if (initializedContext.failure != SemanticContextResourceFailure::None) {
    recordIdentityIncident(identity::IdentityInvariantKind::DuplicateSingletonStore,
                           identity::IdentityAllocationPhase::Context,
                           identity::IdentityApiSite::RegistryBrandIssue);
    return;
  }
}
CompilerSession::Impl::~Impl() noexcept(false) { releaseSessionLeases(); }

identity::IdentityInternerSet& CompilerSession::Impl::identityInterners() const {
  return semanticContextResources.identityInterners();
}

void CompilerSession::Impl::recordIdentityIncident(identity::IdentityInvariantKind kind,
                                                   identity::IdentityAllocationPhase phase,
                                                   identity::IdentityApiSite producer) {
  zc::Maybe<zc::Array<uint8_t>> noStructuralInput;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto invariant = identity::IdentityInvariant::from(kind, phase, zc::mv(noStructuralInput),
                                                     zc::mv(noRange), producer, 0);
  ZC_REQUIRE(invariant != zc::none && incidents.add(identity::IdentityDiagnosticProjector::project(
                                          ZC_ASSERT_NONNULL(invariant))),
             "identity incident registration must be complete");
}

bool CompilerSession::Impl::rejectModuleGraph(binder::ModuleGraphIncidentPhase phase,
                                              binder::ModuleGraphIncidentKind kind,
                                              binder::ModuleGraphIncidentProducer producer,
                                              uint64_t occurrences) {
  ZC_REQUIRE(incidents.add(binder::ModuleGraphDiagnosticProjector::project(phase, kind, producer,
                                                                           occurrences)),
             "module graph incident set capacity must cover the registered inventory");
  return false;
}

bool CompilerSession::Impl::recordDiagnosticIncident(
    diagnostics::DiagnosticIncidentPhase phase, diagnostics::DiagnosticIncidentKind kind,
    diagnostics::DiagnosticIncidentProducer producer) {
  ZC_REQUIRE(
      incidents.add(diagnostics::DiagnosticIncidentProjector::project(phase, kind, producer)),
      "diagnostics incident set capacity must cover the registered inventory");
  return false;
}

bool CompilerSession::Impl::recordCoreIncident(core::CoreSessionInvariantKind kind) {
  ZC_REQUIRE(incidents.add(core::CoreDiagnosticProjector::project(kind)),
             "core incident set capacity must cover the registered inventory");
  return false;
}

bool CompilerSession::Impl::collectSourceDiagnostics(
    const identity::SourceFileKey& source, zc::ArrayPtr<const diagnostics::DiagnosticFact> facts,
    const diagnostics::SourceDiagnosticProvenanceMap& provenance,
    diagnostics::DiagnosticIncidentProducer producer) {
  if (diagnosticsFinalized) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Publication,
                                    diagnostics::DiagnosticIncidentKind::ProjectionRejected,
                                    producer);
  }
  if (!diagnosticCollector.addSourceRoot(source, facts, provenance)) {
    const auto failure = diagnosticCollector.failure();
    return recordDiagnosticIncident(
        diagnostics::DiagnosticIncidentPhase::Collection,
        failure == zc::none ? diagnostics::DiagnosticIncidentKind::InvalidProvenance
                            : diagnostics::DiagnosticIncidentProjector::collectionFailureKind(
                                  ZC_ASSERT_NONNULL(failure)),
        producer);
  }
  return true;
}

bool CompilerSession::Impl::collectSemanticDiagnostics(
    diagnostics::SemanticDiagnosticBatchProjectionResult&& projection,
    diagnostics::DiagnosticIncidentProducer producer) {
  if (!projection.is<diagnostics::SemanticDiagnosticFactBatch>()) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Projection,
                                    diagnostics::DiagnosticIncidentKind::ProjectionRejected,
                                    producer);
  }
  auto batch = zc::mv(projection).get<diagnostics::SemanticDiagnosticFactBatch>();
  if (diagnosticsFinalized) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Publication,
                                    diagnostics::DiagnosticIncidentKind::ProjectionRejected,
                                    producer);
  }
  if (!diagnosticCollector.addRoot(batch.facts.asPtr(), batch.provenance.asPtr())) {
    const auto failure = diagnosticCollector.failure();
    return recordDiagnosticIncident(
        diagnostics::DiagnosticIncidentPhase::Collection,
        failure == zc::none ? diagnostics::DiagnosticIncidentKind::InvalidProvenance
                            : diagnostics::DiagnosticIncidentProjector::collectionFailureKind(
                                  ZC_ASSERT_NONNULL(failure)),
        producer);
  }
  return true;
}

bool CompilerSession::Impl::collectPackageDiagnostics(
    package::PackageDiagnosticProjectionResult&& projection,
    zc::ArrayPtr<const package::PackageDiagnosticDocument> documents) {
  if (!projection.is<package::PackageDiagnosticFactProjection>()) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Projection,
                                    diagnostics::DiagnosticIncidentKind::ProjectionRejected,
                                    diagnostics::DiagnosticIncidentProducer::Package);
  }
  if (diagnosticsFinalized) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Publication,
                                    diagnostics::DiagnosticIncidentKind::ProjectionRejected,
                                    diagnostics::DiagnosticIncidentProducer::Package);
  }
  auto batch = zc::mv(projection).get<package::PackageDiagnosticFactProjection>();
  zc::Vector<package::PackageDiagnosticDocument> additions;
  for (const auto& authority : batch.documents) {
    const package::PackageDiagnosticDocument* matching = nullptr;
    for (const auto& document : documents) {
      const auto identity = document.key().encode();
      if (identity.asPtr() != authority.identity.asPtr()) continue;
      if (matching != nullptr || document.sourceView().originalSize() != authority.byteLength) {
        return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Projection,
                                        diagnostics::DiagnosticIncidentKind::InvalidProvenance,
                                        diagnostics::DiagnosticIncidentProducer::Package);
      }
      matching = &document;
    }
    if (matching == nullptr) {
      return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Projection,
                                      diagnostics::DiagnosticIncidentKind::MissingAuthority,
                                      diagnostics::DiagnosticIncidentProducer::Package);
    }
    bool retained = false;
    for (const auto& document : diagnosticDocuments) {
      if (document.key().encode().asPtr() != authority.identity.asPtr()) continue;
      if (document.displayName() != matching->displayName() ||
          document.sourceView().escapedSource() != matching->sourceView().escapedSource()) {
        return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Projection,
                                        diagnostics::DiagnosticIncidentKind::ConflictingAuthority,
                                        diagnostics::DiagnosticIncidentProducer::Package);
      }
      retained = true;
      break;
    }
    if (!retained) additions.add(matching->clone());
  }
  for (const auto& authority : batch.documents) {
    if (!diagnosticCollector.addDocumentAuthority(authority.identity.asPtr(),
                                                  authority.byteLength)) {
      const auto failure = diagnosticCollector.failure();
      return recordDiagnosticIncident(
          diagnostics::DiagnosticIncidentPhase::Collection,
          failure == zc::none ? diagnostics::DiagnosticIncidentKind::InvalidProvenance
                              : diagnostics::DiagnosticIncidentProjector::collectionFailureKind(
                                    ZC_ASSERT_NONNULL(failure)),
          diagnostics::DiagnosticIncidentProducer::Package);
    }
  }
  if (!diagnosticCollector.addRoot(batch.facts.asPtr(), batch.provenance.asPtr())) {
    const auto failure = diagnosticCollector.failure();
    return recordDiagnosticIncident(
        diagnostics::DiagnosticIncidentPhase::Collection,
        failure == zc::none ? diagnostics::DiagnosticIncidentKind::InvalidProvenance
                            : diagnostics::DiagnosticIncidentProjector::collectionFailureKind(
                                  ZC_ASSERT_NONNULL(failure)),
        diagnostics::DiagnosticIncidentProducer::Package);
  }
  for (auto& document : additions) diagnosticDocuments.add(zc::mv(document));
  return true;
}

bool CompilerSession::Impl::finishDiagnostics(diagnostics::DiagnosticIncidentProducer producer) {
  if (diagnosticsFinalized) { return diagnosticPolicyResult != zc::none; }
  diagnosticsFinalized = true;
  auto collected = zc::mv(diagnosticCollector).seal();
  if (!collected.is<diagnostics::CompilationDiagnosticFacts>()) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Collection,
                                    diagnostics::DiagnosticIncidentProjector::collectionFailureKind(
                                        collected.get<diagnostics::DiagnosticCollectionFailure>()),
                                    producer);
  }
  diagnosticFacts = zc::mv(collected).get<diagnostics::CompilationDiagnosticFacts>();
  auto resolver = diagnostics::CompilationDiagnosticProvenanceResolver::from(
      ZC_ASSERT_NONNULL(diagnosticFacts));
  if (resolver == zc::none) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Materialization,
                                    diagnostics::DiagnosticIncidentKind::InvalidProvenance,
                                    producer);
  }
  auto materialized = diagnostics::materializeDiagnosticFacts(ZC_ASSERT_NONNULL(diagnosticFacts),
                                                              ZC_ASSERT_NONNULL(resolver));
  if (!materialized.is<diagnostics::ResolvedDiagnosticBatch>()) {
    return recordDiagnosticIncident(diagnostics::DiagnosticIncidentPhase::Materialization,
                                    diagnostics::DiagnosticIncidentKind::MaterializationFailed,
                                    producer);
  }
  diagnosticPolicyResult = diagnostics::applyDiagnosticPolicy(
      zc::mv(materialized).get<diagnostics::ResolvedDiagnosticBatch>(),
      diagnostics::DiagnosticPolicy());
  return true;
}

void CompilerSession::Impl::releaseSessionLeases() noexcept(false) {
  backend.products.monoInstanceSets.clear();
  backend.products.verifiedExecutableMirModules.clear();
  backend.products.ownershipCheckedMirModules.clear();
  backend.products.hirModules.clear();
  backend.products.ownershipAdmittedModules.clear();
  frontend.dispatchFacts.clear();
  frontend.initializationPlans.clear();
  frontend.checkedEvidence.clear();
  frontend.coherenceView = zc::none;
  frontend.checkerIdentityAuthority = zc::none;
  frontend.moduleInterfaces.clear();
  frontend.bodyRequirements.clear();
  frontend.importedSignatureViews.clear();
  frontend.signatureFacts.clear();
  frontend.markerPolicies = zc::none;
  frontend.markerShapes = zc::none;
  frontend.standardMarkerAuthority = zc::none;
  frontend.borrowEvidenceRepository = nullptr;
  frontend.checkedFactsRepository = nullptr;
  frontend.compilationSnapshot = zc::none;
}

ParsedModuleRecord::ParsedModuleRecord(const source::BufferId& buffer,
                                       binder::VerifiedParsedModule&& parsedModule) noexcept
    : bufferValue(buffer), parsedModuleValue(zc::mv(parsedModule)) {}

const source::BufferId& ParsedModuleRecord::buffer() const noexcept { return bufferValue; }

const binder::VerifiedParsedModule& ParsedModuleRecord::parsedModule() const noexcept {
  return parsedModuleValue;
}

CompilerSession::CompilerSession(identity::SemanticContextFactory& contextFactory,
                                 const basic::LangOptions& langOpts,
                                 const basic::CompilerOptions& compilerOpts)
    : impl(zc::heap<Impl>(contextFactory, langOpts, compilerOpts)) {}
CompilerSession::~CompilerSession() noexcept(false) = default;

const basic::BoundedIncidentSet& CompilerSession::getIncidents() const noexcept {
  return impl->incidents;
}

bool CompilerSession::hasDiagnosticErrors() const noexcept {
  if (impl->diagnosticPolicyResult != zc::none) {
    return ZC_ASSERT_NONNULL(impl->diagnosticPolicyResult).hasErrors();
  }
  return impl->diagnosticCollector.hasErrors();
}

bool CompilerSession::finalizeDiagnostics() {
  return impl->finishDiagnostics(diagnostics::DiagnosticIncidentProducer::Driver);
}

zc::Maybe<const diagnostics::DiagnosticPolicyResult&> CompilerSession::getDiagnostics()
    const noexcept {
  ZC_IF_SOME(result, impl->diagnosticPolicyResult) { return result; }
  return zc::none;
}

bool CompilerSession::addPackageDiagnostics(
    package::PackageDiagnosticProjectionResult&& projection,
    zc::ArrayPtr<const package::PackageDiagnosticDocument> documents) {
  return impl->collectPackageDiagnostics(zc::mv(projection), documents);
}

zc::Maybe<diagnostics::DiagnosticPresentationLocation> CompilerSession::resolve(
    const diagnostics::ResolvedDiagnosticLocation& location) const noexcept {
  if (location.origin() == diagnostics::DiagnosticFactOrigin::Document) {
    for (const auto& document : impl->diagnosticDocuments) {
      if (document.key().encode().asPtr() != location.documentIdentityBytes()) continue;
      const auto& range = location.range();
      if (range.byteStart > range.byteEnd || range.byteEnd > document.sourceView().originalSize()) {
        return zc::none;
      }
      return diagnostics::DiagnosticPresentationLocation{
          document.displayName(), document.sourceView().escapedSource().asBytes(),
          diagnostics::DiagnosticSourceRange{document.sourceView().escapedOffset(range.byteStart),
                                             document.sourceView().escapedOffset(range.byteEnd),
                                             range.isTokenRange}};
    }
    return zc::none;
  }
  for (const auto& entry : impl->workspace.pendingSourceIdentities) {
    if (!entry.value.sameAs(location.source())) continue;
    const auto source = impl->workspace.sourceManager->getEntireTextForBuffer(entry.key);
    if (location.range().byteStart > location.range().byteEnd ||
        location.range().byteEnd > source.size()) {
      return zc::none;
    }
    return diagnostics::DiagnosticPresentationLocation{
        impl->workspace.sourceManager->getIdentifierForBuffer(entry.key), source, location.range()};
  }
  return zc::none;
}

basic::StringPool& CompilerSession::getStringPool() { return *impl->workspace.stringPool; }

const basic::StringPool& CompilerSession::getStringPool() const {
  return *impl->workspace.stringPool;
}

const basic::CompilerOptions& CompilerSession::getCompilerOptions() const {
  return impl->compilerOpts;
}

const source::SourceManager& CompilerSession::getSourceManager() const {
  return *impl->workspace.sourceManager;
}

identity::SemanticContextBrand CompilerSession::getSemanticContextBrand() const noexcept {
  return impl->contextBrand;
}

zc::Maybe<const type::SemanticTypeStore&> CompilerSession::getSemanticTypeStore() const noexcept {
  if (impl->semanticTypeStore.get() == nullptr) { return zc::none; }
  return *impl->semanticTypeStore;
}

zc::Maybe<const identity::RegistryBrandIssuer&> CompilerSession::getFactStoreBrandIssuer()
    const noexcept {
  ZC_IF_SOME(issuer, impl->factStoreBrands) { return issuer; }
  return zc::none;
}

}  // namespace zomlang::compiler::driver
