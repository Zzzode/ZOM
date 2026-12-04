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
  ValueType type;
  type.kindValue = ValueTypeKind::Integer;
  type.integerValue = width;
  return type;
}

zc::Maybe<ValueType> ValueType::floating(FloatFormat format) noexcept {
  if (!isFloatFormat(format)) { return zc::none; }
  ValueType type;
  type.kindValue = ValueTypeKind::Float;
  type.floatValue = format;
  return type;
}

ValueType ValueType::pointer(uint32_t addressSpace) noexcept {
  ValueType type;
  type.kindValue = ValueTypeKind::Pointer;
  type.addressSpaceValue = addressSpace;
  return type;
}

ValueType ValueType::unit() noexcept {
  ValueType type;
  type.kindValue = ValueTypeKind::Unit;
  return type;
}

zc::Maybe<ValueType> ValueType::aggregate(zc::Vector<AggregateField>&& fields) noexcept {
  if (fields.size() == 0 || fields.size() > kMaxAggregateFields) { return zc::none; }
  ValueType type;
  type.kindValue = ValueTypeKind::Aggregate;
  type.aggregateFieldsValue = zc::mv(fields);
  return type;
}

ValueType::ValueType() noexcept = default;
ValueType::~ValueType() = default;

ValueType::ValueType(const ValueType& other)
    : kindValue(other.kindValue),
      integerValue(other.integerValue),
      floatValue(other.floatValue),
      addressSpaceValue(other.addressSpaceValue),
      aggregateFieldsValue(other.aggregateFieldsValue.size()) {
  for (const auto& field : other.aggregateFieldsValue) {
    aggregateFieldsValue.add(AggregateField{zc::str(field.name), field.type});
  }
}

ValueType& ValueType::operator=(const ValueType& other) {
  if (this != &other) {
    kindValue = other.kindValue;
    integerValue = other.integerValue;
    floatValue = other.floatValue;
    addressSpaceValue = other.addressSpaceValue;
    aggregateFieldsValue = zc::Vector<AggregateField>(other.aggregateFieldsValue.size());
    for (const auto& field : other.aggregateFieldsValue) {
      aggregateFieldsValue.add(AggregateField{zc::str(field.name), field.type});
    }
  }
  return *this;
}

ValueType::ValueType(ValueType&& other) noexcept = default;
ValueType& ValueType::operator=(ValueType&& other) noexcept = default;

bool ValueType::operator==(const ValueType& other) const noexcept {
  if (kindValue != other.kindValue) { return false; }
  switch (kindValue) {
    case ValueTypeKind::Integer:
      return integerValue == other.integerValue;
    case ValueTypeKind::Float:
      return floatValue == other.floatValue;
    case ValueTypeKind::Pointer:
      return addressSpaceValue == other.addressSpaceValue;
    case ValueTypeKind::Unit:
      return true;
    case ValueTypeKind::Aggregate: {
      if (aggregateFieldsValue.size() != other.aggregateFieldsValue.size()) { return false; }
      for (size_t i = 0; i < aggregateFieldsValue.size(); ++i) {
        if (aggregateFieldsValue[i] != other.aggregateFieldsValue[i]) { return false; }
      }
      return true;
    }
  }
  return false;
}

}  // namespace zomlang::compiler::lir
