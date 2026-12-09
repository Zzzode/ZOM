// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-graph.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir::detail {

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
