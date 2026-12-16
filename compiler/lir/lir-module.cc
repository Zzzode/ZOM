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

#include "compiler/lir/lir-module.h"

namespace zomlang::compiler::lir {

Vtable::Vtable(uint32_t ordinal, identity::DefId interface, identity::ImplId impl,
               zc::Vector<uint32_t>&& functionIndices,
               zc::Vector<uint32_t>&& superVtableOrdinals) noexcept
    : ordinalValue(ordinal),
      interfaceValue(interface),
      implValue(impl),
      functionIndicesValue(zc::mv(functionIndices)),
      superVtableOrdinalsValue(zc::mv(superVtableOrdinals)) {}

zc::Maybe<IntegerConstant> IntegerConstant::from(ValueType carrier, uint64_t bits) noexcept {
  if (carrier.kind() != ValueTypeKind::Integer) { return zc::none; }
  return IntegerConstant(carrier, bits);
}

zc::Maybe<FloatConstant> FloatConstant::from(ValueType carrier, uint64_t bits) noexcept {
  if (carrier.kind() != ValueTypeKind::Float) { return zc::none; }
  return FloatConstant(carrier, bits);
}

zc::Maybe<NullPointerConstant> NullPointerConstant::from(ValueType carrier) noexcept {
  if (carrier.kind() != ValueTypeKind::Pointer || carrier.pointerAddressSpace() != 0) {
    return zc::none;
  }
  return NullPointerConstant(carrier);
}

zc::Maybe<StringConstant> StringConstant::from(ValueType carrier,
                                               zc::Vector<uint8_t>&& bytes) noexcept {
  if (carrier.kind() != ValueTypeKind::Pointer || carrier.pointerAddressSpace() != 0) {
    return zc::none;
  }
  return StringConstant(carrier, zc::mv(bytes));
}

zc::Maybe<AggregateConstant> AggregateConstant::from(const AggregateTypeTable& types,
                                                     ValueType carrier,
                                                     zc::Vector<Operand>&& fields) noexcept {
  if (carrier.kind() != ValueTypeKind::Aggregate || !types.contains(carrier)) { return zc::none; }
  const auto fieldTypes = types.fields(carrier);
  if (fields.size() != fieldTypes.size()) { return zc::none; }
  for (size_t i = 0; i < fields.size(); ++i) {
    if (!fields[i].isConstant()) { return zc::none; }
    if (fields[i].constantCarrier() != fieldTypes[i].type) { return zc::none; }
  }
  return AggregateConstant(zc::mv(carrier), zc::mv(fields));
}

AggregateConstant::AggregateConstant(ValueType carrier, zc::Vector<Operand>&& fields) noexcept
    : carrierValue(zc::mv(carrier)), fieldsValue(zc::mv(fields)) {}

AggregateConstant::AggregateConstant(AggregateConstant&&) noexcept = default;
AggregateConstant& AggregateConstant::operator=(AggregateConstant&&) noexcept = default;
AggregateConstant::~AggregateConstant() = default;

Operand Operand::constant(IntegerConstant value) noexcept { return Operand(value); }
Operand Operand::constant(FloatConstant value) noexcept { return Operand(zc::mv(value)); }
Operand Operand::constant(AggregateConstant value) noexcept { return Operand(zc::mv(value)); }
Operand Operand::constant(NullPointerConstant value) noexcept { return Operand(value); }
Operand Operand::constant(StringConstant value) noexcept { return Operand(zc::mv(value)); }
Operand Operand::localUse(uint32_t localOrdinal) noexcept { return Operand(localOrdinal); }

Operand Operand::clone() const noexcept {
  if (!isConstantValue) { return Operand::localUse(localSlot); }
  if (constantSlot.is<FloatConstant>()) {
    return Operand::constant(constantSlot.get<FloatConstant>());
  }
  if (constantSlot.is<AggregateConstant>()) {
    const auto& aggregate = constantSlot.get<AggregateConstant>();
    zc::Vector<Operand> clonedFields;
    for (const auto& field : aggregate.fields()) { clonedFields.add(field.clone()); }
    return Operand::constant(AggregateConstant(aggregate.carrier(), zc::mv(clonedFields)));
  }
  if (constantSlot.is<NullPointerConstant>()) {
    return Operand::constant(constantSlot.get<NullPointerConstant>());
  }
  if (constantSlot.is<StringConstant>()) {
    const auto& string = constantSlot.get<StringConstant>();
    zc::Vector<uint8_t> bytes(string.bytes().size());
    for (const auto byte : string.bytes()) { bytes.add(byte); }
    return Operand::constant(
        ZC_ASSERT_NONNULL(StringConstant::from(string.carrier(), zc::mv(bytes))));
  }
  return Operand::constant(constantSlot.get<IntegerConstant>());
}

// A never-read placeholder constant for a localUse operand, which carries no
// integer constant. The i1 carrier always exists, so `from` cannot fail.
IntegerConstant Operand::fallbackConstant() noexcept {
  auto carrier = ValueType::integer(IntegerBitWidth::Bit1);
  auto value = IntegerConstant::from(ZC_ASSERT_NONNULL(carrier), 0);
  return ZC_ASSERT_NONNULL(value);
}

Statement Statement::assign(uint32_t destinationOrdinal, Operand value) noexcept {
  // Assign reads only leftValue; rightValue is a never-read placeholder.
  return Statement(StatementKind::Assign, destinationOrdinal, ComparisonOp::Eq, zc::mv(value),
                   Operand::localUse(0));
}

Statement Statement::compare(uint32_t destinationOrdinal, ComparisonOp op, Operand left,
                             Operand right) noexcept {
  return Statement(StatementKind::Compare, destinationOrdinal, op, zc::mv(left), zc::mv(right));
}

Statement Statement::arithmetic(uint32_t destinationOrdinal, ArithmeticOp op, Operand left,
                                Operand right) noexcept {
  return Statement(StatementKind::Arithmetic, destinationOrdinal, op, zc::mv(left), zc::mv(right));
}

Statement Statement::takeAddress(uint32_t destinationOrdinal, uint32_t sourceOrdinal) noexcept {
  // TakeAddress reads only leftValue; rightValue is a never-read placeholder.
  return Statement(StatementKind::TakeAddress, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(sourceOrdinal), Operand::localUse(0));
}

Statement Statement::loadField(uint32_t destinationOrdinal, uint32_t basePointerOrdinal,
                               uint32_t fieldOffsetBytes) noexcept {
  // LoadField reads only leftValue; rightValue is a never-read placeholder.
  return Statement(StatementKind::LoadField, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(basePointerOrdinal), Operand::localUse(0), fieldOffsetBytes);
}

Statement Statement::storeField(uint32_t basePointerOrdinal, Operand value,
                                uint32_t fieldOffsetBytes) noexcept {
  return Statement(StatementKind::StoreField, /*destinationOrdinal=*/0, ComparisonOp::Eq,
                   Operand::localUse(basePointerOrdinal), zc::mv(value), fieldOffsetBytes);
}

Statement Statement::extractField(uint32_t destinationOrdinal, uint32_t sourceOrdinal,
                                  uint32_t fieldIndex) noexcept {
  // ExtractField reads only leftValue; rightValue is a never-read placeholder.
  return Statement(StatementKind::ExtractField, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(sourceOrdinal), Operand::localUse(0), fieldIndex);
}

Statement Statement::insertField(uint32_t destinationOrdinal, uint32_t aggregateOrdinal,
                                 uint32_t fieldIndex, Operand value) noexcept {
  return Statement(StatementKind::InsertField, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(aggregateOrdinal), zc::mv(value), fieldIndex);
}

Statement Statement::vtableAddr(uint32_t destinationOrdinal, uint32_t vtableOrdinal) noexcept {
  // VtableAddr reads only the destination and vtable ordinal; leftValue and
  // rightValue are never-read placeholders.
  return Statement(StatementKind::VtableAddr, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), vtableOrdinal);
}

