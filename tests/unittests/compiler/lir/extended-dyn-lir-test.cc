// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::lir {
namespace {

LoweringResult lowerSource(const mir::MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  const auto identities = session.materializeCheckerIdentityAuthority();
  return MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), zc::none, {},
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
}

Module lowerModule(const mir::MirPipelineFixture& fixture) {
  auto result = lowerSource(fixture);
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr());
  auto module = zc::mv(result).get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

const Function& findFunction(const mir::MirPipelineFixture& fixture, const Module& module,
                             zc::StringPtr name) {
  const auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  for (const auto& function : module.functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner())) {
      if (definition.record().name() == name) return function;
    }
  }
  ZC_FAIL_REQUIRE("missing lowered function", name);
}

const Statement& findStatement(const Function& function, StatementKind kind) {
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == kind) return statement;
    }
  }
  ZC_FAIL_REQUIRE("missing lowered statement", function.symbolName());
}

const Terminator& findTerminator(const Function& function, TerminatorKind kind) {
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == kind) return block.terminator();
  }
  ZC_FAIL_REQUIRE("missing lowered terminator", function.symbolName());
}

const Vtable& erasedVtable(const mir::MirPipelineFixture& fixture, const Module& module,
                           zc::StringPtr eraser) {
  const auto& address =
      findStatement(findFunction(fixture, module, eraser), StatementKind::VtableAddr);
  for (const auto& table : module.vtables()) {
    if (table.ordinal() == address.vtableOrdinal()) return table;
  }
  ZC_FAIL_REQUIRE("missing vtable", eraser);
}

void expectDispatch(const mir::MirPipelineFixture& fixture, const Module& module,
                    const Vtable& table, zc::StringPtr dispatcher, uint64_t expected,
                    zc::Maybe<IntegerBitWidth> argumentWidth = zc::none) {
  const auto& dispatch = findFunction(fixture, module, dispatcher);
  const auto& slot = findStatement(dispatch, StatementKind::VtableSlotLoad);
  const auto& call = findTerminator(dispatch, TerminatorKind::IndirectCall);
  ZC_EXPECT(call.indirectCallPointerOrdinal() == slot.destinationOrdinal());
  ZC_REQUIRE(slot.vtableSlotIndex() < table.functionIndices().size());
  const auto bodyIndex = table.functionIndices()[slot.vtableSlotIndex()];
  ZC_REQUIRE(bodyIndex < module.functions().size());
  const auto& body = module.functions()[bodyIndex];
  ZC_IF_SOME(width, argumentWidth) {
    const auto carrier = ZC_REQUIRE_NONNULL(ValueType::integer(width));
    ZC_REQUIRE(body.parameters().size() == 2);
    ZC_REQUIRE(call.indirectParameterCarriers().size() == 2);
    ZC_REQUIRE(call.callArguments().size() == 2 && call.callArguments()[1].isConstant());
    ZC_EXPECT(body.parameters()[1].carrier() == carrier);
    ZC_EXPECT(call.indirectParameterCarriers()[1] == carrier);
    ZC_EXPECT(call.callArguments()[1].constantValue().bits() == expected, dispatcher);
    ZC_EXPECT(findTerminator(body, TerminatorKind::ReturnLocal).returnLocalOrdinal() ==
              body.parameters()[1].ordinal());
  } else {
    const auto& result = findTerminator(body, TerminatorKind::ReturnInteger);
    ZC_EXPECT(result.returnIntegerValue().bits() == expected, dispatcher);
  }
}

void expectDispatchParameter(const Function& dispatch, uint32_t slotIndex, size_t parameterIndex) {
  const auto& slot = findStatement(dispatch, StatementKind::VtableSlotLoad);
  const auto& call = findTerminator(dispatch, TerminatorKind::IndirectCall);
  ZC_EXPECT(slot.vtableSlotIndex() == slotIndex);
  ZC_EXPECT(call.indirectCallPointerOrdinal() == slot.destinationOrdinal());
  ZC_REQUIRE(dispatch.parameters().size() == parameterIndex + 1);
  ZC_REQUIRE(call.callArguments().size() == 2);
  ZC_REQUIRE(call.indirectParameterCarriers().size() == 2);
  ZC_REQUIRE(!call.callArguments()[1].isConstant());
  ZC_EXPECT(call.callArguments()[1].localOrdinal() ==
            dispatch.parameters()[parameterIndex].ordinal());
  ZC_EXPECT(call.indirectParameterCarriers()[1] == dispatch.parameters()[parameterIndex].carrier());
}

