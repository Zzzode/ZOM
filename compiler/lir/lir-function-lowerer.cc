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
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/lir/lir-function-lowerer-internal.h"
#include "compiler/lir/mir-operand-type.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {
namespace {

using checker::signature::CanonicalConstValueTag;

ComparisonOp lirComparisonOpFor(const mir::MirComparisonRvalue& comparison,
                                const type::SemanticTypeStore& semanticTypes) {
  // Pointer carriers are unsigned addresses: every ordering comparison uses
  // the unsigned family. Eq/Ne are already sign-independent.
  const bool unsignedOrdered = isUnsignedIntegerOperand(comparison.left, semanticTypes) ||
                               isPointerOperand(comparison.left, semanticTypes);
  switch (comparison.op) {
    case mir::MirComparisonOperator::Eq:
      return ComparisonOp::Eq;
    case mir::MirComparisonOperator::Ne:
      return ComparisonOp::Ne;
    case mir::MirComparisonOperator::Lt:
      return unsignedOrdered ? ComparisonOp::ULt : ComparisonOp::Lt;
    case mir::MirComparisonOperator::Le:
      return unsignedOrdered ? ComparisonOp::ULe : ComparisonOp::Le;
    case mir::MirComparisonOperator::Gt:
      return unsignedOrdered ? ComparisonOp::UGt : ComparisonOp::Gt;
    case mir::MirComparisonOperator::Ge:
      return unsignedOrdered ? ComparisonOp::UGe : ComparisonOp::Ge;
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

uint32_t FunctionLowerer::temporaryTyped(ValueType carrier, SemanticTypeId storageType,
                                         AbiSlotProvenance&& provenance) {
  const auto ordinal = static_cast<uint32_t>(parameters.size() + locals.size() + 1);
  locals.add(Local(ordinal, carrier, PointerAttributes{}, storageType, zc::mv(provenance)));
  return ordinal;
}

uint32_t FunctionLowerer::temporaryForSemantic(SemanticTypeId type) {
  const auto carrier = module.carrier(type);
  if (carrier == zc::none) return 0;
  const auto slotCarrier = ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit
                               ? integerType(IntegerBitWidth::Bit1)
                               : ZC_ASSERT_NONNULL(carrier);
  AbiSlotProvenance provenance;
  ZC_IF_SOME(interfaceId, module.interfaceInstance(type)) {
    (void)module.interfaceLayout(interfaceId);
    provenance = AbiSlotProvenance(AbiProvenance::ownedDyn(interfaceId.clone()), zc::none);
    return temporaryTyped(slotCarrier, type, zc::mv(provenance));
  }
  if (module.unwrapReferenceChain(type) != zc::none) {
    // A reference to a dynamic trait object carries ref-to-dyn provenance.
    auto data = module.typeData(type);
    if (data != zc::none && ZC_ASSERT_NONNULL(data).is<type::semantic::ReferenceTypeData>()) {
      const auto& reference = ZC_ASSERT_NONNULL(data).get<type::semantic::ReferenceTypeData>();
      ZC_IF_SOME(interfaceId, module.interfaceInstance(reference.referent)) {
        (void)module.interfaceLayout(interfaceId);
        provenance = AbiSlotProvenance(
            AbiProvenance::refToDyn(interfaceId.clone(),
                                    reference.mutability == type::semantic::Mutability::Mutable),
            zc::none);
        return temporaryTyped(slotCarrier, type, zc::mv(provenance));
      }
    }
  }
  return temporaryTyped(slotCarrier, type, zc::mv(provenance));
}

zc::Maybe<uint32_t> FunctionLowerer::ensureFrameSentinel(uint32_t alignment, bool writable,
                                                         identity::SemanticTypeId sourceType) {
  if (alignment == 0) alignment = 1;
  const uint64_t key = (uint64_t{alignment} << 1) | (writable ? 1u : 0u);
  ZC_IF_SOME(existing, frameSentinelPointers.find(key)) { return existing; }
  const uint32_t ordinal = static_cast<uint32_t>(frameSentinels.size() + 1);
  frameSentinels.add(FrameSentinelStorage{
      ordinal, alignment, alignment,
      writable ? GlobalStorageClass::Writable : GlobalStorageClass::ReadOnly, sourceType});
  const uint32_t pointer = temporary(ValueType::pointer(0));
  statements.add(Statement::frameSentinelAddr(pointer, ordinal));
  frameSentinelPointers.insert(key, pointer);
  return pointer;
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
  const auto lowered = lowerPlace(place);
  if (lowered == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
    return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
  }
  if (ZC_ASSERT_NONNULL(lowered).isValue) {
    if (ZC_ASSERT_NONNULL(lowered).valueCarrier != ZC_ASSERT_NONNULL(carrier)) { return zc::none; }
    return Operand::localUse(ZC_ASSERT_NONNULL(lowered).valueSlot);
  }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered).address;
  const uint32_t value = temporaryForSemantic(place.resultType());
  if (value == 0) { return zc::none; }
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
  const auto lowered = lowerPlace(destination);
  if (lowered == zc::none) { return false; }
  if (ZC_ASSERT_NONNULL(lowered).isValue) { return false; }
  if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
    const auto valueCarrier = operandCarrier(value);
    return valueCarrier != zc::none &&
           ZC_ASSERT_NONNULL(valueCarrier) == integerType(IntegerBitWidth::Bit1);
  }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered).address;
  statements.add(Statement::storeField(slot, zc::mv(value), offset));
  return true;
}

