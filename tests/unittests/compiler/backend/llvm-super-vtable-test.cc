// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/lir/lir-module.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::backend::llvm {
namespace {

target::VerifiedTargetSelection x86ElfTarget() {
  const auto component = [](zc::StringPtr text) {
    auto name = identity::TargetComponentName::fromCanonical(text);
    return zc::mv(ZC_REQUIRE_NONNULL(name));
  };
  auto features = identity::SortedTargetFeatureSet::from({});
  auto projection = identity::CanonicalTargetSpecificationKey::from(
      component("x86_64"_zc), component("unknown"_zc), component("linux"_zc), component("gnu"_zc),
      component("zom"_zc), 64, identity::Endianness::Little, zc::mv(ZC_REQUIRE_NONNULL(features)));
  auto spec = target::CanonicalTargetSpec::from(
      "x86_64-unknown-linux-gnu"_zc,
      "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
      "x86-64"_zc, {}, "zom"_zc, target::BackendPanicStrategy::Abort, target::ObjectFormat::Elf);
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
  auto selection =
      ZC_REQUIRE_NONNULL(service).select(zc::none, target::PackagePanicStrategy::Abort);
  auto verified = ZC_REQUIRE_NONNULL(registry).verify(ZC_REQUIRE_NONNULL(selection));
  ZC_REQUIRE(verified.is<target::VerifiedTargetSelection>());
  return zc::mv(verified).get<target::VerifiedTargetSelection>();
}

ZC_TEST("LLVM emits method pointers before forward and backward ancestor vtable references") {
  const auto block = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(1));
  const auto pointer = lir::ValueType::pointer(0);
  const auto concreteType = tests::testSemanticType(0);
  const auto principalDef = tests::testDefinition(10);
  const auto ancestorDef = tests::testDefinition(11);
  const auto childDef = tests::testDefinition(12);
  lir::InterfaceInstanceId principalId(principalDef, zc::heapArray<identity::SemanticTypeId>(0));
  lir::InterfaceInstanceId ancestorId(ancestorDef, zc::heapArray<identity::SemanticTypeId>(0));
  lir::InterfaceInstanceId childId(childDef, zc::heapArray<identity::SemanticTypeId>(0));
  zc::Vector<lir::InterfaceInstanceId> principalAncestors;
  principalAncestors.add(ancestorId.clone());
  principalAncestors.add(childId.clone());
  zc::Vector<lir::InterfaceInstanceId> childAncestors;
  childAncestors.add(ancestorId.clone());
  zc::Vector<lir::InterfaceVtableLayout> layouts;
  layouts.add(lir::InterfaceVtableLayout(principalId.clone(), /*methods=*/1, /*ancestors=*/2,
                                         zc::mv(principalAncestors), /*total=*/4));
  layouts.add(lir::InterfaceVtableLayout(ancestorId.clone(), /*methods=*/0, /*ancestors=*/0,
                                         zc::Vector<lir::InterfaceInstanceId>(), /*total=*/1));
  layouts.add(lir::InterfaceVtableLayout(childId.clone(), /*methods=*/0, /*ancestors=*/1,
                                         zc::mv(childAncestors), /*total=*/2));

  auto makeProof = [&]() {
    lir::MarkerBitmapProof proof;
    proof.concreteType = concreteType;
    proof.concreteTypeDigest = zc::heapArray<uint8_t>(1);
    proof.concreteTypeDigest[0] = 0x01;
    proof.concreteSizeBytes = 8;
    proof.concreteAlignment = 8;
    for (uint32_t index = 0; index < 4; ++index) {
      proof.decisions.add(lir::MarkerDecisionBinding(
          identity::DefId(), lir::MarkerDecisionState::Unsatisfied, zc::heapArray<uint8_t>(0)));
    }
    return proof;
  };

