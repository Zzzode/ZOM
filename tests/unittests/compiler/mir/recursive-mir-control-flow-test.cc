// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::mir {
namespace {

ZC_TEST("Built MIR emits a Unit return where empty branches rejoin") {
  const MirPipelineFixture fixture(R"zom(
fn branch(flag: bool) {
  if (flag) {} else {}
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  ZC_EXPECT(function.blocks[0].terminator.kind() == MirTerminatorKind::SwitchInt);
  unsigned returns = 0;
  for (const auto& block : function.blocks) {
    if (block.terminator.kind() != MirTerminatorKind::Return) continue;
    ZC_EXPECT(block.terminator.returnValue().value == zc::none);
    ++returns;
  }
  ZC_EXPECT(returns == 1);
  ZC_EXPECT(fixture.sessionRef().getVerifiedExecutableMirModules().size() == 1);
}

ZC_TEST("Built MIR omits the join when both statement branches return") {
  const MirPipelineFixture fixture(R"zom(
fn choose(flag: bool, a: i32, b: i32) -> i32 {
  if (flag) {
    let doubled: i32 = a + a;
    return doubled;
  } else {
    return b + 2;
  }
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  ZC_REQUIRE(function.blocks.size() == 3);
  ZC_EXPECT(function.blocks[0].terminator.kind() == MirTerminatorKind::SwitchInt);
  for (size_t index = 1; index < function.blocks.size(); ++index) {
    ZC_EXPECT(function.blocks[index].terminator.kind() == MirTerminatorKind::Return);
  }
}

zc::Vector<MirLocalId> deinitializedLocals(const MirBasicBlock& block) {
  zc::Vector<MirLocalId> locals;
  for (size_t index = 0; index < block.statements.size(); ++index) {
    const auto& statement = block.statements[index];
    if (statement.kind() != MirStatementKind::Deinitialize) continue;
    const auto local = statement.deinitializeValue().destination.local();
    ZC_REQUIRE(index + 1 < block.statements.size());
    const auto& dead = block.statements[index + 1];
    ZC_REQUIRE(dead.kind() == MirStatementKind::StorageDead);
    ZC_EXPECT(dead.storageLocal() == local);
    locals.add(local);
  }
  return locals;
}

ZC_TEST("Built MIR cleans lexical locals in reverse order before nested break and return") {
  const MirPipelineFixture fixture(R"zom(
fn exitNested(loop: bool, early: bool, value: i32) -> i32 {
  while (loop) {
    let outer: i32 = value + 2;
    if (early) {
      let inner: i32 = outer * 2;
      return inner;
    } else {
      let inner: i32 = outer + 3;
      if (inner > 0) {
        break;
      }
    }
    continue;
  }
  return value;
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  unsigned cleanedBreak = 0;
  unsigned cleanedReturn = 0;
  for (const auto& block : function.blocks) {
    const auto locals = deinitializedLocals(block);
    if (locals.size() != 2) continue;
    ZC_EXPECT(locals[0].ordinal() > locals[1].ordinal());
    if (block.terminator.kind() == MirTerminatorKind::Goto) ++cleanedBreak;
    if (block.terminator.kind() == MirTerminatorKind::Return) ++cleanedReturn;
  }
  ZC_EXPECT(cleanedBreak == 1);
  ZC_EXPECT(cleanedReturn == 1);
}

ZC_TEST("Ownership accepts structured jumps across a for and do-while loop") {
  const MirPipelineFixture fixture(R"zom(
fn nested(skip: bool, stop: bool, base: i32) -> i32 {
  mut sum: i32 = base;
  outside: for (let index = 0; index < 5; index = index + 1) {
    do {
      if (skip) {
        continue outside;
      }
      if (stop) {
        break outside;
      }
      if (index < 2) {
        continue;
      }
      sum += index;
      if (sum > 8) {
        break;
      }
    } while (sum < 10);
  }
  return sum;
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  for (const auto& block : function.blocks) {
    ZC_EXPECT(block.terminator.kind() != MirTerminatorKind::Unreachable);
  }
  const auto& session = fixture.sessionRef();
  ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session.getVerifiedExecutableMirModules().size() == 1);
}

ZC_TEST("Ownership joins late initialization by intersecting predecessor states") {
  const MirPipelineFixture initialized(R"zom(
fn assigned(first: bool, second: bool, base: i32) -> i32 {
  mut value: i32;
  if (first) {
    value = base + 1;
  } else if (second) {
    value = base + 2;
  } else {
    value = base + 3;
  }
  return value;
}
)zom"_zc);
  ZC_EXPECT(initialized.sessionRef().getOwnershipCheckedMirModules().size() == 1);

  MirPipelineProbe uninitialized(R"zom(
fn missing(first: bool, second: bool) -> i32 {
  mut value: i32;
  if (first) {
    value = 1;
  } else if (second) {
    value = 2;
  }
  return value;
}
)zom"_zc);
  ZC_EXPECT(uninitialized.bound());
  ZC_EXPECT(!uninitialized.checked());
  ZC_EXPECT(uninitialized.hasOnlyDiagnostic(diagnostics::DiagID::UninitializedPlaceUse));
  ZC_EXPECT(uninitialized.incidentCount() == 0);
  ZC_EXPECT(uninitialized.mirModuleCount() == 0);
}

ZC_TEST("An unconditional loop reaches its exit only through the initializing break") {
  const MirPipelineFixture fixture(R"zom(
fn breakout(base: i32) -> i32 {
  mut value: i32;
  while (true) {
    let adjusted: i32 = base + 1;
    value = adjusted * 2;
    break;
  }
  return value;
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  for (const auto& block : function.blocks) {
    ZC_EXPECT(block.terminator.kind() != MirTerminatorKind::SwitchInt);
  }
}

ZC_TEST("Recursive HIR fails closed on an unsupported expression inside a branch") {
  MirPipelineProbe unsupported(R"zom(
fn castInBranch(flag: bool, value: i32) -> i64 {
  if (flag) {
    return value as i64;
  }
  return 0;
}
)zom"_zc);
  ZC_EXPECT(unsupported.bound());
  ZC_EXPECT(!unsupported.checked());
  ZC_EXPECT(unsupported.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
  ZC_EXPECT(unsupported.incidentCount() == 0);
  ZC_EXPECT(unsupported.mirModuleCount() == 0);
}

const MirFunction& sourceFunction(const MirPipelineFixture& fixture, zc::StringPtr name) {
  auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  for (const auto& function : fixture.builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
      if (definition.record().name() == name) return function;
    }
  }
  ZC_FAIL_REQUIRE("missing Built MIR function", name);
}

ZC_TEST("Built MIR saves earlier field values across calls and stages call writebacks") {
  const MirPipelineFixture fixture(R"zom(
struct Counter {
  mut value: i32;
  mutating fn bump(this) -> i32 {
    this.value += 1;
    return this.value;
  }
}
struct Pair { first: i32, second: i32 }

fn scale(head: i32, pair: Pair) -> i32 {
  let result = pair.first + pair.second;
  return head + result;
}
fn next(x: i32) -> i32 { return x + 1; }

fn compose(flag: bool) -> i32 {
  mut counter = Counter { value: 7 };
  let saved = Pair { first: counter.value, second: counter.bump() };
  let argument = scale(counter.value, Pair { first: counter.value, second: counter.bump() });
  let addition = counter.value + (flag ? counter.bump() : 0);
  let selected = 1 + (flag ? 0 : counter.bump());
  counter.value = next(counter.value);
  mut direct = 3;
  direct = next(direct);
  return saved.first + argument + addition + selected + counter.value + direct;
}
)zom"_zc);
  const auto& compose = sourceFunction(fixture, "compose"_zc);
  const auto& bump = sourceFunction(fixture, "bump"_zc);
  const auto& next = sourceFunction(fixture, "next"_zc);
  unsigned fieldReadsBeforeMutation = 0;
  unsigned fieldWritebacks = 0;
  unsigned localWritebacks = 0;
  for (const auto& block : compose.blocks) {
    if (block.terminator.kind() != MirTerminatorKind::Call) continue;
    const auto& call = block.terminator.callValue();
    ZC_REQUIRE(call.callee.kind() == MirCallableIdentityKind::Source);
    if (call.callee.sourceValue() == bump.owner) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != MirStatementKind::Assign) continue;
        const auto& assignment = statement.assignmentValue();
        if (assignment.value.kind() != MirRvalueKind::Use) continue;
        const auto& value = assignment.value.useValue().operand;
        if (value.kind() == MirOperandKind::Copy && value.place().projections().size() == 1 &&
            value.place().projections()[0].kind() == MirProjectionKind::Field) {
          ++fieldReadsBeforeMutation;
        }
      }
    }
    if (call.callee.sourceValue() != next.owner) continue;
    ZC_EXPECT(call.destination.projections().size() == 0);
    const auto& temporary = compose.locals[call.destination.local().ordinal() - 1];
    ZC_EXPECT(temporary.kind == MirLocalKind::Temporary);
    const auto& continuation = compose.blocks[call.normalTarget.ordinal() - 1];
    for (const auto& statement : continuation.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != MirRvalueKind::Use) continue;
      const auto& value = assignment.value.useValue().operand;
      if (value.kind() != MirOperandKind::Copy || value.place().local() != temporary.id) continue;
      ZC_EXPECT(assignment.initialization == MirInitializationKind::Overwrite);
      if (assignment.destination.projections().size() == 0) {
        ++localWritebacks;
      } else {
        ZC_EXPECT(assignment.destination.projections()[0].kind() == MirProjectionKind::Field);
        ++fieldWritebacks;
      }
    }
  }
  ZC_EXPECT(fieldReadsBeforeMutation == 3);
  ZC_EXPECT(fieldWritebacks == 1);
  ZC_EXPECT(localWritebacks == 1);
}

ZC_TEST("Built MIR keeps unsafe boundaries and scope cleanup around recursive return operands") {
  const MirPipelineFixture fixture(R"zom(
fn next(x: i32) -> i32 { return x + 1; }
fn scoped(flag: bool, x: i32) -> i32 {
  if (flag) { return 1 + (unsafe { next(x) } + x); }
  return x + (1 + scope { let saved: i32 = next(x); saved + 1 });
}
fn readIf(flag: bool, ptr: *const i32) -> i32 {
  if (flag) { return unsafe { *ptr }; }
  return 0;
}
)zom"_zc);
  const auto& scoped = sourceFunction(fixture, "scoped"_zc);
  unsigned boundaries = 0;
  unsigned cleaned = 0;
  unsigned returns = 0;
  for (const auto& block : scoped.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == MirStatementKind::UnsafeScopeBoundary) ++boundaries;
      if (statement.kind() == MirStatementKind::StorageDead) ++cleaned;
    }
    if (block.terminator.kind() == MirTerminatorKind::Return) ++returns;
  }
  ZC_EXPECT(boundaries == 2);
  ZC_EXPECT(cleaned == 1);
  ZC_EXPECT(returns == 2);

  unsigned pointerLoads = 0;
  for (const auto& block : sourceFunction(fixture, "readIf"_zc).blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() != MirRvalueKind::Use) continue;
      const auto& use = value.useValue().operand;
      if (use.kind() == MirOperandKind::Copy && use.place().projections().size() == 1 &&
          use.place().projections()[0].kind() == MirProjectionKind::Dereference) {
        ++pointerLoads;
      }
    }
  }
  ZC_EXPECT(pointerLoads == 1);
}

ZC_TEST("Ownership ends both nested scopes before an early Unit return") {
  const MirPipelineFixture fixture(R"zom(
fn release(first: bool, second: bool, value: i32) {
  while (true) {
    let outer: i32 = value + 1;
    if (first) {
      let inner: i32 = outer * 2;
      if (second) { return; }
    }
    break;
  }
}
)zom"_zc);
  unsigned earlyReturns = 0;
  unsigned trailingReturns = 0;
  for (const auto& block : sourceFunction(fixture, "release"_zc).blocks) {
    if (block.terminator.kind() != MirTerminatorKind::Return) continue;
    ZC_EXPECT(block.terminator.returnValue().value == zc::none);
    const auto cleaned = deinitializedLocals(block);
    if (cleaned.empty()) {
      ++trailingReturns;
    } else {
      ZC_REQUIRE(cleaned.size() == 2);
      ZC_EXPECT(cleaned[0].ordinal() > cleaned[1].ordinal());
      ++earlyReturns;
    }
  }
  ZC_EXPECT(earlyReturns == 1);
  ZC_EXPECT(trailingReturns == 1);
}

ZC_TEST("Recursive float negation uses IEEE negative zero for both widths") {
  const MirPipelineFixture fixture(R"zom(
fn negateFloat(flag: bool, value: f32) -> f32 {
  if (flag) { return -value; }
  return -(value + 1.0);
}
fn negateDouble(flag: bool, value: f64) -> f64 {
  if (flag) { return -value; }
  return -(value + 1.0);
}
)zom"_zc);
  const auto checkNegation = [&](zc::StringPtr name, uint64_t expectedBits) {
    unsigned negations = 0;
    for (const auto& block : sourceFunction(fixture, name).blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != MirStatementKind::Assign) continue;
        const auto& value = statement.assignmentValue().value;
        if (value.kind() != MirRvalueKind::Arithmetic) continue;
        const auto& arithmetic = value.arithmeticValue();
        if (arithmetic.op != MirArithmeticOperator::Sub) continue;
        ZC_REQUIRE(arithmetic.left.kind() == MirOperandKind::Constant);
        const auto zero = arithmetic.left.constantValue().value.floatValue();
        ZC_EXPECT(ZC_REQUIRE_NONNULL(zero).bits == expectedBits);
        ++negations;
      }
    }
    ZC_EXPECT(negations == 2);
  };
  checkNegation("negateFloat"_zc, 0x80000000);
  checkNegation("negateDouble"_zc, 0x8000000000000000);
}

