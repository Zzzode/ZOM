// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

Module lowerSource(zc::StringPtr source) {
  const mir::MirPipelineFixture fixture(source);
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  const auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(types != zc::none);
  auto result = MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), zc::none, {},
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr());
  auto module = zc::mv(result.get<Module>());
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

bool hasOperation(const Function& function, StatementKind kind) {
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == kind) return true;
    }
  }
  return false;
}

ZC_TEST("Native reference calls lower addressable arguments and return a pointer carrier") {
  const auto module = lowerSource(R"zom(
fn forward(value: &i32, direct: bool) -> &i32 {
  if (direct) { return value; }
  return &*value;
}
fn entry() -> i32 {
  let source: i32 = 42;
  let selected = forward(&source, false);
  return *selected;
}
)zom"_zc);
  ZC_REQUIRE(module.functions().size() == 2);
  const auto i32 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  for (const auto& entry : module.functions()) {
    if (entry.returnCarrier() != i32) continue;
    ZC_EXPECT(hasOperation(entry, StatementKind::TakeAddress));
    ZC_EXPECT(hasOperation(entry, StatementKind::LoadField));
    for (const auto& block : entry.blocks()) {
      const auto& call = block.terminator();
      if (call.kind() != TerminatorKind::Call) continue;
      ZC_REQUIRE(call.calleeIndex() < module.functions().size());
      const auto& forward = module.functions()[call.calleeIndex()];
      ZC_EXPECT(forward.returnCarrier() == ValueType::pointer(0));
      ZC_REQUIRE(forward.parameters().size() == 2);
      ZC_EXPECT(forward.parameters()[0].carrier() == ValueType::pointer(0));
      ZC_EXPECT(call.callArguments().size() == 2);
      return;
    }
  }
  ZC_FAIL_REQUIRE("missing reference call");
}

ZC_TEST("Array iteration and literal match use independently verified LIR operations") {
  const auto module = lowerSource(R"zom(
fn score(seed: i32) -> i32 {
  let values = [seed, seed + 1];
  mut result: i32 = 0;
  for (let value in values) {
    result += match (value) {
      when 1 => 3;
      default => value;
    };
  }
  return result;
}
)zom"_zc);
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  ZC_EXPECT(hasOperation(function, StatementKind::InsertField));
  ZC_EXPECT(hasOperation(function, StatementKind::OffsetAddress));
  ZC_EXPECT(hasOperation(function, StatementKind::LoadField));
  uint32_t switches = 0;
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == TerminatorKind::SwitchInt) ++switches;
  }
  ZC_EXPECT(switches >= 1);
}

ZC_TEST("Bounded indexing preserves the zero stride of empty-array elements") {
  const auto module = lowerSource(R"zom(
fn consume(value: [i32; 0]) -> i32 { return 7; }
fn count() -> i32 {
  let empty: [i32; 0] = [];
  let values = [empty, empty];
  mut total: i32 = 0;
  for (let value in values) { total += consume(value); }
  return total;
}
)zom"_zc);
  uint32_t boundedOffsets = 0;
  for (const auto& function : module.functions()) {
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() != StatementKind::OffsetAddress) continue;
        ZC_EXPECT(statement.fieldOffsetBytes() == 0);
        ZC_EXPECT(statement.addressIndexUpperBound() == 2);
        ++boundedOffsets;
      }
    }
  }
  ZC_EXPECT(boundedOffsets == 1);
}

ZC_TEST("Generic enum pattern lowering resolves the concrete nested layout") {
  const auto module = lowerSource(R"zom(
enum Choice<T> { Missing, Pair((T, bool), T) }
fn classify(input: Choice<i32>) -> i32 {
  return match (input) {
    when Choice::Missing => 0;
    when Choice::Pair((value, true), other) if value > 2 => value + other;
    when Choice::Pair(_, value) => value;
  };
}
)zom"_zc);
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  ZC_REQUIRE(function.parameters().size() == 1);
  ZC_EXPECT(function.parameters()[0].carrier().kind() == ValueTypeKind::Aggregate);
  ZC_EXPECT(hasOperation(function, StatementKind::ExtractField));
}

ZC_TEST("Unsafe scopes preserve raw-pointer loads and stores across LIR blocks") {
  const auto module = lowerSource(R"zom(
fn entry(target: *mut i32, source: *const i32, take: bool) -> i32 {
  return unsafe {
    let amount = *source;
    if (take) { *target += amount; }
    *target
  };
}
)zom"_zc);
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& body = module.functions()[0];
  ZC_REQUIRE(body.parameters().size() == 3);
  ZC_EXPECT(body.parameters()[0].carrier() == ValueType::pointer(0));
  ZC_EXPECT(body.parameters()[1].carrier() == ValueType::pointer(0));
  ZC_EXPECT(body.blocks().size() > 1);
  ZC_EXPECT(hasOperation(body, StatementKind::LoadField));
  ZC_EXPECT(hasOperation(body, StatementKind::StoreField));
}

