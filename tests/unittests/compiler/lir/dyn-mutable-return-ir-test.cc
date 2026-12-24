// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::lir {
namespace {

using diagnostics::DiagID;
using mir::MirPipelineFixture;
using mir::MirRvalueKind;
using mir::MirStatementKind;

LoweringResult lowerSource(const MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  const auto identities = session.materializeCheckerIdentityAuthority();
  return MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(session.getSemanticTypeStore()), zc::none,
      {},
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
}

Module lowerVerified(const MirPipelineFixture& fixture) {
  auto result = lowerSource(fixture);
  if (result.is<UnsupportedFeature>()) ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason);
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason);
  auto module = zc::mv(result).get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

const mir::MirFunction& builtFunction(const MirPipelineFixture& fixture, zc::StringPtr name) {
  const auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  for (const auto& function : fixture.builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
      if (definition.record().name() == name) return function;
    }
  }
  ZC_FAIL_REQUIRE("missing Built MIR function", name);
}

const Function& loweredFunction(const Module& module, const mir::MirFunction& built) {
  for (const auto& function : module.functions()) {
    if (function.owner() == built.owner) return function;
  }
  ZC_FAIL_REQUIRE("missing lowered function");
}

zc::String erasureDump(const MirPipelineFixture& fixture, const hir::HirErasureRecord& erasure) {
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  const auto from = types.get(erasure.sourceType);
  const auto to = types.get(erasure.targetType);
  ZC_REQUIRE(from.is<type::SemanticTypeLookup>() && to.is<type::SemanticTypeLookup>());
  return zc::str(" erase-from=", zc::encodeHex(from.get<type::SemanticTypeLookup>().key().bytes()),
                 " erase-to=", zc::encodeHex(to.get<type::SemanticTypeLookup>().key().bytes()));
}

struct ErasureCount final {
  size_t initializations = 0;
  size_t overwrites = 0;
};

ErasureCount erasures(const mir::MirFunction& function) {
  ErasureCount count;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != MirRvalueKind::Erase) continue;
      const auto& erasure = assignment.value.eraseValue();
      ZC_EXPECT(erasure.targetType == assignment.destination.resultType());
      ZC_EXPECT(erasure.sourceType != erasure.targetType);
      if (assignment.initialization == mir::MirInitializationKind::Overwrite) {
        ++count.overwrites;
      } else {
        ++count.initializations;
      }
    }
  }
  return count;
}

struct ErasureSlots final {
  zc::Vector<uint32_t> data;
  zc::Vector<uint32_t> tables;
};

void collectErasureSlots(ErasureSlots& slots, const BasicBlock& block) {
  const auto statements = block.statements();
  for (size_t index = 0; index < statements.size(); ++index) {
    const auto& table = statements[index];
    if (table.kind() != StatementKind::VtableAddr) continue;
    ZC_REQUIRE(index > 0);
    const auto& data = statements[index - 1];
    ZC_REQUIRE(data.kind() == StatementKind::TakeAddress ||
               data.kind() == StatementKind::GlobalAddr ||
               data.kind() == StatementKind::FrameSentinelAddr);
    if (data.kind() == StatementKind::TakeAddress) {
      slots.data.add(data.sourceOrdinal());
    } else {
      slots.data.add(data.destinationOrdinal());
    }
    slots.tables.add(table.vtableOrdinal());
  }
}

ErasureSlots erasureSlots(const Function& function) {
  ErasureSlots slots;
  for (const auto& block : function.blocks()) collectErasureSlots(slots, block);
  return slots;
}

size_t dispatchCount(const Function& function) {
  size_t count = 0;
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == TerminatorKind::IndirectCall) ++count;
  }
  return count;
}

const BasicBlock& targetBlock(const Function& function, LirBlockId id) {
  ZC_REQUIRE(id.ordinal() != 0 && id.ordinal() <= function.blocks().size());
  return function.blocks()[id.ordinal() - 1];
}

