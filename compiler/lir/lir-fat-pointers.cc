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

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/lir/lir-function-lowerer-internal.h"
#include "compiler/lir/mir-operand-type.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {
namespace {

using checker::signature::CanonicalConstValue;
using checker::signature::CanonicalConstValueTag;

struct SliceShape final {
  ValueType carrier;
  ValueType data;
  ValueType length;
};

struct LogicalField final {
  DefId name;
  SemanticTypeId type;
  uint32_t logicalIndex = 0;
};

bool resolveSliceShape(ModuleLowerer& module, SemanticTypeId type, SliceShape& shape) {
  const auto resolved = module.carrier(type);
  if (resolved == zc::none) { return false; }
  const auto carrier = ZC_ASSERT_NONNULL(resolved);
  if (carrier.kind() != ValueTypeKind::Aggregate) { return false; }
  const auto fields = module.layouts.fields(carrier);
  if (fields.size() != 2) { return false; }
  if (fields[0].type != ValueType::pointer(0) || fields[1].type.kind() != ValueTypeKind::Integer ||
      fields[1].type.integerWidth() == IntegerBitWidth::Bit1) {
    return false;
  }
  shape = SliceShape{carrier, fields[0].type, fields[1].type};
  return true;
}

zc::Maybe<zc::StringPtr> fieldName(const ModuleLowerer& module, DefId field) {
  ZC_IF_SOME(identities, module.metadata.identities) {
    ZC_IF_SOME(definition, identities.definition(field)) { return definition.record().name(); }
  }
  return zc::none;
}

zc::Maybe<zc::Vector<zc::Maybe<Operand>>> structFieldConstants(
    ModuleLowerer& module, const CanonicalConstValue& value,
    zc::ArrayPtr<const LogicalField> logicalFields) {
  zc::Vector<zc::Maybe<Operand>> result;
  for (size_t i = 0; i < logicalFields.size(); ++i) { result.add(zc::none); }
  const auto objectFields = value.objectFields();
  const auto elements = value.elements();
  if (objectFields == zc::none && elements == zc::none) {
    if (value.tag() != CanonicalConstValueTag::Unit) { return zc::none; }
    for (size_t i = 0; i < logicalFields.size(); ++i) {
      const auto resolved = module.carrier(logicalFields[i].type);
      if (resolved == zc::none || ZC_ASSERT_NONNULL(resolved).kind() != ValueTypeKind::Unit) {
        return zc::none;
      }
      auto lowered = module.constant(CanonicalConstValue::unit(), logicalFields[i].type);
      if (lowered == zc::none) { return zc::none; }
      result[i] = zc::mv(ZC_ASSERT_NONNULL(lowered));
    }
    return result;
  }
  if (objectFields != zc::none) {
    const auto fields = ZC_ASSERT_NONNULL(objectFields);
    zc::Vector<uint8_t> used;
    for (size_t k = 0; k < fields.size(); ++k) { used.add(0); }
    for (size_t i = 0; i < logicalFields.size(); ++i) {
      const auto& field = logicalFields[i];
      const auto name = fieldName(module, field.name);
      zc::Maybe<size_t> match;
      if (name != zc::none) {
        for (size_t k = 0; k < fields.size(); ++k) {
          if (used[k] != 0) { continue; }
          if (fields[k].name.text() == ZC_ASSERT_NONNULL(name)) {
            match = k;
            used[k] = 1;
            break;
          }
        }
      } else if (fields.size() == logicalFields.size() && used[i] == 0) {
        match = i;
        used[i] = 1;
      }
      const auto resolved = module.carrier(field.type);
      if (resolved == zc::none) { return zc::none; }
      const bool zeroSized = ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit;
      if (match == zc::none) {
        if (!zeroSized) { return zc::none; }
        auto lowered = module.constant(CanonicalConstValue::unit(), field.type);
        if (lowered == zc::none) { return zc::none; }
        result[i] = zc::mv(ZC_ASSERT_NONNULL(lowered));
        continue;
      }
      auto lowered = module.constant(fields[ZC_ASSERT_NONNULL(match)].value, field.type);
      if (lowered == zc::none) { return zc::none; }
      result[i] = zc::mv(ZC_ASSERT_NONNULL(lowered));
    }
    for (const auto byte : used) {
      if (byte == 0) { return zc::none; }
    }
    return result;
  }
  const auto values = ZC_ASSERT_NONNULL(elements);
  if (values.size() != logicalFields.size()) { return zc::none; }
  for (size_t i = 0; i < logicalFields.size(); ++i) {
    auto lowered = module.constant(values[i], logicalFields[i].type);
    if (lowered == zc::none) { return zc::none; }
    result[i] = zc::mv(ZC_ASSERT_NONNULL(lowered));
  }
  return result;
}

}  // namespace

// --- ModuleLowerer aggregate constants and fat-pointer helpers ------------

zc::Maybe<Operand> ModuleLowerer::zeroConstant(ValueType carrier) {
  switch (carrier.kind()) {
    case ValueTypeKind::Integer:
      return integerOperand(carrier, 0);
    case ValueTypeKind::Float: {
      auto value = FloatConstant::from(carrier, 0);
      if (value == zc::none) { return zc::none; }
      return Operand::constant(zc::mv(ZC_ASSERT_NONNULL(value)));
    }
    case ValueTypeKind::Pointer: {
      auto value = NullPointerConstant::from(carrier);
      if (value == zc::none) { return zc::none; }
      return Operand::constant(zc::mv(ZC_ASSERT_NONNULL(value)));
    }
    case ValueTypeKind::Unit:
      return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
    case ValueTypeKind::Aggregate: {
      zc::Vector<Operand> members;
      for (const auto& field : layouts.fields(carrier)) {
        auto member = zeroConstant(field.type);
        if (member == zc::none) { return zc::none; }
        members.add(zc::mv(ZC_ASSERT_NONNULL(member)));
      }
      auto aggregate = AggregateConstant::from(layouts, carrier, zc::mv(members));
      if (aggregate == zc::none) { return zc::none; }
      return Operand::constant(zc::mv(ZC_ASSERT_NONNULL(aggregate)));
    }
  }
  ZC_UNREACHABLE;
}

