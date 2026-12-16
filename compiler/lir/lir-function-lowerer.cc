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

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/lir/lir-function-lowerer-internal.h"
#include "compiler/lir/mir-operand-type.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {
namespace {

using checker::signature::CanonicalConstValueTag;

ComparisonOp lirComparisonOpFor(const mir::MirComparisonRvalue& comparison,
                                const type::SemanticTypeStore& semanticTypes) {
  switch (comparison.op) {
    case mir::MirComparisonOperator::Eq:
      return ComparisonOp::Eq;
    case mir::MirComparisonOperator::Ne:
      return ComparisonOp::Ne;
    case mir::MirComparisonOperator::Lt:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::ULt
                                                                      : ComparisonOp::Lt;
    case mir::MirComparisonOperator::Le:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::ULe
                                                                      : ComparisonOp::Le;
    case mir::MirComparisonOperator::Gt:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::UGt
                                                                      : ComparisonOp::Gt;
    case mir::MirComparisonOperator::Ge:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::UGe
                                                                      : ComparisonOp::Ge;
  }
  return ComparisonOp::Eq;
}

/// \brief Maps a MIR arithmetic operator to its LIR arithmetic operator.
/// \return The LIR operator, or none for exponentiation, which has no integer
/// machine operation and stays outside the admitted lowering shapes.
zc::Maybe<ArithmeticOp> lirArithmeticOpFor(const mir::MirArithmeticRvalue& arithmetic,
                                           const type::SemanticTypeStore& semanticTypes) {
  switch (arithmetic.op) {
    case mir::MirArithmeticOperator::Add:
      return ArithmeticOp::Add;
    case mir::MirArithmeticOperator::Sub:
      return ArithmeticOp::Sub;
    case mir::MirArithmeticOperator::Mul:
      return ArithmeticOp::Mul;
    case mir::MirArithmeticOperator::Div:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::UDiv
                                                                      : ArithmeticOp::Div;
    case mir::MirArithmeticOperator::Rem:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::URem
                                                                      : ArithmeticOp::Rem;
    case mir::MirArithmeticOperator::Pow:
      return zc::none;
    case mir::MirArithmeticOperator::Shl:
      return ArithmeticOp::Shl;
    case mir::MirArithmeticOperator::Shr:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::UShr
                                                                      : ArithmeticOp::Shr;
    case mir::MirArithmeticOperator::UShr:
      return ArithmeticOp::UShr;
    case mir::MirArithmeticOperator::BitAnd:
      return ArithmeticOp::BitAnd;
    case mir::MirArithmeticOperator::BitOr:
      return ArithmeticOp::BitOr;
    case mir::MirArithmeticOperator::BitXor:
      return ArithmeticOp::BitXor;
  }
  return zc::none;
}

}  // namespace

zc::Maybe<ValueType> FunctionLowerer::local(uint32_t ordinal) const {
  if (ordinal == 0) { return zc::none; }
  if (ordinal <= parameters.size()) { return parameters[ordinal - 1].carrier(); }
  const size_t index = ordinal - parameters.size() - 1;
  if (index < locals.size()) { return locals[index].carrier(); }
  return zc::none;
}

uint32_t FunctionLowerer::temporary(ValueType carrier) {
  const auto ordinal = static_cast<uint32_t>(parameters.size() + locals.size() + 1);
  locals.add(Local(ordinal, carrier));
  return ordinal;
}

zc::Maybe<Address> FunctionLowerer::address(const mir::MirPlace& place) {
  const uint32_t root = place.local().ordinal();
  if (local(root) == zc::none) { return zc::none; }
  uint32_t slot = temporary(ValueType::pointer(0));
  uint32_t offset = 0;
  statements.add(Statement::takeAddress(slot, root));
  DefId activeVariant;
  SemanticTypeId activeVariantType;
  const auto projections = place.projections();
  for (size_t index = 0; index < projections.size(); ++index) {
    const auto& projection = projections[index];
    switch (projection.kind()) {
      case mir::MirProjectionKind::Dereference: {
        activeVariant = {};
        activeVariantType = {};
        const uint32_t pointer = temporary(ValueType::pointer(0));
        statements.add(Statement::loadField(pointer, slot, offset));
        slot = pointer;
        offset = 0;
        break;
      }
      case mir::MirProjectionKind::Field: {
        activeVariant = {};
        activeVariantType = {};
        // Resolving the input carrier first declares a nominal recipe even
        // when the type is used only behind a reference.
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
        if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::FixedArrayTypeData>()) {
          return zc::none;
        }
        const auto element = module.carrier(projection.resultType());
        const auto length =
            ZC_ASSERT_NONNULL(data).get<type::semantic::FixedArrayTypeData>().length;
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
        }
        const auto indexed = temporary(ValueType::pointer(0));
        statements.add(Statement::offsetAddress(
            indexed, slot, Operand::localUse(projection.indexValue().index.ordinal()),
            module.layout(ZC_ASSERT_NONNULL(element)).bytes, static_cast<uint32_t>(length)));
        slot = indexed;
        offset = 0;
        break;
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
          // The adjacent positional field names the exact variant payload; the
          // pair resolves one physical slot in the next iteration.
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
      case mir::MirProjectionKind::Subslice:
        activeVariant = {};
        return zc::none;
    }
  }
  return Address{slot, offset};
}

zc::Maybe<uint32_t> FunctionLowerer::addressSlot(const mir::MirPlace& place) {
  const auto lowered = address(place);
  if (lowered == zc::none) { return zc::none; }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered);
  if (offset == 0) { return slot; }
  const auto pointer = temporary(ValueType::pointer(0));
  statements.add(Statement::offsetAddress(
      pointer, slot, integerOperand(integerType(IntegerBitWidth::Bit32), offset), 1));
  return pointer;
}

zc::Maybe<Operand> FunctionLowerer::read(const mir::MirPlace& place) {
  if (place.projections().size() == 0) {
    if (local(place.local().ordinal()) == zc::none) { return zc::none; }
    return Operand::localUse(place.local().ordinal());
  }
  const auto carrier = module.carrier(place.resultType());
  if (carrier == zc::none) { return zc::none; }
  const auto lowered = address(place);
  if (lowered == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
    return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
  }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered);
  const auto value = temporary(ZC_ASSERT_NONNULL(carrier));
  statements.add(Statement::loadField(value, slot, offset));
  return Operand::localUse(value);
}

zc::Maybe<ValueType> FunctionLowerer::operandCarrier(const Operand& value) const {
  if (value.isConstant()) { return value.constantCarrier(); }
  return local(value.localOrdinal());
}

zc::Maybe<Operand> FunctionLowerer::operand(const mir::MirOperand& value) {
  if (value.kind() != mir::MirOperandKind::Constant) {
    auto result = read(value.place());
    if (value.kind() == mir::MirOperandKind::Move) moveOut(value.place());
    return zc::mv(result);
  }
  const auto& constant = value.constantValue();
  return module.constant(constant.value, constant.type);
}

