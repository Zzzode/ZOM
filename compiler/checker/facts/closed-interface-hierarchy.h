// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/facts/signature-facts.h"
#include "zc/core/function.h"

namespace zomlang::compiler::checker::signature {

using InterfaceSignatureLookup =
    zc::FunctionParam<zc::Maybe<const InterfaceSignature&>(identity::DefId)>;

/// \brief Enumerates closed interface instances in canonical parent order, starting at the
/// principal.
///
/// The lookup defines the available signature boundary. Repeated instances reached through a
/// diamond appear once. The mutable overload interns substituted parent argument types.
ZC_NODISCARD zc::Maybe<zc::Vector<InterfaceInstantiation>> closedInterfaceHierarchy(
    type::SemanticTypeStore& types, const type::semantic::ExistentialInterfaceData& principal,
    InterfaceSignatureLookup lookup);

/// \brief Enumerates a closed interface hierarchy using existing type identities.
ZC_NODISCARD zc::Maybe<zc::Vector<InterfaceInstantiation>> closedInterfaceHierarchy(
    const type::SemanticTypeStore& types, const type::semantic::ExistentialInterfaceData& principal,
    InterfaceSignatureLookup lookup);

/// \brief Resolves the unique non-generic, unconstrained impl for a closed instantiation.
ZC_NODISCARD zc::Maybe<identity::ImplId> findClosedImpl(const type::SemanticTypeStore& types,
                                                        const CheckerIdentityAuthority& identities,
                                                        zc::ArrayPtr<const ImplHead> heads,
                                                        identity::SemanticTypeId source,
                                                        const InterfaceInstantiation& interface);

}  // namespace zomlang::compiler::checker::signature
