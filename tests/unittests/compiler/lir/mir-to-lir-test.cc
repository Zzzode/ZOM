// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/lir/mir-to-lir.h"

#include "compiler/ir/instance-identity.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mono/instance-set.h"
#include "compiler/ownership/overlay/drop-elaborated-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

ValueType integer(IntegerBitWidth width) { return ZC_REQUIRE_NONNULL(ValueType::integer(width)); }

zc::Vector<NativeDropAction> nativeDropActions(const driver::CompilerSession& session) {
  using ownership::DropDischargeKind;
  using ownership::LogicalDropBuiltinAction;
  using ownership::LogicalDropDeclaredAction;
  using ownership::LogicalDropDynamicAction;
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
          } else if (action.is<LogicalDropBuiltinAction>()) {
            target = NativeBuiltinDrop{action.get<LogicalDropBuiltinAction>().ownerType};
          } else {
            ZC_REQUIRE(action.is<LogicalDropDynamicAction>());
            target = NativeDynamicDrop{action.get<LogicalDropDynamicAction>().existentialType};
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

struct LoweringTestConfig final {
  bool emitTrace = false;
  bool injectPanic = false;
  uint32_t panicOrdinal = 0;
  zc::ArrayPtr<const ModuleInitializationTarget> order = {};
  bool synthesizeProcessEntry = true;
};

LoweringResult lowerWithDrops(const mir::MirPipelineFixture& fixture,
                              zc::ArrayPtr<const NativeDropAction> drops,
                              bool includeIdentity = true, bool withProvenance = true,
                              const LoweringTestConfig& config = {}) {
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
  LoweringMetadata metadata{
      session.getVerifiedSignatureFacts(), identityView, session.getFrozenCoherenceView(),
      session.getImportedSignatureViews(), drops,        panicSource};
  for (const auto& global : fixture.builtMir().globals()) {
    if (global.runtimeInitialized && global.constantValue == zc::none) {
      metadata.authority.requester = fixture.builtMir().module();
      break;
    }
  }
  metadata.synthesizeProcessEntry = config.synthesizeProcessEntry;
  metadata.moduleInitializationOrder = config.order;
  metadata.emitInitializationTrace = config.emitTrace;
  metadata.injectInitializationPanic = config.injectPanic;
  metadata.initializationPanicSourceOrdinal = config.panicOrdinal;
  return MirToLirLowering::lowerModule(fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types),
                                       ZC_REQUIRE_NONNULL(target), instances.asPtr(),
                                       zc::mv(metadata), fixture.builtMir().globals());
}

LoweringResult lowerSource(const mir::MirPipelineFixture& fixture, bool includeIdentity = true,
                           bool withProvenance = true, const LoweringTestConfig& config = {}) {
  const auto drops = nativeDropActions(fixture.sessionRef());
  return lowerWithDrops(fixture, drops.asPtr(), includeIdentity, withProvenance, config);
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

const Statement& operation(const Function& function, StatementKind kind) {
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == kind) return statement;
    }
  }
  ZC_FAIL_REQUIRE("missing lowered statement");
}

uint32_t functionIndex(const Module& module, identity::DefId owner) {
  const auto functions = module.functions();
  for (uint32_t index = 0; index < functions.size(); ++index) {
    if (functions[index].owner() == owner) return index;
  }
  ZC_FAIL_REQUIRE("missing lowered identity");
}

identity::DefId definitionOfKind(const mir::MirPipelineFixture& fixture,
                                 identity::DefinitionKind kind) {
  for (const auto& source : fixture.builtMir().functions()) {
    if (source.sourceDefinitionKind == kind) return source.owner;
  }
  ZC_FAIL_REQUIRE("missing MIR definition kind");
}

bool writesFlag(const BasicBlock& block, uint32_t flag, uint64_t value) {
  for (const auto& statement : block.statements()) {
    if (statement.kind() != StatementKind::Assign || statement.destinationOrdinal() != flag ||
        !statement.value().isConstant()) {
      continue;
    }
    const auto& constant = statement.value().constantValue();
    if (constant.carrier() == integer(IntegerBitWidth::Bit1) && constant.bits() == value)
      return true;
  }
  return false;
}

const Local& bodyLocal(const Function& function, uint32_t ordinal) {
  ZC_REQUIRE(ordinal > function.parameters().size());
  const auto index = ordinal - function.parameters().size() - 1;
  ZC_REQUIRE(index < function.locals().size());
  return function.locals()[index];
}

ZC_TEST("Ownership and LIR clean a discarded call result before an implicit Unit return") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() {} }
impl !Copy for Parcel;
fn make(value: i32) -> Parcel { return Parcel { value: value }; }
fn discard(value: i32) {
  make(value);
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& discard = sourceFunction(fixture, module, "discard"_zc);
  const auto& make = sourceFunction(fixture, module, "make"_zc);
  const auto destructor = definitionOfKind(fixture, identity::DefinitionKind::Destructor);
  size_t ownershipDrops = 0;
  for (const auto& action : nativeDropActions(fixture.sessionRef())) {
    if (action.owner != discard.owner()) continue;
    ZC_REQUIRE(action.target.is<NativeDeclaredDrop>());
    ZC_EXPECT(action.target.get<NativeDeclaredDrop>().deinitializer == destructor);
    ZC_EXPECT(action.beforeStatement != zc::none);
    ZC_EXPECT(!action.conditional);
    ++ownershipDrops;
  }
  ZC_EXPECT(ownershipDrops == 1);

  const auto makeIndex = functionIndex(module, make.owner());
  const auto destructorIndex = functionIndex(module, destructor);
  size_t resultCalls = 0;
  size_t destructorCalls = 0;
  for (const auto& block : discard.blocks()) {
    const auto& call = block.terminator();
    if (call.kind() != TerminatorKind::Call) continue;
    if (call.calleeIndex() == makeIndex) {
      ZC_EXPECT(call.hasCallDestination());
      ++resultCalls;
    }
    if (call.calleeIndex() == destructorIndex) {
      ZC_EXPECT(!call.hasCallDestination());
      ++destructorCalls;
    }
  }
  ZC_EXPECT(resultCalls == 1);
  ZC_EXPECT(destructorCalls == 1);
  ZC_EXPECT(discard.returnCarrier() == ValueType::unit());
  ZC_EXPECT(ending(discard, TerminatorKind::ReturnVoid).kind() == TerminatorKind::ReturnVoid);
}

ZC_TEST("A consuming closure transfers its tuple and branches around each moved field's drop") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn consume(parcel: Parcel) -> i32 { return parcel.value; }
fn deliver(preferFirst: bool) -> i32 {
  let first = Parcel { value: 20 };
  let second = Parcel { value: 22 };
  let close = fn(useFirst: bool) -> i32 {
    mut result: i32 = 0;
    if (useFirst) {
      let transferred = consume(first);
      result = transferred;
    } else {
      result = consume(second);
    }
    return result;
  };
  return close(preferFirst);
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto closureIndex =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Closure));
  const auto destructorIndex =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  const auto& closure = module.functions()[closureIndex];
  ZC_REQUIRE(closure.parameters().size() == 2);
  ZC_EXPECT(closure.parameters()[0].carrier() == ValueType::pointer(0));
  ZC_EXPECT(closure.parameters()[1].carrier() == integer(IntegerBitWidth::Bit1));

  const auto& caller = sourceFunction(fixture, module, "deliver"_zc);
  const auto& call = ending(caller, TerminatorKind::Call);
  ZC_EXPECT(call.calleeIndex() == closureIndex);
  ZC_REQUIRE(call.callArguments().size() == 2);
  ZC_REQUIRE(!call.callArguments()[0].isConstant());
  ZC_EXPECT(bodyLocal(caller, call.callArguments()[0].localOrdinal()).carrier() ==
            ValueType::pointer(0));
  size_t secondTupleSlot = 0;
  for (const auto& block : caller.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::InsertField && statement.fieldIndex() == 1)
        ++secondTupleSlot;
    }
  }
  ZC_EXPECT(secondTupleSlot == 1);

  size_t movedTuples = 0;
  for (const auto& item : closure.blocks()[0].statements()) {
    if (item.kind() != StatementKind::LoadField) continue;
    const auto carrier = bodyLocal(closure, item.destinationOrdinal()).carrier();
    if (carrier.kind() != ValueTypeKind::Aggregate) continue;
    ZC_EXPECT(module.aggregateTypes().fields(carrier).size() == 2);
    ++movedTuples;
  }
  ZC_EXPECT(movedTuples == 1);
  zc::Vector<uint32_t> flags;
  size_t offsetPointers = 0;
  for (const auto& block : closure.blocks()) {
    const auto& branch = block.terminator();
    if (branch.kind() != TerminatorKind::CondBranch) continue;
    const auto& drop = closure.blocks()[branch.condTrueTarget().ordinal() - 1];
    const auto& invoke = drop.terminator();
    if (invoke.kind() != TerminatorKind::Call || invoke.calleeIndex() != destructorIndex) continue;
    ZC_EXPECT(!invoke.hasCallDestination());
    ZC_EXPECT(invoke.callNormalTarget() == branch.condFalseTarget());
    ZC_REQUIRE(invoke.callArguments().size() == 1);
    ZC_REQUIRE(!invoke.callArguments()[0].isConstant());
    const auto address = invoke.callArguments()[0].localOrdinal();
    for (const auto& statement : drop.statements()) {
      if (statement.kind() == StatementKind::OffsetAddress &&
          statement.destinationOrdinal() == address)
        ++offsetPointers;
    }
    const auto flag = branch.conditionOrdinal();
    ZC_EXPECT(!flags.contains(flag));
    flags.add(flag);
    ZC_EXPECT(writesFlag(closure.blocks()[0], flag, 0));
    ZC_EXPECT(writesFlag(closure.blocks()[0], flag, 1));
    ZC_EXPECT(writesFlag(drop, flag, 0));
    bool clearedBeforeTransfer = false;
    for (const auto& candidate : closure.blocks()) {
      const auto& term = candidate.terminator();
      if (term.kind() == TerminatorKind::Call && term.calleeIndex() != destructorIndex &&
          writesFlag(candidate, flag, 0)) {
        clearedBeforeTransfer = true;
      }
    }
    ZC_EXPECT(clearedBeforeTransfer);
  }
  ZC_EXPECT(flags.size() == 2);
  ZC_EXPECT(offsetPointers == 1);
}

ZC_TEST("Taking the early branch drops the capture source at its lexical exit") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn consume(parcel: Parcel) -> i32 { return parcel.value; }
fn deliver(early: bool) -> i32 {
  {
    let parcel = Parcel { value: 42 };
    if (early) { return parcel.value; }
    let close = () -> i32 => consume(parcel);
    return close();
  }
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto destructorIndex =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  const auto& caller = sourceFunction(fixture, module, "deliver"_zc);
  size_t lexicalDrops = 0;
  for (const auto& action : nativeDropActions(fixture.sessionRef())) {
    if (action.owner == caller.owner() && action.beforeStatement != zc::none) {
      ZC_EXPECT(!action.conditional);
      ZC_REQUIRE(action.target.is<NativeDeclaredDrop>());
      ZC_EXPECT(action.target.get<NativeDeclaredDrop>().deinitializer ==
                module.functions()[destructorIndex].owner());
      ++lexicalDrops;
    }
  }
  ZC_EXPECT(lexicalDrops == 1);
  size_t calls = 0;
  for (const auto& block : caller.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() != TerminatorKind::Call || term.calleeIndex() != destructorIndex) continue;
    ++calls;
    ZC_EXPECT(!term.hasCallDestination());
    ZC_REQUIRE(term.callArguments().size() == 1);
    ZC_EXPECT(caller.blocks()[term.callNormalTarget().ordinal() - 1].terminator().kind() ==
              TerminatorKind::ReturnLocal);
  }
  ZC_EXPECT(calls == 1);
}

ZC_TEST("An open overwrite stages its RHS before testing the old value and commits after drop") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn take(parcel: Parcel) -> i32 { return parcel.value; }
fn replace(input: Parcel, deliver: bool) {
  mut item = input;
  if (deliver) { take(item); }
  item = Parcel { value: 2 };
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& replace = sourceFunction(fixture, module, "replace"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  size_t overwrites = 0;
  size_t exits = 0;
  for (const auto& drop : nativeDropActions(fixture.sessionRef())) {
    if (drop.owner != replace.owner()) continue;
    if (drop.kind == NativeDropKind::Logical) {
      ZC_EXPECT(!drop.conditional);
      ++exits;
      continue;
    }
    ++overwrites;
    ZC_REQUIRE(drop.beforeStatement != zc::none);
    ZC_REQUIRE(drop.conditional);
    const auto destination = drop.place.local().ordinal();
    const auto& test = replace.blocks()[drop.block.ordinal() - 1];
    const auto& branch = test.terminator();
    ZC_REQUIRE(branch.kind() == TerminatorKind::CondBranch);
    const auto& destroy = replace.blocks()[branch.condTrueTarget().ordinal() - 1];
    ZC_REQUIRE(destroy.terminator().kind() == TerminatorKind::Call);
    ZC_EXPECT(destroy.terminator().calleeIndex() == destructor);
    ZC_EXPECT(destroy.terminator().callNormalTarget() == branch.condFalseTarget());
    ZC_EXPECT(writesFlag(destroy, branch.conditionOrdinal(), 0));
    const auto& commit = replace.blocks()[branch.condFalseTarget().ordinal() - 1];
    ZC_EXPECT(writesFlag(commit, branch.conditionOrdinal(), 1));
    uint32_t staged = 0;
    for (const auto& statement : commit.statements()) {
      if (statement.kind() != StatementKind::Assign ||
          statement.destinationOrdinal() != destination)
        continue;
      ZC_REQUIRE(!statement.value().isConstant());
      staged = statement.sourceOrdinal();
    }
    ZC_REQUIRE(staged != 0 && staged != destination);
    bool prepared = false;
    for (const auto& statement : test.statements()) {
      ZC_EXPECT(statement.destinationOrdinal() != destination);
      if (statement.destinationOrdinal() == staged) prepared = true;
    }
    ZC_EXPECT(prepared);
  }
  ZC_EXPECT(overwrites == 1);
  ZC_EXPECT(exits == 1);
}

uint64_t dropOffset(const BasicBlock& action, uint32_t root) {
  const auto& call = action.terminator();
  ZC_REQUIRE(call.kind() == TerminatorKind::Call);
  ZC_REQUIRE(call.callArguments().size() == 1);
  uint32_t address = 0;
  uint64_t offset = 0;
  for (const auto& statement : action.statements()) {
    if (statement.kind() == StatementKind::TakeAddress) {
      ZC_EXPECT(statement.sourceOrdinal() == root);
      address = statement.destinationOrdinal();
    }
    if (statement.kind() == StatementKind::OffsetAddress) {
      ZC_EXPECT(statement.basePointerOrdinal() == address);
      ZC_REQUIRE(statement.right().isConstant());
      offset = statement.right().constantValue().bits() * statement.fieldOffsetBytes();
      address = statement.destinationOrdinal();
    }
  }
  ZC_EXPECT(address != 0 && call.callArguments()[0].localOrdinal() == address);
  return offset;
}

ZC_TEST("Owned tuple and fixed array parameters drop in reverse declaration and element order") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(pair: (Parcel, Parcel), row: [Parcel; 3]) {}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& release = sourceFunction(fixture, module, "release"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  ZC_REQUIRE(release.parameters().size() == 2);
  ZC_REQUIRE(release.blocks().size() == 6);
  const uint32_t roots[] = {2, 2, 2, 1, 1};
  const uint32_t offsets[] = {8, 4, 0, 4, 0};
  uint32_t block = 1;
  for (size_t i = 0; i < 5; ++i) {
    const auto& action = release.blocks()[block - 1];
    const auto& call = action.terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_EXPECT(call.calleeIndex() == destructor);
    ZC_REQUIRE(call.callArguments().size() == 1);
    ZC_EXPECT(dropOffset(action, roots[i]) == offsets[i]);
    block = call.callNormalTarget().ordinal();
  }
  ZC_EXPECT(release.blocks()[block - 1].terminator().kind() == TerminatorKind::ReturnVoid);
}

ZC_TEST("Owned object parameters drop fields in reverse canonical order") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(item: { a: Parcel, b: Parcel }) {}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& release = sourceFunction(fixture, module, "release"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  ZC_REQUIRE(release.parameters().size() == 1);
  ZC_REQUIRE(release.blocks().size() == 3);
  const uint32_t offsets[] = {4, 0};
  uint32_t block = 1;
  for (const auto offset : offsets) {
    const auto& action = release.blocks()[block - 1];
    const auto& call = action.terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_EXPECT(call.calleeIndex() == destructor);
    ZC_EXPECT(dropOffset(action, 1) == offset);
    block = call.callNormalTarget().ordinal();
  }
  ZC_EXPECT(release.blocks()[block - 1].terminator().kind() == TerminatorKind::ReturnVoid);
}

ZC_TEST("Owned nested object parameters drop fields in postorder reverse order") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(item: { inner: { x: Parcel, y: Parcel }, tail: Parcel }) {}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& release = sourceFunction(fixture, module, "release"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  ZC_REQUIRE(release.blocks().size() == 4);
  const uint32_t offsets[] = {8, 4, 0};
  uint32_t block = 1;
  for (const auto offset : offsets) {
    const auto& action = release.blocks()[block - 1];
    const auto& call = action.terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_EXPECT(call.calleeIndex() == destructor);
    ZC_EXPECT(dropOffset(action, 1) == offset);
    block = call.callNormalTarget().ordinal();
  }
  ZC_EXPECT(release.blocks()[block - 1].terminator().kind() == TerminatorKind::ReturnVoid);
}

ZC_TEST("Error union success resources drop only on tag zero") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn produce(flag: bool) -> Parcel raises i32 {
  let parcel = Parcel { value: 1 };
  if (flag) { return parcel; }
  return 1;
}
fn entry(flag: bool) { let held = produce(flag); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  size_t guards = 0;
  for (const auto& block : entry.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() != TerminatorKind::SwitchInt) continue;
    ++guards;
    ZC_REQUIRE(term.switchArms().size() == 1);
    const auto arm = term.switchArms()[0];
    ZC_EXPECT(arm.bits == 0);
    const auto& action = entry.blocks()[arm.target.ordinal() - 1];
    ZC_REQUIRE(action.terminator().kind() == TerminatorKind::Call);
    ZC_EXPECT(action.terminator().calleeIndex() == destructor);
    ZC_EXPECT(action.terminator().callNormalTarget() == term.switchDefaultTarget());
    ZC_EXPECT(dropOffset(action, 2) == 4);
  }
  ZC_EXPECT(guards == 1);
}

