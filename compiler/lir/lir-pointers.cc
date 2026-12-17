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
// See the License for the specific language governing permissions and limitations
// under the License.

#include "compiler/lir/lir-function-lowerer-internal.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {

using type::semantic::RawPointerTypeData;
using type::semantic::ReferenceTypeData;

PointerAttributes ModuleLowerer::referenceAttributes(SemanticTypeId type) {
  ZC_IF_SOME(data, typeData(type)) {
    if (!data.is<ReferenceTypeData>()) { return {}; }
    const auto& reference = data.get<ReferenceTypeData>();
    const auto referentCarrier = carrier(reference.referent);
    if (referentCarrier == zc::none) { return {}; }
    const auto layout = this->layout(ZC_ASSERT_NONNULL(referentCarrier));
    PointerAttributes attributes;
    attributes.nonNull = true;
    // A zero-sized referent still has a one-byte ABI alignment; emit align 1
    // and no dereferenceable bytes rather than the illegal dereferenceable(0).
    attributes.alignBytes = layout.alignment == 0 ? 1 : layout.alignment;
    attributes.dereferenceableBytes = layout.bytes;
    return attributes;
  }
  return {};
}

zc::Maybe<SemanticTypeId> ModuleLowerer::unwrapReferenceChain(SemanticTypeId type) const {
  using namespace type::semantic;
  zc::HashSet<SemanticTypeId> visited;
  auto current = type;
  while (true) {
    if (visited.contains(current)) { return zc::none; }
    visited.insert(current);
    ZC_IF_SOME(data, typeData(current)) {
      if (!data.is<ReferenceTypeData>()) { return current; }
      current = data.get<ReferenceTypeData>().referent;
    } else {
      return zc::none;
    }
  }
}

bool ModuleLowerer::containsReferenceType(SemanticTypeId type) {
  using namespace type::semantic;
  zc::Vector<SemanticTypeId> pending;
  zc::HashSet<SemanticTypeId> visited;
  pending.add(type);
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.removeLast();
    if (visited.contains(id)) { continue; }
    visited.insert(id);
    ZC_IF_SOME(data, typeData(id)) {
      if (data.is<ReferenceTypeData>()) { return true; }
      if (data.is<RawPointerTypeData>()) {
        // Raw pointers cross C by value; their pointee is still inspected so a
        // reference hidden behind one pointer (or inside a pointed-to record)
        // is rejected. Raw-pointer-to-raw-pointer chains contain no reference.
        pending.add(data.get<RawPointerTypeData>().pointee);
      } else if (data.is<TupleTypeData>()) {
        for (const auto element : data.get<TupleTypeData>().elements) { pending.add(element); }
      } else if (data.is<ObjectTypeData>()) {
        for (const auto& field : data.get<ObjectTypeData>().fields) { pending.add(field.type); }
      } else if (data.is<FixedArrayTypeData>()) {
        pending.add(data.get<FixedArrayTypeData>().element);
      } else if (data.is<UnionTypeData>()) {
        for (const auto alternative : data.get<UnionTypeData>().alternatives) {
          pending.add(alternative);
        }
      } else if (data.is<SliceTypeData>()) {
        pending.add(data.get<SliceTypeData>().element);
      } else if (data.is<DynamicArrayTypeData>()) {
        pending.add(data.get<DynamicArrayTypeData>().element);
      } else if (data.is<FunctionTypeData>()) {
        // A function pointer is a C pointer carrier, but its signature may
        // mention safe references; walk parameters, result, and raises so a
        // `fn(&T) -> ...` declaration cannot bypass the FFI boundary.
        const auto& function = data.get<FunctionTypeData>();
        for (const auto parameter : function.parameters) { pending.add(parameter); }
        pending.add(function.success);
        ZC_IF_SOME(raises, function.raises) { pending.add(raises); }
      } else if (data.is<NominalTypeData>()) {
        // Resolve the physical recipe so self-referential pointer records are
        // walked through their fields; the visited set breaks the cycle.
        static_cast<void>(carrier(id));
        ZC_IF_SOME(recipe, recipes.find(id)) {
          for (const auto& field : recipe.fields) { pending.add(field.type); }
        }
      }
    }
  }
  return false;
}

}  // namespace zomlang::compiler::lir::detail
