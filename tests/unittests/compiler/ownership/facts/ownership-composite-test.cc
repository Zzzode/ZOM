// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ownership/facts/inputs.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::ownership {
namespace {

ZC_TEST("Ownership records each tuple element and runtime enum payload in evaluation order") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Event { Idle, Sample(i32, bool) }
fn assemble(value: i32, ready: bool) -> (Event, i32) {
  let event = Event::Sample(value, ready);
  return (event, value);
}
)zom"_zc);
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& function = checked.builtMir().functions()[0];
  const auto& overlay = checked.eventOverlay().functions()[0];
  ZC_REQUIRE(overlay.owner == function.owner);
  size_t tupleWrites = 0;
  size_t enumWrites = 0;
  for (const auto& block : function.blocks) {
    for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
      const auto& statement = block.statements[ordinal];
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto kind = statement.assignmentValue().value.kind();
      if (kind != mir::MirRvalueKind::TupleAggregate &&
          kind != mir::MirRvalueKind::NominalAggregate) {
        continue;
      }
      const bool tagged = kind == mir::MirRvalueKind::NominalAggregate;
      const uint32_t operandCount = tagged ? 3 : 2;
      const auto point = MirPoint::beforeStatement(block.id, ordinal);
      uint32_t eventCount = 0;
      for (const auto& slot : overlay.slots) {
        if (slot.key.location.point != point) continue;
        ZC_EXPECT(slot.key.operandOrdinal == eventCount);
        if (tagged && eventCount == 0) {
          ZC_EXPECT(slot.roles.contains(EventRole::ConstantOperand));
        } else if (eventCount < operandCount) {
          ZC_EXPECT(slot.roles.contains(EventRole::OperandRead));
          ZC_EXPECT(slot.roles.contains(EventRole::OperandCopy));
        } else if (eventCount == operandCount) {
          ZC_EXPECT(slot.roles.contains(EventRole::Operation));
        } else {
          ZC_EXPECT(slot.roles.contains(EventRole::DestinationWrite));
        }
        ++eventCount;
      }
      ZC_EXPECT(eventCount == operandCount + 2);
      if (tagged) {
        ++enumWrites;
      } else {
        ++tupleWrites;
      }
    }
  }
  ZC_EXPECT(tupleWrites == 1);
  ZC_EXPECT(enumWrites == 1);
}

ZC_TEST("Pattern bindings copy scalars and move nominal values after guard success") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { value: i32 }
impl !Copy for Parcel;
enum Result { Empty, Ready(Parcel, i32) }
fn score(item: Result) -> i32 {
  return match (item) {
    when Result::Ready(parcel, code) if parcel.value < 0 => code;
    when Result::Ready(parcel, code) => parcel.value + code;
    when Result::Empty => 0;
  };
}
)zom"_zc);
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& function = checked.builtMir().functions()[0];
  const auto& overlay = checked.eventOverlay().functions()[0];
  ZC_REQUIRE(overlay.owner == function.owner);
  uint32_t moves = 0;
  uint32_t copies = 0;
  for (const auto& block : function.blocks) {
    for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
      const auto& statement = block.statements[ordinal];
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() != mir::MirRvalueKind::Use) continue;
      const auto& operand = value.useValue().operand;
      if (operand.kind() == mir::MirOperandKind::Constant ||
          operand.place().projections().size() == 0 ||
          operand.place().projections()[0].kind() != mir::MirProjectionKind::PositionalField) {
        continue;
      }
      const auto point = MirPoint::beforeStatement(block.id, ordinal);
      for (const auto& event : overlay.slots) {
        if (event.key.location.point != point) continue;
        if (event.roles.contains(EventRole::OperandMove)) ++moves;
        if (event.roles.contains(EventRole::OperandCopy)) ++copies;
      }
    }
  }
  ZC_EXPECT(moves == 2);
  ZC_EXPECT(copies >= 2);
}