zc::Maybe<uint32_t> ModuleLowerer::zeroSizedDataGlobal() {
  ZC_IF_SOME(ordinal, zeroSizedGlobalOrdinal) { return ordinal; }
  const auto byteType = integerType(IntegerBitWidth::Bit8);
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("byte"), byteType));
  auto carrier = layouts.intern(zc::mv(fields));
  if (carrier == zc::none) { return zc::none; }
  zc::Vector<Operand> members;
  members.add(integerOperand(byteType, 0));
  auto constant = AggregateConstant::from(layouts, ZC_ASSERT_NONNULL(carrier), zc::mv(members));
  if (constant == zc::none) { return zc::none; }
  const auto ordinal = addGlobal(Operand::constant(zc::mv(ZC_ASSERT_NONNULL(constant))));
  zeroSizedGlobalOrdinal = ordinal;
  return ordinal;
}

bool ModuleLowerer::containsFatPointer(SemanticTypeId type) {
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
      if (data.is<SliceTypeData>() || data.is<ExistentialTypeData>() ||
          data.is<DynamicArrayTypeData>()) {
        return true;
      }
      if (data.is<TupleTypeData>()) {
        for (const auto element : data.get<TupleTypeData>().elements) { pending.add(element); }
      } else if (data.is<ObjectTypeData>()) {
        for (const auto& field : data.get<ObjectTypeData>().fields) { pending.add(field.type); }
      } else if (data.is<FixedArrayTypeData>()) {
        pending.add(data.get<FixedArrayTypeData>().element);
      } else if (data.is<UnionTypeData>()) {
        for (const auto alternative : data.get<UnionTypeData>().alternatives) {
          pending.add(alternative);
        }
      } else if (data.is<ReferenceTypeData>()) {
        pending.add(data.get<ReferenceTypeData>().referent);
      } else if (data.is<RawPointerTypeData>()) {
        pending.add(data.get<RawPointerTypeData>().pointee);
      } else if (data.is<FunctionTypeData>()) {
        const auto& function = data.get<FunctionTypeData>();
        for (const auto parameter : function.parameters) { pending.add(parameter); }
        pending.add(function.success);
        ZC_IF_SOME(raises, function.raises) { pending.add(raises); }
      } else if (data.is<NominalTypeData>()) {
        static_cast<void>(carrier(id));
        ZC_IF_SOME(recipe, recipes.find(id)) {
          for (const auto& field : recipe.fields) { pending.add(field.type); }
        }
      }
    }
  }
  return false;
}

zc::Maybe<Operand> ModuleLowerer::nominalConstant(const CanonicalConstValue& value,
                                                  SemanticTypeId type) {
  const auto resolved = carrier(type);
  if (resolved == zc::none) { return zc::none; }
  const ValueType valueCarrier = ZC_ASSERT_NONNULL(resolved);
  ZC_IF_SOME(recipe, recipes.find(type)) {
    zc::Vector<LogicalField> logicalFields;
    zc::Vector<LogicalField> variantFields;
    for (const auto& field : recipe.fields) {
      logicalFields.add(LogicalField{field.name, field.type, field.logicalIndex});
    }
    for (const auto& field : recipe.variantFields) {
      variantFields.add(LogicalField{field.name, field.type, field.logicalIndex});
    }
    const bool tagged = recipe.tagged;
    if (valueCarrier.kind() == ValueTypeKind::Unit) {
      if (tagged) { return zc::none; }
      auto lowered = structFieldConstants(*this, value, logicalFields.asPtr());
      if (lowered == zc::none) { return zc::none; }
      for (const auto& field : logicalFields) {
        const auto member = carrier(field.type);
        if (member == zc::none || ZC_ASSERT_NONNULL(member).kind() != ValueTypeKind::Unit) {
          return zc::none;
        }
      }
      return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
    }
    if (valueCarrier.kind() != ValueTypeKind::Aggregate || !tagged) {
      if (valueCarrier.kind() != ValueTypeKind::Aggregate) { return zc::none; }
      auto lowered = structFieldConstants(*this, value, logicalFields.asPtr());
      if (lowered == zc::none) { return zc::none; }
      const auto fieldTypes = layouts.fields(valueCarrier);
      zc::Vector<Operand> members;
      for (size_t i = 0; i < logicalFields.size(); ++i) {
        const auto member = carrier(logicalFields[i].type);
        if (member == zc::none) { return zc::none; }
        if (ZC_ASSERT_NONNULL(member).kind() == ValueTypeKind::Unit) { continue; }
        if (ZC_ASSERT_NONNULL(lowered)[i] == zc::none) { return zc::none; }
        members.add(zc::mv(ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(lowered)[i])));
      }
      if (members.size() != fieldTypes.size()) { return zc::none; }
      auto aggregate = AggregateConstant::from(layouts, valueCarrier, zc::mv(members));
      if (aggregate == zc::none) { return zc::none; }
      return Operand::constant(zc::mv(ZC_ASSERT_NONNULL(aggregate)));
    }
    const auto enumeration = value.enumerationValue();
    if (enumeration == zc::none) { return zc::none; }
    const auto view = ZC_ASSERT_NONNULL(enumeration);
    if (!isVariant(type, view.variant)) { return zc::none; }
    const auto tag = discriminant(view.variant);
    if (tag == zc::none) { return zc::none; }
    const auto fieldTypes = layouts.fields(valueCarrier);
    if (fieldTypes.size() == 0 || fieldTypes[0].type != integerType(IntegerBitWidth::Bit32)) {
      return zc::none;
    }
    zc::Vector<uint8_t> seen;
    for (size_t i = 0; i < view.payload.size(); ++i) { seen.add(0); }
    zc::Vector<zc::Maybe<Operand>> ordered;
    for (size_t i = 0; i < fieldTypes.size(); ++i) { ordered.add(zc::none); }
    ordered[0] = integerOperand(integerType(IntegerBitWidth::Bit32), ZC_ASSERT_NONNULL(tag));
    uint32_t matched = 0;
    for (const auto& field : variantFields) {
      if (field.name != view.variant) { continue; }
      if (field.logicalIndex >= view.payload.size() || seen[field.logicalIndex] != 0) {
        return zc::none;
      }
      seen[field.logicalIndex] = 1;
      ++matched;
      const auto resolvedField = carrier(field.type);
      if (resolvedField == zc::none) { return zc::none; }
      const bool zeroSized = ZC_ASSERT_NONNULL(resolvedField).kind() == ValueTypeKind::Unit;
      auto member = constant(view.payload[field.logicalIndex], field.type);
      if (member == zc::none) { return zc::none; }
      const auto physical = variantFieldIndex(type, view.variant, field.logicalIndex, field.type);
      if (physical == zc::none) { return zc::none; }
      if (ZC_ASSERT_NONNULL(physical) == kZeroSizedFieldIndex) {
        if (!zeroSized) { return zc::none; }
        continue;
      }
      if (zeroSized || ZC_ASSERT_NONNULL(physical) == 0 ||
          ZC_ASSERT_NONNULL(physical) >= fieldTypes.size() ||
          ordered[ZC_ASSERT_NONNULL(physical)] != zc::none) {
        return zc::none;
      }
      ordered[ZC_ASSERT_NONNULL(physical)] = zc::mv(ZC_ASSERT_NONNULL(member));
    }
    if (matched != view.payload.size()) { return zc::none; }
    for (const auto byte : seen) {
      if (byte == 0) { return zc::none; }
    }
    zc::Vector<Operand> members;
    for (size_t i = 0; i < ordered.size(); ++i) {
      if (ordered[i] == zc::none) {
        if (i == 0) { return zc::none; }
        auto zero = zeroConstant(fieldTypes[i].type);
        if (zero == zc::none) { return zc::none; }
        ordered[i] = zc::mv(ZC_ASSERT_NONNULL(zero));
      }
      members.add(zc::mv(ZC_ASSERT_NONNULL(ordered[i])));
    }
    auto aggregate = AggregateConstant::from(layouts, valueCarrier, zc::mv(members));
    if (aggregate == zc::none) { return zc::none; }
    return Operand::constant(zc::mv(ZC_ASSERT_NONNULL(aggregate)));
  }
  return zc::none;
}

