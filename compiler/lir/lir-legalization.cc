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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/lir/lir-function-lowerer-internal.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {
namespace {

using checker::signature::CanonicalConstValue;
using checker::signature::CanonicalConstValueTag;
using checker::signature::IntegerSign;
using type::semantic::PrimitiveKind;

bool isIntegerPowPrimitive(PrimitiveKind kind) noexcept {
  switch (kind) {
    case PrimitiveKind::I8:
    case PrimitiveKind::I16:
    case PrimitiveKind::I32:
    case PrimitiveKind::I64:
    case PrimitiveKind::Isize:
    case PrimitiveKind::U8:
    case PrimitiveKind::U16:
    case PrimitiveKind::U32:
    case PrimitiveKind::U64:
    case PrimitiveKind::Usize:
      return true;
    default:
      return false;
  }
}

bool isSignedPowPrimitive(PrimitiveKind kind) noexcept {
  switch (kind) {
    case PrimitiveKind::I8:
    case PrimitiveKind::I16:
    case PrimitiveKind::I32:
    case PrimitiveKind::I64:
    case PrimitiveKind::Isize:
      return true;
    default:
      return false;
  }
}

/// \brief Decodes a non-negative constant exponent representable by its type.
zc::Maybe<uint64_t> decodePowExponent(const CanonicalConstValue& value, PrimitiveKind kind,
                                      ValueType carrier) {
  if (value.tag() != CanonicalConstValueTag::Integer) return zc::none;
  auto integer = value.integerValue();
  if (integer == zc::none || ZC_ASSERT_NONNULL(integer).sign != IntegerSign::NonNegative) {
    return zc::none;
  }
  const auto magnitude = ZC_ASSERT_NONNULL(integer).magnitude.asPtr();
  if (magnitude.size() > sizeof(uint64_t)) return zc::none;
  uint64_t exponent = 0;
  for (const auto byte : magnitude) { exponent = (exponent << 8) | byte; }
  if (carrier.kind() != ValueTypeKind::Integer) return zc::none;
  const unsigned width = static_cast<unsigned>(carrier.integerWidth());
  if (width == 0 || width > 64) return zc::none;
  const uint64_t maximum =
      isSignedPowPrimitive(kind)
          ? (width == 64 ? (uint64_t{1} << 63) - 1 : (uint64_t{1} << (width - 1)) - 1)
          : (width == 64 ? UINT64_MAX : (uint64_t{1} << width) - 1);
  if (exponent > maximum) return zc::none;
  return exponent;
}

}  // namespace

bool FunctionLowerer::lowerPower(uint32_t destination, const mir::MirArithmeticRvalue& arithmetic) {
  note("power requires an integer base and a non-negative constant integer exponent");
  const auto resultData = module.typeData(arithmetic.resultType);
  if (resultData == zc::none) return false;
  auto primitive = ZC_ASSERT_NONNULL(resultData).primitiveKind();
  if (primitive == zc::none || !isIntegerPowPrimitive(ZC_ASSERT_NONNULL(primitive))) return false;
  if (operandType(arithmetic.left) != arithmetic.resultType ||
      operandType(arithmetic.right) != arithmetic.resultType) {
    return false;
  }
  const auto target = local(destination);
  if (target == zc::none || ZC_ASSERT_NONNULL(target).kind() != ValueTypeKind::Integer ||
      ZC_ASSERT_NONNULL(target).integerWidth() == IntegerBitWidth::Bit1) {
    return false;
  }
  if (arithmetic.right.kind() != mir::MirOperandKind::Constant) return false;
  const auto& exponentConstant = arithmetic.right.constantValue();
  auto exponent = decodePowExponent(exponentConstant.value, ZC_ASSERT_NONNULL(primitive),
                                    ZC_ASSERT_NONNULL(target));
  if (exponent == zc::none) return false;
  auto base = operand(arithmetic.left);
  if (base == zc::none) return false;
  auto baseValue = zc::mv(ZC_ASSERT_NONNULL(base));
  const auto baseCarrier = operandCarrier(baseValue);
  if (baseCarrier == zc::none || ZC_ASSERT_NONNULL(baseCarrier) != ZC_ASSERT_NONNULL(target)) {
    return false;
  }
  const uint64_t value = ZC_ASSERT_NONNULL(exponent);
  if (value == 0) {
    statements.add(Statement::assign(destination, integerOperand(ZC_ASSERT_NONNULL(target), 1)));
    return true;
  }
  if (value == 1) {
    statements.add(Statement::assign(destination, zc::mv(baseValue)));
    return true;
  }
  // Left-to-right binary exponentiation: one square per lower bit and one
  // multiply per set bit computes O(log n) products from one base evaluation.
  unsigned highest = 0;
  for (uint64_t probe = value; probe > 1; probe >>= 1) { ++highest; }
  Operand current = baseValue.clone();
  for (unsigned bit = highest; bit-- > 0;) {
    const auto squared = temporary(ZC_ASSERT_NONNULL(target));
    statements.add(
        Statement::arithmetic(squared, ArithmeticOp::Mul, current.clone(), current.clone()));
    current = Operand::localUse(squared);
    if (((value >> bit) & 1U) != 0) {
      const auto shifted = temporary(ZC_ASSERT_NONNULL(target));
      statements.add(
          Statement::arithmetic(shifted, ArithmeticOp::Mul, current.clone(), baseValue.clone()));
      current = Operand::localUse(shifted);
    }
  }
  statements.add(Statement::assign(destination, zc::mv(current)));
  return true;
}

zc::Maybe<uint32_t> ModuleLowerer::fieldIndex(SemanticTypeId id, DefId field) {
  // Resolving the type first declares its recipe for a nominal used only
  // behind a reference.
  if (carrier(id) == zc::none) return zc::none;
  ZC_IF_SOME(recipe, recipes.find(id)) {
    uint32_t physical = recipe.tagged ? 1 : 0;
    for (const auto& member : recipe.fields) {
      auto resolved = carrier(member.type);
      if (resolved == zc::none) return zc::none;
      const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
      if (member.name == field) { return zeroSized ? kZeroSizedFieldIndex : physical; }
      if (!zeroSized) { ++physical; }
    }
  }
  return zc::none;
}

zc::Maybe<size_t> ModuleLowerer::orderedFieldCount(SemanticTypeId type) {
  ZC_IF_SOME(data, typeData(type)) {
    using namespace type::semantic;
    if (data.is<TupleTypeData>()) { return data.get<TupleTypeData>().elements.size(); }
    if (data.is<FixedArrayTypeData>()) {
      const auto length = data.get<FixedArrayTypeData>().length;
      if (length > static_cast<uint64_t>(SIZE_MAX)) return zc::none;
      return static_cast<size_t>(length);
    }
    if (data.is<ObjectTypeData>()) { return data.get<ObjectTypeData>().fields.size(); }
  }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::orderedFieldIndex(SemanticTypeId type, uint32_t index) {
  ZC_IF_SOME(data, typeData(type)) {
    using namespace type::semantic;
    if (data.is<TupleTypeData>()) {
      const auto& elements = data.get<TupleTypeData>().elements;
      if (index >= elements.size()) return zc::none;
      uint32_t physical = 0;
      for (uint32_t i = 0; i <= index; ++i) {
        auto resolved = carrier(elements[i]);
        if (resolved == zc::none) return zc::none;
        const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
        if (i == index) return zeroSized ? kZeroSizedFieldIndex : physical;
        if (!zeroSized) { ++physical; }
      }
      return zc::none;
    }
    if (data.is<FixedArrayTypeData>()) {
      const auto& array = data.get<FixedArrayTypeData>();
      if (index >= array.length) return zc::none;
      auto resolved = carrier(array.element);
      if (resolved == zc::none) return zc::none;
      if (ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit) {
        return kZeroSizedFieldIndex;
      }
      return index;
    }
    if (data.is<ObjectTypeData>()) {
      const auto& fields = data.get<ObjectTypeData>().fields;
      if (index >= fields.size()) return zc::none;
      uint32_t physical = 0;
      for (uint32_t i = 0; i <= index; ++i) {
        if (fields[i].presence != FieldPresence::Required) return zc::none;
        auto resolved = carrier(fields[i].type);
        if (resolved == zc::none) return zc::none;
        const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
        if (i == index) return zeroSized ? kZeroSizedFieldIndex : physical;
        if (!zeroSized) { ++physical; }
      }
      return zc::none;
    }
  }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::variantFieldIndex(SemanticTypeId enumType, DefId variant,
                                                     uint32_t logicalIndex, SemanticTypeId result) {
  ZC_IF_SOME(recipe, recipes.find(enumType)) {
    if (!recipe.tagged) return zc::none;
    SemanticTypeId expected;
    bool found = false;
    for (const auto& field : recipe.variantFields) {
      if (field.name == variant && field.logicalIndex == logicalIndex) {
        expected = field.type;
        found = true;
        break;
      }
    }
    if (!found) return zc::none;
    if (result.isValid() && result != expected) return zc::none;
    uint32_t physical = 1;
    for (const auto& entry : recipe.fields) {
      auto resolved = carrier(entry.type);
      if (resolved == zc::none) return zc::none;
      const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
      if (entry.logicalIndex == logicalIndex && entry.type == expected) {
        return zeroSized ? kZeroSizedFieldIndex : physical;
      }
      if (!zeroSized) { ++physical; }
    }
  }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::variantPayloadIndex(SemanticTypeId enumType, DefId variant,
                                                       SemanticTypeId resultType) {
  ZC_IF_SOME(recipe, recipes.find(enumType)) {
    if (!recipe.tagged) return zc::none;
    zc::Maybe<uint32_t> found;
    for (const auto& field : recipe.variantFields) {
      if (field.name != variant) continue;
      if (resultType.isValid() && field.type != resultType) continue;
      auto index = variantFieldIndex(enumType, variant, field.logicalIndex, field.type);
      if (index == zc::none) return zc::none;
      if (found != zc::none) return zc::none;
      found = index;
    }
    return found;
  }
  return zc::none;
}

bool ModuleLowerer::isVariant(SemanticTypeId enumType, DefId variant) const {
  ZC_IF_SOME(recipe, recipes.find(enumType)) {
    if (!recipe.tagged) return false;
    for (const auto id : recipe.variants) {
      if (id == variant) return true;
    }
    for (const auto& field : recipe.variantFields) {
      if (field.name == variant) return true;
    }
  }
  return false;
}

zc::Maybe<uint32_t> ModuleLowerer::extractionIndex(SemanticTypeId source, SemanticTypeId success,
                                                   uint32_t field, SemanticTypeId result,
                                                   DefId variant) {
  if (success.isValid()) {
    if (field != 1) return zc::none;
    ZC_IF_SOME(record, errorUnionCarriers.find(ErrorUnionRole{source, success})) {
      if (result == success) {
        if (record.payloadFields.size() < 1) return zc::none;
        return record.payloadFields[0];
      }
      for (uint32_t i = 0; i < record.residuals.size(); ++i) {
        if (record.residuals[i] == result) {
          if (i + 1 >= record.payloadFields.size()) return zc::none;
          return record.payloadFields[i + 1];
        }
      }
    }
    return zc::none;
  }
  if (carrier(source) == zc::none) return zc::none;
  if (variant.isValid()) {
    if (field == 0) return zc::none;
    return variantFieldIndex(source, variant, field - 1, result);
  }
  ZC_IF_SOME(recipe, recipes.find(source)) {
    if (recipe.tagged) {
      if (field == 0) return uint32_t{0};
      const uint32_t logical = field - 1;
      uint32_t physical = 1;
      for (const auto& entry : recipe.fields) {
        auto resolved = carrier(entry.type);
        if (resolved == zc::none) return zc::none;
        const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
        if (entry.logicalIndex == logical && entry.type == result) {
          return zeroSized ? kZeroSizedFieldIndex : physical;
        }
        if (!zeroSized) { ++physical; }
      }
      return zc::none;
    }
    if (field >= recipe.fields.size()) return zc::none;
    uint32_t physical = 0;
    for (uint32_t i = 0; i <= field; ++i) {
      auto resolved = carrier(recipe.fields[i].type);
      if (resolved == zc::none) return zc::none;
      const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
      if (i == field) {
        if (result.isValid() && result != recipe.fields[i].type) return zc::none;
        return zeroSized ? kZeroSizedFieldIndex : physical;
      }
      if (!zeroSized) { ++physical; }
    }
    return zc::none;
  }
  ZC_IF_SOME(data, typeData(source)) {
    using namespace type::semantic;
    if (data.is<TupleTypeData>()) {
      const auto& elements = data.get<TupleTypeData>().elements;
      if (field >= elements.size()) return zc::none;
      if (result.isValid() && result != elements[field]) return zc::none;
      uint32_t physical = 0;
      for (uint32_t i = 0; i <= field; ++i) {
        auto resolved = carrier(elements[i]);
        if (resolved == zc::none) return zc::none;
        const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
        if (i == field) return zeroSized ? kZeroSizedFieldIndex : physical;
        if (!zeroSized) { ++physical; }
      }
      return zc::none;
    }
    if (data.is<FixedArrayTypeData>()) {
      const auto& array = data.get<FixedArrayTypeData>();
      if (field >= array.length) return zc::none;
      if (result.isValid() && result != array.element) return zc::none;
      auto resolved = carrier(array.element);
      if (resolved == zc::none) return zc::none;
      const uint32_t physical = field;
      return ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit ? kZeroSizedFieldIndex
                                                                       : physical;
    }
    if (data.is<ObjectTypeData>()) {
      const auto& fields = data.get<ObjectTypeData>().fields;
      if (field >= fields.size()) return zc::none;
      if (fields[field].presence != FieldPresence::Required) return zc::none;
      if (result.isValid() && result != fields[field].type) return zc::none;
      uint32_t physical = 0;
      for (uint32_t i = 0; i <= field; ++i) {
        auto resolved = carrier(fields[i].type);
        if (resolved == zc::none) return zc::none;
        const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
        if (i == field) return zeroSized ? kZeroSizedFieldIndex : physical;
        if (!zeroSized) { ++physical; }
      }
      return zc::none;
    }
    if (data.is<UnionTypeData>()) {
      const auto& alternatives = data.get<UnionTypeData>().alternatives;
      if (field >= alternatives.size()) return zc::none;
      if (result.isValid() && result != alternatives[field]) return zc::none;
      auto tag = unionAlternativeTag(source, alternatives[field]);
      if (tag == zc::none) return zc::none;
      ZC_IF_SOME(successes, errorUnionSuccesses.find(source)) {
        if (successes.size() != 1) return zc::none;
        ZC_IF_SOME(record, errorUnionCarriers.find(ErrorUnionRole{source, successes[0]})) {
          if (ZC_ASSERT_NONNULL(tag) >= record.payloadFields.size()) return zc::none;
          return record.payloadFields[ZC_ASSERT_NONNULL(tag)];
        }
      }
      return zc::none;
    }
  }
  return field;
}

zc::Maybe<uint32_t> ModuleLowerer::errorUnionPayloadIndex(SemanticTypeId valueType,
                                                          SemanticTypeId successType,
                                                          uint32_t tag) {
  ZC_IF_SOME(record, errorUnionCarriers.find(ErrorUnionRole{valueType, successType})) {
    if (tag >= record.payloadFields.size()) return zc::none;
    return record.payloadFields[tag];
  }
  return zc::none;
}

bool ModuleLowerer::isRaisingIntEntry(const Callable& callable) {
  if (!callable.resultSuccess.isValid()) return false;
  if (callable.resultCarrier == zc::none ||
      ZC_ASSERT_NONNULL(callable.resultCarrier).kind() != ValueTypeKind::Aggregate) {
    return false;
  }
  const auto data = typeData(callable.resultSuccess);
  if (data == zc::none) return false;
  const auto kind = ZC_ASSERT_NONNULL(data).primitiveKind();
  return kind != zc::none && ZC_ASSERT_NONNULL(kind) == PrimitiveKind::I32;
}

bool ModuleLowerer::isRaisingUnitEntry(const Callable& callable) {
  if (!callable.resultSuccess.isValid()) return false;
  if (callable.resultCarrier == zc::none ||
      ZC_ASSERT_NONNULL(callable.resultCarrier).kind() != ValueTypeKind::Aggregate) {
    return false;
  }
  auto success = carrier(callable.resultSuccess);
  return success != zc::none && ZC_ASSERT_NONNULL(success).kind() == ValueTypeKind::Unit;
}

bool ModuleLowerer::isRaisingEntry(const Callable& callable) {
  return isRaisingIntEntry(callable) || isRaisingUnitEntry(callable);
}

}  // namespace zomlang::compiler::lir::detail