ZC_TEST("Error union residual resources drop only on a nonzero tag") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn produce(flag: bool) -> i32 raises Parcel {
  let parcel = Parcel { value: 1 };
  if (flag) { return parcel; }
  return 1;
}
fn entry(flag: bool) { let held = produce(flag); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  size_t guards = 0;
  for (const auto& block : entry.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() != TerminatorKind::SwitchInt) continue;
    ++guards;
    ZC_REQUIRE(term.switchArms().size() == 1);
    const auto arm = term.switchArms()[0];
    ZC_EXPECT(arm.bits == 1);
    const auto& action = entry.blocks()[arm.target.ordinal() - 1];
    ZC_REQUIRE(action.terminator().kind() == TerminatorKind::Call);
    ZC_EXPECT(action.terminator().calleeIndex() == destructor);
    ZC_EXPECT(action.terminator().callNormalTarget() == term.switchDefaultTarget());
    ZC_EXPECT(dropOffset(action, 2) == 8);
  }
  ZC_EXPECT(guards == 1);
}

ZC_TEST("Error union resources drop each alternative only on its own tag") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Left { mut value: i32, deinit() { this.value = 0; } }
struct Right { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Left;
impl !Copy for Right;
fn produce(flag: bool) -> Left raises Right {
  let left = Left { value: 1 };
  let right = Right { value: 2 };
  if (flag) { return left; }
  return right;
}
fn entry(flag: bool) { let held = produce(flag); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  zc::HashSet<identity::DefId> destructors;
  bool sawSuccess = false;
  bool sawResidual = false;
  for (const auto& block : entry.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() != TerminatorKind::SwitchInt) continue;
    ZC_REQUIRE(term.switchArms().size() == 1);
    const auto arm = term.switchArms()[0];
    const auto& action = entry.blocks()[arm.target.ordinal() - 1];
    ZC_REQUIRE(action.terminator().kind() == TerminatorKind::Call);
    const auto callee = action.terminator().calleeIndex();
    ZC_REQUIRE(callee < module.functions().size());
    destructors.insert(module.functions()[callee].owner());
    ZC_EXPECT(action.terminator().callNormalTarget() == term.switchDefaultTarget());
    if (arm.bits == 0) {
      sawSuccess = true;
      ZC_EXPECT(dropOffset(action, 2) == 4);
    } else {
      ZC_EXPECT(arm.bits == 1);
      sawResidual = true;
      ZC_EXPECT(dropOffset(action, 2) == 8);
    }
  }
  ZC_EXPECT(sawSuccess && sawResidual);
  ZC_EXPECT(destructors.size() == 2);
}

ZC_TEST("Copy error union bindings need no native drop actions") {
  const mir::MirPipelineFixture fixture(R"zom(
fn produce(flag: bool) -> i32 raises bool {
  if (flag) { return 1; }
  return false;
}
fn entry(flag: bool) { let held = produce(flag); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  for (const auto& block : entry.blocks()) {
    ZC_EXPECT(block.terminator().kind() != TerminatorKind::SwitchInt);
  }
  ZC_EXPECT(nativeDropActions(fixture.sessionRef()).empty());
}

ZC_TEST("Object overwrites guard each field with its own move flag") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn replace(input: { a: Parcel, b: Parcel }, next: { a: Parcel, b: Parcel }, deliver: bool) {
  mut item = input;
  if (deliver) { let moved = item; }
  item = next;
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& replace = sourceFunction(fixture, module, "replace"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  size_t overwrites = 0;
  for (const auto& drop : nativeDropActions(fixture.sessionRef())) {
    if (drop.owner != replace.owner() || drop.kind != NativeDropKind::Overwrite) continue;
    ++overwrites;
    ZC_REQUIRE(drop.conditional);
    const auto& test = replace.blocks()[drop.block.ordinal() - 1];
    const auto& branch = test.terminator();
    ZC_REQUIRE(branch.kind() == TerminatorKind::CondBranch);
    const auto& destroy = replace.blocks()[branch.condTrueTarget().ordinal() - 1];
    ZC_REQUIRE(destroy.terminator().kind() == TerminatorKind::Call);
    ZC_EXPECT(destroy.terminator().calleeIndex() == destructor);
    ZC_EXPECT(destroy.terminator().callNormalTarget() == branch.condFalseTarget());
    ZC_EXPECT(writesFlag(destroy, branch.conditionOrdinal(), 0));
    bool committed = false;
    uint32_t cursor = branch.condFalseTarget().ordinal();
    while (cursor != 0 && cursor <= replace.blocks().size()) {
      const auto& candidate = replace.blocks()[cursor - 1];
      if (writesFlag(candidate, branch.conditionOrdinal(), 1)) {
        committed = true;
        break;
      }
      const auto& next = candidate.terminator();
      if (next.kind() == TerminatorKind::CondBranch) {
        cursor = next.condFalseTarget().ordinal();
      } else if (next.kind() == TerminatorKind::Goto) {
        cursor = next.gotoTarget().ordinal();
      } else {
        break;
      }
    }
    ZC_EXPECT(committed);
  }
  ZC_EXPECT(overwrites == 2);
}

ZC_TEST("Builtin object cleanup expands fields in reverse canonical order") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(item: { a: Parcel, b: Parcel }) {}
)zom"_zc);
  const auto projected = nativeDropActions(fixture.sessionRef());
  ZC_REQUIRE(projected.size() == 2);
  const auto type = projected[0].place.rootType();
  const mir::MirPlace root(projected[0].place.local(), type, {}, type);
  NativeDropAction builtin[] = {{NativeDropKind::Logical, projected[0].owner, projected[0].block,
                                 projected[0].beforeStatement, root, NativeBuiltinDrop{type},
                                 false}};
  const auto module = requireModule(lowerWithDrops(fixture, builtin));
  const auto& release = sourceFunction(fixture, module, "release"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  ZC_REQUIRE(release.blocks().size() == 3);
  const uint32_t offsets[] = {4, 0};
  uint32_t block = 1;
  for (const auto offset : offsets) {
    const auto& action = release.blocks()[block - 1];
    const auto& call = action.terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_EXPECT(call.calleeIndex() == destructor);
    ZC_EXPECT(dropOffset(action, root.local().ordinal()) == offset);
    block = call.callNormalTarget().ordinal();
  }
  ZC_EXPECT(release.blocks()[block - 1].terminator().kind() == TerminatorKind::ReturnVoid);
}

ZC_TEST("Builtin error union cleanup guards each alternative by its tag") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Left { mut value: i32, deinit() { this.value = 0; } }
struct Right { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Left;
impl !Copy for Right;
fn produce(flag: bool) -> Left raises Right {
  let left = Left { value: 1 };
  let right = Right { value: 2 };
  if (flag) { return left; }
  return right;
}
fn entry(flag: bool) { let held = produce(flag); }
)zom"_zc);
  const auto projected = nativeDropActions(fixture.sessionRef());
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  zc::Vector<NativeDropAction> unionActions;
  for (const auto& action : projected) {
    const auto lookup = types.get(action.place.rootType());
    if (lookup.is<type::SemanticTypeLookup>() &&
        lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::UnionTypeData>()) {
      unionActions.add(action);
    }
  }
  ZC_REQUIRE(unionActions.size() == 2);
  const auto type = unionActions[0].place.rootType();
  const mir::MirPlace root(unionActions[0].place.local(), type, {}, type);
  NativeDropAction builtin[] = {{NativeDropKind::Logical, unionActions[0].owner,
                                 unionActions[0].block, unionActions[0].beforeStatement, root,
                                 NativeBuiltinDrop{type}, false}};
  const auto module = requireModule(lowerWithDrops(fixture, builtin));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  zc::HashSet<identity::DefId> destructors;
  bool sawSuccess = false;
  bool sawResidual = false;
  for (const auto& block : entry.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() != TerminatorKind::SwitchInt) continue;
    ZC_REQUIRE(term.switchArms().size() == 1);
    const auto arm = term.switchArms()[0];
    const auto& action = entry.blocks()[arm.target.ordinal() - 1];
    ZC_REQUIRE(action.terminator().kind() == TerminatorKind::Call);
    const auto callee = action.terminator().calleeIndex();
    ZC_REQUIRE(callee < module.functions().size());
    destructors.insert(module.functions()[callee].owner());
    ZC_EXPECT(action.terminator().callNormalTarget() == term.switchDefaultTarget());
    if (arm.bits == 0) {
      sawSuccess = true;
      ZC_EXPECT(dropOffset(action, root.local().ordinal()) == 4);
    } else {
      ZC_EXPECT(arm.bits == 1);
      sawResidual = true;
      ZC_EXPECT(dropOffset(action, root.local().ordinal()) == 8);
    }
  }
  ZC_EXPECT(sawSuccess && sawResidual);
  ZC_EXPECT(destructors.size() == 2);
}

ZC_TEST("Error union overwrites guard the old payload by move flag and tag") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn produce(flag: bool) -> Parcel raises i32 {
  let parcel = Parcel { value: 1 };
  if (flag) { return parcel; }
  return 1;
}
fn replace(first: bool, second: bool, deliver: bool) {
  mut held = produce(first);
  if (deliver) { let moved = held; }
  held = produce(second);
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& replace = sourceFunction(fixture, module, "replace"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  size_t overwrites = 0;
  for (const auto& drop : nativeDropActions(fixture.sessionRef())) {
    if (drop.owner != replace.owner() || drop.kind != NativeDropKind::Overwrite) continue;
    ++overwrites;
    ZC_REQUIRE(drop.conditional);
    const auto& test = replace.blocks()[drop.block.ordinal() - 1];
    const auto& branch = test.terminator();
    ZC_REQUIRE(branch.kind() == TerminatorKind::CondBranch);
    const auto& tag = replace.blocks()[branch.condTrueTarget().ordinal() - 1];
    ZC_REQUIRE(tag.terminator().kind() == TerminatorKind::SwitchInt);
    ZC_REQUIRE(tag.terminator().switchArms().size() == 1);
    const auto arm = tag.terminator().switchArms()[0];
    ZC_EXPECT(arm.bits == 0);
    const auto& destroy = replace.blocks()[arm.target.ordinal() - 1];
    ZC_REQUIRE(destroy.terminator().kind() == TerminatorKind::Call);
    ZC_EXPECT(destroy.terminator().calleeIndex() == destructor);
    ZC_EXPECT(destroy.terminator().callNormalTarget() == branch.condFalseTarget());
    ZC_EXPECT(tag.terminator().switchDefaultTarget() == branch.condFalseTarget());
    ZC_EXPECT(writesFlag(destroy, branch.conditionOrdinal(), 0));
    ZC_EXPECT(dropOffset(destroy, drop.place.local().ordinal()) == 4);
    const auto& commit = replace.blocks()[branch.condFalseTarget().ordinal() - 1];
    ZC_EXPECT(writesFlag(commit, branch.conditionOrdinal(), 1));
  }
  ZC_EXPECT(overwrites == 1);
}

ZC_TEST("Error union nested tuple payloads drop every resource under the success tag") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn produce(flag: bool) -> (Parcel, Parcel) raises i32 {
  let first = Parcel { value: 1 };
  let second = Parcel { value: 2 };
  if (flag) { return (first, second); }
  return 1;
}
fn entry(flag: bool) { let held = produce(flag); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  size_t guards = 0;
  zc::Vector<uint64_t> offsets;
  for (const auto& block : entry.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() != TerminatorKind::SwitchInt) continue;
    ++guards;
    ZC_REQUIRE(term.switchArms().size() == 1);
    const auto arm = term.switchArms()[0];
    ZC_EXPECT(arm.bits == 0);
    const auto& action = entry.blocks()[arm.target.ordinal() - 1];
    ZC_REQUIRE(action.terminator().kind() == TerminatorKind::Call);
    ZC_EXPECT(action.terminator().calleeIndex() == destructor);
    ZC_EXPECT(action.terminator().callNormalTarget() == term.switchDefaultTarget());
    offsets.add(dropOffset(action, 2));
  }
  ZC_EXPECT(guards == 2);
  ZC_REQUIRE(offsets.size() == 2);
  ZC_EXPECT(offsets[0] == 4 || offsets[0] == 8);
  ZC_EXPECT(offsets[1] == 4 || offsets[1] == 8);
  ZC_EXPECT(offsets[0] != offsets[1]);
}

ZC_TEST("Untagged union parameters fail closed before native lowering") {
  mir::MirPipelineProbe probe(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(item: Parcel | i32) {}
)zom"_zc);
  ZC_REQUIRE(probe.parsed() && probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
  ZC_EXPECT(probe.capabilityFailureGroupCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
}

ZC_TEST("Optional object parameters fail closed before drop lowering") {
  mir::MirPipelineProbe probe(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(item: { a: Parcel, b?: Parcel }) {}
)zom"_zc);
  ZC_REQUIRE(probe.parsed() && probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
  ZC_EXPECT(probe.capabilityFailureGroupCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
}

ZC_TEST("Optional object results fail closed before drop lowering") {
  mir::MirPipelineProbe probe(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(item: { a: Parcel, b?: Parcel }) -> { a: Parcel, b?: Parcel } { return item; }
)zom"_zc);
  ZC_REQUIRE(probe.parsed() && probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
}

ZC_TEST("Optional objects nested in tuples fail closed before drop lowering") {
  mir::MirPipelineProbe probe(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn release(item: ({ a: Parcel, b?: Parcel }, i32)) {}
)zom"_zc);
  ZC_REQUIRE(probe.parsed() && probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
}

ZC_TEST("Drops of tagged variants sharing a payload slot select only the active arm") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
enum Bundle { Empty, Single(Parcel), Pair(Parcel, Parcel) }
fn release(item: Bundle) {}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& release = sourceFunction(fixture, module, "release"_zc);
  const auto destructor =
      functionIndex(module, definitionOfKind(fixture, identity::DefinitionKind::Destructor));
  size_t one = 0;
  size_t two = 0;
  for (const auto& block : release.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() != TerminatorKind::SwitchInt) continue;
    ZC_REQUIRE(term.switchArms().size() == 1);
    const auto arm = term.switchArms()[0];
    const auto& action = release.blocks()[arm.target.ordinal() - 1].terminator();
    ZC_REQUIRE(action.kind() == TerminatorKind::Call);
    ZC_EXPECT(action.calleeIndex() == destructor);
    ZC_EXPECT(action.callNormalTarget() == term.switchDefaultTarget());
    if (arm.bits == 1) ++one;
    if (arm.bits == 2) ++two;
  }
  ZC_EXPECT(one == 1);
  ZC_EXPECT(two == 2);
}

ZC_TEST("Builtin cleanup matches projected fields and stops at a maximal deinitializer") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
struct Owner { part: Parcel, mut count: i32, deinit() { this.count = 0; } }
impl !Copy for Owner;
struct Store { base: Parcel, values: (Parcel, [Parcel; 2]), last: Owner, ignored: i32 }
fn release(item: Store) {}
)zom"_zc);
  const auto projected = nativeDropActions(fixture.sessionRef());
  ZC_REQUIRE(projected.size() == 5);
  const auto& first = projected[0];
  const auto type = first.place.rootType();
  const mir::MirPlace root(first.place.local(), type, {}, type);
  NativeDropAction builtin[] = {{NativeDropKind::Logical, first.owner, first.block,
                                 first.beforeStatement, root, NativeBuiltinDrop{type}, false}};
  const auto direct = requireModule(lowerWithDrops(fixture, projected.asPtr()));
  const auto structural = requireModule(lowerWithDrops(fixture, builtin));
  const auto expected = sourceFunction(fixture, direct, "release"_zc).blocks();
  const auto actual = sourceFunction(fixture, structural, "release"_zc).blocks();
  const uint32_t offsets[] = {16, 12, 8, 4, 0};
  ZC_REQUIRE(actual.size() == 6 && actual.size() == expected.size());
  for (size_t index = 0; index < 5; ++index) {
    ZC_EXPECT(dropOffset(actual[index], root.local().ordinal()) == offsets[index]);
    ZC_EXPECT(dropOffset(expected[index], root.local().ordinal()) == offsets[index]);
    ZC_EXPECT(actual[index].terminator().calleeIndex() ==
              expected[index].terminator().calleeIndex());
  }
  ZC_EXPECT(actual[0].terminator().calleeIndex() != actual[1].terminator().calleeIndex());
  ZC_EXPECT(actual[5].terminator().kind() == TerminatorKind::ReturnVoid);

  builtin[0].target = NativeBuiltinDrop{first.place.resultType()};
  ZC_EXPECT(lowerWithDrops(fixture, builtin).is<InvalidMir>());
  builtin[0].target = NativeBuiltinDrop{type};
  builtin[0].beforeStatement = uint32_t{9999};
  ZC_EXPECT(lowerWithDrops(fixture, builtin).is<InvalidMir>());
}

ZC_TEST("Builtin overwrites guard each shared enum payload with its own move flag and tag") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
enum Bundle { Empty, Single(Parcel), Pair(Parcel, Parcel) }
fn take(item: Bundle) {}
fn replace(input: Bundle, next: Bundle, deliver: bool) -> Bundle {
  mut item = input;
  if (deliver) { take(item); }
  item = next;
  return item;
}
)zom"_zc);
  const auto projected = nativeDropActions(fixture.sessionRef());
  zc::Vector<NativeDropAction> actions;
  zc::Maybe<mir::MirPlace> root;
  size_t replaced = 0;
  for (const auto& action : projected) {
    if (action.kind != NativeDropKind::Overwrite) {
      actions.add(action);
      continue;
    }
    ++replaced;
    ZC_REQUIRE(action.conditional);
    if (root != zc::none) continue;
    const auto type = action.place.rootType();
    root = mir::MirPlace(action.place.local(), type, {}, type);
    actions.add(NativeDropAction{action.kind, action.owner, action.block, action.beforeStatement,
                                 ZC_REQUIRE_NONNULL(root), NativeBuiltinDrop{type}, true});
  }
  ZC_REQUIRE(replaced == 3);
  const auto module = requireModule(lowerWithDrops(fixture, actions.asPtr()));
  const auto blocks = sourceFunction(fixture, module, "replace"_zc).blocks();
  const auto local = ZC_REQUIRE_NONNULL(root).local().ordinal();
  size_t single = 0;
  size_t pair = 0;
  for (const auto& block : blocks) {
    const auto& flag = block.terminator();
    if (flag.kind() != TerminatorKind::CondBranch) continue;
    const auto& tag = blocks[flag.condTrueTarget().ordinal() - 1].terminator();
    if (tag.kind() != TerminatorKind::SwitchInt) continue;
    ZC_REQUIRE(tag.switchArms().size() == 1);
    const auto& arm = tag.switchArms()[0];
    const auto& call = blocks[arm.target.ordinal() - 1];
    ZC_EXPECT(writesFlag(call, flag.conditionOrdinal(), 0));
    const auto offset = dropOffset(call, local);
    ZC_EXPECT(tag.switchDefaultTarget() == flag.condFalseTarget());
    ZC_EXPECT(call.terminator().callNormalTarget() == flag.condFalseTarget());
    if (arm.bits == 1) {
      ++single;
      ZC_EXPECT(offset == 4);
    } else {
      ZC_EXPECT(arm.bits == 2);
      ZC_EXPECT(offset == (pair == 0 ? 8 : 4));
      ++pair;
    }
  }
  ZC_EXPECT(single == 1 && pair == 2);
}