zc::Maybe<Operand> FunctionLowerer::tagOperand(const mir::MirOperand& value) {
  const auto tag = integerType(IntegerBitWidth::Bit32);
  if (value.kind() == mir::MirOperandKind::Constant) {
    const auto& constant = value.constantValue();
    ZC_IF_SOME(bits, module.switchBits(constant.value, constant.type, tag)) {
      return integerOperand(tag, bits);
    }
    return zc::none;
  }
  auto lowered = operand(value);
  if (lowered == zc::none) { return zc::none; }
  return readTag(zc::mv(ZC_ASSERT_NONNULL(lowered)));
}

zc::Maybe<Operand> FunctionLowerer::readTag(Operand&& lowered) {
  const auto tag = integerType(IntegerBitWidth::Bit32);
  const auto source = materialize(zc::mv(lowered));
  const auto carrier = local(source);
  if (carrier == tag) { return Operand::localUse(source); }
  if (carrier == zc::none || ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Aggregate) {
    return zc::none;
  }
  const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(carrier));
  if (fields.size() == 0 || fields[0].type != tag) { return zc::none; }
  const auto slot = temporary(tag);
  statements.add(Statement::extractField(slot, source, 0));
  return Operand::localUse(slot);
}

uint32_t FunctionLowerer::materialize(Operand&& value) {
  if (!value.isConstant()) { return value.localOrdinal(); }
  const auto slot = temporary(value.constantCarrier());
  statements.add(Statement::assign(slot, zc::mv(value)));
  return slot;
}

zc::Maybe<zc::Vector<Operand>> FunctionLowerer::arguments(
    zc::ArrayPtr<const mir::MirOperand> values) {
  zc::Vector<Operand> arguments(values.size());
  for (const auto& value : values) {
    auto lowered = operand(value);
    if (lowered == zc::none) { return zc::none; }
    arguments.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
  }
  return arguments;
}

bool FunctionLowerer::write(const mir::MirPlace& destination, Operand&& value) {
  if (destination.projections().size() == 0) {
    statements.add(Statement::assign(destination.local().ordinal(), zc::mv(value)));
    return true;
  }
  const auto carrier = module.carrier(destination.resultType());
  if (carrier == zc::none) { return false; }
  const auto lowered = address(destination);
  if (lowered == zc::none) { return false; }
  if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
    const auto valueCarrier = operandCarrier(value);
    return valueCarrier != zc::none &&
           ZC_ASSERT_NONNULL(valueCarrier) == integerType(IntegerBitWidth::Bit1);
  }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered);
  statements.add(Statement::storeField(slot, zc::mv(value), offset));
  return true;
}

bool FunctionLowerer::construct(uint32_t destination, const mir::MirNominalAggregateRvalue& value) {
  const auto carrier = local(destination);
  if (carrier == zc::none) { return false; }
  if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Integer && module.isTagged(value.type)) {
    if (value.elements.size() != 1) { return false; }
    const auto index = module.aggregateIndex(value, 0);
    if (index == zc::none || ZC_ASSERT_NONNULL(index) != 0) { return false; }
    auto tag = operand(value.elements[0].operand);
    if (tag == zc::none) { return false; }
    statements.add(Statement::assign(destination, zc::mv(ZC_ASSERT_NONNULL(tag))));
    return true;
  }
  const auto semanticCarrier = module.carrier(value.type);
  if (semanticCarrier == zc::none) { return false; }
  if (ZC_ASSERT_NONNULL(semanticCarrier).kind() == ValueTypeKind::Unit) {
    for (uint32_t i = 0; i < value.elements.size(); ++i) {
      const auto field = module.aggregateIndex(value, i);
      auto argument = operand(value.elements[i].operand);
      if (field == zc::none || argument == zc::none) { return false; }
    }
    if (ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Integer ||
        ZC_ASSERT_NONNULL(carrier).integerWidth() != IntegerBitWidth::Bit1) {
      return false;
    }
    statements.add(
        Statement::assign(destination, integerOperand(integerType(IntegerBitWidth::Bit1), 0)));
    return true;
  }
  if (ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Aggregate ||
      ZC_ASSERT_NONNULL(semanticCarrier) != ZC_ASSERT_NONNULL(carrier)) {
    return false;
  }
  ZC_IF_SOME(constant, module.aggregateConstant(value)) {
    statements.add(Statement::assign(destination, Operand::constant(zc::mv(constant))));
    return true;
  }
  const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(carrier));
  statements.add(Statement::zeroInitialize(destination));
  for (uint32_t i = 0; i < value.elements.size(); ++i) {
    const auto& element = value.elements[i];
    const auto field = module.aggregateIndex(value, i);
    auto argument = operand(element.operand);
    if (field == zc::none || argument == zc::none) { return false; }
    if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) { continue; }
    if (ZC_ASSERT_NONNULL(field) >= fields.size()) { return false; }
    statements.add(Statement::insertField(destination, destination, ZC_ASSERT_NONNULL(field),
                                          zc::mv(ZC_ASSERT_NONNULL(argument))));
  }
  return true;
}

bool FunctionLowerer::constructOrderedAggregate(uint32_t destination, SemanticTypeId type,
                                                zc::ArrayPtr<const mir::MirOperand> elements) {
  const auto carrier = module.carrier(type);
  const auto target = local(destination);
  if (carrier == zc::none || target == zc::none) { return false; }
  const auto logicalCount = module.orderedFieldCount(type);
  if (logicalCount == zc::none || ZC_ASSERT_NONNULL(logicalCount) != elements.size()) {
    return false;
  }
  if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
    auto fields = arguments(elements);
    if (fields == zc::none) { return false; }
    if (ZC_ASSERT_NONNULL(target).kind() != ValueTypeKind::Integer ||
        ZC_ASSERT_NONNULL(target).integerWidth() != IntegerBitWidth::Bit1) {
      return false;
    }
    statements.add(
        Statement::assign(destination, integerOperand(integerType(IntegerBitWidth::Bit1), 0)));
    return true;
  }
  if (ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Aggregate ||
      ZC_ASSERT_NONNULL(carrier) != ZC_ASSERT_NONNULL(target)) {
    return false;
  }
  auto fields = arguments(elements);
  if (fields == zc::none) { return false; }
  const auto construction = temporary(ZC_ASSERT_NONNULL(carrier));
  statements.add(Statement::zeroInitialize(construction));
  for (uint32_t index = 0; index < ZC_ASSERT_NONNULL(fields).size(); ++index) {
    const auto field = module.orderedFieldIndex(type, index);
    if (field == zc::none) { return false; }
    if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) { continue; }
    statements.add(Statement::insertField(construction, construction, ZC_ASSERT_NONNULL(field),
                                          zc::mv(ZC_ASSERT_NONNULL(fields)[index])));
  }
  statements.add(Statement::assign(destination, Operand::localUse(construction)));
  return true;
}