bool FunctionLowerer::constructDirect(uint32_t destination,
                                      const mir::MirNominalAggregateRvalue& value) {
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

bool FunctionLowerer::construct(uint32_t destination, const mir::MirNominalAggregateRvalue& value) {
  const auto carrier = local(destination);
  if (carrier == zc::none) { return false; }
  const auto semanticCarrier = module.carrier(value.type);
  if (semanticCarrier == zc::none) { return false; }
  const bool stagedAggregate =
      ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Aggregate &&
      ZC_ASSERT_NONNULL(semanticCarrier).kind() == ValueTypeKind::Aggregate &&
      ZC_ASSERT_NONNULL(semanticCarrier) == ZC_ASSERT_NONNULL(carrier) &&
      module.aggregateConstant(value) == zc::none;
  if (!stagedAggregate) { return constructDirect(destination, value); }
  // Stage every field in independent storage before replacing the destination,
  // so a construction that reads the destination's previous fields never sees
  // cleared storage.
  const auto construction = temporary(ZC_ASSERT_NONNULL(carrier));
  if (!constructDirect(construction, value)) { return false; }
  statements.add(Statement::assign(destination, Operand::localUse(construction)));
  return true;
}

bool FunctionLowerer::rvalueStaged(uint32_t destination, const mir::MirRvalue& value) {
  if (value.kind() == mir::MirRvalueKind::NominalAggregate) {
    return constructDirect(destination, value.nominalAggregateValue());
  }
  return rvalue(destination, value);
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
                            SemanticTypeId sourceType, SemanticTypeId targetType,
                            zc::Maybe<checker::checked::CoercionSite> site) {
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
  return eraseConcrete(destination, value, sourceType, ZC_ASSERT_NONNULL(vtable), site);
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
    const auto sourceInterface = module.interfaceInstance(from);
    if (sourceInterface == zc::none) return false;
    targetTable = temporary(pointer);
    statements.add(Statement::vtableSlotLoad(targetTable, sourceTable,
                                             ZC_ASSERT_NONNULL(sourceInterface).clone(),
                                             VtableSlotRole::Ancestor, ZC_ASSERT_NONNULL(slot)));
  }
  buildExistential(destination, data, targetTable);
  return true;
}

void FunctionLowerer::buildExistential(uint32_t destination, uint32_t data, uint32_t table) {
  statements.add(Statement::zeroInitialize(destination));
  statements.add(Statement::insertField(destination, destination, 0, Operand::localUse(data)));
  statements.add(Statement::insertField(destination, destination, 1, Operand::localUse(table)));
}

