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

InterfaceInstanceId::InterfaceInstanceId(identity::DefId interfaceDefId,
                                         zc::Array<identity::SemanticTypeId>&& arguments) noexcept
    : interfaceDefIdValue(interfaceDefId), argumentsValue(zc::mv(arguments)) {}

InterfaceInstanceId InterfaceInstanceId::clone() const {
  return InterfaceInstanceId(interfaceDefIdValue,
                             zc::heapArray<identity::SemanticTypeId>(argumentsValue.asPtr()));
}

uint32_t InterfaceInstanceId::hashCode() const noexcept {
  return zc::hashCode(interfaceDefIdValue, argumentsValue.asPtr());
}

bool InterfaceInstanceId::operator<(const InterfaceInstanceId& other) const noexcept {
  if (interfaceDefIdValue != other.interfaceDefIdValue) {
    return interfaceDefIdValue < other.interfaceDefIdValue;
  }
  const auto left = argumentsValue.asPtr();
  const auto right = other.argumentsValue.asPtr();
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

bool InterfaceInstanceId::operator==(const InterfaceInstanceId& other) const noexcept {
  if (interfaceDefIdValue != other.interfaceDefIdValue) return false;
  return argumentsValue.asPtr() == other.argumentsValue.asPtr();
}

InterfaceVtableLayout::InterfaceVtableLayout(InterfaceInstanceId&& instance, uint32_t methods,
                                             uint32_t ancestors,
                                             zc::Vector<InterfaceInstanceId>&& strictAncestors,
                                             uint32_t total) noexcept
    : interfaceId(zc::mv(instance)),
      methodSlotCount(methods),
      ancestorSlotCount(ancestors),
      ancestorInterfaces(zc::mv(strictAncestors)),
      totalSlotCount(total) {}

InterfaceVtableLayout InterfaceVtableLayout::clone() const {
  zc::Vector<InterfaceInstanceId> clones;
  for (const auto& ancestor : ancestorInterfaces) { clones.add(ancestor.clone()); }
  return InterfaceVtableLayout(interfaceId.clone(), methodSlotCount, ancestorSlotCount,
                               zc::mv(clones), totalSlotCount);
}

MarkerDecisionBinding MarkerDecisionBinding::clone() const {
  return MarkerDecisionBinding(marker, state, zc::heapArray<uint8_t>(digest.asPtr()),
                               zc::heapArray<uint8_t>(markerKey.asPtr()));
}

bool MarkerDecisionBinding::operator==(const MarkerDecisionBinding& other) const noexcept {
  return marker == other.marker && state == other.state && digest.asPtr() == other.digest.asPtr() &&
         markerKey.asPtr() == other.markerKey.asPtr();
}

MarkerBitmapProof MarkerBitmapProof::clone() const {
  MarkerBitmapProof result;
  result.concreteType = concreteType;
  result.requester = requester;
  result.concreteTypeDigest = zc::heapArray<uint8_t>(concreteTypeDigest.asPtr());
  result.signatureFactsRevision = zc::heapArray<uint8_t>(signatureFactsRevision.asPtr());
  result.markerPolicyRevision = zc::heapArray<uint8_t>(markerPolicyRevision.asPtr());
  result.coherenceRevision = zc::heapArray<uint8_t>(coherenceRevision.asPtr());
  result.checkedFactsRevision = zc::heapArray<uint8_t>(checkedFactsRevision.asPtr());
  result.targetLayoutIdentity = zc::heapArray<uint8_t>(targetLayoutIdentity.asPtr());
  result.concreteSizeBytes = concreteSizeBytes;
  result.concreteAlignment = concreteAlignment;
  result.markerBitmap = markerBitmap;
  for (const auto& decision : decisions) { result.decisions.add(decision.clone()); }
  return result;
}

bool MarkerBitmapProof::sameSnapshot(const MarkerBitmapProof& other) const noexcept {
  return requester == other.requester &&
         signatureFactsRevision.asPtr() == other.signatureFactsRevision.asPtr() &&
         markerPolicyRevision.asPtr() == other.markerPolicyRevision.asPtr() &&
         coherenceRevision.asPtr() == other.coherenceRevision.asPtr() &&
         checkedFactsRevision.asPtr() == other.checkedFactsRevision.asPtr() &&
         targetLayoutIdentity.asPtr() == other.targetLayoutIdentity.asPtr();
}

ModuleAbiMetadata ModuleAbiMetadata::clone() const {
  ModuleAbiMetadata result;
  result.requester = requester;
  result.signatureFactsRevision = zc::heapArray<uint8_t>(signatureFactsRevision.asPtr());
  result.markerPolicyRevision = zc::heapArray<uint8_t>(markerPolicyRevision.asPtr());
  result.coherenceRevision = zc::heapArray<uint8_t>(coherenceRevision.asPtr());
  result.checkedFactsRevision = zc::heapArray<uint8_t>(checkedFactsRevision.asPtr());
  result.targetLayoutIdentity = zc::heapArray<uint8_t>(targetLayoutIdentity.asPtr());
  return result;
}

zc::Array<uint8_t> encodeMarkerSnapshot(const MarkerBitmapProof& proof) {
  zc::Vector<uint8_t> bytes;
  const auto appendBytes = [&](zc::ArrayPtr<const uint8_t> value) {
    for (const auto byte : value) { bytes.add(byte); }
  };
  const auto appendUint32 = [&](uint32_t value) {
    for (uint32_t shift = 0; shift < 32; shift += 8) {
      bytes.add(static_cast<uint8_t>((value >> shift) & 0xffu));
    }
  };
  const auto appendUint64 = [&](uint64_t value) {
    for (uint32_t shift = 0; shift < 64; shift += 8) {
      bytes.add(static_cast<uint8_t>((value >> shift) & 0xffu));
    }
  };
  appendUint32(proof.concreteType.hashCode());
  appendUint32(proof.requester.hashCode());
  appendBytes(proof.concreteTypeDigest.asPtr());
  bytes.add(0xff);
  appendBytes(proof.signatureFactsRevision.asPtr());
  bytes.add(0xff);
  appendBytes(proof.markerPolicyRevision.asPtr());
  bytes.add(0xff);
  appendBytes(proof.coherenceRevision.asPtr());
  bytes.add(0xff);
  appendBytes(proof.checkedFactsRevision.asPtr());
  bytes.add(0xff);
  appendBytes(proof.targetLayoutIdentity.asPtr());
  bytes.add(0xff);
  appendUint32(proof.concreteSizeBytes);
  appendUint32(proof.concreteAlignment);
  appendUint64(proof.markerBitmap);
  for (const auto& decision : proof.decisions) {
    appendUint32(decision.marker.hashCode());
    bytes.add(static_cast<uint8_t>(decision.state));
    appendBytes(decision.markerKey.asPtr());
    bytes.add(0xff);
    appendBytes(decision.digest.asPtr());
    bytes.add(0xff);
  }
  return zc::heapArray<uint8_t>(bytes.asPtr());
}

DropRecipeBinding DropRecipeBinding::clone() const {
  DropRecipeBinding result;
  result.concreteSourceTypeId = concreteSourceTypeId;
  result.principalInterfaceId = principalInterfaceId.clone();
  result.vtableOrdinal = vtableOrdinal;
  if (declaredDeinitTarget != zc::none) {
    result.declaredDeinitTarget = ZC_ASSERT_NONNULL(declaredDeinitTarget);
  }
  result.structuralComponentPlan = zc::heapArray<uint8_t>(structuralComponentPlan.asPtr());
  result.markerSnapshot = zc::heapArray<uint8_t>(markerSnapshot.asPtr());
  return result;
}

AbiProvenance AbiProvenance::opaque() noexcept { return AbiProvenance(); }

AbiProvenance AbiProvenance::ownedDyn(InterfaceInstanceId&& instance) noexcept {
  AbiProvenance result;
  result.kindValue = AbiProvenanceKind::OwnedDyn;
  result.interfaceIdValue = zc::mv(instance);
  return result;
}

AbiProvenance AbiProvenance::refToDyn(InterfaceInstanceId&& instance,
                                      bool mutableReference) noexcept {
  AbiProvenance result;
  result.kindValue = AbiProvenanceKind::RefToDyn;
  result.interfaceIdValue = zc::mv(instance);
  result.mutableReferenceValue = mutableReference;
  return result;
}

AbiProvenance AbiProvenance::vtablePointer(InterfaceInstanceId&& instance) noexcept {
  AbiProvenance result;
  result.kindValue = AbiProvenanceKind::VtablePointer;
  result.interfaceIdValue = zc::mv(instance);
  return result;
}

AbiProvenance AbiProvenance::clone() const {
  AbiProvenance result;
  result.kindValue = kindValue;
  result.interfaceIdValue = interfaceIdValue.clone();
  result.mutableReferenceValue = mutableReferenceValue;
  return result;
}

bool AbiProvenance::operator==(const AbiProvenance& other) const noexcept {
  return kindValue == other.kindValue && interfaceIdValue == other.interfaceIdValue &&
         mutableReferenceValue == other.mutableReferenceValue;
}

AbiSlotProvenance AbiSlotProvenance::clone() const {
  zc::Maybe<InterfaceInstanceId> pair = zc::none;
  ZC_IF_SOME(value, pairOrigin) { pair = value.clone(); }
  return AbiSlotProvenance(provenance.clone(), zc::mv(pair));
}

Vtable::Vtable(uint32_t ordinal, InterfaceInstanceId interfaceInstance, identity::ImplId impl,
               zc::Vector<uint32_t>&& functionIndices, zc::Vector<uint32_t>&& superVtableOrdinals,
               uint64_t concreteSizeBytes, uint64_t concreteAlignment,
               MarkerBitmapProof&& markerProof, uint32_t dropThunkFunction) noexcept
    : ordinalValue(ordinal),
      interfaceInstanceValue(zc::mv(interfaceInstance)),
      implValue(impl),
      functionIndicesValue(zc::mv(functionIndices)),
      superVtableOrdinalsValue(zc::mv(superVtableOrdinals)),
      concreteSizeBytesValue(concreteSizeBytes),
      concreteAlignmentValue(concreteAlignment),
      markerBitmapProofValue(zc::mv(markerProof)),
      dropThunkFunctionValue(dropThunkFunction) {}

Vtable Vtable::withDropThunkFunction(uint32_t thunk) && noexcept {
  return Vtable(ordinalValue, zc::mv(interfaceInstanceValue), implValue,
                zc::mv(functionIndicesValue), zc::mv(superVtableOrdinalsValue),
                concreteSizeBytesValue, concreteAlignmentValue, zc::mv(markerBitmapProofValue),
                thunk);
}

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
                                    InterfaceInstanceId interfaceId, VtableSlotRole role,
                                    uint32_t slotIndex) noexcept {
  // VtableSlotLoad reads the vtable pointer from leftValue (a local use);
  // rightValue is a never-read placeholder.
  Statement statement(StatementKind::VtableSlotLoad, destinationOrdinal, ComparisonOp::Eq,
                      Operand::localUse(vtablePointerOrdinal), Operand::localUse(0), slotIndex);
  statement.vtableLoadValue = VtableSlotLoadData(zc::mv(interfaceId), role, slotIndex);
  return statement;
}