ZC_TEST("A maximal conditional deinitializer needs every moved field to be live again") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
struct Owner { mut part: Parcel, mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Owner;
fn take(item: Parcel) {}
fn send(item: Owner) {}
fn repair(input: Owner, deliver: bool) {
  mut item = input;
  take(item.part);
  item.part = Parcel { value: 2 };
  if (deliver) { send(item); }
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& repair = sourceFunction(fixture, module, "repair"_zc);
  const auto& condition = operation(repair, StatementKind::Arithmetic);
  ZC_REQUIRE(condition.arithmeticOp() == ArithmeticOp::BitAnd);
  const auto first = condition.left().localOrdinal();
  const auto second = condition.right().localOrdinal();
  ZC_REQUIRE(first != second);
  const auto& take = sourceFunction(fixture, module, "take"_zc);
  bool repaired = false;
  bool guarded = false;
  for (const auto& block : repair.blocks()) {
    const auto& term = block.terminator();
    if (term.kind() == TerminatorKind::CondBranch &&
        term.conditionOrdinal() == condition.destinationOrdinal()) {
      const auto& action = repair.blocks()[term.condTrueTarget().ordinal() - 1];
      ZC_EXPECT(action.terminator().kind() == TerminatorKind::Call);
      ZC_EXPECT(writesFlag(action, first, 0) && writesFlag(action, second, 0));
      guarded = true;
    }
    if (term.kind() != TerminatorKind::Call ||
        term.calleeIndex() != functionIndex(module, take.owner()))
      continue;
    const auto& next = repair.blocks()[term.callNormalTarget().ordinal() - 1];
    const bool firstSet = writesFlag(next, first, 1);
    ZC_REQUIRE(firstSet != writesFlag(next, second, 1));
    ZC_EXPECT(writesFlag(block, firstSet ? first : second, 0));
    repaired = true;
  }
  ZC_EXPECT(repaired && guarded);
}

ZC_TEST("Swapping owned fields stages an aggregate even when the RHS moves every old field") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
struct Pair { first: Parcel, second: Parcel }
fn exchange(input: Pair) -> Pair {
  mut pair = input;
  pair = Pair { first: pair.second, second: pair.first };
  return pair;
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& exchange = sourceFunction(fixture, module, "exchange"_zc);
  const auto staged = operation(exchange, StatementKind::ZeroInitialize).destinationOrdinal();
  const auto source = operation(exchange, StatementKind::TakeAddress).sourceOrdinal();
  ZC_EXPECT(staged != source);
  size_t loaded = 0;
  bool replaced = false;
  for (const auto& block : exchange.blocks()) {
    for (const auto& op : block.statements()) {
      if (op.kind() == StatementKind::LoadField) ++loaded;
      if (op.kind() == StatementKind::Assign && op.destinationOrdinal() == source &&
          !op.value().isConstant() && op.sourceOrdinal() == staged) {
        ZC_EXPECT(loaded == 2);
        replaced = true;
      }
    }
  }
  ZC_EXPECT(replaced);
}

ZC_TEST("Tuple fields retain their order and carriers across a function boundary") {
  const mir::MirPipelineFixture fixture(R"zom(
fn pair(value: i32) -> (bool, i32) { return (true, value); }
fn entry() -> i32 {
  let value = pair(23);
  return value.1;
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& pair = sourceFunction(fixture, module, "pair"_zc);
  const auto fields = module.aggregateTypes().fields(pair.returnCarrier());
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit1));
  ZC_EXPECT(fields[1].type == integer(IntegerBitWidth::Bit32));
  zc::Vector<uint32_t> inserted;
  for (const auto& block : pair.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::InsertField) inserted.add(statement.fieldIndex());
    }
  }
  ZC_REQUIRE(inserted.size() == 2);
  ZC_EXPECT(inserted[0] == 0);
  ZC_EXPECT(inserted[1] == 1);
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  ZC_EXPECT(operation(entry, StatementKind::ExtractField).fieldIndex() == 1);
}

ZC_TEST("A runtime enum stores its discriminant and each dynamic payload field") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Sample { Empty, Pair(i32, bool) }
fn wrap(value: i32, flag: bool) -> Sample { return Sample::Pair(value, flag); }
fn empty() -> Sample { return Sample::Empty; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& wrap = sourceFunction(fixture, module, "wrap"_zc);
  const auto fields = module.aggregateTypes().fields(wrap.returnCarrier());
  ZC_REQUIRE(fields.size() == 3);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[1].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[2].type == integer(IntegerBitWidth::Bit1));
  bool tag = false;
  bool first = false;
  bool second = false;
  for (const auto& block : wrap.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::InsertField) continue;
      const auto& operand = statement.storedValue();
      if (statement.fieldIndex() == 0) {
        tag = operand.isConstant() && operand.constantValue().bits() == 1;
      } else if (statement.fieldIndex() == 1) {
        first = !operand.isConstant();
      } else if (statement.fieldIndex() == 2) {
        second = !operand.isConstant();
      }
    }
  }
  ZC_EXPECT(tag);
  ZC_EXPECT(first);
  ZC_EXPECT(second);
  const auto& empty = sourceFunction(fixture, module, "empty"_zc);
  ZC_EXPECT(empty.returnCarrier() == wrap.returnCarrier());
  const auto* emptyConstant = static_cast<const Statement*>(nullptr);
  for (const auto& block : empty.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::Assign && statement.value().isAggregateConstant()) {
        emptyConstant = &statement;
      }
    }
  }
  ZC_REQUIRE(emptyConstant != nullptr);
  const auto& constantFields = emptyConstant->value().aggregateConstantValue().fields();
  ZC_REQUIRE(constantFields.size() == 3);
  ZC_REQUIRE(constantFields[0].isConstant());
  ZC_EXPECT(constantFields[0].constantValue().bits() == 0);
  ZC_REQUIRE(constantFields[1].isConstant());
  ZC_EXPECT(constantFields[1].constantValue().bits() == 0);
  ZC_REQUIRE(constantFields[2].isConstant());
  ZC_EXPECT(constantFields[2].constantValue().bits() == 0);
}

ZC_TEST("A returned named function keeps its symbol and can be called through its carrier") {
  const mir::MirPipelineFixture fixture(R"zom(
fn twice(value: i32) -> i32 { return value * 2; }
fn pick() -> fn(i32) -> i32 { return twice; }
fn entry() -> i32 { return (pick())(21); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& pick = sourceFunction(fixture, module, "pick"_zc);
  const auto& twice = sourceFunction(fixture, module, "twice"_zc);
  const auto& address = operation(pick, StatementKind::FunctionSymbolAddr);
  ZC_REQUIRE(address.functionSymbolOrdinal() != 0);
  ZC_REQUIRE(address.functionSymbolOrdinal() <= module.functions().size());
  ZC_EXPECT(module.functions()[address.functionSymbolOrdinal() - 1].owner() == twice.owner());
  ZC_EXPECT(pick.returnCarrier() == ValueType::pointer(0));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto& call = ending(entry, TerminatorKind::IndirectCall);
  ZC_REQUIRE(call.indirectParameterCarriers().size() == 1);
  ZC_EXPECT(call.indirectParameterCarriers()[0] == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(call.indirectReturnCarrier() == integer(IntegerBitWidth::Bit32));
}

ZC_TEST("MIR to LIR uses declaration order for nominal fields and preserves projected reads") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Point { x: i32, y: i32, }
fn first(p: Point) -> i32 { return p.x; }
fn entry() -> i32 {
  let p: Point = Point { y: 2, x: 40 };
  return first(p);
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto& first = sourceFunction(fixture, module, "first"_zc);
  ZC_EXPECT(entry.symbolName() == "zom.module_init"_zc);
  ZC_REQUIRE(first.parameters().size() == 1);
  const auto carrier = first.parameters()[0].carrier();
  const auto fields = module.aggregateTypes().fields(carrier);
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[1].type == fields[0].type);
  const auto& address = operation(first, StatementKind::TakeAddress);
  const auto& extract = operation(first, StatementKind::LoadField);
  ZC_EXPECT(address.sourceOrdinal() == first.parameters()[0].ordinal());
  ZC_EXPECT(extract.basePointerOrdinal() == address.destinationOrdinal());
  ZC_EXPECT(extract.fieldOffsetBytes() == 0);
  ZC_EXPECT(ending(first, TerminatorKind::ReturnLocal).returnLocalOrdinal() ==
            extract.destinationOrdinal());
  const auto& init = operation(entry, StatementKind::Assign);
  ZC_REQUIRE(init.value().isAggregateConstant());
  const auto& aggregate = init.value().aggregateConstantValue();
  ZC_EXPECT(aggregate.carrier() == carrier);
  ZC_REQUIRE(aggregate.fields().size() == 2);
  ZC_EXPECT(aggregate.fields()[0].constantValue().bits() == 40);
  ZC_EXPECT(aggregate.fields()[1].constantValue().bits() == 2);
  const auto& call = ending(entry, TerminatorKind::Call);
  ZC_REQUIRE(call.calleeIndex() < module.functions().size());
  ZC_EXPECT(module.functions()[call.calleeIndex()].owner() == first.owner());
  ZC_REQUIRE(call.callArguments().size() == 1);
  ZC_EXPECT(call.callArguments()[0].localOrdinal() == init.destinationOrdinal());
}

ZC_TEST("MIR to LIR resolves the field layout of a nominal used only by reference") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Counter {
  enabled: bool,
  count: i32,
  fn value(this, extra: i32) -> i32 { return this.count; }
}
fn entry() -> i32 { return 0; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& value = sourceFunction(fixture, module, "value"_zc);
  ZC_REQUIRE(value.blocks().size() == 1);
  const auto& referent = operation(value, StatementKind::LoadField);
  const auto& count = value.blocks()[0].statements().back();
  ZC_REQUIRE(count.kind() == StatementKind::LoadField);
  ZC_EXPECT(count.basePointerOrdinal() == referent.destinationOrdinal());
  ZC_EXPECT(count.fieldOffsetBytes() == 4);
  ZC_EXPECT(ending(value, TerminatorKind::ReturnLocal).returnLocalOrdinal() ==
            count.destinationOrdinal());
}

ZC_TEST("MIR to LIR preserves written enum discriminants in calls and match conditions") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Color { Red = 10, Green = 20, Blue = 30 }
fn classify(c: Color) -> i32 {
  match (c) {
    when Color::Red => return 1;
    when Color::Green => return 42;
    when Color::Blue => return 3;
  }
}
fn entry() -> i32 { return classify(Color::Green); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& classify = sourceFunction(fixture, module, "classify"_zc);
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  ZC_REQUIRE(classify.parameters().size() == 1);
  ZC_EXPECT(classify.parameters()[0].carrier() == integer(IntegerBitWidth::Bit32));
  const auto& call = ending(entry, TerminatorKind::Call);
  ZC_REQUIRE(call.callArguments().size() == 1);
  const auto& argument = operation(entry, StatementKind::Assign);
  ZC_REQUIRE(!call.callArguments()[0].isConstant() && argument.value().isConstant());
  ZC_EXPECT(argument.destinationOrdinal() == call.callArguments()[0].localOrdinal());
  ZC_EXPECT(argument.value().constantValue().bits() == 20);
  uint32_t greenTargets = 0;
  for (const auto& block : classify.blocks()) {
    const auto& branch = block.terminator();
    if (branch.kind() != TerminatorKind::SwitchInt) continue;
    for (const auto& arm : branch.switchArms()) {
      if (arm.bits != 20) continue;
      const auto parameter = classify.parameters()[0].ordinal();
      bool readsParameter = branch.switchDiscriminantOrdinal() == parameter;
      for (const auto& statement : block.statements()) {
        if (statement.kind() == StatementKind::Assign && !statement.value().isConstant() &&
            statement.destinationOrdinal() == branch.switchDiscriminantOrdinal() &&
            statement.value().localOrdinal() == parameter) {
          readsParameter = true;
        }
      }
      ZC_EXPECT(readsParameter);
      auto target = arm.target;
      for (size_t step = 0; step < classify.blocks().size(); ++step) {
        ZC_REQUIRE(target.ordinal() <= classify.blocks().size());
        const auto& selected = classify.blocks()[target.ordinal() - 1].terminator();
        if (selected.kind() == TerminatorKind::Goto) {
          target = selected.gotoTarget();
          continue;
        }
        ZC_REQUIRE(selected.kind() == TerminatorKind::ReturnInteger);
        ZC_EXPECT(selected.returnIntegerValue().bits() == 42);
        ++greenTargets;
        break;
      }
    }
  }
  ZC_EXPECT(greenTargets == 1);
}

ZC_TEST("MIR to LIR emits one tag and one shared payload slot for three enum variants") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Tri { A(i32), B(i32), C(i32) }
fn pick(t: Tri) -> i32 {
  match (t) {
    when Tri::A(value) => { return value; }
    when Tri::B(value) => { return value; }
    when Tri::C(value) => { return value; }
  }
}
fn entry() -> i32 {
  let value = Tri::B(41);
  return pick(value);
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& pick = sourceFunction(fixture, module, "pick"_zc);
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  ZC_REQUIRE(pick.parameters().size() == 1);
  const auto carrier = pick.parameters()[0].carrier();
  const auto fields = module.aggregateTypes().fields(carrier);
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].name == "tag"_zc);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[1].type == fields[0].type);
  const auto& init = operation(entry, StatementKind::Assign);
  ZC_REQUIRE(init.value().isAggregateConstant());
  const auto& value = init.value().aggregateConstantValue();
  ZC_EXPECT(value.carrier() == carrier);
  ZC_REQUIRE(value.fields().size() == 2);
  ZC_EXPECT(value.fields()[0].constantValue().bits() == 1);
  ZC_EXPECT(value.fields()[1].constantValue().bits() == 41);

  size_t tagExtractions = 0;
  size_t payloadLoads = 0;
  for (const auto& block : pick.blocks()) {
    uint32_t parameterAddress = 0;
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::ExtractField) {
        ZC_EXPECT(statement.sourceOrdinal() == pick.parameters()[0].ordinal());
        ZC_EXPECT(statement.fieldIndex() == 0);
        ++tagExtractions;
      }
      if (statement.kind() == StatementKind::TakeAddress &&
          statement.sourceOrdinal() == pick.parameters()[0].ordinal()) {
        parameterAddress = statement.destinationOrdinal();
      }
      if (statement.kind() == StatementKind::LoadField) {
        ZC_EXPECT(parameterAddress != 0 && statement.basePointerOrdinal() == parameterAddress);
        ZC_EXPECT(statement.fieldOffsetBytes() == 4);
        ZC_EXPECT(bodyLocal(pick, statement.destinationOrdinal()).carrier() == fields[1].type);
        ++payloadLoads;
      }
    }
  }
  ZC_EXPECT(tagExtractions >= 1);
  ZC_EXPECT(payloadLoads == 3);
}

constexpr auto kDispatchProgram = R"zom(
interface Animal {
  fn speak(this) -> i32;
}
struct Dog { tag: i32, }
impl Animal for Dog {
  fn speak(this) -> i32 { return 41; }
}
fn makeAnimal() -> dyn Animal {
  return Dog { tag: 7 };
}
fn callSpeak(a: dyn Animal) -> i32 {
  return a.speak();
}
fn entry() -> i32 {
  let a: dyn Animal = makeAnimal();
  return callSpeak(a);
}
)zom"_zc;

ZC_TEST("MIR to LIR publishes shared existential data and resolves the exact dispatch slot") {
  const mir::MirPipelineFixture fixture(kDispatchProgram);
  const auto module = requireModule(lowerSource(fixture));
  const auto& make = sourceFunction(fixture, module, "makeAnimal"_zc);
  const auto& dispatch = sourceFunction(fixture, module, "callSpeak"_zc);
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto fields = module.aggregateTypes().fields(make.returnCarrier());
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].name == "data"_zc);
  ZC_EXPECT(fields[1].name == "vtable"_zc);
  ZC_EXPECT(fields[0].type == ValueType::pointer(0));
  ZC_EXPECT(fields[1].type == fields[0].type);
  ZC_REQUIRE(module.globals().size() == 1);
  const auto& global = module.globals()[0];
  ZC_REQUIRE(global.value().isAggregateConstant());
  ZC_REQUIRE(global.value().aggregateConstantValue().fields().size() == 1);
  ZC_EXPECT(global.value().aggregateConstantValue().fields()[0].constantValue().bits() == 7);
  const auto& globalAddress = operation(make, StatementKind::GlobalAddr);
  ZC_EXPECT(globalAddress.globalOrdinal() == global.ordinal());
  ZC_REQUIRE(module.vtables().size() == 1);
  const auto& table = module.vtables()[0];
  ZC_REQUIRE(table.functionIndices().size() == 1);
  const auto methodIndex = table.functionIndices()[0];
  ZC_REQUIRE(methodIndex < module.functions().size());
  const auto& method = module.functions()[methodIndex];
  ZC_REQUIRE(method.parameters().size() == 1);
  ZC_EXPECT(method.parameters()[0].carrier() == ValueType::pointer(0));
  ZC_EXPECT(ending(method, TerminatorKind::ReturnInteger).returnIntegerValue().bits() == 41);
  ZC_EXPECT(operation(make, StatementKind::VtableAddr).vtableOrdinal() == table.ordinal());

  ZC_REQUIRE(dispatch.parameters().size() == 1);
  ZC_EXPECT(dispatch.parameters()[0].carrier() == make.returnCarrier());
  const auto& slot = operation(dispatch, StatementKind::VtableSlotLoad);
  ZC_EXPECT(slot.vtableSlotIndex() == 0);
  const auto& call = ending(dispatch, TerminatorKind::IndirectCall);
  ZC_EXPECT(call.indirectCallPointerOrdinal() == slot.destinationOrdinal());
  ZC_EXPECT(call.indirectReturnCarrier() == integer(IntegerBitWidth::Bit32));
  ZC_REQUIRE(call.indirectParameterCarriers().size() == 1);
  ZC_EXPECT(call.indirectParameterCarriers()[0] == ValueType::pointer(0));
  ZC_REQUIRE(call.callArguments().size() == 1);
  const auto& receiverData = operation(dispatch, StatementKind::ExtractField);
  ZC_EXPECT(receiverData.fieldIndex() == 0);
  ZC_EXPECT(call.callArguments()[0].localOrdinal() == receiverData.destinationOrdinal());

  const auto& makeCall = ending(entry, TerminatorKind::Call);
  ZC_REQUIRE(makeCall.calleeIndex() < module.functions().size());
  ZC_EXPECT(module.functions()[makeCall.calleeIndex()].owner() == make.owner());
  ZC_REQUIRE(makeCall.callNormalTarget().ordinal() <= entry.blocks().size());
  const auto& dispatchCall = entry.blocks()[makeCall.callNormalTarget().ordinal() - 1].terminator();
  ZC_REQUIRE(dispatchCall.kind() == TerminatorKind::Call);
  ZC_REQUIRE(dispatchCall.calleeIndex() < module.functions().size());
  ZC_EXPECT(module.functions()[dispatchCall.calleeIndex()].owner() == dispatch.owner());
  ZC_REQUIRE(dispatchCall.callArguments().size() == 1);
  ZC_EXPECT(dispatchCall.callArguments()[0].localOrdinal() == makeCall.callDestinationOrdinal());
}

