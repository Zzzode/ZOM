// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/operator-kind.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::hir {
namespace {

void expectRecursiveCapabilityDrain(zc::StringPtr source) {
  mir::MirPipelineProbe probe(source);
  ZC_REQUIRE(probe.parsed());
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
}

ZC_TEST("Error return lowers a computed call and drains a generic raising call") {
  const mir::MirPipelineFixture computed(R"zom(
fn fetch(value: i32) -> i32 raises str { return value; }
fn entry(value: i32) -> i32 raises bool { return fetch(value + 1)!!; }
)zom"_zc);
  const auto& module = computed.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  ZC_REQUIRE(module.errorOperators().size() == 1);
  ZC_EXPECT(computed.builtMir().functions().size() == 2);
  // A substituted generic raising call still has no verified HIR carrier.
  expectRecursiveCapabilityDrain(R"zom(
fn fetch<T>(value: T) -> T raises str { return value; }
fn entry(value: i32) -> i32 raises bool { return fetch(value)!!; }
)zom"_zc);
}

ZC_TEST("Ordinary unions never enter the verified HIR carrier") {
  // A standalone pass-through of a user-written union parameter and result.
  // The checker accepts the signatures, so only the HIR capability gate can
  // keep the structural union out of the published carrier.
  expectRecursiveCapabilityDrain(R"zom(
fn leak(value: i32 | bool) -> i32 | bool { return value; }
fn entry() -> i32 { return 0; }
)zom"_zc);
  // A raising function in the same module must not whitelist the ordinary
  // union that appears elsewhere: the carrier is per-callable, not per-module.
  expectRecursiveCapabilityDrain(R"zom(
enum E { Bad(i32) }
fn raiseit() -> i32 raises E { return 0; }
fn leak(value: i32 | bool) -> i32 | bool { return value; }
fn entry() -> i32 { return 0; }
)zom"_zc);
  // A raising callable never admits a structural union parameter.
  expectRecursiveCapabilityDrain(R"zom(
enum E { Bad(i32) }
fn entry(value: i32 | bool) -> i32 raises E { return 0; }
)zom"_zc);
  // A nested component whose type happens to equal the enclosing carrier is
  // still an ordinary union: the carrier is not inherited positionally.
  expectRecursiveCapabilityDrain(R"zom(
fn fetch() -> i32 raises str { return 1; }
fn entry() -> i32 raises str {
  let pair = (fetch(), 1);
  return 0;
}
)zom"_zc);
  expectRecursiveCapabilityDrain(R"zom(
struct Holder { value: i32 | str }
fn entry(holder: Holder) -> i32 raises str {
  let value = holder.value;
  return 0;
}
)zom"_zc);
  // Structured parameters can carry the carrier type in a nested position
  // without being a union themselves. Reading that component is still an
  // ordinary union value and must fail closed without a role fact.
  expectRecursiveCapabilityDrain(R"zom(
fn entry(values: [i32 | str; 2]) -> i32 raises str {
  values[0];
  return 0;
}
)zom"_zc);
  expectRecursiveCapabilityDrain(R"zom(
fn entry(pair: (i32 | str, i32)) -> i32 raises str {
  pair.0;
  return 0;
}
)zom"_zc);
}

ZC_TEST("Function value carriers reject reference components and raises any") {
  // A code-pointer call has no definition-level return-borrow relation, so a
  // reference hidden in either canonical carrier component must fail closed.
  expectRecursiveCapabilityDrain(R"zom(
fn id_ref(x: &i32) -> &i32 raises str { return x; }
fn leak(fp: fn(&i32) -> &i32 raises str) -> &i32 raises str {
  let local = 42;
  return fp(&local)?!;
}
)zom"_zc);
  // The residual alternative of the carrier is equally untrackable.
  expectRecursiveCapabilityDrain(R"zom(
fn fail_ref(x: &i32) -> i32 raises &i32 { return x; }
fn leak(fp: fn(&i32) -> i32 raises &i32) -> i32 raises &i32 {
  let local = 42;
  return fp(&local)?!;
}
)zom"_zc);
  // A function type's raises effect is a value component, and `any` is not a
  // supported value type.
  expectRecursiveCapabilityDrain(R"zom(
fn use(f: fn() -> i32 raises any) -> i32 {
  let value = f;
  return 0;
}
)zom"_zc);
}

uint8_t checkedSmallInteger(const checker::checked::CanonicalConstValue& value) {
  const auto& integer = ZC_REQUIRE_NONNULL(value.integerValue());
  ZC_EXPECT(integer.sign == checker::signature::IntegerSign::NonNegative);
  ZC_REQUIRE(integer.magnitude.size() <= 1);
  return integer.magnitude.size() == 0 ? 0 : integer.magnitude[0];
}

const HirLocalBinding& initializedLocal(const VerifiedHirModule& module, HirNodeId node) {
  const auto& local = ZC_REQUIRE_NONNULL(module.locals(node));
  ZC_REQUIRE(local.initializer != zc::none);
  return local;
}

ZC_TEST("Recursive HIR verifies computed conditions and independent match arm bindings") {
  const mir::MirPipelineFixture fixture(R"zom(
fn test(i: i32, threshold: i32) -> bool { return i < threshold; }
fn computed(i: i32) -> i32 {
  if (i + 1 < 3) { return 40; } else { return 41; }
}
fn called(i: i32) -> i32 {
  if (test(i, 3)) { return 40; } else { return 41; }
}
fn selected(b: bool) -> i32 {
  match (b) {
    when true => { let x = 40; let y = x; return y + 1; }
    when false => { let x = 42; let y = x; return y - 1; }
  }
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.ifStatements().size() == 2);
  const auto& computed = module.ifStatements()[0];
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(computed.condition));
  const auto& addition = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(comparison.left));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Lt);
  ZC_EXPECT(addition.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(module.parameterReferences(addition.left) != zc::none);
  ZC_EXPECT(checkedSmallInteger(ZC_REQUIRE_NONNULL(module.expressions(addition.right)).value) == 1);

  const auto& called = module.ifStatements()[1];
  const auto& call = ZC_REQUIRE_NONNULL(module.calls(called.condition));
  ZC_REQUIRE(call.arguments.size() == 2);
  ZC_EXPECT(module.parameterReferences(ZC_REQUIRE_NONNULL(call.arguments[0].expression)) !=
            zc::none);
  ZC_EXPECT(checkedSmallInteger(ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(
                                                       call.arguments[1].expression)))
                                    .value) == 3);

  ZC_REQUIRE(module.matchStatements().size() == 1);
  const auto& match = module.matchStatements()[0];
  ZC_REQUIRE(match.arms.size() == 2);
  for (const auto& arm : match.arms) {
    const auto& block = ZC_REQUIRE_NONNULL(module.blocks(arm.body));
    ZC_REQUIRE(block.statements.size() == 3);
    const auto& x = initializedLocal(module, block.statements[0]);
    const auto& y = initializedLocal(module, block.statements[1]);
    const auto& reference =
        ZC_REQUIRE_NONNULL(module.localReferences(ZC_REQUIRE_NONNULL(y.initializer)));
    ZC_EXPECT(reference.local == x.local);
    const auto& returned = ZC_REQUIRE_NONNULL(module.returns(block.statements[2]));
    const auto& arithmetic = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(returned.value));
    ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(arithmetic.left)).local == y.local);
  }
}

