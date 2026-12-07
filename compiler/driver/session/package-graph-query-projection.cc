// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/package/crate-graph.h"
#include "compiler/package/package-resolver.h"
#include "compiler/workspace/query/binding/incremental-package-graph-query-input.h"

namespace zomlang::compiler::workspace::incremental_binding_query {

zc::Maybe<CanonicalPackageGraph> CanonicalPackageGraph::fromVerified(
    const package::ResolutionOutput& resolution, const package::VerifiedCrateGraph& crateGraph) {
  zc::Vector<StablePackageQueryKey> packages(resolution.packages().size());
  for (const auto& record : resolution.packages()) {
    auto package = StablePackageQueryKey::fromVerified(record.key());
    if (package == zc::none) { return zc::none; }
    ZC_IF_SOME(value, package) { packages.add(zc::mv(value)); }
  }
  zc::Vector<StablePackageDependencyQueryKey> resolvedEdges(resolution.edges().size());
  for (const auto& edge : resolution.edges()) {
    auto projected = StablePackageDependencyQueryKey::fromVerified(edge);
    if (projected == zc::none) { return zc::none; }
    ZC_IF_SOME(value, projected) { resolvedEdges.add(zc::mv(value)); }
  }
  zc::Vector<StablePackageDependencyQueryKey> selectedEdges(crateGraph.packageEdges().size());
  for (const auto& edge : crateGraph.packageEdges()) {
    auto projected = StablePackageDependencyQueryKey::fromVerified(edge);
    if (projected == zc::none) { return zc::none; }
    ZC_IF_SOME(value, projected) { selectedEdges.add(zc::mv(value)); }
  }
  zc::Vector<StableCrateQueryKey> crates(crateGraph.crates().size());
  for (const auto& crate : crateGraph.crates()) {
    auto projected = StableCrateQueryKey::fromVerified(crate);
    if (projected == zc::none) { return zc::none; }
    ZC_IF_SOME(value, projected) { crates.add(zc::mv(value)); }
  }
  zc::Vector<StableCrateDependencyQueryKey> crateEdges(crateGraph.edges().size());
  for (const auto& edge : crateGraph.edges()) {
    auto projected = StableCrateDependencyQueryKey::fromVerified(edge);
    if (projected == zc::none) { return zc::none; }
    ZC_IF_SOME(value, projected) { crateEdges.add(zc::mv(value)); }
  }
  return fromCanonical(zc::mv(packages), zc::mv(resolvedEdges), zc::mv(selectedEdges),
                       zc::mv(crates), zc::mv(crateEdges));
}

}  // namespace zomlang::compiler::workspace::incremental_binding_query