ZC_TEST("MIR to LIR rejects existential erasure without concrete implementation identities") {
  const mir::MirPipelineFixture fixture(kDispatchProgram);
  const auto result = lowerSource(fixture, false);
  ZC_REQUIRE(result.is<UnsupportedFeature>());
  ZC_EXPECT(result.get<UnsupportedFeature>().reason.endsWith(
      ": the existential does not have a concrete vtable in this module"_zc));
}

ZC_TEST(
    "MIR to LIR routes concrete generic calls to the instance body and preserves argument width") {
  const mir::MirPipelineFixture fixture(R"zom(
fn identity<T>(value: T) -> T { return value; }
fn helper() -> i32 { return identity(5); }
fn entry() -> i64 { return identity<i64>(42); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  ZC_REQUIRE(module.functions().size() == 4);
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto& helper = sourceFunction(fixture, module, "helper"_zc);
  ZC_EXPECT(entry.symbolName() == "zom.module_init"_zc);
  const auto& entryCall = ending(entry, TerminatorKind::Call);
  const auto& helperCall = ending(helper, TerminatorKind::Call);
  ZC_EXPECT(entryCall.calleeIndex() != helperCall.calleeIndex());
  ZC_REQUIRE(entryCall.calleeIndex() < module.functions().size());
  ZC_REQUIRE(helperCall.calleeIndex() < module.functions().size());
  const auto& wide = module.functions()[entryCall.calleeIndex()];
  const auto& narrow = module.functions()[helperCall.calleeIndex()];
  ZC_EXPECT(wide.owner() == narrow.owner());
  ZC_EXPECT(wide.symbolName().startsWith("zom.mono."_zc));
  ZC_EXPECT(narrow.symbolName().startsWith("zom.mono."_zc));
  ZC_EXPECT(wide.symbolName() != narrow.symbolName());
  ZC_EXPECT(wide.returnCarrier() == integer(IntegerBitWidth::Bit64));
  ZC_EXPECT(narrow.returnCarrier() == integer(IntegerBitWidth::Bit32));
  // Lowered instances carry their published identity and canonical frame; the
  // source helper and the synthesized module initializer carry neither.
  ZC_REQUIRE(wide.instance() != zc::none);
  ZC_REQUIRE(narrow.instance() != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(wide.instance()).definition() == wide.owner());
  ZC_EXPECT(ZC_ASSERT_NONNULL(narrow.instance()).definition() == narrow.owner());
  ZC_EXPECT(ZC_ASSERT_NONNULL(wide.instance()) != ZC_ASSERT_NONNULL(narrow.instance()));
  ZC_EXPECT(wide.instanceIdentityFrame().size() != 0);
  auto derived = ZC_REQUIRE_NONNULL(ir::deriveMonoInstanceSymbol(wide.instanceIdentityFrame()));
  ZC_EXPECT(derived.asPtr() == wide.symbolName());
  ZC_EXPECT(helper.instance() == zc::none);
  ZC_EXPECT(entry.instance() == zc::none);
  ZC_EXPECT(entry.instanceIdentityFrame().size() == 0);
  ZC_REQUIRE(wide.parameters().size() == 1);
  ZC_EXPECT(wide.parameters()[0].carrier() == wide.returnCarrier());
  ZC_EXPECT(ending(wide, TerminatorKind::ReturnLocal).returnLocalOrdinal() ==
            wide.parameters()[0].ordinal());
  ZC_REQUIRE(entryCall.callArguments().size() == 1);
  ZC_REQUIRE(entryCall.callArguments()[0].isConstant());
  ZC_EXPECT(entryCall.callArguments()[0].constantValue().carrier() == wide.returnCarrier());
  ZC_EXPECT(entryCall.callArguments()[0].constantValue().bits() == 42);
}

ZC_TEST("MIR to LIR wraps a throwing callee and branches on its tag before reading success") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch() -> i32 raises str { return 42; }
fn entry() -> i32 raises bool { return fetch()!!; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& fetch = sourceFunction(fixture, module, "fetch"_zc);
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto fields = module.aggregateTypes().fields(fetch.returnCarrier());
  ZC_REQUIRE(fields.size() == 3);
  ZC_EXPECT(fields[0].name == "tag"_zc);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[1].type == fields[0].type);
  ZC_EXPECT(fields[2].type == ValueType::pointer(0));
  const auto& zero = operation(fetch, StatementKind::ZeroInitialize);
  // The canonical construction writes the tag-zero selector before the
  // success payload.
  zc::Vector<const Statement*> inserts;
  for (const auto& block : fetch.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::InsertField) inserts.add(&statement);
    }
  }
  ZC_REQUIRE(inserts.size() == 2);
  ZC_EXPECT(inserts[0]->destinationOrdinal() == zero.destinationOrdinal());
  ZC_EXPECT(inserts[0]->fieldIndex() == 0);
  ZC_REQUIRE(inserts[0]->storedValue().isConstant());
  ZC_EXPECT(inserts[0]->storedValue().constantValue().bits() == 0);
  ZC_EXPECT(inserts[1]->destinationOrdinal() == zero.destinationOrdinal());
  ZC_EXPECT(inserts[1]->fieldIndex() == 1);
  ZC_REQUIRE(inserts[1]->storedValue().isConstant());
  ZC_EXPECT(inserts[1]->storedValue().constantValue().bits() == 42);
  const auto returnOrdinal = ending(fetch, TerminatorKind::ReturnLocal).returnLocalOrdinal();
  bool committed = false;
  for (const auto& block : fetch.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::Assign ||
          statement.destinationOrdinal() != returnOrdinal) {
        continue;
      }
      ZC_EXPECT(statement.value().localOrdinal() == zero.destinationOrdinal());
      committed = true;
    }
  }
  ZC_EXPECT(committed);

  const auto& call = ending(entry, TerminatorKind::Call);
  ZC_REQUIRE(call.calleeIndex() < module.functions().size());
  ZC_EXPECT(module.functions()[call.calleeIndex()].owner() == fetch.owner());
  const auto& tag = operation(entry, StatementKind::ExtractField);
  ZC_EXPECT(tag.sourceOrdinal() == call.callDestinationOrdinal());
  ZC_EXPECT(tag.fieldIndex() == 0);
  const auto& decision = ending(entry, TerminatorKind::CondBranch);
  const auto& compare = operation(entry, StatementKind::Compare);
  ZC_EXPECT(compare.comparisonOp() == ComparisonOp::Eq);
  ZC_REQUIRE(compare.right().isConstant());
  ZC_EXPECT(compare.right().constantValue().bits() == 0);
  ZC_EXPECT(decision.conditionOrdinal() == compare.destinationOrdinal());
  ZC_REQUIRE(decision.condFalseTarget().ordinal() <= entry.blocks().size());
  ZC_REQUIRE(decision.condTrueTarget().ordinal() <= entry.blocks().size());
  // The `!!` error edge calls the RFC 0006 runtime panic entry and only its
  // continuation is unreachable; no bare trap remains on the error path.
  const auto& error = entry.blocks()[decision.condFalseTarget().ordinal() - 1];
  ZC_REQUIRE(error.terminator().kind() == TerminatorKind::ExternCall);
  ZC_REQUIRE(error.terminator().externSymbolOrdinal() >= 1);
  const auto& panicDeclaration =
      module.externalSymbols()[error.terminator().externSymbolOrdinal() - 1];
  ZC_EXPECT(panicDeclaration.symbol() == "__zom_panic"_zc);
  ZC_EXPECT(panicDeclaration.kind() == ExternalSymbolKind::Runtime);
  ZC_EXPECT(panicDeclaration.returnCarrier() == ValueType::unit());
  ZC_REQUIRE(panicDeclaration.parameterCarriers().size() == 1);
  ZC_EXPECT(panicDeclaration.parameterCarriers()[0] == ValueType::pointer(0));
  const auto& continuation = entry.blocks()[error.terminator().callNormalTarget().ordinal() - 1];
  ZC_EXPECT(continuation.terminator().kind() == TerminatorKind::Unreachable);
  const auto& success = entry.blocks()[decision.condTrueTarget().ordinal() - 1];
  ZC_REQUIRE(success.statements().size() == 1);
  ZC_EXPECT(success.statements()[0].kind() == StatementKind::ExtractField);
  ZC_EXPECT(success.statements()[0].fieldIndex() == 1);
  ZC_EXPECT(success.statements()[0].sourceOrdinal() == call.callDestinationOrdinal());
  ZC_EXPECT(success.terminator().kind() == TerminatorKind::Goto);
  // The success component is re-wrapped into the enclosing `i32 | bool` and
  // returned as the canonical error union.
  const auto& returned = ending(entry, TerminatorKind::ReturnLocal);
  uint32_t staged = 0;
  for (const auto& block : entry.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::Assign &&
          statement.destinationOrdinal() == returned.returnLocalOrdinal() &&
          !statement.value().isConstant()) {
        staged = statement.value().localOrdinal();
      }
    }
  }
  ZC_REQUIRE(staged != 0);
  bool sawTagInsert = false;
  bool sawPayloadInsert = false;
  for (const auto& block : entry.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::InsertField ||
          statement.destinationOrdinal() != staged) {
        continue;
      }
      if (statement.fieldIndex() == 0) {
        ZC_REQUIRE(statement.storedValue().isConstant());
        ZC_EXPECT(statement.storedValue().constantValue().bits() == 0);
        sawTagInsert = true;
      } else if (statement.fieldIndex() == 1) {
        ZC_EXPECT(statement.storedValue().localOrdinal() ==
                  success.statements()[0].destinationOrdinal());
        sawPayloadInsert = true;
      }
    }
  }
  ZC_EXPECT(sawTagInsert);
  ZC_EXPECT(sawPayloadInsert);
}

ZC_TEST("MIR to LIR builds ZomPanicInfo metadata for a forced unwrap") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch() -> i32 raises str { return 42; }
fn entry() -> i32 raises bool { return fetch()!!; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto& call = ending(entry, TerminatorKind::ExternCall);
  ZC_REQUIRE(call.callArguments().size() == 1);
  const auto& pointer = call.callArguments()[0];
  ZC_REQUIRE(!pointer.isConstant());
  uint32_t infoSlot = 0;
  for (const auto& block : entry.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::TakeAddress &&
          statement.destinationOrdinal() == pointer.localOrdinal()) {
        infoSlot = statement.sourceOrdinal();
      }
    }
  }
  ZC_REQUIRE(infoSlot != 0);
  // The aggregate is the exact C ABI order: kind, file, line, column,
  // byteStart, byteEnd, message, payload, backtrace, taskId.
  uint32_t kindField = UINT32_MAX;
  uint32_t lineField = UINT32_MAX;
  uint32_t columnField = UINT32_MAX;
  uint32_t byteStartField = UINT32_MAX;
  uint32_t byteEndField = UINT32_MAX;
  bool sawFileName = false;
  for (const auto& block : entry.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::InsertField ||
          statement.destinationOrdinal() != infoSlot) {
        continue;
      }
      const auto& stored = statement.storedValue();
      switch (statement.fieldIndex()) {
        case 0:
          ZC_REQUIRE(stored.isConstant());
          kindField = static_cast<uint32_t>(stored.constantValue().bits());
          break;
        case 1: {
          ZC_REQUIRE(stored.isStringConstant());
          const auto bytes = stored.stringConstantValue().bytes();
          const auto expected = "main.zom"_zc;
          ZC_REQUIRE(bytes.size() == expected.size());
          for (size_t index = 0; index < bytes.size(); ++index) {
            ZC_EXPECT(bytes[index] == static_cast<uint8_t>(expected[index]));
          }
          sawFileName = true;
          break;
        }
        case 2:
          ZC_REQUIRE(stored.isConstant());
          lineField = static_cast<uint32_t>(stored.constantValue().bits());
          break;
        case 3:
          ZC_REQUIRE(stored.isConstant());
          columnField = static_cast<uint32_t>(stored.constantValue().bits());
          break;
        case 4:
          ZC_REQUIRE(stored.isConstant());
          byteStartField = static_cast<uint32_t>(stored.constantValue().bits());
          break;
        case 5:
          ZC_REQUIRE(stored.isConstant());
          byteEndField = static_cast<uint32_t>(stored.constantValue().bits());
          break;
        default:
          break;
      }
    }
  }
  ZC_EXPECT(kindField == 0);
  ZC_EXPECT(sawFileName);
  const auto source = fixture.sourceText();
  size_t start = 0;
  for (size_t index = 0; index + 9 <= source.size(); ++index) {
    if (source.slice(index, index + 9) == "fetch()!!"_zc) {
      start = index;
      break;
    }
  }
  uint32_t line = 1;
  uint32_t column = 1;
  for (size_t index = 0; index < start; ++index) {
    if (source[index] == '\n') {
      ++line;
      column = 1;
    } else {
      ++column;
    }
  }
  ZC_EXPECT(lineField == line);
  ZC_EXPECT(columnField == column);
  ZC_EXPECT(byteStartField == start);
  ZC_EXPECT(byteEndField == start + 9);
}

ZC_TEST("MIR to LIR rejects forced unwrap without verified source provenance") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch() -> i32 raises str { return 42; }
fn entry() -> i32 raises bool { return fetch()!!; }
)zom"_zc);
  const auto lowered = lowerSource(fixture, true, false);
  ZC_REQUIRE(lowered.is<UnsupportedFeature>());
  ZC_EXPECT(lowered.get<UnsupportedFeature>().reason.contains("valid source file and span"_zc));
}

ZC_TEST("MIR to LIR reuses one panic carrier and runtime symbol across sites") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch() -> i32 raises str { return 42; }
fn entry() -> i32 raises bool {
    let first = fetch()!!;
    let second = fetch()!!;
    return first + second;
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  uint32_t externCalls = 0;
  uint32_t infoSlots = 0;
  for (const auto& block : entry.blocks()) {
    if (block.terminator().kind() == TerminatorKind::ExternCall) { ++externCalls; }
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::TakeAddress) { ++infoSlots; }
    }
  }
  // Both `!!` sites call the same cached runtime declaration ordinal.
  ZC_EXPECT(externCalls == 2);
  ZC_EXPECT(infoSlots == 2);
  ZC_EXPECT(module.externalSymbols().size() == 1);
}

ZC_TEST("MIR to LIR lowers a multi-residual error union in canonical tag order") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch() -> i32 raises bool | str { return 1; }
fn answer() -> i32 raises bool | str { return fetch()?!; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& fetch = sourceFunction(fixture, module, "fetch"_zc);
  const auto& answer = sourceFunction(fixture, module, "answer"_zc);
  // Tag zero is the i32 success; bool (tag one) and str (tag two) follow the
  // canonical residual key order.
  const auto fields = module.aggregateTypes().fields(fetch.returnCarrier());
  ZC_REQUIRE(fields.size() == 4);
  ZC_EXPECT(fields[0].name == "tag"_zc);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[1].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[2].type == integer(IntegerBitWidth::Bit1));
  ZC_EXPECT(fields[3].type == ValueType::pointer(0));
  ZC_EXPECT(answer.returnCarrier() == fetch.returnCarrier());
  // The propagation answer re-tags each active source residual onto its
  // enclosing tag: success -> 1, bool -> 2, str -> 3.
  zc::HashSet<uint32_t> payloadFields;
  for (const auto& block : answer.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::InsertField || statement.fieldIndex() == 0) {
        continue;
      }
      payloadFields.insert(statement.fieldIndex());
    }
  }
  ZC_EXPECT(payloadFields.contains(1));
  ZC_EXPECT(payloadFields.contains(2));
  ZC_EXPECT(payloadFields.contains(3));
}

ZC_TEST("MIR to LIR keeps opposite error-union roles as separate carriers") {
  const mir::MirPipelineFixture fixture(R"zom(
fn first() -> i32 raises str { return 1; }
fn second(value: str) -> str raises i32 { return value; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& first = sourceFunction(fixture, module, "first"_zc);
  const auto& second = sourceFunction(fixture, module, "second"_zc);
  ZC_EXPECT(first.returnCarrier() != second.returnCarrier());
  const auto firstFields = module.aggregateTypes().fields(first.returnCarrier());
  ZC_REQUIRE(firstFields.size() == 3);
  ZC_EXPECT(firstFields[1].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(firstFields[2].type == ValueType::pointer(0));
  const auto secondFields = module.aggregateTypes().fields(second.returnCarrier());
  ZC_REQUIRE(secondFields.size() == 3);
  ZC_EXPECT(secondFields[1].type == ValueType::pointer(0));
  ZC_EXPECT(secondFields[2].type == integer(IntegerBitWidth::Bit32));
  // Each body constructs its own success payload into field one.
  const auto payloadInsert = [](const Function& function) -> const Statement* {
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() == StatementKind::InsertField && statement.fieldIndex() == 1) {
          return &statement;
        }
      }
    }
    return nullptr;
  };
  const auto* firstInsert = payloadInsert(first);
  ZC_REQUIRE(firstInsert != nullptr);
  ZC_EXPECT(firstInsert->storedValue().isConstant());
  ZC_EXPECT(firstInsert->storedValue().constantValue().bits() == 1);
  const auto* secondInsert = payloadInsert(second);
  ZC_REQUIRE(secondInsert != nullptr);
  ZC_EXPECT(secondInsert->storedValue().localOrdinal() != 0);
}

