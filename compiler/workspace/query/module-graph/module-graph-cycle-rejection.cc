// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/query/module-graph/module-graph-cycle-rejection.h"

#include "compiler/binder/diagnostics/module-graph-source-diagnostic-projector.h"
#include "compiler/binder/query/binding-query-rejection.h"
#include "compiler/parser/query/parse-source-query.h"
#include "compiler/query/query-database.h"
#include "compiler/workspace/query/module-graph/module-dependency-provenance-query.h"
#include "query-descriptor-inventory.generated.h"

namespace zomlang::compiler::workspace::module_graph_query {
namespace {

zc::Maybe<ModuleDependencyProvenanceMap> loadProvenance(
    query::CapabilityQueryContext<MaterializeModuleGraph>& context,
    const identity::ModuleKey& module) {
  auto selected = context.get<SelectedModuleSource>(module);
  auto sites = context.get<ModuleDependencySites>(module);
  auto requests = context.get<ModuleDependencyRequests>(module);
  if (selected.isRuntimeFailure() || sites.isRuntimeFailure() || requests.isRuntimeFailure() ||
      selected.kind() != query::QueryValueKind::Value ||
      sites.kind() != query::QueryValueKind::Value ||
      requests.kind() != query::QueryValueKind::Value) {
    return zc::none;
  }
  auto sourceKey = identity::source_query::StableSourceQueryKey::fromVerified(selected.value());
  if (sourceKey == zc::none) { return zc::none; }
  auto parse = context.getCapability<parser::ParseSourceQuery>(ZC_ASSERT_NONNULL(sourceKey));
  if (!parse.isPublished()) { return zc::none; }
  auto parsed = binder::CanonicalParsedModule::fromQueryResult(parse.lease().capability().clone());
  if (parsed == zc::none) { return zc::none; }
  return materializeModuleDependencyProvenanceMap(module, ZC_ASSERT_NONNULL(parsed), sites.value(),
                                                  requests.value());
}

}  // namespace

zc::OneOf<ModuleGraphSccRecord, query::QueryRuntimeFailure, binder::ModuleGraphCycleWitness>
verifyModuleGraphSccResult(const ModuleGraphRecord& graph,
                           const query::TypedQueryResult<ModuleGraphSccRecord>& sccResult,
                           zc::ArrayPtr<const identity::ModuleKey> modules) {
  if (sccResult.kind() == query::QueryValueKind::SemanticFailure) {
    auto witness =
        binder::ModuleGraphCycleWitness::decodeCanonical(sccResult.semanticFailureBytes());
    if (witness == zc::none) { return query::QueryRuntimeFailure::InvariantViolation; }
    return zc::mv(ZC_ASSERT_NONNULL(witness));
  }
  if (sccResult.kind() != query::QueryValueKind::Value ||
      graph.modules().size() != modules.size()) {
    return query::QueryRuntimeFailure::InvariantViolation;
  }
  for (size_t index = 0; index < modules.size(); ++index) {
    if (graph.modules()[index] != modules[index]) {
      return query::QueryRuntimeFailure::InvariantViolation;
    }
  }
  zc::Vector<ModuleGraphSccComponent> components(sccResult.value().components().size());
  for (const auto& component : sccResult.value().components()) {
    components.add(component.clone());
  }
  auto verifiedScc = ModuleGraphSccRecord::fromVerified(graph, zc::mv(components));
  if (verifiedScc == zc::none || ZC_ASSERT_NONNULL(verifiedScc) != sccResult.value() ||
      sccResult.value().hasCycle(graph)) {
    return query::QueryRuntimeFailure::InvariantViolation;
  }
  return zc::mv(ZC_ASSERT_NONNULL(verifiedScc));
}

ModuleGraphCycleProviderResult projectModuleGraphCycleRejection(
    query::CapabilityQueryContext<MaterializeModuleGraph>& context,
    const binder::ModuleGraphCycleWitness& witness) {
  zc::Vector<binder::ModuleGraphCycleSite> sites;
  for (const auto& edge : witness.edges()) {
    auto provenance = loadProvenance(context, edge.request().requester());
    if (provenance == zc::none) {
      return ModuleGraphCycleProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    const auto& map = ZC_ASSERT_NONNULL(provenance);
    const ModuleDependencyProvenanceEntry* matched = nullptr;
    for (const auto& entry : map.entries()) {
      if (entry.request() != edge.request()) { continue; }
      if (matched != nullptr) {
        return ModuleGraphCycleProviderResult::runtimeRejected(
            query::QueryRuntimeFailure::InvariantViolation);
      }
      matched = &entry;
    }
    if (matched == nullptr ||
        matched->origin().kind() != ModuleDependencyProvenanceOriginKind::Source ||
        matched->origin().sites().size() == 0) {
      return ModuleGraphCycleProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    const auto& site = matched->origin().sites()[0];
    sites.add(binder::ModuleGraphCycleSite(edge.request().requester().clone(),
                                           edge.request().clone(), site.span().clone(),
                                           site.schemaPreorderOrdinal()));
  }
  auto projected = binder::projectModuleGraphCycleFailure(witness, sites.asPtr());
  if (!projected.is<diagnostics::SemanticDiagnosticFactBatch>()) {
    return ModuleGraphCycleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto batch = zc::mv(projected).get<diagnostics::SemanticDiagnosticFactBatch>();
  auto facts = zc::mv(batch.facts);
  if (facts.size() == 0) {
    return ModuleGraphCycleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  using Sequence = query::CanonicalNonEmptySequence<diagnostics::DiagnosticFact>;
  return ModuleGraphCycleProviderResult::sourceRejected<diagnostics::DiagnosticFact>(
      Sequence::fromValues(zc::mv(facts)));
}

}  // namespace zomlang::compiler::workspace::module_graph_query