zc::Maybe<const mir::MirNominalAggregateRvalue&> FunctionLowerer::soleConstantConstruction(
    const mir::MirPlace& place) const {
  if (place.projections().size() != 0) { return zc::none; }
  const auto id = place.local();
  zc::Maybe<const mir::MirNominalAggregateRvalue&> initializer;
  for (const auto& block : source.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == mir::MirStatementKind::BorrowCreation &&
          statement.borrowCreationValue().source.local() == id &&
          statement.borrowCreationValue().kind == mir::MirBorrowKind::Mutable) {
        return zc::none;
      }
      if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.local() != id) { continue; }
      if (initializer != zc::none || assignment.destination.projections().size() != 0 ||
          assignment.value.kind() != mir::MirRvalueKind::NominalAggregate) {
        return zc::none;
      }
      initializer = assignment.value.nominalAggregateValue();
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Call &&
        block.terminator.callValue().destination.local() == id) {
      return zc::none;
    }
  }
  return initializer;
}

bool FunctionLowerer::erase(uint32_t destination, const mir::MirOperand& value,
                            SemanticTypeId sourceType, SemanticTypeId targetType) {
  ZC_IF_SOME(from, module.existential(sourceType)) {
    ZC_IF_SOME(to, module.existential(targetType)) {
      return upcastExistential(destination, value, from, to);
    }
    return false;
  }
  const auto vtable = module.vtable(sourceType, targetType);
  if (vtable == zc::none) {
    note("the existential does not have a concrete vtable in this module");
    return false;
  }
  uint32_t data = 0;
  if (escapingErasure) {
    // A returned existential cannot name a stack slot. A single immutable
    // aggregate construction admits a constant with module storage duration.
    if (value.kind() == mir::MirOperandKind::Constant ||
        !module.allowsConstantData(ZC_ASSERT_NONNULL(vtable))) {
      note("an escaping existential needs constant data and shared methods");
      return false;
    }
    const auto construction = soleConstantConstruction(value.place());
    if (construction == zc::none) {
      note("an escaping existential requires module-owned constant data");
      return false;
    }
    auto global = module.aggregateConstant(ZC_ASSERT_NONNULL(construction));
    if (global == zc::none) {
      note("an escaping existential requires a constant aggregate");
      return false;
    }
    data = temporary(ValueType::pointer(0));
    statements.add(
        Statement::globalAddr(data, module.addGlobal(zc::mv(ZC_ASSERT_NONNULL(global)))));
  } else {
    auto concrete = operand(value);
    const auto carrier = module.carrier(sourceType);
    if (concrete == zc::none || carrier == zc::none ||
        ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
      return false;
    }
    const auto storage = temporary(ZC_ASSERT_NONNULL(carrier));
    statements.add(Statement::assign(storage, zc::mv(ZC_ASSERT_NONNULL(concrete))));
    data = temporary(ValueType::pointer(0));
    statements.add(Statement::takeAddress(data, storage));
  }
  const auto table = temporary(ValueType::pointer(0));
  statements.add(Statement::vtableAddr(table, ZC_ASSERT_NONNULL(vtable)));
  buildExistential(destination, data, table);
  return true;
}

bool FunctionLowerer::upcastExistential(uint32_t destination, const mir::MirOperand& value,
                                        const type::semantic::ExistentialTypeData& from,
                                        const type::semantic::ExistentialTypeData& to) {
  if (!from.additionalInterfaces.empty() || !to.additionalInterfaces.empty()) return false;
  auto lowered = operand(value);
  if (lowered == zc::none) return false;
  const auto sourceSlot = materialize(zc::mv(ZC_ASSERT_NONNULL(lowered)));
  const auto pointer = ValueType::pointer(0);
  const auto data = temporary(pointer);
  const auto sourceTable = temporary(pointer);
  statements.add(Statement::extractField(data, sourceSlot, 0));
  statements.add(Statement::extractField(sourceTable, sourceSlot, 1));
  auto targetTable = sourceTable;
  const auto sourceKey = principalKey(from);
  const auto targetKey = principalKey(to);
  if (sourceKey != targetKey) {
    const auto slot = module.upcastSlot(sourceKey, targetKey);
    if (slot == zc::none) {
      note("the existential does not have a super vtable slot in this module");
      return false;
    }
    targetTable = temporary(pointer);
    statements.add(Statement::vtableSlotLoad(targetTable, sourceTable, ZC_ASSERT_NONNULL(slot)));
  }
  buildExistential(destination, data, targetTable);
  return true;
}

void FunctionLowerer::buildExistential(uint32_t destination, uint32_t data, uint32_t table) {
  statements.add(Statement::zeroInitialize(destination));
  statements.add(Statement::insertField(destination, destination, 0, Operand::localUse(data)));
  statements.add(Statement::insertField(destination, destination, 1, Operand::localUse(table)));
}

