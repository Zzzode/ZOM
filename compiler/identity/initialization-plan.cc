// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/identity/initialization-plan.h"

#include "compiler/basic/sort.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::identity {
namespace {

constexpr uint64_t kMaximumModules = 4096;
constexpr uint64_t kMaximumEdges = 1024 * 1024;
constexpr uint64_t kMaximumBindings = 1024 * 1024;

int compareBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] < right[index]) { return -1; }
    if (left[index] > right[index]) { return 1; }
  }
  if (left.size() < right.size()) { return -1; }
  if (left.size() > right.size()) { return 1; }
  return 0;
}

bool sameModule(const ModuleKey& left, const ModuleKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return leftBytes.asPtr() == rightBytes.asPtr();
}

bool sameCrate(const CrateKey& left, const CrateKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return leftBytes.asPtr() == rightBytes.asPtr();
}

bool sameEdge(const InitializationPlanEdge& left, const InitializationPlanEdge& right) {
  return left.kind == right.kind && sameModule(left.requester, right.requester) &&
         sameModule(left.dependency, right.dependency);
}

bool encodeEdgeLess(const InitializationPlanEdge& left, const InitializationPlanEdge& right) {
  const auto leftRequester = left.requester.encode();
  const auto rightRequester = right.requester.encode();
  const int requesterCompare = compareBytes(leftRequester.asPtr(), rightRequester.asPtr());
  if (requesterCompare != 0) { return requesterCompare < 0; }
  const auto leftDependency = left.dependency.encode();
  const auto rightDependency = right.dependency.encode();
  const int dependencyCompare = compareBytes(leftDependency.asPtr(), rightDependency.asPtr());
  if (dependencyCompare != 0) { return dependencyCompare < 0; }
  return static_cast<uint8_t>(left.kind) < static_cast<uint8_t>(right.kind);
}

}  // namespace

InitializationPlan::InitializationPlan(CrateKey&& crate, zc::Vector<ModuleKey>&& moduleOrder,
                                       zc::Vector<InitializationPlanEdge>&& edges,
                                       zc::Vector<InitializationPlanBinding>&& bindings) noexcept
    : crateValue(zc::mv(crate)),
      moduleOrderValue(zc::mv(moduleOrder)),
      edgeValues(zc::mv(edges)),
      bindingValues(zc::mv(bindings)) {}

