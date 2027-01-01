// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/ast/node-id.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/inference/checked-facts-fwd.h"
#include "compiler/identity/handle.h"
#include "compiler/identity/key/source-key.h"
#include "zc/core/array.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker {

/// \brief One module-scope value binding in deterministic source order.
struct ModuleInitializationBinding final {
  identity::DefId definition;
  uint32_t sourceOrdinal = 0;
  bool dynamicInitialization = false;
  bool mutableBinding = false;
  zc::Vector<identity::DefId> dependencies;
  identity::SourceSpan sourceSpan;
  zc::Array<uint8_t> orderingKey;
};

/// \brief One supported task construct (spawn, join, or scope) in a module body.
enum class ModuleTaskConstructKind : uint8_t { Spawn = 1, Join = 2, Scope = 3 };

struct ModuleInitializationTaskConstruct final {
  identity::SourceSpan sourceSpan;
  ModuleTaskConstructKind kind = ModuleTaskConstructKind::Spawn;
  uint32_t preorder = 0;

  ModuleInitializationTaskConstruct(identity::SourceSpan&& sourceSpan, ModuleTaskConstructKind kind,
                                    uint32_t preorder) noexcept;
  ModuleInitializationTaskConstruct(ModuleInitializationTaskConstruct&&) noexcept = default;
  ModuleInitializationTaskConstruct& operator=(ModuleInitializationTaskConstruct&&) noexcept =
      default;
  ZC_DISALLOW_COPY(ModuleInitializationTaskConstruct);
  ZC_NODISCARD ModuleInitializationTaskConstruct clone() const;
};

/// \brief One non-import initialization dependency cycle in one module.
struct ModuleInitializationCycleFailure final {
  identity::DefId referencingDefinition;
  identity::DefId closingDefinition;
  identity::SourceSpan primarySpan;
  identity::SourceSpan closingSpan;
};

/// \brief Read-only checker projection of one module's initialization bindings.
struct ModuleInitializationAnalysis final {
  identity::ModuleKey module;
  zc::Vector<ModuleInitializationBinding> bindings;
  zc::Vector<ModuleInitializationCycleFailure> cycles;
  bool hasMutableBindings = false;

  ZC_NODISCARD bool hasDynamicInitializationActions() const noexcept {
    for (const auto& binding : bindings) {
      if (binding.dynamicInitialization) return true;
    }
    return false;
  }
};

/// \brief Analyze module-scope value bindings and local initialization cycles.
///
/// Returns absent when the bound module and identity authority do not agree on
/// the verified inventory or a module-scope declaration cannot be represented.
ZC_NODISCARD zc::Maybe<ModuleInitializationAnalysis> analyzeModuleInitialization(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    bool rootCrate = true);

/// \brief Collect one module's supported task constructs (spawn, join, scope)
/// in deterministic source order.
ZC_NODISCARD zc::Maybe<zc::Vector<ModuleInitializationTaskConstruct>> collectModuleTaskConstructs(
    const CheckerBoundModuleView& boundModule, const checked::VerifiedCheckedFacts& facts);

}  // namespace zomlang::compiler::checker