bool FunctionLowerer::rvalue(uint32_t destination, const mir::MirRvalue& value) {
  switch (value.kind()) {
    case mir::MirRvalueKind::Use:
      ZC_IF_SOME(lowered, operand(value.useValue().operand)) {
        statements.add(Statement::assign(destination, zc::mv(lowered)));
        return true;
      }
      return false;
    case mir::MirRvalueKind::PointerCast:
      // References and raw pointers share the target's opaque pointer carrier.
      ZC_IF_SOME(lowered, operand(value.pointerCastValue().source)) {
        statements.add(Statement::assign(destination, zc::mv(lowered)));
        return true;
      }
      return false;
    case mir::MirRvalueKind::Comparison: {
      const auto& comparison = value.comparisonValue();
      const auto isDiscriminant = [&](const mir::MirOperand& candidate) {
        return candidate.kind() == mir::MirOperandKind::Constant &&
               candidate.constantValue().value.tag() == CanonicalConstValueTag::Integer &&
               module.isTagged(operandType(candidate));
      };
      const bool tagComparison =
          isDiscriminant(comparison.left) || isDiscriminant(comparison.right);
      auto left = tagComparison ? tagOperand(comparison.left) : operand(comparison.left);
      auto right = tagComparison ? tagOperand(comparison.right) : operand(comparison.right);
      if (left == zc::none || right == zc::none) { return false; }
      statements.add(Statement::compare(destination, lirComparisonOpFor(comparison, module.types),
                                        zc::mv(ZC_ASSERT_NONNULL(left)),
                                        zc::mv(ZC_ASSERT_NONNULL(right))));
      return true;
    }
    case mir::MirRvalueKind::Arithmetic: {
      const auto& arithmetic = value.arithmeticValue();
      if (arithmetic.op == mir::MirArithmeticOperator::Pow) {
        return lowerPower(destination, arithmetic);
      }
      const auto op = lirArithmeticOpFor(arithmetic, module.types);
      if (op == zc::none) {
        note("integer exponentiation has no native reduction");
        return false;
      }
      auto left = operand(arithmetic.left);
      auto right = operand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return false; }
      statements.add(Statement::arithmetic(destination, ZC_ASSERT_NONNULL(op),
                                           zc::mv(ZC_ASSERT_NONNULL(left)),
                                           zc::mv(ZC_ASSERT_NONNULL(right))));
      return true;
    }
    case mir::MirRvalueKind::NominalAggregate:
      return construct(destination, value.nominalAggregateValue());
    case mir::MirRvalueKind::TupleAggregate: {
      const auto& tuple = value.tupleAggregateValue();
      return constructOrderedAggregate(destination, tuple.type, tuple.elements.asPtr());
    }
    case mir::MirRvalueKind::ArrayAggregate: {
      const auto& array = value.arrayAggregateValue();
      return constructOrderedAggregate(destination, array.type, array.elements.asPtr());
    }
    case mir::MirRvalueKind::ClosureEnvironment: {
      const auto& environment = value.closureEnvironmentValue();
      return constructOrderedAggregate(destination, environment.resultType,
                                       environment.elements.asPtr());
    }
    case mir::MirRvalueKind::TakeClosureEnvironment: {
      ZC_IF_SOME(source, read(value.takeClosureEnvironmentValue().source)) {
        statements.add(Statement::assign(destination, zc::mv(source)));
        moveOut(value.takeClosureEnvironmentValue().source);
        return true;
      }
      return false;
    }
    case mir::MirRvalueKind::Erase: {
      const auto& erasure = value.eraseValue();
      return erase(destination, erasure.source, erasure.sourceType, erasure.targetType);
    }
    case mir::MirRvalueKind::ErrorUnion: {
      const auto& construction = value.errorUnionValue();
      // The role carrier names the physical field for each canonical tag;
      // zero-sized alternatives have no payload slot.
      const auto carrier = local(destination);
      if (carrier == zc::none || ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Aggregate) {
        note("error-union construction needs a role-keyed aggregate carrier");
        return false;
      }
      const auto unionCarrier =
          module.errorUnionCarrierFor(construction.unionType, construction.successType);
      if (unionCarrier == zc::none ||
          ZC_ASSERT_NONNULL(unionCarrier) != ZC_ASSERT_NONNULL(carrier)) {
        note("error-union construction carrier does not match its role");
        return false;
      }
      const auto payloadIndex = module.errorUnionPayloadIndex(
          construction.unionType, construction.successType, construction.tag);
      if (payloadIndex == zc::none) {
        note("error-union construction tag has no payload alternative");
        return false;
      }
      const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(carrier));
      if (fields.size() < 1 || fields[0].type != integerType(IntegerBitWidth::Bit32)) {
        note("error-union construction tag has no payload alternative");
        return false;
      }
      auto payload = operand(construction.payload);
      if (payload == zc::none) { return false; }
      const auto payloadCarrier = operandCarrier(ZC_ASSERT_NONNULL(payload));
      const auto index = ZC_ASSERT_NONNULL(payloadIndex);
      if (index == kZeroSizedFieldIndex) {
        const auto semantic = module.carrier(operandType(construction.payload));
        if (semantic == zc::none || ZC_ASSERT_NONNULL(semantic).kind() != ValueTypeKind::Unit) {
          note("error-union payload carrier does not match its alternative");
          return false;
        }
      } else if (payloadCarrier == zc::none || index >= fields.size() ||
                 ZC_ASSERT_NONNULL(payloadCarrier) != fields[index].type) {
        note("error-union payload carrier does not match its alternative");
        return false;
      }
      // Stage the aggregate in a fresh slot so a payload that aliases the
      // destination still reads the previous value before it is replaced.
      const auto temp = temporary(ZC_ASSERT_NONNULL(carrier));
      statements.add(Statement::zeroInitialize(temp));
      statements.add(Statement::insertField(
          temp, temp, 0, integerOperand(integerType(IntegerBitWidth::Bit32), construction.tag)));
      if (index != kZeroSizedFieldIndex) {
        statements.add(
            Statement::insertField(temp, temp, index, zc::mv(ZC_ASSERT_NONNULL(payload))));
      }
      statements.add(Statement::assign(destination, Operand::localUse(temp)));
      return true;
    }
    case mir::MirRvalueKind::ExtractField: {
      const auto& extract = value.extractFieldValue();
      auto lowered = operand(extract.source);
      if (lowered == zc::none) { return false; }
      const auto ordinal = materialize(zc::mv(ZC_ASSERT_NONNULL(lowered)));
      SemanticTypeId success;
      ZC_IF_SOME(role, localSuccesses.find(ordinal)) { success = role; }
      const auto index = module.extractionIndex(operandType(extract.source), success,
                                                extract.fieldIndex, extract.resultType);
      if (index == zc::none) { return false; }
      const auto resultCarrier = module.carrier(extract.resultType);
      const auto destinationCarrier = local(destination);
      if (resultCarrier == zc::none || destinationCarrier == zc::none) { return false; }
      if (ZC_ASSERT_NONNULL(resultCarrier).kind() == ValueTypeKind::Unit) {
        if (ZC_ASSERT_NONNULL(destinationCarrier) != integerType(IntegerBitWidth::Bit1)) {
          return false;
        }
        statements.add(
            Statement::assign(destination, integerOperand(integerType(IntegerBitWidth::Bit1), 0)));
        return true;
      }
      const auto sourceType = local(ordinal);
      if (sourceType == zc::none ||
          ZC_ASSERT_NONNULL(sourceType).kind() != ValueTypeKind::Aggregate) {
        note("field extraction requires a materialized aggregate");
        return false;
      }
      const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(sourceType));
      if (ZC_ASSERT_NONNULL(index) == kZeroSizedFieldIndex ||
          ZC_ASSERT_NONNULL(index) >= fields.size() ||
          fields[ZC_ASSERT_NONNULL(index)].type != ZC_ASSERT_NONNULL(destinationCarrier)) {
        return false;
      }
      statements.add(Statement::extractField(destination, ordinal, ZC_ASSERT_NONNULL(index)));
      return true;
    }
    case mir::MirRvalueKind::Discriminant: {
      auto source = read(value.discriminantValue().source);
      if (source == zc::none) return false;
      auto tag = readTag(zc::mv(ZC_ASSERT_NONNULL(source)));
      if (tag == zc::none) return false;
      statements.add(Statement::assign(destination, zc::mv(ZC_ASSERT_NONNULL(tag))));
      return true;
    }
    case mir::MirRvalueKind::FunctionAddress:
      ZC_IF_SOME(index, module.callable(value.functionAddressValue().function)) {
        statements.add(Statement::functionSymbolAddr(destination, index + 1));
        return true;
      }
      note("function address has no emitted target");
      return false;
  }
  ZC_UNREACHABLE;
}