ZC_TEST("Recursive HIR preserves integer match cases and the final default") {
  const mir::MirPipelineFixture fixture(R"zom(
fn entry(i: i32) -> i32 {
  match (i) {
    when 0 => { return 40; }
    when 1 => { return 41; }
    default => { return 42; }
  }
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.matchStatements().size() == 1);
  const auto& match = module.matchStatements()[0];
  ZC_REQUIRE(match.arms.size() == 2);
  for (size_t index = 0; index < match.arms.size(); ++index) {
    const auto& arm = match.arms[index];
    ZC_EXPECT(checkedSmallInteger(ZC_REQUIRE_NONNULL(arm.pattern.value)) == index);
    const auto& body = ZC_REQUIRE_NONNULL(module.blocks(arm.body));
    ZC_REQUIRE(body.statements.size() == 1);
    const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[0]));
    ZC_EXPECT(checkedSmallInteger(ZC_REQUIRE_NONNULL(module.expressions(returned.value)).value) ==
              40 + index);
  }
  const auto& fallback = ZC_REQUIRE_NONNULL(module.blocks(match.defaultArm));
  ZC_REQUIRE(fallback.statements.size() == 1);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(fallback.statements[0]));
  ZC_EXPECT(checkedSmallInteger(ZC_REQUIRE_NONNULL(module.expressions(returned.value)).value) ==
            42);
}

