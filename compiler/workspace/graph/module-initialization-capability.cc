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

}  // namespace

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