Statement Statement::vtableSlotLoad(uint32_t destinationOrdinal, uint32_t vtablePointerOrdinal,
                                    uint32_t slotIndex) noexcept {
  // VtableSlotLoad reads the vtable pointer from leftValue (a local use);
  // rightValue is a never-read placeholder.
  return Statement(StatementKind::VtableSlotLoad, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(vtablePointerOrdinal), Operand::localUse(0), slotIndex);
}

Statement Statement::globalAddr(uint32_t destinationOrdinal, uint32_t globalOrdinal) noexcept {
  // GlobalAddr reads only the destination and global ordinal; leftValue and
  // rightValue are never-read placeholders.
  return Statement(StatementKind::GlobalAddr, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), globalOrdinal);
}

Statement Statement::functionSymbolAddr(uint32_t destinationOrdinal,
                                        uint32_t functionOrdinal) noexcept {
  // FunctionSymbolAddr reads only the destination and function ordinal;
  // leftValue and rightValue are never-read placeholders.
  return Statement(StatementKind::FunctionSymbolAddr, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), functionOrdinal);
}

Statement Statement::zeroInitialize(uint32_t destinationOrdinal) noexcept {
  return Statement(StatementKind::ZeroInitialize, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0));
}

Statement Statement::offsetAddress(uint32_t destinationOrdinal, uint32_t basePointerOrdinal,
                                   Operand index, uint32_t strideBytes,
                                   uint32_t upperBound) noexcept {
  Statement statement(StatementKind::OffsetAddress, destinationOrdinal, ComparisonOp::Eq,
                      Operand::localUse(basePointerOrdinal), zc::mv(index), strideBytes);
  statement.upperBoundValue = upperBound;
  return statement;
}