ZC_TEST("MIR fails closed when mutable receiver activation would cross an argument call") {
  MirPipelineProbe unsupported(R"zom(
struct Cell {
  value: i32,
  mutating fn set(this, value: i32) { this.value = value; }
  fn get(this) -> i32 { return this.value; }
}
fn make() -> i32 { return 42; }
fn entry() -> i32 {
  mut cell = Cell { value: 0 };
  if (true) { cell.set(make()); }
  return cell.get();
}
)zom"_zc);
  ZC_EXPECT(unsupported.bound());
  ZC_EXPECT(!unsupported.checked());
  ZC_EXPECT(unsupported.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
  ZC_EXPECT(unsupported.incidentCount() == 0);
  ZC_EXPECT(unsupported.mirModuleCount() == 0);
}

ZC_TEST("Match guards can move disjoint fields and inspect a held tuple") {
  const MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { value: i32 }
impl !Copy for Parcel;
struct Pair { first: Parcel, second: Parcel }
fn consume(parcel: Parcel) -> bool { return parcel.value > 0; }

fn moveSibling(pair: (Parcel, Parcel)) -> i32 {
  return match (pair) {
    when (first, _) if consume(pair.1) => first.value;
    default => 0;
  };
}

fn copySibling(pair: (Parcel, i32)) -> i32 {
  return match (pair) {
    when (first, _) if scope { let n = pair.1; n > 0 } => first.value;
    default => 0;
  };
}

fn moveOther(parcel: Parcel, other: Parcel) -> i32 {
  return match (parcel) {
    when first if consume(other) => first.value;
    default => 0;
  };
}

fn moveNamedSibling(first: Parcel, second: Parcel) -> i32 {
  let pair = Pair { first: first, second: second };
  return match (pair.first) {
    when held if consume(pair.second) => held.value;
    default => 0;
  };
}
)zom"_zc);
  const auto& move = sourceFunction(fixture, "moveSibling"_zc);
  const auto& copy = sourceFunction(fixture, "copySibling"_zc);
  uint32_t siblingMoves = 0;
  for (const auto& block : move.blocks) {
    if (block.terminator.kind() != MirTerminatorKind::Call) continue;
    const auto& arguments = block.terminator.callValue().arguments;
    ZC_REQUIRE(arguments.size() == 1);
    const auto& argument = arguments[0];
    ZC_REQUIRE(argument.kind() == MirOperandKind::Move);
    const auto projections = argument.place().projections();
    ZC_REQUIRE(projections.size() == 1);
    ZC_REQUIRE(projections[0].kind() == MirProjectionKind::PositionalField);
    ZC_EXPECT(projections[0].positionalFieldValue().index == 1);
    ++siblingMoves;
  }
  ZC_EXPECT(siblingMoves == 1);

  uint32_t siblingCopies = 0;
  for (const auto& block : copy.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() != MirRvalueKind::Use) continue;
      const auto& operand = value.useValue().operand;
      if (operand.kind() != MirOperandKind::Copy) continue;
      const auto projections = operand.place().projections();
      if (projections.size() != 1 || projections[0].kind() != MirProjectionKind::PositionalField)
        continue;
      ZC_EXPECT(projections[0].positionalFieldValue().index == 1);
      ++siblingCopies;
    }
  }
  ZC_EXPECT(siblingCopies == 1);

  const auto& named = sourceFunction(fixture, "moveNamedSibling"_zc);
  uint32_t namedSiblingMoves = 0;
  for (const auto& block : named.blocks) {
    if (block.terminator.kind() != MirTerminatorKind::Call) continue;
    const auto& arguments = block.terminator.callValue().arguments;
    ZC_REQUIRE(arguments.size() == 1);
    ZC_REQUIRE(arguments[0].kind() == MirOperandKind::Move);
    const auto projections = arguments[0].place().projections();
    ZC_REQUIRE(projections.size() == 1);
    ZC_EXPECT(projections[0].kind() == MirProjectionKind::Field);
    ++namedSiblingMoves;
  }
  ZC_EXPECT(namedSiblingMoves == 1);
  ZC_EXPECT(fixture.sessionRef().getVerifiedExecutableMirModules().size() == 1);
}