// --- FunctionLowerer place, slice, and existential lowering ---------------

zc::Maybe<LoweredPlace> FunctionLowerer::lowerPlace(const mir::MirPlace& place) {
  const uint32_t root = place.local().ordinal();
  if (local(root) == zc::none) { return zc::none; }
  uint32_t slot = temporary(ValueType::pointer(0));
  uint32_t offset = 0;
  statements.add(Statement::takeAddress(slot, root));
  bool isValue = false;
  uint32_t valueSlot = 0;
  ValueType valueCarrier;
  DefId activeVariant;
  SemanticTypeId activeVariantType;
  const auto projections = place.projections();
  for (size_t index = 0; index < projections.size(); ++index) {
    const auto& projection = projections[index];
    if (isValue) {
      switch (projection.kind()) {
        case mir::MirProjectionKind::Subslice: {
          const auto next = sliceFromValue(projection.subsliceValue(), valueSlot, valueCarrier);
          if (next == zc::none) { return zc::none; }
          const auto resultCarrier = module.carrier(projection.resultType());
          if (resultCarrier == zc::none) { return zc::none; }
          valueSlot = ZC_ASSERT_NONNULL(next);
          valueCarrier = ZC_ASSERT_NONNULL(resultCarrier);
          break;
        }
        case mir::MirProjectionKind::Index: {
          const auto data = module.typeData(projection.inputType());
          if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::SliceTypeData>()) {
            return zc::none;
          }
          const auto& slice = ZC_ASSERT_NONNULL(data).get<type::semantic::SliceTypeData>();
          if (projection.resultType() != slice.element) { return zc::none; }
          SliceShape shape;
          if (!resolveSliceShape(module, projection.inputType(), shape) ||
              shape.carrier != valueCarrier) {
            return zc::none;
          }
          const auto dataSlot = temporary(shape.data);
          const auto lengthSlot = temporary(shape.length);
          statements.add(Statement::extractField(dataSlot, valueSlot, 0));
          statements.add(Statement::extractField(lengthSlot, valueSlot, 1));
          const auto elementSlot =
              sliceElementAddress(projection.resultType(), dataSlot, lengthSlot,
                                  projection.indexValue().index.ordinal());
          if (elementSlot == zc::none) { return zc::none; }
          slot = ZC_ASSERT_NONNULL(elementSlot);
          offset = 0;
          isValue = false;
          activeVariant = {};
          activeVariantType = {};
          break;
        }
        default:
          return zc::none;
      }
      continue;
    }
    switch (projection.kind()) {
      case mir::MirProjectionKind::Dereference: {
        activeVariant = {};
        activeVariantType = {};
        // Strictly verify the dereference endpoint before lowering: the input
        // is a safe reference or raw pointer whose referent/pointee is exactly
        // the projection result type, and its carrier is an opaque pointer.
        // This rejects a malformed or aliasing projection instead of silently
        // loading through the wrong width.
        const auto inputData = module.typeData(projection.inputType());
        const auto inputCarrier = module.carrier(projection.inputType());
        if (inputData == zc::none || inputCarrier == zc::none ||
            ZC_ASSERT_NONNULL(inputCarrier).kind() != ValueTypeKind::Pointer) {
          return zc::none;
        }
        bool endpointMatches = false;
        const auto& input = ZC_ASSERT_NONNULL(inputData);
        if (input.is<type::semantic::ReferenceTypeData>()) {
          endpointMatches =
              input.get<type::semantic::ReferenceTypeData>().referent == projection.resultType();
        } else if (input.is<type::semantic::RawPointerTypeData>()) {
          endpointMatches =
              input.get<type::semantic::RawPointerTypeData>().pointee == projection.resultType();
        }
        if (!endpointMatches) { return zc::none; }
        const uint32_t pointer = temporary(ValueType::pointer(0));
        statements.add(Statement::loadField(pointer, slot, offset));
        slot = pointer;
        offset = 0;
        break;
      }
      case mir::MirProjectionKind::Field: {
        activeVariant = {};
        activeVariantType = {};
        const auto aggregate = module.carrier(projection.inputType());
        if (aggregate == zc::none) { return zc::none; }
        const auto field = module.fieldIndex(projection.inputType(), projection.fieldValue().field);
        if (field == zc::none) { return zc::none; }
        if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) { break; }
        if (ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate) { return zc::none; }
        const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(aggregate));
        if (ZC_ASSERT_NONNULL(field) >= fields.size() ||
            module.carrier(projection.resultType()) != fields[ZC_ASSERT_NONNULL(field)].type) {
          return zc::none;
        }
        offset += module.fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(field));
        break;
      }
      case mir::MirProjectionKind::PositionalField: {
        const auto& positional = projection.positionalFieldValue();
        const DefId previousVariant = activeVariant;
        const SemanticTypeId previousType = activeVariantType;
        activeVariant = {};
        activeVariantType = {};
        if (previousVariant.isValid() && positional.variant.isValid() &&
            positional.variant != previousVariant) {
          return zc::none;
        }
        const DefId variant = positional.variant.isValid() ? positional.variant : previousVariant;
        const SemanticTypeId inputType = previousVariant.isValid() && previousType.isValid()
                                             ? previousType
                                             : projection.inputType();
        const auto aggregate = module.carrier(inputType);
        if (aggregate == zc::none) { return zc::none; }
        const auto field = module.extractionIndex(inputType, {}, positional.index,
                                                  projection.resultType(), variant);
        if (field == zc::none) { return zc::none; }
        if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) { break; }
        if (ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate) { return zc::none; }
        const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(aggregate));
        if (ZC_ASSERT_NONNULL(field) >= fields.size() ||
            module.carrier(projection.resultType()) != fields[ZC_ASSERT_NONNULL(field)].type) {
          return zc::none;
        }
        offset += module.fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(field));
        break;
      }
      case mir::MirProjectionKind::Index: {
        activeVariant = {};
        activeVariantType = {};
        const auto data = module.typeData(projection.inputType());
        if (data == zc::none) { return zc::none; }
        const auto& input = ZC_ASSERT_NONNULL(data);
        const uint32_t indexOrdinal = projection.indexValue().index.ordinal();
        const auto indexCarrier = local(indexOrdinal);
        if (indexCarrier == zc::none ||
            ZC_ASSERT_NONNULL(indexCarrier).kind() != ValueTypeKind::Integer) {
          return zc::none;
        }
        if (input.is<type::semantic::FixedArrayTypeData>()) {
          const auto element = module.carrier(projection.resultType());
          const auto length = input.get<type::semantic::FixedArrayTypeData>().length;
          if (element == zc::none || length == 0) { return zc::none; }
          if (ZC_ASSERT_NONNULL(element).kind() != ValueTypeKind::Unit &&
              length > kMaxNativeFixedArrayLength) {
            return zc::none;
          }
          if (length > UINT32_MAX) { return zc::none; }
          if (offset != 0) {
            const uint32_t base = temporary(ValueType::pointer(0));
            statements.add(Statement::offsetAddress(
                base, slot, integerOperand(integerType(IntegerBitWidth::Bit32), offset), 1));
            slot = base;
            offset = 0;
          }
          const auto indexed = temporary(ValueType::pointer(0));
          statements.add(Statement::offsetAddress(indexed, slot, Operand::localUse(indexOrdinal),
                                                  module.layout(ZC_ASSERT_NONNULL(element)).bytes,
                                                  static_cast<uint32_t>(length)));
          slot = indexed;
          offset = 0;
          break;
        }
        if (input.is<type::semantic::SliceTypeData>()) {
          const auto& slice = input.get<type::semantic::SliceTypeData>();
          if (projection.resultType() != slice.element) { return zc::none; }
          SliceShape shape;
          if (!resolveSliceShape(module, projection.inputType(), shape)) { return zc::none; }
          const uint32_t lengthOffset = module.fieldOffset(shape.carrier, 1);
          if (offset > UINT32_MAX - lengthOffset) { return zc::none; }
          const uint32_t dataSlot = temporary(shape.data);
          const uint32_t lengthSlot = temporary(shape.length);
          statements.add(Statement::loadField(dataSlot, slot, offset));
          statements.add(Statement::loadField(lengthSlot, slot, offset + lengthOffset));
          const auto elementSlot =
              sliceElementAddress(projection.resultType(), dataSlot, lengthSlot, indexOrdinal);
          if (elementSlot == zc::none) { return zc::none; }
          slot = ZC_ASSERT_NONNULL(elementSlot);
          offset = 0;
          break;
        }
        return zc::none;
      }
      case mir::MirProjectionKind::Downcast: {
        const auto& downcast = projection.downcastValue();
        const auto aggregate = module.carrier(downcast.inputType);
        if (aggregate == zc::none || !module.isVariant(downcast.inputType, downcast.variant)) {
          return zc::none;
        }
        const auto resultCarrier = module.carrier(downcast.resultType);
        if (resultCarrier == zc::none) { return zc::none; }
        if (index + 1 < projections.size() &&
            projections[index + 1].kind() == mir::MirProjectionKind::PositionalField) {
          activeVariant = downcast.variant;
          activeVariantType = downcast.inputType;
          break;
        }
        if (ZC_ASSERT_NONNULL(resultCarrier) == ZC_ASSERT_NONNULL(aggregate)) { break; }
        if (ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate) { return zc::none; }
        const auto field =
            module.variantPayloadIndex(downcast.inputType, downcast.variant, downcast.resultType);
        if (field == zc::none) { return zc::none; }
        if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) { break; }
        const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(aggregate));
        if (ZC_ASSERT_NONNULL(field) >= fields.size() ||
            ZC_ASSERT_NONNULL(resultCarrier) != fields[ZC_ASSERT_NONNULL(field)].type) {
          return zc::none;
        }
        offset += module.fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(field));
        break;
      }
      case mir::MirProjectionKind::Subslice: {
        activeVariant = {};
        activeVariantType = {};
        const auto next = sliceFromAddress(projection.subsliceValue(), Address{slot, offset});
        if (next == zc::none) { return zc::none; }
        const auto carrier = module.carrier(projection.resultType());
        if (carrier == zc::none) { return zc::none; }
        isValue = true;
        valueSlot = ZC_ASSERT_NONNULL(next);
        valueCarrier = ZC_ASSERT_NONNULL(carrier);
        break;
      }
    }
  }
  if (isValue) { return LoweredPlace{true, Address{0, 0}, valueSlot, valueCarrier}; }
  return LoweredPlace{false, Address{slot, offset}, 0, ValueType()};
}

