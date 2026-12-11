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

MirFunction isolateClosureBoundary(const MirFunction& source, zc::Vector<MirStatement>&& statements,
                                   MirTerminator&& terminator) {
  // Supply one source-owned block to the closure boundary verifier.
  const auto& entry = source.blocks[0];
  MirFunction candidate{source.owner,
                        source.kind,
                        source.sourceDefinitionKind,
                        source.resultType,
                        source.sourceSpan,
                        zc::Vector<MirSourceScope>(zc::heapArray(source.sourceScopes.asPtr())),
                        zc::Vector<MirLocalDeclaration>(zc::heapArray(source.locals.asPtr())),
                        {}};
  candidate.blocks.add(
      MirBasicBlock{entry.id, entry.sourceScope, zc::mv(statements), zc::mv(terminator)});
  return candidate;
}

struct ClosureBoundarySites final {
  const MirStatement& construction;
  const MirStatement& borrow;
  const MirTerminator& invocation;
};

ClosureBoundarySites closureBoundarySites(const MirFunction& function, identity::DefId closure) {
  zc::Maybe<const MirStatement&> construction;
  zc::Maybe<const MirStatement&> borrow;
  zc::Maybe<const MirTerminator&> invocation;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() == MirRvalueKind::ClosureEnvironment &&
          value.closureEnvironmentValue().closure == closure) {
        construction = statement;
      }
    }
    if (block.terminator.kind() != MirTerminatorKind::Call) continue;
    const auto& call = block.terminator.callValue();
    if (!call.callee.isSourceFor(closure)) continue;
    invocation = block.terminator;
    ZC_REQUIRE(call.arguments.size() == 1);
    ZC_REQUIRE(call.arguments[0].kind() == MirOperandKind::Move);
    const auto pointer = call.arguments[0].place().local();
    for (const auto& statement : block.statements) {
      if (statement.kind() == MirStatementKind::BorrowCreation &&
          statement.borrowCreationValue().destination.local() == pointer) {
        borrow = statement;
      }
    }
  }
  return {ZC_REQUIRE_NONNULL(construction), ZC_REQUIRE_NONNULL(borrow),
          ZC_REQUIRE_NONNULL(invocation)};
}