ZC_TEST("Extended dyn erasure shares one vtable across bare and marker-qualified carriers") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
interface Printed {}
interface Logged {}
struct Sprite { tag: i32, }
impl Drawable for Sprite { fn draw(this) -> i32 { return 41; } }
unsafe impl Printed for Sprite;
unsafe impl Logged for Sprite;
fn draw_bare(value: dyn Drawable) -> i32 { return value.draw(); }
fn draw_marked(value: dyn Drawable + Send + Printed + Logged) -> i32 { return value.draw(); }
fn bare() -> i32 {
  let sprite: dyn Drawable = Sprite { tag: 1 };
  return draw_bare(sprite);
}
fn marked() -> i32 {
  let sprite: dyn Drawable + Send + Printed + Logged = Sprite { tag: 2 };
  return sprite.draw();
}
fn erase_parameter(sprite: Sprite) -> i32 {
  let value: dyn Drawable + Send + Printed + Logged = sprite;
  return value.draw();
}
fn argument() -> i32 {
  let sprite = Sprite { tag: 3 };
  return draw_marked(sprite);
}
)zom"_zc);
  const auto module = lowerModule(fixture);
  ZC_REQUIRE(module.vtables().size() == 1);
  const auto& table = erasedVtable(fixture, module, "bare"_zc);
  ZC_REQUIRE(table.functionIndices().size() == 1);
  ZC_EXPECT(erasedVtable(fixture, module, "marked"_zc).ordinal() == table.ordinal());
  ZC_EXPECT(erasedVtable(fixture, module, "erase_parameter"_zc).ordinal() == table.ordinal());
  ZC_EXPECT(erasedVtable(fixture, module, "argument"_zc).ordinal() == table.ordinal());
  expectDispatch(fixture, module, table, "draw_bare"_zc, 41);
  expectDispatch(fixture, module, table, "draw_marked"_zc, 41);
  expectDispatch(fixture, module, table, "marked"_zc, 41);
  expectDispatch(fixture, module, table, "erase_parameter"_zc, 41);
}

ZC_TEST("Extended dyn erasure preserves a live primitive initializer") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Reader { fn read(this) -> i32; }
impl Reader for i32 { fn read(this) -> i32 { return 42; } }
fn entry() -> i32 {
  let value: dyn Reader + Send = 42;
  return value.read();
}
)zom"_zc);
  const auto module = lowerModule(fixture);
  const auto& table = erasedVtable(fixture, module, "entry"_zc);
  ZC_REQUIRE(table.functionIndices().size() == 1);
  expectDispatch(fixture, module, table, "entry"_zc, 42);
}

ZC_TEST("Extended dyn lowering preserves a bound existential through returns and fields") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Producer { type Item; fn produce(this) -> i32; }
struct Seed { tag: i32, }
impl Producer for Seed { type Item = i32; fn produce(this) -> i32 { return 53; } }
alias BoundProducer = dyn Producer<Item = i32>;
struct Holder { item: BoundProducer, }
fn make() -> dyn Producer<Item = i32> { return Seed { tag: 1 }; }
fn dispatch(value: dyn Producer<Item = i32>) -> i32 { return value.produce(); }
fn from_call() -> i32 {
  let value: dyn Producer<Item = i32> = make();
  return dispatch(value);
}
fn from_field() -> i32 {
  let holder = Holder { item: Seed { tag: 2 } };
  let value: BoundProducer = holder.item;
  return value.produce();
}
)zom"_zc);
  const auto module = lowerModule(fixture);
  ZC_REQUIRE(module.vtables().size() == 1);
  const auto& table = erasedVtable(fixture, module, "make"_zc);
  ZC_EXPECT(erasedVtable(fixture, module, "from_field"_zc).ordinal() == table.ordinal());
  const auto fields =
      module.aggregateTypes().fields(findFunction(fixture, module, "make"_zc).returnCarrier());
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].type == ValueType::pointer(0));
  ZC_EXPECT(fields[1].type == ValueType::pointer(0));
  expectDispatch(fixture, module, table, "dispatch"_zc, 53);
  expectDispatch(fixture, module, table, "from_field"_zc, 53);
}

ZC_TEST("Extended dyn vtables select distinct exact impls of one generic interface and self") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Convert<T> { fn convert(this) -> i32; }
struct Sprite { tag: i32, }
impl Convert<i32> for Sprite { fn convert(this) -> i32 { return 17; } }
impl Convert<i64> for Sprite { fn convert(this) -> i32 { return 29; } }
fn narrow(value: dyn Convert<i32>) -> i32 { return value.convert(); }
fn wide(value: dyn Convert<i64>) -> i32 { return value.convert(); }
fn narrow_entry() -> i32 {
  let sprite: dyn Convert<i32> = Sprite { tag: 0 };
  return narrow(sprite);
}
fn wide_entry() -> i32 {
  let sprite: dyn Convert<i64> = Sprite { tag: 0 };
  return wide(sprite);
}
)zom"_zc);
  const auto module = lowerModule(fixture);
  ZC_REQUIRE(module.vtables().size() == 2);
  const auto& narrow = erasedVtable(fixture, module, "narrow_entry"_zc);
  const auto& wide = erasedVtable(fixture, module, "wide_entry"_zc);
  ZC_REQUIRE(narrow.functionIndices().size() == 1);
  ZC_REQUIRE(wide.functionIndices().size() == 1);
  ZC_EXPECT(narrow.ordinal() != wide.ordinal());
  ZC_EXPECT(narrow.functionIndices()[0] != wide.functionIndices()[0]);
  expectDispatch(fixture, module, narrow, "narrow"_zc, 17);
  expectDispatch(fixture, module, wide, "wide"_zc, 29);
}

