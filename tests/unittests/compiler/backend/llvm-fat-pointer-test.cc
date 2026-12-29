// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdlib>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

#if defined(ZOM_ABI_FIXTURE_CC)
#include "zc/core/filesystem.h"
#include "zc/core/subprocess.h"
#endif

namespace zomlang::compiler::backend::llvm {
namespace {

template <typename Name>
Name targetName(zc::StringPtr text) {
  auto name = Name::fromCanonical(text);
  return zc::mv(ZC_REQUIRE_NONNULL(name));
}

struct TestTarget final {
  zc::StringPtr architecture;
  zc::StringPtr vendor;
  zc::StringPtr os;
  zc::StringPtr environment;
  zc::StringPtr triple;
  zc::StringPtr layout;
  zc::StringPtr cpu;
  target::ObjectFormat format;
};

constexpr TestTarget x86Elf{
    "x86_64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "x86_64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::Elf};

constexpr TestTarget x86Mach{
    "x86_64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "x86_64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::MachO};

constexpr TestTarget armElf{
    "aarch64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "aarch64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "generic"_zc,
    target::ObjectFormat::Elf};

constexpr TestTarget armMach{
    "aarch64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "aarch64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "apple-m1"_zc,
    target::ObjectFormat::MachO};

target::VerifiedTargetSelection verifiedTarget(const TestTarget& target) {
  using identity::TargetComponentName;
  auto semanticFeatures = identity::SortedTargetFeatureSet::from({});
  auto projection = identity::CanonicalTargetSpecificationKey::from(
      targetName<TargetComponentName>(target.architecture),
      targetName<TargetComponentName>(target.vendor), targetName<TargetComponentName>(target.os),
      targetName<TargetComponentName>(target.environment),
      targetName<TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
      zc::mv(ZC_REQUIRE_NONNULL(semanticFeatures)));
  auto spec =
      target::CanonicalTargetSpec::from(target.triple, target.layout, target.cpu, {}, "zom"_zc,
                                        target::BackendPanicStrategy::Abort, target.format);
  zc::Vector<target::CanonicalTargetSpec> specs;
  specs.add(zc::mv(ZC_REQUIRE_NONNULL(spec)));
  auto host = target::RegisteredTargetProfileName::from("host"_zc);
  auto profile = target::RegisteredTargetProfileRecord::from(
      ZC_REQUIRE_NONNULL(host).clone(), zc::mv(ZC_REQUIRE_NONNULL(projection)), {}, zc::mv(specs));
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  profiles.add(zc::mv(ZC_REQUIRE_NONNULL(profile)));
  auto registry =
      target::TargetRegistrySnapshot::from(zc::mv(ZC_REQUIRE_NONNULL(host)), zc::mv(profiles));
  auto service = ZC_REQUIRE_NONNULL(registry).packageTargetService();
  auto selected = ZC_REQUIRE_NONNULL(service).select(zc::none, target::PackagePanicStrategy::Abort);
  auto verified = ZC_REQUIRE_NONNULL(registry).verify(ZC_REQUIRE_NONNULL(selected));
  ZC_REQUIRE(verified.is<target::VerifiedTargetSelection>());
  return zc::mv(verified).get<target::VerifiedTargetSelection>();
}

LlvmTranslationResult translateModule(const lir::Module& module, const TestTarget& target,
                                      OptLevel level = OptLevel::O0) {
  return LlvmTranslator().translate(module, verifiedTarget(target), level);
}

lir::ValueType i32() {
  return ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
}

lir::ValueType i64() {
  return ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit64));
}

lir::ValueType i8() {
  return ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit8));
}

lir::Operand lirInteger(lir::ValueType carrier, uint64_t bits) {
  auto value = lir::IntegerConstant::from(carrier, bits);
  ZC_REQUIRE(value != zc::none);
  return lir::Operand::constant(ZC_REQUIRE_NONNULL(value));
}