zc::Maybe<Address> FunctionLowerer::address(const mir::MirPlace& place) {
  const auto lowered = lowerPlace(place);
  if (lowered == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(lowered).isValue) { return zc::none; }
  return ZC_ASSERT_NONNULL(lowered).address;
}

zc::Maybe<uint32_t> FunctionLowerer::sliceElementAddress(SemanticTypeId resultType,
                                                         uint32_t dataSlot, uint32_t lengthSlot,
                                                         uint32_t indexOrdinal) {
  const auto element = module.carrier(resultType);
  if (element == zc::none) { return zc::none; }
  const auto indexCarrier = local(indexOrdinal);
  const auto lengthCarrier = local(lengthSlot);
  const auto dataCarrier = local(dataSlot);
  if (indexCarrier == zc::none ||
      ZC_ASSERT_NONNULL(indexCarrier).kind() != ValueTypeKind::Integer ||
      lengthCarrier == zc::none ||
      ZC_ASSERT_NONNULL(lengthCarrier).kind() != ValueTypeKind::Integer ||
      dataCarrier == zc::none || ZC_ASSERT_NONNULL(dataCarrier).kind() != ValueTypeKind::Pointer) {
    return zc::none;
  }
  statements.add(Statement::boundsCheck(Operand::localUse(indexOrdinal),
                                        Operand::localUse(lengthSlot), false));
  if (ZC_ASSERT_NONNULL(element).kind() == ValueTypeKind::Unit) { return dataSlot; }
  const uint32_t stride = module.layout(ZC_ASSERT_NONNULL(element)).bytes;
  if (stride == 0) { return dataSlot; }
  const auto indexed = temporary(ValueType::pointer(0));
  statements.add(
      Statement::offsetAddress(indexed, dataSlot, Operand::localUse(indexOrdinal), stride));
  return indexed;
}