ZC_TEST("Repeated C calls share one declaration with narrow integer signedness") {
  const auto module = lowerSource(R"zom(
extern "C" { fn adjust(delta: i8, mask: u16) -> i8; }
fn entry(delta: i8, mask: u16) -> i8 {
  return unsafe {
    let first = adjust(delta, mask);
    adjust(first, mask)
  };
}
)zom"_zc);
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.externalSymbols().size() == 1);
  const auto& symbol = module.externalSymbols()[0];
  ZC_EXPECT(symbol.kind() == ExternalSymbolKind::C);
  ZC_EXPECT(symbol.symbol() == "adjust"_zc);
  const auto byte = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit8));
  const auto word = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit16));
  ZC_EXPECT(symbol.returnCarrier() == byte);
  ZC_EXPECT(symbol.returnInteger() == NarrowInteger::Signed);
  ZC_REQUIRE(symbol.parameterCarriers().size() == 2);
  ZC_EXPECT(symbol.parameterCarriers()[0] == byte);
  ZC_EXPECT(symbol.argumentInteger(0) == NarrowInteger::Signed);
  ZC_EXPECT(symbol.parameterCarriers()[1] == word);
  ZC_EXPECT(symbol.argumentInteger(1) == NarrowInteger::Unsigned);
  size_t calls = 0;
  for (const auto& block : module.functions()[0].blocks()) {
    const auto& call = block.terminator();
    if (call.kind() != TerminatorKind::ExternCall) continue;
    ZC_EXPECT(call.externSymbolOrdinal() == 1);
    ZC_EXPECT(call.hasCallDestination());
    ZC_EXPECT(call.callArguments().size() == 2);
    ++calls;
  }
  ZC_EXPECT(calls == 2);
}

ZC_TEST("Pointer casts preserve opaque carriers across pointer and unit C calls") {
  const auto module = lowerSource(R"zom(
extern "Cdecl" { fn echo(value: *const u32) -> *const u32; }
extern { fn record(value: *const i32); }
fn entry(value: &mut i32) -> *const i32 {
  let writable = value as *mut i32;
  let view = writable as *const i32;
  return unsafe {
    let bits = echo(view as *const u32);
    let result = bits as *const i32;
    record(result);
    result
  };
}
)zom"_zc);
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& body = module.functions()[0];
  const auto pointer = ValueType::pointer(0);
  ZC_REQUIRE(body.parameters().size() == 1);
  ZC_EXPECT(body.parameters()[0].carrier() == pointer);
  ZC_EXPECT(body.returnCarrier() == pointer);
  ZC_EXPECT(!hasOperation(body, StatementKind::TakeAddress));
  ZC_EXPECT(!hasOperation(body, StatementKind::LoadField));
  ZC_EXPECT(!hasOperation(body, StatementKind::StoreField));
  const auto symbols = module.externalSymbols();
  ZC_REQUIRE(symbols.size() == 2);
  size_t copies = 0;
  size_t echoes = 0;
  size_t records = 0;
  for (const auto& block : body.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::Assign) continue;
      if (statement.value().isConstant()) continue;
      const auto destination = statement.destinationOrdinal();
      ZC_REQUIRE(destination > body.parameters().size());
      if (body.locals()[destination - body.parameters().size() - 1].carrier() == pointer) ++copies;
    }
    const auto& call = block.terminator();
    if (call.kind() != TerminatorKind::ExternCall) continue;
    const auto& symbol = symbols[call.externSymbolOrdinal() - 1];
    ZC_EXPECT(symbol.kind() == ExternalSymbolKind::C);
    ZC_REQUIRE(symbol.parameterCarriers().size() == 1);
    ZC_EXPECT(symbol.parameterCarriers()[0] == pointer);
    ZC_EXPECT(symbol.argumentInteger(0) == NarrowInteger::None);
    ZC_REQUIRE(call.callArguments().size() == 1);
    ZC_EXPECT(!call.callArguments()[0].isConstant());
    if (symbol.symbol() == "echo"_zc) {
      ZC_EXPECT(symbol.returnCarrier() == pointer);
      ZC_EXPECT(call.hasCallDestination());
      ++echoes;
    } else {
      ZC_EXPECT(symbol.symbol() == "record"_zc);
      ZC_EXPECT(symbol.returnCarrier() == ValueType::unit());
      ZC_EXPECT(!call.hasCallDestination());
      ++records;
    }
  }
  ZC_EXPECT(copies >= 4);
  ZC_EXPECT(echoes == 1);
  ZC_EXPECT(records == 1);
}