const Terminator& terminator(const Function& function, TerminatorKind kind) {
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == kind) return block.terminator();
  }
  ZC_FAIL_REQUIRE("missing terminator", function.symbolName());
}

void expectRejected(zc::StringPtr source, DiagID diagnostic) {
  mir::MirPipelineProbe probe(source);
  ZC_REQUIRE(probe.parsed() && probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostic));
  for (const auto code : probe.diagnosticCodes()) {
    ZC_EXPECT(code == diagnostic, static_cast<unsigned>(code));
  }
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0 && probe.mirModuleCount() == 0);
}

ZC_TEST("Mutable existential reassignment stores distinct concrete values and dispatches twice") {
  const MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct First { tag: i32, }
struct Second { tag: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 17; } }
impl Drawable for Second { fn draw(this) -> i32 { return 43; } }
fn same(first: First, next: First) -> i32 {
  mut drawn: dyn Drawable = first;
  let before = drawn.draw();
  drawn = next;
  return drawn.draw();
}
fn switched() -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  let before = drawn.draw();
  drawn = Second { tag: 29 };
  return drawn.draw();
}
)zom"_zc);
  const auto hir = fixture.sessionRef().getVerifiedHirModules();
  ZC_REQUIRE(hir.size() == 1);
  ZC_REQUIRE(hir[0].localWrites().size() == 2);
  const auto dumped = hir[0].dump();
  const auto& dump = ZC_REQUIRE_NONNULL(dumped);
  for (const auto& write : hir[0].localWrites()) {
    const auto& adjustment = ZC_REQUIRE_NONNULL(write.erasure);
    ZC_EXPECT(write.node.ordinal() < write.value.ordinal());
    ZC_EXPECT(dump.contains(zc::str("local-write h", write.node.ordinal(), " l",
                                    write.local.ordinal(), " value=h", write.value.ordinal(),
                                    " kind=overwrite", erasureDump(fixture, adjustment), "\n")));
  }
  const auto module = lowerVerified(fixture);
  ZC_EXPECT(module.vtables().size() == 2);
  for (const auto name : {"same"_zc, "switched"_zc}) {
    const auto& built = builtFunction(fixture, name);
    const auto counts = erasures(built);
    ZC_EXPECT(counts.initializations == 1 && counts.overwrites == 1);
    const auto& lir = loweredFunction(module, built);
    ZC_EXPECT(dispatchCount(lir) == 2);
    const auto slots = erasureSlots(lir);
    ZC_REQUIRE(slots.data.size() == 2 && slots.tables.size() == 2);
    ZC_EXPECT(slots.data[0] != slots.data[1]);
    ZC_EXPECT((slots.tables[0] == slots.tables[1]) == (name == "same"_zc));
  }
}

