// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/identity/initialization-plan.h"

#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::identity {
namespace {

using tests::test_identity_detail::coreCrate;
using tests::test_identity_detail::crate;
using tests::test_identity_detail::scalar;

ModuleKey module(const CrateKey& owner, zc::StringPtr name) {
  zc::Vector<ModulePathSegment> path;
  path.add(scalar<ModulePathSegment>(name));
  auto result = ModuleKey::from(owner.clone(), zc::mv(path));
  ZC_REQUIRE(result != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

int compareBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] < right[index]) return -1;
    if (left[index] > right[index]) return 1;
  }
  if (left.size() < right.size()) return -1;
  if (left.size() > right.size()) return 1;
  return 0;
}

int compareModules(const ModuleKey& left, const ModuleKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return compareBytes(leftBytes.asPtr(), rightBytes.asPtr());
}

bool sameModule(const ModuleKey& left, const ModuleKey& right) {
  return compareModules(left, right) == 0;
}

bool sameCrate(const CrateKey& left, const CrateKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return leftBytes.asPtr() == rightBytes.asPtr();
}

InitializationPlanEdge edge(InitializationPlanEdgeKind kind, const ModuleKey& requester,
                            const ModuleKey& dependency) {
  return InitializationPlanEdge(kind, requester.clone(), dependency.clone());
}

}  // namespace

ZC_TEST("InitializationPlan sorts modules, edges, and bindings canonically") {
  const auto owner = crate();
  const auto root = module(owner, "root"_zc);
  const auto beta = module(owner, "beta"_zc);
  const auto alpha = module(owner, "alpha"_zc);
  const auto leaf = module(owner, "leaf"_zc);
  const auto gamma = module(owner, "gamma"_zc);
  zc::Vector<ModuleKey> modules;
  modules.add(root.clone());
  modules.add(beta.clone());
  modules.add(alpha.clone());
  modules.add(leaf.clone());
  modules.add(gamma.clone());
  zc::Vector<InitializationPlanEdge> edges;
  edges.add(edge(InitializationPlanEdgeKind::Import, root, alpha));
  edges.add(edge(InitializationPlanEdgeKind::Import, root, beta));
  edges.add(edge(InitializationPlanEdgeKind::Import, alpha, leaf));
  edges.add(edge(InitializationPlanEdgeKind::Import, beta, leaf));
  edges.add(edge(InitializationPlanEdgeKind::ModuleAlias, gamma, leaf));
  auto definitions = tests::makeTestDefinitionIds(3);
  zc::Vector<DefId> alphaDependencies;
  alphaDependencies.add(definitions[2]);
  alphaDependencies.add(definitions[1]);
  zc::Vector<DefId> rootDependencies;
  rootDependencies.add(definitions[1]);
  zc::Vector<InitializationPlanBinding> bindings;
  bindings.add(InitializationPlanBinding(root.clone(), definitions[0], 0, zc::Vector<DefId>()));
  bindings.add(InitializationPlanBinding(alpha.clone(), definitions[1], 0, zc::Vector<DefId>()));
  bindings.add(
      InitializationPlanBinding(alpha.clone(), definitions[2], 1, zc::mv(alphaDependencies)));
  auto plan =
      InitializationPlan::from(owner.clone(), zc::mv(modules), zc::mv(edges), zc::mv(bindings));
  ZC_REQUIRE(plan != zc::none);
  const auto& value = ZC_REQUIRE_NONNULL(plan);
  ZC_EXPECT(sameCrate(value.crate(), owner));
  const auto order = value.moduleOrder();
  ZC_REQUIRE(order.size() == 5);
  // Canonical byte order is length-prefixed, so four-byte segments precede
  // five-byte segments. After `leaf`, the ready set is beta, alpha, gamma;
  // `root` becomes ready after `alpha` and wins the tie-break before `gamma`.
  ZC_EXPECT(compareModules(beta, alpha) < 0);
  ZC_EXPECT(compareModules(alpha, gamma) < 0);
  ZC_EXPECT(compareModules(root, gamma) < 0);
  ZC_EXPECT(sameModule(order[0], leaf));
  ZC_EXPECT(sameModule(order[1], beta));
  ZC_EXPECT(sameModule(order[2], alpha));
  ZC_EXPECT(sameModule(order[3], root));
  ZC_EXPECT(sameModule(order[4], gamma));

  const auto sortedEdges = value.edges();
  ZC_REQUIRE(sortedEdges.size() == 5);
  for (size_t index = 1; index < sortedEdges.size(); ++index) {
    const auto previousRequester = sortedEdges[index - 1].requester.encode();
    const auto currentRequester = sortedEdges[index].requester.encode();
    const int requesterCompare = compareBytes(previousRequester.asPtr(), currentRequester.asPtr());
    ZC_EXPECT(requesterCompare <= 0);
    if (requesterCompare == 0) {
      const auto previousDependency = sortedEdges[index - 1].dependency.encode();
      const auto currentDependency = sortedEdges[index].dependency.encode();
      ZC_EXPECT(compareBytes(previousDependency.asPtr(), currentDependency.asPtr()) < 0);
    }
  }
  const auto sortedBindings = value.bindings();
  ZC_REQUIRE(sortedBindings.size() == 3);
  for (size_t index = 1; index < sortedBindings.size(); ++index) {
    const auto previousModule = sortedBindings[index - 1].module.encode();
    const auto currentModule = sortedBindings[index].module.encode();
    const int moduleCompare = compareBytes(previousModule.asPtr(), currentModule.asPtr());
    ZC_EXPECT(moduleCompare < 0 || (moduleCompare == 0 && sortedBindings[index - 1].sourceOrdinal <
                                                              sortedBindings[index].sourceOrdinal));
  }
  ZC_EXPECT(definitions.size() == 3);
}

