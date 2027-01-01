// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/graph/module-initialization-capability.h"

#include "zc/core/debug.h"

namespace zomlang::compiler::workspace {
namespace {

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

bool sameCrate(const identity::CrateKey& left, const identity::CrateKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

struct CapabilityCandidate final {
  const ModuleInitializationActionSummary* summary = nullptr;
  const ModuleCapabilityAnchor* anchor = nullptr;
  bool taskConstruct = false;
};

int compareCandidates(const CapabilityCandidate& left, const CapabilityCandidate& right) {
  if (left.summary->moduleOrder != right.summary->moduleOrder) {
    return left.summary->moduleOrder < right.summary->moduleOrder ? -1 : 1;
  }
  if (!sameModule(left.summary->module, right.summary->module)) {
    const int moduleCompare =
        compareBytes(left.summary->module.encode().asPtr(), right.summary->module.encode().asPtr());
    if (moduleCompare != 0) return moduleCompare;
  }
  if (left.anchor != nullptr && right.anchor != nullptr) {
    if (left.anchor->span.byteStart() != right.anchor->span.byteStart()) {
      return left.anchor->span.byteStart() < right.anchor->span.byteStart() ? -1 : 1;
    }
    const int keyCompare =
        compareBytes(left.anchor->orderingKey.asPtr(), right.anchor->orderingKey.asPtr());
    if (keyCompare != 0) return keyCompare;
    if (left.anchor->span.byteEnd() != right.anchor->span.byteEnd()) {
      return left.anchor->span.byteEnd() < right.anchor->span.byteEnd() ? -1 : 1;
    }
  } else if (left.anchor != nullptr) {
    return 1;
  } else if (right.anchor != nullptr) {
    return -1;
  }
  if (left.taskConstruct != right.taskConstruct) return left.taskConstruct ? 1 : -1;
  return 0;
}

}  // namespace

ModuleCapabilityAnchor::ModuleCapabilityAnchor(identity::SourceSpan&& span,
                                               identity::DefId definition, bool taskConstruct,
                                               zc::Array<uint8_t>&& orderingKey) noexcept
    : span(zc::mv(span)),
      definition(definition),
      taskConstruct(taskConstruct),
      orderingKey(zc::mv(orderingKey)) {}

ModuleCapabilityAnchor ModuleCapabilityAnchor::clone() const {
  return ModuleCapabilityAnchor{span.clone(), definition, taskConstruct,
                                zc::heapArray(orderingKey.asPtr())};
}

MutableGlobalCapability classifyMutableGlobalCapabilities(
    zc::ArrayPtr<const ModuleInitializationActionSummary> modules) {
  MutableGlobalCapability result;
  const auto crateTaskCapable = [&](const identity::ModuleKey& module) {
    for (const auto& other : modules) {
      if (other.hasTaskConstructs && sameCrate(other.module.crate(), module.crate())) {
        return true;
      }
    }
    return false;
  };
  for (const auto& summary : modules) {
    if (!summary.hasMutableBindings) continue;
    if (!crateTaskCapable(summary.module)) continue;
    CapabilityCandidate earliestMutable;
    CapabilityCandidate earliestTask;
    bool hasMutable = false;
    bool hasTask = false;
    for (const auto& candidateSummary : modules) {
      if (!sameCrate(candidateSummary.module.crate(), summary.module.crate())) continue;
      if (candidateSummary.hasMutableBindings) {
        CapabilityCandidate candidate{
            &candidateSummary,
            candidateSummary.mutableBindingAnchor == zc::none
                ? nullptr
                : &ZC_ASSERT_NONNULL(candidateSummary.mutableBindingAnchor),
            false};
        if (!hasMutable || compareCandidates(candidate, earliestMutable) < 0) {
          earliestMutable = candidate;
          hasMutable = true;
        }
      }
      if (candidateSummary.hasTaskConstructs) {
        CapabilityCandidate candidate{
            &candidateSummary,
            candidateSummary.taskConstructAnchor == zc::none
                ? nullptr
                : &ZC_ASSERT_NONNULL(candidateSummary.taskConstructAnchor),
            true};
        if (!hasTask || compareCandidates(candidate, earliestTask) < 0) {
          earliestTask = candidate;
          hasTask = true;
        }
      }
    }
    if (!hasMutable || !hasTask) continue;
    const bool taskIsLater = compareCandidates(earliestMutable, earliestTask) < 0;
    const CapabilityCandidate& selected = taskIsLater ? earliestTask : earliestMutable;
    if (!result.unsupported || result.offendingModule == zc::none) {
      result.unsupported = true;
      result.offendingModule = selected.summary->module.clone();
      result.offendingTaskConstruct = selected.taskConstruct;
      if (selected.anchor != nullptr) {
        result.offendingSpan = selected.anchor->span.clone();
        result.offendingDefinition = selected.anchor->definition;
      }
      continue;
    }
    const auto candidateBytes = selected.summary->module.encode();
    const auto selectedBytes = ZC_ASSERT_NONNULL(result.offendingModule).encode();
    if (compareBytes(candidateBytes.asPtr(), selectedBytes.asPtr()) < 0) {
      result.offendingModule = selected.summary->module.clone();
      result.offendingTaskConstruct = selected.taskConstruct;
      if (selected.anchor != nullptr) {
        result.offendingSpan = selected.anchor->span.clone();
        result.offendingDefinition = selected.anchor->definition;
      } else {
        result.offendingSpan = zc::none;
        result.offendingDefinition = zc::none;
      }
    }
  }
  return result;
}

CrossCrateInitializationCapability classifyCrossCrateInitialization(
    zc::ArrayPtr<const identity::CrateKey> requestedRootCrates,
    zc::ArrayPtr<const ModuleInitializationActionSummary> modules) {
  CrossCrateInitializationCapability result;
  for (const auto& summary : modules) {
    if (!summary.hasDynamicInitializationActions) continue;
    const auto crateBytes = summary.module.crate().encode();
    bool isRequestedRoot = false;
    for (const auto& rootCrate : requestedRootCrates) {
      if (crateBytes.asPtr() == rootCrate.encode().asPtr()) {
        isRequestedRoot = true;
        break;
      }
    }
    if (isRequestedRoot) continue;
    if (result.offendingModule == zc::none) {
      result.unsupported = true;
      result.offendingModule = summary.module.clone();
      result.offendingCrate = summary.module.crate().clone();
      continue;
    }
    const auto selectedBytes = ZC_ASSERT_NONNULL(result.offendingModule).encode();
    const auto candidateBytes = summary.module.encode();
    if (compareBytes(candidateBytes.asPtr(), selectedBytes.asPtr()) < 0) {
      result.offendingModule = summary.module.clone();
      result.offendingCrate = summary.module.crate().clone();
    }
  }
  return result;
}

}  // namespace zomlang::compiler::workspace
