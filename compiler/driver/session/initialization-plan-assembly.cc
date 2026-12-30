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

bool CompilerSession::Impl::stageModuleInitializationAnalysis(
    const ownership::AdmittedBoundModule& boundView,
    const checker::CheckerIdentityAuthority& identities,
    zc::Maybe<checker::ModuleInitializationAnalysis>& output) {
  auto initialization = checker::analyzeModuleInitialization(boundView, identities);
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
    const checker::CheckerIdentityAuthority& identities,
    zc::Vector<identity::InitializationPlan>& plans) {
  const auto ordinaryDiagnosticModule = checkerModules[ordinaryBoundModuleIndices[0]].module();
  zc::Vector<workspace::ModuleInitializationActionSummary> moduleActionSummaries;
  for (const auto& analysis : analyses) {
    if (analysis == zc::none) {
      return rejectOne(ordinaryDiagnosticModule,
                       checker::signature::CheckerInvariantKind::InvalidFact,
                       checker::signature::CheckerInvariantStage::Verification, 0);
    }
    const auto& value = ZC_ASSERT_NONNULL(analysis);
    moduleActionSummaries.add(workspace::ModuleInitializationActionSummary{
        value.module.clone(), value.hasDynamicInitializationActions()});
  }
  auto requestedRoots = zc::ArrayPtr<const package::FinalizedCompilationRoot>();
  ZC_IF_SOME(graph, workspace.crateGraph) { requestedRoots = graph.requestedRoots(); }
  if (requestedRoots.size() == 0) {
    return rejectOne(ordinaryDiagnosticModule,
                     checker::signature::CheckerInvariantKind::InvalidFact,
                     checker::signature::CheckerInvariantStage::Verification, 0);
  }
  zc::Vector<identity::CrateKey> requestedRootCrates;
  for (const auto& root : requestedRoots) { requestedRootCrates.add(root.crateKey().clone()); }
  auto crossCrateCapability = workspace::classifyCrossCrateInitialization(
      requestedRootCrates.asPtr(), moduleActionSummaries.asPtr());
  if (crossCrateCapability.unsupported) {
    if (crossCrateCapability.offendingModule == zc::none) {
      return rejectOne(ordinaryDiagnosticModule,
                       checker::signature::CheckerInvariantKind::InvalidFact,
                       checker::signature::CheckerInvariantStage::Verification, 0);
    }
    auto offendingHandle =
        identities.module(ZC_ASSERT_NONNULL(crossCrateCapability.offendingModule));
    if (offendingHandle == zc::none) {
      return rejectOne(ordinaryDiagnosticModule,
                       checker::signature::CheckerInvariantKind::InvalidFact,
                       checker::signature::CheckerInvariantStage::Verification, 0);
    }
    size_t offendingIndex = checkerModules.size();
    for (size_t index = 0; index < checkerModules.size(); ++index) {
      if (checkerModules[index].module() == ZC_ASSERT_NONNULL(offendingHandle).handle()) {
        offendingIndex = index;
        break;
      }
    }
    if (offendingIndex == checkerModules.size() || analyses[offendingIndex] == zc::none) {
      return rejectOne(ordinaryDiagnosticModule,
                       checker::signature::CheckerInvariantKind::InvalidFact,
                       checker::signature::CheckerInvariantStage::Verification, 0);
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
  zc::Vector<identity::CrateKey> plannedCrates;
  for (const auto index : ordinaryBoundModuleIndices) {
    auto crateEntry = identities.crate(checkerModules[index].crate());
    if (crateEntry == zc::none) {
      return rejectOne(checkerModules[index].module(),
                       checker::signature::CheckerInvariantKind::InvalidFact,
                       checker::signature::CheckerInvariantStage::Verification, 0);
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
      return rejectOne(checkerModules[index].module(),
                       checker::signature::CheckerInvariantKind::InvalidFact,
                       checker::signature::CheckerInvariantStage::Verification, 0);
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
    if (plan == zc::none) {
      return rejectOne(checkerModules[index].module(),
                       checker::signature::CheckerInvariantKind::InvalidFact,
                       checker::signature::CheckerInvariantStage::Verification, 0);
    }
    plans.add(zc::mv(ZC_ASSERT_NONNULL(plan)));
  }
  return true;
}

}  // namespace zomlang::compiler::driver