ZC_TEST("Match guards reject moving or mutably borrowing a held place") {
  const auto checkGuard = [](zc::StringPtr function) {
    const auto source = zc::str(R"zom(
import core::marker::{Copy};
struct Parcel { value: i32 }
impl !Copy for Parcel;
fn consume(parcel: Parcel) -> bool { return parcel.value > 0; }
fn change(parcel: &mut Parcel) -> bool { return true; }
)zom"_zc,
                                function);
    MirPipelineProbe probe(source);
    ZC_EXPECT(probe.bound());
    ZC_EXPECT(!probe.checked());
    ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
    ZC_EXPECT(probe.incidentCount() == 0);
    ZC_EXPECT(probe.mirModuleCount() == 0);
  };
  checkGuard(R"zom(
fn attempt(pair: (Parcel, i32)) -> i32 {
  return match (pair) {
    when (first, _) if consume(first) => 1;
    default => 0;
  };
}
)zom"_zc);
  checkGuard(R"zom(
fn attempt() -> i32 {
  mut parcel = Parcel { value: 4 };
  return match (parcel) {
    when first if change(&mut parcel) => first.value;
    default => 0;
  };
}
)zom"_zc);
}

ZC_TEST("Built MIR treats runtime arrays and matches as typed tuple elements") {
  const MirPipelineFixture fixture(R"zom(
fn pack(value: i32) -> ([i32; 2], i32) {
  return ([value, value + 1], match (value) {
    when 0 => 42;
    default => 7;
  });
}
)zom"_zc);
  const auto& function = sourceFunction(fixture, "pack"_zc);
  zc::Maybe<MirLocalId> array;
  zc::Maybe<MirLocalId> savedArray;
  uint32_t assemblies = 0;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() == MirRvalueKind::ArrayAggregate) {
        ZC_EXPECT(assignment.value.arrayAggregateValue().elements.size() == 2);
        array = assignment.destination.local();
      }
      if (assignment.value.kind() == MirRvalueKind::Use && array != zc::none) {
        const auto& source = assignment.value.useValue().operand;
        if (source.kind() != MirOperandKind::Constant && array == source.place().local()) {
          savedArray = assignment.destination.local();
        }
      }
      if (assignment.value.kind() == MirRvalueKind::TupleAggregate) {
        const auto& elements = assignment.value.tupleAggregateValue().elements;
        ZC_REQUIRE(elements.size() == 2);
        ZC_REQUIRE(elements[0].kind() != MirOperandKind::Constant);
        ZC_REQUIRE(elements[1].kind() != MirOperandKind::Constant);
        ZC_EXPECT(elements[0].place().local() == ZC_REQUIRE_NONNULL(savedArray));
        ZC_EXPECT(elements[0].place().resultType() != elements[1].place().resultType());
        ++assemblies;
      }
    }
  }
  ZC_EXPECT(assemblies == 1);
}