bool FunctionLowerer::assignment(const mir::MirAssignmentStatement& assignment) {
  // Moving every field out of the destination may leave no drop actions.
  // Construct into separate storage before replacing any aliased source.
  const bool rebuild = assignment.initialization == mir::MirInitializationKind::Overwrite &&
                       assignment.value.kind() == mir::MirRvalueKind::NominalAggregate;
  if (!rebuild && assignment.destination.projections().size() == 0) {
    return rvalue(assignment.destination.local().ordinal(), assignment.value);
  }
  if (assignment.value.kind() == mir::MirRvalueKind::Use) {
    ZC_IF_SOME(value, operand(assignment.value.useValue().operand)) {
      return write(assignment.destination, zc::mv(value));
    }
    return false;
  }
  ZC_IF_SOME(carrier, module.carrier(assignment.destination.resultType())) {
    const auto slotCarrier =
        carrier.kind() == ValueTypeKind::Unit ? integerType(IntegerBitWidth::Bit1) : carrier;
    const auto slot = temporary(slotCarrier);
    return rvalue(slot, assignment.value) && write(assignment.destination, Operand::localUse(slot));
  }
  return false;
}

bool FunctionLowerer::statement(const mir::MirStatement& statement) {
  switch (statement.kind()) {
    case mir::MirStatementKind::StorageLive:
    case mir::MirStatementKind::StorageDead:
    case mir::MirStatementKind::UnsafeScopeBoundary:
    case mir::MirStatementKind::Deinitialize:
      // These operations record logical storage and move state.
      return true;
    case mir::MirStatementKind::Assign:
      note("assignment has no native representation for its operands or result");
      return assignment(statement.assignmentValue());
    case mir::MirStatementKind::BorrowCreation: {
      note("borrow source does not have addressable native storage");
      const auto& borrow = statement.borrowCreationValue();
      if (borrow.kind == mir::MirBorrowKind::Mutable) {
        freshMutableBorrow = borrow.destination.local();
      }
      const auto source = addressSlot(borrow.source);
      return source != zc::none &&
             write(borrow.destination, Operand::localUse(ZC_ASSERT_NONNULL(source)));
    }
    case mir::MirStatementKind::SetDiscriminant: {
      note("enum discriminant has no verified native representation");
      const auto& discriminant = statement.setDiscriminantValue();
      const auto tag = module.discriminant(discriminant.variant);
      if (tag == zc::none) { return false; }
      auto tagValue = integerOperand(integerType(IntegerBitWidth::Bit32), ZC_ASSERT_NONNULL(tag));
      const auto carrier = module.carrier(discriminant.destination.resultType());
      if (carrier == zc::none) { return false; }
      if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Integer) {
        return write(discriminant.destination,
                     integerOperand(ZC_ASSERT_NONNULL(carrier), ZC_ASSERT_NONNULL(tag)));
      }
      const auto destination = address(discriminant.destination);
      if (destination == zc::none) { return false; }
      const auto [slot, offset] = ZC_ASSERT_NONNULL(destination);
      statements.add(Statement::storeField(slot, zc::mv(tagValue), offset));
      return true;
    }
  }
  ZC_UNREACHABLE;
}

zc::Maybe<LirBlockId> FunctionLowerer::target(mir::MirBlockId id) const {
  if (!id.isValid() || id.ordinal() > source.blocks.size()) { return zc::none; }
  return LirBlockId::fromOrdinal(id.ordinal());
}

zc::Maybe<Terminator> FunctionLowerer::returnValue(const mir::MirReturnTerminator& value) {
  if (returnCarrier.kind() == ValueTypeKind::Unit) { return Terminator::returnVoid(); }
  if (value.value == zc::none) { return zc::none; }
  const auto& result = ZC_ASSERT_NONNULL(value.value);
  auto lowered = operand(result);
  if (lowered == zc::none) { return zc::none; }
  auto& returned = ZC_ASSERT_NONNULL(lowered);
  if (returned.isStringConstant()) {
    return Terminator::returnString(zc::mv(returned).releaseStringConstant());
  }
  if (!returned.isConstant() || returned.isAggregateConstant()) {
    return Terminator::returnLocal(materialize(zc::mv(returned)));
  }
  if (returned.isFloatConstant()) { return Terminator::returnFloat(returned.floatConstantValue()); }
  return Terminator::returnInteger(returned.constantValue());
}

zc::Maybe<Terminator> FunctionLowerer::switchInt(const mir::MirSwitchIntTerminator& value) {
  const auto discriminantType = operandType(value.discriminant);
  auto operandValue = module.isTagged(discriminantType) ? tagOperand(value.discriminant)
                                                        : operand(value.discriminant);
  auto fallback = target(value.defaultTarget);
  if (operandValue == zc::none || fallback == zc::none) { return zc::none; }
  const auto discr = materialize(zc::mv(ZC_ASSERT_NONNULL(operandValue)));
  const auto carrier = local(discr);
  if (carrier == zc::none || ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Integer) {
    return zc::none;
  }
  zc::Vector<SwitchArm> arms;
  for (const auto& arm : value.arms) {
    const auto armTarget = target(arm.target);
    const auto bits =
        module.switchBits(arm.value, operandType(value.discriminant), ZC_ASSERT_NONNULL(carrier));
    if (armTarget == zc::none || bits == zc::none) { return zc::none; }
    arms.add(SwitchArm{ZC_ASSERT_NONNULL(bits), ZC_ASSERT_NONNULL(armTarget)});
  }
  if (arms.empty()) { return Terminator::gotoBlock(ZC_ASSERT_NONNULL(fallback)); }
  if (ZC_ASSERT_NONNULL(carrier).integerWidth() == IntegerBitWidth::Bit1) {
    auto trueTarget = ZC_ASSERT_NONNULL(fallback);
    auto falseTarget = trueTarget;
    for (const auto& arm : arms) {
      if (arm.bits == 0) {
        falseTarget = arm.target;
      } else if (arm.bits == 1) {
        trueTarget = arm.target;
      } else {
        return zc::none;
      }
    }
    if (trueTarget == ZC_ASSERT_NONNULL(fallback) || falseTarget == ZC_ASSERT_NONNULL(fallback)) {
      return Terminator::condBranch(discr, trueTarget, falseTarget);
    }
  }
  return Terminator::switchInt(discr, ZC_ASSERT_NONNULL(fallback), zc::mv(arms));
}