ZC_TEST("Extended dyn vtables resolve declared and inherited generic diamond slots once") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Mapping<T> { fn map(this, input: T) -> T; }
struct Wrapper<T> { item: T, }
interface Wrapped<T> { fn wrapped(this) -> i32; }
interface Intermediate<T> : Mapping<T> + Wrapped<Wrapper<T>> { fn middle(this) -> i32; }
interface Other<T> : Mapping<T> { fn other(this) -> i32; }
interface Derived<T> : Intermediate<T> + Other<T> { fn leaf(this) -> i32; }
struct Sprite { tag: i32, }
impl Mapping<i64> for Sprite { fn map(this, input: i64) -> i64 { return input; } }
impl Mapping<i32> for Sprite { fn map(this, input: i32) -> i32 { return input; } }
impl Wrapped<Wrapper<i32>> for Sprite { fn wrapped(this) -> i32 { return 23; } }
impl Intermediate<i32> for Sprite { fn middle(this) -> i32 { return 29; } }
impl Other<i32> for Sprite { fn other(this) -> i32 { return 41; } }
impl Derived<i32> for Sprite { fn leaf(this) -> i32 { return 53; } }
alias DerivedInt = dyn Derived<i32>;
struct Holder { item: DerivedInt, }
fn base(value: dyn Derived<i32>) -> i32 { return value.map(17); }
fn from_parameter(value: dyn Derived<i32>, input: i32) -> i32 { return value.map(input); }
fn from_local(input: i32) -> i32 {
  let value: DerivedInt = Sprite { tag: 1 };
  return value.map(input);
}
fn from_field_parameter(input: i32) -> i32 {
  let holder = Holder { item: Sprite { tag: 2 } };
  let value: DerivedInt = holder.item;
  return value.map(input);
}
fn from_field_literal() -> i32 {
  let holder = Holder { item: Sprite { tag: 3 } };
  let value: DerivedInt = holder.item;
  return value.map(43);
}
fn nested_generic(value: dyn Derived<i32>) -> i32 { return value.wrapped(); }
fn intermediate(value: dyn Derived<i32>) -> i32 { return value.middle(); }
fn other_branch(value: dyn Derived<i32>) -> i32 { return value.other(); }
fn derived(value: dyn Derived<i32>) -> i32 { return value.leaf(); }
fn entry() -> i32 {
  let value: dyn Derived<i32> = Sprite { tag: 0 };
  return base(value);
}
)zom"_zc);
  const auto module = lowerModule(fixture);
  ZC_REQUIRE(module.vtables().size() == 5);
  const auto& table = erasedVtable(fixture, module, "entry"_zc);
  ZC_EXPECT(table.superVtableOrdinals().size() == 4);
  ZC_REQUIRE(table.functionIndices().size() == 5);
  expectDispatch(fixture, module, table, "base"_zc, 17, IntegerBitWidth::Bit32);
  const auto slot =
      findStatement(findFunction(fixture, module, "base"_zc), StatementKind::VtableSlotLoad)
          .vtableSlotIndex();
  expectDispatchParameter(findFunction(fixture, module, "from_parameter"_zc), slot, 1);
  expectDispatchParameter(findFunction(fixture, module, "from_local"_zc), slot, 0);
  expectDispatchParameter(findFunction(fixture, module, "from_field_parameter"_zc), slot, 0);
  expectDispatch(fixture, module, table, "from_field_literal"_zc, 43, IntegerBitWidth::Bit32);
  for (const auto eraser : {"from_local"_zc, "from_field_parameter"_zc, "from_field_literal"_zc}) {
    ZC_EXPECT(erasedVtable(fixture, module, eraser).ordinal() == table.ordinal());
  }
  expectDispatch(fixture, module, table, "nested_generic"_zc, 23);
  expectDispatch(fixture, module, table, "intermediate"_zc, 29);
  expectDispatch(fixture, module, table, "other_branch"_zc, 41);
  expectDispatch(fixture, module, table, "derived"_zc, 53);
  const auto rebuilt = lowerModule(fixture);
  ZC_EXPECT(erasedVtable(fixture, rebuilt, "entry"_zc).functionIndices() ==
            table.functionIndices());
}

ZC_TEST("An inherited call requires every slot in the receiver principal vtable to have a body") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Base { fn read(this) -> i32; }
interface Child : Base { fn unused(this) -> i32; }
struct Sprite { tag: i32, }
impl Base for Sprite { fn read(this) -> i32 { return 41; } }
impl Child for Sprite {}
fn dispatch(value: dyn Child) -> i32 { return value.read(); }
fn entry() -> i32 {
  let value: dyn Child = Sprite { tag: 0 };
  return dispatch(value);
}
)zom"_zc);
  const auto result = lowerSource(fixture);
  ZC_REQUIRE(result.is<UnsupportedFeature>());
  ZC_EXPECT(result.get<UnsupportedFeature>().reason.endsWith(
      ": the existential does not have a concrete vtable in this module"_zc));
}

}  // namespace
}  // namespace zomlang::compiler::lir
