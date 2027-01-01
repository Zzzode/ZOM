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

#include "compiler/ast/generated/node-traverse.h"
#include "compiler/ast/tree.h"
#include "compiler/basic/compiler-opts.h"
#include "compiler/basic/incident/compiler-incident.h"
#include "compiler/basic/string-pool.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/binder/diagnostics/binding-source-diagnostic-projector.h"
#include "compiler/binder/diagnostics/module-graph-diagnostic-projector.h"
#include "compiler/binder/diagnostics/module-graph-source-diagnostic-projector.h"
#include "compiler/binder/graph/module-dependency-requests.h"
#include "compiler/binder/graph/module-graph-source-failure.h"
#include "compiler/binder/graph/parsed-module-graph-input.h"
#include "compiler/binder/identity/local-identity.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/stable/candidate/producer.h"
#include "compiler/binder/stable/candidate/stable-candidate-verifier.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/diagnostics/borrow-interface-diagnostic-projector.h"
#include "compiler/checker/diagnostics/checker-diagnostic-projector.h"
#include "compiler/checker/diagnostics/checker-source-diagnostic-projector.h"
#include "compiler/checker/facts/checked-facts-repository.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/diagnostics/consumer/diagnostic-policy.h"
#include "compiler/diagnostics/core/diagnostic-ids.h"
#include "compiler/diagnostics/fact/diagnostic-materializer.h"
#include "compiler/diagnostics/fact/semantic-diagnostic-fact.h"
#include "compiler/diagnostics/incident/diagnostic-incident-projector.h"
#include "compiler/driver/core/diagnostic-projector.h"
#include "compiler/driver/session/session-impl.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/canonical/identity-interner-set.h"
#include "compiler/identity/diagnostics/identity-diagnostic-projector.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface-diagnostic-projector.h"
#include "compiler/ownership/diagnostics/ownership-source-diagnostic-projector.h"
#include "compiler/package/package-diagnostic.h"
#include "compiler/package/package-input-installer.h"
#include "compiler/package/verified-package-inputs.h"
#include "compiler/parser/query/parse-source-query.h"
#include "compiler/source/manager.h"
#include "compiler/workspace/graph/module-discovery.h"
#include "compiler/workspace/materialization/verified-bound-module-query.h"
#include "compiler/workspace/query/binding/active-definition-authority-query.h"
#include "compiler/workspace/query/binding/active-definition-authority-session.h"
#include "compiler/workspace/query/binding/incremental-binding-query-adapter.h"
#include "compiler/workspace/query/binding/incremental-package-graph-query-input.h"
#include "compiler/workspace/query/binding/named-identity-inventory-query.h"
#include "compiler/workspace/query/binding/named-item-query.h"
#include "compiler/workspace/query/module-graph/incremental-module-resolution-query.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input.h"
#include "compiler/workspace/query/module-graph/module-graph-query.h"
#include "query-descriptor-inventory.generated.h"
#include "zc/core/encoding.h"
#include "zc/core/filesystem.h"
#include "zc/core/map.h"

