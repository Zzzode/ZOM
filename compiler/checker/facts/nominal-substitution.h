// Copyright (c) 2026 Zode.Z. All rights reserved.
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
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/array.h"

namespace zomlang::compiler::checker::signature {

/// \brief Builds the positional generic-parameter to type-argument mapping for
/// one nominal instantiation.
///
/// Pairs `NominalSignature.genericParameters[i].parameter` with
/// `NominalTypeData.arguments[i]` after validating arity, ordinal position,
/// parameter uniqueness, generic-parameter ownership of the nominal, and that
/// every parameter is a type parameter. Returns false when any validation
/// fails; on success `output` holds one `TypeSubstitution` per parameter,
/// ready for `type::semantic::substituteType`.
///
/// \param identities Session identity authority resolving parameter records.
/// \param definition The nominal definition the signature and subject name.
/// \param nominalSignature The nominal's materialized signature.
/// \param subject The resolved nominal type carrying the instantiation args.
/// \param output Appended substitution list; untouched on failure.
/// \return True when the positional mapping is fully validated.
bool nominalTypeSubstitutions(const CheckerIdentityAuthority& identities,
                              identity::DefId definition,
                              const NominalSignature& nominalSignature,
                              const type::semantic::NominalTypeData& subject,
                              zc::Vector<type::semantic::TypeSubstitution>& output);

}  // namespace zomlang::compiler::checker::signature
