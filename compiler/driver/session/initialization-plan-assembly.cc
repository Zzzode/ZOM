// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/diagnostics/checker-source-diagnostic-projector.h"
#include "compiler/checker/facts/module-initialization-analysis.h"
#include "compiler/driver/session/session-impl.h"
#include "compiler/workspace/graph/initialization-plan-skeleton.h"
#include "compiler/workspace/graph/module-initialization-capability.h"

namespace zomlang::compiler::driver {

/// \brief Appends one definition authorized by an imported module, keeping the
/// list free of duplicates.
void appendImportedDefinition(identity::DefId definition,
                              zc::Vector<identity::DefId>& definitions) {
  for (const auto existing : definitions) {
    if (existing == definition) return;
  }
  definitions.add(definition);
}

/// \brief Collects every definition the requester may reference through its
/// imported modules: the modules' lookup surfaces (definitions imported by
/// name) and their support surfaces (definitions reached only through another
/// published signature, such as an enum variant or a field).
void collectImportedDefinitions(const checker::cross_module::ImportedSignatureView& imported,
                                zc::Vector<identity::DefId>& definitions) {
  for (const auto& module : imported.modules()) {
    for (const auto& definition : module.lookupDefinitions()) {
      appendImportedDefinition(definition.definition, definitions);
    }
    for (const auto& definition : module.supportDefinitions()) {
      appendImportedDefinition(definition.definition, definitions);
    }
  }
}

bool CompilerSession::Impl::stageModuleInitializationAnalysis(
    const ownership::AdmittedBoundModule& boundView,
    const checker::CheckerIdentityAuthority& identities, bool rootCrate,
    zc::Maybe<checker::ModuleInitializationAnalysis>& output) {
  auto initialization = checker::analyzeModuleInitialization(boundView, identities, rootCrate);
  if (initialization == zc::none) {
    return rejectOne(boundView.module(), checker::signature::CheckerInvariantKind::InvalidFact,
                     checker::signature::CheckerInvariantStage::Signature, 0);
  }
  const auto& analysis = ZC_ASSERT_NONNULL(initialization);
  if (!analysis.cycles.empty()) {
    if (!collectSemanticDiagnostics(
            checker::projectInitializationDependencyCycleFailures(boundView, identities, analysis),
            diagnostics::DiagnosticIncidentProducer::Checker)) {
      return false;
    }
    return false;
  }
  output = zc::mv(initialization);
  return true;
}

zc::ArrayPtr<const identity::InitializationPlan> CompilerSession::getInitializationPlans()
    const noexcept {
  return impl->frontend.initializationPlans.asPtr();
}

bool CompilerSession::Impl::prepareInitializationPlans(
    const zc::Vector<ownership::AdmittedBoundModule>& checkerModules,
    zc::ArrayPtr<const size_t> ordinaryBoundModuleIndices,
    const workspace::module_graph_query::MaterializedModuleGraph& materializedGraph,
    zc::ArrayPtr<const zc::Maybe<checker::ModuleInitializationAnalysis>> analyses,
    zc::ArrayPtr<const bool> moduleHasTaskConstructs,
    const checker::CheckerIdentityAuthority& identities,
    zc::Vector<identity::InitializationPlan>& plans) {
  const auto ordinaryDiagnosticModule = checkerModules[ordinaryBoundModuleIndices[0]].module();
  const auto rejectVerificationInvariant = [&](identity::ModuleId module) -> bool {
    return rejectOne(module, checker::signature::CheckerInvariantKind::InvalidFact,
                     checker::signature::CheckerInvariantStage::Verification, 0);
  };
  if (moduleHasTaskConstructs.size() != analyses.size() ||
      frontend.moduleTaskConstructs.size() != analyses.size()) {
    return rejectVerificationInvariant(ordinaryDiagnosticModule);
  }
  zc::Vector<identity::CrateKey> orderedCrates;
  zc::Vector<zc::Vector<identity::ModuleKey>> crateModuleOrders;
  for (size_t analysisIndex = 0; analysisIndex < analyses.size(); ++analysisIndex) {
    const auto& analysis = analyses[analysisIndex];
    if (analysis == zc::none) { return rejectVerificationInvariant(ordinaryDiagnosticModule); }
    const auto crateBytes = ZC_ASSERT_NONNULL(analysis).module.crate().encode();
    bool found = false;
    for (const auto& crate : orderedCrates) {
      if (crate.encode().asPtr() == crateBytes.asPtr()) {
        found = true;
        break;
      }
    }
    if (found) continue;
    orderedCrates.add(ZC_ASSERT_NONNULL(analysis).module.crate().clone());
    auto skeleton =
        workspace::buildCrateInitializationSkeleton(orderedCrates.back(), materializedGraph);
    if (skeleton == zc::none) { return rejectVerificationInvariant(ordinaryDiagnosticModule); }
    zc::Vector<identity::ModuleKey> order;
    for (const auto& moduleKey : ZC_ASSERT_NONNULL(skeleton).moduleOrder()) {
      order.add(moduleKey.clone());
    }
    crateModuleOrders.add(zc::mv(order));
  }
  const auto moduleRank = [&](const identity::ModuleKey& module) -> zc::Maybe<uint32_t> {
    const auto crateBytes = module.crate().encode();
    for (size_t crateIndex = 0; crateIndex < orderedCrates.size(); ++crateIndex) {
      if (orderedCrates[crateIndex].encode().asPtr() != crateBytes.asPtr()) continue;
      const auto& order = crateModuleOrders[crateIndex];
      for (size_t rank = 0; rank < order.size(); ++rank) {
        if (order[rank].encode().asPtr() == module.encode().asPtr()) {
          return static_cast<uint32_t>(rank);
        }
      }
    }
    return zc::none;
  };
  zc::Vector<workspace::ModuleInitializationActionSummary> moduleActionSummaries;
  for (size_t analysisIndex = 0; analysisIndex < analyses.size(); ++analysisIndex) {
    const auto& analysis = analyses[analysisIndex];
    if (analysis == zc::none) { return rejectVerificationInvariant(ordinaryDiagnosticModule); }
    const auto& value = ZC_ASSERT_NONNULL(analysis);
    auto rank = moduleRank(value.module);
    if (rank == zc::none) { return rejectVerificationInvariant(ordinaryDiagnosticModule); }
    workspace::ModuleInitializationActionSummary summary{
        value.module.clone(),
        value.hasDynamicInitializationActions(),
        value.hasMutableBindings,
        moduleHasTaskConstructs[analysisIndex] ||
            frontend.moduleTaskConstructs[analysisIndex].size() != 0,
        ZC_ASSERT_NONNULL(rank),
        zc::none,
        zc::none};
    for (const auto& binding : value.bindings) {
      if (!binding.mutableBinding) continue;
      summary.mutableBindingAnchor =
          workspace::ModuleCapabilityAnchor{binding.sourceSpan.clone(), binding.definition, false,
                                            zc::heapArray<uint8_t>(binding.orderingKey.asPtr())};
      break;
    }
    if (frontend.moduleTaskConstructs[analysisIndex].size() != 0) {
      const auto& construct = frontend.moduleTaskConstructs[analysisIndex][0];
      zc::Array<uint8_t> orderingKey = zc::heapArray<uint8_t>(5);
      orderingKey[0] = static_cast<uint8_t>((construct.preorder >> 24) & 0xff);
      orderingKey[1] = static_cast<uint8_t>((construct.preorder >> 16) & 0xff);
      orderingKey[2] = static_cast<uint8_t>((construct.preorder >> 8) & 0xff);
      orderingKey[3] = static_cast<uint8_t>(construct.preorder & 0xff);
      orderingKey[4] = static_cast<uint8_t>(construct.kind);
      summary.taskConstructAnchor = workspace::ModuleCapabilityAnchor{
          construct.sourceSpan.clone(), identity::DefId(), true, zc::mv(orderingKey)};
    }
    moduleActionSummaries.add(zc::mv(summary));
  }
  auto requestedRoots = zc::ArrayPtr<const package::FinalizedCompilationRoot>();
  ZC_IF_SOME(graph, workspace.crateGraph) { requestedRoots = graph.requestedRoots(); }
  if (requestedRoots.size() == 0) { return rejectVerificationInvariant(ordinaryDiagnosticModule); }
  zc::Vector<identity::CrateKey> requestedRootCrates;
  for (const auto& root : requestedRoots) { requestedRootCrates.add(root.crateKey().clone()); }
  auto crossCrateCapability = workspace::classifyCrossCrateInitialization(
      requestedRootCrates.asPtr(), moduleActionSummaries.asPtr());
  if (crossCrateCapability.unsupported) {
    const auto& offendingEntry = ZC_ASSERT_NONNULL(
        identities.module(ZC_ASSERT_NONNULL(crossCrateCapability.offendingModule)));
    size_t offendingIndex = checkerModules.size();
    for (size_t index = 0; index < checkerModules.size(); ++index) {
      if (checkerModules[index].module() == offendingEntry.handle()) {
        offendingIndex = index;
        break;
      }
    }
    if (offendingIndex == checkerModules.size() || analyses[offendingIndex] == zc::none) {
      return rejectVerificationInvariant(ordinaryDiagnosticModule);
    }
    if (!collectSemanticDiagnostics(
            checker::projectCrossCrateInitializationFailure(
                checkerModules[offendingIndex], identities,
                ZC_ASSERT_NONNULL(analyses[offendingIndex]), crossCrateCapability),
            diagnostics::DiagnosticIncidentProducer::Checker)) {
      return false;
    }
    return false;
  }
  auto mutableCapability =
      workspace::classifyMutableGlobalCapabilities(moduleActionSummaries.asPtr());
  if (mutableCapability.unsupported) {
    const auto& offendingEntry =
        ZC_ASSERT_NONNULL(identities.module(ZC_ASSERT_NONNULL(mutableCapability.offendingModule)));
    size_t offendingIndex = checkerModules.size();
    for (size_t index = 0; index < checkerModules.size(); ++index) {
      if (checkerModules[index].module() == offendingEntry.handle()) {
        offendingIndex = index;
        break;
      }
    }
    if (offendingIndex == checkerModules.size() || analyses[offendingIndex] == zc::none) {
      return rejectVerificationInvariant(ordinaryDiagnosticModule);
    }
    if (!collectSemanticDiagnostics(
            checker::projectMutableGlobalAcrossTasksFailure(
                checkerModules[offendingIndex], identities,
                ZC_ASSERT_NONNULL(analyses[offendingIndex]), mutableCapability),
            diagnostics::DiagnosticIncidentProducer::Checker)) {
      return false;
    }
    return false;
  }
  zc::Vector<identity::CrateKey> plannedCrates;
  for (const auto index : ordinaryBoundModuleIndices) {
    auto crateEntry = identities.crate(checkerModules[index].crate());
    if (crateEntry == zc::none) {
      return rejectVerificationInvariant(checkerModules[index].module());
    }
    const auto& crateKey = ZC_ASSERT_NONNULL(crateEntry).key();
    bool alreadyPlanned = false;
    for (const auto& planned : plannedCrates) {
      if (planned.encode().asPtr() == crateKey.encode().asPtr()) {
        alreadyPlanned = true;
        break;
      }
    }
    if (alreadyPlanned) continue;
    plannedCrates.add(crateKey.clone());
    auto skeleton = workspace::buildCrateInitializationSkeleton(crateKey, materializedGraph);
    if (skeleton == zc::none) {
      return rejectVerificationInvariant(checkerModules[index].module());
    }
    const auto& skeletonPlan = ZC_ASSERT_NONNULL(skeleton);
    zc::Vector<identity::ModuleKey> planModules;
    for (const auto& moduleKey : skeletonPlan.moduleOrder()) { planModules.add(moduleKey.clone()); }
    zc::Vector<identity::InitializationPlanEdge> planEdges;
    for (const auto& edge : skeletonPlan.edges()) {
      planEdges.add(identity::InitializationPlanEdge(edge.kind, edge.requester.clone(),
                                                     edge.dependency.clone()));
    }
    zc::Vector<identity::InitializationPlanBinding> planBindings;
    const auto crateBytes = crateKey.encode();
    for (const auto& maybeAnalysis : analyses) {
      if (maybeAnalysis == zc::none) continue;
      const auto& analysis = ZC_ASSERT_NONNULL(maybeAnalysis);
      if (analysis.module.crate().encode().asPtr() != crateBytes.asPtr()) continue;
      for (const auto& binding : analysis.bindings) {
        zc::Vector<identity::DefId> dependencies;
        for (const auto dependency : binding.dependencies) {
          dependencies.add(dependency);
          auto dependencyEntry = identities.definition(dependency);
          if (dependencyEntry == zc::none) continue;
          const auto& dependencyModule = ZC_ASSERT_NONNULL(dependencyEntry).record().module();
          if (dependencyModule.crate().encode().asPtr() != crateBytes.asPtr() ||
              dependencyModule.encode().asPtr() == analysis.module.encode().asPtr()) {
            continue;
          }
          bool duplicate = false;
          for (const auto& edge : planEdges) {
            if (edge.kind == identity::InitializationPlanEdgeKind::BindingDependency &&
                edge.requester.encode().asPtr() == analysis.module.encode().asPtr() &&
                edge.dependency.encode().asPtr() == dependencyModule.encode().asPtr()) {
              duplicate = true;
              break;
            }
          }
          if (!duplicate) {
            planEdges.add(identity::InitializationPlanEdge(
                identity::InitializationPlanEdgeKind::BindingDependency, analysis.module.clone(),
                dependencyModule.clone()));
          }
        }
        planBindings.add(
            identity::InitializationPlanBinding(analysis.module.clone(), binding.definition,
                                                binding.sourceOrdinal, zc::mv(dependencies)));
      }
    }
    auto plan = identity::InitializationPlan::from(crateKey.clone(), zc::mv(planModules),
                                                   zc::mv(planEdges), zc::mv(planBindings));
    if (plan == zc::none) { return rejectVerificationInvariant(checkerModules[index].module()); }
    plans.add(zc::mv(ZC_ASSERT_NONNULL(plan)));
  }
  return true;
}

zc::Vector<identity::CrateKey> CompilerSession::Impl::requestedRootCrateKeys() const {
  zc::Vector<identity::CrateKey> requestedRootCrates;
  ZC_IF_SOME(graph, workspace.crateGraph) {
    for (const auto& root : graph.requestedRoots()) {
      requestedRootCrates.add(root.crateKey().clone());
    }
  }
  return requestedRootCrates;
}

bool CompilerSession::Impl::collectModuleTaskConstructs(
    const zc::Vector<ownership::AdmittedBoundModule>& checkerModules,
    zc::ArrayPtr<const size_t> checkerFactIndexByModule,
    const checker::checked::CheckedFactsRepository& stagedCheckedFactsRepository,
    zc::ArrayPtr<const checker::checked::CheckedEvidenceLease> stagedCheckedEvidence,
    zc::Vector<bool>& moduleHasTaskConstructs) {
  moduleHasTaskConstructs.resize(checkerModules.size());
  frontend.moduleTaskConstructs.resize(checkerModules.size());
  const auto rejectVerificationInvariant = [&](identity::ModuleId module) -> bool {
    return rejectOne(module, checker::signature::CheckerInvariantKind::InvalidFact,
                     checker::signature::CheckerInvariantStage::Verification, 0);
  };
  for (size_t moduleIndex = 0; moduleIndex < checkerModules.size(); ++moduleIndex) {
    const auto factIndex = checkerFactIndexByModule[moduleIndex];
    if (factIndex >= stagedCheckedEvidence.size()) {
      return rejectVerificationInvariant(checkerModules[moduleIndex].module());
    }
    auto facts = stagedCheckedFactsRepository.lookup(stagedCheckedEvidence[factIndex]);
    if (facts == zc::none) {
      return rejectVerificationInvariant(checkerModules[moduleIndex].module());
    }
    const auto& verifiedFacts = ZC_ASSERT_NONNULL(facts);
    auto constructs = checker::collectModuleTaskConstructs(
        checkerModules[moduleIndex].boundModule(), verifiedFacts);
    if (constructs == zc::none) {
      return rejectVerificationInvariant(checkerModules[moduleIndex].module());
    }
    frontend.moduleTaskConstructs[moduleIndex] = zc::mv(ZC_ASSERT_NONNULL(constructs));
    moduleHasTaskConstructs[moduleIndex] = frontend.moduleTaskConstructs[moduleIndex].size() != 0;
  }
  return true;
}

}  // namespace zomlang::compiler::driver