zc::Maybe<uint32_t> FunctionLowerer::buildSliceValue(SemanticTypeId resultType, uint32_t dataSlot,
                                                     Operand length) {
  const auto dataCarrier = local(dataSlot);
  if (dataCarrier == zc::none || ZC_ASSERT_NONNULL(dataCarrier).kind() != ValueTypeKind::Pointer) {
    return zc::none;
  }
  SliceShape shape;
  if (!resolveSliceShape(module, resultType, shape)) { return zc::none; }
  if (!length.isConstant() || length.constantCarrier() != shape.length) { return zc::none; }
  const auto result = temporary(shape.carrier);
  statements.add(Statement::zeroInitialize(result));
  statements.add(Statement::insertField(result, result, 0, Operand::localUse(dataSlot)));
  statements.add(Statement::insertField(result, result, 1, zc::mv(length)));
  return result;
}

zc::Maybe<uint32_t> FunctionLowerer::sliceFromAddress(const mir::MirSubsliceProjection& projection,
                                                      Address source) {
  const auto inputData = module.typeData(projection.inputType);
  const auto resultData = module.typeData(projection.resultType);
  if (inputData == zc::none || resultData == zc::none ||
      !ZC_ASSERT_NONNULL(resultData).is<type::semantic::SliceTypeData>()) {
    return zc::none;
  }
  const auto& resultSlice = ZC_ASSERT_NONNULL(resultData).get<type::semantic::SliceTypeData>();
  SliceShape resultShape;
  if (!resolveSliceShape(module, projection.resultType, resultShape)) { return zc::none; }
  const uint32_t first = projection.first;
  const uint32_t pastLast = projection.pastLast;
  if (first > pastLast) { return zc::none; }
  const auto& input = ZC_ASSERT_NONNULL(inputData);
  if (input.is<type::semantic::FixedArrayTypeData>()) {
    const auto& array = input.get<type::semantic::FixedArrayTypeData>();
    if (resultSlice.element != array.element) { return zc::none; }
    if (static_cast<uint64_t>(pastLast) > array.length) { return zc::none; }
    const auto arrayCarrier = module.carrier(projection.inputType);
    const auto elementCarrier = module.carrier(array.element);
    if (arrayCarrier == zc::none || elementCarrier == zc::none) { return zc::none; }
    const uint32_t stride = module.layout(ZC_ASSERT_NONNULL(elementCarrier)).bytes;
    uint32_t base = source.slot;
    if (source.offset != 0) {
      base = temporary(ValueType::pointer(0));
      statements.add(Statement::offsetAddress(
          base, source.slot, integerOperand(integerType(IntegerBitWidth::Bit32), source.offset),
          1));
    }
    uint32_t data = base;
    if (first != 0 && stride != 0) {
      data = temporary(ValueType::pointer(0));
      statements.add(Statement::offsetAddress(
          data, base, integerOperand(integerType(IntegerBitWidth::Bit32), first), stride));
    }
    return buildSliceValue(projection.resultType, data,
                           integerOperand(resultShape.length, pastLast - first));
  }
  if (input.is<type::semantic::SliceTypeData>()) {
    const auto& inputSlice = input.get<type::semantic::SliceTypeData>();
    if (resultSlice.element != inputSlice.element) { return zc::none; }
    SliceShape inputShape;
    if (!resolveSliceShape(module, projection.inputType, inputShape)) { return zc::none; }
    const uint32_t lengthOffset = module.fieldOffset(inputShape.carrier, 1);
    if (source.offset > UINT32_MAX - lengthOffset) { return zc::none; }
    const uint32_t dataSlot = temporary(inputShape.data);
    const uint32_t lengthSlot = temporary(inputShape.length);
    statements.add(Statement::loadField(dataSlot, source.slot, source.offset));
    statements.add(Statement::loadField(lengthSlot, source.slot, source.offset + lengthOffset));
    statements.add(Statement::boundsCheck(integerOperand(inputShape.length, pastLast),
                                          Operand::localUse(lengthSlot), true));
    const auto elementCarrier = module.carrier(inputSlice.element);
    if (elementCarrier == zc::none) { return zc::none; }
    const uint32_t stride = module.layout(ZC_ASSERT_NONNULL(elementCarrier)).bytes;
    uint32_t data = dataSlot;
    if (first != 0 && stride != 0) {
      data = temporary(ValueType::pointer(0));
      statements.add(Statement::offsetAddress(
          data, dataSlot, integerOperand(integerType(IntegerBitWidth::Bit32), first), stride));
    }
    return buildSliceValue(projection.resultType, data,
                           integerOperand(resultShape.length, pastLast - first));
  }
  return zc::none;
}