ZC_TEST("Recursive HIR preserves sequential tuple bindings and a boolean match result") {
  const mir::MirPipelineFixture fixture(R"zom(
fn entry() -> i32 {
  let (a, b) = (40, 41);
  let active = true;
  let n = match (active) { when true => 41; when false => 42; default => 43; };
  return n;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.locals().size() == 4);
  const auto& first = module.locals()[0];
  const auto& second = module.locals()[1];
  ZC_EXPECT(
      checkedSmallInteger(
          ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(first.initializer))).value) ==
      40);
  ZC_EXPECT(
      checkedSmallInteger(
          ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(second.initializer))).value) ==
      41);

  ZC_REQUIRE(module.conditionals().size() == 1);
  const auto& match = module.conditionals()[0];
  const auto& subject = ZC_REQUIRE_NONNULL(module.localReferences(match.condition));
  ZC_EXPECT(checkedSmallInteger(
                ZC_REQUIRE_NONNULL(module.expressions(match.thenReturnValue)).value) == 41);
  ZC_EXPECT(checkedSmallInteger(
                ZC_REQUIRE_NONNULL(module.expressions(match.elseReturnValue)).value) == 42);
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& returned = ZC_REQUIRE_NONNULL(module.localReferences(module.returns()[0].value));
  bool subjectIsBound = false;
  bool returnsMatchResult = false;
  for (const auto& local : module.locals()) {
    if (local.local == subject.local) {
      const auto& literal =
          ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(local.initializer)));
      subjectIsBound = ZC_REQUIRE_NONNULL(literal.value.booleanValue());
    }
    if (local.local == returned.local) returnsMatchResult = local.initializer == match.node;
  }
  ZC_EXPECT(subjectIsBound);
  ZC_EXPECT(returnsMatchResult);
}

ZC_TEST("Recursive HIR preserves live references and writes beside an unused binding") {
  const mir::MirPipelineFixture fixture(R"zom(
fn entry() -> i32 {
  let dead = 99;
  let first = 40;
  mut count = first;
  let next = count + first;
  count = next;
  return count;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_REQUIRE(body.statements.size() == 6);
  const auto& first = initializedLocal(module, body.statements[1]);
  const auto& count = initializedLocal(module, body.statements[2]);
  const auto& next = initializedLocal(module, body.statements[3]);
  ZC_EXPECT(
      ZC_REQUIRE_NONNULL(module.localReferences(ZC_REQUIRE_NONNULL(count.initializer))).local ==
      first.local);
  const auto& addition =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(ZC_REQUIRE_NONNULL(next.initializer)));
  ZC_EXPECT(addition.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(addition.left)).local == count.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(addition.right)).local == first.local);
  const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(body.statements[4]));
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(write.local == count.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(write.value)).local == next.local);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[5]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == count.local);
}