ZC_TEST("Ownership keeps an enum tag readable after moving a selected payload") {
  const MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { value: i32 }
impl !Copy for Parcel;
enum Delivery { Missing, Arrived(Parcel) }

fn assess(delivery: Delivery) -> i32 {
  let value = match (delivery) {
    when Delivery::Arrived(parcel) => parcel.value;
    when Delivery::Missing => 1;
  };
  let tag = match (delivery) {
    when Delivery::Arrived(_) => 2;
    when Delivery::Missing => 3;
  };
  return value + tag;
}
)zom"_zc);
  const auto& function = sourceFunction(fixture, "assess"_zc);
  uint32_t tagReads = 0;
  uint32_t payloadMoves = 0;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() == MirRvalueKind::Discriminant) {
        ZC_EXPECT(value.discriminantValue().source.local() == function.locals[0].id);
        ++tagReads;
      }
      if (value.kind() != MirRvalueKind::Use) continue;
      const auto& operand = value.useValue().operand;
      if (operand.kind() != MirOperandKind::Move) continue;
      const auto projections = operand.place().projections();
      if (projections.size() != 1 || projections[0].kind() != MirProjectionKind::PositionalField)
        continue;
      ZC_EXPECT(operand.place().local() == function.locals[0].id);
      ZC_EXPECT(projections[0].positionalFieldValue().variant.isValid());
      ++payloadMoves;
    }
  }
  ZC_EXPECT(tagReads == 4);
  ZC_EXPECT(payloadMoves == 1);
}

ZC_TEST("Ownership retains a loan through a positional match binding") {
  MirPipelineProbe writeWhileBorrowed(R"zom(
fn conflict() -> i32 {
  mut value = 7;
  let pair = (&value, 2);
  let reference = match (pair) { when (selected, _) => selected; };
  value = 8;
  return *reference;
}
)zom"_zc);
  ZC_REQUIRE(writeWhileBorrowed.bound());
  ZC_EXPECT(!writeWhileBorrowed.checked());
  ZC_EXPECT(writeWhileBorrowed.diagnosticCount(diagnostics::DiagID::MutableBorrowConflicts) == 1);
  ZC_EXPECT(writeWhileBorrowed.incidentCount() == 0);

  MirPipelineProbe returnedLocal(R"zom(
fn escape() -> &i32 {
  let value = 7;
  let pair = (&value, 2);
  return match (pair) { when (selected, _) => selected; };
}
)zom"_zc);
  ZC_REQUIRE(returnedLocal.bound());
  ZC_EXPECT(!returnedLocal.checked());
  ZC_EXPECT(returnedLocal.diagnosticCount(diagnostics::DiagID::BorrowDoesNotLiveLongEnough) == 1);
  ZC_EXPECT(returnedLocal.incidentCount() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::mir