bool FunctionLowerer::lowerGlobalLoad(uint32_t destination, const mir::MirGlobalLoadRvalue& load) {
  auto found = module.sourceGlobal(load.global);
  if (found == zc::none) {
    note("global load has no source declaration");
    return false;
  }
  const auto& global = ZC_ASSERT_NONNULL(found);
  if (global.addresslessConstant) {
    note("addressless const has no global load");
    return false;
  }
  if (global.type != load.resultType) {
    note("global load result type does not match its declaration");
    return false;
  }
  const auto destinationCarrier = local(destination);
  if (destinationCarrier == zc::none) { return false; }
  if (global.zeroSized) {
    if (global.external) return false;
    if (ZC_ASSERT_NONNULL(destinationCarrier) != integerType(IntegerBitWidth::Bit1)) {
      note("zero-sized global load requires a unit carrier slot");
      return false;
    }
    statements.add(
        Statement::assign(destination, integerOperand(integerType(IntegerBitWidth::Bit1), 0)));
    return true;
  }
  if (global.storageOrdinal == 0) {
    note("global load has no read-only storage");
    return false;
  }
  if (ZC_ASSERT_NONNULL(destinationCarrier) != global.carrier) {
    note("global load destination carrier does not match its declaration");
    return false;
  }
  statements.add(global.external ? Statement::externalGlobalLoad(destination, global.storageOrdinal)
                                 : Statement::globalLoad(destination, global.storageOrdinal));
  return true;
}