ZC_TEST("Conditional existential writes keep separate branch values and join before dispatch") {
  const MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct First { tag: i32, }
struct Second { tag: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 17; } }
impl Drawable for Second { fn draw(this) -> i32 { return 43; } }
fn maybe_replace(flag: bool) -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  if (flag) { drawn = Second { tag: 29 }; }
  return drawn.draw();
}
fn replace(flag: bool, first: First, second: Second) -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  if (flag) { drawn = second; } else { drawn = first; }
  return drawn.draw();
}
)zom"_zc);
  const auto hir = fixture.sessionRef().getVerifiedHirModules();
  ZC_REQUIRE(hir.size() == 1);
  ZC_EXPECT(hir[0].conditionalLocalWrites().size() == 2);
  ZC_REQUIRE(hir[0].localWrites().size() == 3);
  for (const auto& write : hir[0].localWrites()) ZC_EXPECT(write.erasure != zc::none);
  const auto dumped = hir[0].dump();
  const auto& dump = ZC_REQUIRE_NONNULL(dumped);
  for (const auto& branch : hir[0].conditionalLocalWrites()) {
    ZC_EXPECT(branch.node.ordinal() < branch.condition.ordinal());
    ZC_EXPECT(branch.condition.ordinal() < branch.thenWrite.ordinal());
    if (branch.elseWrite.isValid()) {
      ZC_EXPECT(branch.thenWrite.ordinal() < branch.elseWrite.ordinal());
    }
    const auto alternative =
        branch.elseWrite.isValid() ? zc::str(" else=h", branch.elseWrite.ordinal()) : zc::str("");
    ZC_EXPECT(dump.contains(zc::str("conditional-local-write h", branch.node.ordinal(),
                                    " condition=h", branch.condition.ordinal(), " then=h",
                                    branch.thenWrite.ordinal(), alternative, " type=")));
  }
  const auto module = lowerVerified(fixture);
  for (const auto name : {"maybe_replace"_zc, "replace"_zc}) {
    const auto& built = builtFunction(fixture, name);
    const bool hasElse = name == "replace"_zc;
    const auto counts = erasures(built);
    ZC_EXPECT(counts.initializations == 1 && counts.overwrites == (hasElse ? 2 : 1));
    const auto& function = loweredFunction(module, built);
    const auto& branch = terminator(function, TerminatorKind::CondBranch);
    const auto& whenTrue = targetBlock(function, branch.condTrueTarget());
    const auto& whenFalse = targetBlock(function, branch.condFalseTarget());
    ErasureSlots first;
    ErasureSlots thenSlots;
    ErasureSlots elseSlots;
    collectErasureSlots(first, function.blocks()[0]);
    collectErasureSlots(thenSlots, whenTrue);
    collectErasureSlots(elseSlots, whenFalse);
    ZC_REQUIRE(first.tables.size() == 1 && thenSlots.tables.size() == 1);
    ZC_EXPECT(first.tables[0] != thenSlots.tables[0]);
    ZC_REQUIRE(first.data.size() == 1 && thenSlots.data.size() == 1);
    ZC_EXPECT(first.data[0] != thenSlots.data[0]);
    ZC_REQUIRE(whenTrue.terminator().kind() == TerminatorKind::Goto);
    ZC_REQUIRE(whenFalse.terminator().kind() == TerminatorKind::Goto);
    const auto join = whenTrue.terminator().gotoTarget();
    ZC_EXPECT(whenFalse.terminator().gotoTarget() == join);
    if (hasElse) {
      ZC_REQUIRE(elseSlots.tables.size() == 1 && elseSlots.data.size() == 1);
      ZC_EXPECT(elseSlots.tables[0] == first.tables[0]);
      ZC_EXPECT(elseSlots.data[0] != first.data[0] && elseSlots.data[0] != thenSlots.data[0]);
    } else {
      ZC_EXPECT(elseSlots.tables.empty() && elseSlots.data.empty());
    }
    ZC_EXPECT(targetBlock(function, join).terminator().kind() == TerminatorKind::IndirectCall);
    ZC_EXPECT(dispatchCount(function) == 1);
  }
}

