// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/identity/key/module-resolution-key.h"
#include "compiler/identity/key/source-key.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::binder {

/// \brief One directed dependency request on a canonical module import cycle.
class ModuleGraphCycleEdge final {
public:
  ModuleGraphCycleEdge(ModuleGraphCycleEdge&&) noexcept = default;
  ModuleGraphCycleEdge& operator=(ModuleGraphCycleEdge&&) noexcept = default;
  ZC_DISALLOW_COPY(ModuleGraphCycleEdge);

  ZC_NODISCARD static zc::Maybe<ModuleGraphCycleEdge> from(identity::ModuleResolutionKey&& request,
                                                           identity::ModuleKey&& dependency);
  ZC_NODISCARD ModuleGraphCycleEdge clone() const;
  ZC_NODISCARD const identity::ModuleResolutionKey& request() const noexcept;
  ZC_NODISCARD const identity::ModuleKey& dependency() const noexcept;

private:
  ModuleGraphCycleEdge(identity::ModuleResolutionKey&& request,
                       identity::ModuleKey&& dependency) noexcept;

  identity::ModuleResolutionKey requestValue;
  identity::ModuleKey dependencyValue;
};

/// \brief Canonical ordered cycle witness with its closing edge last.
class ModuleGraphCycleWitness final {
public:
  ModuleGraphCycleWitness(ModuleGraphCycleWitness&&) noexcept = default;
  ModuleGraphCycleWitness& operator=(ModuleGraphCycleWitness&&) noexcept = default;
  ZC_DISALLOW_COPY(ModuleGraphCycleWitness);

  ZC_NODISCARD static zc::Maybe<ModuleGraphCycleWitness> from(
      zc::Vector<ModuleGraphCycleEdge>&& edges);
  ZC_NODISCARD static zc::Maybe<ModuleGraphCycleWitness> decodeCanonical(
      zc::ArrayPtr<const uint8_t> bytes);
  ZC_NODISCARD ModuleGraphCycleWitness clone() const;
  ZC_NODISCARD zc::ArrayPtr<const ModuleGraphCycleEdge> edges() const noexcept;
  ZC_NODISCARD const ModuleGraphCycleEdge& closingEdge() const noexcept;
  ZC_NODISCARD bool usesForeignReexport() const noexcept;
  ZC_NODISCARD zc::Array<uint8_t> encodeCanonical() const;

private:
  explicit ModuleGraphCycleWitness(zc::Vector<ModuleGraphCycleEdge>&& edges) noexcept;

  zc::Vector<ModuleGraphCycleEdge> edgeValues;
};

}  // namespace zomlang::compiler::binder
