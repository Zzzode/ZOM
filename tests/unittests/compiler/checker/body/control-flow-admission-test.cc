// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/operator-kind.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using diagnostics::DiagID;

void expectSurfaceRejection(zc::StringPtr source, DiagID diagnostic, size_t count = 1,
                            zc::ArrayPtr<const zc::StringPtr> expectedArguments = {}) {
  mir::MirPipelineProbe probe(source);
  ZC_REQUIRE(probe.parsed());
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostic));
  ZC_EXPECT(probe.diagnosticCount(diagnostic) == count);
  if (expectedArguments.size() == 0) return;
  const auto diagnostics = ZC_REQUIRE_NONNULL(probe.diagnostics()).authoritative().diagnostics();
  ZC_REQUIRE(diagnostics.size() == 1);
  const auto actual = diagnostics[0].arguments();
  ZC_REQUIRE(actual.size() == expectedArguments.size());
  for (size_t index = 0; index < actual.size(); ++index) {
    ZC_EXPECT(actual[index] == expectedArguments[index]);
  }
}

ZC_TEST("Guarded nested patterns leave their constructors uncovered") {
  expectSurfaceRejection(R"zom(
enum Value { Empty, Some(bool) }
fn choose(value: Value) -> i32 {
  return match (value) {
    when Value::Empty => 0;
    when Value::Some(false) => 1;
    when Value::Some(true) if true => 2;
  };
}
)zom"_zc,
                         DiagID::CheckerNonExhaustiveMatch);
}

ZC_TEST("Match guard type errors do not publish HIR") {
  expectSurfaceRejection(R"zom(
fn choose(value: i32) -> i32 {
  return match (value) {
    when bound if bound => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::ConditionMustBeBool);
}

ZC_TEST("Exhaustiveness preserves the correlation between tuple fields") {
  expectSurfaceRejection(R"zom(
fn choose(pair: (bool, bool)) -> i32 {
  return match (pair) {
    when (true, false) => 1;
    when (false, true) => 2;
  };
}
)zom"_zc,
                         DiagID::CheckerNonExhaustiveMatch);

  const mir::MirPipelineFixture exhaustive(R"zom(
fn choose(pair: (bool, bool)) -> i32 {
  return match (pair) {
    when (false, _) => 1;
    when (true, false) => 2;
    when (true, true) => 3;
  };
}
)zom"_zc);
  ZC_EXPECT(exhaustive.builtMir().functions().size() == 1);
}

ZC_TEST("An arithmetic guard on a tuple binding is diagnosed as a non-boolean condition") {
  expectSurfaceRejection(R"zom(
fn choose(pair: (bool, i32)) -> i32 {
  match (pair) {
    when (true, value) if value + 1 => return 1;
    default => return 0;
  }
}
)zom"_zc,
                         DiagID::ConditionMustBeBool);
}