ZC_TEST("Equal-width payloads preserve the success role of each source local") {
  const mir::MirPipelineFixture fixture(R"zom(
fn first(value: i32) -> i32 raises u32 { return value; }
fn second(value: u32) -> u32 raises i32 { return value; }
fn left(value: i32) -> i32 raises u32 { return first(value)?!; }
fn right(value: u32) -> u32 raises i32 { return second(value)?!; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  for (const auto name : {"left"_zc, "right"_zc}) {
    const auto& function = sourceFunction(fixture, module, name);
    const auto& decision = ending(function, TerminatorKind::CondBranch);
    const auto& success = function.blocks()[decision.condTrueTarget().ordinal() - 1];
    const auto& residual = function.blocks()[decision.condFalseTarget().ordinal() - 1];
    ZC_REQUIRE(success.statements().size() > 0 && residual.statements().size() > 0);
    ZC_REQUIRE(success.statements()[0].kind() == StatementKind::ExtractField);
    ZC_REQUIRE(residual.statements()[0].kind() == StatementKind::ExtractField);
    ZC_EXPECT(success.statements()[0].fieldIndex() == 1);
    ZC_EXPECT(residual.statements()[0].fieldIndex() == 2);
  }
}

ZC_TEST("MIR to LIR carries a raising function-value call through its role carrier") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch(value: i32) -> i32 raises str { return value; }
fn apply(reader: fn(i32) -> i32 raises str, value: i32) -> i32 raises str {
  return reader(value)?!;
}
fn start() -> i32 raises str { return apply(fetch, 41)?!; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& apply = sourceFunction(fixture, module, "apply"_zc);
  const auto& fetch = sourceFunction(fixture, module, "fetch"_zc);
  const auto& call = ending(apply, TerminatorKind::IndirectCall);
  ZC_EXPECT(call.indirectReturnCarrier() == fetch.returnCarrier());
  ZC_REQUIRE(call.indirectParameterCarriers().size() == 1);
  ZC_EXPECT(call.indirectParameterCarriers()[0] == integer(IntegerBitWidth::Bit32));
  // The forwarded call names the same role carrier the direct function returns.
  const auto& start = sourceFunction(fixture, module, "start"_zc);
  const auto& direct = ending(start, TerminatorKind::Call);
  ZC_REQUIRE(direct.calleeIndex() < module.functions().size());
  ZC_EXPECT(module.functions()[direct.calleeIndex()].returnCarrier() == fetch.returnCarrier());
}

ZC_TEST("MIR to LIR decodes a raising process entry into an exit status") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch() -> i32 raises str { return 42; }
fn entry() -> i32 raises bool { return fetch()!!; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const Function* wrapper = nullptr;
  for (const auto& function : module.functions()) {
    if (function.symbolName() == "zom.module_init"_zc) wrapper = &function;
  }
  ZC_REQUIRE(wrapper != nullptr);
  ZC_EXPECT(wrapper->returnCarrier() == integer(IntegerBitWidth::Bit32));
  ZC_REQUIRE(wrapper->parameters().size() == 0);
  ZC_REQUIRE(wrapper->blocks().size() == 4);
  const auto& call = wrapper->blocks()[0].terminator();
  ZC_REQUIRE(call.kind() == TerminatorKind::Call);
  ZC_REQUIRE(call.calleeIndex() < module.functions().size());
  ZC_EXPECT(module.functions()[call.calleeIndex()].returnCarrier().kind() ==
            ValueTypeKind::Aggregate);
  const auto& probe = wrapper->blocks()[1];
  ZC_REQUIRE(probe.statements().size() == 2);
  ZC_EXPECT(probe.statements()[0].kind() == StatementKind::ExtractField);
  ZC_EXPECT(probe.statements()[0].fieldIndex() == 0);
  ZC_EXPECT(probe.statements()[1].kind() == StatementKind::Compare);
  ZC_REQUIRE(probe.terminator().kind() == TerminatorKind::CondBranch);
  const auto& success = wrapper->blocks()[2];
  ZC_REQUIRE(success.statements().size() == 1);
  ZC_EXPECT(success.statements()[0].kind() == StatementKind::ExtractField);
  ZC_EXPECT(success.statements()[0].fieldIndex() == 1);
  ZC_REQUIRE(success.terminator().kind() == TerminatorKind::ReturnLocal);
  const auto& error = wrapper->blocks()[3].terminator();
  ZC_REQUIRE(error.kind() == TerminatorKind::ReturnInteger);
  ZC_EXPECT(error.returnIntegerValue().bits() == 1);
}

ZC_TEST("MIR to LIR reports the triple when the native target ABI is unavailable") {
  tests::TestSemanticTypeContext types;
  const auto registry = mir::test_detail::mirTargetRegistry();
  const auto selection = mir::test_detail::mirVerifiedTargetSelection(registry);
  const auto result =
      MirToLirLowering::lowerModule({}, types.semanticTypes(), selection.targetSpec());
  ZC_REQUIRE(result.is<UnsupportedFeature>());
  ZC_EXPECT(result.get<UnsupportedFeature>().reason ==
            "no native ABI for target x86_64-zom-none"_zc);
}

ZC_TEST("MIR to LIR gives a non-escaping existential stack storage and a dispatch table") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Animal { fn speak(this) -> i32; }
struct Dog { tag: i32, }
impl Animal for Dog { fn speak(this) -> i32 { return 41; } }
fn callSpeak(a: dyn Animal) -> i32 { return a.speak(); }
fn entry() -> i32 {
  let dog = Dog { tag: 8 };
  return callSpeak(dog);
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  ZC_EXPECT(module.globals().size() == 0);
  ZC_REQUIRE(module.vtables().size() == 1);
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  const auto& address = operation(entry, StatementKind::TakeAddress);
  const auto& table = operation(entry, StatementKind::VtableAddr);
  ZC_EXPECT(table.vtableOrdinal() == module.vtables()[0].ordinal());
  const auto& call = ending(entry, TerminatorKind::Call);
  ZC_REQUIRE(call.callArguments().size() == 1);
  ZC_REQUIRE(call.calleeIndex() < module.functions().size());
  const auto& target = module.functions()[call.calleeIndex()];
  ZC_EXPECT(target.owner() == sourceFunction(fixture, module, "callSpeak"_zc).owner());
  ZC_REQUIRE(target.parameters().size() == 1);
  const auto carrier = target.parameters()[0].carrier();
  const auto fields = module.aggregateTypes().fields(carrier);
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].type == ValueType::pointer(0));
  ZC_EXPECT(fields[1].type == ValueType::pointer(0));
  size_t inserted = 0;
  for (const auto& block : entry.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::InsertField ||
          statement.destinationOrdinal() != call.callArguments()[0].localOrdinal())
        continue;
      ZC_REQUIRE(statement.fieldIndex() < 2);
      ZC_EXPECT(statement.storedValue().localOrdinal() == (statement.fieldIndex() == 0
                                                               ? address.destinationOrdinal()
                                                               : table.destinationOrdinal()));
      ++inserted;
    }
  }
  ZC_EXPECT(inserted == 2);
}

ZC_TEST("MIR to LIR writes residual error-union values into the residual payload slot") {
  using namespace type::semantic;
  tests::TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(PrimitiveKind::I32);
  const auto f64 = types.internPrimitive(PrimitiveKind::F64);
  zc::Vector<identity::SemanticTypeId> alternatives;
  alternatives.add(i32);
  alternatives.add(f64);
  const auto sum = types.internType(TypeData(UnionTypeData{zc::mv(alternatives)}));

  constexpr ir::CompactSpan span{ir::SourceFileId::ModuleSource, 1, 7};
  const auto scope = ZC_REQUIRE_NONNULL(mir::MirSourceScopeId::fromOrdinal(1));
  const auto block = ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(1));
  const auto valueLocal = ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(1));
  const auto payloadLocal = ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(2));
  const mir::MirPlace value(valueLocal, sum, {}, sum);
  const mir::MirPlace payload(payloadLocal, f64, {}, f64);
  constexpr uint64_t bits = 0x3ff8000000000000ULL;
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::assign(
      value.clone(),
      mir::MirRvalue::errorUnion(
          sum, i32, f64, 1,
          mir::MirOperand::constant(f64, checker::signature::CanonicalConstValue::float64(bits))),
      mir::MirInitializationKind::Initialize, span));
  statements.add(mir::MirStatement::assign(
      payload.clone(), mir::MirRvalue::extractField(mir::MirOperand::copy(value.clone()), 1, f64),
      mir::MirInitializationKind::Initialize, span));
  mir::MirFunction body{tests::testDefinition(0),
                        mir::MirFunctionKind::Function,
                        identity::DefinitionKind::Function,
                        f64,
                        span,
                        {},
                        {},
                        {}};
  body.sourceScopes.add(mir::MirSourceScope{scope, zc::none, span});
  body.locals.add(
      mir::MirLocalDeclaration{valueLocal, mir::MirLocalKind::Temporary, sum, scope, span});
  body.locals.add(
      mir::MirLocalDeclaration{payloadLocal, mir::MirLocalKind::FunctionResult, f64, scope, span});
  body.blocks.add(mir::MirBasicBlock{
      block, scope, zc::mv(statements),
      mir::MirTerminator::returnValue(mir::MirOperand::copy(payload.clone()), span)});
  const auto module = requireModule(
      MirToLirLowering::lowerModule(zc::arrayPtr(&body, 1), types.semanticTypes(), zc::none));
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& result = module.functions()[0];
  ZC_REQUIRE(result.locals().size() == 3);
  const auto fields = module.aggregateTypes().fields(result.locals()[0].carrier());
  ZC_REQUIRE(fields.size() == 3);
  ZC_EXPECT(fields[0].name == "tag"_zc);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[1].type == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(fields[2].type == ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64)));
  ZC_REQUIRE(result.blocks().size() == 1);
  const auto lowered = result.blocks()[0].statements();
  ZC_REQUIRE(lowered.size() == 5);
  const auto staged = result.locals()[2].ordinal();
  ZC_EXPECT(lowered[0].kind() == StatementKind::ZeroInitialize);
  ZC_EXPECT(lowered[0].destinationOrdinal() == staged);
  ZC_EXPECT(lowered[1].kind() == StatementKind::InsertField);
  ZC_EXPECT(lowered[1].destinationOrdinal() == staged);
  ZC_EXPECT(lowered[1].fieldIndex() == 0);
  ZC_REQUIRE(lowered[1].storedValue().isConstant());
  ZC_EXPECT(lowered[1].storedValue().constantValue().bits() == 1);
  ZC_EXPECT(lowered[2].kind() == StatementKind::InsertField);
  ZC_EXPECT(lowered[2].destinationOrdinal() == staged);
  ZC_EXPECT(lowered[2].fieldIndex() == 2);
  ZC_REQUIRE(lowered[2].storedValue().isFloatConstant());
  ZC_EXPECT(lowered[2].storedValue().floatConstantValue().bits() == bits);
  ZC_EXPECT(lowered[3].kind() == StatementKind::Assign);
  ZC_EXPECT(lowered[3].destinationOrdinal() == valueLocal.ordinal());
  ZC_EXPECT(lowered[3].value().localOrdinal() == staged);
  ZC_EXPECT(lowered[4].kind() == StatementKind::ExtractField);
  ZC_EXPECT(lowered[4].sourceOrdinal() == valueLocal.ordinal());
  ZC_EXPECT(lowered[4].fieldIndex() == 2);
  ZC_EXPECT(ending(result, TerminatorKind::ReturnLocal).returnLocalOrdinal() ==
            lowered[4].destinationOrdinal());
}

constexpr ir::CompactSpan kMirSpan{ir::SourceFileId::ModuleSource, 1, 7};

mir::MirLocalId mirLocal(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(ordinal));
}

mir::MirBlockId mirBlock(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(ordinal));
}

mir::MirSourceScopeId mirScope() {
  return ZC_REQUIRE_NONNULL(mir::MirSourceScopeId::fromOrdinal(1));
}

mir::MirPlace place(uint32_t ordinal, identity::SemanticTypeId type) {
  return mir::MirPlace(mirLocal(ordinal), type, {}, type);
}

mir::MirOperand integerUse(identity::SemanticTypeId type, uint64_t value) {
  return mir::MirOperand::constant(type,
                                   checker::signature::CanonicalConstValue::integer(
                                       checker::signature::CanonicalInteger::fromScalar(
                                           checker::signature::IntegerSign::NonNegative, value)));
}

mir::MirFunction mirFunction(uint32_t owner, identity::SemanticTypeId result) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{mirScope(), zc::none, kMirSpan});
  return {tests::testDefinition(owner),
          mir::MirFunctionKind::Function,
          identity::DefinitionKind::Function,
          result,
          kMirSpan,
          zc::mv(scopes),
          {},
          {}};
}

void declareLocal(mir::MirFunction& function, identity::SemanticTypeId type,
                  mir::MirLocalKind kind = mir::MirLocalKind::Temporary) {
  function.locals.add(
      mir::MirLocalDeclaration{mirLocal(static_cast<uint32_t>(function.locals.size() + 1)), kind,
                               type, mirScope(), kMirSpan});
}

void appendBlock(mir::MirFunction& function, mir::MirTerminator&& terminator,
                 zc::Vector<mir::MirStatement>&& statements = {}) {
  const uint32_t ordinal = static_cast<uint32_t>(function.blocks.size() + 1);
  function.blocks.add(mir::MirBasicBlock{ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(ordinal)),
                                         mirScope(), zc::mv(statements), zc::mv(terminator)});
}

LoweringResult lowerCustomFunctions(const mir::MirPipelineFixture& fixture,
                                    zc::ArrayPtr<const mir::MirFunction> functions,
                                    zc::ArrayPtr<const NativeDropAction> drops = {},
                                    zc::ArrayPtr<const mir::MirGlobalDeclaration> globals = {},
                                    bool includeIdentity = true) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  zc::Maybe<const checker::CheckerIdentityAuthority&> identityView;
  if (includeIdentity) identityView = ZC_REQUIRE_NONNULL(identities);
  auto target = target::CanonicalTargetSpec::from(
      "x86_64-unknown-linux-gnu"_zc, "e-p:64:64"_zc, "generic"_zc, {}, "gnu"_zc,
      target::BackendPanicStrategy::Abort, target::ObjectFormat::Elf);
  ZC_REQUIRE(target != zc::none);
  const auto source = fixture.sourceText();
  return MirToLirLowering::lowerModule(
      functions, ZC_REQUIRE_NONNULL(types), ZC_REQUIRE_NONNULL(target), {},
      LoweringMetadata{session.getVerifiedSignatureFacts(),
                       identityView,
                       session.getFrozenCoherenceView(),
                       session.getImportedSignatureViews(),
                       drops,
                       {"main.zom"_zc, zc::arrayPtr(source.begin(), source.size())}},
      globals);
}

identity::SemanticTypeId mirOperandSemanticType(const mir::MirOperand& operand) {
  if (operand.kind() == mir::MirOperandKind::Constant) { return operand.constantValue().type; }
  return operand.place().resultType();
}

