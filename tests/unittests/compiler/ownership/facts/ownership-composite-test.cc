// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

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