zc::Maybe<uint32_t> FunctionLowerer::sliceFromValue(const mir::MirSubsliceProjection& projection,
                                                    uint32_t valueSlot, ValueType valueCarrier) {
  const auto inputData = module.typeData(projection.inputType);
  const auto resultData = module.typeData(projection.resultType);
  if (inputData == zc::none || resultData == zc::none ||
      !ZC_ASSERT_NONNULL(inputData).is<type::semantic::SliceTypeData>() ||
      !ZC_ASSERT_NONNULL(resultData).is<type::semantic::SliceTypeData>()) {
    return zc::none;
  }
  const auto& inputSlice = ZC_ASSERT_NONNULL(inputData).get<type::semantic::SliceTypeData>();
  const auto& resultSlice = ZC_ASSERT_NONNULL(resultData).get<type::semantic::SliceTypeData>();
  if (inputSlice.element != resultSlice.element) { return zc::none; }
  SliceShape inputShape;
  SliceShape resultShape;
  if (!resolveSliceShape(module, projection.inputType, inputShape) ||
      !resolveSliceShape(module, projection.resultType, resultShape) ||
      inputShape.carrier != valueCarrier) {
    return zc::none;
  }
  const auto slotCarrier = local(valueSlot);
  if (slotCarrier == zc::none || ZC_ASSERT_NONNULL(slotCarrier) != valueCarrier) {
    return zc::none;
  }
  const uint32_t first = projection.first;
  const uint32_t pastLast = projection.pastLast;
  if (first > pastLast) { return zc::none; }
  const uint32_t dataSlot = temporary(inputShape.data);
  const uint32_t lengthSlot = temporary(inputShape.length);
  statements.add(Statement::extractField(dataSlot, valueSlot, 0));
  statements.add(Statement::extractField(lengthSlot, valueSlot, 1));
  statements.add(Statement::boundsCheck(integerOperand(inputShape.length, pastLast),
                                        Operand::localUse(lengthSlot), true));
  const auto elementCarrier = module.carrier(resultSlice.element);
  if (elementCarrier == zc::none) { return zc::none; }
  const uint32_t stride = module.layout(ZC_ASSERT_NONNULL(elementCarrier)).bytes;
  uint32_t data = dataSlot;
  if (first != 0 && stride != 0) {
    data = temporary(ValueType::pointer(0));
    statements.add(Statement::offsetAddress(
        data, dataSlot, integerOperand(integerType(IntegerBitWidth::Bit32), first), stride));
  }
  return buildSliceValue(projection.resultType, data,
                         integerOperand(resultShape.length, pastLast - first));
}

// --- Constant aggregate tracing and concrete erasure ----------------------