Statement Statement::frameSentinelAddr(uint32_t destinationOrdinal,
                                       uint32_t storageOrdinal) noexcept {
  // FrameSentinelAddr reads only the destination and storage ordinal;
  // leftValue and rightValue are never-read placeholders.
  return Statement(StatementKind::FrameSentinelAddr, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), storageOrdinal);
}

Statement Statement::globalAddr(uint32_t destinationOrdinal, uint32_t globalOrdinal) noexcept {
  // GlobalAddr reads only the destination and global ordinal; leftValue and
  // rightValue are never-read placeholders.
  return Statement(StatementKind::GlobalAddr, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), globalOrdinal);
}

Statement Statement::globalLoad(uint32_t destinationOrdinal, uint32_t globalOrdinal) noexcept {
  // GlobalLoad reads only the destination and global ordinal; leftValue and
  // rightValue are never-read placeholders.
  return Statement(StatementKind::GlobalLoad, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), globalOrdinal);
}

Statement Statement::globalStore(uint32_t globalOrdinal, Operand value) noexcept {
  return Statement(StatementKind::GlobalStore, 0, ComparisonOp::Eq, zc::mv(value),
                   Operand::localUse(0), globalOrdinal);
}

Statement Statement::externalGlobalAddr(uint32_t destinationOrdinal,
                                        uint32_t externalGlobalOrdinal) noexcept {
  return Statement(StatementKind::ExternalGlobalAddr, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), externalGlobalOrdinal);
}

Statement Statement::externalGlobalLoad(uint32_t destinationOrdinal,
                                        uint32_t externalGlobalOrdinal) noexcept {
  return Statement(StatementKind::ExternalGlobalLoad, destinationOrdinal, ComparisonOp::Eq,
                   Operand::localUse(0), Operand::localUse(0), externalGlobalOrdinal);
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