ZC_TEST("Literal pattern coverage is verified before checking lowering capability") {
  expectSurfaceRejection(R"zom(
fn choose(text: str) -> bool {
  return match (text) {
    when "yes" => true;
  };
}
)zom"_zc,
                         DiagID::CheckerNonExhaustiveMatch);

  expectSurfaceRejection(R"zom(
fn choose(text: str) -> bool {
  return match (text) {
    when "yes" => true;
    default => false;
  };
}
)zom"_zc,
                         DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Signed literal patterns are checked against the scrutinee width") {
  expectSurfaceRejection(R"zom(
fn choose(value: u8) -> i32 {
  return match (value) {
    when -1 => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::BodyLiteralOutOfRange);

  expectSurfaceRejection(R"zom(
fn choose(value: i8) -> i32 {
  return match (value) {
    when -129 => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::BodyLiteralOutOfRange);
}

ZC_TEST("Enum pattern qualifiers distinguish structures from type aliases") {
  expectSurfaceRejection(R"zom(
struct Paint { code: i32 }
enum Color { Red, Green }

fn classify(color: Color) -> i32 {
  return match (color) {
    when Paint::Red => 10;
    default => 20;
  };
}
)zom"_zc,
                         DiagID::MemberNotFound);

  expectSurfaceRejection(R"zom(
struct Unrelated { code: i32 }
enum Color { Red, Green }
alias Palette = Color;

fn classify(color: Color) -> i32 {
  return match (color) {
    when Palette::Red => 10;
    default => 20;
  };
}
)zom"_zc,
                         DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Enum patterns distinguish equally named variants of distinct enum types") {
  expectSurfaceRejection(R"zom(
enum Local { Common, Other }
enum Foreign { Common, Other }

fn classify(color: Local) -> i32 {
  return match (color) {
    when Foreign::Common => 10;
    default => 20;
  };
}
)zom"_zc,
                         DiagID::MatchScrutineePatternMismatch);
}

ZC_TEST("Enum patterns specialize generic payloads before checking nested bindings") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Choice<T> { Missing, Pair((T, bool), T) }

fn classify(input: Choice<i32>) -> i32 {
  return match (input) {
    when Choice::Missing => 0;
    when Choice::Pair((value, true), other) if value > 2 => value + other;
    when Choice::Pair(_, value) => value;
  };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.matchExpressions().size() == 1);
  const auto& match = module.matchExpressions()[0];
  ZC_REQUIRE(match.arms.size() == 3);
  const auto& payload = match.arms[1].pattern.children;
  ZC_REQUIRE(payload.size() == 2);
  ZC_EXPECT(payload[0].kind == hir::HirMatchPatternKind::Tuple);
  ZC_REQUIRE(payload[0].children.size() == 2);
  ZC_EXPECT(payload[0].children[0].type == match.type);
  ZC_EXPECT(payload[1].type == match.type);
}

