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

#include "compiler/lir/lir-store.h"

#include "zc/core/debug.h"

namespace zomlang::compiler::lir {
namespace {

bool isIntegerBitWidth(IntegerBitWidth width) noexcept {
  switch (width) {
    case IntegerBitWidth::Bit1:
    case IntegerBitWidth::Bit8:
    case IntegerBitWidth::Bit16:
    case IntegerBitWidth::Bit32:
    case IntegerBitWidth::Bit64:
      return true;
  }
  return false;
}

bool isFloatFormat(FloatFormat format) noexcept {
  return format == FloatFormat::Binary32 || format == FloatFormat::Binary64;
}

}  // namespace

zc::Maybe<ValueType> ValueType::integer(IntegerBitWidth width) noexcept {
  if (!isIntegerBitWidth(width)) { return zc::none; }
  return ValueType(ValueTypeKind::Integer, static_cast<uint32_t>(width));
}

zc::Maybe<ValueType> ValueType::floating(FloatFormat format) noexcept {
  if (!isFloatFormat(format)) { return zc::none; }
  return ValueType(ValueTypeKind::Float, static_cast<uint32_t>(format));
}

ValueType ValueType::pointer(uint32_t addressSpace) noexcept {
  return ValueType(ValueTypeKind::Pointer, addressSpace);
}

ValueType ValueType::unit() noexcept { return ValueType(ValueTypeKind::Unit, 0); }

zc::Maybe<ValueType> AggregateTypeTable::intern(zc::Vector<AggregateField>&& fields) {
  if (fields.empty() || fields.size() > kMaxAggregateFields) { return zc::none; }
  for (const auto& field : fields) {
    if (!contains(field.type)) { return zc::none; }
  }
  const zc::ArrayPtr<const AggregateField> key = fields.asPtr();
  ZC_IF_SOME(type, typesByLayout.find(key)) { return type; }
  ZC_IREQUIRE(layouts.size() < UINT32_MAX, "LIR aggregate type table is full");
  // The allocation address is an opaque comparison token, stable across table moves.
  if (identity.get() == nullptr) { identity = zc::heap<ValueType::TableIdentity>(); }
  const ValueType type(ValueTypeKind::Aggregate, static_cast<uint32_t>(layouts.size()),
                       reinterpret_cast<uintptr_t>(identity.get()));
  layouts.add(fields.releaseAsArray());
  typesByLayout.insert(layouts.back().asPtr(), type);
  return type;
}

zc::ArrayPtr<const AggregateField> AggregateTypeTable::fields(ValueType type) const noexcept {
  if (type.kind() != ValueTypeKind::Aggregate || !contains(type)) { return {}; }
  return layouts[type.payload].asPtr();
}

bool AggregateTypeTable::contains(ValueType type) const noexcept {
  return type.kind() != ValueTypeKind::Aggregate ||
         (type.owner == reinterpret_cast<uintptr_t>(identity.get()) &&
          type.payload < layouts.size());
}

zc::Vector<ValueType> AggregateTypeTable::import(AggregateTypeTable&& other) {
  zc::Vector<ValueType> mapping(other.layouts.size());
  other.typesByLayout.clear();
  for (auto& layout : other.layouts) {
    zc::Vector<AggregateField> fields(layout.size());
    for (auto& field : layout) {
      fields.add(AggregateField(zc::mv(field.name), other.remap(field.type, mapping.asPtr())));
    }
    auto type = intern(zc::mv(fields));
    mapping.add(ZC_ASSERT_NONNULL(type));
  }
  return mapping;
}

ValueType AggregateTypeTable::remap(ValueType type,
                                    zc::ArrayPtr<const ValueType> mapping) const noexcept {
  if (type.kind() != ValueTypeKind::Aggregate) { return type; }
  ZC_IREQUIRE(contains(type) && type.payload < mapping.size(),
              "LIR aggregate carrier does not name a source layout");
  return mapping[type.payload];
}

}  // namespace zomlang::compiler::lir