zc::Maybe<AggregateConstant> FunctionLowerer::constantConstruction(
    const mir::MirNominalAggregateRvalue& value, zc::HashSet<uint32_t>& visiting) {
  const auto aggregate = module.carrier(value.type);
  if (aggregate == zc::none || ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate) {
    return zc::none;
  }
  const auto fieldTypes = module.layouts.fields(ZC_ASSERT_NONNULL(aggregate));
  zc::Vector<zc::Maybe<Operand>> ordered;
  for (size_t i = 0; i < fieldTypes.size(); ++i) { ordered.add(zc::none); }
  for (uint32_t i = 0; i < value.elements.size(); ++i) {
    const auto& element = value.elements[i];
    const auto index = module.aggregateIndex(value, i);
    if (index == zc::none) { return zc::none; }
    auto lowered = constantOperand(element.operand, operandType(element.operand), visiting);
    if (lowered == zc::none) { return zc::none; }
    if (ZC_ASSERT_NONNULL(index) == kZeroSizedFieldIndex) { continue; }
    if (ZC_ASSERT_NONNULL(index) >= ordered.size() ||
        ordered[ZC_ASSERT_NONNULL(index)] != zc::none) {
      return zc::none;
    }
    ordered[ZC_ASSERT_NONNULL(index)] = zc::mv(ZC_ASSERT_NONNULL(lowered));
  }
  const bool tagged = module.isTagged(value.type);
  zc::Vector<Operand> members;
  for (size_t i = 0; i < ordered.size(); ++i) {
    if (ordered[i] == zc::none) {
      if (!tagged || i == 0) { return zc::none; }
      auto zero = module.zeroConstant(fieldTypes[i].type);
      if (zero == zc::none) { return zc::none; }
      ordered[i] = zc::mv(ZC_ASSERT_NONNULL(zero));
    }
    members.add(zc::mv(ZC_ASSERT_NONNULL(ordered[i])));
  }
  return AggregateConstant::from(module.layouts, ZC_ASSERT_NONNULL(aggregate), zc::mv(members));
}

zc::Maybe<Operand> FunctionLowerer::constantOperand(const mir::MirOperand& operand,
                                                    SemanticTypeId type,
                                                    zc::HashSet<uint32_t>& visiting) {
  if (operand.kind() == mir::MirOperandKind::Constant) {
    const auto& constant = operand.constantValue();
    return module.constant(constant.value, constant.type);
  }
  const auto& place = operand.place();
  if (place.projections().size() != 0) { return zc::none; }
  const uint32_t ordinal = place.local().ordinal();
  if (ordinal == 0 || visiting.contains(ordinal)) { return zc::none; }
  visiting.insert(ordinal);
  ZC_IF_SOME(construction, soleConstantConstruction(place)) {
    auto result = constantConstruction(construction, visiting);
    visiting.erase(ZC_ASSERT_NONNULL(visiting.find(ordinal)));
    if (result == zc::none) { return zc::none; }
    return Operand::constant(zc::mv(ZC_ASSERT_NONNULL(result)));
  }
  bool found = false;
  size_t foundBlock = 0;
  size_t foundStatement = 0;
  bool ambiguous = false;
  for (size_t b = 0; b < source.blocks.size(); ++b) {
    const auto& block = source.blocks[b];
    for (size_t si = 0; si < block.statements.size(); ++si) {
      const auto& item = block.statements[si];
      if (item.kind() == mir::MirStatementKind::BorrowCreation) {
        const auto& borrow = item.borrowCreationValue();
        if (borrow.kind == mir::MirBorrowKind::Mutable && borrow.source.local() == place.local()) {
          ambiguous = true;
        }
      }
      if (item.kind() != mir::MirStatementKind::Assign) { continue; }
      const auto& assignment = item.assignmentValue();
      if (assignment.destination.local() != place.local()) { continue; }
      if (assignment.destination.projections().size() != 0 ||
          assignment.value.kind() != mir::MirRvalueKind::Use || found) {
        ambiguous = true;
        continue;
      }
      found = true;
      foundBlock = b;
      foundStatement = si;
    }
    const auto& terminator = block.terminator;
    switch (terminator.kind()) {
      case mir::MirTerminatorKind::Call:
        if (terminator.callValue().destination.local() == place.local()) { ambiguous = true; }
        break;
      case mir::MirTerminatorKind::IndirectCall:
        if (terminator.indirectCallValue().destination.local() == place.local()) {
          ambiguous = true;
        }
        break;
      case mir::MirTerminatorKind::CodePointerCall:
        if (terminator.codePointerCallValue().destination.local() == place.local()) {
          ambiguous = true;
        }
        break;
      case mir::MirTerminatorKind::TaskSpawn:
        if (terminator.taskSpawnValue().destination.local() == place.local()) { ambiguous = true; }
        break;
      case mir::MirTerminatorKind::TaskJoin:
        if (terminator.taskJoinValue().destination.local() == place.local()) { ambiguous = true; }
        break;
      default:
        break;
    }
  }
  if (!found || ambiguous) {
    visiting.erase(ZC_ASSERT_NONNULL(visiting.find(ordinal)));
    return zc::none;
  }
  const auto& assignment = source.blocks[foundBlock].statements[foundStatement].assignmentValue();
  auto result = constantOperand(assignment.value.useValue().operand, type, visiting);
  visiting.erase(ZC_ASSERT_NONNULL(visiting.find(ordinal)));
  return result;
}

