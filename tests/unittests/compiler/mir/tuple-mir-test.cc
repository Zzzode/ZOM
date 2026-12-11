// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/built-mir-internal.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::mir {
namespace {

ZC_TEST("Built MIR transfers a consuming closure environment through its leading pointer") {
  constexpr auto source = R"zom(
import core::marker::{Copy};
struct Parcel { value: i32 }
impl !Copy for Parcel;
fn deliver(parcel: Parcel) -> i32 { return parcel.value; }
fn run(parcel: Parcel, extra: i32) -> i32 {
  let closure = (step: i32) -> i32 => deliver(parcel) + extra + step;
  return closure(2);
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const MirPipelineFixture repeated(source);
  ZC_EXPECT(fixture.builtMir().revision().digest() == repeated.builtMir().revision().digest());
  const auto& hir = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(hir.closureEnvironments().size() == 1);
  const auto closure = hir.closureEnvironments()[0].closure;

  size_t constructions = 0;
  size_t consumingCalls = 0;
  size_t transfers = 0;
  for (const auto& function : fixture.builtMir().functions()) {
    ZC_EXPECT(detail::verifyClosureBoundaries(function, hir));
    for (const auto& block : function.blocks) {
      for (const auto& instruction : block.statements) {
        if (instruction.kind() != MirStatementKind::Assign) continue;
        const auto& value = instruction.assignmentValue().value;
        if (value.kind() == MirRvalueKind::ClosureEnvironment) {
          ++constructions;
          ZC_EXPECT(static_cast<uint8_t>(value.kind()) == 0x0c);
          const auto clone = value.clone();
          const auto& environment = clone.closureEnvironmentValue();
          ZC_EXPECT(environment.closure == closure);
          ZC_REQUIRE(environment.elements.size() == 2);
          ZC_REQUIRE(environment.modes.size() == 2);
          ZC_EXPECT(environment.modes[0] == checker::checked::CaptureMode::Move);
          ZC_EXPECT(environment.modes[1] == checker::checked::CaptureMode::Copy);
          ZC_EXPECT(environment.elements[0].kind() == MirOperandKind::Move);
          ZC_EXPECT(environment.elements[1].kind() == MirOperandKind::Copy);
        } else if (value.kind() == MirRvalueKind::TakeClosureEnvironment) {
          ++transfers;
          ZC_EXPECT(static_cast<uint8_t>(value.kind()) == 0x0d);
          ZC_EXPECT(function.owner == closure);
          const auto clone = value.clone();
          const auto& place = clone.takeClosureEnvironmentValue().source;
          ZC_EXPECT(place.local() == function.locals[0].id);
          ZC_REQUIRE(place.projections().size() == 1);
          ZC_EXPECT(place.projections()[0].kind() == MirProjectionKind::Dereference);
        }
      }
      if (block.terminator.kind() != MirTerminatorKind::Call) continue;
      const auto& call = block.terminator.callValue();
      if (!call.callee.isSourceFor(closure)) continue;
      ++consumingCalls;
      ZC_EXPECT(call.effect.kind() == MirCallEffectKind::ConsumeClosureEnvironment);
      ZC_EXPECT(call.effect.clone().consumedClosureEnvironment() != zc::none);
      ZC_REQUIRE(call.arguments.size() == 2);
      ZC_EXPECT(call.arguments[0].kind() == MirOperandKind::Move);
      ZC_EXPECT(call.arguments[1].kind() == MirOperandKind::Constant);
    }
  }
  ZC_EXPECT(constructions == 1);
  ZC_EXPECT(consumingCalls == 1);
  ZC_EXPECT(transfers == 1);
}

const MirFunction& findFunction(const MirPipelineFixture& fixture, zc::StringPtr name) {
  const auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  for (const auto& function : fixture.builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
      if (definition.record().name() == name) return function;
    }
  }
  ZC_FAIL_REQUIRE("missing Built MIR function", name);
}

ZC_TEST("Built MIR forms ordered structural tuple operands and preserves its encoding tag") {
  constexpr auto source = R"zom(
fn assemble(value: i32, ready: bool) -> (i32, bool) { return (value, ready); }
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const MirPipelineFixture second(source);
  const auto& function = findFunction(fixture, "assemble"_zc);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  ZC_EXPECT(verifyMirStructure(function, types));
  ZC_EXPECT(fixture.builtMir().revision().digest() == second.builtMir().revision().digest());
  size_t count = 0;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() != MirRvalueKind::TupleAggregate) continue;
      ++count;
      ZC_EXPECT(static_cast<uint8_t>(value.kind()) == 0x0a);
      const auto copied = value.clone();
      const auto& tuple = copied.tupleAggregateValue();
      ZC_EXPECT(tuple.type == function.resultType);
      ZC_REQUIRE(tuple.elements.size() == 2);
      ZC_EXPECT(tuple.elements[0].place().local() == function.locals[0].id);
      ZC_EXPECT(tuple.elements[1].place().local() == function.locals[1].id);
      ZC_EXPECT(tuple.elements[0].place().resultType() != tuple.elements[1].place().resultType());
    }
  }
  ZC_EXPECT(count == 1);

  MirFunction invalid{function.owner,
                      function.kind,
                      function.sourceDefinitionKind,
                      function.resultType,
                      function.sourceSpan,
                      {},
                      {},
                      {}};
  for (const auto& scope : function.sourceScopes) { invalid.sourceScopes.add(scope); }
  for (const auto& local : function.locals) { invalid.locals.add(local); }
  for (const auto& block : function.blocks) {
    zc::Vector<MirStatement> statements;
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign ||
          statement.assignmentValue().value.kind() != MirRvalueKind::TupleAggregate) {
        statements.add(statement.clone());
        continue;
      }
      const auto& assignment = statement.assignmentValue();
      const auto& tuple = assignment.value.tupleAggregateValue();
      zc::Vector<MirOperand> wrongOrder;
      wrongOrder.add(tuple.elements[1].clone());
      wrongOrder.add(tuple.elements[0].clone());
      statements.add(MirStatement::assign(assignment.destination.clone(),
                                          MirRvalue::tupleAggregate(tuple.type, zc::mv(wrongOrder)),
                                          assignment.initialization, statement.sourceSpan()));
    }
    invalid.blocks.add(
        MirBasicBlock{block.id, block.sourceScope, zc::mv(statements), block.terminator.clone()});
  }
  ZC_EXPECT(!verifyMirStructure(invalid, types));
}

