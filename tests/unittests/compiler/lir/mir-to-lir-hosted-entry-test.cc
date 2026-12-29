// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/basic/crypto/sha256.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mono/instance-set.h"
#include "compiler/ownership/overlay/drop-elaborated-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/core/encoding.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

ValueType integer(IntegerBitWidth width) { return ZC_REQUIRE_NONNULL(ValueType::integer(width)); }

zc::Vector<NativeDropAction> nativeDropActions(const driver::CompilerSession& session) {
  using ownership::DropDischargeKind;
  using ownership::LogicalDropBuiltinAction;
  using ownership::LogicalDropDeclaredAction;
  using ownership::MirPointKind;
  zc::Vector<NativeDropAction> actions;
  for (const auto& module : session.getVerifiedExecutableMirModules()) {
    for (const auto& drop : module.discharges()) {
      if (!drop.nativeDrop) continue;
      const bool overwrite = drop.kind == DropDischargeKind::OverwriteDrop;
      ZC_REQUIRE(overwrite || drop.kind == DropDischargeKind::LogicalDrop);
      const auto kind = overwrite ? NativeDropKind::Overwrite : NativeDropKind::Logical;
      const auto& point = drop.event.location.point;
      const bool statement = point.kind() == MirPointKind::BeforeStatement;
      ZC_REQUIRE(statement ||
                 point.kind() == (overwrite ? MirPointKind::BeforeTerminator : MirPointKind::Exit));
      const auto block =
          statement ? point.beforeStatementValue().block
                    : (overwrite ? point.beforeTerminatorValue().block : point.exitValue().block);
      zc::Maybe<uint32_t> beforeStatement;
      if (statement) beforeStatement = point.beforeStatementValue().ordinal;
      for (const auto& component : drop.components) {
        ZC_IF_SOME(action, component.action) {
          NativeDropTarget target;
          if (action.is<LogicalDropDeclaredAction>()) {
            target = NativeDeclaredDrop{action.get<LogicalDropDeclaredAction>().deinitializer};
          } else {
            ZC_REQUIRE(action.is<LogicalDropBuiltinAction>());
            target = NativeBuiltinDrop{action.get<LogicalDropBuiltinAction>().ownerType};
          }
          actions.add(NativeDropAction{kind, drop.event.location.owner, block, beforeStatement,
                                       component.place.place, zc::mv(target),
                                       drop.mode == ownership::facts::DropPlanMode::Open});
        }
      }
    }
  }
  return actions;
}

LoweringResult lowerWithDrops(const mir::MirPipelineFixture& fixture,
                              zc::ArrayPtr<const NativeDropAction> drops,
                              bool includeIdentity = true, bool withProvenance = true,
                              zc::ArrayPtr<const mir::MirGlobalDeclaration> globalsOverride = {}) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  zc::Maybe<const checker::CheckerIdentityAuthority&> identityView;
  if (includeIdentity) identityView = ZC_REQUIRE_NONNULL(identities);
  zc::Vector<InstanceBody> instances;
  for (const auto& set : session.getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      instances.add(InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
    }
  }
  auto target = target::CanonicalTargetSpec::from(
      "x86_64-unknown-linux-gnu"_zc, "e-p:64:64"_zc, "generic"_zc, {}, "gnu"_zc,
      target::BackendPanicStrategy::Abort, target::ObjectFormat::Elf);
  ZC_REQUIRE(target != zc::none);
  PanicSource panicSource;
  if (withProvenance) {
    panicSource.name = "main.zom"_zc;
    panicSource.text = zc::arrayPtr(fixture.sourceText().begin(), fixture.sourceText().size());
  }
  const auto globals = globalsOverride.size() == 0 ? fixture.builtMir().globals() : globalsOverride;
  return MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), ZC_REQUIRE_NONNULL(target),
      instances.asPtr(),
      LoweringMetadata{session.getVerifiedSignatureFacts(), identityView,
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews(), drops,
                       panicSource},
      globals);
}

