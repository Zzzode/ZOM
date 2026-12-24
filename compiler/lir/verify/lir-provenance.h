// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include "compiler/lir/verify/lir-verifier.h"

namespace zomlang::compiler::lir::detail {

/// \brief Verifies role-safe typed vtable provenance for one function.
///
/// The returned finding carries the function-relative block ordinal and
/// one-based statement index; the caller fills in the owning function's
/// instance fields.
ZC_NODISCARD zc::Maybe<LirVerificationFinding> verifyFunctionProvenance(const Module& module,
                                                                        const Function& function,
                                                                        uint32_t functionIndex);

/// \brief Resolves a vtable layout by its complete closed interface key.
ZC_NODISCARD zc::Maybe<const InterfaceVtableLayout&> findVtableLayout(
    const Module& module, const InterfaceInstanceId& interfaceId) noexcept;

/// \brief Verifies module-level vtable layouts, proofs, thunks, and bindings.
ZC_NODISCARD zc::Maybe<LirVerificationFinding> verifyVtableMetadata(const Module& module) noexcept;

}  // namespace zomlang::compiler::lir::detail