ZC_TEST("Source constant powers evaluate the base once across widths and aliases") {
  const mir::MirPipelineFixture fixture(R"zom(
fn base(value: i32) -> i32 { return value + 1; }
fn power(value: i32) -> i32 { return base(value) ** 5; }
fn zero(value: i32) -> i32 { return base(value) ** 0; }
fn one(value: i32) -> i32 { return base(value) ** 1; }
fn mutate(value: i32) -> i32 {
  mut result: i32 = value;
  result = result ** 5;
  return result;
}
fn wide(value: u64) -> u64 { return value ** 13; }
fn narrow(value: i8) -> i8 { return value ** 2; }
fn entry() -> i32 { return power(2); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  struct Case {
    zc::StringPtr name;
    size_t calls;
    size_t products;
  };
  const Case cases[] = {{"power"_zc, 1, 3},  {"zero"_zc, 1, 0}, {"one"_zc, 1, 0},
                        {"mutate"_zc, 0, 3}, {"wide"_zc, 0, 5}, {"narrow"_zc, 0, 1}};
  for (const auto& testCase : cases) {
    const auto& function = sourceFunction(fixture, module, testCase.name);
    size_t calls = 0;
    size_t products = 0;
    for (const auto& block : function.blocks()) {
      if (block.terminator().kind() == TerminatorKind::Call) ++calls;
      for (const auto& statement : block.statements()) {
        if (statement.kind() != StatementKind::Arithmetic) continue;
        ZC_REQUIRE(statement.arithmeticOp() == ArithmeticOp::Mul);
        ++products;
      }
    }
    ZC_EXPECT(calls == testCase.calls);
    ZC_EXPECT(products == testCase.products);
  }
  const auto& wide = sourceFunction(fixture, module, "wide"_zc);
  ZC_EXPECT(wide.returnCarrier() == integer(IntegerBitWidth::Bit64));
  const auto& narrow = sourceFunction(fixture, module, "narrow"_zc);
  ZC_EXPECT(narrow.returnCarrier() == integer(IntegerBitWidth::Bit8));
}

ZC_TEST("Source dynamic and floating powers stay unsupported") {
  {
    const mir::MirPipelineFixture fixture(
        "fn power(a: i32, b: i32) -> i32 { let z: i32 = a ** b; return z; }"_zc);
    const auto result = lowerSource(fixture);
    ZC_REQUIRE(result.is<UnsupportedFeature>());
    ZC_EXPECT(result.get<UnsupportedFeature>().reason.contains(
        "power requires an integer base and a non-negative constant integer exponent"_zc));
  }
  {
    const mir::MirPipelineFixture fixture("fn power(x: f64) -> f64 { return x ** 2.0; }"_zc);
    const auto result = lowerSource(fixture);
    ZC_REQUIRE(result.is<UnsupportedFeature>());
    ZC_EXPECT(result.get<UnsupportedFeature>().reason.contains(
        "power requires an integer base and a non-negative constant integer exponent"_zc));
  }
}

ZC_TEST("Source zero-sized values lower through structs arrays tuples and closures") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Empty {}
struct Holder { mut marker: (), value: i32 }
fn make_holder() -> Holder { return Holder { marker: (), value: 41 }; }
fn read_holder() -> i32 {
  let h = Holder { marker: (), value: 41 };
  return h.value;
}
fn write_holder() -> i32 {
  mut h = Holder { marker: (), value: 40 };
  h.marker = ();
  return h.value;
}
fn zero_array() -> i32 {
  let values: [i32; 0] = [];
  return 3;
}
fn unit_array() -> i32 {
  let values: [(); 2] = [(), ()];
  return 4;
}
fn tuple_unit() -> i32 {
  let pair: ((), i32) = ((), 41);
  return pair.1;
}
fn empty_struct() -> i32 {
  let e = Empty {};
  return 5;
}
fn take_empty(e: Empty) -> i32 { return 6; }
fn closure_unit(seed: i32) -> i32 {
  let e = Empty {};
  let f = fn() -> Empty { return e; };
  let produced = f();
  return take_empty(produced) + seed;
}
fn entry() -> i32 { return read_holder(); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& read = sourceFunction(fixture, module, "read_holder"_zc);
  ZC_EXPECT(read.locals().size() >= 1);
  const auto& holder = sourceFunction(fixture, module, "make_holder"_zc);
  const auto fields = module.aggregateTypes().fields(holder.returnCarrier());
  ZC_REQUIRE(fields.size() == 1);
  ZC_EXPECT(fields[0].type == integer(IntegerBitWidth::Bit32));
  const auto& zeroArray = sourceFunction(fixture, module, "zero_array"_zc);
  const auto& unitArray = sourceFunction(fixture, module, "unit_array"_zc);
  const auto& tuple = sourceFunction(fixture, module, "tuple_unit"_zc);
  const auto& empty = sourceFunction(fixture, module, "empty_struct"_zc);
  const auto& closure = sourceFunction(fixture, module, "closure_unit"_zc);
  ZC_EXPECT(zeroArray.blocks().size() == 1);
  ZC_EXPECT(unitArray.blocks().size() == 1);
  ZC_EXPECT(tuple.blocks().size() >= 1);
  ZC_EXPECT(empty.blocks().size() >= 1);
  ZC_EXPECT(closure.parameters().size() == 1);
}

ZC_TEST("Source unit and unit-raising entries synthesize exit-status wrappers") {
  {
    const mir::MirPipelineFixture fixture("fn entry() -> () { return (); }"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const Function* wrapper = nullptr;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) wrapper = &function;
    }
    ZC_REQUIRE(wrapper != nullptr);
    ZC_EXPECT(wrapper->returnCarrier() == integer(IntegerBitWidth::Bit32));
    ZC_REQUIRE(wrapper->blocks().size() == 2);
    const auto& call = wrapper->blocks()[0].terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_EXPECT(!call.hasCallDestination());
    const auto& done = wrapper->blocks()[1].terminator();
    ZC_REQUIRE(done.kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(done.returnIntegerValue().bits() == 0);
  }
  {
    const mir::MirPipelineFixture fixture(
        "struct Empty {}\nfn entry() -> () raises Empty { return (); }"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const Function* wrapper = nullptr;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) wrapper = &function;
    }
    ZC_REQUIRE(wrapper != nullptr);
    ZC_EXPECT(wrapper->returnCarrier() == integer(IntegerBitWidth::Bit32));
    ZC_REQUIRE(wrapper->blocks().size() == 4);
    const auto& done = wrapper->blocks()[1];
    ZC_REQUIRE(done.statements().size() == 2);
    ZC_EXPECT(done.statements()[0].kind() == StatementKind::ExtractField);
    ZC_EXPECT(done.statements()[0].fieldIndex() == 0);
    const auto& success = wrapper->blocks()[2].terminator();
    ZC_REQUIRE(success.kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(success.returnIntegerValue().bits() == 0);
    const auto& error = wrapper->blocks()[3].terminator();
    ZC_REQUIRE(error.kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(error.returnIntegerValue().bits() == 1);
  }
  {
    const mir::MirPipelineFixture fixture("fn entry() -> () raises i32 { return (); }"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const Function* wrapper = nullptr;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) wrapper = &function;
    }
    ZC_REQUIRE(wrapper != nullptr);
    ZC_REQUIRE(wrapper->blocks().size() == 4);
    const auto& success = wrapper->blocks()[2].terminator();
    ZC_REQUIRE(success.kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(success.returnIntegerValue().bits() == 0);
  }
  {
    const mir::MirPipelineFixture fixture(
        "struct Empty {}\nfn entry() -> i32 raises Empty { return 42; }"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const Function* wrapper = nullptr;
    for (const auto& function : module.functions()) {
      if (function.symbolName() == "zom.module_init"_zc) wrapper = &function;
    }
    ZC_REQUIRE(wrapper != nullptr);
    ZC_REQUIRE(wrapper->blocks().size() == 4);
    const auto& success = wrapper->blocks()[2];
    ZC_REQUIRE(success.statements().size() == 1);
    ZC_EXPECT(success.statements()[0].kind() == StatementKind::ExtractField);
    ZC_EXPECT(success.statements()[0].fieldIndex() == 1);
    ZC_REQUIRE(success.terminator().kind() == TerminatorKind::ReturnLocal);
  }
}

ZC_TEST("Source error unions with zero-sized components lower all role mappings") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Empty {}
fn give() -> i32 raises Empty { return 42; }
fn unit_raise() -> () raises i32 { return (); }
fn both_unit() -> () raises Empty { return (); }
fn entry() -> i32 {
  unit_raise()!!;
  both_unit()!!;
  return give()!!;
}
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& give = sourceFunction(fixture, module, "give"_zc);
  const auto& unitRaise = sourceFunction(fixture, module, "unit_raise"_zc);
  const auto& bothUnit = sourceFunction(fixture, module, "both_unit"_zc);
  const auto giveFields = module.aggregateTypes().fields(give.returnCarrier());
  ZC_REQUIRE(giveFields.size() == 2);
  ZC_EXPECT(giveFields[0].name == "tag"_zc);
  ZC_EXPECT(giveFields[1].type == integer(IntegerBitWidth::Bit32));
  const auto unitFields = module.aggregateTypes().fields(unitRaise.returnCarrier());
  ZC_REQUIRE(unitFields.size() == 2);
  ZC_EXPECT(unitFields[1].type == integer(IntegerBitWidth::Bit32));
  const auto bothFields = module.aggregateTypes().fields(bothUnit.returnCarrier());
  ZC_REQUIRE(bothFields.size() == 1);
  ZC_EXPECT(bothFields[0].name == "tag"_zc);
}

ZC_TEST("Source enum downcasts resolve distinct variant payload offsets") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Mixed { Number(i32), Fraction(f64), Pair(str, i16) }
fn makeNumber(value: i32) -> Mixed { return Mixed::Number(value); }
fn makeFraction(value: f64) -> Mixed { return Mixed::Fraction(value); }
fn makePair(text: str, value: i16) -> Mixed { return Mixed::Pair(text, value); }
fn ref_f64(value: &f64) -> f64 { return *value; }
fn entry() -> i32 { return 0; }
)zom"_zc);
  using identity::SemanticTypeId;
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  const auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  SemanticTypeId enumType;
  SemanticTypeId i32Type;
  SemanticTypeId f64Type;
  SemanticTypeId strType;
  SemanticTypeId i16Type;
  SemanticTypeId refF64Type;
  identity::DefId numberVariant;
  identity::DefId fractionVariant;
  identity::DefId pairVariant;
  for (const auto& function : fixture.builtMir().functions()) {
    auto definition = ZC_REQUIRE_NONNULL(identities).definition(function.owner);
    if (definition == zc::none) continue;
    const auto name = ZC_ASSERT_NONNULL(definition).record().name();
    for (const auto& block : function.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& value = statement.assignmentValue().value;
        if (value.kind() != mir::MirRvalueKind::NominalAggregate) continue;
        const auto& aggregate = value.nominalAggregateValue();
        if (aggregate.elements.size() < 2) continue;
        enumType = aggregate.type;
        const auto variant = aggregate.elements[0].field;
        const auto payload = mirOperandSemanticType(aggregate.elements[1].operand);
        if (name == "makeNumber"_zc) {
          numberVariant = variant;
          i32Type = payload;
        } else if (name == "makeFraction"_zc) {
          fractionVariant = variant;
          f64Type = payload;
        } else if (name == "makePair"_zc) {
          pairVariant = variant;
          strType = payload;
          i16Type = mirOperandSemanticType(aggregate.elements[2].operand);
        }
      }
    }
  }
  ZC_REQUIRE(enumType.isValid());
  ZC_REQUIRE(numberVariant.isValid());
  ZC_REQUIRE(fractionVariant.isValid());
  ZC_REQUIRE(pairVariant.isValid());
  ZC_REQUIRE(i32Type.isValid() && f64Type.isValid() && strType.isValid() && i16Type.isValid());
  for (const auto& function : fixture.builtMir().functions()) {
    for (const auto& local : function.locals) {
      const auto lookup = ZC_REQUIRE_NONNULL(types).get(local.type);
      if (!lookup.is<type::SemanticTypeLookup>()) continue;
      const auto& data = lookup.get<type::SemanticTypeLookup>().data();
      if (data.is<type::semantic::ReferenceTypeData>() &&
          data.get<type::semantic::ReferenceTypeData>().referent == f64Type) {
        refF64Type = local.type;
      }
    }
  }
  ZC_REQUIRE(refF64Type.isValid());

  const auto makeRead = [&](identity::DefId variant, SemanticTypeId payloadType,
                            uint32_t payloadIndex) {
    auto function = mirFunction(42, payloadType);
    declareLocal(function, enumType, mir::MirLocalKind::Parameter);
    zc::Vector<mir::MirProjection> downcast;
    downcast.add(mir::MirProjection::downcast(variant, enumType, enumType));
    downcast.add(mir::MirProjection::positionalField(payloadIndex, enumType, payloadType));
    mir::MirPlace field(mirLocal(1), enumType, zc::mv(downcast), payloadType);
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::copy(zc::mv(field)), kMirSpan));
    return function;
  };
  auto fractionRead = makeRead(fractionVariant, f64Type, 1);
  auto numberRead = makeRead(numberVariant, i32Type, 1);
  auto pairRead = makeRead(pairVariant, i16Type, 2);
  auto loneRead = [&] {
    auto function = mirFunction(43, f64Type);
    declareLocal(function, enumType, mir::MirLocalKind::Parameter);
    zc::Vector<mir::MirProjection> downcast;
    downcast.add(mir::MirProjection::downcast(fractionVariant, enumType, f64Type));
    mir::MirPlace field(mirLocal(1), enumType, zc::mv(downcast), f64Type);
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::copy(zc::mv(field)), kMirSpan));
    return function;
  }();
  auto writeFraction = [&] {
    auto function = mirFunction(44, i32Type);
    declareLocal(function, enumType, mir::MirLocalKind::Parameter);
    declareLocal(function, f64Type, mir::MirLocalKind::Parameter);
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::downcast(fractionVariant, enumType, enumType));
    projections.add(mir::MirProjection::positionalField(1, enumType, f64Type));
    mir::MirPlace field(mirLocal(1), enumType, zc::mv(projections), f64Type);
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::assign(
        zc::mv(field), mir::MirRvalue::use(mir::MirOperand::copy(place(2, f64Type))),
        mir::MirInitializationKind::Overwrite, kMirSpan));
    appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32Type, 1), kMirSpan),
                zc::mv(statements));
    return function;
  }();
  auto borrowFraction = [&] {
    auto function = mirFunction(45, refF64Type);
    declareLocal(function, enumType, mir::MirLocalKind::Parameter);
    declareLocal(function, refF64Type);
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::downcast(fractionVariant, enumType, enumType));
    projections.add(mir::MirProjection::positionalField(1, enumType, f64Type));
    mir::MirPlace field(mirLocal(1), enumType, zc::mv(projections), f64Type);
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::borrowCreation(
        place(2, refF64Type), mir::MirBorrowKind::Shared, zc::mv(field), kMirSpan));
    appendBlock(
        function,
        mir::MirTerminator::returnValue(mir::MirOperand::copy(place(2, refF64Type)), kMirSpan),
        zc::mv(statements));
    return function;
  }();
  const mir::MirFunction bodies[] = {zc::mv(numberRead),    zc::mv(fractionRead),
                                     zc::mv(pairRead),      zc::mv(loneRead),
                                     zc::mv(writeFraction), zc::mv(borrowFraction)};
  const auto result = lowerCustomFunctions(fixture, bodies);
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) { ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr()); }
  auto& module = result.get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  ZC_REQUIRE(module.functions().size() == 6);
  const auto fields =
      module.aggregateTypes().fields(module.functions()[0].parameters()[0].carrier());
  struct ScalarLayout {
    uint32_t bytes;
    uint32_t alignment;
  };
  const auto scalarLayout = [](ValueType type) -> ScalarLayout {
    if (type.kind() == ValueTypeKind::Pointer) return {8, 8};
    if (type.kind() == ValueTypeKind::Float) return {8, 8};
    ZC_REQUIRE(type.kind() == ValueTypeKind::Integer);
    const uint32_t bytes = (static_cast<unsigned>(type.integerWidth()) + 7) / 8;
    return {bytes, bytes};
  };
  const auto expectedOffset = [&](ValueType fieldType) {
    uint32_t offset = 0;
    for (size_t index = 0; index < fields.size(); ++index) {
      const auto& field = fields[index];
      const auto layout = scalarLayout(field.type);
      offset = (offset + layout.alignment - 1) & ~(layout.alignment - 1);
      if (index > 0 && field.type == fieldType) return offset;
      offset += layout.bytes;
    }
    ZC_FAIL_REQUIRE("missing enum payload field");
    return uint32_t{0};
  };
  const auto expectedF64 =
      expectedOffset(ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64)));
  const auto expectedI16 = expectedOffset(integer(IntegerBitWidth::Bit16));
  const auto expectedI32 = expectedOffset(integer(IntegerBitWidth::Bit32));
  const auto loadOffset = [](const Function& function) {
    uint32_t offset = 0xffffffffU;
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() == StatementKind::LoadField) { offset = statement.fieldOffsetBytes(); }
      }
    }
    return offset;
  };
  ZC_EXPECT(loadOffset(module.functions()[0]) == expectedI32);
  ZC_EXPECT(loadOffset(module.functions()[1]) == expectedF64);
  ZC_EXPECT(loadOffset(module.functions()[2]) == expectedI16);
  ZC_EXPECT(loadOffset(module.functions()[3]) == expectedF64);
  uint32_t storeOffset = 0xffffffffU;
  for (const auto& block : module.functions()[4].blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::StoreField) continue;
      storeOffset = statement.fieldOffsetBytes();
      ZC_REQUIRE(!statement.storedValue().isConstant());
      ZC_EXPECT(statement.storedValue().localOrdinal() ==
                module.functions()[4].parameters()[1].ordinal());
    }
  }
  ZC_EXPECT(storeOffset == expectedF64);
  uint32_t borrowOffset = 0xffffffffU;
  for (const auto& block : module.functions()[5].blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::OffsetAddress) continue;
      ZC_REQUIRE(statement.right().isConstant());
      borrowOffset = static_cast<uint32_t>(statement.right().constantValue().bits());
      ZC_EXPECT(statement.fieldOffsetBytes() == 1);
    }
  }
  ZC_EXPECT(borrowOffset == expectedF64);
  ZC_EXPECT(expectedF64 != expectedI32);
}

ZC_TEST("Source multi-variant enum reads and drops distinct payload fields") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
enum Load { Weight(i32), ParcelBox(Parcel), Other(str) }
fn makeParcel(value: i32) -> Parcel { return Parcel { value: value }; }
fn dropHeld(value: i32) -> i32 {
  let held = Load::ParcelBox(makeParcel(value));
  return 7;
}
fn matchLoad(load: Load) -> i32 {
  return match (load) {
    when Load::Weight(weight) => weight;
    when Load::ParcelBox(parcel) => parcel.value;
    when Load::Other(_) => 3;
  };
}
fn entry() -> i32 { return matchLoad(Load::Weight(41)); }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto destructor = definitionOfKind(fixture, identity::DefinitionKind::Destructor);
  const auto destructorIndex = functionIndex(module, destructor);
  size_t destructorCalls = 0;
  for (const auto& function : module.functions()) {
    for (const auto& block : function.blocks()) {
      const auto& ending = block.terminator();
      if (ending.kind() == TerminatorKind::Call && ending.calleeIndex() == destructorIndex) {
        ++destructorCalls;
      }
    }
  }
  ZC_EXPECT(destructorCalls >= 1);
  const auto& matchLoad = sourceFunction(fixture, module, "matchLoad"_zc);
  ZC_EXPECT(matchLoad.parameters().size() == 1);
  const auto fields = module.aggregateTypes().fields(matchLoad.parameters()[0].carrier());
  ZC_REQUIRE(fields.size() >= 2);
}

