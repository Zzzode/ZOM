// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/identity/handle.h"
#include "compiler/identity/key/crate-key.h"
#include "compiler/identity/key/source-key.h"
#include "zc/core/array.h"
#include "zc/core/common.h"

namespace zomlang::compiler::workspace {

/// \brief One capability anchor: a mutable binding declaration or a task
/// construct occurrence.
struct ModuleCapabilityAnchor final {
  identity::SourceSpan span;
  identity::DefId definition;
  bool taskConstruct = false;
  zc::Array<uint8_t> orderingKey;

  ModuleCapabilityAnchor(identity::SourceSpan&& span, identity::DefId definition,
                         bool taskConstruct, zc::Array<uint8_t>&& orderingKey) noexcept;
  ModuleCapabilityAnchor(ModuleCapabilityAnchor&&) noexcept = default;
  ModuleCapabilityAnchor& operator=(ModuleCapabilityAnchor&&) noexcept = default;
  ZC_DISALLOW_COPY(ModuleCapabilityAnchor);
  ZC_NODISCARD ModuleCapabilityAnchor clone() const;
};

/// \brief Per-module module-system summary of dynamic initialization actions.
struct ModuleInitializationActionSummary final {
  identity::ModuleKey module;
  bool hasDynamicInitializationActions = false;
  bool hasMutableBindings = false;
  bool hasTaskConstructs = false;
  /// \brief Deterministic topological rank of the module within its crate.
  uint32_t moduleOrder = 0;
  zc::Maybe<ModuleCapabilityAnchor> mutableBindingAnchor;
  zc::Maybe<ModuleCapabilityAnchor> taskConstructAnchor;
};

/// \brief Verified mutable-global capability violation for task-capable crates.
struct MutableGlobalCapability final {
  bool unsupported = false;
  zc::Maybe<identity::ModuleKey> offendingModule;
  bool offendingTaskConstruct = false;
  zc::Maybe<identity::SourceSpan> offendingSpan;
  zc::Maybe<identity::DefId> offendingDefinition;
};

/// \brief Verified cross-crate dynamic initialization capability fact.
///
/// Module-system validation computed whether any non-root crate requires a
/// package-DAG initialization coordinator. Milestone 3a admits single-crate
/// dynamic initialization only, so an offending dependency crate fails closed.
struct CrossCrateInitializationCapability final {
  bool unsupported = false;
  zc::Maybe<identity::ModuleKey> offendingModule;
  zc::Maybe<identity::CrateKey> offendingCrate;
};

/// \brief Classify non-root dynamic initialization actions from module summaries.
ZC_NODISCARD CrossCrateInitializationCapability
classifyCrossCrateInitialization(zc::ArrayPtr<const identity::CrateKey> requestedRootCrates,
                                 zc::ArrayPtr<const ModuleInitializationActionSummary> modules);

/// \brief Classify mutable module bindings combined with task capabilities.
ZC_NODISCARD MutableGlobalCapability
classifyMutableGlobalCapabilities(zc::ArrayPtr<const ModuleInitializationActionSummary> modules);

}  // namespace zomlang::compiler::workspace
