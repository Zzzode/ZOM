// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::mono {
namespace {

constexpr char kIdentityProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return identity(42);\n"
    "}\n";

// Initializer position: the monomorphized instance call writes the local that
// is then returned (the LIR trailing-count-one initializer shape).
constexpr char kIdentityInitializerProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    let y = identity(42);\n"
    "    return y;\n"
    "}\n";

// Explicit i64 instantiation in direct-return position. The inferred literal
// form stays rejected (the literal defaults to i32 and cannot bootstrap from
// the return context); only the explicit type argument admits i64.
constexpr char kIdentityI64Program[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i64 {\n"
    "    return identity<i64>(42);\n"
    "}\n";

// Two parameter-free roots instantiate identity at two distinct scalar types;
// the i64 instance needs an explicit type argument while i32 is inferred from
// the literal.
constexpr char kTwoDistinctInstancesProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return identity(42);\n"
    "}\n"
    "fn other() -> i64 {\n"
    "    return identity<i64>(7);\n"
    "}\n";

// Generic integer binary: the template body is one arithmetic rvalue over two
// same-key type-parameter parameters. Its substituted i32 instance body lowers
// to the one-block arithmetic callee shape with two parameters.
constexpr char kAddProgram[] =
    "fn add<T>(a: T, b: T) -> T {\n"
    "    return a + b;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return add(40, 2);\n"
    "}\n";

// Two parameter-free roots instantiate identity at the same type, so both call
// edges name one shared InstanceId and the joined module emits the instance
// body exactly once.
constexpr char kTwoRootsSharedInstanceProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return identity(42);\n"
    "}\n"
    "fn other() -> i32 {\n"
    "    return identity(7);\n"
    "}\n";

}  // namespace

ZC_TEST("MonoSession.publishesEmptyVerifiedInstanceSetForModuleWithNoInstanceEdges") {
  mir::MirPipelineFixture fixture("let value = 0;"_zc);
  const auto monoSets = fixture.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == 0);
}

ZC_TEST("MonoSession.publishesOneInstanceForAdmittedGenericIdentityCall") {
  mir::MirPipelineFixture fixture(kIdentityProgram);
  const auto monoSets = fixture.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == 1);
  const auto& instance = monoSets[0].instances()[0];
  ZC_EXPECT(instance.identity.isValid());
  ZC_EXPECT(instance.identityFrame.size() > 0);
  ZC_EXPECT(instance.body.blocks.size() >= 1);

  bool foundDemand = false;
  for (const auto& function : fixture.builtMir().functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::Call) continue;
      const auto& callee = block.terminator.callValue().callee;
      if (callee.kind() != mir::MirCallableIdentityKind::Instance ||
          callee.instanceValue() != instance.identity)
        continue;
      ZC_EXPECT(instance.callSiteSpan == block.terminator.sourceSpan());
      const auto demand = fixture.builtMir().sourceFiles().expand(block.terminator.sourceSpan());
      const auto published = monoSets[0].sourceFiles().expand(instance.callSiteSpan);
      ZC_EXPECT(published.source() == demand.source());
      foundDemand = true;
    }
  }
  ZC_EXPECT(foundDemand);

  // The canonical object symbol uses a stable frame across independent sessions.
  mir::MirPipelineFixture rebuilt(kIdentityProgram);
  const auto rebuiltMono = rebuilt.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(rebuiltMono.size() == 1 && rebuiltMono[0].instances().size() == 1);
  ZC_EXPECT(rebuiltMono[0].instances()[0].identityFrame.asPtr() == instance.identityFrame.asPtr());
}

namespace {

struct ResolvedUnit {
  const mir::MirFunction* caller;
  const mir::MirFunction* body;
  ir::InstanceId instance;
  zc::ArrayPtr<const uint8_t> frame;
};

// Finds every source caller whose entry Call edge names an Instance identity
// and resolves each edge to its verified instance body and identity frame.
zc::Maybe<zc::Vector<ResolvedUnit>> resolveInstanceCallUnits(
    const mir::MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  zc::Vector<ResolvedUnit> resolved;
  for (const auto& function : fixture.builtMir().functions()) {
    if (function.blocks.size() == 0 ||
        function.blocks[0].terminator.kind() != mir::MirTerminatorKind::Call) {
      continue;
    }
    const auto& edge = function.blocks[0].terminator.callValue();
    if (edge.callee.kind() != mir::MirCallableIdentityKind::Instance) { continue; }
    const auto instanceId = edge.callee.instanceValue();
    const mir::MirFunction* body = nullptr;
    zc::ArrayPtr<const uint8_t> frame;
    for (const auto& monoSet : session.getVerifiedMonoInstanceSets()) {
      for (const auto& instance : monoSet.instances()) {
        if (instance.identity == instanceId) {
          body = &instance.body;
          frame = instance.identityFrame.asPtr();
          break;
        }
      }
      if (body != nullptr) { break; }
    }
    if (body == nullptr) { return zc::none; }
    resolved.add(ResolvedUnit{&function, body, instanceId, frame});
  }
  if (resolved.size() == 0) { return zc::none; }
  return zc::mv(resolved);
}

void expectInstanceCallLowersAndValidates(zc::StringPtr program) {
  mir::MirPipelineFixture fixture(program);
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);