ZC_TEST("Downcast drop cleanup checks the variant tag and addresses its payload") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
enum Load { Weight(i32), ParcelBox(Parcel), Other(str) }
fn makeParcel(value: i32) -> Parcel { return Parcel { value: value }; }
fn peek(parcel: &Parcel) -> i32 { return parcel.value; }
fn dropHeld(value: i32) -> i32 {
  let held = Load::ParcelBox(makeParcel(value));
  return 7;
}
fn entry() -> i32 { return 0; }
)zom"_zc);
  using identity::SemanticTypeId;
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  const auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  SemanticTypeId parcelType;
  SemanticTypeId enumType;
  SemanticTypeId i32Type;
  SemanticTypeId unitType;
  identity::DefId parcelVariant;
  for (const auto& function : fixture.builtMir().functions()) {
    if (function.sourceDefinitionKind == identity::DefinitionKind::Destructor) {
      unitType = function.resultType;
    }
    auto definition = ZC_REQUIRE_NONNULL(identities).definition(function.owner);
    if (definition == zc::none) continue;
    const auto name = ZC_ASSERT_NONNULL(definition).record().name();
    if (name == "makeParcel"_zc) { i32Type = function.locals[0].type; }
    for (const auto& block : function.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& value = statement.assignmentValue().value;
        if (value.kind() != mir::MirRvalueKind::NominalAggregate) continue;
        const auto& aggregate = value.nominalAggregateValue();
        if (name == "makeParcel"_zc) {
          parcelType = aggregate.type;
        } else if (aggregate.elements.size() >= 2) {
          const auto payload = mirOperandSemanticType(aggregate.elements[1].operand);
          if (payload == parcelType) {
            enumType = aggregate.type;
            parcelVariant = aggregate.elements[0].field;
          }
        }
      }
    }
  }
  ZC_REQUIRE(parcelType.isValid());
  ZC_REQUIRE(enumType.isValid());
  ZC_REQUIRE(i32Type.isValid());
  ZC_REQUIRE(unitType.isValid());
  ZC_REQUIRE(parcelVariant.isValid());
  SemanticTypeId parcelReference;
  for (const auto& function : fixture.builtMir().functions()) {
    for (const auto& local : function.locals) {
      const auto lookup = ZC_REQUIRE_NONNULL(types).get(local.type);
      if (!lookup.is<type::SemanticTypeLookup>()) continue;
      const auto& data = lookup.get<type::SemanticTypeLookup>().data();
      if (data.is<type::semantic::ReferenceTypeData>() &&
          data.get<type::semantic::ReferenceTypeData>().referent == parcelType) {
        parcelReference = local.type;
      }
    }
  }
  ZC_REQUIRE(parcelReference.isValid());
  auto destructor = mirFunction(90, unitType);
  destructor.sourceDefinitionKind = identity::DefinitionKind::Destructor;
  declareLocal(destructor, parcelReference, mir::MirLocalKind::Parameter);
  appendBlock(destructor, mir::MirTerminator::returnVoid(kMirSpan));
  auto custom = mirFunction(91, i32Type);
  declareLocal(custom, enumType, mir::MirLocalKind::Parameter);
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::downcast(parcelVariant, enumType, enumType));
  projections.add(mir::MirProjection::positionalField(1, enumType, parcelType));
  mir::MirPlace droppedPlace(mirLocal(1), enumType, zc::mv(projections), parcelType);
  appendBlock(custom, mir::MirTerminator::returnValue(integerUse(i32Type, 1), kMirSpan));
  NativeDropAction dropAction{NativeDropKind::Logical,
                              custom.owner,
                              mirBlock(1),
                              zc::none,
                              droppedPlace,
                              NativeDeclaredDrop{destructor.owner},
                              false};
  const mir::MirFunction bodies[] = {zc::mv(custom), zc::mv(destructor)};
  const auto result = lowerCustomFunctions(fixture, bodies, zc::arrayPtr(&dropAction, 1));
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) { ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr()); }
  auto& module = result.get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  ZC_REQUIRE(module.functions().size() == 2);
  const auto& lowered = module.functions()[0];
  const auto fields = module.aggregateTypes().fields(lowered.parameters()[0].carrier());
  struct Layout {
    uint32_t bytes;
    uint32_t alignment;
  };
  const auto layoutOf = [&](auto&& self, ValueType type) -> Layout {
    if (type.kind() == ValueTypeKind::Pointer || type.kind() == ValueTypeKind::Float) {
      return {8, 8};
    }
    if (type.kind() == ValueTypeKind::Integer) {
      const uint32_t bytes = (static_cast<unsigned>(type.integerWidth()) + 7) / 8;
      return {bytes, bytes};
    }
    ZC_REQUIRE(type.kind() == ValueTypeKind::Aggregate);
    uint32_t bytes = 0;
    uint32_t alignment = 1;
    for (const auto& field : module.aggregateTypes().fields(type)) {
      const auto member = self(self, field.type);
      bytes = (bytes + member.alignment - 1) & ~(member.alignment - 1);
      bytes += member.bytes;
      if (member.alignment > alignment) alignment = member.alignment;
    }
    return {(bytes + alignment - 1) & ~(alignment - 1), alignment};
  };
  uint32_t expectedOffset = 0;
  bool foundPayload = false;
  uint32_t offset = 0;
  for (size_t index = 0; index < fields.size(); ++index) {
    const auto layout = layoutOf(layoutOf, fields[index].type);
    offset = (offset + layout.alignment - 1) & ~(layout.alignment - 1);
    if (index > 0 && fields[index].type.kind() == ValueTypeKind::Aggregate) {
      expectedOffset = offset;
      foundPayload = true;
    }
    offset += layout.bytes;
  }
  ZC_REQUIRE(foundPayload);
  ZC_REQUIRE(lowered.blocks().size() == 3);
  const auto& guard = lowered.blocks()[0].terminator();
  ZC_REQUIRE(guard.kind() == TerminatorKind::SwitchInt);
  ZC_EXPECT(guard.switchArms().size() == 1);
  ZC_EXPECT(guard.switchArms()[0].target.ordinal() == 2);
  ZC_EXPECT(guard.switchDefaultTarget().ordinal() == 3);
  uint32_t addressOffset = 0xffffffffU;
  for (const auto& statement : lowered.blocks()[1].statements()) {
    if (statement.kind() != StatementKind::OffsetAddress) continue;
    ZC_REQUIRE(statement.right().isConstant());
    addressOffset = static_cast<uint32_t>(statement.right().constantValue().bits());
  }
  ZC_EXPECT(addressOffset == expectedOffset);
  const auto& cleanup = lowered.blocks()[1].terminator();
  ZC_REQUIRE(cleanup.kind() == TerminatorKind::Call);
  ZC_EXPECT(cleanup.calleeIndex() == 1);
  ZC_EXPECT(!cleanup.hasCallDestination());
  ZC_REQUIRE(cleanup.callArguments().size() == 1);
  ZC_EXPECT(!cleanup.callArguments()[0].isConstant());
  ZC_EXPECT(lowered.blocks()[2].terminator().kind() == TerminatorKind::ReturnInteger);
}

mir::MirFunction globalAccessFunction(identity::SemanticTypeId resultType,
                                      identity::SemanticTypeId localType, mir::MirRvalue&& rvalue) {
  auto function = mirFunction(0, resultType);
  declareLocal(function, localType);
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::assign(place(1, localType), zc::mv(rvalue),
                                           mir::MirInitializationKind::Initialize, kMirSpan));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::copy(place(1, localType)), kMirSpan),
              zc::mv(statements));
  return function;
}

identity::SemanticTypeId fixtureFunctionResultType(const mir::MirPipelineFixture& fixture,
                                                   zc::StringPtr name) {
  auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  for (const auto& function : fixture.builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
      if (definition.record().name() == name) return function.resultType;
    }
  }
  ZC_FAIL_REQUIRE("missing fixture function", name);
}

const mir::MirGlobalDeclaration& fixtureGlobal(const mir::MirPipelineFixture& fixture,
                                               identity::DefinitionKind kind) {
  for (const auto& global : fixture.builtMir().globals()) {
    if (global.definitionKind == kind) return global;
  }
  ZC_FAIL_REQUIRE("missing fixture global");
}

ZC_TEST("Global load lowering rejects invalid declarations and carriers") {
  {
    const mir::MirPipelineFixture fixture(R"zom(
let stored: i32 = 3;
fn other(value: i64) -> i64 { return value; }
)zom"_zc);
    const auto& stored = fixtureGlobal(fixture, identity::DefinitionKind::Static);
    const auto otherType = fixtureFunctionResultType(fixture, "other"_zc);
    {
      auto function =
          globalAccessFunction(stored.type, stored.type,
                               mir::MirRvalue::globalLoad(tests::testDefinition(99), stored.type));
      const auto result = lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {},
                                               fixture.builtMir().globals());
      ZC_EXPECT(result.is<UnsupportedFeature>());
    }
    {
      auto function = globalAccessFunction(
          otherType, otherType, mir::MirRvalue::globalLoad(stored.definition, otherType));
      const auto result = lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {},
                                               fixture.builtMir().globals());
      ZC_EXPECT(result.is<UnsupportedFeature>());
    }
    {
      auto function = globalAccessFunction(
          stored.type, stored.type, mir::MirRvalue::globalLoad(stored.definition, stored.type));
      const auto result = lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {},
                                               fixture.builtMir().globals());
      ZC_REQUIRE(result.is<Module>());
      const auto& lowered = result.get<Module>();
      bool loaded = false;
      for (const auto& function : lowered.functions()) {
        for (const auto& block : function.blocks()) {
          for (const auto& statement : block.statements()) {
            if (statement.kind() == StatementKind::GlobalLoad && statement.globalOrdinal() != 0) {
              loaded = true;
            }
          }
        }
      }
      ZC_EXPECT(loaded);
      ZC_EXPECT(LirStructuralVerifier::verify(lowered) == zc::none);
    }
    {
      auto function = globalAccessFunction(
          otherType, otherType, mir::MirRvalue::globalLoad(stored.definition, stored.type));
      const auto result = lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {},
                                               fixture.builtMir().globals());
      ZC_EXPECT(result.is<UnsupportedFeature>());
    }
  }
  {
    const mir::MirPipelineFixture fixture("const seed: i32 = 1;"_zc);
    const auto& seed = fixtureGlobal(fixture, identity::DefinitionKind::Constant);
    auto function = globalAccessFunction(seed.type, seed.type,
                                         mir::MirRvalue::globalLoad(seed.definition, seed.type));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
struct Empty {}
let empty: Empty = Empty {};
fn borrow() -> &Empty { return &empty; }
fn number(value: i32) -> i32 { return value; }
)zom"_zc);
    const auto& empty = fixtureGlobal(fixture, identity::DefinitionKind::Static);
    const auto i32Type = fixtureFunctionResultType(fixture, "number"_zc);
    auto function = globalAccessFunction(i32Type, i32Type,
                                         mir::MirRvalue::globalLoad(empty.definition, empty.type));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
}

ZC_TEST("External global lowering rejects missing identity and import authority") {
  {
    const mir::MirPipelineFixture fixture(R"zom(
let stored: i32 = 3;
fn other(value: i64) -> i64 { return value; }
)zom"_zc);
    const auto& stored = fixtureGlobal(fixture, identity::DefinitionKind::Static);
    auto function =
        globalAccessFunction(stored.type, stored.type,
                             mir::MirRvalue::globalLoad(tests::testDefinition(99), stored.type));
    const auto result = lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, {}, false);
    ZC_EXPECT(result.is<InvalidMir>());
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
let stored: i32 = 3;
fn answer() -> i32 { return stored; }
)zom"_zc);
    auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
    ZC_REQUIRE(identities != zc::none);
    identity::DefId answerDefinition;
    for (const auto& function : fixture.builtMir().functions()) {
      ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
        if (definition.record().name() == "answer"_zc) answerDefinition = function.owner;
      }
    }
    ZC_REQUIRE(answerDefinition.isValid());
    const auto i32Type = fixtureFunctionResultType(fixture, "answer"_zc);
    auto function = globalAccessFunction(i32Type, i32Type,
                                         mir::MirRvalue::globalLoad(answerDefinition, i32Type));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<InvalidMir>());
  }
}

ZC_TEST("Global address lowering rejects invalid declarations and result types") {
  const mir::MirPipelineFixture fixture(R"zom(
const seed: i32 = 1;
let stored: i32 = 2;
fn borrow() -> &i32 { return &stored; }
)zom"_zc);
  const auto& seed = fixtureGlobal(fixture, identity::DefinitionKind::Constant);
  const auto& stored = fixtureGlobal(fixture, identity::DefinitionKind::Static);
  const auto refType = fixtureFunctionResultType(fixture, "borrow"_zc);
  {
    auto function =
        globalAccessFunction(refType, refType,
                             mir::MirRvalue::globalAddr(tests::testDefinition(99),
                                                        zc::Vector<mir::MirProjection>(), refType));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
  {
    auto function = globalAccessFunction(
        refType, refType,
        mir::MirRvalue::globalAddr(seed.definition, zc::Vector<mir::MirProjection>(), refType));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
  {
    auto function = globalAccessFunction(
        stored.type, stored.type,
        mir::MirRvalue::globalAddr(stored.definition, zc::Vector<mir::MirProjection>(), refType));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
  {
    auto function = globalAccessFunction(
        refType, refType,
        mir::MirRvalue::globalAddr(stored.definition, zc::Vector<mir::MirProjection>(), refType));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_REQUIRE(result.is<Module>());
    const auto& lowered = result.get<Module>();
    bool addressed = false;
    for (const auto& function : lowered.functions()) {
      for (const auto& block : function.blocks()) {
        for (const auto& statement : block.statements()) {
          if (statement.kind() == StatementKind::GlobalAddr && statement.globalOrdinal() != 0) {
            addressed = true;
          }
        }
      }
    }
    ZC_EXPECT(addressed);
    ZC_EXPECT(LirStructuralVerifier::verify(lowered) == zc::none);
  }
  {
    auto function =
        globalAccessFunction(refType, refType,
                             mir::MirRvalue::globalAddr(
                                 stored.definition, zc::Vector<mir::MirProjection>(), stored.type));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
  {
    auto function = globalAccessFunction(
        refType, refType,
        mir::MirRvalue::globalAddr(stored.definition, zc::Vector<mir::MirProjection>(),
                                   identity::SemanticTypeId{}));
    const auto result =
        lowerCustomFunctions(fixture, zc::arrayPtr(&function, 1), {}, fixture.builtMir().globals());
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
}

zc::String syntheticInitSymbol(char fill) {
  zc::Vector<char> text;
  for (size_t index = 0; index < 64; ++index) text.add(fill);
  text.add('\0');
  return zc::str("zom.module.init.", zc::StringPtr(text.begin(), text.size() - 1));
}

size_t countExternCallsTo(const Module& module, const Function& function, zc::StringPtr symbol) {
  size_t count = 0;
  for (const auto& block : function.blocks()) {
    const auto& terminator = block.terminator();
    if (terminator.kind() != TerminatorKind::ExternCall) continue;
    const uint32_t ordinal = terminator.externSymbolOrdinal();
    if (ordinal == 0 || ordinal > module.externalSymbols().size()) continue;
    if (module.externalSymbols()[ordinal - 1].symbol() == symbol) ++count;
  }
  return count;
}

const Function* functionBySymbol(const Module& module, zc::StringPtr symbol) {
  for (const auto& function : module.functions()) {
    if (function.symbolName() == symbol) return &function;
  }
  return nullptr;
}

uint32_t functionOrdinalBySymbol(const Module& module, zc::StringPtr symbol) {
  const auto functions = module.functions();
  for (uint32_t index = 0; index < functions.size(); ++index) {
    if (functions[index].symbolName() == symbol) return index;
  }
  ZC_FAIL_REQUIRE("missing module function symbol", symbol);
}

size_t countStatements(const Function& function, StatementKind kind) {
  size_t count = 0;
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == kind) ++count;
    }
  }
  return count;
}

size_t countTerminators(const Function& function, TerminatorKind kind) {
  size_t count = 0;
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == kind) ++count;
  }
  return count;
}

const ExternalSymbol* externalBySymbol(const Module& module, zc::StringPtr symbol) {
  for (const auto& declaration : module.externalSymbols()) {
    if (declaration.symbol() == symbol) return &declaration;
  }
  return nullptr;
}

ZC_TEST("Source dynamic mutable globals lower to a hidden initializer and root coordinator") {
  const mir::MirPipelineFixture fixture(R"zom(
mut seed: i32 = 1;
mut derived: i32 = seed + 1;
fn main() -> i32 { return 0; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& info = module.moduleInitialization();
  ZC_REQUIRE(info.definesModuleInit);
  ZC_REQUIRE(info.moduleInitSymbol.size() == 16 + 64);
  ZC_EXPECT(info.moduleInitSymbol.startsWith("zom.module.init."_zc));
  ZC_REQUIRE(info.emitsCoordinator);
  ZC_REQUIRE(info.coordinatorOrder.size() == 1u);
  ZC_EXPECT(info.coordinatorOrder[0].asPtr() == info.moduleInitSymbol.asPtr());

  const Function* init = functionBySymbol(module, info.moduleInitSymbol.asPtr());
  ZC_REQUIRE(init != nullptr);
  ZC_EXPECT(init->linkage() == FunctionLinkage::External);
  ZC_EXPECT(init->visibility() == FunctionVisibility::Hidden);
  ZC_EXPECT(init->returnCarrier() == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(init->parameters().size() == 0u);
  ZC_EXPECT(countStatements(*init, StatementKind::GlobalStore) == 1u);
  ZC_EXPECT(countStatements(*init, StatementKind::GlobalLoad) == 1u);
  ZC_EXPECT(countTerminators(*init, TerminatorKind::ReturnInteger) == 1u);

  const Function* coordinator = functionBySymbol(module, "zom.module_init"_zc);
  ZC_REQUIRE(coordinator != nullptr);
  ZC_EXPECT(coordinator->linkage() == FunctionLinkage::External);
  ZC_EXPECT(coordinator->visibility() == FunctionVisibility::Default);
  ZC_EXPECT(coordinator->returnCarrier() == integer(IntegerBitWidth::Bit32));
  ZC_EXPECT(countTerminators(*coordinator, TerminatorKind::Call) == 2u);
  const auto* entry = functionBySymbol(module, "zom.entry"_zc);
  ZC_REQUIRE(entry != nullptr);
  ZC_EXPECT(entry->linkage() == FunctionLinkage::Internal);

  const uint32_t initOrdinal = functionOrdinalBySymbol(module, info.moduleInitSymbol.asPtr());
  const uint32_t entryOrdinal = functionOrdinalBySymbol(module, "zom.entry"_zc);
  zc::Vector<uint32_t> callees;
  for (const auto& block : coordinator->blocks()) {
    if (block.terminator().kind() == TerminatorKind::Call) {
      callees.add(block.terminator().calleeIndex());
    }
  }
  ZC_REQUIRE(callees.size() == 2u);
  ZC_EXPECT(callees[0] == initOrdinal);
  ZC_EXPECT(callees[1] == entryOrdinal);

  size_t writable = 0;
  size_t readOnly = 0;
  for (const auto& global : module.globals()) {
    if (!global.isSourceBinding()) continue;
    if (global.storageClass() == GlobalStorageClass::Writable) ++writable;
    if (global.storageClass() == GlobalStorageClass::ReadOnly) ++readOnly;
  }
  ZC_EXPECT(writable == 2u);
  ZC_EXPECT(readOnly == 0u);
  for (const auto& declaration : module.externalSymbols()) {
    ZC_EXPECT(declaration.kind() != ExternalSymbolKind::ModuleInitializer);
    ZC_EXPECT(!declaration.symbol().startsWith("zom_test_init_trace"_zc));
  }
}

ZC_TEST("Source dynamic mutable aggregates floats arrays structs and enums lower") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Point { x: f64, y: f64 }
enum Color { Red, Green(f64) }
mut base: f64 = 1.5;
mut ratio: f64 = 2.5;
mut shifted: f64 = ratio + 0.5;
mut values: [f64; 2] = [base, 2.0];
mut point: Point = Point { x: base, y: 4.0 };
mut color: Color = Color::Green(base);
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& info = module.moduleInitialization();
  ZC_REQUIRE(info.definesModuleInit);
  ZC_REQUIRE(info.emitsCoordinator);
  ZC_EXPECT(info.coordinatorOrder.size() == 1u);
  const Function* init = functionBySymbol(module, info.moduleInitSymbol.asPtr());
  ZC_REQUIRE(init != nullptr);
  ZC_EXPECT(countStatements(*init, StatementKind::GlobalStore) == 4u);
  ZC_EXPECT(countStatements(*init, StatementKind::InsertField) >= 3u);
  ZC_EXPECT(countStatements(*init, StatementKind::Arithmetic) >= 1u);
  const Function* coordinator = functionBySymbol(module, "zom.module_init"_zc);
  ZC_REQUIRE(coordinator != nullptr);
  ZC_EXPECT(countTerminators(*coordinator, TerminatorKind::Call) == 1u);
  ZC_EXPECT(countTerminators(*coordinator, TerminatorKind::ReturnInteger) == 1u);
  const auto& returned = coordinator->blocks().back().terminator();
  ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnInteger);
  ZC_EXPECT(returned.returnIntegerValue().bits() == 0u);
  ZC_EXPECT(module.globals().size() == 6u);
}

ZC_TEST("Source dynamic mutable initializers lower unary binary comparisons and enums") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Choice { None, Value(i32) }
mut seed: i32 = 7;
mut flag: bool = true;
mut mask: u32 = 5;
mut plus: i32 = +seed;
mut negated: i32 = -seed;
mut inverted: bool = !flag;
mut complement: u32 = ~mask;
mut sum: i32 = seed + 2;
mut diff: i32 = seed - 2;
mut product: i32 = seed * 2;
mut quotient: i32 = seed / 2;
mut remainder: i32 = seed % 3;
mut shifted_left: i32 = seed << 1;
mut shifted_right: i32 = seed >> 1;
mut unsigned_shifted: u32 = mask >>> 1;
mut bit_and: i32 = seed & 3;
mut bit_or: i32 = seed | 4;
mut bit_xor: i32 = seed ^ 1;
mut bool_and: bool = flag && inverted;
mut bool_or: bool = flag || inverted;
mut eq: bool = seed == 7;
mut ne: bool = seed != 7;
mut lt: bool = seed < 9;
mut le: bool = seed <= 7;
mut gt: bool = seed > 3;
mut ge: bool = seed >= 7;
mut choice: Choice = Choice::Value(seed);
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& info = module.moduleInitialization();
  ZC_REQUIRE(info.definesModuleInit);
  ZC_REQUIRE(info.emitsCoordinator);
  ZC_EXPECT(info.coordinatorOrder.size() == 1u);
  const Function* init = functionBySymbol(module, info.moduleInitSymbol.asPtr());
  ZC_REQUIRE(init != nullptr);
  ZC_EXPECT(countStatements(*init, StatementKind::GlobalStore) >= 24u);
  ZC_EXPECT(countStatements(*init, StatementKind::Compare) >= 7u);
  ZC_EXPECT(countStatements(*init, StatementKind::Arithmetic) >= 10u);
  ZC_EXPECT(countStatements(*init, StatementKind::InsertField) >= 1u);
  size_t writable = 0;
  for (const auto& global : module.globals()) {
    if (global.isSourceBinding() && global.storageClass() == GlobalStorageClass::Writable) {
      ++writable;
    }
  }
  ZC_EXPECT(writable >= 24u);
  const Function* coordinator = functionBySymbol(module, "zom.module_init"_zc);
  ZC_REQUIRE(coordinator != nullptr);
  ZC_EXPECT(countTerminators(*coordinator, TerminatorKind::Call) >= 1u);
}

