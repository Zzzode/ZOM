// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/operator-kind.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::hir {
namespace {

ZC_TEST("Recursive HIR composes primitive operators, conditional values, and call arguments") {
  const mir::MirPipelineFixture fixture(R"zom(
fn identity(value: i32) -> i32 { return value; }
fn probe(input: i32, enabled: bool) -> i32 {
  let selected = (!enabled || (input > 0 && input < 20))
    ? identity(-(-(input + 1)))
    : +input;
  if (enabled) { return selected; }
  return ~selected;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.conditionals().size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& call = module.calls()[0];
  ZC_REQUIRE(call.arguments.size() == 1);
  ZC_REQUIRE(call.arguments[0].expression != zc::none);
  const auto argument = ZC_ASSERT_NONNULL(call.arguments[0].expression);
  ZC_EXPECT(module.primitiveBinaryOperations(argument) != zc::none);
  bool hasAnd = false;
  bool hasOr = false;
  unsigned unaryCount = 0;
  for (const auto& binary : module.primitiveBinaryOperations()) {
    hasAnd |= binary.operation == checker::PrimitiveOperation::LogicalAnd;
    hasOr |= binary.operation == checker::PrimitiveOperation::LogicalOr;
    if (binary.isUnaryDesugar) ++unaryCount;
  }
  ZC_EXPECT(hasAnd && hasOr);
  ZC_EXPECT(unaryCount == 4);
}

ZC_TEST("Recursive HIR retains checked receivers and mutable field writes") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Counter {
  mut total: i32;
  mutating fn bump(this, delta: i32) {
    if (delta <= 0) { return; }
    this.total += delta;
  }
  fn read(this, bonus: i32) -> i32 {
    if (bonus < 0) { return 0; }
    return this.total + bonus;
  }
}
fn probe(start: i32, delta: i32) -> i32 {
  mut counter = Counter { total: start + 1 };
  counter.bump(delta + 1);
  counter.total++;
  if (delta < 0) { return counter.total; }
  return counter.read(delta * 2);
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_EXPECT(module.aggregates()[0].evaluatedElements.size() == 1);
  ZC_EXPECT(module.receiverCalls().size() == 2);
  ZC_EXPECT(module.parameterFieldWrites().size() == 1);
  ZC_EXPECT(module.parameterFieldProjections().size() == 2);
  ZC_EXPECT(module.localWrites().size() == 1);
  ZC_EXPECT(module.localWrites()[0].field != zc::none);
}

ZC_TEST("Recursive HIR composes a receiver field comparison and short-circuit calls") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Counter {
  value: i32,
  fn positive(this) -> bool { return this.value > 0; }
}
fn probe() -> bool {
  let counter = Counter { value: 7 };
  return counter.positive() && counter.positive();
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_EXPECT(module.parameterFieldProjections().size() == 1);
  ZC_EXPECT(module.receiverCalls().size() == 2);
}

ZC_TEST("Recursive HIR composes arithmetic on a move receiver field") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Counter {
  value: i32,
  fn next(#[zom::param::move] this) -> i32 { return this.value + 1; }
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_EXPECT(module.parameterFieldProjections().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_EXPECT(module.primitiveBinaryOperations()[0].operation == checker::PrimitiveOperation::Add);
}

ZC_TEST("Recursive HIR evaluates a compound array subscript once") {
  const mir::MirPipelineFixture fixture(R"zom(
fn index(value: i32) -> i32 { return value % 2; }
fn probe(input: i32) -> i32 {
  mut values: [i32; 2] = [7, 8];
  values[index(input)] += input * 2;
  ++values[1];
  values[0]++;
  if (input < 0) { return values[0]; }
  return values[0] + values[1];
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_EXPECT(module.calls().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 3);
  for (const auto& write : module.localWrites()) {
    ZC_EXPECT(write.index.isValid());
    ZC_EXPECT(module.localReferences(write.index) != zc::none);
  }
  ZC_EXPECT(module.scopeStatements().size() == 3);
}

ZC_TEST("Recursive HIR lowers a for update after a leading fixed-array declaration") {
  const mir::MirPipelineFixture fixture(R"zom(
fn seed() -> i32 { return 2; }
fn probe() -> i32 {
  mut values: [i32; 3] = [0, 1, 2];
  values[1] = 2;
  mut count: i32 = 0;
  for (; count < 1; values[0] += 7) {
    count += 1;
  }
  return values[0];
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_EXPECT(module.functions().size() == 2);
  ZC_REQUIRE(module.loops().size() == 1);
  ZC_EXPECT(module.scopeStatements(module.loops()[0].update) != zc::none);
  ZC_EXPECT(module.localWrites().size() == 3);
}

ZC_TEST("Recursive HIR preserves scope values, shadowed locals, and unsafe values") {
  const mir::MirPipelineFixture fixture(R"zom(
fn probe(input: i32, enabled: bool) -> i32 {
  mut result = input;
  if (!enabled) { return result; }
  let scaled = scope {
    let result = input + 2;
    result * 3
  };
  scope {
    if (scaled > 5) {
      result = scaled;
    }
  };
  return unsafe { result + 1 };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.scopeExpressions().size() == 1);
  ZC_REQUIRE(module.scopeStatements().size() == 1);
  ZC_REQUIRE(module.unsafeBlocks().size() == 1);
  ZC_REQUIRE(module.scopeExpressions()[0].statements.size() == 1);
  const auto inner = module.locals(module.scopeExpressions()[0].statements[0]);
  ZC_REQUIRE(inner != zc::none);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_EXPECT(module.localWrites()[0].local != ZC_ASSERT_NONNULL(inner).local);
}

ZC_TEST("Recursive HIR declines a composed cast without publishing a partial module") {
  mir::MirPipelineProbe probe(R"zom(
fn probe(input: i64, enabled: bool) -> i32 {
  if (enabled) { return 42; }
  return input as i32;
}
)zom"_zc);
  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
}

ZC_TEST("Recursive HIR distinguishes a bodyless declaration from an empty Unit body") {
  constexpr auto bodylessSource = "abstract fn process();"_zc;
  mir::MirPipelineProbe bodyless(bodylessSource);
  ZC_EXPECT(bodyless.parsed());
  ZC_EXPECT(bodyless.bound());
  ZC_EXPECT(!bodyless.checked());
  ZC_EXPECT(bodyless.incidentCount() == 0);
  ZC_EXPECT(bodyless.hirModuleCount() == 0);
  const auto result = bodyless.diagnostics();
  ZC_REQUIRE(result != zc::none);
  const auto facts = ZC_ASSERT_NONNULL(result).authoritative().diagnostics();
  ZC_REQUIRE(facts.size() == 1);
  ZC_EXPECT(facts[0].code() == diagnostics::DiagID::FunctionBodySemanticsUnavailable);
  ZC_EXPECT(facts[0].primary().range().byteStart == 0);
  ZC_EXPECT(facts[0].primary().range().byteEnd == bodylessSource.size());

  const mir::MirPipelineFixture emptyBody("fn process() {}"_zc);
  const auto& module = emptyBody.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_EXPECT(block.statements.size() == 0);
}

ZC_TEST("Recursive HIR declines runtime string equality in an if statement") {
  mir::MirPipelineProbe probe(R"zom(
fn equal(left: str, right: str, admit: bool) -> bool {
  if (!admit) { return false; }
  if (left == right) { return true; }
  return false;
}
)zom"_zc);
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::hir
