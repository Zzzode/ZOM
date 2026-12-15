// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-graph.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir::detail {

bool functionValueMatches(const type::semantic::FunctionTypeData& type,
                          const checker::signature::CallableSignature& signature) {
  if (signature.receiver != zc::none || !signature.genericParameters.empty() ||
      signature.abi != zc::none || signature.intrinsic != zc::none ||
      signature.raises != type.raises || signature.success != type.success ||
      signature.parameters.size() != type.parameters.size()) {
    return false;
  }
  for (size_t index = 0; index < type.parameters.size(); ++index) {
    if (signature.parameters[index].type != type.parameters[index]) return false;
  }
  return true;
}

bool supportsFunctionValueResult(const type::SemanticTypeStore& types,
                                 identity::SemanticTypeId type) {
  // Code-pointer calls have no definition-specific return-borrow relation.
  if (hirType<type::semantic::ReferenceTypeData>(types, type) != zc::none) return false;
  // A raising function value returns the canonical `success | raises` union.
  // A reference hidden in either component is equally untrackable through a
  // code-pointer call, so every alternative must be inspected recursively.
  ZC_IF_SOME(unionType, hirType<type::semantic::UnionTypeData>(types, type)) {
    for (const auto alternative : unionType.alternatives) {
      if (!supportsFunctionValueResult(types, alternative)) return false;
    }
  }
  ZC_IF_SOME(tuple, hirType<type::semantic::TupleTypeData>(types, type)) {
    for (const auto element : tuple.elements) {
      if (!supportsFunctionValueResult(types, element)) return false;
    }
  }
  ZC_IF_SOME(array, hirType<type::semantic::FixedArrayTypeData>(types, type)) {
    return supportsFunctionValueResult(types, array.element);
  }
  return true;
}

zc::Maybe<HirIndirection> hirIndirection(const type::SemanticTypeStore& types,
                                         identity::SemanticTypeId type) {
  auto lookup = types.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (data.is<type::semantic::ReferenceTypeData>()) {
    const auto& reference = data.get<type::semantic::ReferenceTypeData>();
    return HirIndirection{reference.referent, reference.mutability, false};
  }
  if (data.is<type::semantic::RawPointerTypeData>()) {
    const auto& pointer = data.get<type::semantic::RawPointerTypeData>();
    return HirIndirection{pointer.pointee, pointer.mutability, true};
  }
  return zc::none;
}

bool edgeTypeMatches(HirEdgeType expected, identity::SemanticTypeId actual,
                     const type::SemanticTypeStore& types) {
  switch (expected) {
    case HirEdgeType::Any:
      return true;
    case HirEdgeType::Bool:
      return isBoolSemanticType(types, actual);
    case HirEdgeType::I64:
      return isI64SemanticType(types, actual);
    case HirEdgeType::IntegerIndex: {
      auto lookup = types.get(actual);
      if (!lookup.is<type::SemanticTypeLookup>()) return false;
      const auto& data = lookup.get<type::SemanticTypeLookup>().data();
      if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
      const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
      return kind >= type::semantic::PrimitiveKind::I8 &&
             kind <= type::semantic::PrimitiveKind::Usize;
    }
    case HirEdgeType::TaskHandle: {
      // The core intrinsic also admits a raw ABI handle.
      auto type = types.get(actual);
      return type.is<type::SemanticTypeLookup>() &&
             (type.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>() ||
              isI64SemanticType(types, actual));
    }
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::hir::detail