zc::Maybe<Terminator> FunctionLowerer::directCall(const mir::MirCallTerminator& value,
                                                  CallOutput output) {
  if (value.unwindTarget != zc::none) {
    note("native call lowering does not support unwind edges");
    return zc::none;
  }
  if (value.callee.kind() == mir::MirCallableIdentityKind::ExternalCdecl) {
    const auto definition = value.callee.externalDefinition();
    const auto symbol = module.declareCFunction(definition);
    if (symbol == zc::none || value.effect.kind() != mir::MirCallEffectKind::NoActivation) {
      note("invalid C function declaration or call effect");
      return zc::none;
    }
    const auto& signature = ZC_ASSERT_NONNULL(module.signature(definition))
                                .payload.variant()
                                .get<checker::signature::CallableSignature>();
    if (signature.parameters.size() != value.arguments.size() ||
        signature.success != value.destination.resultType())
      return zc::none;
    zc::Vector<Operand> arguments(value.arguments.size());
    for (const auto& input : value.arguments) {
      if (operandType(input) != signature.parameters[arguments.size()].type) return zc::none;
      auto lowered = operand(input);
      if (lowered == zc::none) return zc::none;
      arguments.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
    }
    const auto result = ZC_ASSERT_NONNULL(module.carrier(signature.success));
    return Terminator::externCall(ZC_ASSERT_NONNULL(symbol),
                                  result.kind() == ValueTypeKind::Unit ? 0 : output.slot,
                                  zc::mv(arguments), output.next);
  }
  const auto index = module.callable(value.callee);
  if (index == zc::none) {
    note("direct call has no emitted source or monomorphic body");
    return zc::none;
  }
  const auto& callee = module.callables[ZC_ASSERT_NONNULL(index)];
  size_t parameterCount = 0;
  zc::Vector<Operand> operands;
  for (const auto& parameter : callee.body.locals) {
    if (parameter.kind != mir::MirLocalKind::Parameter) { break; }
    if (parameterCount >= value.arguments.size()) {
      note("direct call arity does not match its declared parameters");
      return zc::none;
    }
    const auto& argument = value.arguments[parameterCount++];
    const auto actual = operandType(argument);
    if (actual == parameter.type) {
      auto lowered = operand(argument);
      if (lowered == zc::none) { return zc::none; }
      operands.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
      continue;
    }
    const auto parameterType = module.typeData(parameter.type);
    const auto parameterCarrier = module.carrier(parameter.type);
    if (parameterType == zc::none || parameterCarrier == zc::none ||
        !ZC_ASSERT_NONNULL(parameterType).is<type::semantic::ExistentialTypeData>()) {
      note("direct call argument type does not match its declared parameter");
      return zc::none;
    }
    const auto existential = temporary(ZC_ASSERT_NONNULL(parameterCarrier));
    if (!erase(existential, argument, actual, parameter.type)) { return zc::none; }
    operands.add(Operand::localUse(existential));
  }
  if (parameterCount != value.arguments.size()) {
    note("direct call arity does not match its declared parameters");
    return zc::none;
  }
  if (callee.body.sourceDefinitionKind == identity::DefinitionKind::Method && parameterCount > 0 &&
      value.arguments[0].kind() != mir::MirOperandKind::Constant &&
      freshMutableBorrow == value.arguments[0].place().local() &&
      value.effect.activatedMutableReceiver() != freshMutableBorrow) {
    note("a fresh mutable receiver borrow has no call activation");
    return zc::none;
  }
  if (value.destination.resultType() != callee.body.resultType) {
    note("direct call result type does not match its destination");
    return zc::none;
  }
  if (callee.resultCarrier == zc::none) {
    note("direct callee has no native result carrier");
    return zc::none;
  }
  // A unit call stores nothing, so its placeholder destination slot (an i1
  // local) is intentionally not the void return carrier.
  if (ZC_ASSERT_NONNULL(callee.resultCarrier).kind() != ValueTypeKind::Unit &&
      value.destination.projections().size() == 0 &&
      local(value.destination.local().ordinal()) != callee.resultCarrier) {
    note("direct call result carrier does not match its destination");
    return zc::none;
  }
  const auto returnType = callee.resultCarrier;
  ZC_IF_SOME(environment, value.effect.consumedClosureEnvironment()) {
    const auto& local = source.locals[environment.ordinal() - 1];
    updateDropFlags(mir::MirPlace(environment, local.type, {}, local.type), false);
  }
  if (ZC_ASSERT_NONNULL(returnType).kind() == ValueTypeKind::Unit) {
    return Terminator::callVoidFunction(ZC_ASSERT_NONNULL(index), zc::mv(operands), output.next);
  }
  return Terminator::callFunction(ZC_ASSERT_NONNULL(index), output.slot, zc::mv(operands),
                                  output.next);
}

zc::Maybe<ValueType> FunctionLowerer::callResultCarrier(const mir::MirPlace& destination) {
  if (destination.projections().size() == 0) {
    ZC_IF_SOME(success, localSuccesses.find(destination.local().ordinal())) {
      return module.errorUnionCarrierFor(destination.resultType(), success);
    }
  }
  return module.carrier(destination.resultType());
}

zc::Maybe<Terminator> FunctionLowerer::callPointer(uint32_t pointer,
                                                   const mir::MirPlace& destination,
                                                   CallOutput output,
                                                   zc::Vector<Operand>&& operands) {
  const auto returnType = callResultCarrier(destination);
  if (returnType == zc::none) return zc::none;
  zc::Vector<ValueType> parameterTypes;
  for (const auto& operand : operands) {
    const auto carrier = operandCarrier(operand);
    if (carrier == zc::none) { return zc::none; }
    parameterTypes.add(ZC_ASSERT_NONNULL(carrier));
  }
  const auto result = ZC_ASSERT_NONNULL(returnType);
  return Terminator::indirectCall(pointer, result.kind() == ValueTypeKind::Unit ? 0 : output.slot,
                                  zc::mv(operands), result, zc::mv(parameterTypes), output.next);
}