bool FunctionLowerer::lowerGlobalAddress(uint32_t destination,
                                         const mir::MirGlobalAddrRvalue& address) {
  auto found = module.sourceGlobal(address.global);
  if (found == zc::none) {
    note("global address has no source declaration");
    return false;
  }
  const auto& global = ZC_ASSERT_NONNULL(found);
  if (global.addresslessConstant) {
    note("addressless const has no observable address");
    return false;
  }
  if (global.storageOrdinal == 0) {
    note("zero-sized or non-static global has no addressable sentinel");
    return false;
  }
  const auto destinationCarrier = local(destination);
  if (destinationCarrier == zc::none ||
      ZC_ASSERT_NONNULL(destinationCarrier).kind() != ValueTypeKind::Pointer) {
    note("global address destination must be an opaque pointer");
    return false;
  }
  SemanticTypeId currentType = global.type;
  for (const auto& projection : address.projections) {
    if (projection.inputType() != currentType) {
      note("global address projection chain disagrees with the global type");
      return false;
    }
    currentType = projection.resultType();
  }
  ZC_IF_SOME(referenceData, module.typeData(address.resultType)) {
    if (!referenceData.is<type::semantic::ReferenceTypeData>() ||
        referenceData.get<type::semantic::ReferenceTypeData>().mutability !=
            type::semantic::Mutability::Const ||
        referenceData.get<type::semantic::ReferenceTypeData>().referent != currentType) {
      note("global address result must be a shared reference to the projected type");
      return false;
    }
  } else {
    note("global address result type is not in the semantic type store");
    return false;
  }
  const auto emitGlobalAddr = [&](uint32_t target) {
    statements.add(global.external ? Statement::externalGlobalAddr(target, global.storageOrdinal)
                                   : Statement::globalAddr(target, global.storageOrdinal));
  };
  if (address.projections.size() == 0) {
    emitGlobalAddr(destination);
    return true;
  }
  const auto pointer = ValueType::pointer(0);
  uint32_t base = temporary(pointer);
  emitGlobalAddr(base);
  uint32_t offset = 0;
  const auto flushOffset = [&]() -> bool {
    if (offset == 0) return true;
    const auto next = temporary(pointer);
    statements.add(Statement::offsetAddress(
        next, base, integerOperand(integerType(IntegerBitWidth::Bit32), offset), 1));
    base = next;
    offset = 0;
    return true;
  };
  for (const auto& projection : address.projections) {
    switch (projection.kind()) {
      case mir::MirProjectionKind::Field: {
        const auto aggregate = module.carrier(projection.inputType());
        if (aggregate == zc::none) {
          note("global field projection has no native carrier");
          return false;
        }
        const auto field = module.fieldIndex(projection.inputType(), projection.fieldValue().field);
        if (field == zc::none) {
          note("global field projection has no declared field");
          return false;
        }
        if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) break;
        if (ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate) {
          note("global field projection requires an aggregate carrier");
          return false;
        }
        const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(aggregate));
        if (ZC_ASSERT_NONNULL(field) >= fields.size() ||
            module.carrier(projection.resultType()) != fields[ZC_ASSERT_NONNULL(field)].type) {
          note("global field projection carrier mismatch");
          return false;
        }
        const auto fieldOffset =
            module.fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(field));
        if (offset > UINT32_MAX - fieldOffset) {
          note("global field projection offset overflow");
          return false;
        }
        offset += fieldOffset;
        break;
      }
      case mir::MirProjectionKind::Index: {
        const uint32_t indexOrdinal = projection.indexValue().index.ordinal();
        const auto indexCarrier = local(indexOrdinal);
        if (indexCarrier == zc::none ||
            ZC_ASSERT_NONNULL(indexCarrier).kind() != ValueTypeKind::Integer) {
          note("global index projection requires an integer index local");
          return false;
        }
        ZC_IF_SOME(data, module.typeData(projection.inputType())) {
          if (data.is<type::semantic::FixedArrayTypeData>()) {
            const auto& array = data.get<type::semantic::FixedArrayTypeData>();
            const auto element = module.carrier(array.element);
            if (array.length == 0 || array.length > UINT32_MAX || element == zc::none ||
                projection.resultType() != array.element ||
                module.carrier(projection.resultType()) != element) {
              note("global index projection is not a supported fixed-array element");
              return false;
            }
            flushOffset();
            const auto indexed = temporary(pointer);
            statements.add(Statement::offsetAddress(indexed, base, Operand::localUse(indexOrdinal),
                                                    module.layout(ZC_ASSERT_NONNULL(element)).bytes,
                                                    static_cast<uint32_t>(array.length)));
            base = indexed;
            break;
          }
        }
        note("global index projection requires a fixed-array global");
        return false;
      }
      default:
        note("global address projection kind is unsupported");
        return false;
    }
  }
  if (offset != 0) {
    statements.add(Statement::offsetAddress(
        destination, base, integerOperand(integerType(IntegerBitWidth::Bit32), offset), 1));
  } else {
    statements.add(Statement::assign(destination, Operand::localUse(base)));
  }
  return true;
}

bool FunctionLowerer::rvalue(uint32_t destination, const mir::MirRvalue& value) {
  switch (value.kind()) {
    case mir::MirRvalueKind::Use:
      ZC_IF_SOME(lowered, operand(value.useValue().operand)) {
        statements.add(Statement::assign(destination, zc::mv(lowered)));
        return true;
      }
      return false;
    case mir::MirRvalueKind::PointerCast: {
      // References and raw pointers share the target's opaque pointer carrier.
      // Verify both endpoints are pointer carriers and that the recorded cast
      // classification is exactly what the checker's closed cast matrix
      // derives, so a stale or foreign cast cannot lower to a plain assign.
      const auto& cast = value.pointerCastValue();
      const auto sourceCarrier = module.carrier(cast.sourceType);
      const auto targetCarrier = module.carrier(cast.targetType);
      if (sourceCarrier == zc::none || targetCarrier == zc::none ||
          ZC_ASSERT_NONNULL(sourceCarrier).kind() != ValueTypeKind::Pointer ||
          ZC_ASSERT_NONNULL(targetCarrier).kind() != ValueTypeKind::Pointer) {
        return false;
      }
      const auto expectedKind =
          checker::checked::pointerCastKind(module.types, cast.sourceType, cast.targetType);
      if (expectedKind == zc::none || ZC_ASSERT_NONNULL(expectedKind) != cast.kind) {
        note("pointer cast classification does not match the verified cast matrix");
        return false;
      }
      ZC_IF_SOME(lowered, operand(cast.source)) {
        statements.add(Statement::assign(destination, zc::mv(lowered)));
        return true;
      }
      return false;
    }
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
      return erase(destination, erasure.source, erasure.sourceType, erasure.targetType,
                   erasure.coercionSite);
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
    case mir::MirRvalueKind::GlobalLoad:
      return lowerGlobalLoad(destination, value.globalLoadValue());
    case mir::MirRvalueKind::GlobalAddr:
      return lowerGlobalAddress(destination, value.globalAddrValue());
  }
  ZC_UNREACHABLE;
}