  zc::Vector<lir::Function> functions;
  zc::Vector<lir::BasicBlock> methodBody;
  methodBody.add(lir::BasicBlock(block, lir::Terminator::returnVoid()));
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("method"),
                              lir::ValueType::unit(), zc::mv(methodBody)));
  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::vtableAddr(1, 1));
  statements.add(
      lir::Statement::vtableSlotLoad(2, 1, principalId.clone(), lir::VtableSlotRole::Ancestor, 2));
  zc::Vector<lir::Local> loadLocals;
  loadLocals.add(lir::Local(1, pointer));
  loadLocals.add(lir::Local(2, pointer));
  zc::Vector<lir::BasicBlock> loadBody;
  loadBody.add(lir::BasicBlock(block, zc::mv(statements), lir::Terminator::returnLocal(2)));
  functions.add(lir::Function(tests::testDefinition(1), zc::heapString("upcast"), pointer, {},
                              zc::mv(loadLocals), zc::mv(loadBody)));
  zc::Vector<lir::Local> thunkParameters;
  thunkParameters.add(lir::Local(1, pointer));
  zc::Vector<lir::BasicBlock> thunkBody;
  thunkBody.add(lir::BasicBlock(block, lir::Terminator::returnVoid()));
  functions.add(lir::Function(tests::testDefinition(2), zc::heapString("thunk"),
                              lir::ValueType::unit(), zc::mv(thunkParameters),
                              zc::Vector<lir::Local>(), zc::mv(thunkBody))
                    .withLinkage(lir::FunctionLinkage::Internal));

  zc::Vector<uint32_t> methods;
  methods.add(0);
  zc::Vector<uint32_t> forwardAncestors;
  forwardAncestors.add(2);
  forwardAncestors.add(3);
  zc::Vector<uint32_t> backwardAncestors;
  backwardAncestors.add(2);
  zc::Vector<lir::Vtable> vtables;
  vtables.add(lir::Vtable(1, principalId.clone(), identity::ImplId(), zc::mv(methods),
                          zc::mv(forwardAncestors), 8, 8, makeProof(), 2));
  vtables.add(lir::Vtable(2, ancestorId.clone(), identity::ImplId(), zc::Vector<uint32_t>(),
                          zc::Vector<uint32_t>(), 8, 8, makeProof(), 2));
  vtables.add(lir::Vtable(3, childId.clone(), identity::ImplId(), zc::Vector<uint32_t>(),
                          zc::mv(backwardAncestors), 8, 8, makeProof(), 2));
  zc::Vector<lir::DropRecipeBinding> bindings;
  const auto addBinding = [&](uint32_t ordinal, const lir::InterfaceInstanceId& interfaceId) {
    lir::DropRecipeBinding binding;
    binding.concreteSourceTypeId = concreteType;
    binding.principalInterfaceId = interfaceId.clone();
    binding.vtableOrdinal = ordinal;
    binding.structuralComponentPlan = zc::heapArray<uint8_t>(1);
    binding.structuralComponentPlan[0] = 0x01;
    const auto snapshot = lir::encodeMarkerSnapshot(vtables[ordinal - 1].markerBitmapProof());
    binding.markerSnapshot = zc::heapArray<uint8_t>(snapshot.asPtr());
    bindings.add(zc::mv(binding));
  };
  addBinding(1, principalId);
  addBinding(2, ancestorId);
  addBinding(3, childId);

  const lir::Module module(lir::AggregateTypeTable(), zc::mv(functions), zc::mv(vtables), {}, {},
                           zc::mv(layouts), zc::mv(bindings));
  const auto result = LlvmTranslator().translate(module, x86ElfTarget(), OptLevel::O0);
  ZC_REQUIRE(result.verified(), result.diagnostic());
  ZC_EXPECT(result.objectCode().size() != 0);
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i64, i64, i64, [4 x ptr] }"_zc));
  ZC_EXPECT(ir.contains("@method"_zc));
  ZC_EXPECT(ir.contains("@thunk"_zc));
  ZC_EXPECT(ir.contains("define ptr @upcast()"_zc));
}

ZC_TEST("LLVM rejects a module whose vtable method pointer is outside the function table") {
  const auto block = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(1));
  const auto concreteType = tests::testSemanticType(5);
  lir::InterfaceInstanceId interfaceId(tests::testDefinition(20),
                                       zc::heapArray<identity::SemanticTypeId>(0));
  lir::InterfaceVtableLayout layout(interfaceId.clone(), /*methods=*/1, /*ancestors=*/0,
                                    zc::Vector<lir::InterfaceInstanceId>(), /*total=*/2);
  lir::MarkerBitmapProof proof;
  proof.concreteType = concreteType;
  proof.concreteTypeDigest = zc::heapArray<uint8_t>(1);
  proof.concreteTypeDigest[0] = 0x02;
  proof.concreteSizeBytes = 8;
  proof.concreteAlignment = 8;
  for (uint32_t index = 0; index < 4; ++index) {
    proof.decisions.add(lir::MarkerDecisionBinding(
        identity::DefId(), lir::MarkerDecisionState::Unsatisfied, zc::heapArray<uint8_t>(0)));
  }
  zc::Vector<lir::Function> functions;
  zc::Vector<lir::BasicBlock> body;
  body.add(lir::BasicBlock(block, lir::Terminator::returnVoid()));
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("method"),
                              lir::ValueType::unit(), zc::mv(body)));
  zc::Vector<lir::Local> thunkParameters;
  thunkParameters.add(lir::Local(1, lir::ValueType::pointer(0)));
  zc::Vector<lir::BasicBlock> thunkBody;
  thunkBody.add(lir::BasicBlock(block, lir::Terminator::returnVoid()));
  functions.add(lir::Function(tests::testDefinition(1), zc::heapString("thunk"),
                              lir::ValueType::unit(), zc::mv(thunkParameters),
                              zc::Vector<lir::Local>(), zc::mv(thunkBody))
                    .withLinkage(lir::FunctionLinkage::Internal));
  zc::Vector<uint32_t> methods;
  methods.add(2);
  zc::Vector<lir::Vtable> vtables;
  vtables.add(lir::Vtable(1, interfaceId.clone(), identity::ImplId(), zc::mv(methods),
                          zc::Vector<uint32_t>(), 8, 8, zc::mv(proof), 1));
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
  const lir::Module module(lir::AggregateTypeTable(), zc::mv(functions), zc::mv(vtables), {}, {},
                           zc::mv(layouts), zc::mv(bindings));
  const auto result = LlvmTranslator().translate(module, x86ElfTarget(), OptLevel::O0);
  ZC_EXPECT(!result.verified());
  ZC_EXPECT(result.diagnostic().startsWith("invalid LIR structure"_zc));
}
}  // namespace
}  // namespace zomlang::compiler::backend::llvm
