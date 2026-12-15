// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/type/error-union-type.h"

#include "compiler/basic/sort.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::type::semantic {

namespace {

zc::Maybe<const UnionTypeData&> unionData(const SemanticTypeStore& store,
                                          identity::SemanticTypeId type) {
  auto lookup = store.get(type);
  if (!lookup.is<SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<SemanticTypeLookup>().data();
  if (!data.is<UnionTypeData>()) return zc::none;
  return data.get<UnionTypeData>();
}

struct KeyedAlternative final {
  identity::SemanticTypeId type;
  zc::Array<uint8_t> key;
};

zc::Maybe<zc::Array<uint8_t>> canonicalKey(const SemanticTypeStore& store,
                                           identity::SemanticTypeId type) {
  auto lookup = store.get(type);
  if (!lookup.is<SemanticTypeLookup>()) return zc::none;
  return zc::heapArray(lookup.get<SemanticTypeLookup>().key().bytes());
}

}  // namespace

zc::Maybe<uint32_t> ErrorUnionShape::tagFor(identity::SemanticTypeId alternative) const noexcept {
  for (const auto& residual : residuals) {
    if (residual.type == alternative) return residual.tag;
  }
  return zc::none;
}

zc::Maybe<ErrorUnionShape> flattenErrorUnionShape(const SemanticTypeStore& store,
                                                  identity::SemanticTypeId success,
                                                  identity::SemanticTypeId raises) {
  if (!success.isValid() || !raises.isValid()) return zc::none;
  if (canonicalKey(store, success) == zc::none || canonicalKey(store, raises) == zc::none) {
    return zc::none;
  }
  zc::Vector<identity::SemanticTypeId> alternatives;
  ZC_IF_SOME(unionDataOfRaises, unionData(store, raises)) {
    for (const auto alternative : unionDataOfRaises.alternatives) { alternatives.add(alternative); }
  } else {
    alternatives.add(raises);
  }
  zc::Vector<KeyedAlternative> keyed;
  for (const auto alternative : alternatives) {
    auto key = canonicalKey(store, alternative);
    if (key == zc::none) return zc::none;
    bool duplicate = false;
    for (const auto& existing : keyed) {
      if (existing.type == alternative) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    keyed.add(KeyedAlternative{alternative, zc::mv(ZC_ASSERT_NONNULL(key))});
  }
  if (keyed.empty()) return zc::none;
  basic::stableSort(keyed.asPtr(), [](const KeyedAlternative& left, const KeyedAlternative& right) {
    return left.key.asPtr() < right.key.asPtr();
  });
  ErrorUnionShape shape{success, {}};
  uint32_t tag = 1;
  for (auto& alternative : keyed) {
    if (alternative.type == success) continue;
    shape.residuals.add(ErrorUnionResidual{alternative.type, tag++});
  }
  if (shape.residuals.empty()) return zc::none;
  return shape;
}

zc::Maybe<ErrorUnionShape> errorUnionShapeOfType(const SemanticTypeStore& store,
                                                 identity::SemanticTypeId type,
                                                 identity::SemanticTypeId success) {
  ZC_IF_SOME(unionDataOfType, unionData(store, type)) {
    bool hasSuccess = false;
    zc::Vector<KeyedAlternative> keyed;
    for (const auto alternative : unionDataOfType.alternatives) {
      if (alternative == success) {
        hasSuccess = true;
        continue;
      }
      auto key = canonicalKey(store, alternative);
      if (key == zc::none) return zc::none;
      keyed.add(KeyedAlternative{alternative, zc::mv(ZC_ASSERT_NONNULL(key))});
    }
    if (!hasSuccess || keyed.empty()) return zc::none;
    basic::stableSort(keyed.asPtr(),
                      [](const KeyedAlternative& left, const KeyedAlternative& right) {
                        return left.key.asPtr() < right.key.asPtr();
                      });
    ErrorUnionShape shape{success, {}};
    uint32_t tag = 1;
    for (auto& alternative : keyed) {
      shape.residuals.add(ErrorUnionResidual{alternative.type, tag++});
    }
    return shape;
  }
  return zc::none;
}

zc::Maybe<identity::SemanticTypeId> canonicalErrorUnionType(SemanticTypeStore& store,
                                                            identity::SemanticTypeId success,
                                                            identity::SemanticTypeId raises) {
  zc::Vector<identity::SemanticTypeId> flat;
  const auto appendFlat = [&](identity::SemanticTypeId id) {
    ZC_IF_SOME(unionDataOfId, unionData(store, id)) {
      for (const auto alternative : unionDataOfId.alternatives) flat.add(alternative);
    } else {
      flat.add(id);
    }
    return true;
  };
  if (!appendFlat(success) || !appendFlat(raises)) return zc::none;
  zc::Vector<KeyedAlternative> keyed;
  for (const auto alternative : flat) {
    auto key = canonicalKey(store, alternative);
    if (key == zc::none) return zc::none;
    bool duplicate = false;
    for (const auto& existing : keyed) {
      if (existing.type == alternative) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    keyed.add(KeyedAlternative{alternative, zc::mv(ZC_ASSERT_NONNULL(key))});
  }
  if (keyed.size() < 2) return zc::none;
  basic::stableSort(keyed.asPtr(), [](const KeyedAlternative& left, const KeyedAlternative& right) {
    return left.key.asPtr() < right.key.asPtr();
  });
  zc::Vector<identity::SemanticTypeId> alternatives;
  for (const auto& alternative : keyed) alternatives.add(alternative.type);
  auto canonical = store.canonicalizeClosed(TypeData(UnionTypeData{zc::mv(alternatives)}));
  if (!canonical.is<CanonicalTypeData>()) return zc::none;
  auto interned = store.intern(zc::mv(canonical).get<CanonicalTypeData>());
  if (!interned.is<SemanticTypeInterned>()) return zc::none;
  return interned.get<SemanticTypeInterned>().id;
}

bool residualAcceptedByRaises(const SemanticTypeStore& store, identity::SemanticTypeId residual,
                              identity::SemanticTypeId raises) {
  if (residual == raises) return true;
  ZC_IF_SOME(residualData, unionData(store, residual)) {
    if (residualData.alternatives.empty()) return false;
    for (const auto alternative : residualData.alternatives) {
      if (!residualAcceptedByRaises(store, alternative, raises)) return false;
    }
    return true;
  }
  ZC_IF_SOME(raisesData, unionData(store, raises)) {
    for (const auto alternative : raisesData.alternatives) {
      if (alternative == residual) return true;
    }
  }
  return false;
}

bool errorUnionAlternativesContained(const SemanticTypeStore& store, identity::SemanticTypeId type,
                                     identity::SemanticTypeId expectation) {
  if (type == expectation) return true;
  ZC_IF_SOME(unionDataOfType, unionData(store, type)) {
    ZC_IF_SOME(unionDataOfExpectation, unionData(store, expectation)) {
      for (const auto alternative : unionDataOfType.alternatives) {
        bool found = false;
        for (const auto candidate : unionDataOfExpectation.alternatives) {
          if (candidate == alternative) {
            found = true;
            break;
          }
        }
        if (!found) return false;
      }
      return true;
    }
  }
  return false;
}

}  // namespace zomlang::compiler::type::semantic
