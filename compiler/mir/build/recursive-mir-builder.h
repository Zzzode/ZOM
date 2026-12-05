// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/hir/hir-module.h"
#include "compiler/mir/built-mir.h"

namespace zomlang::compiler::mir {

struct UnsupportedHirConstruct final {
  ir::CompactSpan span;
};

struct InvalidHirInput final {};

using RecursiveMirResult = zc::OneOf<MirFunction, UnsupportedHirConstruct, InvalidHirInput>;

/// \brief Lowers a verified function by following its statement and expression edges.
[[nodiscard]] RecursiveMirResult buildRecursiveFunction(
    const hir::VerifiedHirModule& module, const hir::HirFunctionDeclaration& declaration,
    const checker::CheckerIdentityAuthority& identities, const type::SemanticTypeStore& types,
    checker::marker::MarkerProofEngine& proofs, identity::DefId copyMarker);

/// \brief Lowers the initializer of a module-owned value.
[[nodiscard]] RecursiveMirResult buildModuleInitializer(const hir::VerifiedHirModule& module,
                                                        const hir::HirValueDeclaration& declaration,
                                                        checker::marker::MarkerProofEngine& proofs,
                                                        identity::DefId copyMarker);

}  // namespace zomlang::compiler::mir