ZC_TEST("InitializationPlan rejects malformed module and edge sets") {
  const auto owner = crate();
  const auto a = module(owner, "a"_zc);
  const auto b = module(owner, "b"_zc);
  const auto foreign = module(coreCrate(), "foreign"_zc);
  ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::Vector<ModuleKey>(),
                                     zc::Vector<InitializationPlanEdge>(),
                                     zc::Vector<InitializationPlanBinding>()) == zc::none);
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    modules.add(foreign.clone());
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::Vector<InitializationPlanBinding>()) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    modules.add(a.clone());
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::Vector<InitializationPlanBinding>()) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    zc::Vector<InitializationPlanEdge> edges;
    edges.add(edge(InitializationPlanEdgeKind::Import, a, b));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules), zc::mv(edges),
                                       zc::Vector<InitializationPlanBinding>()) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    modules.add(b.clone());
    zc::Vector<InitializationPlanEdge> edges;
    edges.add(edge(InitializationPlanEdgeKind::Import, a, b));
    edges.add(edge(InitializationPlanEdgeKind::Import, a, b));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules), zc::mv(edges),
                                       zc::Vector<InitializationPlanBinding>()) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    modules.add(b.clone());
    zc::Vector<InitializationPlanEdge> edges;
    edges.add(edge(InitializationPlanEdgeKind::Import, a, b));
    edges.add(edge(InitializationPlanEdgeKind::Import, b, a));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules), zc::mv(edges),
                                       zc::Vector<InitializationPlanBinding>()) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    zc::Vector<InitializationPlanEdge> edges;
    edges.add(edge(InitializationPlanEdgeKind::Import, a, a));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules), zc::mv(edges),
                                       zc::Vector<InitializationPlanBinding>()) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    zc::Vector<InitializationPlanEdge> edges;
    edges.add(edge(InitializationPlanEdgeKind::Import, a, foreign));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules), zc::mv(edges),
                                       zc::Vector<InitializationPlanBinding>()) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    auto definitions = tests::makeTestDefinitionIds(1);
    zc::Vector<InitializationPlanBinding> bindings;
    bindings.add(InitializationPlanBinding(a.clone(), DefId{}, 0, zc::Vector<DefId>()));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::mv(bindings)) == zc::none);
    zc::Vector<ModuleKey> otherModules;
    otherModules.add(a.clone());
    zc::Vector<InitializationPlanBinding> unknownBindings;
    unknownBindings.add(
        InitializationPlanBinding(b.clone(), definitions[0], 0, zc::Vector<DefId>()));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(otherModules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::mv(unknownBindings)) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    auto definitions = tests::makeTestDefinitionIds(1);
    zc::Vector<DefId> duplicateDependencies;
    duplicateDependencies.add(definitions[0]);
    duplicateDependencies.add(definitions[0]);
    zc::Vector<InitializationPlanBinding> bindings;
    bindings.add(
        InitializationPlanBinding(a.clone(), definitions[0], 0, zc::mv(duplicateDependencies)));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::mv(bindings)) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    auto definitions = tests::makeTestDefinitionIds(2);
    zc::Vector<InitializationPlanBinding> bindings;
    bindings.add(InitializationPlanBinding(a.clone(), definitions[0], 1, zc::Vector<DefId>()));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::mv(bindings)) == zc::none);
    zc::Vector<ModuleKey> duplicateModules;
    duplicateModules.add(a.clone());
    zc::Vector<InitializationPlanBinding> duplicateDefinitions;
    duplicateDefinitions.add(
        InitializationPlanBinding(a.clone(), definitions[0], 0, zc::Vector<DefId>()));
    duplicateDefinitions.add(
        InitializationPlanBinding(a.clone(), definitions[0], 1, zc::Vector<DefId>()));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(duplicateModules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::mv(duplicateDefinitions)) == zc::none);
  }
  {
    zc::Vector<ModuleKey> modules;
    modules.add(a.clone());
    auto definitions = tests::makeTestDefinitionIds(1);
    zc::Vector<DefId> invalidDependency;
    invalidDependency.add(DefId{});
    zc::Vector<InitializationPlanBinding> bindings;
    bindings.add(
        InitializationPlanBinding(a.clone(), definitions[0], 0, zc::mv(invalidDependency)));
    ZC_EXPECT(InitializationPlan::from(owner.clone(), zc::mv(modules),
                                       zc::Vector<InitializationPlanEdge>(),
                                       zc::mv(bindings)) == zc::none);
  }
}

}  // namespace zomlang::compiler::identity