LoweringResult lowerSource(const mir::MirPipelineFixture& fixture, bool includeIdentity = true,
                           bool withProvenance = true) {
  const auto drops = nativeDropActions(fixture.sessionRef());
  return lowerWithDrops(fixture, drops.asPtr(), includeIdentity, withProvenance);
}

mir::MirGlobalDeclaration cloneGlobal(const mir::MirGlobalDeclaration& source) {
  return {source.definition,
          source.definitionKind,
          source.mutability,
          source.type,
          source.constantValue.clone(),
          {},
          source.sourceOrdinal,
          source.linkage,
          source.visibility};
}

LoweringResult lowerGlobals(const mir::MirPipelineFixture& fixture,
                            zc::ArrayPtr<const mir::MirGlobalDeclaration> globals,
                            bool includeIdentity = true) {
  const auto drops = nativeDropActions(fixture.sessionRef());
  return lowerWithDrops(fixture, drops.asPtr(), includeIdentity, true, globals);
}

Module requireModule(LoweringResult&& result) {
  if (result.is<UnsupportedFeature>())
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr());
  auto module = zc::mv(result.get<Module>());
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

const Function& sourceFunction(const mir::MirPipelineFixture& fixture, const Module& module,
                               zc::StringPtr name) {
  auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  for (const auto& function : module.functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner())) {
      if (definition.record().name() == name) return function;
    }
  }
  ZC_FAIL_REQUIRE("missing lowered function", name);
}

const Terminator& ending(const Function& function, TerminatorKind kind) {
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == kind) return block.terminator();
  }
  ZC_FAIL_REQUIRE("missing lowered terminator");
}

zc::String expectedGlobalSymbol(const mir::MirPipelineFixture& fixture,
                                identity::DefId definition) {
  auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  auto found = ZC_REQUIRE_NONNULL(identities).definition(definition);
  ZC_REQUIRE(found != zc::none);
  const auto key = ZC_REQUIRE_NONNULL(found).key().encode();
  zc::Vector<uint8_t> preimage;
  preimage.addAll("zom.global"_zc.asBytes());
  preimage.add(0x00);
  preimage.addAll(key.asPtr());
  auto digest = identity::sha256(preimage.asPtr());
  ZC_REQUIRE(digest != zc::none);
  auto hex = zc::encodeHex(ZC_REQUIRE_NONNULL(digest).bytes());
  return zc::str("zom.global."_zc, hex.asPtr());
}

bool isZomGlobalSymbol(zc::StringPtr symbol) {
  constexpr auto prefix = "zom.global."_zc;
  if (!symbol.startsWith(prefix) || symbol.size() != prefix.size() + 64) return false;
  for (size_t index = prefix.size(); index < symbol.size(); ++index) {
    const char character = symbol[index];
    if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool hasFunctionOwnedBy(const mir::MirPipelineFixture& fixture, const Module& module,
                        zc::StringPtr name) {
  auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  for (const auto& function : module.functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner())) {
      if (definition.record().name() == name) return true;
    }
  }
  return false;
}

uint32_t functionIndex(const Module& module, identity::DefId owner) {
  const auto functions = module.functions();
  for (uint32_t index = 0; index < functions.size(); ++index) {
    if (functions[index].owner() == owner) return index;
  }
  ZC_FAIL_REQUIRE("missing lowered identity");
}