ZC_TEST("Built MIR validates closure construction, call, and ownership transfer boundaries") {
  const MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { value: i32 }
impl !Copy for Parcel;
fn deliver(parcel: Parcel) -> i32 { return parcel.value; }
fn run(parcel: Parcel, reserve: Parcel, bias: i32) -> i32 {
  let first = () -> i32 => deliver(parcel) + bias;
  let second = () -> i32 => deliver(reserve) + bias;
  let read = () -> i32 => bias;
  return first() + second() + read();
}
)zom"_zc);
  const auto& hir = fixture.sessionRef().getVerifiedHirModules()[0];
  const auto& caller = findFunction(fixture, "run"_zc);
  zc::Vector<identity::DefId> owning;
  identity::DefId copying;
  for (const auto& environment : hir.closureEnvironments()) {
    if (environment.captures.size() == 2) {
      owning.add(environment.closure);
    } else {
      copying = environment.closure;
    }
  }
  ZC_REQUIRE(owning.size() == 2);
  ZC_REQUIRE(copying.isValid());
  const auto first = closureBoundarySites(caller, owning[0]);
  const auto second = closureBoundarySites(caller, owning[1]);
  const auto read = closureBoundarySites(caller, copying);
  const auto& assignment = first.construction.assignmentValue();
  const auto& environment = assignment.value.closureEnvironmentValue();
  const auto& alternate = second.construction.assignmentValue();
  ZC_REQUIRE(alternate.destination.resultType() == assignment.destination.resultType());
  ZC_REQUIRE(environment.elements.size() == 2);
  ZC_REQUIRE(environment.modes.size() == 2);
  using checker::checked::CaptureMode;
  ZC_REQUIRE(environment.modes[0] == CaptureMode::Move);
  ZC_REQUIRE(environment.modes[1] == CaptureMode::Copy);
  ZC_REQUIRE(environment.elements[1].kind() == MirOperandKind::Copy);
  const auto span = first.construction.sourceSpan();
  const auto scalar = environment.elements[1].place().resultType();

  enum class Construction {
    Valid,
    UnknownOwner,
    WrongTupleType,
    MissingField,
    WrongMode,
    CopiedMoveField,
    WrongFieldType,
    ProjectedDestination,
    ReusedSlot,
  };
  for (const auto test :
       {Construction::Valid, Construction::UnknownOwner, Construction::WrongTupleType,
        Construction::MissingField, Construction::WrongMode, Construction::CopiedMoveField,
        Construction::WrongFieldType, Construction::ProjectedDestination,
        Construction::ReusedSlot}) {
    zc::Vector<MirStatement> statements;
    zc::Vector<MirOperand> operands;
    operands.add(environment.elements[0].clone());
    zc::Vector<CaptureMode> modes;
    modes.add(environment.modes[0]);
    if (test != Construction::MissingField) {
      operands.add(environment.elements[1].clone());
      modes.add(environment.modes[1]);
    }
    if (test == Construction::WrongMode) modes[0] = CaptureMode::Copy;
    if (test == Construction::CopiedMoveField)
      operands[0] = MirOperand::copy(environment.elements[0].place().clone());
    if (test == Construction::WrongFieldType)
      operands[0] = MirOperand::move(environment.elements[1].place().clone());
    auto destination = assignment.destination.clone();
    if (test == Construction::ProjectedDestination) {
      const auto field = environment.elements[0].place().resultType();
      zc::Vector<MirProjection> projections;
      projections.add(MirProjection::positionalField(0, environment.resultType, field));
      destination =
          MirPlace(destination.local(), environment.resultType, zc::mv(projections), field);
    }
    const auto owner = test == Construction::UnknownOwner ? caller.owner : environment.closure;
    const auto result = test == Construction::WrongTupleType ? scalar : environment.resultType;
    auto value = MirRvalue::closureEnvironment(owner, zc::mv(operands), zc::mv(modes), result);
    if (test == Construction::ReusedSlot) {
      statements.add(first.construction.clone());
      value = alternate.value.clone();
    }
    statements.add(
        MirStatement::assign(zc::mv(destination), zc::mv(value), assignment.initialization, span));
    const auto candidate =
        isolateClosureBoundary(caller, zc::mv(statements), MirTerminator::returnVoid(span));
    ZC_EXPECT(detail::verifyClosureBoundaries(candidate, hir) == (test == Construction::Valid));
  }

  enum class Invocation {
    ValidDeinitSuffix,
    WrongDeinitSuffix,
    Unwind,
    NoPointer,
    CopiedPointer,
    ProjectedPointer,
    EmptyBlock,
    SharedBorrow,
    WrongOrigin,
    MissingConstruction,
    MissingTransfer,
    CopyWithTransfer,
    OrdinaryCalleeWithTransfer,
  };
  for (const auto test :
       {Invocation::ValidDeinitSuffix, Invocation::WrongDeinitSuffix, Invocation::Unwind,
        Invocation::NoPointer, Invocation::CopiedPointer, Invocation::ProjectedPointer,
        Invocation::EmptyBlock, Invocation::SharedBorrow, Invocation::WrongOrigin,
        Invocation::MissingConstruction, Invocation::MissingTransfer, Invocation::CopyWithTransfer,
        Invocation::OrdinaryCalleeWithTransfer}) {
    const auto& site = test == Invocation::CopyWithTransfer ? read : first;
    const auto& sourceCall = site.invocation.callValue();
    const auto& originalBorrow = site.borrow.borrowCreationValue();
    zc::Vector<MirStatement> statements;
    if (test != Invocation::EmptyBlock) {
      if (test != Invocation::MissingConstruction) statements.add(site.construction.clone());
      if (test == Invocation::WrongOrigin) statements.add(second.construction.clone());
      const auto kind =
          test == Invocation::SharedBorrow ? MirBorrowKind::Shared : originalBorrow.kind;
      auto borrowed = test == Invocation::WrongOrigin ? alternate.destination.clone()
                                                      : originalBorrow.source.clone();
      statements.add(MirStatement::borrowCreation(originalBorrow.destination.clone(), kind,
                                                  zc::mv(borrowed), span));
    }
    if (test == Invocation::ValidDeinitSuffix)
      statements.add(MirStatement::deinitialize(sourceCall.destination.clone(), span));
    if (test == Invocation::WrongDeinitSuffix)
      statements.add(MirStatement::deinitialize(originalBorrow.destination.clone(), span));
    zc::Vector<MirOperand> arguments;
    if (test != Invocation::NoPointer) {
      auto pointer = sourceCall.arguments[0].place().clone();
      if (test == Invocation::ProjectedPointer) {
        zc::Vector<MirProjection> projections;
        projections.add(
            MirProjection::dereference(pointer.rootType(), originalBorrow.source.resultType()));
        pointer = MirPlace(pointer.local(), pointer.rootType(), zc::mv(projections),
                           originalBorrow.source.resultType());
      }
      arguments.add(test == Invocation::CopiedPointer ? MirOperand::copy(zc::mv(pointer))
                                                      : MirOperand::move(zc::mv(pointer)));
    }
    auto effect = sourceCall.effect.clone();
    if (test == Invocation::MissingTransfer) effect = MirCallEffect::noActivation();
    if (test == Invocation::CopyWithTransfer)
      effect = MirCallEffect::consumeClosureEnvironment(originalBorrow.source.local());
    auto callee = sourceCall.callee.clone();
    if (test == Invocation::OrdinaryCalleeWithTransfer)
      callee = MirCallableIdentity::source(findFunction(fixture, "deliver"_zc).owner);
    zc::Maybe<MirBlockId> unwind;
    if (test == Invocation::Unwind) unwind = sourceCall.normalTarget;
    auto terminator = MirTerminator::call(zc::mv(callee), zc::mv(arguments), zc::mv(effect),
                                          sourceCall.destination.clone(), sourceCall.normalTarget,
                                          zc::mv(unwind), span);
    const auto candidate = isolateClosureBoundary(caller, zc::mv(statements), zc::mv(terminator));
    ZC_EXPECT(detail::verifyClosureBoundaries(candidate, hir) ==
              (test == Invocation::ValidDeinitSuffix));
  }

  zc::Maybe<const MirFunction&> callee;
  for (const auto& function : fixture.builtMir().functions()) {
    if (function.owner == owning[0]) callee = function;
  }
  const auto& function = ZC_REQUIRE_NONNULL(callee);
  zc::Maybe<const MirAssignmentStatement&> transfer;
  for (const auto& statement : function.blocks[0].statements) {
    if (statement.kind() == MirStatementKind::Assign &&
        statement.assignmentValue().value.kind() == MirRvalueKind::TakeClosureEnvironment) {
      transfer = statement.assignmentValue();
    }
  }
  const auto& take = ZC_REQUIRE_NONNULL(transfer);
  const auto& environmentSource = take.value.takeClosureEnvironmentValue().source;
  ZC_REQUIRE(function.locals.size() > 1);

  enum class Take {
    Valid,
    Missing,
    Late,
    OrdinaryOwner,
    WrongDefinitionKind,
    NonParameterLocal,
    WrongParameter,
    WithoutDereference,
    WrongReferent,
  };
  for (const auto test : {Take::Valid, Take::Missing, Take::Late, Take::OrdinaryOwner,
                          Take::WrongDefinitionKind, Take::NonParameterLocal, Take::WrongParameter,
                          Take::WithoutDereference, Take::WrongReferent}) {
    zc::Vector<MirStatement> statements;
    if (test == Take::Late)
      statements.add(MirStatement::storageDead(take.destination.local(), span));
    if (test != Take::Missing) {
      auto source = environmentSource.clone();
      if (test == Take::WrongParameter || test == Take::WithoutDereference ||
          test == Take::WrongReferent) {
        zc::Vector<MirProjection> projections;
        const auto root = environmentSource.rootType();
        const auto local = test == Take::WrongParameter ? function.locals[1].id : source.local();
        const auto result = test == Take::WrongReferent ? scalar : source.resultType();
        if (test != Take::WithoutDereference)
          projections.add(MirProjection::dereference(root, result));
        source = MirPlace(local, root, zc::mv(projections),
                          test == Take::WithoutDereference ? root : result);
      }
      statements.add(MirStatement::assign(take.destination.clone(),
                                          MirRvalue::takeClosureEnvironment(zc::mv(source)),
                                          take.initialization, span));
    }
    auto candidate = isolateClosureBoundary(test == Take::OrdinaryOwner ? caller : function,
                                            zc::mv(statements), MirTerminator::returnVoid(span));
    if (test == Take::WrongDefinitionKind)
      candidate.sourceDefinitionKind = identity::DefinitionKind::Function;
    if (test == Take::NonParameterLocal) candidate.locals[0].kind = MirLocalKind::Temporary;
    ZC_EXPECT(detail::verifyClosureBoundaries(candidate, hir) == (test == Take::Valid));
  }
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