ZC_TEST("Source extern C float calls lower to float carriers without narrow annotations") {
  const auto module = lowerSource(R"zom(
extern "C" { fn scale(value: f32, factor: f64) -> f64; }
fn entry(value: f32, factor: f64) -> f64 {
  return unsafe { scale(value, factor) };
}
)zom"_zc);
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.externalSymbols().size() == 1);
  const auto& symbol = module.externalSymbols()[0];
  ZC_EXPECT(symbol.kind() == ExternalSymbolKind::C);
  ZC_EXPECT(symbol.symbol() == "scale"_zc);
  ZC_EXPECT(!symbol.isVariadic());
  const auto f32 = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary32));
  const auto f64 = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  ZC_EXPECT(symbol.returnCarrier() == f64);
  ZC_EXPECT(symbol.returnInteger() == NarrowInteger::None);
  ZC_REQUIRE(symbol.parameterCarriers().size() == 2);
  ZC_EXPECT(symbol.parameterCarriers()[0] == f32);
  ZC_EXPECT(symbol.parameterCarriers()[1] == f64);
  ZC_EXPECT(symbol.argumentInteger(0) == NarrowInteger::None);
  ZC_EXPECT(symbol.argumentInteger(1) == NarrowInteger::None);
  size_t calls = 0;
  for (const auto& block : module.functions()[0].blocks()) {
    const auto& call = block.terminator();
    if (call.kind() != TerminatorKind::ExternCall) continue;
    ZC_EXPECT(call.externSymbolOrdinal() == 1);
    ZC_EXPECT(call.hasCallDestination());
    ZC_EXPECT(call.callArguments().size() == 2);
    ZC_EXPECT(call.variadicIntegers().size() == 0);
    ++calls;
  }
  ZC_EXPECT(calls == 1);
}

ZC_TEST("Source extern C boolean calls preserve the i1 carrier and no narrow annotation") {
  const auto module = lowerSource(R"zom(
extern "C" { fn flag(active: bool) -> bool; }
fn entry(active: bool) -> bool {
  return unsafe { flag(active) };
}
)zom"_zc);
  ZC_REQUIRE(module.externalSymbols().size() == 1);
  const auto& symbol = module.externalSymbols()[0];
  const auto boolean = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit1));
  ZC_EXPECT(symbol.returnCarrier() == boolean);
  ZC_EXPECT(symbol.returnInteger() == NarrowInteger::None);
  ZC_REQUIRE(symbol.parameterCarriers().size() == 1);
  ZC_EXPECT(symbol.parameterCarriers()[0] == boolean);
  ZC_EXPECT(symbol.argumentInteger(0) == NarrowInteger::None);
}

ZC_TEST("Extern C double raw pointers pass the FFI reference boundary") {
  const auto module = lowerSource(R"zom(
extern "C" {
  fn read_double(p: *const *const i32) -> i32;
  fn write_double(p: *mut *mut i32);
}
fn entry(p: *const *const i32, q: *mut *mut i32) -> i32 {
  return unsafe {
    let value = read_double(p);
    write_double(q);
    value
  };
}
)zom"_zc);
  ZC_REQUIRE(module.externalSymbols().size() == 2);
  const auto pointer = ValueType::pointer(0);
  const auto i32 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  for (const auto& symbol : module.externalSymbols()) {
    ZC_REQUIRE(symbol.parameterCarriers().size() == 1);
    ZC_EXPECT(symbol.parameterCarriers()[0] == pointer);
    if (symbol.symbol() == "read_double"_zc) {
      ZC_EXPECT(symbol.returnCarrier() == i32);
    } else {
      ZC_EXPECT(symbol.symbol() == "write_double"_zc);
      ZC_EXPECT(symbol.returnCarrier().kind() == ValueTypeKind::Unit);
    }
  }
  // Raw-pointer parameters never carry safe-reference attributes.
  for (const auto& function : module.functions()) {
    for (const auto& parameter : function.parameters()) {
      ZC_EXPECT(parameter.pointerAttributes().empty());
    }
  }
}

ZC_TEST("Safe reference parameters expose verified pointer attributes") {
  const auto module = lowerSource(R"zom(
fn add_one(value: &i32) -> i32 { return *value + 1; }
fn entry() -> i32 {
  let source: i32 = 41;
  return add_one(&source);
}
)zom"_zc);
  bool foundReference = false;
  for (const auto& function : module.functions()) {
    for (const auto& parameter : function.parameters()) {
      const auto& attributes = parameter.pointerAttributes();
      if (!attributes.nonNull) continue;
      ZC_EXPECT(attributes.alignBytes == 4);
      ZC_EXPECT(attributes.dereferenceableBytes == 4);
      foundReference = true;
    }
  }
  ZC_EXPECT(foundReference);
}

}  // namespace
}  // namespace zomlang::compiler::lir
