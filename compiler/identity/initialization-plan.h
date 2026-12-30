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
#include "zc/core/memory.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::identity {

/// \brief Dependency relation represented by one initialization-plan edge.
enum class InitializationPlanEdgeKind : uint8_t {
  Import = 0x01,
  ForeignReexport = 0x02,
  ModuleAlias = 0x03,
  BindingDependency = 0x04
};

/// \brief One dependency edge whose dependency must initialize before its requester.
struct InitializationPlanEdge final {
  InitializationPlanEdgeKind kind;
  ModuleKey requester;
  ModuleKey dependency;

  InitializationPlanEdge(InitializationPlanEdgeKind kind, ModuleKey&& requester,
                         ModuleKey&& dependency) noexcept
      : kind(kind), requester(zc::mv(requester)), dependency(zc::mv(dependency)) {}
  InitializationPlanEdge(InitializationPlanEdge&&) noexcept = default;
  InitializationPlanEdge& operator=(InitializationPlanEdge&&) noexcept = default;
  ZC_DISALLOW_COPY(InitializationPlanEdge);
};

/// \brief One module-scope binding record in declaration source order.
struct InitializationPlanBinding final {
  ModuleKey module;
  DefId definition;
  uint32_t sourceOrdinal = 0;
  zc::Vector<DefId> dependencies;

  InitializationPlanBinding(ModuleKey&& module, DefId definition, uint32_t sourceOrdinal,
                            zc::Vector<DefId>&& dependencies)
      : module(zc::mv(module)),
        definition(definition),
        sourceOrdinal(sourceOrdinal),
        dependencies(zc::mv(dependencies)) {}
  InitializationPlanBinding(InitializationPlanBinding&&) noexcept = default;
  InitializationPlanBinding& operator=(InitializationPlanBinding&&) noexcept = default;
  ZC_DISALLOW_COPY(InitializationPlanBinding);
};

/// \brief Immutable crate-wide topological initialization plan.
class InitializationPlan final {
public:
  InitializationPlan(InitializationPlan&&) noexcept = default;
  InitializationPlan& operator=(InitializationPlan&&) noexcept = default;
  ZC_DISALLOW_COPY(InitializationPlan);

  ZC_NODISCARD static zc::Maybe<InitializationPlan> from(
      CrateKey&& crate, zc::Vector<ModuleKey>&& modules, zc::Vector<InitializationPlanEdge>&& edges,
      zc::Vector<InitializationPlanBinding>&& bindings);
  ZC_NODISCARD const CrateKey& crate() const noexcept;
  /// \brief Module nodes in deterministic topological order (dependencies first).
  ZC_NODISCARD zc::ArrayPtr<const ModuleKey> moduleOrder() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const InitializationPlanEdge> edges() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const InitializationPlanBinding> bindings() const noexcept;

private:
  InitializationPlan(CrateKey&& crate, zc::Vector<ModuleKey>&& moduleOrder,
                     zc::Vector<InitializationPlanEdge>&& edges,
                     zc::Vector<InitializationPlanBinding>&& bindings) noexcept;

  CrateKey crateValue;
  zc::Vector<ModuleKey> moduleOrderValue;
  zc::Vector<InitializationPlanEdge> edgeValues;
  zc::Vector<InitializationPlanBinding> bindingValues;
};

}  // namespace zomlang::compiler::identity