namespace zomlang::compiler::driver {

namespace {
namespace source_query = identity::source_query;
}  // namespace

bool CompilerSession::Impl::verifyCompilationSnapshot() {
  if (workspace.stagedCompilationRoots == zc::none || frontend.compilationSnapshot != zc::none) {
    return false;
  }
  auto snapshot = queryDatabase.snapshot();
  const auto& roots = ZC_ASSERT_NONNULL(workspace.stagedCompilationRoots);
  auto witness = workspace::module_graph_query::computeFinalSnapshotWitness(snapshot, roots);
  if (witness == zc::none) { return false; }
  auto seal =
      queryDatabase
          .sealInputs<workspace::module_graph_query::CompleteCompilationContextAuthorityInput>(
              snapshot, roots, ZC_ASSERT_NONNULL(witness));
  if (!seal.isSealed()) { return false; }
  auto admitted = queryDatabase.admitFinalSnapshot<
      workspace::module_graph_query::CompleteCompilationContextAuthorityInput>(zc::mv(snapshot),
                                                                               seal.seal());
  if (!admitted.isAdmitted()) { return false; }
  frontend.compilationSnapshot = zc::mv(admitted).takeSnapshot();
  workspace.stagedCompilationRoots = zc::none;
  return true;
}

bool CompilerSession::Impl::rejectChecker(
    identity::ModuleId module,
    zc::Vector<checker::signature::CheckerVerificationFailure>&& failures) {
  for (auto& failure : failures) { frontend.checkerFailures.add(zc::mv(failure)); }
  auto projected =
      checker::CheckerDiagnosticProjector::projectAll(frontend.checkerFailures.asPtr());
  ZC_REQUIRE(projected != zc::none && incidents.merge(ZC_ASSERT_NONNULL(projected)),
             "checker incident projection must fit the registered inventory");
  return false;
}

bool CompilerSession::Impl::rejectOne(identity::ModuleId module,
                                      checker::signature::CheckerInvariantKind kind,
                                      checker::signature::CheckerInvariantStage stage,
                                      uint32_t ordinal) {
  zc::Vector<checker::signature::CheckerVerificationFailure> failures;
  failures.add(
      checker::signature::CheckerVerificationFailure(checker::signature::CheckerInvariantFact{
          kind, stage, module, zc::none, zc::none, zc::none, zc::Vector<uint32_t>(), zc::none,
          zc::none, ordinal}));
  return rejectChecker(module, zc::mv(failures));
}

zc::Maybe<zc::Vector<ParsedModuleRecord>> CompilerSession::materializeParsedModules() const {
  if (impl->frontend.compilationSnapshot == zc::none || !impl->frontend.verifiedParsedSyntax) {
    return zc::none;
  }
  zc::TreeMap<zc::String, source::BufferId> canonicalOrder;
  for (const auto& candidate : impl->workspace.pendingSourceIdentities) {
    auto key = zc::encodeHex(candidate.value.encode().asPtr());
    if (canonicalOrder.find(key) != zc::none) { return zc::none; }
    canonicalOrder.insert(zc::mv(key), candidate.key);
  }

  zc::Vector<ParsedModuleRecord> results;
  for (const auto& entry : canonicalOrder) {
    auto sourceKey = impl->workspace.pendingSourceIdentities.find(entry.value);
    if (sourceKey == zc::none) { return zc::none; }
    auto queryKey = source_query::StableSourceQueryKey::fromVerified(ZC_ASSERT_NONNULL(sourceKey));
    auto sourceSnapshot = identity::ImmutableSourceSnapshot::from(
        ZC_ASSERT_NONNULL(sourceKey).clone(),
        zc::heapArray(impl->workspace.sourceManager->getEntireTextForBuffer(entry.value)));
    if (queryKey == zc::none || sourceSnapshot == zc::none) { return zc::none; }
    auto parsed = ZC_ASSERT_NONNULL(impl->frontend.compilationSnapshot)
                      .getCapability<parser::ParseSourceQuery>(ZC_ASSERT_NONNULL(queryKey));
    if (!parsed.isPublished()) { return zc::none; }
    auto verified = binder::ParsedModuleVerifier::verifyQueryResult(
        impl->contextBrand, ZC_ASSERT_NONNULL(sourceSnapshot), ZC_ASSERT_NONNULL(sourceKey),
        *impl->workspace.sourceManager, entry.value, parsed.lease().capability().clone());
    if (!verified.is<binder::VerifiedParsedModule>()) { return zc::none; }
    results.add(
        ParsedModuleRecord(entry.value, zc::mv(verified.get<binder::VerifiedParsedModule>())));
  }
  return zc::mv(results);
}

zc::ArrayPtr<const ParsedModuleRecord> CompilerSession::retainedParsedModules() const noexcept {
  return impl->frontend.parsedModules.asPtr();
}

bool CompilerSession::hasVerifiedParsedSyntax() const noexcept {
  return impl->frontend.verifiedParsedSyntax;
}

zc::Maybe<CompilerSession::MaterializedModuleGraphLease> CompilerSession::materializeModuleGraph()
    const {
  if (impl->frontend.compilationSnapshot == zc::none) { return zc::none; }
  const auto& snapshot = ZC_ASSERT_NONNULL(impl->frontend.compilationSnapshot);
  const auto& roots = snapshot.contextRoots();
  auto demand =
      snapshot.getCapability<workspace::module_graph_query::MaterializeModuleGraph>(roots);
  if (!demand.isPublished()) { return zc::none; }
  return zc::mv(demand).takeLease();
}

zc::Maybe<checker::CheckerIdentityAuthority> CompilerSession::materializeCheckerIdentityAuthority()
    const {
  if (impl->frontend.compilationSnapshot == zc::none) { return zc::none; }
  const auto& finalSnapshot = ZC_ASSERT_NONNULL(impl->frontend.compilationSnapshot);
  const auto& roots = finalSnapshot.contextRoots();
  auto graphDemand =
      finalSnapshot.getCapability<workspace::module_graph_query::MaterializeModuleGraph>(roots);
  if (!graphDemand.isPublished()) { return zc::none; }
  zc::Vector<checker::CheckerIdentityAuthority::BoundModuleView> checkerViews;
  for (const auto& graphModule : graphDemand.lease().capability().modules()) {
    auto key = workspace::incremental_binding_query::ContextualModuleKey::from(
        roots.clone(), graphModule.key().clone());
    auto boundDemand =
        finalSnapshot.getCapability<workspace::module_graph_query::VerifyBoundModule>(zc::mv(key));
    if (!boundDemand.isPublished()) { return zc::none; }
    auto view = checker::CheckerBoundModuleView::from(zc::mv(boundDemand).takeLease());
    if (view == zc::none) { return zc::none; }
    checkerViews.add(zc::mv(ZC_ASSERT_NONNULL(view)));
  }
  return checker::CheckerIdentityAuthority::from(zc::mv(checkerViews));
}

zc::ArrayPtr<const checker::signature::CheckerVerificationFailure>
CompilerSession::getCheckerInvariantFailures() const noexcept {
  return impl->frontend.checkerFailures;
}
zc::ArrayPtr<const checker::signature::VerifiedSignatureFacts>
CompilerSession::getVerifiedSignatureFacts() const noexcept {
  return impl->frontend.signatureFacts;
}

zc::ArrayPtr<const checker::cross_module::ImportedSignatureView>
CompilerSession::getImportedSignatureViews() const noexcept {
  return impl->frontend.importedSignatureViews;
}

zc::ArrayPtr<const interface::VerifiedModuleInterface>
CompilerSession::getVerifiedModuleInterfaces() const noexcept {
  return impl->frontend.moduleInterfaces;
}

zc::Maybe<const checker::coherence::FrozenCoherenceView&> CompilerSession::getFrozenCoherenceView()
    const noexcept {
  ZC_IF_SOME(view, impl->frontend.coherenceView) { return view; }
  return zc::none;
}

zc::Maybe<const checker::core::VerifiedCoreStandardMarkerAuthority&>
CompilerSession::getStandardMarkerAuthority() const noexcept {
  ZC_IF_SOME(authority, impl->frontend.standardMarkerAuthority) { return authority; }
  return zc::none;
}

zc::Maybe<checker::marker::MarkerProofResult> CompilerSession::proveMarker(
    identity::ModuleId requester, identity::DefId marker, identity::SemanticTypeId subject) {
  if (impl->semanticTypeStore.get() == nullptr || impl->frontend.markerPolicies == zc::none ||
      impl->frontend.standardMarkerAuthority == zc::none ||
      impl->frontend.coherenceView == zc::none ||
      impl->frontend.checkerIdentityAuthority == zc::none ||
      impl->frontend.signatureFacts.size() != impl->frontend.importedSignatureViews.size()) {
    return zc::none;
  }
  size_t requesterIndex = impl->frontend.signatureFacts.size();
  for (size_t index = 0; index < impl->frontend.signatureFacts.size(); ++index) {
    if (impl->frontend.signatureFacts[index].module() == requester) {
      requesterIndex = index;
      break;
    }
  }
  if (requesterIndex == impl->frontend.signatureFacts.size()) return zc::none;
  ZC_IF_SOME(policies, impl->frontend.markerPolicies) {
    ZC_IF_SOME(coherence, impl->frontend.coherenceView) {
      const auto& authority = ZC_ASSERT_NONNULL(impl->frontend.checkerIdentityAuthority);
      auto bound = authority.boundModule(requester);
      if (bound == zc::none) return zc::none;
      const auto& boundView = ZC_ASSERT_NONNULL(bound);
      auto inventoryResult = checker::body::BodyFactRequirementInventoryBuilder::build(
          {boundView, authority, *impl->semanticTypeStore,
           &impl->frontend.signatureFacts[requesterIndex],
           &impl->frontend.importedSignatureViews[requesterIndex]});
      if (!inventoryResult.is<checker::body::VerifiedBodyFactRequirementInventory>()) {
        return zc::none;
      }
      auto inventory =
          zc::mv(inventoryResult).get<checker::body::VerifiedBodyFactRequirementInventory>();
      auto crate = authority.crate(boundView.crate());
      if (crate == zc::none) return zc::none;
      ZC_IF_SOME(crateEntry, crate) {
        const auto& standardMarkers = ZC_ASSERT_NONNULL(impl->frontend.standardMarkerAuthority);
        checker::body::BodyCheckingInput bodyInput{
            boundView.retain(),
            authority,
            policies,
            standardMarkers,
            impl->frontend.signatureFacts[requesterIndex],
            impl->frontend.importedSignatureViews[requesterIndex],
            coherence,
            *impl->semanticTypeStore,
            inventory,
            crateEntry.key().semanticOptions()};
        auto input = checker::marker::MarkerProofInput::from(bodyInput);
        if (input == zc::none) return zc::none;
        ZC_IF_SOME(value, input) {
          checker::marker::MarkerProofEngine engine(zc::mv(value));
          return engine.prove(marker, subject);
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<const checker::checked::CheckedFactsRepository&>
CompilerSession::getCheckedFactsRepository() const noexcept {
  if (impl->frontend.checkedFactsRepository.get() == nullptr) { return zc::none; }
  return *impl->frontend.checkedFactsRepository;
}

zc::ArrayPtr<const checker::checked::CheckedEvidenceLease>
CompilerSession::getCheckedEvidenceLeases() const noexcept {
  return impl->frontend.checkedEvidence;
}

zc::ArrayPtr<const checker::dispatch::VerifiedDispatchFacts>
CompilerSession::getVerifiedDispatchFacts() const noexcept {
  return impl->frontend.dispatchFacts;
}

zc::Maybe<const interface::borrow_evidence::BorrowEvidenceRepository&>
CompilerSession::getBorrowEvidenceRepository() const noexcept {
  if (impl->frontend.borrowEvidenceRepository.get() == nullptr) { return zc::none; }
  return *impl->frontend.borrowEvidenceRepository;
}

bool CompilerSession::parseSources() {
  if (!impl->incidents.empty() || impl->diagnosticsFinalized ||
      impl->diagnosticCollector.hasErrors() || impl->frontend.verifiedParsedSyntax) {
    return false;
  }
  if (impl->workspace.packageRequest == zc::none) { return true; }
  const auto reject = [&](binder::ModuleGraphIncidentKind kind,
                          binder::ModuleGraphIncidentProducer producer) {
    return impl->rejectModuleGraph(binder::ModuleGraphIncidentPhase::SourceParsing, kind, producer);
  };
  if (impl->workspace.coreSourceInputs.size() == 0) {
    return reject(binder::ModuleGraphIncidentKind::MissingRequiredState,
                  binder::ModuleGraphIncidentProducer::Session);
  }
  if (!impl->internPackageAndCrateIdentities()) { return false; }

  if (impl->workspace.crateGraph == zc::none ||
      impl->workspace.pendingSourceIdentities.size() == 0) {
    return reject(binder::ModuleGraphIncidentKind::MissingRequiredState,
                  binder::ModuleGraphIncidentProducer::Session);
  }
  ZC_IF_SOME(graph, impl->workspace.crateGraph) {
    for (const auto& root : graph.roots()) {
      bool found = false;
      for (const auto& source : impl->workspace.pendingSourceIdentities) {
        if ((source.value.crate() == root.crateKey())) {
          found = true;
          break;
        }
      }
      if (!found) {
        return reject(binder::ModuleGraphIncidentKind::InvalidDependencyGraph,
                      binder::ModuleGraphIncidentProducer::Session);
      }
    }
  }

  zc::Vector<source::BufferId> processed;
  while (true) {
    zc::TreeMap<zc::String, source::BufferId> worklist;
    for (const auto& source : impl->workspace.pendingSourceIdentities) {
      bool alreadyProcessed = false;
      for (const auto& buffer : processed) {
        if (buffer == source.key) {
          alreadyProcessed = true;
          break;
        }
      }
      if (alreadyProcessed) { continue; }
      auto key = zc::encodeHex(source.value.encode().asPtr());
      if (worklist.find(key) != zc::none) {
        return reject(binder::ModuleGraphIncidentKind::DuplicateCanonicalIdentity,
                      binder::ModuleGraphIncidentProducer::Session);
      }
      worklist.insert(zc::mv(key), source.key);
    }
    if (worklist.size() == 0) { break; }
    if (!impl->workspace.stageParseSourceInputs(impl->queryDatabase)) {
      return reject(binder::ModuleGraphIncidentKind::MissingRequiredState,
                    binder::ModuleGraphIncidentProducer::Session);
    }
    auto parseSnapshot = impl->queryDatabase.snapshot();

    for (const auto& entry : worklist) {
      auto sourceKey = impl->workspace.pendingSourceIdentities.find(entry.value);
      if (sourceKey == zc::none) {
        return reject(binder::ModuleGraphIncidentKind::MissingRequiredState,
                      binder::ModuleGraphIncidentProducer::Session);
      }
      ZC_IF_SOME(sourceValue, sourceKey) {
        auto queryKey = source_query::StableSourceQueryKey::fromVerified(sourceValue);
        if (queryKey == zc::none) {
          return reject(binder::ModuleGraphIncidentKind::VerificationFailed,
                        binder::ModuleGraphIncidentProducer::Session);
        }
        auto parsed =
            parseSnapshot.getCapability<parser::ParseSourceQuery>(ZC_ASSERT_NONNULL(queryKey));
        if (parsed.isRuntimeRejected()) {
          return reject(binder::ModuleGraphIncidentKind::QueryContractViolation,
                        binder::ModuleGraphIncidentProducer::QueryRuntime);
        }
        if (parsed.isSourceRejected()) {
          if (!impl->collectSourceDiagnostics(sourceValue, parsed.diagnostics().values(),
                                              parsed.diagnostics().provenance(),
                                              diagnostics::DiagnosticIncidentProducer::Source)) {
            return false;
          }
          return false;
        }
        if (!parsed.isPublished()) {
          return reject(binder::ModuleGraphIncidentKind::QueryContractViolation,
                        binder::ModuleGraphIncidentProducer::QueryRuntime);
        }
        if (impl->compilerOpts.emission.outputType !=
            basic::CompilerOptions::EmissionOptions::OutputType::AST) {
          auto requests = workspace::extractStructuralModuleDependencyRequests(
              parsed.lease().capability().tree());
          if (!requests.is<zc::Vector<workspace::StructuralModuleDependencyRequest>>()) {
            return reject(binder::ModuleGraphIncidentKind::InvalidDependencyGraph,
                          binder::ModuleGraphIncidentProducer::DependencyDeriver);
          }
          bool addedAny = false;
          if (!impl->workspace.discoverDependencies(
                  entry.value,
                  requests.get<zc::Vector<workspace::StructuralModuleDependencyRequest>>(),
                  addedAny)) {
            return reject(binder::ModuleGraphIncidentKind::InvalidDependencyGraph,
                          binder::ModuleGraphIncidentProducer::Session);
          }
        }
        processed.add(entry.value);
      }
    }
  }

  if (processed.size() != impl->workspace.pendingSourceIdentities.size() ||
      !impl->internSourceIdentities()) {
    if (!impl->diagnosticCollector.hasErrors()) {
      return reject(binder::ModuleGraphIncidentKind::InvalidDependencyGraph,
                    binder::ModuleGraphIncidentProducer::Session);
    }
    return false;
  }

  zc::TreeMap<zc::String, source::BufferId> canonicalOrder;
  for (const auto& candidate : impl->workspace.pendingSourceIdentities) {
    auto key = zc::encodeHex(candidate.value.encode().asPtr());
    if (canonicalOrder.find(key) != zc::none) { return false; }
    canonicalOrder.insert(zc::mv(key), candidate.key);
  }
  auto parseSnapshot = impl->queryDatabase.snapshot();
  for (const auto& entry : canonicalOrder) {
    auto sourceKey = impl->workspace.pendingSourceIdentities.find(entry.value);
    if (sourceKey == zc::none) { return false; }
    auto queryKey = source_query::StableSourceQueryKey::fromVerified(ZC_ASSERT_NONNULL(sourceKey));
    if (queryKey == zc::none) { return false; }
    auto parsed =
        parseSnapshot.getCapability<parser::ParseSourceQuery>(ZC_ASSERT_NONNULL(queryKey));
    if (!parsed.isPublished()) {
      return reject(binder::ModuleGraphIncidentKind::QueryContractViolation,
                    binder::ModuleGraphIncidentProducer::QueryRuntime);
    }
    if (!impl->collectSourceDiagnostics(ZC_ASSERT_NONNULL(sourceKey),
                                        parsed.lease().capability().facts(),
                                        parsed.lease().capability().provenance(),
                                        diagnostics::DiagnosticIncidentProducer::Source)) {
      return false;
    }
    auto materializedSnapshot = identity::ImmutableSourceSnapshot::from(
        ZC_ASSERT_NONNULL(sourceKey).clone(),
        zc::heapArray(impl->workspace.sourceManager->getEntireTextForBuffer(entry.value)));
    if (materializedSnapshot == zc::none) { return false; }
    auto verified = binder::ParsedModuleVerifier::verifyQueryResult(
        impl->contextBrand, ZC_ASSERT_NONNULL(materializedSnapshot), ZC_ASSERT_NONNULL(sourceKey),
        *impl->workspace.sourceManager, entry.value, parsed.lease().capability().clone());
    if (!verified.is<binder::VerifiedParsedModule>()) {
      return reject(binder::ModuleGraphIncidentKind::VerificationFailed,
                    binder::ModuleGraphIncidentProducer::Session);
    }
    impl->frontend.parsedModules.add(
        ParsedModuleRecord(entry.value, zc::mv(verified.get<binder::VerifiedParsedModule>())));
  }
  impl->frontend.verifiedParsedSyntax = true;

  if (impl->compilerOpts.emission.outputType ==
      basic::CompilerOptions::EmissionOptions::OutputType::AST) {
    return !impl->diagnosticCollector.hasErrors();
  }

  if (impl->diagnosticCollector.hasErrors() || !impl->internModuleIdentities() ||
      !impl->stageMaterializedModuleGraphInputs()) {
    return false;
  }
  const auto identityAdmissionSnapshot = impl->queryDatabase.snapshot();
  for (const auto& binding : impl->workspace.moduleKeys) {
    for (const auto& candidate : impl->frontend.parsedModules) {
      if (candidate.buffer() != binding.buffer) continue;
      if (!impl->collectSemanticDiagnostics(
              binder::projectExternBlockExports(candidate.parsedModule(), binding.key),
              diagnostics::DiagnosticIncidentProducer::Binder) ||
          impl->diagnosticCollector.hasErrors())
        return false;
      break;
    }
    auto moduleKey =
        workspace::incremental_binding_query::StableModuleQueryKey::fromVerified(binding.key);
    if (moduleKey == zc::none) {
      return reject(binder::ModuleGraphIncidentKind::VerificationFailed,
                    binder::ModuleGraphIncidentProducer::Session);
    }
    auto admission =
        identityAdmissionSnapshot
            .getCapability<workspace::incremental_binding_query::StableIdentityAdmissionQuery>(
                zc::mv(ZC_ASSERT_NONNULL(moduleKey)));
    if (admission.isSourceRejected()) {
      auto siteKey =
          workspace::incremental_binding_query::StableModuleQueryKey::fromVerified(binding.key);
      if (siteKey == zc::none) {
        return reject(binder::ModuleGraphIncidentKind::VerificationFailed,
                      binder::ModuleGraphIncidentProducer::Session);
      }
      auto sites = identityAdmissionSnapshot.getCapability<
          workspace::incremental_binding_query::IdentitySyntaxSiteInventoryQuery>(
          zc::mv(ZC_ASSERT_NONNULL(siteKey)));
      zc::Maybe<const binder::VerifiedParsedModule&> parsed;
      for (const auto& candidate : impl->frontend.parsedModules) {
        if (candidate.buffer() != binding.buffer) { continue; }
        if (parsed != zc::none) {
          return reject(binder::ModuleGraphIncidentKind::DuplicateCanonicalIdentity,
                        binder::ModuleGraphIncidentProducer::Session);
        }
        parsed = candidate.parsedModule();
      }
      if (!sites.isPublished() || parsed == zc::none ||
          !impl->collectSemanticDiagnostics(
              binder::projectIdentityAdmissionSourceDiagnostics(admission.diagnostics().values(),
                                                                sites.lease().capability(),
                                                                ZC_ASSERT_NONNULL(parsed).syntax()),
              diagnostics::DiagnosticIncidentProducer::Binder)) {
        return reject(binder::ModuleGraphIncidentKind::MaterializationFailed,
                      binder::ModuleGraphIncidentProducer::DiagnosticMaterializer);
      }
      return false;
    }
    if (!admission.isPublished()) {
      return reject(binder::ModuleGraphIncidentKind::QueryContractViolation,
                    binder::ModuleGraphIncidentProducer::QueryRuntime);
    }
  }
  if (impl->workspace.stagedCompilationRoots == zc::none) { return false; }
  const auto authorityStagingSnapshot = impl->queryDatabase.snapshot();
  const auto expectedPreviousRevision = authorityStagingSnapshot.revision();
  const workspace::incremental_binding_query::ContextualIdentityAuthorityInputLedger
      priorAuthorityInputs;
  auto authorityTransaction =
      workspace::incremental_binding_query::ContextualIdentityAuthorityInputTransaction::prepare(
          authorityStagingSnapshot, expectedPreviousRevision,
          ZC_ASSERT_NONNULL(impl->workspace.stagedCompilationRoots), priorAuthorityInputs);
  if (authorityTransaction == zc::none) { return false; }
  auto authorityCommit = ZC_ASSERT_NONNULL(authorityTransaction).commit(impl->queryDatabase);
  if (!authorityCommit.isCommitted()) { return false; }
  if (!impl->verifyCompilationSnapshot()) { return false; }
  impl->frontend.parsedModules.clear();
  return !impl->diagnosticCollector.hasErrors();
}

bool CompilerSession::bindSources() {
  if (!impl->incidents.empty() || impl->diagnosticCollector.hasErrors()) { return false; }
  if (impl->workspace.packageRequest == zc::none) { return true; }
  const auto reject = [&](binder::ModuleGraphIncidentKind kind) {
    return impl->rejectModuleGraph(binder::ModuleGraphIncidentPhase::Binding, kind,
                                   binder::ModuleGraphIncidentProducer::Session);
  };
  auto authority = materializeCheckerIdentityAuthority();
  if (authority == zc::none) {
    return reject(binder::ModuleGraphIncidentKind::MissingRequiredState);
  }
  if (ZC_REQUIRE_NONNULL(authority).modules().size() == 0) {
    return reject(binder::ModuleGraphIncidentKind::InvalidBindingHandoff);
  }
  for (const auto& module : ZC_REQUIRE_NONNULL(authority).modules()) {
    if (!impl->collectSemanticDiagnostics(
            binder::projectBindingSourceDiagnostics(module.bindings(), module.parsedModule()),
            diagnostics::DiagnosticIncidentProducer::Binder)) {
      return false;
    }
  }
  return !impl->diagnosticCollector.hasErrors();
}
bool CompilerSession::checkSources() { return impl->frontend.check(*this); }

bool CompilerSession::Impl::FrontendPipeline::check(CompilerSession& session) {
  auto& impl = session.impl;
  if (!impl->incidents.empty() || impl->diagnosticCollector.hasErrors() ||
      !impl->frontend.checkerFailures.empty() || !impl->backend.irCapabilityFailureGroups.empty() ||
      !impl->backend.irIdentityInvariantFailures.empty()) {
    return false;
  }
  if (impl->workspace.packageRequest == zc::none) { return true; }
  if (impl->semanticTypeStore.get() == nullptr || impl->factStoreBrands == zc::none) {
    return false;
  }
  if (impl->frontend.verifiedCheckedSources) { return true; }
  if (!impl->frontend.signatureFacts.empty() || !impl->frontend.importedSignatureViews.empty() ||
      !impl->frontend.moduleInterfaces.empty() ||
      impl->frontend.checkerIdentityAuthority != zc::none ||
      impl->frontend.coherenceView != zc::none ||
      impl->frontend.checkedFactsRepository.get() != nullptr ||
      !impl->frontend.checkedEvidence.empty() || !impl->frontend.dispatchFacts.empty() ||
      impl->frontend.borrowEvidenceRepository.get() != nullptr ||
      !impl->backend.products.hirModules.empty() ||
      !impl->backend.products.ownershipCheckedMirModules.empty() ||
      !impl->backend.products.monoInstanceSets.empty()) {
    return false;
  }

  if (impl->frontend.compilationSnapshot == zc::none) { return false; }
  const auto& finalSnapshot = ZC_ASSERT_NONNULL(impl->frontend.compilationSnapshot);
  auto graphDemand =
      finalSnapshot.getCapability<workspace::module_graph_query::MaterializeModuleGraph>(
          finalSnapshot.contextRoots());
  if (!graphDemand.isPublished()) { return false; }

  auto checkerAuthority = session.materializeCheckerIdentityAuthority();
  if (checkerAuthority == zc::none) { return false; }
  const auto& retainedCheckerAuthority = ZC_ASSERT_NONNULL(checkerAuthority);
  const auto boundModules = retainedCheckerAuthority.modules();
  if (boundModules.size() == 0) {
    impl->frontend.verifiedCheckedSources = true;
    return true;
  }

  const auto rejectDispatch = [&](identity::ModuleId module,
                                  checker::dispatch::DispatchFactsInvariantRejected&& rejected) {
    auto projected = checker::CheckerDiagnosticProjector::projectAll(rejected.failures.asPtr());
    ZC_REQUIRE(projected != zc::none && impl->incidents.merge(ZC_ASSERT_NONNULL(projected)),
               "dispatch incident projection must fit the registered inventory");
    return false;
  };
  zc::Vector<ownership::AdmittedBoundModule> checkerModules(boundModules.size());
  for (const auto& boundModule : boundModules) {
    const auto module = boundModule.module();
    auto admission = ownership::SurfaceAdmissionBuilder::admit(boundModule.retain());
    if (admission.is<ownership::SurfaceSourceRejected>()) {
      if (!impl->collectSemanticDiagnostics(
              ownership::projectSurfaceSourceFailures(
                  module, retainedCheckerAuthority,
                  admission.get<ownership::SurfaceSourceRejected>().failures()),
              diagnostics::DiagnosticIncidentProducer::Ownership)) {
        return false;
      }
      return false;
    }
    checkerModules.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
  }

  zc::Maybe<checker::signature::VerifiedMarkerShapeInventory> stagedMarkerShapes;
  zc::Maybe<checker::signature::VerifiedMarkerPolicyRegistry> stagedMarkerPolicies;
  zc::Maybe<checker::core::VerifiedCoreStandardMarkerAuthority> stagedStandardMarkerAuthority;
  zc::Vector<checker::signature::VerifiedSignatureFacts> stagedSignatureFacts;
  zc::Vector<zc::Maybe<checker::ModuleInitializationAnalysis>> stagedInitializationAnalyses;
  stagedInitializationAnalyses.resize(checkerModules.size());
  zc::Vector<checker::cross_module::ImportedSignatureView> stagedImportedSignatureViews;
  zc::Vector<interface::VerifiedModuleInterface> stagedModuleInterfaces;
  zc::Maybe<checker::coherence::FrozenCoherenceView> stagedCoherenceView;
  auto stagedCheckedFactsRepository =
      zc::heap<checker::checked::CheckedFactsRepository>(impl->contextBrand);
  zc::Vector<checker::checked::CheckedEvidenceLease> stagedCheckedEvidence;
  zc::Vector<checker::dispatch::VerifiedDispatchFacts> stagedDispatchFacts;
  zc::Vector<checker::body::VerifiedBodyFactRequirementInventory> stagedBodyRequirements;
  zc::Own<interface::borrow_evidence::BorrowEvidenceRepository> stagedBorrowEvidenceRepository;
  zc::Vector<size_t> checkerFactModuleIndices;
  zc::Vector<size_t> checkerFactIndexByModule;
  zc::Vector<size_t> ordinaryBoundModuleIndices;

  const auto& materializedGraph = retainedCheckerAuthority.graphLease().capability();
  const auto& materializedGraphWitness = materializedGraph.witness();
  if (materializedGraphWitness.scc().hasCycle(materializedGraphWitness.graph())) { return false; }
  checkerFactModuleIndices.reserve(checkerModules.size());
  checkerFactIndexByModule.reserve(checkerModules.size());
  for (size_t index = 0; index < checkerModules.size(); ++index) {
    checkerFactIndexByModule.add(checkerModules.size());
  }
  for (const auto& component : materializedGraphWitness.scc().components()) {
    if (component.modules().size() != 1 || component.cyclic()) { return false; }
    zc::Maybe<size_t> moduleIndex;
    for (size_t index = 0; index < materializedGraph.modules().size(); ++index) {
      if (materializedGraph.modules()[index].key() != component.modules()[0]) { continue; }
      if (moduleIndex != zc::none) { return false; }
      moduleIndex = index;
    }
    if (moduleIndex == zc::none || ZC_ASSERT_NONNULL(moduleIndex) >= checkerModules.size() ||
        checkerFactIndexByModule[ZC_ASSERT_NONNULL(moduleIndex)] != checkerModules.size()) {
      return false;
    }
    checkerFactIndexByModule[ZC_ASSERT_NONNULL(moduleIndex)] = checkerFactModuleIndices.size();
    checkerFactModuleIndices.add(ZC_ASSERT_NONNULL(moduleIndex));
  }
  if (checkerFactModuleIndices.size() != checkerModules.size()) { return false; }

  ordinaryBoundModuleIndices.reserve(checkerModules.size());
  for (const auto index : checkerFactModuleIndices) {
    const auto& boundModule = checkerModules[index];
    auto crate = retainedCheckerAuthority.crate(boundModule.crate());
    if (crate == zc::none) {
      return impl->rejectOne(boundModule.module(),
                             checker::signature::CheckerInvariantKind::InputReceiptMismatch,
                             checker::signature::CheckerInvariantStage::Signature, 0);
    }
    if (ZC_ASSERT_NONNULL(crate).key().unit().kind() ==
        identity::CompilationUnitKind::UserPackage) {
      ordinaryBoundModuleIndices.add(index);
    }
  }
  if (ordinaryBoundModuleIndices.empty()) {
    impl->frontend.verifiedCheckedSources = true;
    return true;
  }
  const auto ordinaryDiagnosticModule = checkerModules[ordinaryBoundModuleIndices[0]].module();

  if (retainedCheckerAuthority.semanticContext() == impl->contextBrand) {
    const auto& checkerAuthority = retainedCheckerAuthority;
    const auto& fingerprint = checkerAuthority.fingerprint();

    // User-source heritage validation before the context-wide marker build.
    // The marker builder has no source-failure channel, so every user-writable
    // malformed heritage clause must be rejected through the signature
    // projector here; toolchain/core modules stay on the invariant rail.
    for (const auto moduleIndex : ordinaryBoundModuleIndices) {
      const auto& boundModule = checkerModules[moduleIndex];
      auto heritageResult =
          checker::signature::InterfaceHeritageValidator::validate(boundModule, checkerAuthority);
      if (heritageResult.is<checker::signature::SignatureFactsInvariantRejected>()) {
        auto rejected =
            zc::mv(heritageResult).get<checker::signature::SignatureFactsInvariantRejected>();
        return impl->rejectChecker(boundModule.module(), zc::mv(rejected.failures));
      }
      auto& validatedHeritage =
          heritageResult.get<checker::signature::ValidatedInterfaceHeritage>();
      if (!validatedHeritage.failures.empty()) {
        checker::signature::SignatureFactsSourceRejected sourceRejected{
            zc::mv(validatedHeritage.failures), {}};
        if (!impl->collectSemanticDiagnostics(checker::projectSignatureSourceDiagnostics(
                                                  boundModule, retainedCheckerAuthority,
                                                  *impl->semanticTypeStore, sourceRejected),
                                              diagnostics::DiagnosticIncidentProducer::Checker)) {
          return false;
        }
        return false;
      }
    }

    zc::Vector<checker::signature::MarkerShapeModuleInput> markerInputs(checkerModules.size());
    for (const auto& boundModule : checkerModules) {
      markerInputs.add(checker::signature::MarkerShapeModuleInput{boundModule});
    }
    auto shapeResult = checker::signature::MarkerShapeInventoryBuilder::build(
        impl->contextBrand, fingerprint, ordinaryDiagnosticModule, markerInputs.asPtr(),
        checkerAuthority);
    if (!shapeResult.is<checker::signature::VerifiedMarkerShapeInventory>()) {
      auto rejected =
          zc::mv(shapeResult).get<checker::signature::SignatureFactsInvariantRejected>();
      return impl->rejectChecker(ordinaryDiagnosticModule, zc::mv(rejected.failures));
    }
    stagedMarkerShapes =
        zc::mv(shapeResult).get<checker::signature::VerifiedMarkerShapeInventory>();

    // Phase 1: build an explicit-only marker policy registry for core modules.
    // Core's empty marker interfaces carry no Copy obligations, so the checker
    // can verify core without lang items. After core's interfaces are published,
    // Copy and Linear are discovered by name and the real policy is built.
    {
      auto explicitConfiguration = checker::signature::MarkerPolicyConfiguration::explicitOnly();
      zc::Vector<identity::ModuleId> noAuthorizedModules;
      auto policyResult = checker::signature::MarkerPolicyRegistryBuilder::build(
          ordinaryDiagnosticModule, explicitConfiguration, ZC_ASSERT_NONNULL(stagedMarkerShapes),
          noAuthorizedModules.asPtr(), checkerAuthority);
      if (!policyResult.is<checker::signature::VerifiedMarkerPolicyRegistry>()) {
        auto rejected =
            zc::mv(policyResult).get<checker::signature::SignatureFactsInvariantRejected>();
        return impl->rejectChecker(ordinaryDiagnosticModule, zc::mv(rejected.failures));
      }
      stagedMarkerPolicies =
          zc::mv(policyResult).get<checker::signature::VerifiedMarkerPolicyRegistry>();
    }

    // Split SCC-ordered modules into core (toolchain) and user (package) phases.
    zc::Vector<size_t> coreModuleIndices;
    zc::Vector<size_t> userModuleIndices;
    for (const auto moduleIndex : checkerFactModuleIndices) {
      const auto& boundModule = checkerModules[moduleIndex];
      auto crate = retainedCheckerAuthority.crate(boundModule.crate());
      if (crate == zc::none) {
        return impl->rejectOne(boundModule.module(),
                               checker::signature::CheckerInvariantKind::InputReceiptMismatch,
                               checker::signature::CheckerInvariantStage::Signature, 0);
      }
      if (ZC_ASSERT_NONNULL(crate).key().unit().kind() ==
          identity::CompilationUnitKind::UserPackage) {
        userModuleIndices.add(moduleIndex);
      } else {
        coreModuleIndices.add(moduleIndex);
      }
    }

    // Phase 1: signature facts, imported views, and module interfaces for core.
    // Uses temporary vectors because the real policy is not yet available;
    // core's interfaces are only needed to discover Copy and Linear by name.
    zc::Vector<checker::signature::VerifiedSignatureFacts> phaseOneSignatureFacts;
    zc::Vector<checker::cross_module::ImportedSignatureView> phaseOneImportedViews;
    zc::Vector<interface::VerifiedModuleInterface> phaseOneInterfaces;
    for (const auto moduleIndex : coreModuleIndices) {
      const auto& boundView = checkerModules[moduleIndex];
      ZC_IF_SOME(shapes, stagedMarkerShapes) {
        ZC_IF_SOME(policies, stagedMarkerPolicies) {
          auto signatureResult = checker::signature::SignatureFactsBuilder::build(
              checker::signature::SignatureFactsBuildInput{boundView, *impl->semanticTypeStore,
                                                           shapes, policies, checkerAuthority});
          if (signatureResult.is<checker::signature::SignatureFactsSourceRejected>()) {
            if (!impl->collectSemanticDiagnostics(
                    checker::projectSignatureSourceDiagnostics(
                        boundView, retainedCheckerAuthority, *impl->semanticTypeStore,
                        signatureResult.get<checker::signature::SignatureFactsSourceRejected>()),
                    diagnostics::DiagnosticIncidentProducer::Checker)) {
              return false;
            }
            return false;
          }
          if (signatureResult.is<checker::signature::SignatureFactsInvariantRejected>()) {
            auto rejected =
                zc::mv(signatureResult).get<checker::signature::SignatureFactsInvariantRejected>();
            return impl->rejectChecker(boundView.module(), zc::mv(rejected.failures));
          }
          phaseOneSignatureFacts.add(
              zc::mv(signatureResult).get<checker::signature::VerifiedSignatureFacts>());

          zc::Vector<interface::VerifiedInterfaceSource> interfaceSources(
              phaseOneInterfaces.size());
          for (size_t index = 0; index < phaseOneInterfaces.size(); ++index) {
            interfaceSources.add(interface::VerifiedInterfaceSource{phaseOneInterfaces[index]});
          }
          auto imported = interface::ImportedSignatureViewProjector::build(
              boundView, interfaceSources.asPtr(), *impl->semanticTypeStore, checkerAuthority);
          if (imported == zc::none) {
            return impl->rejectOne(boundView.module(),
                                   checker::signature::CheckerInvariantKind::ViewMismatch,
                                   checker::signature::CheckerInvariantStage::Signature, 0);
          }
          ZC_IF_SOME(view, imported) { phaseOneImportedViews.add(zc::mv(view)); }
          const auto& signatures = phaseOneSignatureFacts.back();
          const auto& importedView = phaseOneImportedViews.back();
          auto borrowResult = checker::borrow::BorrowInterfaceBuilder::build(
              checker::borrow::BorrowInterfaceBuildInput{
                  impl->contextBrand, fingerprint, boundView.module(), signatures.revision(),
                  importedView.revision(), signatures.signatures(),
                  zc::ArrayPtr<const checker::signature::SemanticSignature>(),
                  retainedCheckerAuthority, *impl->semanticTypeStore, &importedView});
          if (borrowResult.is<checker::borrow::BorrowInterfaceSourceRejected>()) {
            if (!impl->collectSemanticDiagnostics(
                    checker::borrow::projectBorrowSignatureFailures(
                        retainedCheckerAuthority,
                        borrowResult.get<checker::borrow::BorrowInterfaceSourceRejected>()
                            .failures.asPtr()),
                    diagnostics::DiagnosticIncidentProducer::Checker)) {
              return false;
            }
            return false;
          }
          if (borrowResult.is<checker::borrow::BorrowInterfaceInvariantRejected>()) {
            auto rejected =
                zc::mv(borrowResult).get<checker::borrow::BorrowInterfaceInvariantRejected>();
            return impl->rejectChecker(boundView.module(), zc::mv(rejected.failures));
          }
          auto interfaceResult =
              interface::ModuleInterfaceVerifier::build(interface::ModuleInterfaceBuildInput{
                  boundView, signatures, importedView, policies,
                  zc::mv(borrowResult).get<checker::borrow::VerifiedBorrowInterfaceSurface>(),
                  *impl->semanticTypeStore, checkerAuthority});
          if (!interfaceResult.is<interface::VerifiedModuleInterface>()) {
            auto rejected =
                zc::mv(interfaceResult).get<interface::ModuleInterfaceInvariantRejected>();
            auto projected = interface::ModuleInterfaceDiagnosticProjector::projectAll(
                rejected.failures.asPtr());
            ZC_REQUIRE(projected != zc::none && impl->incidents.merge(ZC_ASSERT_NONNULL(projected)),
                       "module interface incident projection must fit the registered inventory");
            return false;
          }
          phaseOneInterfaces.add(zc::mv(interfaceResult).get<interface::VerifiedModuleInterface>());
        }
      }
    }

    // Phase 2: discover Copy, Linear, Send, and Sync by name in core's checked
    // interfaces, then build the standard marker authority and the real policy
    // registry.
    zc::Maybe<identity::DefId> copyDefId;
    zc::Maybe<identity::DefId> linearDefId;
    zc::Maybe<identity::DefId> sendDefId;
    zc::Maybe<identity::DefId> syncDefId;
    for (const auto& interface : phaseOneInterfaces) {
      for (const auto& binding : interface.exportedBindings()) {
        if (binding.name.nameSpace() != binder::Namespace::Type) { continue; }
        if (binding.bindingIdentity.value().is<binder::DefinitionBindingTarget>()) {
          const auto& defId =
              binding.bindingIdentity.value().get<binder::DefinitionBindingTarget>().definition;
          if (binding.name.name().text() == "Copy"_zc) {
            copyDefId = defId;
          } else if (binding.name.name().text() == "Linear"_zc) {
            linearDefId = defId;
          } else if (binding.name.name().text() == "Send"_zc) {
            sendDefId = defId;
          } else if (binding.name.name().text() == "Sync"_zc) {
            syncDefId = defId;
          }
        }
      }
    }
    if (copyDefId == zc::none || linearDefId == zc::none || sendDefId == zc::none ||
        syncDefId == zc::none) {
      return impl->recordCoreIncident(core::CoreSessionInvariantKind::CoreMarkerNotFound);
    }
    auto copyDefinition = checkerAuthority.definition(ZC_ASSERT_NONNULL(copyDefId));
    auto linearDefinition = checkerAuthority.definition(ZC_ASSERT_NONNULL(linearDefId));
    auto sendDefinition = checkerAuthority.definition(ZC_ASSERT_NONNULL(sendDefId));
    auto syncDefinition = checkerAuthority.definition(ZC_ASSERT_NONNULL(syncDefId));
    if (copyDefinition == zc::none || linearDefinition == zc::none || sendDefinition == zc::none ||
        syncDefinition == zc::none) {
      return impl->recordCoreIncident(core::CoreSessionInvariantKind::CoreMarkerNotFound);
    }
    zc::Vector<checker::core::CoreStandardMarkerBinding> standardMarkerBindings(4);
    standardMarkerBindings.add(checker::core::CoreStandardMarkerBinding{
        source::core::CoreSemanticRole::Copy, ZC_ASSERT_NONNULL(copyDefId),
        ZC_ASSERT_NONNULL(copyDefinition).key().clone()});
    standardMarkerBindings.add(checker::core::CoreStandardMarkerBinding{
        source::core::CoreSemanticRole::Linear, ZC_ASSERT_NONNULL(linearDefId),
        ZC_ASSERT_NONNULL(linearDefinition).key().clone()});
    standardMarkerBindings.add(checker::core::CoreStandardMarkerBinding{
        source::core::CoreSemanticRole::Send, ZC_ASSERT_NONNULL(sendDefId),
        ZC_ASSERT_NONNULL(sendDefinition).key().clone()});
    standardMarkerBindings.add(checker::core::CoreStandardMarkerBinding{
        source::core::CoreSemanticRole::Sync, ZC_ASSERT_NONNULL(syncDefId),
        ZC_ASSERT_NONNULL(syncDefinition).key().clone()});
    stagedStandardMarkerAuthority = checker::core::VerifiedCoreStandardMarkerAuthority::from(
        impl->contextBrand, fingerprint.clone(), zc::mv(standardMarkerBindings));
    if (stagedStandardMarkerAuthority == zc::none) {
      return impl->recordCoreIncident(core::CoreSessionInvariantKind::CoreAuthorityRejected);
    }

    // Build the real marker policy configuration from the policy template and
    // the resolved standard-marker definitions.
    zc::Maybe<source::core::CoreStandardMarkerPolicyTemplate> policyTemplate =
        source::core::initialCoreMarkerPolicyTemplate();
    if (policyTemplate == zc::none) { return false; }
    auto markerConfiguration = checker::core::buildMarkerPolicyConfiguration(
        ZC_ASSERT_NONNULL(policyTemplate), ZC_ASSERT_NONNULL(stagedStandardMarkerAuthority));
    if (markerConfiguration == zc::none) { return false; }

    zc::Vector<identity::ModuleId> authorizedPreludeModules;
    const auto addAuthorizedModule = [&](identity::ModuleId module) {
      for (const auto authorized : authorizedPreludeModules) {
        if (authorized == module) return;
      }
      authorizedPreludeModules.add(module);
    };
    for (const auto& edge : materializedGraph.requestEdges()) {
      if (edge.request().dependencyKind() != identity::ModuleDependencyKind::Prelude) { continue; }
      addAuthorizedModule(edge.dependency());
    }
    {
      const auto& authority = ZC_ASSERT_NONNULL(stagedStandardMarkerAuthority);
      for (const auto role :
           {source::core::CoreSemanticRole::Copy, source::core::CoreSemanticRole::Linear,
            source::core::CoreSemanticRole::Send, source::core::CoreSemanticRole::Sync}) {
        const auto definition = checkerAuthority.definition(authority.definition(role));
        if (definition == zc::none) { continue; }
        const auto owner = checkerAuthority.module(ZC_ASSERT_NONNULL(definition).record().module());
        if (owner != zc::none) { addAuthorizedModule(ZC_ASSERT_NONNULL(owner).handle()); }
      }
    }
    {
      auto policyResult = checker::signature::MarkerPolicyRegistryBuilder::build(
          ordinaryDiagnosticModule, ZC_ASSERT_NONNULL(markerConfiguration),
          ZC_ASSERT_NONNULL(stagedMarkerShapes), authorizedPreludeModules.asPtr(),
          checkerAuthority);
      if (!policyResult.is<checker::signature::VerifiedMarkerPolicyRegistry>()) {
        auto rejected =
            zc::mv(policyResult).get<checker::signature::SignatureFactsInvariantRejected>();
        return impl->rejectChecker(ordinaryDiagnosticModule, zc::mv(rejected.failures));
      }
      stagedMarkerPolicies =
          zc::mv(policyResult).get<checker::signature::VerifiedMarkerPolicyRegistry>();
    }

    // Phase 2: signature facts, imported views, and module interfaces for ALL
    // modules with the real marker policy. Core modules were already checked
    // with the explicit-only policy to discover Copy and Linear; those results
    // were temporary. Now all modules are re-checked with the real policy so
    // that coherence sees a uniform policy revision across every module.
    //
    // One session-scoped intrinsic role registry is shared by every module
    // build so a role occupied in two different modules is a conflict rather
    // than admitted independently by per-module tables.
    // Reuse the session-scoped registry; reset so a re-run does not retain
    // role occupations from the previous compilation.
    impl->frontend.intrinsicRoleRegistry.reset();
    auto& intrinsicRoleRegistry = impl->frontend.intrinsicRoleRegistry;
    auto requestedRootCrates = impl->requestedRootCrateKeys();
    for (const auto moduleIndex : checkerFactModuleIndices) {
      const auto& boundView = checkerModules[moduleIndex];
      bool rootCrate = requestedRootCrates.empty();
      auto crateEntry = checkerAuthority.crate(boundView.crate());
      if (crateEntry != zc::none) {
        const auto crateBytes = ZC_ASSERT_NONNULL(crateEntry).key().encode();
        for (const auto& rootCrateKey : requestedRootCrates) {
          if (rootCrateKey.encode().asPtr() == crateBytes.asPtr()) {
            rootCrate = true;
            break;
          }
        }
      }
      if (!impl->stageModuleInitializationAnalysis(boundView, checkerAuthority, rootCrate,
                                                   stagedInitializationAnalyses[moduleIndex]))
        return false;
      ZC_IF_SOME(shapes, stagedMarkerShapes) {
        ZC_IF_SOME(policies, stagedMarkerPolicies) {
          // Build this module's imported view before its signature facts. The
          // module graph is SCC-ordered, so every imported dependency's
          // interface is already staged, and the view is built from exactly the
          // same interface set as after the facts, so it is byte-identical. The
          // signature builder treats a null view as "no imported fallback", so
          // threading it changes no existing diagnostic; it only makes the view
          // available for the task-handle signature resolution.
          zc::Vector<interface::VerifiedInterfaceSource> interfaceSources(
              stagedModuleInterfaces.size());
          for (size_t index = 0; index < stagedModuleInterfaces.size(); ++index) {
            interfaceSources.add(interface::VerifiedInterfaceSource{stagedModuleInterfaces[index]});
          }
          auto imported = interface::ImportedSignatureViewProjector::build(
              boundView, interfaceSources.asPtr(), *impl->semanticTypeStore, checkerAuthority);
          if (imported == zc::none) {
            return impl->rejectOne(boundView.module(),
                                   checker::signature::CheckerInvariantKind::ViewMismatch,
                                   checker::signature::CheckerInvariantStage::Signature, 0);
          }
          ZC_IF_SOME(view, imported) { stagedImportedSignatureViews.add(zc::mv(view)); }
          const auto& importedViewForFacts = stagedImportedSignatureViews.back();
          auto signatureResult = checker::signature::SignatureFactsBuilder::build(
              checker::signature::SignatureFactsBuildInput{
                  boundView, *impl->semanticTypeStore, shapes, policies, checkerAuthority,
                  &intrinsicRoleRegistry, &importedViewForFacts, ZC_ASSERT_NONNULL(copyDefId),
                  ZC_ASSERT_NONNULL(linearDefId)});
          if (signatureResult.is<checker::signature::SignatureFactsSourceRejected>()) {
            if (!impl->collectSemanticDiagnostics(
                    checker::projectSignatureSourceDiagnostics(
                        boundView, retainedCheckerAuthority, *impl->semanticTypeStore,
                        signatureResult.get<checker::signature::SignatureFactsSourceRejected>()),
                    diagnostics::DiagnosticIncidentProducer::Checker)) {
              return false;
            }
            return false;
          }
          if (signatureResult.is<checker::signature::SignatureFactsInvariantRejected>()) {
            auto rejected =
                zc::mv(signatureResult).get<checker::signature::SignatureFactsInvariantRejected>();
            return impl->rejectChecker(boundView.module(), zc::mv(rejected.failures));
          }
          stagedSignatureFacts.add(
              zc::mv(signatureResult).get<checker::signature::VerifiedSignatureFacts>());

          const auto& signatures = stagedSignatureFacts.back();
          const auto& importedView = stagedImportedSignatureViews.back();
          auto borrowResult = checker::borrow::BorrowInterfaceBuilder::build(
              checker::borrow::BorrowInterfaceBuildInput{
                  impl->contextBrand, fingerprint, boundView.module(), signatures.revision(),
                  importedView.revision(), signatures.signatures(),
                  zc::ArrayPtr<const checker::signature::SemanticSignature>(),
                  retainedCheckerAuthority, *impl->semanticTypeStore, &importedView});
          if (borrowResult.is<checker::borrow::BorrowInterfaceSourceRejected>()) {
            if (!impl->collectSemanticDiagnostics(
                    checker::borrow::projectBorrowSignatureFailures(
                        retainedCheckerAuthority,
                        borrowResult.get<checker::borrow::BorrowInterfaceSourceRejected>()
                            .failures.asPtr()),
                    diagnostics::DiagnosticIncidentProducer::Checker)) {
              return false;
            }
            return false;
          }
          if (borrowResult.is<checker::borrow::BorrowInterfaceInvariantRejected>()) {
            auto rejected =
                zc::mv(borrowResult).get<checker::borrow::BorrowInterfaceInvariantRejected>();
            return impl->rejectChecker(boundView.module(), zc::mv(rejected.failures));
          }
          auto interfaceResult =
              interface::ModuleInterfaceVerifier::build(interface::ModuleInterfaceBuildInput{
                  boundView, signatures, importedView, policies,
                  zc::mv(borrowResult).get<checker::borrow::VerifiedBorrowInterfaceSurface>(),
                  *impl->semanticTypeStore, checkerAuthority});
          if (!interfaceResult.is<interface::VerifiedModuleInterface>()) {
            auto rejected =
                zc::mv(interfaceResult).get<interface::ModuleInterfaceInvariantRejected>();
            auto projected = interface::ModuleInterfaceDiagnosticProjector::projectAll(
                rejected.failures.asPtr());
            ZC_REQUIRE(projected != zc::none && impl->incidents.merge(ZC_ASSERT_NONNULL(projected)),
                       "module interface incident projection must fit the registered inventory");
            return false;
          }
          stagedModuleInterfaces.add(
              zc::mv(interfaceResult).get<interface::VerifiedModuleInterface>());
        }
      }
    }

    if (stagedSignatureFacts.size() != checkerModules.size() ||
        stagedImportedSignatureViews.size() != checkerModules.size() ||
        stagedModuleInterfaces.size() != checkerModules.size()) {
      return impl->rejectOne(ordinaryDiagnosticModule,
                             checker::signature::CheckerInvariantKind::MissingRequiredFact,
                             checker::signature::CheckerInvariantStage::Signature, 0);
    }

    const auto buildCoherence = [&]() -> checker::coherence::CoherenceBuildResult {
      ZC_IF_SOME(policies, stagedMarkerPolicies) {
        return interface::CoherenceBuilder::build(
            interface::CoherenceBuildInput{impl->contextBrand, fingerprint, policies,
                                           stagedModuleInterfaces.asPtr(), checkerAuthority});
      }
      ZC_UNREACHABLE
    };
    auto coherenceResult = buildCoherence();
    if (coherenceResult.is<checker::coherence::CoherenceSourceRejected>()) {
      const auto& rejected = coherenceResult.get<checker::coherence::CoherenceSourceRejected>();
      for (const auto& failure : rejected.failures) {
        auto implementation = checkerAuthority.implementation(failure.primaryImpl);
        if (implementation == zc::none) {
          return impl->rejectOne(ordinaryDiagnosticModule,
                                 checker::signature::CheckerInvariantKind::InvalidFact,
                                 checker::signature::CheckerInvariantStage::Coherence, 0);
        }
        ZC_IF_SOME(implementationEntry, implementation) {
          auto module = checkerAuthority.module(implementationEntry.record().module());
          if (module == zc::none) {
            return impl->rejectOne(ordinaryDiagnosticModule,
                                   checker::signature::CheckerInvariantKind::InvalidFact,
                                   checker::signature::CheckerInvariantStage::Coherence, 0);
          }
          if (!impl->collectSemanticDiagnostics(
                  checker::projectCoherenceSourceFailure(retainedCheckerAuthority,
                                                         *impl->semanticTypeStore, failure),
                  diagnostics::DiagnosticIncidentProducer::Checker)) {
            return false;
          }
        }
      }
      return false;
    }
    if (coherenceResult.is<checker::coherence::CoherenceInvariantRejected>()) {
      auto rejected = zc::mv(coherenceResult).get<checker::coherence::CoherenceInvariantRejected>();
      return impl->rejectChecker(ordinaryDiagnosticModule, zc::mv(rejected.failures));
    }
    auto frozenCoherence = zc::mv(coherenceResult).get<checker::coherence::CoherenceFrozen>();
    if (!impl->collectSemanticDiagnostics(
            checker::projectSignatureAdvisories(ordinaryDiagnosticModule, retainedCheckerAuthority,
                                                frozenCoherence.advisories.asPtr()),
            diagnostics::DiagnosticIncidentProducer::Checker)) {
      return false;
    }
    stagedCoherenceView = zc::mv(frozenCoherence.view);

    ZC_IF_SOME(coherence, stagedCoherenceView) {
      ZC_IF_SOME(factStoreBrands, impl->factStoreBrands) {
        checker::body::BodyChecker bodyChecker;
        const auto& checkerAuthority = retainedCheckerAuthority;
        auto crateTaskCapableByIndex = checker::body::computeCrateTaskCapabilityByModule(
            checkerAuthority, checkerModules.asPtr(), checkerFactModuleIndices.asPtr(),
            stagedSignatureFacts.asPtr(), stagedImportedSignatureViews.asPtr(),
            *impl->semanticTypeStore, &impl->frontend.intrinsicRoleRegistry);
        for (const auto moduleIndex : checkerFactModuleIndices) {
          const auto& boundView = checkerModules[moduleIndex];
          const auto factIndex = checkerFactIndexByModule[moduleIndex];
          auto inventoryResult = checker::body::BodyFactRequirementInventoryBuilder::build(
              {boundView.boundModule(), checkerAuthority, *impl->semanticTypeStore,
               &stagedSignatureFacts[factIndex], &stagedImportedSignatureViews[factIndex],
               &impl->frontend.intrinsicRoleRegistry});
          if (!inventoryResult.is<checker::body::VerifiedBodyFactRequirementInventory>()) {
            auto rejected =
                zc::mv(inventoryResult).get<checker::checked::CheckedFactsInvariantRejected>();
            return impl->rejectChecker(boundView.module(), zc::mv(rejected.failures));
          }
          auto inventory =
              zc::mv(inventoryResult).get<checker::body::VerifiedBodyFactRequirementInventory>();
          auto dispatchInventoryResult = checker::dispatch::DispatchSiteInventoryBuilder::build(
              boundView.boundModule(), inventory);
          if (!dispatchInventoryResult.is<checker::dispatch::VerifiedDispatchSiteInventory>()) {
            auto rejected = zc::mv(dispatchInventoryResult)
                                .get<checker::dispatch::DispatchFactsInvariantRejected>();
            return rejectDispatch(boundView.module(), zc::mv(rejected));
          }
          auto dispatchInventory = zc::mv(dispatchInventoryResult)
                                       .get<checker::dispatch::VerifiedDispatchSiteInventory>();
          auto crate = checkerAuthority.crate(boundView.crate());
          if (crate == zc::none) {
            return impl->rejectOne(boundView.module(),
                                   checker::signature::CheckerInvariantKind::InputReceiptMismatch,
                                   checker::signature::CheckerInvariantStage::Body, 0);
          }
          ZC_IF_SOME(crateEntry, crate) {
            auto bodyResult = bodyChecker.check(
                checker::body::BodyCheckingInput{
                    boundView.boundModule().retain(), checkerAuthority,
                    ZC_ASSERT_NONNULL(stagedMarkerPolicies),
                    ZC_ASSERT_NONNULL(stagedStandardMarkerAuthority),
                    stagedSignatureFacts[factIndex], stagedImportedSignatureViews[factIndex],
                    coherence, *impl->semanticTypeStore, inventory,
                    crateEntry.key().semanticOptions(), &impl->frontend.intrinsicRoleRegistry,
                    checker::constant_evaluation::EvaluationLimits::defaults(),
                    crateTaskCapableByIndex[moduleIndex]},
                factStoreBrands);
            if (bodyResult.is<checker::body::BodyTypeAnnotationsRejected>()) {
              auto rejected = zc::mv(bodyResult).get<checker::body::BodyTypeAnnotationsRejected>();
              static_cast<void>(impl->collectSemanticDiagnostics(
                  checker::projectSignatureSourceDiagnostics(
                      boundView, retainedCheckerAuthority, *impl->semanticTypeStore,
                      checker::signature::SignatureFactsSourceRejected{zc::mv(rejected.failures),
                                                                       {}}),
                  diagnostics::DiagnosticIncidentProducer::Checker));
              return false;
            }
            if (bodyResult.is<checker::checked::CheckedFactsSourceRejected>()) {
              auto rejected =
                  zc::mv(bodyResult).get<checker::checked::CheckedFactsSourceRejected>();
              zc::Vector<identity::DefId> importedDefinitions;
              collectImportedDefinitions(stagedImportedSignatureViews[factIndex],
                                         importedDefinitions);
              zc::Vector<identity::ImplId> coherentImpls(coherence.implHeads().size());
              for (const auto& implementation : coherence.implHeads()) {
                coherentImpls.add(implementation.impl);
              }
              checker::checked::CheckedFactsVerificationInput rejectionInput{
                  impl->contextBrand,
                  fingerprint,
                  boundView.module(),
                  boundView.parsedModule().source(),
                  boundView.parsedModule().contentDigest(),
                  boundView.parsedModule().receipt(),
                  stagedSignatureFacts[factIndex].revision(),
                  stagedImportedSignatureViews[factIndex].revision(),
                  coherence.revision(),
                  crateEntry.key().semanticOptions(),
                  inventory.nodeRequirements(),
                  inventory.definitionRequirements(),
                  inventory.captureRequirements(),
                  importedDefinitions.asPtr(),
                  coherentImpls.asPtr(),
                  rejected.failures.asPtr(),
                  boundView.definitions().ownerLocalBindings(),
                  boundView.definitions().anonymousEntities(),
                  checkerAuthority,
                  *impl->semanticTypeStore};
              auto verifiedRejection =
                  checker::checked::CheckedFactsSourceRejectionVerifier::verify(zc::mv(rejected),
                                                                                rejectionInput);
              if (verifiedRejection.is<checker::checked::CheckedFactsInvariantRejected>()) {
                auto invariant = zc::mv(verifiedRejection)
                                     .get<checker::checked::CheckedFactsInvariantRejected>();
                return impl->rejectChecker(boundView.module(), zc::mv(invariant.failures));
              }
              const auto& verified =
                  verifiedRejection.get<checker::checked::CheckedFactsSourceRejected>();
              if (!impl->collectSemanticDiagnostics(
                      checker::projectCheckedFactsSourceFailures(
                          boundView, retainedCheckerAuthority, *impl->semanticTypeStore,
                          verified.failures.asPtr()),
                      diagnostics::DiagnosticIncidentProducer::Checker)) {
                return false;
              }
              return false;
            }
            if (bodyResult.is<checker::checked::CheckedFactsInvariantRejected>()) {
              auto rejected =
                  zc::mv(bodyResult).get<checker::checked::CheckedFactsInvariantRejected>();
              return impl->rejectChecker(boundView.module(), zc::mv(rejected.failures));
            }
            auto candidate = zc::mv(bodyResult).get<checker::checked::CheckedFactsCandidate>();
            zc::Vector<identity::DefId> importedDefinitions;
            collectImportedDefinitions(stagedImportedSignatureViews[factIndex],
                                       importedDefinitions);
            zc::Vector<identity::ImplId> coherentImpls(coherence.implHeads().size());
            for (const auto& implementation : coherence.implHeads()) {
              coherentImpls.add(implementation.impl);
            }
            checker::checked::CheckedFactsVerificationInput verificationInput{
                impl->contextBrand,
                fingerprint,
                boundView.module(),
                boundView.parsedModule().source(),
                boundView.parsedModule().contentDigest(),
                boundView.parsedModule().receipt(),
                stagedSignatureFacts[factIndex].revision(),
                stagedImportedSignatureViews[factIndex].revision(),
                coherence.revision(),
                crateEntry.key().semanticOptions(),
                inventory.nodeRequirements(),
                inventory.definitionRequirements(),
                inventory.captureRequirements(),
                importedDefinitions.asPtr(),
                coherentImpls.asPtr(),
                candidate.sourceFailures.asPtr(),
                boundView.definitions().ownerLocalBindings(),
                boundView.definitions().anonymousEntities(),
                checkerAuthority,
                *impl->semanticTypeStore};
            auto verified = checker::checked::CheckedFactsVerifier::verify(zc::mv(candidate),
                                                                           verificationInput);
            if (verified.is<checker::checked::CheckedFactsSourceRejected>()) {
              const auto& rejected = verified.get<checker::checked::CheckedFactsSourceRejected>();
              if (!impl->collectSemanticDiagnostics(
                      checker::projectCheckedFactsSourceFailures(
                          boundView, retainedCheckerAuthority, *impl->semanticTypeStore,
                          rejected.failures.asPtr()),
                      diagnostics::DiagnosticIncidentProducer::Checker)) {
                return false;
              }
              return false;
            }
            if (verified.is<checker::checked::CheckedFactsInvariantRejected>()) {
              auto rejected =
                  zc::mv(verified).get<checker::checked::CheckedFactsInvariantRejected>();
              return impl->rejectChecker(boundView.module(), zc::mv(rejected.failures));
            }
            auto adoption = stagedCheckedFactsRepository->adopt(
                zc::mv(verified).get<checker::checked::VerifiedCheckedFacts>());
            if (!adoption.is<checker::checked::CheckedEvidenceLease>()) {
              return impl->rejectOne(boundView.module(),
                                     checker::signature::CheckerInvariantKind::InvalidFact,
                                     checker::signature::CheckerInvariantStage::Verification, 0);
            }
            auto lease = zc::mv(adoption).get<checker::checked::CheckedEvidenceLease>();
            auto adoptedFacts = stagedCheckedFactsRepository->lookup(lease);
            if (adoptedFacts == zc::none) {
              return impl->rejectOne(boundView.module(),
                                     checker::signature::CheckerInvariantKind::InvalidFact,
                                     checker::signature::CheckerInvariantStage::Verification, 0);
            }
            ZC_IF_SOME(facts, adoptedFacts) {
              auto dispatchBuild = checker::dispatch::DispatchFactsBuilder::build(
                  dispatchInventory, fingerprint, lease, facts, checkerAuthority,
                  *impl->semanticTypeStore);
              if (!dispatchBuild.is<checker::dispatch::DispatchFactsCandidate>()) {
                auto rejected =
                    zc::mv(dispatchBuild).get<checker::dispatch::DispatchFactsInvariantRejected>();
                return rejectDispatch(boundView.module(), zc::mv(rejected));
              }
              auto dispatchVerification = checker::dispatch::DispatchFactsVerifier::verify(
                  zc::mv(dispatchBuild).get<checker::dispatch::DispatchFactsCandidate>(),
                  checker::dispatch::DispatchFactsVerificationInput{
                      fingerprint, boundView.module(), boundView.parsedModule().source(),
                      dispatchInventory.requirements(), dispatchInventory.nodeProjections(), lease,
                      facts, checkerAuthority, *impl->semanticTypeStore});
              if (!dispatchVerification.is<checker::dispatch::VerifiedDispatchFacts>()) {
                auto rejected = zc::mv(dispatchVerification)
                                    .get<checker::dispatch::DispatchFactsInvariantRejected>();
                return rejectDispatch(boundView.module(), zc::mv(rejected));
              }
              stagedDispatchFacts.add(
                  zc::mv(dispatchVerification).get<checker::dispatch::VerifiedDispatchFacts>());
            }
            stagedCheckedEvidence.add(zc::mv(lease));
            stagedBodyRequirements.add(zc::mv(inventory));
          }
        }
      }
    }
  }
  if (stagedCheckedEvidence.size() != checkerModules.size() ||
      stagedDispatchFacts.size() != checkerModules.size() ||
      stagedBodyRequirements.size() != checkerModules.size() ||
      impl->diagnosticCollector.hasErrors()) {
    return false;
  }
  if (checkerModules.size() > UINT32_MAX) {
    return impl->rejectOne(ordinaryDiagnosticModule,
                           checker::signature::CheckerInvariantKind::InvalidFact,
                           checker::signature::CheckerInvariantStage::Verification, 0);
  }
  ZC_IF_SOME(issuer, impl->factStoreBrands) {
    auto repositoryBrand = issuer.issue();
    if (repositoryBrand == zc::none) {
      return impl->rejectOne(ordinaryDiagnosticModule,
                             checker::signature::CheckerInvariantKind::InferenceLifecycle,
                             checker::signature::CheckerInvariantStage::Verification, 0);
    }
    ZC_IF_SOME(brand, repositoryBrand) {
      auto repository = interface::borrow_evidence::BorrowEvidenceRepository::create(
          impl->contextBrand, brand, static_cast<uint32_t>(checkerModules.size()));
      if (repository == zc::none) {
        return impl->rejectOne(ordinaryDiagnosticModule,
                               checker::signature::CheckerInvariantKind::InferenceLifecycle,
                               checker::signature::CheckerInvariantStage::Verification, 0);
      }
      ZC_IF_SOME(value, repository) {
        stagedBorrowEvidenceRepository =
            zc::heap<interface::borrow_evidence::BorrowEvidenceRepository>(zc::mv(value));
      }
    }
  }
  if (stagedBorrowEvidenceRepository.get() == nullptr) {
    return impl->rejectOne(ordinaryDiagnosticModule,
                           checker::signature::CheckerInvariantKind::InferenceLifecycle,
                           checker::signature::CheckerInvariantStage::Verification, 0);
  }
  zc::Vector<bool> moduleHasTaskConstructs;
  if (!impl->collectModuleTaskConstructs(checkerModules, checkerFactIndexByModule.asPtr(),
                                         *stagedCheckedFactsRepository,
                                         stagedCheckedEvidence.asPtr(), moduleHasTaskConstructs)) {
    return false;
  }
  zc::Vector<identity::InitializationPlan> stagedInitializationPlans;
  if (!impl->prepareInitializationPlans(checkerModules, ordinaryBoundModuleIndices.asPtr(),
                                        materializedGraph, stagedInitializationAnalyses.asPtr(),
                                        moduleHasTaskConstructs, retainedCheckerAuthority,
                                        stagedInitializationPlans))
    return false;
  zc::Vector<checker::signature::VerifiedSignatureFacts> ordinarySignatureFacts(
      ordinaryBoundModuleIndices.size());
  zc::Vector<checker::cross_module::ImportedSignatureView> ordinaryImportedSignatureViews(
      ordinaryBoundModuleIndices.size());
  zc::Vector<checker::body::VerifiedBodyFactRequirementInventory> ordinaryBodyRequirements(
      ordinaryBoundModuleIndices.size());
  zc::Vector<interface::VerifiedModuleInterface> ordinaryModuleInterfaces(
      ordinaryBoundModuleIndices.size());
  zc::Vector<checker::checked::CheckedEvidenceLease> ordinaryCheckedEvidence(
      ordinaryBoundModuleIndices.size());
  zc::Vector<checker::dispatch::VerifiedDispatchFacts> ordinaryDispatchFacts(
      ordinaryBoundModuleIndices.size());
  for (const auto index : ordinaryBoundModuleIndices) {
    const auto factIndex = checkerFactIndexByModule[index];
    ordinarySignatureFacts.add(zc::mv(stagedSignatureFacts[factIndex]));
    ordinaryImportedSignatureViews.add(zc::mv(stagedImportedSignatureViews[factIndex]));
    ordinaryBodyRequirements.add(zc::mv(stagedBodyRequirements[factIndex]));
    ordinaryModuleInterfaces.add(zc::mv(stagedModuleInterfaces[factIndex]));
    ordinaryCheckedEvidence.add(zc::mv(stagedCheckedEvidence[factIndex]));
    ordinaryDispatchFacts.add(zc::mv(stagedDispatchFacts[factIndex]));
  }
  // Build the interface source list for HIR checking from ALL staged interfaces
  // (core modules still in stagedModuleInterfaces) plus the extracted ordinary
  // (user) module interfaces. The HIR builder needs to resolve imports against
  // every interface the user module can see, including core's Copy and Linear.
  zc::Vector<interface::VerifiedInterfaceSource> checkedModuleInterfaceSources(
      stagedModuleInterfaces.size());
  for (size_t factIndex = 0; factIndex < stagedModuleInterfaces.size(); ++factIndex) {
    bool isOrdinary = false;
    for (const auto ordinaryIndex : ordinaryBoundModuleIndices) {
      if (checkerFactIndexByModule[ordinaryIndex] == factIndex) {
        isOrdinary = true;
        break;
      }
    }
    if (!isOrdinary) {
      checkedModuleInterfaceSources.add(
          interface::VerifiedInterfaceSource{stagedModuleInterfaces[factIndex]});
    }
  }
  for (const auto& interface : ordinaryModuleInterfaces) {
    checkedModuleInterfaceSources.add(interface::VerifiedInterfaceSource{interface});
  }
  BackendPipeline::Products stagedBackend;
  const BackendPipeline::Input backendInput{checkerModules,
                                            ordinaryBoundModuleIndices,
                                            ordinarySignatureFacts,
                                            ordinaryModuleInterfaces,
                                            ordinaryImportedSignatureViews,
                                            checkedModuleInterfaceSources,
                                            ordinaryCheckedEvidence,
                                            ordinaryDispatchFacts,
                                            ordinaryBodyRequirements,
                                            *stagedCheckedFactsRepository,
                                            *stagedBorrowEvidenceRepository,
                                            retainedCheckerAuthority,
                                            ZC_ASSERT_NONNULL(stagedStandardMarkerAuthority),
                                            ZC_ASSERT_NONNULL(stagedMarkerPolicies),
                                            ZC_ASSERT_NONNULL(stagedCoherenceView),
                                            stagedInitializationPlans.asPtr()};
  if (!impl->backend.lower(*impl, backendInput, stagedBackend)) { return false; }
  impl->frontend.initializationPlans = zc::mv(stagedInitializationPlans);
  impl->frontend.markerShapes = zc::mv(stagedMarkerShapes);
  impl->frontend.markerPolicies = zc::mv(stagedMarkerPolicies);
  impl->frontend.standardMarkerAuthority = zc::mv(ZC_ASSERT_NONNULL(stagedStandardMarkerAuthority));
  impl->frontend.signatureFacts = zc::mv(ordinarySignatureFacts);
  impl->frontend.importedSignatureViews = zc::mv(ordinaryImportedSignatureViews);
  impl->frontend.bodyRequirements = zc::mv(ordinaryBodyRequirements);
  impl->frontend.moduleInterfaces = zc::mv(ordinaryModuleInterfaces);
  impl->frontend.checkerIdentityAuthority = zc::mv(checkerAuthority);
  impl->frontend.coherenceView = zc::mv(stagedCoherenceView);
  impl->frontend.checkedFactsRepository = zc::mv(stagedCheckedFactsRepository);
  impl->frontend.checkedEvidence = zc::mv(ordinaryCheckedEvidence);
  impl->frontend.dispatchFacts = zc::mv(ordinaryDispatchFacts);
  impl->frontend.borrowEvidenceRepository = zc::mv(stagedBorrowEvidenceRepository);
  impl->backend.products = zc::mv(stagedBackend);
  impl->frontend.verifiedCheckedSources = true;
  return true;
}

}  // namespace zomlang::compiler::driver
