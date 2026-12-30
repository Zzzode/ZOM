// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/graph/initialization-plan-skeleton.h"

#include "compiler/identity/key/module-resolution-key.h"
#include "zc/core/debug.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::workspace {
namespace {

bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

bool sameEdge(const identity::InitializationPlanEdge& left,
              const identity::InitializationPlanEdge& right) {
  return left.kind == right.kind && sameModule(left.requester, right.requester) &&
         sameModule(left.dependency, right.dependency);
}

}  // namespace

zc::Maybe<identity::InitializationPlan> buildCrateInitializationSkeleton(
    const identity::CrateKey& crate, const module_graph_query::MaterializedModuleGraph& graph) {
  const auto crateBytes = crate.encode();
  zc::Vector<identity::ModuleKey> modules;
  for (const auto& entry : graph.modules()) {
    if (entry.key().crate().encode().asPtr() != crateBytes.asPtr()) continue;
    modules.add(entry.key().clone());
  }
  if (modules.size() == 0) return zc::none;
  const auto keyForHandle = [&](identity::ModuleId handle) -> zc::Maybe<identity::ModuleKey> {
    for (const auto& entry : graph.modules()) {
      if (entry.handle() == handle) return entry.key().clone();
    }
    return zc::none;
  };
  zc::Vector<identity::InitializationPlanEdge> edges;
  for (const auto& edge : graph.requestEdges()) {
    auto requester = keyForHandle(edge.requester());
    auto dependency = keyForHandle(edge.dependency());
    if (requester == zc::none || dependency == zc::none) continue;
    if (ZC_ASSERT_NONNULL(requester).crate().encode().asPtr() != crateBytes.asPtr() ||
        ZC_ASSERT_NONNULL(dependency).crate().encode().asPtr() != crateBytes.asPtr()) {
      continue;
    }
    identity::InitializationPlanEdgeKind kind;
    switch (edge.request().dependencyKind()) {
      case identity::ModuleDependencyKind::Import:
        kind = identity::InitializationPlanEdgeKind::Import;
        break;
      case identity::ModuleDependencyKind::ForeignReexport:
        kind = identity::InitializationPlanEdgeKind::ForeignReexport;
        break;
      case identity::ModuleDependencyKind::ModuleAlias:
        kind = identity::InitializationPlanEdgeKind::ModuleAlias;
        break;
      case identity::ModuleDependencyKind::Prelude:
        continue;
    }
    identity::InitializationPlanEdge candidate(kind, ZC_ASSERT_NONNULL(requester).clone(),
                                               ZC_ASSERT_NONNULL(dependency).clone());
    bool duplicate = false;
    for (const auto& existing : edges) {
      if (sameEdge(existing, candidate)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) edges.add(zc::mv(candidate));
  }
  return identity::InitializationPlan::from(crate.clone(), zc::mv(modules), zc::mv(edges),
                                            zc::Vector<identity::InitializationPlanBinding>());
}

}  // namespace zomlang::compiler::workspace