ZC_TEST("Nominal construction checks every operand and records earlier moves at the same point") {
  mir::MirPipelineProbe probe(R"zom(
class Owner { }
struct Boxed { a: Owner, b: Owner }

fn moved(x: Owner, y: Owner) -> Boxed {
  let first = x;
  return Boxed { a: y, b: x };
}

fn repeated(x: Owner) -> Boxed {
  return Boxed { a: x, b: x };
}

fn uninitialized(y: Owner) -> Boxed {
  let x: Owner;
  return Boxed { a: x, b: y };
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::UseAfterMove) == 2);
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::UninitializedPlaceUse) == 1);
  const auto results = probe.diagnostics();
  const auto errors = ZC_REQUIRE_NONNULL(results).authoritative().diagnostics();
  ZC_REQUIRE(errors.size() == 3);
  for (const auto& diagnostic : errors) {
    ZC_REQUIRE(diagnostic.related().size() == 1);
    const auto expected = diagnostic.code() == diagnostics::DiagID::UseAfterMove
                              ? diagnostics::DiagID::ValueMovedHere
                              : diagnostics::DiagID::PlaceBecameUnavailableHere;
    ZC_EXPECT(diagnostic.related()[0].code == expected);
  }
}

ZC_TEST("A field move and replacement restore the aggregate at the loop header and join") {
  const mir::MirPipelineFixture fixture(R"zom(
class Owner { }
struct Pair { mut a: Owner, b: Owner }
fn forward(item: Owner) -> Owner { return item; }

fn restore(input: Pair, again: bool) -> Pair {
  mut pair = input;
  mut repeat = again;
  while (repeat) {
    pair.a = forward(pair.a);
    repeat = false;
  }
  if (again) {
    pair.a = forward(pair.a);
  }
  return pair;
}
)zom"_zc);
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  size_t repairs = 0;
  for (const auto& function : fixture.builtMir().functions()) {
    for (const auto& block : function.blocks) {
      for (uint32_t i = 0; i < block.statements.size(); ++i) {
        const auto& statement = block.statements[i];
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& assignment = statement.assignmentValue();
        if (assignment.destination.projections().size() == 0) continue;
        bool before = false;
        bool after = false;
        for (const auto& initialized : checked.facts().initialization().functions()) {
          if (initialized.owner != function.owner) continue;
          for (const auto& fact : initialized.facts) {
            if (fact.key.place.local() != assignment.destination.local() ||
                fact.key.place.projections().size() != 0)
              continue;
            if (fact.point == MirPoint::beforeStatement(block.id, i)) {
              ZC_EXPECT(!fact.state.mustBeInitialized);
              ZC_REQUIRE(fact.lossCauses.size() == 1);
              ZC_EXPECT(fact.lossCauses[0].kind == facts::InitializationLossKind::Moved);
              before = true;
            }
            if (fact.point == MirPoint::afterStatement(block.id, i)) {
              ZC_EXPECT(fact.state == facts::InitializationState::initialized());
              ZC_EXPECT(fact.lossCauses.empty());
              after = true;
            }
          }
        }
        ZC_EXPECT(before && after);
        ++repairs;
      }
    }
  }
  ZC_EXPECT(repairs == 2);
}

ZC_TEST("A repair preserves the correlation between losses on opposite branches") {
  const mir::MirPipelineFixture fixture(R"zom(
class Owner { }
struct Triple { mut a: Owner, mut b: Owner, mut c: Owner }
fn consume(value: Owner) -> i32 { return 1; }
fn restore(input: Triple, a: Owner, b: Owner, c: Owner, flag: bool) -> Triple {
  mut item = input;
  consume(item.c);
  if (flag) { consume(item.a); } else { consume(item.b); }
  item.c = c;
  item.a = a;
  item.b = b;
  return item;
}
)zom"_zc);
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  size_t repairs = 0;
  for (const auto& function : fixture.builtMir().functions()) {
    for (const auto& block : function.blocks) {
      for (uint32_t i = 0; i < block.statements.size(); ++i) {
        const auto& statement = block.statements[i];
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& destination = statement.assignmentValue().destination;
        if (destination.projections().size() == 0) continue;
        for (const auto& initialized : checked.facts().initialization().functions()) {
          if (initialized.owner != function.owner) continue;
          for (const auto& fact : initialized.facts) {
            if (fact.point != MirPoint::afterStatement(block.id, i) ||
                fact.key.place.local() != destination.local() ||
                fact.key.place.projections().size() != 0)
              continue;
            // After c, neither arm is complete. After a, only the first is
            // complete. After b, both arms have a whole initialized value.
            ZC_REQUIRE(repairs < 3);
            ZC_EXPECT(fact.state.storageLive);
            ZC_EXPECT(fact.state.mayBeInitialized == (repairs >= 1));
            ZC_EXPECT(fact.state.mustBeInitialized == (repairs == 2));
            ZC_EXPECT(fact.lossCauses.size() == 2 - repairs);
            ++repairs;
          }
        }
      }
    }
  }
  ZC_EXPECT(repairs == 3);
}