lir::ValueType internAggregate(lir::AggregateTypeTable& types,
                               zc::Vector<lir::AggregateField>&& fields) {
  auto value = types.intern(zc::mv(fields));
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

lir::LirBlockId block(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(ordinal));
}

lir::Function oneBlockFunction(identity::DefId owner, zc::String&& name, lir::ValueType result,
                               zc::Vector<lir::Local>&& parameters, zc::Vector<lir::Local>&& locals,
                               zc::Vector<lir::Statement>&& statements,
                               lir::Terminator&& terminator) {
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(block(1), zc::mv(statements), zc::mv(terminator)));
  return lir::Function(owner, zc::mv(name), result, zc::mv(parameters), zc::mv(locals),
                       zc::mv(blocks));
}

void addConstantArrayFields(zc::Vector<lir::Statement>& statements, lir::ValueType word,
                            uint32_t arrayOrdinal) {
  statements.add(lir::Statement::zeroInitialize(arrayOrdinal));
  const uint64_t values[] = {10, 20, 30, 40};
  for (uint32_t index = 0; index < 4; ++index) {
    statements.add(lir::Statement::insertField(arrayOrdinal, arrayOrdinal, index,
                                               lirInteger(word, values[index])));
  }
}

// Build one module covering slice carriers, a nested struct field, dynamic
// bound checks, subslice checks, a zero-sized data global, and a vtable call.
lir::Module buildFatPointerModule() {
  lir::AggregateTypeTable types;
  const auto word = i32();
  const auto wide = i64();
  const auto byte = i8();
  const auto pointer = lir::ValueType::pointer(0);
  const auto concreteType = tests::testSemanticType(0);
  lir::InterfaceInstanceId interfaceId(tests::testDefinition(100),
                                       zc::heapArray<identity::SemanticTypeId>(0));
  lir::InterfaceVtableLayout layout(interfaceId.clone(), /*methods=*/1, /*ancestors=*/0,
                                    zc::Vector<lir::InterfaceInstanceId>(), /*total=*/2);
  lir::MarkerBitmapProof proof;
  proof.concreteType = concreteType;
  proof.concreteTypeDigest = zc::heapArray<uint8_t>(1);
  proof.concreteTypeDigest[0] = 0x01;
  proof.concreteSizeBytes = 16;
  proof.concreteAlignment = 8;
  for (uint32_t index = 0; index < 4; ++index) {
    proof.decisions.add(lir::MarkerDecisionBinding(
        identity::DefId(), lir::MarkerDecisionState::Unsatisfied, zc::heapArray<uint8_t>(0)));
  }

  zc::Vector<lir::AggregateField> sliceFields;
  sliceFields.add(lir::AggregateField(zc::str("data"), pointer));
  sliceFields.add(lir::AggregateField(zc::str("length"), wide));
  const auto sliceCarrier = internAggregate(types, zc::mv(sliceFields));

  zc::Vector<lir::AggregateField> holderFields;
  holderFields.add(lir::AggregateField(zc::str("slice"), sliceCarrier));
  holderFields.add(lir::AggregateField(zc::str("tag"), word));
  const auto holderCarrier = internAggregate(types, zc::mv(holderFields));

  zc::Vector<lir::AggregateField> existentialFields;
  existentialFields.add(lir::AggregateField(zc::str("data"), pointer));
  existentialFields.add(lir::AggregateField(zc::str("vtable"), pointer));
  const auto existentialCarrier = internAggregate(types, zc::mv(existentialFields));

  zc::Vector<lir::AggregateField> byteFields;
  byteFields.add(lir::AggregateField(zc::str("byte"), byte));
  const auto byteCarrier = internAggregate(types, zc::mv(byteFields));

  zc::Vector<lir::AggregateField> arrayFields;
  for (uint32_t index = 0; index < 4; ++index) {
    arrayFields.add(lir::AggregateField(zc::str("element", index), word));
  }
  const auto arrayCarrier = internAggregate(types, zc::mv(arrayFields));

  zc::Vector<lir::AggregateField> nullFields;
  nullFields.add(lir::AggregateField(zc::str("pointer"), pointer));
  nullFields.add(lir::AggregateField(zc::str("length"), wide));
  const auto nullCarrier = internAggregate(types, zc::mv(nullFields));

  zc::Vector<lir::Function> functions;

  // Function 0: the vtable target.
  {
    const auto result = lir::IntegerConstant::from(word, 1);
    ZC_REQUIRE(result != zc::none);
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    functions.add(oneBlockFunction(tests::testDefinition(0), zc::str("zom_f3_method"), word,
                                   zc::mv(parameters), {}, zc::Vector<lir::Statement>(),
                                   lir::Terminator::returnInteger(ZC_REQUIRE_NONNULL(result))));
  }

  // Function 1: local array -> slice carrier -> dynamic check -> checked load.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, word));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, arrayCarrier));
    locals.add(lir::Local(3, sliceCarrier));
    locals.add(lir::Local(4, pointer));
    locals.add(lir::Local(5, pointer));
    locals.add(lir::Local(6, wide));
    locals.add(lir::Local(7, pointer));
    locals.add(lir::Local(8, word));
    zc::Vector<lir::Statement> statements;
    addConstantArrayFields(statements, word, 2);
    statements.add(lir::Statement::takeAddress(4, 2));
    statements.add(lir::Statement::zeroInitialize(3));
    statements.add(lir::Statement::insertField(3, 3, 0, lir::Operand::localUse(4)));
    statements.add(lir::Statement::insertField(3, 3, 1, lirInteger(wide, 4)));
    statements.add(lir::Statement::extractField(5, 3, 0));
    statements.add(lir::Statement::extractField(6, 3, 1));
    statements.add(
        lir::Statement::boundsCheck(lir::Operand::localUse(1), lir::Operand::localUse(6), false));
    statements.add(lir::Statement::offsetAddress(7, 5, lir::Operand::localUse(1), 4));
    statements.add(lir::Statement::loadField(8, 7, 0));
    functions.add(oneBlockFunction(tests::testDefinition(1), zc::str("zom_f3_slice_read"), word,
                                   zc::mv(parameters), zc::mv(locals), zc::mv(statements),
                                   lir::Terminator::returnLocal(8)));
  }

  // Function 2: slice carrier passed by value, checked dynamic element load.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, sliceCarrier));
    parameters.add(lir::Local(2, wide));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(3, pointer));
    locals.add(lir::Local(4, wide));
    locals.add(lir::Local(5, pointer));
    locals.add(lir::Local(6, word));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::extractField(3, 1, 0));
    statements.add(lir::Statement::extractField(4, 1, 1));
    statements.add(
        lir::Statement::boundsCheck(lir::Operand::localUse(2), lir::Operand::localUse(4), false));
    statements.add(lir::Statement::offsetAddress(5, 3, lir::Operand::localUse(2), 4));
    statements.add(lir::Statement::loadField(6, 5, 0));
    functions.add(oneBlockFunction(tests::testDefinition(2), zc::str("zom_f3_slice_param"), word,
                                   zc::mv(parameters), zc::mv(locals), zc::mv(statements),
                                   lir::Terminator::returnLocal(6)));
  }

  // Function 3: slice carrier built and returned by value.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    parameters.add(lir::Local(2, wide));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(3, sliceCarrier));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::zeroInitialize(3));
    statements.add(lir::Statement::insertField(3, 3, 0, lir::Operand::localUse(1)));
    statements.add(lir::Statement::insertField(3, 3, 1, lir::Operand::localUse(2)));
    functions.add(oneBlockFunction(tests::testDefinition(3), zc::str("zom_f3_slice_make"),
                                   sliceCarrier, zc::mv(parameters), zc::mv(locals),
                                   zc::mv(statements), lir::Terminator::returnLocal(3)));
  }

  // Function 4: slice source subslice (inclusive check) then indexed load.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, wide));
    parameters.add(lir::Local(2, wide));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(3, arrayCarrier));
    locals.add(lir::Local(4, sliceCarrier));
    locals.add(lir::Local(5, pointer));
    locals.add(lir::Local(6, pointer));
    locals.add(lir::Local(7, wide));
    locals.add(lir::Local(8, pointer));
    locals.add(lir::Local(9, pointer));
    locals.add(lir::Local(10, word));
    zc::Vector<lir::Statement> statements;
    addConstantArrayFields(statements, word, 3);
    statements.add(lir::Statement::takeAddress(5, 3));
    statements.add(lir::Statement::zeroInitialize(4));
    statements.add(lir::Statement::insertField(4, 4, 0, lir::Operand::localUse(5)));
    statements.add(lir::Statement::insertField(4, 4, 1, lir::Operand::localUse(1)));
    statements.add(lir::Statement::extractField(6, 4, 0));
    statements.add(lir::Statement::extractField(7, 4, 1));
    statements.add(
        lir::Statement::boundsCheck(lirInteger(wide, 3), lir::Operand::localUse(7), true));
    statements.add(lir::Statement::offsetAddress(8, 6, lirInteger(wide, 1), 4));
    statements.add(
        lir::Statement::boundsCheck(lir::Operand::localUse(2), lirInteger(wide, 2), false));
    statements.add(lir::Statement::offsetAddress(9, 8, lir::Operand::localUse(2), 4));
    statements.add(lir::Statement::loadField(10, 9, 0));
    functions.add(oneBlockFunction(tests::testDefinition(4), zc::str("zom_f3_subslice"), word,
                                   zc::mv(parameters), zc::mv(locals), zc::mv(statements),
                                   lir::Terminator::returnLocal(10)));
  }

  // Function 5: slice fat pointer nested inside a struct field.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, word));
    parameters.add(lir::Local(2, wide));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(3, arrayCarrier));
    locals.add(lir::Local(4, sliceCarrier));
    locals.add(lir::Local(5, holderCarrier));
    locals.add(lir::Local(6, pointer));
    locals.add(lir::Local(7, sliceCarrier));
    locals.add(lir::Local(8, pointer));
    locals.add(lir::Local(9, wide));
    locals.add(lir::Local(10, pointer));
    locals.add(lir::Local(11, word));
    locals.add(lir::Local(12, word));
    zc::Vector<lir::Statement> statements;
    addConstantArrayFields(statements, word, 3);
    statements.add(lir::Statement::takeAddress(6, 3));
    statements.add(lir::Statement::zeroInitialize(4));
    statements.add(lir::Statement::insertField(4, 4, 0, lir::Operand::localUse(6)));
    statements.add(lir::Statement::insertField(4, 4, 1, lirInteger(wide, 4)));
    statements.add(lir::Statement::zeroInitialize(5));
    statements.add(lir::Statement::insertField(5, 5, 0, lir::Operand::localUse(4)));
    statements.add(lir::Statement::insertField(5, 5, 1, lir::Operand::localUse(1)));
    statements.add(lir::Statement::extractField(7, 5, 0));
    statements.add(lir::Statement::extractField(8, 7, 0));
    statements.add(lir::Statement::extractField(9, 7, 1));
    statements.add(
        lir::Statement::boundsCheck(lir::Operand::localUse(2), lir::Operand::localUse(9), false));
    statements.add(lir::Statement::offsetAddress(10, 8, lir::Operand::localUse(2), 4));
    statements.add(lir::Statement::loadField(11, 10, 0));
    statements.add(lir::Statement::arithmetic(
        12, lir::ArithmeticOp::Add, lir::Operand::localUse(11), lir::Operand::localUse(1)));
    functions.add(oneBlockFunction(tests::testDefinition(5), zc::str("zom_f3_holder_read"), word,
                                   zc::mv(parameters), zc::mv(locals), zc::mv(statements),
                                   lir::Terminator::returnLocal(12)));
  }

  // Function 6: existential carrier built from the data global and vtable, then
  // dispatched through the loaded vtable slot.
  {
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(
        1, existentialCarrier, lir::PointerAttributes{}, concreteType,
        lir::AbiSlotProvenance(lir::AbiProvenance::ownedDyn(interfaceId.clone()), zc::none)));
    locals.add(lir::Local(2, pointer));
    locals.add(lir::Local(3, pointer));
    locals.add(lir::Local(4, pointer));
    locals.add(lir::Local(5, pointer));
    locals.add(lir::Local(6, word));
    locals.add(lir::Local(7, pointer));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::globalAddr(2, 1));
    statements.add(lir::Statement::vtableAddr(3, 1));
    statements.add(lir::Statement::zeroInitialize(1));
    statements.add(lir::Statement::insertField(1, 1, 0, lir::Operand::localUse(2)));
    statements.add(lir::Statement::insertField(1, 1, 1, lir::Operand::localUse(3)));
    statements.add(lir::Statement::extractField(7, 1, 0));
    statements.add(lir::Statement::extractField(4, 1, 1));
    statements.add(
        lir::Statement::vtableSlotLoad(5, 4, interfaceId.clone(), lir::VtableSlotRole::Method, 0));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(7));
    zc::Vector<lir::ValueType> parameterCarriers;
    parameterCarriers.add(pointer);
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(
        lir::BasicBlock(block(1), zc::mv(statements),
                        ZC_REQUIRE_NONNULL(lir::Terminator::indirectCall(
                            5, 6, zc::mv(arguments), word, zc::mv(parameterCarriers), block(2)))));
    blocks.add(
        lir::BasicBlock(block(2), zc::Vector<lir::Statement>(), lir::Terminator::returnLocal(6)));
    functions.add(lir::Function(tests::testDefinition(6), zc::str("zom_f3_dispatch"), word,
                                zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  }

  // Function 7: extract the non-null zero-sized data pointer from the carrier.
  {
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, existentialCarrier));
    locals.add(lir::Local(2, pointer));
    locals.add(lir::Local(3, pointer));
    locals.add(lir::Local(4, pointer));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::globalAddr(2, 1));
    statements.add(lir::Statement::vtableAddr(3, 1));
    statements.add(lir::Statement::zeroInitialize(1));
    statements.add(lir::Statement::insertField(1, 1, 0, lir::Operand::localUse(2)));
    statements.add(lir::Statement::insertField(1, 1, 1, lir::Operand::localUse(3)));
    statements.add(lir::Statement::extractField(4, 1, 0));
    functions.add(oneBlockFunction(tests::testDefinition(7), zc::str("zom_f3_dyn_data"), pointer,
                                   {}, zc::mv(locals), zc::mv(statements),
                                   lir::Terminator::returnLocal(4)));
  }

  // Function 8: load the null pointer field from a module constant global.
  {
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, pointer));
    locals.add(lir::Local(2, pointer));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::globalAddr(1, 2));
    statements.add(lir::Statement::loadField(2, 1, 0));
    functions.add(oneBlockFunction(tests::testDefinition(8), zc::str("zom_f3_null_ptr"), pointer,
                                   {}, zc::mv(locals), zc::mv(statements),
                                   lir::Terminator::returnLocal(2)));
  }

  zc::Vector<lir::Operand> byteValues;
  byteValues.add(lirInteger(byte, 0));
  auto byteConstant = lir::AggregateConstant::from(types, byteCarrier, zc::mv(byteValues));
  ZC_REQUIRE(byteConstant != zc::none);
  auto nullPointer = lir::NullPointerConstant::from(pointer);
  ZC_REQUIRE(nullPointer != zc::none);
  zc::Vector<lir::Operand> nullValues;
  nullValues.add(lir::Operand::constant(ZC_REQUIRE_NONNULL(nullPointer)));
  nullValues.add(lirInteger(wide, 0));
  auto nullConstant = lir::AggregateConstant::from(types, nullCarrier, zc::mv(nullValues));
  ZC_REQUIRE(nullConstant != zc::none);
  zc::Vector<lir::GlobalData> globals;
  globals.add(lir::GlobalData(1, lir::Operand::constant(zc::mv(ZC_ASSERT_NONNULL(byteConstant))),
                              zc::str("zom.internal.global.1"), lir::GlobalStorageClass::ReadOnly,
                              1, 1, concreteType));
  globals.add(lir::GlobalData(2, lir::Operand::constant(zc::mv(ZC_ASSERT_NONNULL(nullConstant))),
                              zc::str("zom.internal.global.2")));
  {
    zc::Vector<lir::Local> thunkParameters;
    thunkParameters.add(lir::Local(1, pointer));
    zc::Vector<lir::BasicBlock> thunkBlocks;
    thunkBlocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(1)),
                                    lir::Terminator::returnVoid()));
    functions.add(lir::Function(tests::testDefinition(9), zc::str("zom_drop_thunk"),
                                lir::ValueType::unit(), zc::mv(thunkParameters),
                                zc::Vector<lir::Local>(), zc::mv(thunkBlocks))
                      .withLinkage(lir::FunctionLinkage::Internal));
  }
  zc::Vector<uint32_t> methods;
  methods.add(0);
  zc::Vector<lir::Vtable> vtables;
  vtables.add(lir::Vtable(1, interfaceId.clone(), identity::ImplId(), zc::mv(methods),
                          zc::Vector<uint32_t>(), 16, 8, zc::mv(proof), 9));
  zc::Vector<lir::InterfaceVtableLayout> layouts;
  layouts.add(zc::mv(layout));
  lir::DropRecipeBinding binding;
  binding.concreteSourceTypeId = concreteType;
  binding.principalInterfaceId = interfaceId.clone();
  binding.vtableOrdinal = 1;
  binding.structuralComponentPlan = zc::heapArray<uint8_t>(1);
  binding.structuralComponentPlan[0] = 0x01;
  const auto snapshot = lir::encodeMarkerSnapshot(vtables[0].markerBitmapProof());
  binding.markerSnapshot = zc::heapArray<uint8_t>(snapshot.asPtr());
  zc::Vector<lir::DropRecipeBinding> bindings;
  bindings.add(zc::mv(binding));
  lir::ModuleAbiMetadata metadata;
  return lir::Module(zc::mv(types), zc::mv(functions), zc::mv(vtables), zc::mv(globals), {},
                     zc::mv(layouts), zc::mv(bindings), zc::mv(metadata));
}

