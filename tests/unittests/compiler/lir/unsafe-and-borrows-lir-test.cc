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

}  // namespace
}  // namespace zomlang::compiler::lir