Statement Statement::boundsCheck(Operand index, Operand upperBound, bool inclusive) noexcept {
  return Statement(StatementKind::BoundsCheck, /*destinationOrdinal=*/0,
                   inclusive ? ComparisonOp::ULe : ComparisonOp::ULt, zc::mv(index),
                   zc::mv(upperBound));
}

Terminator Terminator::switchInt(uint32_t discriminantOrdinal, LirBlockId defaultTarget,
                                 zc::Vector<SwitchArm>&& arms) noexcept {
  return Terminator(SwitchInt{discriminantOrdinal, defaultTarget, arms.releaseAsArray()});
}

TerminatorKind Terminator::kind() const noexcept {
  ZC_SWITCH_ONEOF(payload) {
    ZC_CASE_ONEOF(value, IntegerConstant) { return TerminatorKind::ReturnInteger; }
    ZC_CASE_ONEOF(value, Goto) { return TerminatorKind::Goto; }
    ZC_CASE_ONEOF(value, CondBranch) { return TerminatorKind::CondBranch; }
    ZC_CASE_ONEOF(value, ReturnLocal) { return TerminatorKind::ReturnLocal; }
    ZC_CASE_ONEOF(value, Call) { return TerminatorKind::Call; }
    ZC_CASE_ONEOF(value, ReturnAggregate) { return TerminatorKind::ReturnAggregate; }
    ZC_CASE_ONEOF(value, ReturnVoid) { return TerminatorKind::ReturnVoid; }
    ZC_CASE_ONEOF(value, StringConstant) { return TerminatorKind::ReturnString; }
    ZC_CASE_ONEOF(value, Unreachable) { return TerminatorKind::Unreachable; }
    ZC_CASE_ONEOF(value, IndirectCall) { return TerminatorKind::IndirectCall; }
    ZC_CASE_ONEOF(value, FloatConstant) { return TerminatorKind::ReturnFloat; }
    ZC_CASE_ONEOF(value, ExternCall) { return TerminatorKind::ExternCall; }
    ZC_CASE_ONEOF(value, SwitchInt) { return TerminatorKind::SwitchInt; }
  }
  ZC_UNREACHABLE
}

