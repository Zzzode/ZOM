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

#include "compiler/identity/handle.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/array.h"
#include "zc/core/one-of.h"

namespace zomlang::compiler::type::semantic {

/// \brief One generic-parameter to closed-type mapping applied during substitution.
struct TypeSubstitution final {
  identity::GenericParameterKey parameter;
  identity::SemanticTypeId argument;
};

/// \brief Concrete subject replacing Self of a particular interface.
struct InterfaceSelfSubstitution final {
  identity::DefId interface;
  identity::SemanticTypeId subject;
};

using SubstituteTypeResult = zc::OneOf<identity::SemanticTypeId, identity::IdentityInvariant>;

/// \brief Substitutes generic type parameters through one closed semantic type.
///
/// Replaces each mapped `TypeParameter` leaf with its argument in one pass.
/// Replacement arguments may mention mapped parameters and are used as-is.
/// Unchanged composite types retain their original id without re-interning.
/// Changed sets and existential bounds are normalized before interning.
///
/// \param store Session-owned canonical semantic type store.
/// \param type Closed or parametric semantic type to substitute.
/// \param substitutions Generic-parameter mappings, with the first match used for each leaf.
/// \param interfaceSelf Optional concrete subject for the owning interface's Self.
/// \return The substituted canonical type id, or an identity invariant.
ZC_NODISCARD SubstituteTypeResult
substituteType(SemanticTypeStore& store, identity::SemanticTypeId type,
               zc::ArrayPtr<const TypeSubstitution> substitutions,
               zc::Maybe<InterfaceSelfSubstitution> interfaceSelf = zc::none);

/// \brief Resolves a substituted semantic type using only existing interner entries.
ZC_NODISCARD zc::Maybe<identity::SemanticTypeId> findSubstitutedType(
    const SemanticTypeStore& store, identity::SemanticTypeId type,
    zc::ArrayPtr<const TypeSubstitution> substitutions);

/// \brief True when the type tree contains any `TypeParameter` leaf.
///
/// A ground (fully monomorphized) type has no type-parameter branch. This
/// walks every composite branch through the canonical store, so a nominal
/// whose arguments are themselves parametric is correctly reported as
/// non-ground. Primitive and other closed leaves report false.
///
/// \param store Session-owned canonical semantic type store.
/// \param type Semantic type id to inspect.
/// \return True when at least one type-parameter leaf is reachable.
ZC_NODISCARD bool containsTypeParameter(SemanticTypeStore& store, identity::SemanticTypeId type);

/// \brief True when a type contains a generic parameter or contextual interface Self.
ZC_NODISCARD bool containsOpenType(const SemanticTypeStore& store, identity::SemanticTypeId type);

}  // namespace zomlang::compiler::type::semantic
