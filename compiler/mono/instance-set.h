// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/identity/brand.h"
#include "compiler/identity/semantic/context-fingerprint.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ir/ir-identity.h"
#include "compiler/mir/built-mir.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/memory.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::ownership {
class CheckedMir;
}  // namespace zomlang::compiler::ownership

namespace zomlang::compiler::mono {

/// \brief Fixed instance-count budget for one module's fixpoint expansion.
///
/// With the slice-1 admitted carrier set of two scalars and no
/// generic-to-generic edges, the reachable count is bounded by twice the
/// number of generic definitions; the fixed limit only guards resource use.
constexpr uint64_t kMonomorphizationInstanceBudget = 256;

/// \brief Fixed budget on type carrier slots rewritten across all instances.
constexpr uint64_t kMonomorphizationSubstitutionNodeBudget = 1ull << 20;

/// \brief One monomorphized instance paired with its canonical symbol identity.
struct MonoInstance final {
  ir::InstanceId identity;
  mir::MirFunction body;
  /// \brief Length-framed canonical instance identity, also the final sort key.
  zc::Array<uint8_t> identityFrame;
  /// \brief Source span of the root call edge that first demanded this instance.
  ir::CompactSpan callSiteSpan;
};

/// \brief Private fixpoint output awaiting structure validation.
class MonoInstanceSetCandidate final {
public:
  MonoInstanceSetCandidate(MonoInstanceSetCandidate&&) noexcept = default;
  MonoInstanceSetCandidate& operator=(MonoInstanceSetCandidate&&) noexcept = delete;
  ZC_DISALLOW_COPY(MonoInstanceSetCandidate);

private:
  MonoInstanceSetCandidate(const ownership::CheckedMir& source,
                           zc::Vector<MonoInstance>&& instances) noexcept;

  const ownership::CheckedMir& source;
  zc::Vector<MonoInstance> instances;

  friend class MonoInstanceSetBuilder;
  friend class MonoInstanceSetVerifier;
};

/// \brief Immutable verified monomorphized instance set for one module.
///
/// Published per module in the same checkSources transaction as executable
/// MIR verification; an empty set is a valid published artifact for a module
/// with zero Instance edges.
class VerifiedMonoInstanceSet final {
public:
  ~VerifiedMonoInstanceSet() noexcept(false);
  VerifiedMonoInstanceSet(VerifiedMonoInstanceSet&&) noexcept;
  VerifiedMonoInstanceSet& operator=(VerifiedMonoInstanceSet&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedMonoInstanceSet);

  ZC_NODISCARD identity::SemanticContextBrand semanticContext() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MonoInstance> instances() const noexcept;
  ZC_NODISCARD const ir::SourceFileTable& sourceFiles() const noexcept;

private:
  struct Impl;
  explicit VerifiedMonoInstanceSet(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;

  friend VerifiedMonoInstanceSet publishMonoInstanceSet(
      identity::SemanticContextBrand semanticContext, identity::ModuleId module,
      const ir::SourceFileTable& sourceFiles, zc::Vector<MonoInstance>&& instances);
};

/// \brief Internal publication entry point defined beside the artifact Impl.
ZC_NODISCARD VerifiedMonoInstanceSet publishMonoInstanceSet(
    identity::SemanticContextBrand semanticContext, identity::ModuleId module,
    const ir::SourceFileTable& sourceFiles, zc::Vector<MonoInstance>&& instances);

}  // namespace zomlang::compiler::mono