zc::Maybe<InitializationPlan> InitializationPlan::from(
    CrateKey&& crate, zc::Vector<ModuleKey>&& modules, zc::Vector<InitializationPlanEdge>&& edges,
    zc::Vector<InitializationPlanBinding>&& bindings) {
  if (modules.size() == 0 || modules.size() > kMaximumModules || edges.size() > kMaximumEdges ||
      bindings.size() > kMaximumBindings) {
    return zc::none;
  }
  const auto bytesLess = [](zc::ArrayPtr<const uint8_t> left,
                            zc::ArrayPtr<const uint8_t> right) noexcept {
    return compareBytes(left, right) < 0;
  };
  basic::stableSortByKey(
      modules, [](const ModuleKey& module) { return module.encode(); }, bytesLess);
  for (size_t index = 0; index < modules.size(); ++index) {
    if (!sameCrate(modules[index].crate(), crate)) { return zc::none; }
    if (index != 0 && sameModule(modules[index - 1], modules[index])) { return zc::none; }
  }
  for (const auto& edge : edges) {
    if (!sameCrate(edge.requester.crate(), crate) || !sameCrate(edge.dependency.crate(), crate)) {
      return zc::none;
    }
    bool hasRequester = false;
    bool hasDependency = false;
    for (const auto& module : modules) {
      if (sameModule(module, edge.requester)) { hasRequester = true; }
      if (sameModule(module, edge.dependency)) { hasDependency = true; }
    }
    if (!hasRequester || !hasDependency) { return zc::none; }
  }
  basic::stableSort(edges.asPtr(), encodeEdgeLess);
  for (size_t index = 1; index < edges.size(); ++index) {
    if (sameEdge(edges[index - 1], edges[index])) { return zc::none; }
  }
  // Kahn topological ordering with canonical ModuleKey byte-order tie-break.
  zc::Vector<size_t> remainingDependencies;
  remainingDependencies.resize(modules.size());
  for (auto& count : remainingDependencies) { count = 0; }
  for (const auto& edge : edges) {
    if (sameModule(edge.requester, edge.dependency)) { return zc::none; }
    for (size_t index = 0; index < modules.size(); ++index) {
      if (sameModule(modules[index], edge.requester)) {
        ++remainingDependencies[index];
        break;
      }
    }
  }
  zc::Vector<uint8_t> emitted;
  emitted.resize(modules.size());
  for (auto& value : emitted) { value = 0; }
  zc::Vector<ModuleKey> ordered(modules.size());
  for (size_t count = 0; count < modules.size(); ++count) {
    size_t selected = modules.size();
    for (size_t index = 0; index < modules.size(); ++index) {
      if (emitted[index] != 0 || remainingDependencies[index] != 0) { continue; }
      if (selected == modules.size()) {
        selected = index;
        continue;
      }
      const auto candidateBytes = modules[index].encode();
      const auto selectedBytes = modules[selected].encode();
      if (compareBytes(candidateBytes.asPtr(), selectedBytes.asPtr()) < 0) { selected = index; }
    }
    if (selected == modules.size()) { return zc::none; }
    emitted[selected] = 1;
    ordered.add(modules[selected].clone());
    for (const auto& edge : edges) {
      if (!sameModule(edge.dependency, modules[selected]) ||
          sameModule(edge.requester, modules[selected])) {
        continue;
      }
      for (size_t index = 0; index < modules.size(); ++index) {
        if (sameModule(modules[index], edge.requester)) {
          ZC_IREQUIRE(remainingDependencies[index] != 0, "dependence count underflow");
          --remainingDependencies[index];
          break;
        }
      }
    }
  }
  if (ordered.size() != modules.size()) { return zc::none; }
  for (const auto& binding : bindings) {
    bool modulePresent = false;
    for (const auto& module : modules) {
      if (sameModule(module, binding.module)) {
        modulePresent = true;
        break;
      }
    }
    if (!modulePresent || !binding.definition.isValid()) { return zc::none; }
    for (size_t index = 0; index < binding.dependencies.size(); ++index) {
      if (!binding.dependencies[index].isValid()) { return zc::none; }
      for (size_t prior = 0; prior < index; ++prior) {
        if (binding.dependencies[prior] == binding.dependencies[index]) { return zc::none; }
      }
    }
  }
  basic::stableSort(bindings.asPtr(), [](const auto& left, const auto& right) {
    const auto leftModule = left.module.encode();
    const auto rightModule = right.module.encode();
    const int moduleCompare = compareBytes(leftModule.asPtr(), rightModule.asPtr());
    if (moduleCompare != 0) { return moduleCompare < 0; }
    if (left.sourceOrdinal != right.sourceOrdinal) {
      return left.sourceOrdinal < right.sourceOrdinal;
    }
    return left.definition < right.definition;
  });
  for (size_t start = 0; start < bindings.size();) {
    size_t end = start + 1;
    while (end < bindings.size() && sameModule(bindings[end].module, bindings[start].module)) {
      ++end;
    }
    for (size_t index = start; index < end; ++index) {
      if (bindings[index].sourceOrdinal != index - start) { return zc::none; }
      for (size_t prior = start; prior < index; ++prior) {
        if (bindings[prior].definition == bindings[index].definition) { return zc::none; }
      }
    }
    start = end;
  }
  return InitializationPlan(zc::mv(crate), zc::mv(ordered), zc::mv(edges), zc::mv(bindings));
}

const CrateKey& InitializationPlan::crate() const noexcept { return crateValue; }

zc::ArrayPtr<const ModuleKey> InitializationPlan::moduleOrder() const noexcept {
  return moduleOrderValue.asPtr();
}

zc::ArrayPtr<const InitializationPlanEdge> InitializationPlan::edges() const noexcept {
  return edgeValues.asPtr();
}

zc::ArrayPtr<const InitializationPlanBinding> InitializationPlan::bindings() const noexcept {
  return bindingValues.asPtr();
}

}  // namespace zomlang::compiler::identity
