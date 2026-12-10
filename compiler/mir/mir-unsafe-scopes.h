// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/mir/built-mir.h"

namespace zomlang::compiler::mir {

struct MirUnsafeScopeEntry final {
  MirSourceScopeId scope;
  MirBlockId block;
  uint32_t statementOrdinal;

  constexpr bool operator==(const MirUnsafeScopeEntry&) const noexcept = default;
};

/// \brief Computes the stack of active unsafe entries on arrival at each block.
///
/// All incoming CFG edges must carry the same stack, including the exact entry
/// site for each scope. Every terminal path must leave all unsafe scopes.
ZC_NODISCARD zc::Maybe<zc::Array<zc::Vector<MirUnsafeScopeEntry>>> computeUnsafeScopeEntries(
    const MirFunction& function);

}  // namespace zomlang::compiler::mir