ZC_TEST("Discarded dyn calls remain ordered across identity and erasing writes") {
  const MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct First { tag: i32, }
struct Second { tag: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 17; } }
impl Drawable for Second { fn draw(this) -> i32 { return 43; } }
fn discard(incoming: dyn Drawable) -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  drawn = incoming;
  drawn.draw();
  drawn = Second { tag: 29 };
  drawn.draw();
  return 1;
}
)zom"_zc);
  const auto hir = fixture.sessionRef().getVerifiedHirModules();
  ZC_REQUIRE(hir.size() == 1 && hir[0].localWrites().size() == 2);
  const auto writes = hir[0].localWrites();
  ZC_EXPECT(writes[0].erasure == zc::none && writes[1].erasure != zc::none);
  ZC_EXPECT(writes[0].local == writes[1].local);
  const auto& built = builtFunction(fixture, "discard"_zc);
  const auto counts = erasures(built);
  ZC_EXPECT(counts.initializations == 1 && counts.overwrites == 1);
  const auto module = lowerVerified(fixture);
  const auto& function = loweredFunction(module, built);
  ZC_REQUIRE(dispatchCount(function) == 2);
  const auto& before = function.blocks()[0];
  ZC_REQUIRE(before.terminator().kind() == TerminatorKind::IndirectCall);
  const auto& after = targetBlock(function, before.terminator().callNormalTarget());
  ZC_REQUIRE(after.terminator().kind() == TerminatorKind::IndirectCall);
  const auto& returned = targetBlock(function, after.terminator().callNormalTarget()).terminator();
  ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnInteger);
  ZC_EXPECT(returned.returnIntegerValue().bits() == 1);
  ErasureSlots initial;
  ErasureSlots replacement;
  collectErasureSlots(initial, before);
  collectErasureSlots(replacement, after);
  ZC_REQUIRE(initial.tables.size() == 1 && replacement.tables.size() == 1);
  ZC_EXPECT(initial.tables[0] != replacement.tables[0]);
}

ZC_TEST("Dyn assignment rejects unsupported body shapes before publishing IR") {
  constexpr auto declarations = R"zom(
interface Drawable { fn draw(this) -> i32; }
struct First { tag: i32, }
struct Second { tag: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 17; } }
impl Drawable for Second { fn draw(this) -> i32 { return 43; } }
)zom"_zc;
  constexpr zc::StringPtr bodies[] = {
      R"zom(fn replace(flag: bool, replacement: Second, another: First) -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  if (flag) { drawn = replacement; drawn = another; }
  return drawn.draw();
}
)zom"_zc,
      R"zom(fn replace(flag: bool, replacement: Second) -> i32 {
  mut left: dyn Drawable = First { tag: 13 };
  mut right: dyn Drawable = First { tag: 31 };
  if (flag) { left = replacement; } else { right = replacement; }
  return left.draw();
}
)zom"_zc,
      R"zom(fn replace(flag: bool, replacement: Second) -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  if (flag == true) { drawn = replacement; }
  return drawn.draw();
}
)zom"_zc,
      R"zom(fn replace(flag: bool, replacement: Second) -> i32 {
  mut state: i32 = 5;
  mut drawn: dyn Drawable = First { tag: 13 };
  if (flag) { drawn = replacement; } else { state = 9; }
  return drawn.draw();
}
)zom"_zc,
      R"zom(fn replace(flag: bool, replacement: Second) -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  if (flag) { return 1; }
  drawn = replacement;
  return drawn.draw();
}
)zom"_zc,
      R"zom(fn replace(first: First, replacement: Second) -> i32 {
  mut drawn: dyn Drawable = first;
  mut count: i32 = 1;
  count++;
  drawn = replacement;
  return drawn.draw();
}
)zom"_zc,
      R"zom(fn replace(replacement: Second) -> i32 {
  mut state: i32 = 5;
  mut drawn: dyn Drawable = First { tag: 13 };
  drawn = replacement;
  state += 9;
  return drawn.draw();
}
)zom"_zc,
  };
  for (const auto body : bodies) {
    expectRejected(zc::str(declarations, body), DiagID::FunctionBodySemanticsUnavailable);
  }
}

ZC_TEST("Mutable existential writes accept computed aggregate replacements") {
  const MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct First { tag: i32, }
struct Second { tag: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 17; } }
impl Drawable for Second { fn draw(this) -> i32 { return 43; } }
fn replace(tag: i32) -> i32 {
  mut drawn: dyn Drawable = First { tag: 13 };
  drawn = Second { tag: tag };
  return drawn.draw();
}
)zom"_zc);
  const auto& built = builtFunction(fixture, "replace"_zc);
  const auto counts = erasures(built);
  ZC_EXPECT(counts.initializations == 1 && counts.overwrites == 1);
  const auto module = lowerVerified(fixture);
  const auto& function = loweredFunction(module, built);
  ZC_EXPECT(dispatchCount(function) == 1);
}