ZC_TEST("Hosted main entries keep argc, argv, and envp in LIR") {
  {
    const mir::MirPipelineFixture fixture(R"zom(
fn main(argc: i32, argv: *const *const u8, envp: *const *const u8) -> i32 { return argc; }
)zom"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const Function* entry = nullptr;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) entry = &function;
    }
    ZC_REQUIRE(entry != nullptr);
    ZC_REQUIRE(entry->parameters().size() == 3u);
    ZC_EXPECT(entry->parameters()[0].carrier() == integer(IntegerBitWidth::Bit32));
    ZC_EXPECT(entry->parameters()[1].carrier() == ValueType::pointer(0));
    ZC_EXPECT(entry->parameters()[2].carrier() == ValueType::pointer(0));
    ZC_EXPECT(entry->returnCarrier() == integer(IntegerBitWidth::Bit32));
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
fn main(argc: i32, argv: *const *const u8, envp: *const *const u8) -> () { return (); }
)zom"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const Function* wrapper = nullptr;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) wrapper = &function;
    }
    ZC_REQUIRE(wrapper != nullptr);
    ZC_REQUIRE(wrapper->parameters().size() == 3u);
    ZC_EXPECT(wrapper->parameters()[0].carrier() == integer(IntegerBitWidth::Bit32));
    ZC_EXPECT(wrapper->parameters()[1].carrier() == ValueType::pointer(0));
    ZC_EXPECT(wrapper->parameters()[2].carrier() == ValueType::pointer(0));
    ZC_REQUIRE(wrapper->blocks().size() == 2u);
    const auto& call = wrapper->blocks()[0].terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_REQUIRE(call.callArguments().size() == 3u);
    for (uint32_t i = 0; i < 3u; ++i) {
      ZC_EXPECT(!call.callArguments()[i].isConstant());
      ZC_EXPECT(call.callArguments()[i].localOrdinal() == i + 1);
    }
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
struct Failure {}
fn main(argc: i32, argv: *const *const u8, envp: *const *const u8) -> () raises Failure { return (); }
)zom"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const Function* wrapper = nullptr;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) wrapper = &function;
    }
    ZC_REQUIRE(wrapper != nullptr);
    ZC_REQUIRE(wrapper->parameters().size() == 3u);
    ZC_REQUIRE(wrapper->blocks().size() == 4u);
    const auto& call = wrapper->blocks()[0].terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_REQUIRE(call.callArguments().size() == 3u);
    ZC_EXPECT(call.callArguments()[0].localOrdinal() == 1);
    ZC_EXPECT(call.callArguments()[1].localOrdinal() == 2);
    ZC_EXPECT(call.callArguments()[2].localOrdinal() == 3);
  }
}

ZC_TEST("Hosted main entries reject unsupported signatures") {
  const mir::MirPipelineFixture fixture(R"zom(
fn main(argc: i64, argv: *const *const u8, envp: *const *const u8) -> i32 { return 0; }
fn entry(argc: i32, argv: *const *const u32, envp: *const *const u8) -> i32 { return 0; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  bool hasEntry = false;
  for (const auto& function : module.functions()) {
    if (function.symbolName() == "zom.module_init"_zc) hasEntry = true;
  }
  ZC_EXPECT(!hasEntry);
}

ZC_TEST("Invalid named entries block zero-argument helper fallback in either function order") {
  const char* sources[] = {
      R"zom(
fn helper() -> i32 { return 7; }
fn main(argc: i64, argv: *const *const u8, envp: *const *const u8) -> i32 { return 9; }
)zom",
      R"zom(
fn main(argc: i64, argv: *const *const u8, envp: *const *const u8) -> i32 { return 9; }
fn helper() -> i32 { return 7; }
)zom",
  };
  for (const char* source : sources) {
    const zc::StringPtr sourceText(source);
    const mir::MirPipelineFixture fixture(sourceText);
    const auto module = requireModule(lowerSource(fixture));
    bool hasEntry = false;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) hasEntry = true;
    }
    ZC_EXPECT(!hasEntry);
    const auto& helper = sourceFunction(fixture, module, "helper"_zc);
    ZC_EXPECT(helper.symbolName() != "zom.module_init"_zc);
  }
}

