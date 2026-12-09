// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/lir/lir-module.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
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
  zc::Vector<lir::Function> functions;
  zc::Vector<lir::BasicBlock> methodBody;
  methodBody.add(lir::BasicBlock(block, lir::Terminator::returnVoid()));
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("method"),
                              lir::ValueType::unit(), zc::mv(methodBody)));

  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::vtableAddr(1, 1));
  statements.add(lir::Statement::vtableSlotLoad(2, 1, 1));
  zc::Vector<lir::BasicBlock> loadBody;
  loadBody.add(lir::BasicBlock(block, zc::mv(statements), lir::Terminator::returnLocal(2)));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, pointer));
  locals.add(lir::Local(2, pointer));
  functions.add(lir::Function(tests::testDefinition(1), zc::heapString("upcast"), pointer, {},
                              zc::mv(locals), zc::mv(loadBody)));

  zc::Vector<lir::Vtable> vtables;
  zc::Vector<uint32_t> methods;
  methods.add(0);
  zc::Vector<uint32_t> forward;
  forward.add(3);
  vtables.add(lir::Vtable(1, {}, {}, zc::mv(methods), zc::mv(forward)));
  vtables.add(lir::Vtable(2, {}, {}, {}));
  zc::Vector<uint32_t> backward;
  backward.add(2);
  vtables.add(lir::Vtable(3, {}, {}, {}, zc::mv(backward)));

  const lir::Module module(zc::mv(functions), zc::mv(vtables));
  const auto result = LlvmTranslator().translate(module, x86ElfTarget(), OptLevel::O0);
  ZC_REQUIRE(result.verified(), result.diagnostic());
  ZC_EXPECT(result.objectCode().size() != 0);
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("@.vtable = private constant [2 x ptr] [ptr @method, ptr @.vtable.2]"_zc));
  ZC_EXPECT(ir.contains("@.vtable.2 = private constant [1 x ptr] [ptr @.vtable.1]"_zc));
  ZC_EXPECT(ir.contains("define ptr @upcast()"_zc));
}

ZC_TEST("LLVM rejects a method pointer outside the function table") {
  const auto block = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(1));
  zc::Vector<lir::BasicBlock> body;
  body.add(lir::BasicBlock(block, lir::Terminator::returnVoid()));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("method"),
                              lir::ValueType::unit(), zc::mv(body)));
  zc::Vector<uint32_t> methods;
  methods.add(1);
  zc::Vector<lir::Vtable> vtables;
  vtables.add(lir::Vtable(1, {}, {}, zc::mv(methods)));
  const lir::Module module(zc::mv(functions), zc::mv(vtables));
  const auto result = LlvmTranslator().translate(module, x86ElfTarget(), OptLevel::O0);
  ZC_EXPECT(!result.verified());
  ZC_EXPECT(result.diagnostic() == "vtable function index out of range"_zc);
}

}  // namespace
}  // namespace zomlang::compiler::backend::llvm