bool FunctionLowerer::assignment(const mir::MirAssignmentStatement& assignment) {
  if (assignment.destination.projections().size() == 0) {
    return rvalue(assignment.destination.local().ordinal(), assignment.value);
  }
  if (assignment.value.kind() == mir::MirRvalueKind::Use) {
    ZC_IF_SOME(value, operand(assignment.value.useValue().operand)) {
      return write(assignment.destination, zc::mv(value));
    }
    return false;
  }
  if (module.carrier(assignment.destination.resultType()) != zc::none) {
    const uint32_t slot = temporaryForSemantic(assignment.destination.resultType());
    if (slot == 0) return false;
    return rvalueStaged(slot, assignment.value) &&
           write(assignment.destination, Operand::localUse(slot));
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
  // A null-pointer constant is neither an integer nor an aggregate: materialize
  // it in a pointer slot and return that local instead of reaching the integer
  // constant accessor, which would assert.
  if (!returned.isConstant() || returned.isAggregateConstant() ||
      returned.isNullPointerConstant()) {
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
    const uint32_t existential = temporaryForSemantic(parameter.type);
    if (existential == 0) { return zc::none; }
    if (!erase(existential, argument, actual, parameter.type,
               checker::checked::CoercionSite::Argument)) {
      return zc::none;
    }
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
  // Unwrap every reference layer (for example `&&dyn I`): each layer loads the
  // inner pointer from the current address. A visited set rejects a cyclic
  // reference chain rather than looping or emitting an unbounded load chain.
  zc::HashSet<SemanticTypeId> unwrapped;
  while (ZC_ASSERT_NONNULL(receiverType).is<ReferenceTypeData>()) {
    const auto referent = ZC_ASSERT_NONNULL(receiverType).get<ReferenceTypeData>().referent;
    if (unwrapped.contains(referent)) { return zc::none; }
    unwrapped.insert(referent);
    receiverType = module.typeData(referent);
    const auto carrier = module.carrier(referent);
    if (receiverType == zc::none || carrier == zc::none) { return zc::none; }
    const auto loaded = temporary(ZC_ASSERT_NONNULL(carrier));
    statements.add(Statement::loadField(loaded, base, 0));
    base = loaded;
  }
  if (!ZC_ASSERT_NONNULL(receiverType).is<ExistentialTypeData>()) {
    note("dynamic dispatch requires an existential value or a reference to one");
    return zc::none;
  }
  zc::ArrayPtr<const checker::signature::ParameterSignature> parameterTypes;
  ZC_IF_SOME(declaration, module.signature(value.method)) {
    ZC_IF_SOME(contract,
               declaration.payload.variant().tryGet<checker::signature::CallableSignature>()) {
      if (contract.raises != zc::none) {
        note("raising dynamic dispatch has no native ABI");
        return zc::none;
      }
      if (contract.parameters.size() == value.arguments.size()) {
        parameterTypes = contract.parameters.asPtr();
      }
    }
  }
  const auto& existential = ZC_ASSERT_NONNULL(receiverType).get<ExistentialTypeData>();
  const auto field = module.methodSlot(existential, value.interface, value.method);
  const auto interfaceId = module.interfaceInstance(existential);
  if (field == zc::none || interfaceId == zc::none || value.unwindTarget != zc::none) {
    note("dynamic dispatch requires a verified vtable slot and a normal continuation");
    return zc::none;
  }
  const auto data = temporary(ValueType::pointer(0));
  const auto table = temporary(ValueType::pointer(0));
  const auto function = temporary(ValueType::pointer(0));
  statements.add(Statement::extractField(data, base, 0));
  statements.add(Statement::extractField(table, base, 1));
  statements.add(Statement::vtableSlotLoad(function, table, ZC_ASSERT_NONNULL(interfaceId).clone(),
                                           VtableSlotRole::Method, ZC_ASSERT_NONNULL(field)));
  zc::Vector<Operand> operands;
  operands.add(Operand::localUse(data));
  for (size_t index = 0; index < value.arguments.size(); ++index) {
    const SemanticTypeId parameterType =
        index < parameterTypes.size() ? parameterTypes[index].type : SemanticTypeId{};
    auto lowered = dynamicArgument(value.arguments[index], parameterType);
    if (lowered == zc::none) { return zc::none; }
    operands.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
  }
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
    // Only safe references carry parameter attributes; raw pointers and every
    // other carrier keep the empty default.
    const auto attributes =
        parameter ? module.referenceAttributes(sourceLocal.type) : PointerAttributes{};
    AbiSlotProvenance provenance;
    ZC_IF_SOME(interfaceId, module.interfaceInstance(sourceLocal.type)) {
      (void)module.interfaceLayout(interfaceId);
      provenance = AbiSlotProvenance(AbiProvenance::ownedDyn(interfaceId.clone()),
                                     parameter ? zc::Maybe<InterfaceInstanceId>(interfaceId.clone())
                                               : zc::Maybe<InterfaceInstanceId>(zc::none));
    }
    if (provenance.provenance.kind() == AbiProvenanceKind::Opaque) {
      ZC_IF_SOME(data, module.typeData(sourceLocal.type)) {
        if (data.is<type::semantic::ReferenceTypeData>()) {
          const auto& reference = data.get<type::semantic::ReferenceTypeData>();
          ZC_IF_SOME(interfaceId, module.interfaceInstance(reference.referent)) {
            (void)module.interfaceLayout(interfaceId);
            provenance =
                AbiSlotProvenance(AbiProvenance::refToDyn(
                                      interfaceId.clone(),
                                      reference.mutability == type::semantic::Mutability::Mutable),
                                  parameter ? zc::Maybe<InterfaceInstanceId>(interfaceId.clone())
                                            : zc::Maybe<InterfaceInstanceId>(zc::none));
          }
        }
      }
    }
    (parameter ? parameters : locals)
        .add(Local(sourceLocal.id.ordinal(), slot, attributes, sourceLocal.type,
                   zc::mv(provenance)));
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
  const auto returnAttributes = module.referenceAttributes(resultType);
  AbiSlotProvenance returnProvenance;
  ZC_IF_SOME(interfaceId, module.interfaceInstance(resultType)) {
    (void)module.interfaceLayout(interfaceId);
    returnProvenance =
        AbiSlotProvenance(AbiProvenance::ownedDyn(interfaceId.clone()), interfaceId.clone());
  }
  if (returnProvenance.provenance.kind() == AbiProvenanceKind::Opaque) {
    ZC_IF_SOME(data, module.typeData(resultType)) {
      if (data.is<type::semantic::ReferenceTypeData>()) {
        const auto& reference = data.get<type::semantic::ReferenceTypeData>();
        ZC_IF_SOME(interfaceId, module.interfaceInstance(reference.referent)) {
          (void)module.interfaceLayout(interfaceId);
          returnProvenance = AbiSlotProvenance(
              AbiProvenance::refToDyn(interfaceId.clone(),
                                      reference.mutability == type::semantic::Mutability::Mutable),
              interfaceId.clone());
        }
      }
    }
  }
  auto function =
      Function(source.owner, zc::mv(symbol), returnCarrier, zc::mv(parameters), zc::mv(locals),
               zc::mv(blocks), returnAttributes, zc::mv(frameSentinels), zc::mv(returnProvenance));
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