ZC_TEST("Discarded concrete calls and Unit fallthrough compose with dyn writes") {
  const MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct First { tag: i32, }
struct Second { tag: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 17; } }
impl Drawable for Second { fn draw(this) -> i32 { return 43; } }
fn replace(first: First, replacement: Second) {
  let other = First { tag: 1 };
  mut drawn: dyn Drawable = first;
  other.draw();
  drawn = replacement;
}
)zom"_zc);
  const auto hir = fixture.sessionRef().getVerifiedHirModules();
  ZC_REQUIRE(hir.size() == 1);
  ZC_EXPECT(hir[0].discards().size() == 1);
  const auto& built = builtFunction(fixture, "replace"_zc);
  const auto counts = erasures(built);
  ZC_EXPECT(counts.initializations == 1 && counts.overwrites == 1);
  const auto module = lowerVerified(fixture);
  const auto& function = loweredFunction(module, built);
  const auto& call = terminator(function, TerminatorKind::Call);
  const auto& after = targetBlock(function, call.callNormalTarget());
  ZC_EXPECT(after.terminator().kind() == TerminatorKind::ReturnVoid);
  ErasureSlots replacement;
  collectErasureSlots(replacement, after);
  ZC_EXPECT(replacement.tables.size() == 1);
}

ZC_TEST("Dyn writes preserve discarded inherent calls with Unit and value results") {
  const MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct First {
  tag: i32,
  fn touch(this) -> () {}
  fn amount(this) -> i32 { return 21; }
}
struct Second { tag: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 17; } }
impl Drawable for Second { fn draw(this) -> i32 { return 43; } }
fn replace(first: First, replacement: Second) {
  let other = First { tag: 13 };
  mut drawn: dyn Drawable = first;
  other.touch();
  other.amount();
  drawn = replacement;
}
)zom"_zc);
  const auto hir = fixture.sessionRef().getVerifiedHirModules();
  ZC_REQUIRE(hir.size() == 1);
  ZC_REQUIRE(hir[0].receiverCalls().size() == 2);
  ZC_REQUIRE(hir[0].discards().size() == 1);
  ZC_EXPECT(hir[0].discards()[0].value == hir[0].receiverCalls()[1].node);

  const auto& built = builtFunction(fixture, "replace"_zc);
  const auto counts = erasures(built);
  ZC_EXPECT(counts.initializations == 1 && counts.overwrites == 1);
  const auto module = lowerVerified(fixture);
  const auto& function = loweredFunction(module, built);
  const auto& firstCall = terminator(function, TerminatorKind::Call);
  const auto& secondCall = targetBlock(function, firstCall.callNormalTarget()).terminator();
  ZC_REQUIRE(secondCall.kind() == TerminatorKind::Call);
  const auto& completed = targetBlock(function, secondCall.callNormalTarget());
  ZC_EXPECT(completed.terminator().kind() == TerminatorKind::ReturnVoid);
  ErasureSlots replacement;
  collectErasureSlots(replacement, completed);
  ZC_EXPECT(replacement.tables.size() == 1);
}

ZC_TEST("Mutable existential writes handle closed generic, associated, and marker constraints") {
  const MirPipelineFixture fixture(R"zom(
interface Producer<T> { type Item; fn produce(this, item: T) -> T; }
interface Marked {}
struct First { tag: i32, }
struct Second { tag: i32, }
impl Producer<i32> for First { type Item = i64; fn produce(this, item: i32) -> i32 { return item; } }
impl Producer<i32> for Second { type Item = i64; fn produce(this, item: i32) -> i32 { return item; } }
unsafe impl Marked for First;
unsafe impl Marked for Second;
alias MarkedProducer = dyn Producer<i32><Item = i64> + Marked;
fn replace(first: First, second: Second) -> i32 {
  mut value: MarkedProducer = first;
  value = second;
  return value.produce(17);
}
)zom"_zc);
  const auto module = lowerVerified(fixture);
  const auto& built = builtFunction(fixture, "replace"_zc);
  const auto counts = erasures(built);
  ZC_EXPECT(counts.initializations == 1 && counts.overwrites == 1);
  const auto& function = loweredFunction(module, built);
  const auto slots = erasureSlots(function);
  ZC_REQUIRE(slots.tables.size() == 2);
  ZC_EXPECT(slots.tables[0] != slots.tables[1]);
  ZC_EXPECT(dispatchCount(function) == 1);
}