  auto resolved = resolveInstanceCallUnits(fixture);
  ZC_REQUIRE(resolved != zc::none);
  const auto& units = ZC_ASSERT_NONNULL(resolved);
  ZC_EXPECT(units.size() == 1);
  const auto& resolvedUnit = units[0];

  zc::Vector<lir::MonoCallUnit> lirUnits;
  lirUnits.add(lir::MonoCallUnit{resolvedUnit.caller, resolvedUnit.body,
                                 mir::MirCallableIdentity::instance(resolvedUnit.instance),
                                 resolvedUnit.frame});
  auto module =
      lir::MirToLirLowering::lowerMonomorphicCallModule(lirUnits.asPtr(), ZC_ASSERT_NONNULL(types));
  ZC_REQUIRE(module != zc::none);
  const auto lirModule = zc::mv(ZC_ASSERT_NONNULL(module));
  ZC_EXPECT(lirModule.functions().size() == 2);
  ZC_EXPECT(lirModule.functions()[1].symbolName().startsWith("zom.mono."));
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
}

}  // namespace

ZC_TEST("MonoSession.instanceCallLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kIdentityProgram);
}

ZC_TEST("MonoSession.initializerInstanceCallLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kIdentityInitializerProgram);
}

ZC_TEST("MonoSession.i64InstanceCallLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kIdentityI64Program);
}

ZC_TEST("MonoSession.genericArithmeticInstanceLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kAddProgram);
}

namespace {

// Lowers a multi-caller program through the joined N-unit slice and validates
// its presented [callers..., distinct instances...] module. Returns the lowered
// module for per-test structural assertions.
lir::Module expectJoinedPlanLowersAndValidates(zc::StringPtr program, size_t expectedCallerCount,
                                               size_t expectedMonoSetSize) {
  mir::MirPipelineFixture fixture(program);
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);

  const auto monoSets = session.getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == expectedMonoSetSize);

  auto resolved = resolveInstanceCallUnits(fixture);
  ZC_REQUIRE(resolved != zc::none);
  const auto& units = ZC_ASSERT_NONNULL(resolved);
  ZC_EXPECT(units.size() == expectedCallerCount);

  zc::Vector<lir::MonoCallUnit> lirUnits;
  for (size_t index = 0; index < units.size(); ++index) {
    lirUnits.add(lir::MonoCallUnit{units[index].caller, units[index].body,
                                   mir::MirCallableIdentity::instance(units[index].instance),
                                   units[index].frame});
  }
  auto module =
      lir::MirToLirLowering::lowerMonomorphicCallModule(lirUnits.asPtr(), ZC_ASSERT_NONNULL(types));
  ZC_REQUIRE(module != zc::none);
  auto lirModule = zc::mv(ZC_ASSERT_NONNULL(module));

  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  return zc::mv(lirModule);
}

}  // namespace

ZC_TEST("MonoSession.twoDistinctInstancesJoinOneModuleWithPositionalEdges") {
  auto module = expectJoinedPlanLowersAndValidates(kTwoDistinctInstancesProgram,
                                                   /*expectedCallerCount=*/2,
                                                   /*expectedMonoSetSize=*/2);
  // [entry caller, other caller, i32 instance, i64 instance].
  ZC_EXPECT(module.functions().size() == 4);
  ZC_EXPECT(module.functions()[0].symbolName() == "zom.module_init");
  ZC_EXPECT(module.functions()[1].symbolName() == "zom.standalone_1");
  ZC_EXPECT(module.functions()[2].symbolName().startsWith("zom.mono."));
  ZC_EXPECT(module.functions()[3].symbolName().startsWith("zom.mono."));
  ZC_EXPECT(module.functions()[2].symbolName() != module.functions()[3].symbolName());
  const auto& firstBlocks = module.functions()[0].blocks();
  const auto& secondBlocks = module.functions()[1].blocks();
  ZC_EXPECT(firstBlocks.size() == 2 && secondBlocks.size() == 2);
  ZC_EXPECT(firstBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(secondBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(firstBlocks[0].terminator().calleeIndex() == 2);
  ZC_EXPECT(secondBlocks[0].terminator().calleeIndex() == 3);
}

ZC_TEST("MonoSession.twoRootsShareOneEmittedInstanceBody") {
  auto module = expectJoinedPlanLowersAndValidates(kTwoRootsSharedInstanceProgram,
                                                   /*expectedCallerCount=*/2,
                                                   /*expectedMonoSetSize=*/1);
  // [entry caller, other caller, shared instance].
  ZC_EXPECT(module.functions().size() == 3);
  ZC_EXPECT(module.functions()[0].symbolName() == "zom.module_init");
  ZC_EXPECT(module.functions()[1].symbolName() == "zom.standalone_1");
  ZC_EXPECT(module.functions()[2].symbolName().startsWith("zom.mono."));
  const auto& firstBlocks = module.functions()[0].blocks();
  const auto& secondBlocks = module.functions()[1].blocks();
  ZC_EXPECT(firstBlocks.size() == 2 && secondBlocks.size() == 2);
  ZC_EXPECT(firstBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(secondBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(firstBlocks[0].terminator().calleeIndex() == 2);
  ZC_EXPECT(secondBlocks[0].terminator().calleeIndex() == 2);
}

}  // namespace zomlang::compiler::mono
