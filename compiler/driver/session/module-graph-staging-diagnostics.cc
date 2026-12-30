// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/diagnostics/module-graph-source-diagnostic-projector.h"
#include "compiler/binder/graph/module-graph-cycle-witness.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/driver/session/session-impl.h"

namespace zomlang::compiler::driver {

namespace graph_query = workspace::module_graph_query;

bool CompilerSession::Impl::reportModuleGraphSemanticFailure(
    const query::TypedQueryResult<graph_query::ModuleGraphRecord>& graph,
    const query::TypedQueryResult<graph_query::ModuleGraphSccRecord>& scc,
    zc::ArrayPtr<const binder::ModuleDependencyRequest> requests,
    zc::ArrayPtr<const ParsedModuleRecord> parsedModules) {
  if (!graph.isRuntimeFailure() && graph.kind() == query::QueryValueKind::SemanticFailure) {
    auto dependencyFailure =
        graph_query::ModuleDependencyFailureRecord::decodeCanonical(graph.semanticFailureBytes());
    if (dependencyFailure == zc::none) { return false; }
    for (const auto& request : requests) {
      if (request.key() != ZC_ASSERT_NONNULL(dependencyFailure).request()) { continue; }
      for (const auto& parsed : parsedModules) {
        const auto syntax = binder::DefinitionInventory::collect(parsed.parsedModule().tree());
        if (syntax.modules().size() > 1) { return false; }
        const auto moduleNode =
            syntax.modules().size() == 1 ? syntax.modules()[0].node : ast::NodeId();
        auto module = moduleIdentity(parsed.buffer(), moduleNode);
        if (module == zc::none || ZC_ASSERT_NONNULL(module) != request.requester()) { continue; }
        return collectSemanticDiagnostics(
            binder::projectModuleDependencyResolutionFailure(
                parsed.parsedModule(), request,
                ZC_ASSERT_NONNULL(dependencyFailure).kind() ==
                    graph_query::ModuleDependencyFailureKind::Ambiguous),
            diagnostics::DiagnosticIncidentProducer::Binder);
      }
    }
    return false;
  }
  if (!scc.isRuntimeFailure() && scc.kind() == query::QueryValueKind::SemanticFailure) {
    auto cycle = binder::ModuleGraphCycleWitness::decodeCanonical(scc.semanticFailureBytes());
    if (cycle == zc::none) { return false; }
    zc::Vector<binder::ModuleGraphCycleSite> cycleSites;
    for (const auto& edge : ZC_ASSERT_NONNULL(cycle).edges()) {
      zc::Maybe<const binder::ModuleDependencyRequest*> matched;
      for (const auto& request : requests) {
        if (request.isPrelude() || request.key() != edge.request()) { continue; }
        if (matched != zc::none) { return false; }
        matched = &request;
      }
      if (matched == zc::none) { return false; }
      const auto& sites = ZC_ASSERT_NONNULL(matched)->syntaxSites();
      if (sites.size() == 0) { return false; }
      cycleSites.add(binder::ModuleGraphCycleSite(edge.request().requester().clone(),
                                                  edge.request().clone(), sites[0].span.clone(),
                                                  sites[0].schemaPreorderOrdinal));
    }
    return collectSemanticDiagnostics(
        binder::projectModuleGraphCycleFailure(ZC_ASSERT_NONNULL(cycle), cycleSites.asPtr()),
        diagnostics::DiagnosticIncidentProducer::Binder);
  }
  return false;
}

}  // namespace zomlang::compiler::driver