ZC_TEST("Only unresolved sibling losses survive a field replacement after a branch") {
  mir::MirPipelineProbe probe(R"zom(
class Owner { }
struct Pair { mut a: Owner, b: Owner }

fn consume(item: Owner) -> i32 { return 1; }
fn incomplete(a: Owner, b: Owner, c: Owner, take: bool) -> Pair {
  mut pair = Pair { a: a, b: b };
  if (take) { consume(pair.b); }
  let second = pair.a;
  pair.a = c;
  return pair;
}

fn both(a: Owner, b: Owner) -> Pair {
  let pair = Pair { a: a, b: b };
  let first = pair.a;
  let second = pair.b;
  return pair;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_REQUIRE(probe.diagnosticCount(diagnostics::DiagID::UseAfterMove) == 2);
  const auto results = probe.diagnostics();
  const auto errors = ZC_REQUIRE_NONNULL(results).authoritative().diagnostics();
  ZC_REQUIRE(errors.size() == 2);
  ZC_REQUIRE(errors[0].related().size() == 1);
  ZC_EXPECT(errors[0].related()[0].code == diagnostics::DiagID::ValueMovedHere);
  const auto notes = errors[1].related();
  ZC_REQUIRE(notes.size() == 2);
  ZC_EXPECT(notes[0].code == diagnostics::DiagID::ValueMovedHere);
  ZC_EXPECT(notes[1].code == diagnostics::DiagID::ValueMovedHere);
  ZC_EXPECT(notes[0].location.range().byteStart < notes[1].location.range().byteStart);
}

ZC_TEST("A field write cannot repair a missing initialization or move of the entire root") {
  mir::MirPipelineProbe probe(R"zom(
class Owner { }
struct Pair { mut a: Owner, b: Owner }
fn incomplete(a: Owner) -> Pair {
  mut pair: Pair;
  pair.a = a;
  return pair;
}
fn lost(p: Pair, a: Owner) -> Pair {
  mut pair = p;
  let q = pair;
  pair.a = a;
  return pair;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  const auto results = probe.diagnostics();
  const auto errors = ZC_REQUIRE_NONNULL(results).authoritative().diagnostics();
  ZC_REQUIRE(errors.size() == 2);
  ZC_EXPECT(errors[0].code() == diagnostics::DiagID::UninitializedPlaceUse);
  ZC_REQUIRE(errors[0].related().size() == 1);
  ZC_EXPECT(errors[0].related()[0].code == diagnostics::DiagID::PlaceBecameUnavailableHere);
  ZC_EXPECT(errors[1].code() == diagnostics::DiagID::UseAfterMove);
  ZC_REQUIRE(errors[1].related().size() == 1);
  ZC_EXPECT(errors[1].related()[0].code == diagnostics::DiagID::ValueMovedHere);
}

ZC_TEST("A tuple projection preserves the origin of a borrowed value") {
  mir::MirPipelineProbe probe(R"zom(
fn escape() -> &i32 {
  let value: i32 = 17;
  let pair = (false, (&value, 3));
  return pair.1.0;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::BorrowDoesNotLiveLongEnough) == 1);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("An enum result cannot erase the nested region of a payload reference") {
  mir::MirPipelineProbe probe(R"zom(
enum Packet { Data(&i32) }
fn packet(value: &i32) -> Packet { return Packet::Data(value); }
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::BorrowOutputRegionUnexpressible));
  ZC_EXPECT(probe.incidentCount() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::ownership