ZC_TEST("Mutable existential reassignment can replace a locally upcast carrier") {
  const MirPipelineFixture fixture(R"zom(
interface Base { fn read(this) -> i32; }
interface Child : Base { fn child(this) -> i32; }
struct First { tag: i32, }
struct Second { tag: i32, }
impl Base for First { fn read(this) -> i32 { return 17; } }
impl Child for First { fn child(this) -> i32 { return 29; } }
impl Base for Second { fn read(this) -> i32 { return 43; } }
fn replace(value: dyn Child, replacement: Second) -> i32 {
  mut active: dyn Base = value as dyn Base;
  active = replacement;
  return active.read();
}
)zom"_zc);
  const auto module = lowerVerified(fixture);
  const auto& built = builtFunction(fixture, "replace"_zc);
  const auto counts = erasures(built);
  ZC_EXPECT(counts.overwrites == 1);
  const auto& function = loweredFunction(module, built);
  const auto slots = erasureSlots(function);
  ZC_EXPECT(slots.tables.size() == 1 && slots.data.size() == 1);
  ZC_EXPECT(dispatchCount(function) == 1);
}

ZC_TEST("Existential identity returns forward the incoming data and vtable as one carrier") {
  const MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
fn passthrough(value: dyn Drawable) -> dyn Drawable { return value; }
fn through_alias(value: dyn Drawable) -> dyn Drawable { let alias_value = value; return alias_value; }
)zom"_zc);
  const auto module = lowerVerified(fixture);
  ZC_EXPECT(module.vtables().size() == 0 && module.globals().size() == 0);
  for (const auto name : {"passthrough"_zc, "through_alias"_zc}) {
    const auto& built = builtFunction(fixture, name);
    const auto counts = erasures(built);
    ZC_EXPECT(counts.initializations == 0 && counts.overwrites == 0);
    const auto& function = loweredFunction(module, built);
    ZC_REQUIRE(function.parameters().size() == 1 && function.blocks().size() == 1);
    const auto& parameter = function.parameters()[0];
    ZC_EXPECT(function.returnCarrier() == parameter.carrier());
    const auto fields = module.aggregateTypes().fields(function.returnCarrier());
    ZC_REQUIRE(fields.size() == 2);
    ZC_EXPECT(fields[0].type == ValueType::pointer(0));
    ZC_EXPECT(fields[1].type == ValueType::pointer(0));

    const auto& block = function.blocks()[0];
    ZC_REQUIRE(block.terminator().kind() == TerminatorKind::ReturnLocal);
    uint32_t returned = block.terminator().returnLocalOrdinal();
    const auto statements = block.statements();
    for (size_t position = statements.size(); position != 0; --position) {
      const auto& statement = statements[position - 1];
      ZC_REQUIRE(statement.kind() == StatementKind::Assign && !statement.value().isConstant());
      if (statement.destinationOrdinal() == returned) returned = statement.sourceOrdinal();
    }
    ZC_EXPECT(returned == parameter.ordinal());
  }
}