ZC_TEST("Source float runtime negation subtracts from IEEE negative zero") {
  const mir::MirPipelineFixture fixture(R"zom(
mut seed32: f32 = 1.0;
mut negated32: f32 = -seed32;
mut seed64: f64 = 1.0;
mut negated64: f64 = -seed64;
fn main() -> i32 { return 0; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& info = module.moduleInitialization();
  ZC_REQUIRE(info.definesModuleInit);
  const Function* init = functionBySymbol(module, info.moduleInitSymbol.asPtr());
  ZC_REQUIRE(init != nullptr);
  const auto binary32 = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary32));
  const auto binary64 = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  size_t negations32 = 0;
  size_t negations64 = 0;
  for (const auto& block : init->blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::Arithmetic ||
          statement.arithmeticOp() != ArithmeticOp::Sub || !statement.left().isFloatConstant()) {
        continue;
      }
      const auto& destination = bodyLocal(*init, statement.destinationOrdinal()).carrier();
      const auto& left = statement.left().floatConstantValue();
      ZC_EXPECT(!statement.right().isConstant());
      ZC_EXPECT(bodyLocal(*init, statement.right().localOrdinal()).carrier() == destination);
      ZC_EXPECT(left.carrier() == destination);
      if (destination == binary32) {
        ZC_EXPECT(left.bits() == 0x80000000ULL);
        ++negations32;
      } else if (destination == binary64) {
        ZC_EXPECT(left.bits() == 0x8000000000000000ULL);
        ++negations64;
      }
    }
  }
  ZC_EXPECT(negations32 == 1u);
  ZC_EXPECT(negations64 == 1u);
}

ZC_TEST("Source initialization trace seam emits helper calls only when enabled") {
  const mir::MirPipelineFixture fixture(R"zom(
mut seed: i32 = 1;
mut derived: i32 = seed + 1;
fn main() -> i32 { return 0; }
)zom"_zc);
  const auto plain = requireModule(lowerSource(fixture));
  for (const auto& declaration : plain.externalSymbols()) {
    ZC_EXPECT(declaration.kind() != ExternalSymbolKind::C ||
              !declaration.symbol().startsWith("zom_test_init_trace"_zc));
  }
  LoweringTestConfig config;
  config.emitTrace = true;
  const auto traced = requireModule(lowerSource(fixture, true, true, config));
  const auto* action = externalBySymbol(traced, "zom_test_init_trace_action_complete"_zc);
  const auto* moduleCall = externalBySymbol(traced, "zom_test_init_trace_module_call"_zc);
  const auto* moduleComplete = externalBySymbol(traced, "zom_test_init_trace_module_complete"_zc);
  const auto* entryCall = externalBySymbol(traced, "zom_test_init_trace_entry"_zc);
  ZC_REQUIRE(action != nullptr);
  ZC_REQUIRE(moduleCall != nullptr);
  ZC_REQUIRE(moduleComplete != nullptr);
  ZC_REQUIRE(entryCall != nullptr);
  ZC_EXPECT(action->kind() == ExternalSymbolKind::C);
  ZC_EXPECT(moduleCall->kind() == ExternalSymbolKind::C);
  ZC_EXPECT(moduleComplete->kind() == ExternalSymbolKind::C);
  ZC_EXPECT(entryCall->kind() == ExternalSymbolKind::C);
  const auto& info = traced.moduleInitialization();
  const Function* init = functionBySymbol(traced, info.moduleInitSymbol.asPtr());
  const Function* coordinator = functionBySymbol(traced, "zom.module_init"_zc);
  ZC_REQUIRE(init != nullptr);
  ZC_REQUIRE(coordinator != nullptr);
  ZC_EXPECT(countExternCallsTo(traced, *init, "zom_test_init_trace_action_complete"_zc) == 1u);
  ZC_EXPECT(countExternCallsTo(traced, *coordinator, "zom_test_init_trace_module_call"_zc) == 1u);
  ZC_EXPECT(countExternCallsTo(traced, *coordinator, "zom_test_init_trace_module_complete"_zc) ==
            1u);
  ZC_EXPECT(countExternCallsTo(traced, *coordinator, "zom_test_init_trace_entry"_zc) == 1u);
  ZC_EXPECT(countExternCallsTo(traced, *coordinator, "zom_test_init_trace_fallback"_zc) == 0u);
  ZC_EXPECT(countExternCallsTo(traced, *coordinator, "zom_test_init_trace_coordinator_return"_zc) ==
            0u);
}

ZC_TEST("Source init-only and fallback traces select their trace helper shapes") {
  {
    const mir::MirPipelineFixture fixture(R"zom(
mut seed: f64 = 1.0;
mut derived: f64 = seed + 2.0;
)zom"_zc);
    LoweringTestConfig config;
    config.emitTrace = true;
    const auto module = requireModule(lowerSource(fixture, true, true, config));
    const auto& info = module.moduleInitialization();
    ZC_REQUIRE(info.emitsCoordinator);
    const Function* coordinator = functionBySymbol(module, "zom.module_init"_zc);
    ZC_REQUIRE(coordinator != nullptr);
    ZC_EXPECT(countExternCallsTo(module, *coordinator, "zom_test_init_trace_entry"_zc) == 0u);
    ZC_EXPECT(countExternCallsTo(module, *coordinator, "zom_test_init_trace_fallback"_zc) == 0u);
    ZC_EXPECT(countExternCallsTo(module, *coordinator,
                                 "zom_test_init_trace_coordinator_return"_zc) == 1u);
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
let picked: i32 = 0;
mut seed: f64 = 1.0;
mut derived: f64 = seed + 2.0;
)zom"_zc);
    LoweringTestConfig config;
    config.emitTrace = true;
    const auto module = requireModule(lowerSource(fixture, true, true, config));
    const auto* fallback = externalBySymbol(module, "zom_test_init_trace_fallback"_zc);
    ZC_REQUIRE(fallback != nullptr);
    ZC_EXPECT(fallback->parameterCarriers().size() == 1u);
    ZC_EXPECT(fallback->parameterCarriers()[0] == integer(IntegerBitWidth::Bit32));
    const Function* coordinator = functionBySymbol(module, "zom.module_init"_zc);
    ZC_REQUIRE(coordinator != nullptr);
    ZC_EXPECT(countExternCallsTo(module, *coordinator, "zom_test_init_trace_entry"_zc) == 0u);
    ZC_EXPECT(countExternCallsTo(module, *coordinator,
                                 "zom_test_init_trace_coordinator_return"_zc) == 0u);
    ZC_EXPECT(countExternCallsTo(module, *coordinator, "zom_test_init_trace_fallback"_zc) == 1u);
    bool fallbackKindOne = false;
    for (const auto& block : coordinator->blocks()) {
      const auto& terminator = block.terminator();
      if (terminator.kind() != TerminatorKind::ExternCall) continue;
      const uint32_t ordinal = terminator.externSymbolOrdinal();
      ZC_REQUIRE(ordinal >= 1 && ordinal <= module.externalSymbols().size());
      const auto& symbol = module.externalSymbols()[ordinal - 1];
      if (symbol.symbol() != "zom_test_init_trace_fallback"_zc) continue;
      ZC_REQUIRE(terminator.callArguments().size() == 1u);
      const auto& argument = terminator.callArguments()[0];
      if (argument.isConstant() && argument.constantValue().bits() == 1u) {
        fallbackKindOne = true;
      }
    }
    ZC_EXPECT(fallbackKindOne);
  }
}

uint32_t secondDynamicSourceOrdinal(const mir::MirPipelineFixture& fixture) {
  zc::Vector<uint32_t> ordinals;
  for (const auto& global : fixture.builtMir().globals()) {
    if (global.runtimeInitialized && global.constantValue == zc::none) {
      ordinals.add(global.sourceOrdinal);
    }
  }
  ZC_REQUIRE(ordinals.size() >= 2u);
  return ordinals[1];
}

ZC_TEST("Source initialization fault injection emits an abort call and stops later actions") {
  const mir::MirPipelineFixture fixture(R"zom(
mut seed: i32 = 1;
mut derived: i32 = seed + 1;
mut later: i32 = derived + 1;
fn main() -> i32 { return 0; }
)zom"_zc);
  const uint32_t target = secondDynamicSourceOrdinal(fixture);
  LoweringTestConfig config;
  config.injectPanic = true;
  config.panicOrdinal = target;
  const auto module = requireModule(lowerSource(fixture, true, true, config));
  const auto* abort = externalBySymbol(module, "__zom_abort_panic"_zc);
  ZC_REQUIRE(abort != nullptr);
  ZC_EXPECT(abort->kind() == ExternalSymbolKind::Runtime);
  const auto& info = module.moduleInitialization();
  const Function* init = functionBySymbol(module, info.moduleInitSymbol.asPtr());
  ZC_REQUIRE(init != nullptr);
  bool abortCall = false;
  for (const auto& block : init->blocks()) {
    const auto& terminator = block.terminator();
    if (terminator.kind() == TerminatorKind::ExternCall) {
      const uint32_t ordinal = terminator.externSymbolOrdinal();
      if (ordinal >= 1 && ordinal <= module.externalSymbols().size() &&
          module.externalSymbols()[ordinal - 1].symbol() == "__zom_abort_panic"_zc) {
        abortCall = true;
      }
    }
  }
  ZC_EXPECT(abortCall);
  ZC_EXPECT(countTerminators(*init, TerminatorKind::Unreachable) == 1u);
  ZC_EXPECT(countStatements(*init, StatementKind::GlobalStore) == 1u);
  ZC_EXPECT(countTerminators(*init, TerminatorKind::ReturnInteger) == 0u);

  LoweringTestConfig missing;
  missing.injectPanic = true;
  missing.panicOrdinal = 9999;
  ZC_EXPECT(lowerSource(fixture, true, true, missing).is<InvalidMir>());
}

ZC_TEST("Source invalid named entry blocks fallback and coordinator emission") {
  const mir::MirPipelineFixture fixture(R"zom(
mut seed: i32 = 1;
mut derived: i32 = seed + 1;
fn main(value: i32) -> i32 { return value; }
)zom"_zc);
  const auto module = requireModule(lowerSource(fixture));
  const auto& info = module.moduleInitialization();
  ZC_EXPECT(info.blockedInvalidEntry);
  ZC_EXPECT(info.invalidEntryName == "main"_zc);
  ZC_EXPECT(!info.emitsCoordinator);
  ZC_EXPECT(info.coordinatorOrder.size() == 0u);
  ZC_EXPECT(functionBySymbol(module, "zom.module_init"_zc) == nullptr);
  ZC_EXPECT(functionBySymbol(module, "zom.entry"_zc) == nullptr);
  const Function* init = functionBySymbol(module, info.moduleInitSymbol.asPtr());
  ZC_REQUIRE(init != nullptr);
  ZC_EXPECT(init->visibility() == FunctionVisibility::Hidden);
}

ZC_TEST("Source coordinator targets preserve canonical order and reject invalid plans") {
  const mir::MirPipelineFixture fixture(R"zom(
mut seed: i32 = 1;
mut derived: i32 = seed + 1;
fn main() -> i32 { return 0; }
)zom"_zc);
  const auto baseline = requireModule(lowerSource(fixture));
  const auto ownSymbol = zc::str(baseline.moduleInitialization().moduleInitSymbol.asPtr());
  const auto externalSymbol = syntheticInitSymbol('a');
  {
    zc::Vector<ModuleInitializationTarget> targets;
    targets.add(ModuleInitializationTarget{zc::str(externalSymbol.asPtr()), false});
    targets.add(ModuleInitializationTarget{zc::str(ownSymbol.asPtr()), true});
    LoweringTestConfig config;
    config.order = targets.asPtr();
    const auto module = requireModule(lowerSource(fixture, true, true, config));
    const auto& info = module.moduleInitialization();
    ZC_REQUIRE(info.emitsCoordinator);
    ZC_REQUIRE(info.coordinatorOrder.size() == 2u);
    ZC_EXPECT(info.coordinatorOrder[0].asPtr() == externalSymbol.asPtr());
    ZC_EXPECT(info.coordinatorOrder[1].asPtr() == ownSymbol.asPtr());
    const auto* declaration = externalBySymbol(module, externalSymbol.asPtr());
    ZC_REQUIRE(declaration != nullptr);
    ZC_EXPECT(declaration->kind() == ExternalSymbolKind::ModuleInitializer);
    const Function* coordinator = functionBySymbol(module, "zom.module_init"_zc);
    ZC_REQUIRE(coordinator != nullptr);
    ZC_EXPECT(countTerminators(*coordinator, TerminatorKind::ExternCall) == 1u);
    ZC_EXPECT(countTerminators(*coordinator, TerminatorKind::Call) == 2u);
  }
  {
    zc::Vector<ModuleInitializationTarget> targets;
    targets.add(ModuleInitializationTarget{zc::str(ownSymbol.asPtr()), true});
    targets.add(ModuleInitializationTarget{zc::str(ownSymbol.asPtr()), true});
    LoweringTestConfig config;
    config.order = targets.asPtr();
    ZC_EXPECT(lowerSource(fixture, true, true, config).is<InvalidMir>());
  }
  {
    zc::Vector<ModuleInitializationTarget> targets;
    targets.add(ModuleInitializationTarget{zc::str(externalSymbol.asPtr()), false});
    LoweringTestConfig config;
    config.order = targets.asPtr();
    ZC_EXPECT(lowerSource(fixture, true, true, config).is<InvalidMir>());
  }
  {
    zc::Vector<ModuleInitializationTarget> targets;
    targets.add(ModuleInitializationTarget{zc::str(ownSymbol.asPtr()), false});
    LoweringTestConfig config;
    config.order = targets.asPtr();
    ZC_EXPECT(lowerSource(fixture, true, true, config).is<InvalidMir>());
  }
  {
    zc::Vector<ModuleInitializationTarget> targets;
    targets.add(ModuleInitializationTarget{zc::str("not.an.init"_zc), false});
    LoweringTestConfig config;
    config.order = targets.asPtr();
    ZC_EXPECT(lowerSource(fixture, true, true, config).is<InvalidMir>());
  }
}

ZC_TEST("Zero-dynamic modules keep the compatibility entry and static mutable image") {
  {
    const mir::MirPipelineFixture fixture(R"zom(
struct Pair { a: i32, b: i32 }
let pair: Pair = Pair { a: 1, b: 2 };
)zom"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const auto& info = module.moduleInitialization();
    ZC_EXPECT(!info.definesModuleInit);
    ZC_EXPECT(!info.emitsCoordinator);
    ZC_EXPECT(info.moduleInitSymbol.size() == 0u);
    ZC_EXPECT(functionBySymbol(module, "zom.module_init"_zc) == nullptr);
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
mut seed: i32 = 1;
)zom"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const auto& info = module.moduleInitialization();
    ZC_EXPECT(!info.definesModuleInit);
    ZC_EXPECT(!info.emitsCoordinator);
    const Function* entry = functionBySymbol(module, "zom.module_init"_zc);
    ZC_REQUIRE(entry != nullptr);
    ZC_REQUIRE(module.globals().size() == 1u);
    ZC_EXPECT(module.globals()[0].storageClass() == GlobalStorageClass::Writable);
    ZC_EXPECT(countStatements(*entry, StatementKind::GlobalStore) == 0u);
    ZC_EXPECT(countStatements(*entry, StatementKind::GlobalLoad) == 1u);
  }
  {
    const mir::MirPipelineFixture fixture("fn entry() -> i32 { return 7; }"_zc);
    const auto module = requireModule(lowerSource(fixture));
    const auto& info = module.moduleInitialization();
    ZC_EXPECT(!info.definesModuleInit);
    ZC_EXPECT(!info.emitsCoordinator);
    const Function* entry = functionBySymbol(module, "zom.module_init"_zc);
    ZC_REQUIRE(entry != nullptr);
    ZC_EXPECT(entry->returnCarrier() == integer(IntegerBitWidth::Bit32));
    ZC_EXPECT(countStatements(*entry, StatementKind::GlobalStore) == 0u);
  }
}

}  // namespace
}  // namespace zomlang::compiler::lir
