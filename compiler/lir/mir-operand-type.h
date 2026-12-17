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

#include "compiler/mir/built-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::lir {

/// \brief Reports whether the operand's semantic type is an unsigned integer.
inline bool isUnsignedIntegerOperand(const mir::MirOperand& operand,
                                     const type::SemanticTypeStore& semanticTypes) noexcept {
  const auto id = operand.kind() == mir::MirOperandKind::Constant ? operand.constantValue().type
                                                                  : operand.place().resultType();
  const auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) { return false; }
  ZC_IF_SOME(primitive, lookup.get<type::SemanticTypeLookup>().data().primitiveKind()) {
    using type::semantic::PrimitiveKind;
    return primitive == PrimitiveKind::U8 || primitive == PrimitiveKind::U16 ||
           primitive == PrimitiveKind::U32 || primitive == PrimitiveKind::U64 ||
           primitive == PrimitiveKind::Usize;
  }
  return false;
}

/// \brief Reports whether the operand's semantic type is a pointer carrier.
///
/// Safe references, raw pointers, the null literal type, and function pointers
/// all compare as unsigned machine addresses: ordering comparisons must lower
/// to `ult/ule/ugt/uge`, never signed `slt/sle/sgt/sge`.
inline bool isPointerOperand(const mir::MirOperand& operand,
                             const type::SemanticTypeStore& semanticTypes) noexcept {
  const auto id = operand.kind() == mir::MirOperandKind::Constant ? operand.constantValue().type
                                                                  : operand.place().resultType();
  const auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) { return false; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  using namespace type::semantic;
  if (data.is<ReferenceTypeData>() || data.is<RawPointerTypeData>() ||
      data.is<FunctionTypeData>()) {
    return true;
  }
  ZC_IF_SOME(primitive, data.primitiveKind()) { return primitive == PrimitiveKind::Null; }
  return false;
}

}  // namespace zomlang::compiler::lir