zc::Maybe<Terminator> FunctionLowerer::indirectCall(const mir::MirIndirectCallTerminator& value,
                                                    CallOutput output) {
  auto receiver = operand(value.receiver);
  if (receiver == zc::none) { return zc::none; }
  auto base = materialize(zc::mv(ZC_ASSERT_NONNULL(receiver)));
  auto receiverType = module.typeData(operandType(value.receiver));
  if (receiverType == zc::none) { return zc::none; }
  using namespace type::semantic;
  if (ZC_ASSERT_NONNULL(receiverType).is<ReferenceTypeData>()) {
    const auto referent = ZC_ASSERT_NONNULL(receiverType).get<ReferenceTypeData>().referent;
    receiverType = module.typeData(referent);
    const auto carrier = module.carrier(referent);
    if (carrier == zc::none) { return zc::none; }
    const auto loaded = temporary(ZC_ASSERT_NONNULL(carrier));
    statements.add(Statement::loadField(loaded, base, 0));
    base = loaded;
  }
  if (receiverType == zc::none || !ZC_ASSERT_NONNULL(receiverType).is<ExistentialTypeData>()) {
    note("dynamic dispatch requires an existential value or a reference to one");
    return zc::none;
  }
  ZC_IF_SOME(declaration, module.signature(value.method)) {
    ZC_IF_SOME(contract,
               declaration.payload.variant().tryGet<checker::signature::CallableSignature>()) {
      if (contract.raises != zc::none) {
        note("raising dynamic dispatch has no native ABI");
        return zc::none;
      }
    }
  }
  const auto& existential = ZC_ASSERT_NONNULL(receiverType).get<ExistentialTypeData>();
  const auto field = module.methodSlot(existential, value.interface, value.method);
  if (field == zc::none || value.unwindTarget != zc::none) {
    note("dynamic dispatch requires a verified vtable slot and a normal continuation");
    return zc::none;
  }
  const auto data = temporary(ValueType::pointer(0));
  const auto table = temporary(ValueType::pointer(0));
  const auto function = temporary(ValueType::pointer(0));
  statements.add(Statement::extractField(data, base, 0));
  statements.add(Statement::extractField(table, base, 1));
  statements.add(Statement::vtableSlotLoad(function, table, ZC_ASSERT_NONNULL(field)));
  auto explicitArgs = arguments(value.arguments.asPtr());
  if (explicitArgs == zc::none) { return zc::none; }
  zc::Vector<Operand> operands;
  operands.add(Operand::localUse(data));
  for (auto& argument : ZC_ASSERT_NONNULL(explicitArgs)) { operands.add(zc::mv(argument)); }
  return callPointer(function, value.destination, output, zc::mv(operands));
}

void FunctionLowerer::discoverCodePointers() {
  codeOriginsReady = true;
  auto record = [&](uint32_t slot, DefId definition, uint32_t alias) {
    auto& origin = codeOrigins.findOrCreate(
        slot, [&] { return decltype(codeOrigins)::Entry{slot, CodePointerOrigin{}}; });
    if (origin.assigned) {
      if (origin.definition != definition || origin.alias != alias) { origin.ambiguous = true; }
    } else {
      origin.assigned = true;
      origin.definition = definition;
      origin.alias = alias;
    }
  };
  for (const auto& block : source.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == mir::MirStatementKind::BorrowCreation &&
          statement.borrowCreationValue().kind == mir::MirBorrowKind::Mutable) {
        record(statement.borrowCreationValue().source.local().ordinal(), {}, 0);
      }
      if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
      const auto& assignment = statement.assignmentValue();
      const auto destination = assignment.destination.local().ordinal();
      if (assignment.value.kind() == mir::MirRvalueKind::FunctionAddress &&
          assignment.destination.projections().size() == 0) {
        record(destination, assignment.value.functionAddressValue().function, 0);
      } else if (assignment.value.kind() == mir::MirRvalueKind::Use &&
                 assignment.destination.projections().size() == 0) {
        const auto& operand = assignment.value.useValue().operand;
        if (operand.kind() != mir::MirOperandKind::Constant &&
            operand.place().projections().size() == 0) {
          record(destination, {}, operand.place().local().ordinal());
        } else {
          record(destination, {}, 0);
        }
      } else {
        record(destination, {}, 0);
      }
    }
    const auto& terminator = block.terminator;
    switch (terminator.kind()) {
      case mir::MirTerminatorKind::Call:
        record(terminator.callValue().destination.local().ordinal(), {}, 0);
        break;
      case mir::MirTerminatorKind::IndirectCall:
        record(terminator.indirectCallValue().destination.local().ordinal(), {}, 0);
        break;
      case mir::MirTerminatorKind::CodePointerCall:
        record(terminator.codePointerCallValue().destination.local().ordinal(), {}, 0);
        break;
      default:
        break;
    }
  }
}

zc::Maybe<uint32_t> FunctionLowerer::pointerTarget(const mir::MirOperand& pointer) const {
  if (pointer.kind() == mir::MirOperandKind::Constant ||
      pointer.place().projections().size() != 0) {
    return zc::none;
  }
  auto slot = pointer.place().local().ordinal();
  for (size_t visited = 0; slot != 0 && visited < codeOrigins.size(); ++visited) {
    const auto found = codeOrigins.find(slot);
    if (found == zc::none || ZC_ASSERT_NONNULL(found).ambiguous) { return zc::none; }
    const auto& origin = ZC_ASSERT_NONNULL(found);
    if (origin.definition.isValid()) { return module.callable(origin.definition); }
    slot = origin.alias;
  }
  return zc::none;
}

zc::Maybe<Terminator> FunctionLowerer::codePointerCall(
    const mir::MirCodePointerCallTerminator& value, CallOutput output) {
  if (value.unwindTarget != zc::none) { return zc::none; }
  const auto data = module.typeData(operandType(value.function));
  if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::FunctionTypeData>()) {
    note("a code pointer requires a verified function signature");
    return zc::none;
  }
  const auto& signature = ZC_ASSERT_NONNULL(data).get<type::semantic::FunctionTypeData>();
  const bool raising = signature.raises != zc::none;
  if (signature.parameters.size() > value.arguments.size()) {
    note("the code pointer signature does not agree with the call");
    return zc::none;
  }
  // A raising function value returns its canonical error union; its role
  // carrier is keyed by the called function type's success component.
  zc::Maybe<ValueType> expectedResult;
  if (raising) {
    expectedResult = module.errorUnionCarrierFor(value.destination.resultType(), signature.success);
  } else {
    if (signature.success != value.destination.resultType()) {
      note("the code pointer signature does not agree with the call");
      return zc::none;
    }
    expectedResult = module.carrier(signature.success);
  }
  if (expectedResult == zc::none) { return zc::none; }
  if (raising && value.destination.projections().size() != 0) {
    note("a code pointer call requires a whole-place destination");
    return zc::none;
  }
  if (raising && local(value.destination.local().ordinal()) != expectedResult) {
    note("the code pointer result carrier does not match its destination");
    return zc::none;
  }
  for (size_t index = 0; index < signature.parameters.size(); ++index) {
    if (signature.parameters[index] != operandType(value.arguments[index])) { return zc::none; }
  }
  if (!codeOriginsReady) { discoverCodePointers(); }
  ZC_IF_SOME(index, pointerTarget(value.function)) {
    const auto& callable = module.callables[index];
    if (raising) {
      if (!callable.resultSuccess.isValid() || callable.resultSuccess != signature.success ||
          callable.resultCarrier != expectedResult) {
        note("the code pointer's physical result role does not match its signature");
        return zc::none;
      }
    } else if (callable.result != signature.success) {
      return zc::none;
    }
    size_t parameter = 0;
    for (const auto& local : callable.body.locals) {
      if (local.kind != mir::MirLocalKind::Parameter) { break; }
      if (parameter >= value.arguments.size() ||
          local.type != operandType(value.arguments[parameter])) {
        note("the code pointer's physical parameters do not match its arguments");
        return zc::none;
      }
      ++parameter;
    }
    if (parameter != value.arguments.size()) { return zc::none; }
  } else if (signature.parameters.size() != value.arguments.size()) {
    note("closure capture arguments require a known physical function signature");
    return zc::none;
  }
  auto pointer = operand(value.function);
  auto operands = arguments(value.arguments.asPtr());
  if (pointer == zc::none || operands == zc::none) { return zc::none; }
  return callPointer(materialize(zc::mv(ZC_ASSERT_NONNULL(pointer))), value.destination, output,
                     zc::mv(ZC_ASSERT_NONNULL(operands)));
}