ZC_TEST("Recursive HIR keeps ordered array elements and scoped match arm guards") {
  const mir::MirPipelineFixture fixture(R"zom(
fn sum(seed: i32) -> i32 {
  let input = [seed, seed + 1];
  mut result: i32 = 0;
  for (let value in input) {
    result += match (value) {
      when 0 => 0;
      when number if number > 4 => number;
      default => 1;
    };
  }
  return result;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.arrayAggregates().size() == 1);
  const auto& array = module.arrayAggregates()[0];
  ZC_REQUIRE(array.elements.size() == 2);
  ZC_EXPECT(module.parameterReferences(array.elements[0]) != zc::none);
  ZC_EXPECT(module.primitiveBinaryOperations(array.elements[1]) != zc::none);
  ZC_REQUIRE(module.forInStatements().size() == 1);
  ZC_EXPECT(module.forInStatements()[0].pattern.kind == HirMatchPatternKind::Binding);
  ZC_REQUIRE(module.matchExpressions().size() == 1);
  const auto& match = module.matchExpressions()[0];
  ZC_REQUIRE(match.arms.size() == 2);
  ZC_EXPECT(match.arms[0].pattern.kind == HirMatchPatternKind::Literal);
  ZC_EXPECT(match.arms[1].pattern.kind == HirMatchPatternKind::Binding);
  ZC_REQUIRE(match.arms[1].guard.isValid());
  const auto& guard = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(match.arms[1].guard));
  const auto& left = ZC_REQUIRE_NONNULL(module.localReferences(guard.left));
  ZC_EXPECT(left.local == match.arms[1].pattern.local);
}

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