ZC_TEST("Built MIR encodes an ordered runtime array with the appended array tag") {
  constexpr auto source = R"zom(
fn assemble(first: i32, second: i32) -> [i32; 3] { return [first, 7, second]; }
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const MirPipelineFixture second(source);
  const auto& function = findFunction(fixture, "assemble"_zc);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  ZC_EXPECT(verifyMirStructure(function, types));
  ZC_EXPECT(fixture.builtMir().revision().digest() == second.builtMir().revision().digest());
  uint32_t aggregates = 0;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() != MirRvalueKind::ArrayAggregate) continue;
      ++aggregates;
      ZC_EXPECT(static_cast<uint8_t>(value.kind()) == 0x0b);
      const auto cloned = value.clone();
      const auto& array = cloned.arrayAggregateValue();
      ZC_EXPECT(array.type == function.resultType);
      ZC_REQUIRE(array.elements.size() == 3);
      ZC_EXPECT(array.elements[0].place().local() == function.locals[0].id);
      ZC_EXPECT(array.elements[1].kind() == MirOperandKind::Constant);
      ZC_EXPECT(array.elements[2].place().local() == function.locals[1].id);
    }
  }
  ZC_EXPECT(aggregates == 1);
}

ZC_TEST("Built MIR uses existing tags for projections, runtime enum fields and typed calls") {
  const MirPipelineFixture fixture(R"zom(
enum Event { Idle, Sample(i32, bool) }
fn advance(value: i32) -> i32 { return value + 1; }
fn choose() -> fn(i32) -> i32 { return advance; }
fn build(pair: (i32, bool)) -> Event {
  return Event::Sample((choose())(pair.0), pair.1);
}
)zom"_zc);
  const auto& choose = findFunction(fixture, "choose"_zc);
  const auto& advance = findFunction(fixture, "advance"_zc);
  const auto& build = findFunction(fixture, "build"_zc);
  size_t addresses = 0;
  for (const auto& block : choose.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() != MirRvalueKind::FunctionAddress) continue;
      ++addresses;
      ZC_EXPECT(value.functionAddressValue().function == advance.owner);
    }
  }
  size_t aggregateCount = 0;
  size_t indirectCalls = 0;
  uint32_t extracted = 0;
  for (const auto& block : build.blocks) {
    if (block.terminator.kind() == MirTerminatorKind::CodePointerCall) {
      ++indirectCalls;
      const auto& call = block.terminator.codePointerCallValue();
      ZC_EXPECT(call.function.kind() != MirOperandKind::Constant);
      ZC_EXPECT(call.function.place().resultType() == choose.resultType);
      ZC_EXPECT(call.arguments.size() == 1);
    }
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() == MirRvalueKind::ExtractField) {
        const auto index = value.extractFieldValue().fieldIndex;
        ZC_REQUIRE(index < 2);
        extracted |= 1u << index;
      }
      if (value.kind() != MirRvalueKind::NominalAggregate) continue;
      ++aggregateCount;
      const auto& aggregate = value.nominalAggregateValue();
      ZC_REQUIRE(aggregate.elements.size() == 3);
      ZC_EXPECT(aggregate.elements[0].field != aggregate.definition);
      ZC_REQUIRE(aggregate.elements[0].operand.kind() == MirOperandKind::Constant);
      ZC_EXPECT(aggregate.elements[0].operand.constantValue().value.integerValue() != zc::none);
      for (size_t index = 1; index < aggregate.elements.size(); ++index) {
        const auto& field = aggregate.elements[index];
        ZC_EXPECT(field.field == aggregate.definition);
        ZC_EXPECT(field.operand.kind() != MirOperandKind::Constant);
      }
    }
  }
  ZC_EXPECT(addresses == 1);
  ZC_EXPECT(extracted == 3);
  ZC_EXPECT(indirectCalls == 1);
  ZC_EXPECT(aggregateCount == 1);
}

}  // namespace
}  // namespace zomlang::compiler::mir