ZC_TEST("LLVM translates fat-pointer lowering and bounds traps on all four targets") {
  auto module = buildFatPointerModule();
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& target : {x86Elf, x86Mach, armElf, armMach}) {
    auto result = translateModule(module, target);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    ZC_EXPECT(result.objectCode().size() != 0);
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("@zom_f3_slice_read("_zc));
    ZC_EXPECT(ir.contains("@zom_f3_slice_param("_zc));
    ZC_EXPECT(ir.contains("@zom_f3_slice_make("_zc));
    ZC_EXPECT(ir.contains("@zom_f3_subslice("_zc));
    ZC_EXPECT(ir.contains("@zom_f3_holder_read("_zc));
    ZC_EXPECT(ir.contains("@zom_f3_dispatch("_zc));
    ZC_EXPECT(ir.contains("{ ptr, i64 }"_zc));
    ZC_EXPECT(ir.contains("{ { ptr, i64 }, i32 }"_zc));
    ZC_EXPECT(ir.contains("icmp ult"_zc));
    ZC_EXPECT(ir.contains("icmp ule"_zc));
    ZC_EXPECT(ir.contains("in_bounds"_zc));
    ZC_EXPECT(ir.contains("index.ok"_zc));
    ZC_EXPECT(ir.contains("index.fail"_zc));
    ZC_EXPECT(ir.contains("llvm.trap"_zc));
    ZC_EXPECT(ir.contains("unreachable"_zc));
    ZC_EXPECT(ir.contains("@zom.internal.global.1 = internal constant"_zc));
    ZC_EXPECT(ir.contains("@zom_f3_null_ptr("_zc));
    ZC_EXPECT(ir.contains("@.vtable = private constant { i64, i64, i64, [2 x ptr] }"_zc));
    ZC_EXPECT(ir.contains("@zom_f3_method"_zc));
    ZC_EXPECT(ir.contains("@zom_drop_thunk"_zc));
  }
}