ZC_TEST("Nonconstant concrete return erasures publish ownership MIR but cannot escape LIR") {
  constexpr auto definitions = R"zom(
interface Drawable { fn draw(this) -> i32; }
struct Circle { tag: i32, }
impl Drawable for Circle { fn draw(this) -> i32 { return this.tag; } }
)zom"_zc;
  for (const auto body :
       {"fn make(circle: Circle) -> dyn Drawable { return circle; }"_zc,
        "fn make(circle: Circle) -> dyn Drawable { let local = circle; return local; }"_zc}) {
    const MirPipelineFixture fixture(zc::str(definitions, body));
    const auto& function = builtFunction(fixture, "make"_zc);
    const auto modules = fixture.sessionRef().getVerifiedHirModules();
    ZC_REQUIRE(modules.size() == 1);
    const auto& hir = modules[0];
    const auto dumped = hir.dump();
    bool foundReturnErasure = false;
    for (const auto& declaration : hir.functions()) {
      if (declaration.definition != function.owner) continue;
      const auto& adjustment = ZC_REQUIRE_NONNULL(declaration.returnErasure);
      foundReturnErasure = true;
      ZC_EXPECT(ZC_REQUIRE_NONNULL(dumped).contains(
          zc::str(" body=h", declaration.body.ordinal(), erasureDump(fixture, adjustment), "\n")));
    }
    ZC_EXPECT(foundReturnErasure);
    const auto counts = erasures(function);
    ZC_EXPECT(counts.initializations == 1 && counts.overwrites == 0);
    ZC_REQUIRE(function.blocks.size() == 1);
    const auto& block = function.blocks[0];
    const auto& returned = ZC_REQUIRE_NONNULL(block.terminator.returnValue().value);
    ZC_REQUIRE(returned.kind() == mir::MirOperandKind::Move);
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != MirRvalueKind::Erase) continue;
      ZC_EXPECT(assignment.value.eraseValue().source.kind() == mir::MirOperandKind::Move);
      ZC_EXPECT(assignment.destination.local() == returned.place().local());
      ZC_EXPECT(assignment.value.eraseValue().targetType == function.resultType);
    }
    const auto result = lowerSource(fixture);
    ZC_REQUIRE(result.is<UnsupportedFeature>());
    ZC_EXPECT(result.get<UnsupportedFeature>().reason.endsWith(
        ": an escaping existential requires module-owned constant data"_zc));
  }
}

ZC_TEST("Primitive existential reassignment and return drain with the capability diagnostic") {
  constexpr auto definitions = R"zom(
interface Drawable { fn draw(this) -> i32; }
struct Circle { tag: i32, }
impl Drawable for Circle { fn draw(this) -> i32 { return 41; } }
impl Drawable for str { fn draw(this) -> i32 { return 43; } }
)zom"_zc;
  expectRejected(zc::str(definitions, R"zom(
fn replace(first: Circle, text: str) -> i32 {
  mut drawn: dyn Drawable = first;
  drawn = text;
  return 1;
}
)zom"_zc),
                 DiagID::FunctionBodySemanticsUnavailable);
  expectRejected(zc::str(definitions, R"zom(
fn make(text: str) -> dyn Drawable { return text; }
)zom"_zc),
                 DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Open generic and multi-behavior existential returns remain outside native lowering") {
  expectRejected(R"zom(
interface Mapping<T> { fn map(this, item: T) -> T; }
fn keep<T>(value: dyn Mapping<T>) -> dyn Mapping<T> { return value; }
)zom"_zc,
                 DiagID::FunctionBodySemanticsUnavailable);

  expectRejected(R"zom(
interface Drawable { fn draw(this) -> i32; }
interface Logged { fn log(this) -> i32; }
struct Circle { tag: i32, }
impl Drawable for Circle { fn draw(this) -> i32 { return 41; } }
impl Logged for Circle { fn log(this) -> i32 { return 43; } }
fn make(circle: Circle) -> dyn Drawable + Logged { return circle; }
)zom"_zc,
                 DiagID::DynMarkerNotMarkerInterface);
}

}  // namespace
}  // namespace zomlang::compiler::lir