ZC_TEST("Struct matching diagnoses its nominal type and each selected field") {
  const zc::StringPtr expected[] = {"app::Actual"_zc, "Other"_zc};
  expectSurfaceRejection(R"zom(
struct Actual { value: i32 }
struct Other { value: i32 }
fn choose(value: Actual) -> i32 {
  return match (value) {
    when Other { value } => value;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::MatchScrutineePatternMismatch, 1, zc::arrayPtr(expected));

  expectSurfaceRejection(R"zom(
struct Pair { value: i32 }
fn choose(value: Pair) -> i32 {
  return match (value) {
    when Pair { value: first, value: second } => first + second;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::DuplicateStructField);

  expectSurfaceRejection(R"zom(
struct Pair { value: i32 }
fn choose(value: Pair) -> i32 {
  return match (value) {
    when Pair { missing: _ } => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::UnknownStructField);

  expectSurfaceRejection(R"zom(
struct Input { ready: bool }
fn choose(value: Input) -> i32 {
  return match (value) {
    when Input { ready: 1 } => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::MatchScrutineePatternMismatch);
}

ZC_TEST("Struct rest bindings fail closed before publishing pattern facts") {
  expectSurfaceRejection(R"zom(
struct Pair { first: i32, second: i32 }
fn choose(value: Pair) -> i32 {
  return match (value) {
    when Pair { first, ...rest } => first;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Nested constructor diagnostics reach the mismatched enum and tuple payload") {
  expectSurfaceRejection(R"zom(
enum Input { Reading(bool), Missing }
fn choose(value: Input) -> i32 {
  return match (value) {
    when Input::Reading(1) => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::MatchScrutineePatternMismatch);

  expectSurfaceRejection(R"zom(
fn choose(value: (bool, i32)) -> i32 {
  return match (value) {
    when (1, other) => other;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::MatchScrutineePatternMismatch);
}

ZC_TEST("For-in requires a fixed array and a binding of its element type") {
  const zc::StringPtr expected[] = {"i32"_zc, "(..arity=2)"_zc};
  expectSurfaceRejection(R"zom(
fn choose(values: [i32; 2]) -> i32 {
  for (let (left, right) in values) { return left + right; }
  return 0;
}
)zom"_zc,
                         DiagID::MatchScrutineePatternMismatch, 1, zc::arrayPtr(expected));

  expectSurfaceRejection(R"zom(
fn choose(values: [i32]) -> i32 {
  for (let value in values) { return value; }
  return 0;
}
)zom"_zc,
                         DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Signed patterns diagnose narrowed and default integer range errors") {
  expectSurfaceRejection(R"zom(
fn choose(value: i16) -> i32 {
  return match (value) {
    when -32769 => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::BodyLiteralOutOfRange);

  expectSurfaceRejection(R"zom(
fn choose(value: i64) -> i32 {
  return match (value) {
    when -9223372036854775809 => 1;
    default => 0;
  };
}
)zom"_zc,
                         DiagID::BodyLiteralOutOfRange);
}

ZC_TEST("A repeated third boolean arm retains each general match arm") {
  const mir::MirPipelineFixture fixture(R"zom(
fn choose(flag: bool) -> i32 {
  return match (flag) {
    when true => 1;
    when false => 2;
    when true => 3;
  };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.matchExpressions().size() == 1);
  const auto& match = module.matchExpressions()[0];
  ZC_REQUIRE(match.arms.size() == 3);
  ZC_EXPECT(!match.defaultArm.isValid());
}

ZC_TEST("Structured control flow preserves each compound assignment operation") {
  const mir::MirPipelineFixture fixture(R"zom(
fn exercise(seed: i32) -> i32 {
  mut value: i32 = seed;
  value -= 2;
  value *= 3;
  value /= 2;
  value %= 17;
  value &= 7;
  value |= 16;
  value ^= 1;
  value <<= 2;
  value >>= 1;
  for (value += 1; value < 3; value++) {
    value = value + 1;
  }
  for (let cursor: i32 = 0; cursor < 2; ++cursor) {
    cursor = cursor + 1;
  }
  return value;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  constexpr PrimitiveOperation expected[] = {
      PrimitiveOperation::Sub,    PrimitiveOperation::Mul,    PrimitiveOperation::Div,
      PrimitiveOperation::Rem,    PrimitiveOperation::BitAnd, PrimitiveOperation::BitOr,
      PrimitiveOperation::BitXor, PrimitiveOperation::Shl,    PrimitiveOperation::Shr,
      PrimitiveOperation::Add,
  };
  const auto writes = module.localWrites();
  ZC_REQUIRE(writes.size() == 14);
  ZC_REQUIRE(module.loops().size() == 2);
  for (size_t index = 0; index < sizeof(expected) / sizeof(expected[0]); ++index) {
    const auto& write = writes[index];
    const auto& binary = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
    const auto& input = ZC_REQUIRE_NONNULL(module.localReferences(binary.left));
    ZC_EXPECT(binary.operation == expected[index]);
    ZC_EXPECT(input.local == write.local);
    ZC_EXPECT(write.kind == hir::HirLocalWriteKind::Overwrite);
  }
}

ZC_TEST("For loop call effects preserve local scalar argument types") {
  const mir::MirPipelineFixture fixture(R"zom(
fn consume(a: i8, b: i16, c: u64, d: f32, e: char) { return; }
fn exercise(a: i8, b: i16, c: u64, d: f32, e: char) -> i32 {
  let small: i8 = a;
  let medium: i16 = b;
  let large: u64 = c;
  let fraction: f32 = d;
  let letter: char = e;
  mut counter: i32 = 0;
  for (consume(small, medium, large, fraction, letter); counter < 2;
       consume(small, medium, large, fraction, letter)) {
    counter += 1;
  }
  return counter;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.calls().size() == 2);
  ZC_REQUIRE(module.loops().size() == 1);
  const auto& firstCall = module.calls()[0];
  const auto& secondCall = module.calls()[1];
  ZC_EXPECT(firstCall.callee == secondCall.callee);
  ZC_EXPECT(module.loops()[0].update == secondCall.node);
  ZC_REQUIRE(firstCall.arguments.size() == 5);
  ZC_REQUIRE(secondCall.arguments.size() == firstCall.arguments.size());
  for (size_t index = 0; index < firstCall.arguments.size(); ++index) {
    const auto& first = firstCall.arguments[index];
    const auto& second = secondCall.arguments[index];
    const auto& firstLocal =
        ZC_REQUIRE_NONNULL(module.localReferences(ZC_REQUIRE_NONNULL(first.expression)));
    const auto& secondLocal =
        ZC_REQUIRE_NONNULL(module.localReferences(ZC_REQUIRE_NONNULL(second.expression)));
    ZC_EXPECT(firstLocal.local == secondLocal.local);
    ZC_EXPECT(first.type == firstLocal.type);
    ZC_EXPECT(second.type == first.type);
  }
}

ZC_TEST("Loop admission distinguishes late initialization from an immutable overwrite") {
  const mir::MirPipelineFixture fixture(R"zom(
fn exercise(enabled: bool) -> i32 {
  mut value: i32 = 0;
  mut late: i32;
  for (; enabled; ++value) {
    late = 7;
    return late;
  }
  return value;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.locals().size() == 2);
  ZC_EXPECT(module.locals()[1].initializer == zc::none);
  ZC_REQUIRE(module.localWrites().size() == 2);
  ZC_EXPECT(module.localWrites()[0].local == module.locals()[1].local);

  constexpr auto flow = DiagID::ControlFlowSemanticsUnavailable;
  expectSurfaceRejection(
      "fn exercise(input: i32) -> i32 { let x: i32 = input; while (x > 0) x = x - 1; return x; }"_zc,
      flow);
  expectSurfaceRejection(
      "fn exercise(input: i32) -> i32 { while (input > 0) input = input - 1; return input; }"_zc,
      flow);
}

ZC_TEST("Loop admission accepts discarded initializer values and requires structured targets") {
  constexpr auto flow = DiagID::ControlFlowSemanticsUnavailable;
  const mir::MirPipelineFixture header(
      "fn exercise() -> i32 { mut x: i32 = 0; for (4; x < 2; ++x) { x += 1; } return x; }"_zc);
  ZC_EXPECT(header.builtMir().functions().size() == 1);

  expectSurfaceRejection("fn exercise() { outer: { break outer; } }"_zc, flow, 2);
  const mir::MirPipelineFixture arrayLoop(
      "fn exercise() { for (let value in [1, 2, 3]) { break; } }"_zc);
  ZC_EXPECT(arrayLoop.builtMir().functions().size() == 1);
}

ZC_TEST("Discarded expressions allow checked values and preserve call capability diagnostics") {
  const mir::MirPipelineFixture sharedReference(
      "fn consume(x: &i32) {} fn exercise(value: i32) { consume(&value); }"_zc);
  ZC_EXPECT(sharedReference.builtMir().functions().size() == 2);
  const mir::MirPipelineFixture callback("fn exercise(fun: fn() -> i32) { fun(); }"_zc);
  ZC_EXPECT(callback.builtMir().functions().size() == 1);
  const mir::MirPipelineFixture nestedUnit(R"zom(
fn consume() -> () {}
fn exercise() {
  let f = fn() { consume(); };
  let g = fn() -> () { return (); };
  f();
  g();
  ();
  (2, false);
  1 + 2;
}
)zom"_zc);
  ZC_EXPECT(nestedUnit.builtMir().functions().size() == 4);
  const mir::MirPipelineFixture genericCalls(R"zom(
fn identity<T>(value: T) -> T { return value; }
fn exercise() {
  identity(42);
  identity<i32>(43);
}
)zom"_zc);
  const auto& hir = genericCalls.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(hir.calls().size() == 2);
  ZC_EXPECT(hir.calls()[0].callee == hir.calls()[1].callee);
  ZC_EXPECT(hir.calls()[0].substitution != zc::none);
  ZC_EXPECT(hir.calls()[1].substitution != zc::none);
  ZC_EXPECT(genericCalls.builtMir().functions().size() == 2);

  const zc::StringPtr methodName[] = {"Empty"_zc};
  expectSurfaceRejection("enum Choice { Empty } fn exercise() { Choice::Empty(); }"_zc,
                         DiagID::MethodCallSemanticsUnavailable, 1, zc::arrayPtr(methodName));
}

ZC_TEST("Void return admission respects the callable signature and module surface") {
  const mir::MirPipelineFixture unitCallables(R"zom(
alias Finished = ();
fn observe() {}
fn finish<T>(value: T) -> () {
  observe();
  return;
}
fn exercise() {
  let close = fn() -> Finished { return; };
  finish(42);
  close();
}
)zom"_zc);
  ZC_EXPECT(unitCallables.builtMir().functions().size() == 4);

  constexpr auto voidReturn = DiagID::VoidReturnSemanticsUnavailable;
  expectSurfaceRejection("fn exercise(value: i32 | bool) { return; }"_zc, voidReturn);
  expectSurfaceRejection("fn exercise() -> i32 { return; }"_zc, voidReturn);
  expectSurfaceRejection("fn exercise(enabled: bool) { while (enabled) { return 1; } }"_zc,
                         DiagID::ControlFlowSemanticsUnavailable);

  mir::MirPipelineProbe module("fn consume() { return; } consume();"_zc);
  ZC_REQUIRE(module.parsed());
  ZC_REQUIRE(module.bound());
  ZC_EXPECT(!module.checked());
  ZC_EXPECT(module.incidentCount() == 0);
  ZC_EXPECT(module.hirModuleCount() == 0);
  ZC_EXPECT(module.diagnosticCount(voidReturn) == 1);
  ZC_EXPECT(module.diagnosticCount(DiagID::ExpressionStatementSemanticsUnavailable) == 1);
}

ZC_TEST("Non-Unit function and closure fallthrough diagnose the missing value") {
  constexpr auto mismatch = DiagID::TypeCheckerTypeMismatch;
  const zc::StringPtr expected[] = {"i32"_zc, "unit"_zc};
  expectSurfaceRejection("fn answer() -> i32 {}"_zc, mismatch, 1, zc::arrayPtr(expected));
  expectSurfaceRejection("fn answer(flag: bool) -> i32 { if (flag) { return 42; } }"_zc, mismatch,
                         1, zc::arrayPtr(expected));
  expectSurfaceRejection("fn answer() { let missing = fn() -> i32 {}; }"_zc, mismatch, 1,
                         zc::arrayPtr(expected));
  expectSurfaceRejection(R"zom(
alias Number = i32;
fn answer(flag: bool) -> Number {
  if (flag) { return; } else { return; }
}
)zom"_zc,
                         mismatch, 1, zc::arrayPtr(expected));
  expectSurfaceRejection(R"zom(
fn answer(flag: bool) -> i32 {
  match (flag) {
    when true => return 42;
    when false => {}
  }
}
)zom"_zc,
                         mismatch, 1, zc::arrayPtr(expected));
}

ZC_TEST("Non-Unit return reachability follows initializers and loop exits") {
  const mir::MirPipelineFixture returns(R"zom(
fn answer(flag: bool) -> i32 {
  do { if (flag) { return 40; } else { return 42; } } while (flag);
}
fn inLoop() -> i32 {
  while (true) { return 42; }
}
fn inInitializer() -> i32 {
  let value = scope { return 42; };
}
fn inOperand() -> i32 {
  1 + scope { return 42; 0 };
}
)zom"_zc);
  ZC_EXPECT(returns.builtMir().functions().size() == 4);

  constexpr auto mismatch = DiagID::TypeCheckerTypeMismatch;
  expectSurfaceRejection(R"zom(
fn answer(flag: bool) -> i32 {
  do { if (flag) { continue; } return 42; } while (flag);
}
)zom"_zc,
                         mismatch);
  expectSurfaceRejection(R"zom(
fn answer(flag: bool) -> i32 {
  outer: for (;;) {
    for (;;) { if (flag) { break outer; } else { return 42; } }
  }
}
)zom"_zc,
                         mismatch);
}

ZC_TEST("An enclosing return in an evaluated condition prevents fallthrough") {
  const mir::MirPipelineFixture returns(R"zom(
fn fromIf() -> i32 {
  if (scope { return 42; false }) {}
}
fn fromWhile() -> i32 {
  while (scope { return 42; false }) {}
}
fn fromDoWhile() -> i32 {
  do {} while (scope { return 42; false });
}
fn fromMatch() -> i32 {
  match (scope { return 42; true }) {
    when true => {}
    when false => {}
  }
}
fn fromMatchValue() -> i32 {
  let value = match (scope { return 42; true }) {
    when true => 1;
    when false => 0;
  };
}
fn fromMatchGuard(value: bool) -> i32 {
  match (value) {
    when _ if scope { return 42; true } => {}
    default => { return 42; }
  }
}
fn fromMatchValueGuard(value: bool) -> i32 {
  return match (value) {
    when _ if scope { return 42; true } => 1;
    default => 42;
  };
}
)zom"_zc);
  ZC_REQUIRE(returns.builtMir().functions().size() == 7);
  for (const auto& function : returns.builtMir().functions()) {
    bool returnsValue = false;
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
        returnsValue |= block.terminator.returnValue().value != zc::none;
      }
    }
    ZC_EXPECT(returnsValue);
  }
}

ZC_TEST("An enclosing return in an operand prevents evaluation of later operands") {
  const mir::MirPipelineFixture returns(R"zom(
fn add(first: i32, second: i32) -> i32 {
  return first + second;
}
fn fromArgument() -> i32 {
  add(scope { return 42; 0 }, 3);
}
fn fromShortCircuit(flag: bool) -> i32 {
  scope { return 42; false } && flag;
}
fn fromForInit() -> i32 {
  for (scope { return 42; 0 }; false;) {}
}
fn fromForInCollection() -> i32 {
  for (let value in scope { return 42; [1, 2] }) {}
}
)zom"_zc);
  ZC_REQUIRE(returns.builtMir().functions().size() == 5);
  for (const auto& function : returns.builtMir().functions()) {
    for (const auto& block : function.blocks) {
      ZC_EXPECT(block.terminator.kind() != mir::MirTerminatorKind::Call);
    }
  }
}

ZC_TEST("Loop exits distinguish conditionless continuation from a labeled break") {
  const mir::MirPipelineFixture continuous(R"zom(
fn answer(flag: bool) -> i32 {
  do { if (flag) { return 42; } } while (true);
}
)zom"_zc);
  ZC_EXPECT(continuous.builtMir().functions().size() == 1);

  const zc::StringPtr expected[] = {"i32"_zc, "unit"_zc};
  expectSurfaceRejection(R"zom(
fn answer() -> i32 {
  outer: inner: for (;;) { break outer; }
}
)zom"_zc,
                         DiagID::TypeCheckerTypeMismatch, 1, zc::arrayPtr(expected));
}

ZC_TEST("Discarded expressions respect destructor and closure boundaries") {
  const mir::MirPipelineFixture source(R"zom(
struct Guard {
  deinit() { while (false) {} return; }
}
fn exercise() -> i32 {
  for (;;) {
    let f = fn() { -1; };
    let lambda = () => { +1; };
    f();
    lambda();
    return 42;
  }
}
)zom"_zc);
  ZC_EXPECT(source.builtMir().functions().size() == 4);

  constexpr auto expression = DiagID::ExpressionStatementSemanticsUnavailable;
  expectSurfaceRejection("fn observe() {} struct Guard { init() { observe(); } }"_zc, expression);
  expectSurfaceRejection("fn outer() { fn inner() { 42; } }"_zc, expression);
  // A discarded forced-unwrap lowers through the general error-operator path:
  // the call is evaluated and a residual traps instead of draining the body.
  mir::MirPipelineProbe unwrap(
      "fn fetch() -> i32 raises str { return 42; } fn waste() { fetch()!!; }"_zc);
  ZC_REQUIRE(unwrap.parsed());
  ZC_REQUIRE(unwrap.bound());
  ZC_EXPECT(unwrap.checked());
  ZC_EXPECT(unwrap.incidentCount() == 0);
  ZC_EXPECT(unwrap.diagnosticCount(DiagID::FunctionBodySemanticsUnavailable) == 0);
  ZC_EXPECT(unwrap.hirModuleCount() == 1);
  ZC_EXPECT(unwrap.mirModuleCount() == 1);

  mir::MirPipelineProbe module("fn observe() {} for (observe(); false;) {}"_zc);
  ZC_REQUIRE(module.parsed());
  ZC_REQUIRE(module.bound());
  ZC_EXPECT(!module.checked());
  ZC_EXPECT(module.incidentCount() == 0);
  ZC_EXPECT(module.diagnosticCount(DiagID::ControlFlowSemanticsUnavailable) == 1);
  ZC_EXPECT(module.diagnosticCount(expression) == 1);
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