const Terminator::CallSite& Terminator::callSite() const noexcept {
  ZC_IF_SOME(call, payload.tryGet<Call>()) { return call.site; }
  ZC_IF_SOME(call, payload.tryGet<IndirectCall>()) { return call.site; }
  return payload.get<ExternCall>().site;
}

Terminator Terminator::returnInteger(IntegerConstant value) noexcept { return Terminator(value); }

Terminator Terminator::returnFloat(FloatConstant value) noexcept {
  return Terminator(zc::mv(value));
}

Terminator Terminator::gotoBlock(LirBlockId target) noexcept { return Terminator(Goto{target}); }

Terminator Terminator::condBranch(uint32_t conditionOrdinal, LirBlockId trueTarget,
                                  LirBlockId falseTarget) noexcept {
  return Terminator(CondBranch{conditionOrdinal, trueTarget, falseTarget});
}

Terminator Terminator::returnLocal(uint32_t localOrdinal) noexcept {
  return Terminator(ReturnLocal{localOrdinal});
}

zc::Maybe<Terminator> Terminator::callFunction(uint32_t calleeIndex, uint32_t destinationOrdinal,
                                               zc::Vector<Operand>&& arguments,
                                               LirBlockId normalTarget) noexcept {
  if (arguments.size() > UINT32_MAX) { return zc::none; }
  return Terminator(Call{CallSite{destinationOrdinal, normalTarget, arguments.releaseAsArray()},
                         calleeIndex, true});
}

zc::Maybe<Terminator> Terminator::returnAggregate(zc::Vector<IntegerConstant>&& slots) noexcept {
  // A multi-slot direct return must carry at least one slot and stay within the
  // bundle cap; an empty or over-cap bundle is not a representable return.
  if (slots.size() == 0 || slots.size() > kMaxAggregateReturnSlots) { return zc::none; }
  return Terminator(ReturnAggregate{slots.releaseAsArray()});
}

zc::Maybe<Terminator> Terminator::callVoidFunction(uint32_t calleeIndex,
                                                   zc::Vector<Operand>&& arguments,
                                                   LirBlockId normalTarget) noexcept {
  if (arguments.size() > UINT32_MAX) { return zc::none; }
  return Terminator(
      Call{CallSite{0, normalTarget, arguments.releaseAsArray()}, calleeIndex, false});
}

Terminator Terminator::returnVoid() noexcept { return Terminator(ReturnVoid{}); }

Terminator Terminator::unreachable() noexcept { return Terminator(Unreachable{}); }

zc::Maybe<Terminator> Terminator::indirectCall(uint32_t functionPointerOrdinal,
                                               uint32_t destinationOrdinal,
                                               zc::Vector<Operand>&& arguments,
                                               ValueType returnCarrier,
                                               zc::Vector<ValueType>&& parameterCarriers,
                                               LirBlockId normalTarget) noexcept {
  if (arguments.size() > UINT32_MAX) { return zc::none; }
  return Terminator(IndirectCall{
      CallSite{destinationOrdinal, normalTarget, arguments.releaseAsArray()},
      CallSignature{returnCarrier, parameterCarriers.releaseAsArray()}, functionPointerOrdinal});
}

zc::Maybe<Terminator> Terminator::externCall(
    uint32_t symbolOrdinal, uint32_t destinationOrdinal, zc::Vector<Operand>&& arguments,
    LirBlockId normalTarget, zc::Vector<NarrowInteger>&& variadicIntegers) noexcept {
  if (arguments.size() > kMaxExternCallArguments) { return zc::none; }
  return Terminator(
      ExternCall{CallSite{destinationOrdinal, normalTarget, arguments.releaseAsArray()},
                 symbolOrdinal, variadicIntegers.releaseAsArray()});
}

Terminator Terminator::returnString(StringConstant&& value) noexcept {
  return Terminator(zc::mv(value));
}

}  // namespace zomlang::compiler::lir