bool FunctionLowerer::eraseConcrete(uint32_t destination, const mir::MirOperand& value,
                                    SemanticTypeId sourceType, uint32_t vtable,
                                    zc::Maybe<checker::checked::CoercionSite> site) {
  using checker::checked::CoercionSite;
  const auto sourceCarrier = module.carrier(sourceType);
  if (sourceCarrier == zc::none) { return false; }
  const bool legacySite = site == zc::none;
  bool localSite = legacySite;
  bool escapingSite = false;
  ZC_IF_SOME(selectedSite, site) {
    switch (selectedSite) {
      case CoercionSite::AnnotatedInitializer:
      case CoercionSite::AssignmentRhs:
        localSite = true;
        break;
      case CoercionSite::Argument:
        localSite = true;
        escapingSite = true;
        break;
      case CoercionSite::Return:
      case CoercionSite::AggregateField:
        localSite = false;
        escapingSite = true;
        break;
      case CoercionSite::ConditionalThen:
      case CoercionSite::ConditionalElse:
      case CoercionSite::ExplicitDynAnnotation:
        note("the coercion site is not admitted for native erasure");
        return false;
    }
  }
  const auto trivial = module.dropTrivial(sourceType);
  if (trivial == zc::none) {
    note("concrete drop triviality has no verified decision");
    return false;
  }
  const auto writable = module.receiverUnionWritable(sourceType, vtable);
  if (writable == zc::none) {
    note("receiver union writability cannot be verified");
    return false;
  }
  const bool receiverWritable = ZC_ASSERT_NONNULL(writable);
  const bool unitCarrier = ZC_ASSERT_NONNULL(sourceCarrier).kind() == ValueTypeKind::Unit;
  const auto concreteLayout = module.semanticLayout(sourceType);
  if (concreteLayout == zc::none) { return false; }
  const auto& geometry = ZC_ASSERT_NONNULL(concreteLayout);
  uint32_t data = 0;
  bool sharedConstant = false;
  const bool allowShared = !(site != zc::none && ZC_ASSERT_NONNULL(site) == CoercionSite::Argument);
  if (allowShared && ZC_ASSERT_NONNULL(trivial) && !receiverWritable &&
      module.allowsConstantData(vtable)) {
    if (unitCarrier) {
      const auto byteType = integerType(IntegerBitWidth::Bit8);
      zc::Vector<AggregateField> fields;
      fields.add(AggregateField(zc::str("byte"), byteType));
      auto byteCarrier = module.layouts.intern(zc::mv(fields));
      if (byteCarrier == zc::none) { return false; }
      zc::Vector<Operand> members;
      members.add(integerOperand(byteType, 0));
      auto constant =
          AggregateConstant::from(module.layouts, ZC_ASSERT_NONNULL(byteCarrier), zc::mv(members));
      if (constant == zc::none) { return false; }
      const uint32_t alignment = geometry.alignment == 0 ? 1 : geometry.alignment;
      const uint32_t size = geometry.bytes == 0 ? alignment : geometry.bytes;
      const auto ordinal =
          module.addGlobal(Operand::constant(zc::mv(ZC_ASSERT_NONNULL(constant))),
                           GlobalStorageClass::ReadOnly, size, alignment, sourceType);
      data = temporary(ValueType::pointer(0));
      statements.add(Statement::globalAddr(data, ordinal));
      sharedConstant = true;
    } else {
      zc::Maybe<AggregateConstant> globalConstant;
      if (value.kind() == mir::MirOperandKind::Constant) {
        const auto& constant = value.constantValue();
        auto lowered = module.constant(constant.value, sourceType);
        if (lowered != zc::none && ZC_ASSERT_NONNULL(lowered).isAggregateConstant()) {
          globalConstant = zc::mv(ZC_ASSERT_NONNULL(lowered)).releaseAggregateConstant();
        }
      } else {
        const auto construction = soleConstantConstruction(value.place());
        if (construction != zc::none) {
          zc::HashSet<uint32_t> visiting;
          if (value.place().projections().size() == 0) {
            visiting.insert(value.place().local().ordinal());
          }
          auto traced = constantConstruction(ZC_ASSERT_NONNULL(construction), visiting);
          if (traced != zc::none) globalConstant = zc::mv(ZC_ASSERT_NONNULL(traced));
        }
      }
      if (globalConstant != zc::none) {
        const uint32_t alignment = geometry.alignment == 0 ? 1 : geometry.alignment;
        const uint32_t size = geometry.bytes == 0 ? alignment : geometry.bytes;
        const auto ordinal =
            module.addGlobal(Operand::constant(zc::mv(ZC_ASSERT_NONNULL(globalConstant))),
                             GlobalStorageClass::ReadOnly, size, alignment, sourceType);
        data = temporary(ValueType::pointer(0));
        statements.add(Statement::globalAddr(data, ordinal));
        sharedConstant = true;
      }
    }
  }
  if (!sharedConstant) {
    if (!localSite || (escapingSite && !ZC_ASSERT_NONNULL(trivial))) {
      note("an escaping existential requires module-owned constant data");
      return false;
    }
    if (unitCarrier) {
      const uint32_t alignment = geometry.alignment == 0 ? 1 : geometry.alignment;
      const auto sentinel = ensureFrameSentinel(alignment, receiverWritable, sourceType);
      if (sentinel == zc::none) { return false; }
      data = ZC_ASSERT_NONNULL(sentinel);
    } else {
      auto concrete = operand(value);
      if (concrete == zc::none) { return false; }
      const uint32_t storage = temporaryTyped(ZC_ASSERT_NONNULL(sourceCarrier), sourceType,
                                              AbiSlotProvenance(AbiProvenance::opaque(), zc::none));
      statements.add(Statement::assign(storage, zc::mv(ZC_ASSERT_NONNULL(concrete))));
      data = temporary(ValueType::pointer(0));
      statements.add(Statement::takeAddress(data, storage));
    }
  }
  const auto table = temporary(ValueType::pointer(0));
  statements.add(Statement::vtableAddr(table, vtable));
  buildExistential(destination, data, table);
  return true;
}
zc::Maybe<Operand> FunctionLowerer::dynamicArgument(const mir::MirOperand& argument,
                                                    SemanticTypeId parameterType) {
  const auto actual = operandType(argument);
  if (parameterType.isValid() && actual != parameterType) {
    ZC_IF_SOME(data, module.typeData(parameterType)) {
      if (data.is<type::semantic::ExistentialTypeData>()) {
        const auto carrier = module.carrier(parameterType);
        if (carrier == zc::none) { return zc::none; }
        const uint32_t existential = temporaryForSemantic(parameterType);
        if (existential == 0) { return zc::none; }
        if (!erase(existential, argument, actual, parameterType,
                   checker::checked::CoercionSite::Argument)) {
          return zc::none;
        }
        return Operand::localUse(existential);
      }
    }
  }
  return operand(argument);
}

}  // namespace zomlang::compiler::lir::detail
