// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/stable/stable-binding-codec.h"
#include "zc/core/map.h"

namespace zomlang::compiler::binder::stable_binding_detail {

inline bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

template <typename T>
zc::Maybe<T> cloneMaybe(const zc::Maybe<T>& value) {
  ZC_IF_SOME(retained, value) { return stable_binding_detail::cloneElement(retained); }
  return zc::none;
}

template <typename T>
bool sameMaybe(const zc::Maybe<T>& left, const zc::Maybe<T>& right) {
  if ((left == zc::none) != (right == zc::none)) { return false; }
  ZC_IF_SOME(value, left) {
    ZC_IF_SOME(other, right) { return stable_binding_detail::sameElement(value, other); }
  }
  return true;
}
template <typename T>
bool inClosedRange(T value, T first, T last) {
  return value >= first && value <= last;
}

const identity::ModuleKey& moduleOf(const StableScopeOwnerKey& owner);

class StableFactIndex final {
public:
  explicit StableFactIndex(size_t capacity) { positions.reserve(capacity); }
  bool add(zc::Array<uint8_t>&& key, size_t position) {
    if (positions.find(key.asPtr()) != zc::none) { return false; }
    positions.insert(zc::mv(key), position);
    return true;
  }
  zc::Maybe<size_t> find(zc::ArrayPtr<const uint8_t> key) const {
    ZC_IF_SOME(position, positions.find(key)) { return position; }
    return zc::none;
  }

private:
  zc::HashMap<zc::Array<uint8_t>, size_t> positions;
};
template <typename Key>
zc::Maybe<size_t> find(const StableFactIndex& index, const Key& key) {
  auto bytes = StableBindingCodec<Key>::encode(key);
  return index.find(bytes.asPtr());
}

}  // namespace zomlang::compiler::binder::stable_binding_detail