ZC_TEST("Referenced invalid named entry blocks zero-argument helper fallback") {
  const mir::MirPipelineFixture fixture(R"zom(
fn helper() -> i32 { return 7; }
fn main(n: i64) -> i32 { return 9; }
fn probe(n: i64) -> i32 { return main(n); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  bool hasEntry = false;
  for (const auto& function : module.functions()) {
    if (function.symbolName() == "zom.module_init"_zc) hasEntry = true;
  }
  ZC_EXPECT(!hasEntry);
  const auto& helper = sourceFunction(fixture, module, "helper"_zc);
  ZC_EXPECT(helper.symbolName() != "zom.module_init"_zc);
  const auto& main = sourceFunction(fixture, module, "main"_zc);
  const auto& probe = sourceFunction(fixture, module, "probe"_zc);
  const auto& call = ending(probe, TerminatorKind::Call);
  ZC_EXPECT(call.calleeIndex() == functionIndex(module, main.owner()));
}

ZC_TEST("Referenced valid named entry remains the selected entry") {
  const mir::MirPipelineFixture fixture(R"zom(
fn helper() -> i32 { return 7; }
fn main() -> i32 { return 9; }
fn probe() -> i32 { return main(); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& main = sourceFunction(fixture, module, "main"_zc);
  const auto& helper = sourceFunction(fixture, module, "helper"_zc);
  ZC_EXPECT(main.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(helper.symbolName() != "zom.module_init"_zc);
}

ZC_TEST("Zero-argument helper remains fallback without an explicit named entry") {
  const mir::MirPipelineFixture fixture("fn helper() -> i32 { return 5; }"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& helper = sourceFunction(fixture, module, "helper"_zc);
  ZC_EXPECT(helper.symbolName() == "zom.module_init"_zc);
  ZC_REQUIRE(module.functions().size() == 1u);
  const auto& returned = ending(helper, TerminatorKind::ReturnInteger);
  ZC_EXPECT(returned.returnIntegerValue().bits() == 5);
}

ZC_TEST("Valid named main takes priority over a zero-argument helper") {
  const mir::MirPipelineFixture fixture(R"zom(
fn helper() -> i32 { return 7; }
fn main(argc: i32, argv: *const *const u8, envp: *const *const u8) -> i32 { return argc; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& main = sourceFunction(fixture, module, "main"_zc);
  const auto& helper = sourceFunction(fixture, module, "helper"_zc);
  ZC_EXPECT(main.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(helper.symbolName() != "zom.module_init"_zc);
  ZC_REQUIRE(main.parameters().size() == 3u);
}

ZC_TEST("Read-only module bindings do not shadow a named main or entry") {
  struct Case final {
    const char* source;
    const char* selectedName;
  };
  const Case cases[] = {
      {R"zom(
let seed = 1;
fn main() -> i32 { return 42; }
)zom",
       "main"},
      {R"zom(
fn main() -> i32 { return 42; }
let seed = 1;
)zom",
       "main"},
      {R"zom(
let seed = 1;
fn entry() -> i32 { return 42; }
)zom",
       "entry"},
      {R"zom(
fn entry() -> i32 { return 42; }
let seed = 1;
)zom",
       "entry"},
  };
  for (const auto& item : cases) {
    const zc::StringPtr sourceText(item.source);
    const mir::MirPipelineFixture fixture(sourceText);
    const auto module = requireModule(lowerSource(fixture));
    const zc::StringPtr selectedName(item.selectedName);
    const auto& selected = sourceFunction(fixture, module, selectedName);
    ZC_EXPECT(selected.symbolName() == "zom.module_init"_zc);
    ZC_EXPECT(module.functions().size() == 1u);
    ZC_REQUIRE(module.globals().size() == 1u);
    const auto& global = module.globals()[0];
    ZC_EXPECT(global.isSourceBinding());
    ZC_EXPECT(isZomGlobalSymbol(global.symbol()));
    ZC_EXPECT(global.symbol() == expectedGlobalSymbol(fixture, global.definition()));
    ZC_EXPECT(global.storageClass() == GlobalStorageClass::ReadOnly);
    ZC_EXPECT(global.linkage() == GlobalLinkage::Internal);
    ZC_EXPECT(global.visibility() == GlobalVisibility::Module);
    ZC_EXPECT(!global.isZeroSizedSentinel());
    ZC_EXPECT(global.sizeBytes() == 4u);
    ZC_EXPECT(global.alignmentBytes() == 4u);
    ZC_REQUIRE(global.value().isConstant());
    ZC_EXPECT(global.value().constantValue().bits() == 1u);
  }
}

ZC_TEST("Only storage-backed immutable lets emit data beside a named main") {
  const mir::MirPipelineFixture fixture(R"zom(
let first = 1;
const second: i32 = 2;
fn main() -> i32 { return 42; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& main = sourceFunction(fixture, module, "main"_zc);
  ZC_EXPECT(main.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(module.functions().size() == 1u);
  ZC_EXPECT(!hasFunctionOwnedBy(fixture, module, "first"_zc));
  ZC_EXPECT(!hasFunctionOwnedBy(fixture, module, "second"_zc));
  ZC_REQUIRE(module.globals().size() == 1u);
  const auto& global = module.globals()[0];
  ZC_EXPECT(global.isSourceBinding());
  ZC_EXPECT(isZomGlobalSymbol(global.symbol()));
  ZC_REQUIRE(global.value().isConstant());
  ZC_EXPECT(global.value().constantValue().bits() == 1u);
}

ZC_TEST("Invalid named entries block global fallback in either function order") {
  const char* sources[] = {
      R"zom(
let seed = 1;
fn main(argc: i64) -> i32 { return 9; }
)zom",
      R"zom(
fn main(argc: i64) -> i32 { return 9; }
let seed = 1;
)zom",
  };
  for (const char* source : sources) {
    const zc::StringPtr sourceText(source);
    const mir::MirPipelineFixture fixture(sourceText);
    const auto module = requireModule(lowerSource(fixture));
    for (const auto& function : module.functions()) {
      ZC_EXPECT(function.symbolName() != "zom.module_init"_zc);
    }
    ZC_EXPECT(!hasFunctionOwnedBy(fixture, module, "seed"_zc));
    ZC_REQUIRE(module.globals().size() == 1u);
    ZC_EXPECT(module.globals()[0].isSourceBinding());
    ZC_EXPECT(isZomGlobalSymbol(module.globals()[0].symbol()));
  }
}

ZC_TEST("Immutable let binding remains the fallback ahead of a zero-argument helper") {
  const mir::MirPipelineFixture fixture(R"zom(
let seed = 1;
fn helper() -> i32 { return 7; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& fallback = sourceFunction(fixture, module, "seed"_zc);
  const auto& helper = sourceFunction(fixture, module, "helper"_zc);
  ZC_EXPECT(fallback.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(helper.symbolName() != "zom.module_init"_zc);
  ZC_REQUIRE(module.globals().size() == 1u);
  const auto& global = module.globals()[0];
  ZC_EXPECT(global.isSourceBinding());
  ZC_REQUIRE(fallback.locals().size() == 1u);
  ZC_EXPECT(fallback.locals()[0].carrier() == integer(IntegerBitWidth::Bit32));
  ZC_REQUIRE(fallback.blocks().size() == 1u);
  ZC_REQUIRE(fallback.blocks()[0].statements().size() == 1u);
  const auto& load = fallback.blocks()[0].statements()[0];
  ZC_EXPECT(load.kind() == StatementKind::GlobalLoad);
  ZC_EXPECT(load.globalOrdinal() == global.ordinal());
  ZC_EXPECT(ending(fallback, TerminatorKind::ReturnLocal).returnLocalOrdinal() == 1u);
}

ZC_TEST("Const fallback materializes its constant without global storage") {
  const mir::MirPipelineFixture fixture("const seed: i64 = 42;"_zc);
  const auto module = requireModule(lowerSource(fixture));
  ZC_EXPECT(module.globals().size() == 0u);
  const auto& fallback = sourceFunction(fixture, module, "seed"_zc);
  ZC_EXPECT(fallback.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(fallback.returnCarrier() == integer(IntegerBitWidth::Bit64));
  ZC_REQUIRE(fallback.locals().size() == 0u);
  ZC_REQUIRE(fallback.blocks().size() == 1u);
  ZC_EXPECT(fallback.blocks()[0].statements().size() == 0u);
  const auto& returned = ending(fallback, TerminatorKind::ReturnInteger);
  ZC_EXPECT(returned.returnIntegerValue().bits() == 42u);
}

ZC_TEST("Eligible fallback selection follows source ordinal, not identity order") {
  const mir::MirPipelineFixture fixture(R"zom(
let zeta: i64 = 9;
let alpha: i32 = 1;
fn helper() -> i32 { return 3; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& fallback = sourceFunction(fixture, module, "zeta"_zc);
  const auto& helper = sourceFunction(fixture, module, "helper"_zc);
  ZC_EXPECT(fallback.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(helper.symbolName() != "zom.module_init"_zc);
  ZC_EXPECT(fallback.returnCarrier() == integer(IntegerBitWidth::Bit64));
  ZC_REQUIRE(module.globals().size() == 2u);
  const auto& load = fallback.blocks()[0].statements()[0];
  ZC_REQUIRE(load.kind() == StatementKind::GlobalLoad);
  const auto& selectedGlobal = module.globals()[load.globalOrdinal() - 1];
  ZC_EXPECT(selectedGlobal.value().constantValue().bits() == 9u);
}

ZC_TEST("String binding fallback loads its global slot and returns success status") {
  const mir::MirPipelineFixture fixture("let message: str = \"hello\";"_zc);
  const auto module = requireModule(lowerSource(fixture));
  ZC_REQUIRE(module.globals().size() == 1u);
  const auto& global = module.globals()[0];
  ZC_EXPECT(global.isSourceBinding());
  ZC_EXPECT(global.value().isStringConstant());
  ZC_EXPECT(global.sizeBytes() == 8u);
  ZC_REQUIRE(module.functions().size() == 1u);
  const auto& fallback = module.functions()[0];
  ZC_EXPECT(fallback.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(fallback.returnCarrier() == integer(IntegerBitWidth::Bit32));
  ZC_REQUIRE(fallback.locals().size() == 1u);
  ZC_EXPECT(fallback.locals()[0].carrier() == ValueType::pointer(0));
  ZC_REQUIRE(fallback.blocks()[0].statements().size() == 1u);
  ZC_EXPECT(fallback.blocks()[0].statements()[0].kind() == StatementKind::GlobalLoad);
  ZC_EXPECT(fallback.blocks()[0].statements()[0].globalOrdinal() == global.ordinal());
  const auto& returned = ending(fallback, TerminatorKind::ReturnInteger);
  ZC_EXPECT(returned.returnIntegerValue().bits() == 0u);
}

ZC_TEST("Zero-sized immutable lets emit a sentinel only when address-taken") {
  {
    const mir::MirPipelineFixture fixture(R"zom(
struct Empty {}
let empty: Empty = Empty {};
fn read_addr() -> i32 {
  let reference = &empty;
  return 0;
}
)zom"_zc);
    const auto module = requireModule(lowerSource(fixture));
    ZC_REQUIRE(module.globals().size() == 1u);
    const auto& sentinel = module.globals()[0];
    ZC_EXPECT(sentinel.isSourceBinding());
    ZC_EXPECT(sentinel.isZeroSizedSentinel());
    ZC_EXPECT(sentinel.storageClass() == GlobalStorageClass::ReadOnly);
    ZC_EXPECT(sentinel.sizeBytes() == 1u);
    ZC_EXPECT(sentinel.alignmentBytes() == 1u);
    ZC_EXPECT(isZomGlobalSymbol(sentinel.symbol()));
    const auto& read = sourceFunction(fixture, module, "read_addr"_zc);
    bool sawAddress = false;
    for (const auto& block : read.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() != StatementKind::GlobalAddr) continue;
        sawAddress = true;
        ZC_EXPECT(statement.globalOrdinal() == sentinel.ordinal());
      }
      for (const auto& statement : block.statements()) {
        ZC_EXPECT(statement.kind() != StatementKind::GlobalLoad);
      }
    }
    ZC_EXPECT(sawAddress);
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
struct Empty {}
let empty: Empty = Empty {};
fn observe() -> i32 {
  let value = empty;
  return 0;
}
)zom"_zc);
    const auto module = requireModule(lowerSource(fixture));
    ZC_EXPECT(module.globals().size() == 0u);
    const auto& observe = sourceFunction(fixture, module, "observe"_zc);
    for (const auto& block : observe.blocks()) {
      for (const auto& statement : block.statements()) {
        ZC_EXPECT(statement.kind() != StatementKind::GlobalAddr);
        ZC_EXPECT(statement.kind() != StatementKind::GlobalLoad);
      }
    }
    ZC_REQUIRE(module.functions().size() == 2u);
    const auto& fallback = sourceFunction(fixture, module, "empty"_zc);
    ZC_EXPECT(fallback.symbolName() == "zom.module_init"_zc);
    ZC_EXPECT(fallback.returnCarrier() == integer(IntegerBitWidth::Bit32));
    ZC_EXPECT(ending(fallback, TerminatorKind::ReturnInteger).returnIntegerValue().bits() == 0u);
  }
}

ZC_TEST("Global field and index projections lower to offset addresses") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Pair { a: i32, b: i32 }
let pair: Pair = Pair { a: 1, b: 2 };
let values: [i32; 3] = [10, 20, 30];
fn addresses(index: u64) -> i32 {
  let first = &pair.b;
  let second = &values[index];
  return 0;
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  ZC_REQUIRE(module.globals().size() == 2u);
  const auto& pairGlobal = module.globals()[0];
  ZC_EXPECT(pairGlobal.sizeBytes() == 8u);
  ZC_EXPECT(pairGlobal.alignmentBytes() == 4u);
  ZC_REQUIRE(pairGlobal.value().isAggregateConstant());
  ZC_EXPECT(pairGlobal.value().aggregateConstantValue().fields().size() == 2u);
  const auto& arrayGlobal = module.globals()[1];
  ZC_EXPECT(arrayGlobal.sizeBytes() == 12u);
  ZC_EXPECT(arrayGlobal.alignmentBytes() == 4u);
  ZC_REQUIRE(arrayGlobal.value().isAggregateConstant());
  ZC_EXPECT(arrayGlobal.value().aggregateConstantValue().fields().size() == 3u);
  const auto& addresses = sourceFunction(fixture, module, "addresses"_zc);
  size_t globalAddresses = 0;
  size_t offsetAddresses = 0;
  bool sawPairOffset = false;
  bool sawArrayBounds = false;
  for (const auto& block : addresses.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::GlobalAddr) ++globalAddresses;
      if (statement.kind() != StatementKind::OffsetAddress) continue;
      ++offsetAddresses;
      if (statement.fieldOffsetBytes() == 1u && statement.right().isConstant() &&
          statement.right().constantValue().bits() == 4u) {
        sawPairOffset = true;
      }
      if (statement.fieldOffsetBytes() == 4u && statement.addressIndexUpperBound() == 3u) {
        sawArrayBounds = true;
      }
    }
  }
  ZC_EXPECT(globalAddresses == 2u);
  ZC_EXPECT(offsetAddresses == 2u);
  ZC_EXPECT(sawPairOffset);
  ZC_EXPECT(sawArrayBounds);
}

ZC_TEST("Entry takes priority over main in either function order") {
  const char* sources[] = {
      R"zom(
fn main() -> i32 { return 3; }
fn entry() -> i32 { return 4; }
)zom",
      R"zom(
fn entry() -> i32 { return 4; }
fn main() -> i32 { return 3; }
)zom",
  };
  for (const char* source : sources) {
    const zc::StringPtr sourceText(source);
    const mir::MirPipelineFixture fixture(sourceText);
    const auto module = requireModule(lowerSource(fixture));
    const auto& entry = sourceFunction(fixture, module, "entry"_zc);
    const auto& main = sourceFunction(fixture, module, "main"_zc);
    ZC_EXPECT(entry.symbolName() == "zom.module_init"_zc);
    ZC_EXPECT(main.symbolName() != "zom.module_init"_zc);
    ZC_REQUIRE(module.functions().size() == 2u);
  }
}

ZC_TEST("Invalid module global declarations fail closed in LIR lowering") {
  const mir::MirPipelineFixture fixture("let seed: i32 = 1;"_zc);
  const auto& original = fixture.builtMir().globals()[0];
  {
    auto global = cloneGlobal(original);
    global.sourceOrdinal = 3;
    zc::Vector<mir::MirGlobalDeclaration> globals;
    globals.add(zc::mv(global));
    ZC_EXPECT(lowerGlobals(fixture, globals.asPtr()).is<InvalidMir>());
  }
  {
    auto global = cloneGlobal(original);
    global.definition = identity::DefId{};
    zc::Vector<mir::MirGlobalDeclaration> globals;
    globals.add(zc::mv(global));
    ZC_EXPECT(lowerGlobals(fixture, globals.asPtr()).is<InvalidMir>());
  }
  {
    auto first = cloneGlobal(original);
    auto second = cloneGlobal(original);
    second.sourceOrdinal = 1;
    zc::Vector<mir::MirGlobalDeclaration> globals;
    globals.add(zc::mv(first));
    globals.add(zc::mv(second));
    ZC_EXPECT(lowerGlobals(fixture, globals.asPtr()).is<InvalidMir>());
  }
  {
    auto global = cloneGlobal(original);
    global.mutability = type::semantic::Mutability::Mutable;
    zc::Vector<mir::MirGlobalDeclaration> globals;
    globals.add(zc::mv(global));
    ZC_EXPECT(lowerGlobals(fixture, globals.asPtr()).is<UnsupportedFeature>());
  }
  {
    auto global = cloneGlobal(original);
    global.definitionKind = identity::DefinitionKind::Function;
    zc::Vector<mir::MirGlobalDeclaration> globals;
    globals.add(zc::mv(global));
    ZC_EXPECT(lowerGlobals(fixture, globals.asPtr()).is<UnsupportedFeature>());
  }
  {
    auto global = cloneGlobal(original);
    global.type = identity::SemanticTypeId{};
    zc::Vector<mir::MirGlobalDeclaration> globals;
    globals.add(zc::mv(global));
    ZC_EXPECT(lowerGlobals(fixture, globals.asPtr()).is<UnsupportedFeature>());
  }
  {
    auto global = cloneGlobal(original);
    global.visibility = mir::MirGlobalVisibility::External;
    zc::Vector<mir::MirGlobalDeclaration> globals;
    globals.add(zc::mv(global));
    ZC_EXPECT(lowerGlobals(fixture, globals.asPtr()).is<InvalidMir>());
  }
  { ZC_EXPECT(lowerGlobals(fixture, fixture.builtMir().globals(), false).is<InvalidMir>()); }
}

ZC_TEST("Const string fallback materializes a pointer constant") {
  const mir::MirPipelineFixture fixture("const message: str = \"hello\";"_zc);
  const auto module = requireModule(lowerSource(fixture));
  ZC_EXPECT(module.globals().size() == 0u);
  const auto& fallback = sourceFunction(fixture, module, "message"_zc);
  ZC_EXPECT(fallback.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(fallback.returnCarrier() == integer(IntegerBitWidth::Bit32));
  ZC_REQUIRE(fallback.blocks().size() == 1u);
  const auto statements = fallback.blocks()[0].statements();
  ZC_REQUIRE(statements.size() == 1u);
  ZC_EXPECT(statements[0].kind() == StatementKind::Assign);
  ZC_EXPECT(ending(fallback, TerminatorKind::ReturnInteger).returnIntegerValue().bits() == 0u);
}

}  // namespace
}  // namespace zomlang::compiler::lir