#if defined(ZOM_ABI_FIXTURE_CC)
#if defined(ZOM_FAT_POINTER_FIXTURE_SOURCE)
#if defined(__x86_64__) && defined(__APPLE__)
constexpr auto& nativeFatPointerTarget = x86Mach;
#elif defined(__x86_64__)
constexpr auto& nativeFatPointerTarget = x86Elf;
#elif defined(__APPLE__)
constexpr auto& nativeFatPointerTarget = armMach;
#else
constexpr auto& nativeFatPointerTarget = armElf;
#endif

ZC_TEST("Fat-pointer bounds checks link and trap as expected at O0 and O2") {
  auto module = buildFatPointerModule();
  auto disk = zc::newDiskFilesystem();
  char scratch[] = "/tmp/zom-llvm-f3-XXXXXX";
  ZC_REQUIRE(mkdtemp(scratch) != nullptr);
  const auto path = zc::Path::parse(zc::StringPtr(scratch).slice(1));
  ZC_DEFER((void)disk->getRoot().tryRemove(path));
  auto directory = disk->getRoot().openSubdir(path, zc::WriteMode::MODIFY);

  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto result = translateModule(module, nativeFatPointerTarget, level);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    if (level == OptLevel::O2) {
      const auto ir = result.textualIr();
      ZC_EXPECT(ir.contains("llvm.trap"_zc));
      ZC_EXPECT(ir.contains("icmp "_zc));
    }
    directory->openFile(zc::Path::parse("zom.o"_zc), zc::WriteMode::CREATE | zc::WriteMode::MODIFY)
        ->writeAll(result.objectCode());
    auto link = zc::SubprocessCommand(ZOM_ABI_FIXTURE_CC)
                    .cwd(scratch)
                    .arg(ZOM_FAT_POINTER_FIXTURE_SOURCE)
                    .arg("zom.o"_zc)
                    .arg("-o"_zc)
                    .arg("call"_zc)
                    .run();
    ZC_REQUIRE(link.spawned(), link.spawnErrno());
    ZC_REQUIRE(link.output().succeeded(), link.output().capturedStderr.asChars());
    auto execution = zc::SubprocessCommand(zc::str(scratch, "/call")).run();
    ZC_REQUIRE(execution.spawned(), execution.spawnErrno());
    ZC_EXPECT(execution.output().succeeded(), execution.output().code);
    for (const auto caseName :
         {"oob-read"_zc, "oob-negative"_zc, "oob-subslice"_zc, "oob-index"_zc, "oob-holder"_zc}) {
      auto trapped = zc::SubprocessCommand(zc::str(scratch, "/call")).arg(caseName).run();
      ZC_REQUIRE(trapped.spawned(), trapped.spawnErrno());
      ZC_EXPECT(!trapped.output().succeeded());
    }
    ZC_REQUIRE(directory->tryRemove(zc::Path::parse("zom.o"_zc)));
  }
}
#endif
#endif

}  // namespace
}  // namespace zomlang::compiler::backend::llvm