ZC_TEST("Recursive HIR preserves signed zero when negating nested floating-point values") {
  const mir::MirPipelineFixture fixture(R"zom(
fn neg32(value: f32, enabled: bool) -> f32 {
  if (enabled) { return -(value + 2.5); }
  return value;
}
fn neg64(value: f64, enabled: bool) -> f64 {
  if (enabled) { return -(value + 3.5); }
  return value;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  bool has32 = false;
  bool has64 = false;
  for (const auto& binary : module.primitiveBinaryOperations()) {
    if (!binary.isUnaryDesugar) continue;
    const auto& literal = ZC_REQUIRE_NONNULL(module.expressions(binary.left));
    const auto zero = ZC_REQUIRE_NONNULL(literal.value.floatValue());
    ZC_EXPECT(binary.operation == checker::PrimitiveOperation::Sub);
    ZC_EXPECT(module.primitiveBinaryOperations(binary.right) != zc::none);
    if (zero.width == checker::signature::CanonicalFloatWidth::Bits32) {
      has32 = true;
      ZC_EXPECT(zero.bits == 0x80000000);
    } else {
      has64 = true;
      ZC_EXPECT(zero.bits == 0x8000000000000000);
    }
  }
  ZC_EXPECT(has32 && has64);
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

ZC_TEST("Recursive HIR keeps the implementation target of nested receiver calls") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Cell { value: i32, }
interface Read { fn read(this) -> i32; }
impl Read for Cell { fn read(this) -> i32 { return this.value; } }
fn probe(seed: i32) -> i32 {
  let cell = Cell { value: seed + 1 };
  if (seed < 0) { return 0; }
  return cell.read() + cell.read();
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.functions()[0].receiver != zc::none);
  const auto implementation = module.functions()[0].definition;
  ZC_REQUIRE(module.receiverCalls().size() == 2);
  for (const auto& call : module.receiverCalls()) {
    ZC_EXPECT(call.callee == implementation);
    ZC_EXPECT(call.interface == zc::none);
    ZC_EXPECT(module.localReferences(call.receiver) != zc::none);
  }
}

ZC_TEST("Recursive HIR evaluates a compound array subscript once") {
  const mir::MirPipelineFixture fixture(R"zom(
fn index(value: i32) -> i32 { return value % 2; }
fn probe(input: i32) -> i32 {
  mut values: [i32; 2] = [7, 8];
  values[index(input)] += input * 2;
  ++values[1];
  values[0]++;
  --values[1];
  values[0]--;
  if (input < 0) { return values[0]; }
  return values[0] + values[1];
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_EXPECT(module.calls().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 5);
  for (const auto& write : module.localWrites()) {
    ZC_EXPECT(write.index.isValid());
    ZC_EXPECT(module.localReferences(write.index) != zc::none);
  }
  ZC_EXPECT(module.scopeStatements().size() == 5);
  for (size_t index = 3; index < 5; ++index) {
    const auto& decrement =
        ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(module.localWrites()[index].value));
    ZC_EXPECT(decrement.operation == checker::PrimitiveOperation::Sub);
  }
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

ZC_TEST("Recursive HIR preserves raw-pointer provenance inside a guarded unsafe read") {
  const mir::MirPipelineFixture fixture(R"zom(
fn read(ptr: *const i32, enabled: bool) -> i32 {
  ;
  if (!enabled) { return 0; }
  let value = unsafe { *ptr };
  return value + 1;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  ZC_REQUIRE(module.unsafeBlocks().size() == 1);
  const auto& unsafeBlock = module.unsafeBlocks()[0];
  const auto& pointer = ZC_REQUIRE_NONNULL(module.parameterReferences(unsafeBlock.body));
  ZC_EXPECT(pointer.parameter == function.parameters[0].key);
  ZC_EXPECT(unsafeBlock.type == function.resultType);
  ZC_EXPECT(pointer.type != unsafeBlock.type);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_EXPECT(module.locals()[0].initializer == unsafeBlock.node);
}

ZC_TEST("Recursive HIR retains statements before an unsafe expression tail") {
  const mir::MirPipelineFixture fixture(R"zom(
fn read(enabled: bool) -> i32 {
  if (!enabled) { return 0; }
  return unsafe { let x = 2; x };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.unsafeBlocks().size() == 1);
  const auto& unsafeBlock = module.unsafeBlocks()[0];
  ZC_REQUIRE(unsafeBlock.statements.size() == 1);
  ZC_EXPECT(module.locals(unsafeBlock.statements[0]) != zc::none);
  ZC_EXPECT(module.localReferences(unsafeBlock.body) != zc::none);
}

ZC_TEST("Recursive HIR writes to a fixed array with runtime elements") {
  const mir::MirPipelineFixture fixture(R"zom(
fn probe(input: i32) -> i32 {
  mut values: [i32; 2] = [1, input];
  if (input > 0) { values[0] = 7; }
  return values[0];
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.arrayAggregates().size() == 1);
  ZC_EXPECT(module.arrayAggregates()[0].elements.size() == 2);
}

ZC_TEST("Recursive HIR projects an owned fixed slot from a parameter") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Parcel { value: i32, deinit() {} }
fn take(values: [Parcel; 2]) -> Parcel { return values[1]; }
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.indexProjections().size() == 1);
  const auto& slot = module.indexProjections()[0];
  ZC_EXPECT(module.parameterReferences(slot.object) != zc::none);
  ZC_EXPECT(checkedSmallInteger(ZC_REQUIRE_NONNULL(module.expressions(slot.index)).value) == 1);
}

ZC_TEST("Recursive HIR requires a supported carrier for parameter indexing") {
  expectRecursiveCapabilityDrain(R"zom(
fn probe(values: [i32; 2], index: i32) -> i32 {
  if (index < 0) { return 0; }
  return 1 + values[index];
}
)zom"_zc);
}

ZC_TEST("Recursive HIR publishes Unit value scopes without a trailing expression") {
  for (auto source : {
           R"zom(
fn probe(enabled: bool) {
  if (!enabled) { return; }
  let value = scope {};
  return;
}
)zom"_zc,
           R"zom(
fn probe(enabled: bool) {
  if (!enabled) { return; }
  let value = scope { let temporary = 7; };
  return;
}
)zom"_zc,
       }) {
    mir::MirPipelineProbe probe(source);
    ZC_REQUIRE(probe.checked());
    ZC_EXPECT(probe.incidentCount() == 0);
    ZC_EXPECT(probe.hirModuleCount() == 1);
    ZC_EXPECT(probe.mirModuleCount() == 1);
  }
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