zc::Maybe<Terminator> FunctionLowerer::taskSpawn(const mir::MirTaskSpawnTerminator& value,
                                                 CallOutput output) {
  const auto index = module.callable(value.entry);
  if (index == zc::none) {
    note("task spawn entry does not resolve to an emitted function");
    return zc::none;
  }
  const auto& entry = module.callables[ZC_ASSERT_NONNULL(index)];
  auto argument = operand(value.argument);
  if (argument == zc::none) return zc::none;
  const auto pointer = ValueType::pointer(0);
  const auto thunk = temporary(pointer);
  uint32_t thunkIndex = ZC_ASSERT_NONNULL(index);
  ZC_IF_SOME(adapter, entry.taskThunkIndex) { thunkIndex = adapter; }
  statements.add(Statement::functionSymbolAddr(thunk, thunkIndex + 1));
  zc::Vector<Operand> operands;
  operands.add(Operand::localUse(thunk));
  operands.add(zc::mv(ZC_ASSERT_NONNULL(argument)));
  return Terminator::externCall(module.declareTaskRuntimeSymbol(true), output.slot,
                                zc::mv(operands), output.next);
}

zc::Maybe<Terminator> FunctionLowerer::taskJoin(const mir::MirTaskJoinTerminator& value,
                                                CallOutput output) {
  auto handle = operand(value.handle);
  if (handle == zc::none) return zc::none;
  zc::Vector<Operand> operands;
  operands.add(zc::mv(ZC_ASSERT_NONNULL(handle)));
  return Terminator::externCall(module.declareTaskRuntimeSymbol(false), output.slot,
                                zc::mv(operands), output.next);
}

zc::OneOf<Function, UnsupportedFeature, InvalidMir> FunctionLowerer::lower(
    zc::String&& symbol, bool internal, SemanticTypeId resultType,
    zc::Maybe<ValueType> resultCarrier, SemanticTypeId resultSuccess,
    zc::Maybe<ir::InstanceId> instance, zc::ArrayPtr<const uint8_t> identityFrame) {
  if (module.typeData(resultType) == zc::none) {
    return InvalidMir{zc::str("result type does not belong to the semantic type store")};
  }
  if (resultCarrier == zc::none) {
    return UnsupportedFeature{zc::str("return type has no native ABI carrier")};
  }
  returnCarrier = ZC_ASSERT_NONNULL(resultCarrier);
  escapingErasure = module.returnsExistential(resultType);
  // Validate the local slot shape before resolving role carriers, which read
  // the declared semantic types.
  uint32_t expectedOrdinal = 0;
  bool seenBodyLocal = false;
  for (const auto& sourceLocal : source.locals) {
    const bool parameter = sourceLocal.kind == mir::MirLocalKind::Parameter;
    ++expectedOrdinal;
    if (sourceLocal.id.ordinal() != expectedOrdinal || (parameter && seenBodyLocal)) {
      return InvalidMir{zc::str("non-dense local IDs or parameter declared after body locals")};
    }
    if (!parameter) { seenBodyLocal = true; }
    if (module.typeData(sourceLocal.type) == zc::none) {
      return InvalidMir{zc::str("local ", sourceLocal.id.ordinal(),
                                " type does not belong to the semantic type store")};
    }
  }
  if (!resolveLocalCarriers(resultSuccess)) {
    return UnsupportedFeature{zc::str("conflicting local error-union roles")};
  }
  for (const auto& sourceLocal : source.locals) {
    const bool parameter = sourceLocal.kind == mir::MirLocalKind::Parameter;
    zc::Maybe<ValueType> localType;
    ZC_IF_SOME(role, localSuccesses.find(sourceLocal.id.ordinal())) {
      localType = module.errorUnionCarrierFor(sourceLocal.type, role);
    } else {
      localType = module.carrier(sourceLocal.type);
    }
    if (localType == zc::none) {
      return UnsupportedFeature{
          zc::str("local ", sourceLocal.id.ordinal(), " has no native ABI carrier")};
    }
    const auto slot = ZC_ASSERT_NONNULL(localType).kind() == ValueTypeKind::Unit
                          ? integerType(IntegerBitWidth::Bit1)
                          : ZC_ASSERT_NONNULL(localType);
    (parameter ? parameters : locals).add(Local(sourceLocal.id.ordinal(), slot));
  }
  if (source.blocks.empty()) { return InvalidMir{zc::str("MIR function has no entry block")}; }
  indexDrops();
  for (const auto& block : source.blocks) {
    const auto id = target(block.id);
    if (id == zc::none || block.id.ordinal() != blocks.size() + 1) {
      return InvalidMir{zc::str("MIR function has a non-dense block ID")};
    }
    auto current = ZC_ASSERT_NONNULL(id);
    freshMutableBorrow = zc::none;
    uint32_t statementIndex = 0;
    for (const auto& item : block.statements) {
      if (!lowerStatement(item, block.id, statementIndex++, current)) {
        return UnsupportedFeature{
            zc::str("block ", block.id.ordinal(), " statement ", statementIndex, ": ", failure)};
      }
    }
    note("terminator has an unresolved continuation");
    if (!lowerTerminator(block, current)) {
      return UnsupportedFeature{zc::str("block ", block.id.ordinal(), ": ", failure)};
    }
  }
  for (auto& block : cleanupBlocks) blocks.add(zc::mv(block));
  auto function = Function(source.owner, zc::mv(symbol), returnCarrier, zc::mv(parameters),
                           zc::mv(locals), zc::mv(blocks));
  if (instance != zc::none) {
    function =
        zc::mv(function).withInstance(ZC_ASSERT_NONNULL(instance), zc::heapArray(identityFrame));
  }
  if (internal) { return zc::mv(function).withLinkage(FunctionLinkage::Internal); }
  return function;
}

zc::OneOf<Function, UnsupportedFeature, InvalidMir> lowerFunction(
    ModuleLowerer& module, const mir::MirFunction& source, zc::String&& symbol, bool internal,
    SemanticTypeId resultType, zc::Maybe<ValueType> resultCarrier, SemanticTypeId resultSuccess,
    zc::Maybe<ir::InstanceId> instance, zc::ArrayPtr<const uint8_t> identityFrame) {
  return FunctionLowerer(module, source)
      .lower(zc::mv(symbol), internal, resultType, zc::mv(resultCarrier), resultSuccess,
             zc::mv(instance), identityFrame);
}

}  // namespace zomlang::compiler::lir::detail
