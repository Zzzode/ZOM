// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/checker/core/marker-authority.h"
#include "compiler/ownership/overlay/overlay-internal.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/hash.h"
#include "zc/core/map.h"

namespace zomlang::compiler::ownership::overlay_detail {

namespace {

struct ReceiverCallKey final {
  identity::DefId callee;
  ir::CompactSpan span;

  bool operator==(const ReceiverCallKey&) const noexcept = default;

  uint32_t hashCode() const noexcept {
    return zc::hashCode(callee, static_cast<uint32_t>(span.file), span.byteStart, span.byteEnd);
  }
};

using ReceiverCallIndex =
    zc::HashMap<ReceiverCallKey, zc::Maybe<const hir::HirReceiverCallExpression&>>;

zc::Maybe<DeferredActivationFact> projectDeferredActivation(const ReceiverCallIndex& sourceCalls,
                                                            const mir::MirFunction& function,
                                                            const mir::MirBasicBlock& block,
                                                            const mir::MirCallTerminator& call) {
  if (call.effect.kind() != mir::MirCallEffectKind::ActivateMutableReceiver ||
      call.callee.kind() != mir::MirCallableIdentityKind::Source) {
    return zc::none;
  }
  const auto activated = call.effect.activatedMutableReceiver();
  if (activated == zc::none) return zc::none;
  const auto receiverCall =
      sourceCalls.find(ReceiverCallKey{call.callee.sourceValue(), block.terminator.sourceSpan()});
  if (receiverCall == zc::none || ZC_ASSERT_NONNULL(receiverCall) == zc::none) return zc::none;

  zc::Maybe<uint32_t> issueOrdinal;
  for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
    const auto& statement = block.statements[ordinal];
    if (statement.kind() != mir::MirStatementKind::BorrowCreation) continue;
    const auto& borrow = statement.borrowCreationValue();
    if (borrow.kind != mir::MirBorrowKind::Mutable ||
        borrow.destination.local() != ZC_ASSERT_NONNULL(activated)) {
      continue;
    }
    if (issueOrdinal != zc::none) return zc::none;
    issueOrdinal = ordinal;
  }
  if (issueOrdinal == zc::none) return zc::none;

  ZC_IF_SOME(hirCall, ZC_ASSERT_NONNULL(receiverCall)) {
    zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
    for (const auto step : hirCall.receiverAdjustments) { steps.add(step); }
    const MirEventKey issue{
        MirLocation{function.owner,
                    MirPoint::beforeStatement(block.id, ZC_ASSERT_NONNULL(issueOrdinal))},
        1};
    const MirEventKey receiverSource{
        MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
    const MirEventKey activation{
        MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 1};
    return DeferredActivationFact{LoanKey{issue},
                                  receiverSource,
                                  activation,
                                  hirCall.receiverMode,
                                  hirCall.receiverSourceType,
                                  hirCall.receiverType,
                                  zc::mv(steps)};
  }
  ZC_UNREACHABLE
}

zc::Maybe<zc::Vector<MirEventSource>> projectSourceMap(const mir::MirFunction& function,
                                                       const zc::Vector<MirEventSlot>& slots) {
  zc::Vector<MirEventSource> sources;
  for (const auto& slot : slots) {
    auto span = sourceForEvent(function, slot.key);
    if (span == zc::none) return zc::none;
    ZC_IF_SOME(value, span) { sources.add(MirEventSource{slot.key, value}); }
  }
  for (size_t index = 1; index < sources.size(); ++index) {
    if (sources[index - 1].key == sources[index].key) return zc::none;
  }
  return sources;
}

bool sameMirPlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  if (left.local() != right.local() || left.rootType() != right.rootType() ||
      left.resultType() != right.resultType() ||
      left.projections().size() != right.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < left.projections().size(); ++index) {
    const auto& lp = left.projections()[index];
    const auto& rp = right.projections()[index];
    if (lp.kind() != rp.kind() || lp.inputType() != rp.inputType() ||
        lp.resultType() != rp.resultType()) {
      return false;
    }
    switch (lp.kind()) {
      case mir::MirProjectionKind::Field:
        if (lp.fieldValue().field != rp.fieldValue().field) return false;
        break;
      case mir::MirProjectionKind::Index:
        if (lp.indexValue().index != rp.indexValue().index) return false;
        break;
      case mir::MirProjectionKind::Dereference:
        break;
      case mir::MirProjectionKind::Downcast:
        if (lp.downcastValue().variant != rp.downcastValue().variant) return false;
        break;
      case mir::MirProjectionKind::Subslice:
        if (lp.subsliceValue().first != rp.subsliceValue().first ||
            lp.subsliceValue().pastLast != rp.subsliceValue().pastLast) {
          return false;
        }
        break;
    }
  }
  return true;
}

/// \brief Reports whether one statement constructs a closure value.
///
/// Closure construction is not yet admitted by surface admission, so no MIR
/// statement can construct a closure today and this reports false for every
/// statement. This is the single capture-boundary hook shared by the builder
/// and the verifier: when closures are admitted, the predicate gains the
/// closure check and both paths start emitting EventRole::Capture on
/// the construction commit event.
bool isClosureConstruction(const mir::MirStatement& statement) noexcept {
  switch (statement.kind()) {
    case mir::MirStatementKind::Assign:
    case mir::MirStatementKind::StorageLive:
    case mir::MirStatementKind::StorageDead:
    case mir::MirStatementKind::BorrowCreation:
    case mir::MirStatementKind::SetDiscriminant:
    case mir::MirStatementKind::Deinitialize:
    case mir::MirStatementKind::UnsafeScopeBoundary:
      return false;
  }
  return false;
}

/// \brief Returns true when a move assignment reinterprets a value to a different type.
///
/// A type-changing move is the MIR projection of a checked-cast transmute: the
/// operand's bits are preserved but its result type differs from the destination.
/// The overlay emits cast-carrier roles and a resource plan for each such move.
bool isTypeChangingMove(const mir::MirAssignmentStatement& assignment) {
  if (assignment.value.kind() != mir::MirRvalueKind::Use) return false;
  const auto& operand = assignment.value.useValue().operand;
  if (operand.kind() != mir::MirOperandKind::Move) return false;
  return operand.place().resultType() != assignment.destination.resultType();
}

/// \brief Builds one verified cast-resource plan for a type-changing move assignment.
///
/// The carrier is initialized at the source event and transferred at the commit
/// event. A type-changing move has no failure edge, so the mode is Guaranteed and
/// the route proof is Identity (the resource subject is preserved unchanged).
zc::Maybe<VerifiedCastResourcePlanFact> buildCastResourcePlan(
    const mir::MirFunction& function, const mir::MirBasicBlock& block, uint32_t statementOrdinal,
    const mir::MirAssignmentStatement& assignment) {
  const auto& operand = assignment.value.useValue().operand;
  const MirEventKey carrierEvent{
      MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)}, 0};
  const MirEventKey successEvent{
      MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)}, 2};
  zc::Vector<CastResourceRoute> routes;
  routes.add(CastResourceRoute{operand.place().clone(), assignment.destination.clone(),
                               CastResourceRouteProof(CastResourceRouteIdentity{})});
  return VerifiedCastResourcePlanFact{CastCarrierKey{carrierEvent},
                                      checker::checked::CastMode::Guaranteed,
                                      checker::checked::CastKind::RawPointerReinterpret,
                                      operand.place().resultType(),
                                      assignment.destination.resultType(),
                                      assignment.destination.resultType(),
                                      carrierEvent,
                                      successEvent,
                                      zc::mv(routes)};
}

/// \brief Returns true when the semantic type is a raw pointer.
bool isRawPointerType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::RawPointerTypeData>();
}

/// \brief Returns true when a place's projection chain dereferences a raw pointer.
///
/// A raw-pointer dereference is an unsafe operation: the MIR builder wraps it in
/// Enter/Exit unsafe-scope boundary statements, and the overlay projects one
/// MirUnsafeOccurrence per detected dereference so the init-fact source verifier
/// can enforce that every raw-pointer boundary is acknowledged.
bool placeHasRawPointerDereference(const mir::MirPlace& place,
                                   const type::SemanticTypeStore& semanticTypes) {
  for (const auto& projection : place.projections()) {
    if (projection.kind() != mir::MirProjectionKind::Dereference) continue;
    if (isRawPointerType(semanticTypes, projection.inputType())) return true;
  }
  return false;
}

bool operandHasRawPointerDereference(const mir::MirOperand& operand,
                                     const type::SemanticTypeStore& semanticTypes) {
  if (operand.kind() == mir::MirOperandKind::Constant) return false;
  return placeHasRawPointerDereference(operand.place(), semanticTypes);
}

bool rvalueHasRawPointerDereference(const mir::MirRvalue& rvalue,
                                    const type::SemanticTypeStore& semanticTypes) {
  switch (rvalue.kind()) {
    case mir::MirRvalueKind::Use:
      return operandHasRawPointerDereference(rvalue.useValue().operand, semanticTypes);
    case mir::MirRvalueKind::NominalAggregate:
      for (const auto& element : rvalue.nominalAggregateValue().elements) {
        if (operandHasRawPointerDereference(element.operand, semanticTypes)) return true;
      }
      return false;
    case mir::MirRvalueKind::Comparison:
      return operandHasRawPointerDereference(rvalue.comparisonValue().left, semanticTypes) ||
             operandHasRawPointerDereference(rvalue.comparisonValue().right, semanticTypes);
    case mir::MirRvalueKind::Arithmetic:
      return operandHasRawPointerDereference(rvalue.arithmeticValue().left, semanticTypes) ||
             operandHasRawPointerDereference(rvalue.arithmeticValue().right, semanticTypes);
    case mir::MirRvalueKind::Erase:
      return operandHasRawPointerDereference(rvalue.eraseValue().source, semanticTypes);
    case mir::MirRvalueKind::ErrorUnion:
      return operandHasRawPointerDereference(rvalue.errorUnionValue().payload, semanticTypes);
    case mir::MirRvalueKind::ExtractField:
      return operandHasRawPointerDereference(rvalue.extractFieldValue().source, semanticTypes);
    case mir::MirRvalueKind::Discriminant:
      return placeHasRawPointerDereference(rvalue.discriminantValue().source, semanticTypes);
    case mir::MirRvalueKind::FunctionAddress:
      return false;
  }
  return false;
}

bool statementHasRawPointerDereference(const mir::MirStatement& statement,
                                       const type::SemanticTypeStore& semanticTypes) {
  switch (statement.kind()) {
    case mir::MirStatementKind::Assign: {
      const auto& assign = statement.assignmentValue();
      return placeHasRawPointerDereference(assign.destination, semanticTypes) ||
             rvalueHasRawPointerDereference(assign.value, semanticTypes);
    }
    case mir::MirStatementKind::BorrowCreation: {
      const auto& borrow = statement.borrowCreationValue();
      return placeHasRawPointerDereference(borrow.destination, semanticTypes) ||
             placeHasRawPointerDereference(borrow.source, semanticTypes);
    }
    case mir::MirStatementKind::SetDiscriminant:
      return placeHasRawPointerDereference(statement.setDiscriminantValue().destination,
                                           semanticTypes);
    case mir::MirStatementKind::Deinitialize:
      return placeHasRawPointerDereference(statement.deinitializeValue().destination,
                                           semanticTypes);
    case mir::MirStatementKind::StorageLive:
    case mir::MirStatementKind::StorageDead:
    case mir::MirStatementKind::UnsafeScopeBoundary:
      return false;
  }
  return false;
}

bool terminatorHasRawPointerDereference(const mir::MirTerminator& terminator,
                                        const type::SemanticTypeStore& semanticTypes) {
  switch (terminator.kind()) {
    case mir::MirTerminatorKind::Return: {
      bool found = false;
      ZC_IF_SOME(value, terminator.returnValue().value) {
        found = operandHasRawPointerDereference(value, semanticTypes);
      }
      return found;
    }
    case mir::MirTerminatorKind::Call: {
      const auto& call = terminator.callValue();
      if (placeHasRawPointerDereference(call.destination, semanticTypes)) return true;
      for (const auto& argument : call.arguments) {
        if (operandHasRawPointerDereference(argument, semanticTypes)) return true;
      }
      return false;
    }
    case mir::MirTerminatorKind::IndirectCall: {
      const auto& call = terminator.indirectCallValue();
      if (placeHasRawPointerDereference(call.destination, semanticTypes)) return true;
      if (operandHasRawPointerDereference(call.receiver, semanticTypes)) return true;
      for (const auto& argument : call.arguments) {
        if (operandHasRawPointerDereference(argument, semanticTypes)) return true;
      }
      return false;
    }
    case mir::MirTerminatorKind::CodePointerCall: {
      const auto& call = terminator.codePointerCallValue();
      if (placeHasRawPointerDereference(call.destination, semanticTypes)) return true;
      if (operandHasRawPointerDereference(call.function, semanticTypes)) return true;
      for (const auto& argument : call.arguments) {
        if (operandHasRawPointerDereference(argument, semanticTypes)) return true;
      }
      return false;
    }
    case mir::MirTerminatorKind::SwitchInt:
      return operandHasRawPointerDereference(terminator.switchIntValue().discriminant,
                                             semanticTypes);
    case mir::MirTerminatorKind::TaskSpawn: {
      const auto& spawn = terminator.taskSpawnValue();
      return operandHasRawPointerDereference(spawn.argument, semanticTypes) ||
             placeHasRawPointerDereference(spawn.destination, semanticTypes);
    }
    case mir::MirTerminatorKind::TaskJoin: {
      const auto& join = terminator.taskJoinValue();
      return operandHasRawPointerDereference(join.handle, semanticTypes) ||
             placeHasRawPointerDereference(join.destination, semanticTypes);
    }
    case mir::MirTerminatorKind::Goto:
    case mir::MirTerminatorKind::Unreachable:
      return false;
  }
  return false;
}

/// \brief Appends the overlay Source/Commit slots, marker uses, and logical
/// drop plan for one RFC 0060 task terminator. This mirrors the direct-call
/// terminator projection minus receiver activation, which freestanding task
/// calls never carry.
bool appendTaskTerminatorOverlay(const mir::MirFunction& function, const mir::MirBasicBlock& block,
                                 const EventOverlayInput& input,
                                 checker::marker::MarkerProofEngine& proofs, identity::DefId copy,
                                 identity::DefId linear, zc::Vector<MirEventSlot>& slots,
                                 zc::Vector<MarkerUse>& markerUses,
                                 zc::Vector<LogicalDropPlan>& logicalDropPlans,
                                 uint32_t& terminatorOrdinal) {
  const auto operandRoles = [](mir::MirOperandKind kind) -> zc::Vector<EventRole> {
    zc::Vector<EventRole> roles;
    switch (kind) {
      case mir::MirOperandKind::Copy:
        roles.add(EventRole::OperandRead);
        roles.add(EventRole::OperandCopy);
        return roles;
      case mir::MirOperandKind::Move:
        roles.add(EventRole::OperandRead);
        roles.add(EventRole::OperandMove);
        return roles;
      case mir::MirOperandKind::Constant:
        roles.add(EventRole::ConstantOperand);
        return roles;
    }
    return roles;
  };
  const mir::MirOperand* operand;
  const mir::MirPlace* destination;
  mir::MirBlockId normalTarget;
  if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
    const auto& spawn = block.terminator.taskSpawnValue();
    operand = &spawn.argument;
    destination = &spawn.destination;
    normalTarget = spawn.normalTarget;
  } else {
    const auto& join = block.terminator.taskJoinValue();
    operand = &join.handle;
    destination = &join.destination;
    normalTarget = join.normalTarget;
  }
  const MirEventKey sourceEvent{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                terminatorOrdinal++};
  slots.add(MirEventSlot{sourceEvent, EventStage::Source, operandRoles(operand->kind())});
  if (operand->kind() == mir::MirOperandKind::Copy &&
      !appendMarkerUse(markerUses, proofs, input, sourceEvent, copy,
                       operand->place().resultType())) {
    return false;
  }
  zc::Vector<EventRole> commitRoles;
  commitRoles.add(EventRole::DestinationWrite);
  slots.add(MirEventSlot{
      MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, normalTarget)}, 0},
      EventStage::Commit, zc::mv(commitRoles)});
  const MirEventKey initialization{
      MirLocation{function.owner, MirPoint::edge(block.id, 0, normalTarget)}, 0};
  if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                       destination->resultType()) ||
      !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                       destination->resultType())) {
    return false;
  }
  if (markerUses.size() < 2 ||
      !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                             *destination, markerUses[markerUses.size() - 2],
                             markerUses[markerUses.size() - 1], copy, linear)) {
    return false;
  }
  return true;
}

/// \brief Appends one unsafe occurrence for a raw-pointer dereference at the
/// given event, with acknowledgement set to the dominating unsafe-enter event
/// (or none when the dereference is outside every unsafe scope).
void appendUnsafeOccurrence(zc::Vector<MirUnsafeOccurrence>& occurrences, const MirEventKey& event,
                            const zc::Vector<MirEventKey>& unsafeEnterStack,
                            ir::CompactSpan sourceSpan) {
  zc::Maybe<MirEventKey> acknowledgement = zc::none;
  if (!unsafeEnterStack.empty()) { acknowledgement = unsafeEnterStack.back(); }
  occurrences.add(MirUnsafeOccurrence{UnsafeBoundaryKey{event, 0},
                                      checker::checked::UnsafeOperation::RawDereference,
                                      checker::checked::UnsafeRequirement::RawPointerBoundary,
                                      zc::mv(acknowledgement), sourceSpan});
}

bool isReferenceType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ReferenceTypeData>();
}

}  // namespace

zc::Maybe<zc::Vector<FunctionEventOverlay>> projectCandidateFunctions(
    const EventOverlayInput& input, const checker::CheckerIdentityAuthority& identities,
    checker::marker::MarkerProofEngine& proofs) {
  const auto& builtMir = input.built;
  const auto copy = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  const auto linear = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Linear);
  if (!copy.isValid() || !linear.isValid() || copy == linear) return zc::none;
  const auto receiverCalls = input.hir.receiverCalls();
  ReceiverCallIndex sourceCalls;
  sourceCalls.reserve(receiverCalls.size());
  for (const auto& call : receiverCalls) {
    sourceCalls.upsert(ReceiverCallKey{call.callee, call.sourceSpan}, call,
                       [](auto& existing, auto&&) { existing = zc::none; });
  }

  zc::Vector<FunctionEventOverlay> functions;
  for (const auto& function : builtMir.functions()) {
    // Destructor bodies are not analyzed as standalone overlay functions:
    // their cleanup is referenced declaratively through the drop plan's
    // declared deinitializer action and discharged by drop elaboration. An
    // empty or void-let deinit therefore contributes zero overlay functions.
    if (function.sourceDefinitionKind == identity::DefinitionKind::Destructor) continue;
    zc::Vector<MirEventSlot> slots;
    zc::Vector<DeferredActivationFact> deferredActivations;
    zc::Vector<MarkerUse> markerUses;
    zc::Vector<LogicalDropPlan> logicalDropPlans;
    zc::Vector<VerifiedCastResourcePlanFact> castResourcePlans;
    zc::Vector<mir::MirPlace> castDestinations;
    zc::Vector<MirUnsafeOccurrence> unsafeOccurrences;
    zc::Vector<MirEventKey> unsafeEnterStack;
    for (uint32_t ordinal = 0; ordinal < function.locals.size(); ++ordinal) {
      zc::Vector<EventRole> roles;
      const MirEventKey event{MirLocation{function.owner, MirPoint::entry()}, ordinal};
      roles.add(EventRole::EntryRoot);
      slots.add(MirEventSlot{event, EventStage::Commit, zc::mv(roles)});
    }
    for (const auto& block : function.blocks) {
      uint32_t statementOrdinal = 0;
      for (const auto& statement : block.statements) {
        auto emit = [&](uint32_t eventOrdinal, EventStage stage, zc::Vector<EventRole>&& roles) {
          slots.add(MirEventSlot{
              MirEventKey{MirLocation{function.owner,
                                      MirPoint::beforeStatement(block.id, statementOrdinal)},
                          eventOrdinal},
              stage, zc::mv(roles)});
        };
        switch (statement.kind()) {
          case mir::MirStatementKind::Assign: {
            const auto& rvalue = statement.assignmentValue().value;
            const bool typeChangingCast = isTypeChangingMove(statement.assignmentValue());
            uint32_t nextOrdinal = 0;
            const auto emitOperand = [&](const mir::MirOperand& operand) {
              zc::Vector<EventRole> operandRoles;
              switch (operand.kind()) {
                case mir::MirOperandKind::Copy: {
                  operandRoles.add(EventRole::OperandRead);
                  operandRoles.add(EventRole::OperandCopy);
                  const MirEventKey event{
                      MirLocation{function.owner,
                                  MirPoint::beforeStatement(block.id, statementOrdinal)},
                      nextOrdinal};
                  if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                                       operand.place().resultType())) {
                    return false;
                  }
                  break;
                }
                case mir::MirOperandKind::Move:
                  operandRoles.add(EventRole::OperandRead);
                  operandRoles.add(EventRole::OperandMove);
                  if (typeChangingCast) { operandRoles.add(EventRole::CastCarrierInitialize); }
                  break;
                case mir::MirOperandKind::Constant:
                  operandRoles.add(EventRole::ConstantOperand);
                  break;
              }
              emit(nextOrdinal++, EventStage::Source, zc::mv(operandRoles));
              return true;
            };
            if (rvalue.kind() == mir::MirRvalueKind::Use) {
              if (!emitOperand(rvalue.useValue().operand)) return zc::none;
            } else if (rvalue.kind() == mir::MirRvalueKind::Arithmetic) {
              const auto& binary = rvalue.arithmeticValue();
              if (!emitOperand(binary.left) || !emitOperand(binary.right)) return zc::none;
            } else if (rvalue.kind() == mir::MirRvalueKind::Comparison) {
              const auto& binary = rvalue.comparisonValue();
              if (!emitOperand(binary.left) || !emitOperand(binary.right)) return zc::none;
            } else if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
              if (!emitOperand(rvalue.extractFieldValue().source)) return zc::none;
            } else if (rvalue.kind() == mir::MirRvalueKind::Discriminant) {
              zc::Vector<EventRole> operandRoles;
              operandRoles.add(EventRole::OperandRead);
              emit(nextOrdinal++, EventStage::Source, zc::mv(operandRoles));
            } else {
              zc::Vector<EventRole> operandRoles;
              operandRoles.add(EventRole::ConstantOperand);
              emit(nextOrdinal++, EventStage::Source, zc::mv(operandRoles));
            }
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            emit(nextOrdinal++, EventStage::Effect, zc::mv(effectRoles));
            zc::Vector<EventRole> commitRoles;
            commitRoles.add(EventRole::DestinationWrite);
            if (typeChangingCast) { commitRoles.add(EventRole::CastCarrierTransfer); }
            if (isClosureConstruction(statement)) { commitRoles.add(EventRole::Capture); }
            emit(nextOrdinal, EventStage::Commit, zc::mv(commitRoles));
            if (typeChangingCast) {
              auto plan = buildCastResourcePlan(function, block, statementOrdinal,
                                                statement.assignmentValue());
              if (plan == zc::none) return zc::none;
              ZC_IF_SOME(value, plan) { castResourcePlans.add(zc::mv(value)); }
              castDestinations.add(statement.assignmentValue().destination.clone());
            }
            const MirEventKey initialization{
                MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)},
                nextOrdinal};
            if (rvalue.kind() == mir::MirRvalueKind::Use ||
                rvalue.kind() == mir::MirRvalueKind::NominalAggregate ||
                rvalue.kind() == mir::MirRvalueKind::Comparison ||
                rvalue.kind() == mir::MirRvalueKind::Arithmetic ||
                rvalue.kind() == mir::MirRvalueKind::FunctionAddress) {
              if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                                   statement.assignmentValue().destination.resultType()) ||
                  !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                                   statement.assignmentValue().destination.resultType())) {
                return zc::none;
              }
              if (markerUses.size() < 2 ||
                  !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input,
                                         initialization, statement.assignmentValue().destination,
                                         markerUses[markerUses.size() - 2],
                                         markerUses[markerUses.size() - 1], copy, linear)) {
                return zc::none;
              }
            }
            break;
          }
          case mir::MirStatementKind::StorageLive: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::StorageLive);
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
          case mir::MirStatementKind::StorageDead: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::StorageDead);
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
          case mir::MirStatementKind::BorrowCreation: {
            zc::Vector<EventRole> sourceRoles;
            sourceRoles.add(EventRole::OperandRead);
            emit(0, EventStage::Source, zc::mv(sourceRoles));
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::BorrowIssue);
            emit(1, EventStage::Effect, zc::mv(effectRoles));
            zc::Vector<EventRole> commitRoles;
            commitRoles.add(EventRole::DestinationWrite);
            emit(2, EventStage::Commit, zc::mv(commitRoles));
            break;
          }
          case mir::MirStatementKind::SetDiscriminant: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            zc::Vector<EventRole> commitRoles;
            commitRoles.add(EventRole::DestinationWrite);
            commitRoles.add(EventRole::SetDiscriminant);
            emit(1, EventStage::Commit, zc::mv(commitRoles));
            break;
          }
          case mir::MirStatementKind::Deinitialize: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::Deinitialize);
            const auto& deinitPlace = statement.deinitializeValue().destination;
            for (const auto& castDestination : castDestinations) {
              if (sameMirPlace(deinitPlace, castDestination)) {
                effectRoles.add(EventRole::CastCarrierDrop);
                break;
              }
            }
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
          case mir::MirStatementKind::UnsafeScopeBoundary: {
            const auto& boundary = statement.unsafeScopeBoundaryValue();
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            if (boundary.kind == mir::MirUnsafeScopeBoundaryKind::Enter) {
              effectRoles.add(EventRole::UnsafeAcknowledgement);
              unsafeEnterStack.add(
                  MirEventKey{MirLocation{function.owner,
                                          MirPoint::beforeStatement(block.id, statementOrdinal)},
                              0});
            } else {
              if (!unsafeEnterStack.empty()) unsafeEnterStack.removeLast();
            }
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
        }
        if (statementHasRawPointerDereference(statement, input.body.semanticTypes)) {
          appendUnsafeOccurrence(
              unsafeOccurrences,
              MirEventKey{MirLocation{function.owner,
                                      MirPoint::beforeStatement(block.id, statementOrdinal)},
                          0},
              unsafeEnterStack, statement.sourceSpan());
        }
        ++statementOrdinal;
      }
      uint32_t terminatorOrdinal = 0;
      if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
        ZC_IF_SOME(value, block.terminator.returnValue().value) {
          zc::Vector<EventRole> operandRoles;
          switch (value.kind()) {
            case mir::MirOperandKind::Copy:
              operandRoles.add(EventRole::OperandRead);
              operandRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              operandRoles.add(EventRole::OperandRead);
              operandRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              operandRoles.add(EventRole::ConstantOperand);
              break;
          }
          slots.add(MirEventSlot{
              MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                          terminatorOrdinal++},
              EventStage::Source, zc::mv(operandRoles)});
          if (value.kind() == mir::MirOperandKind::Copy) {
            const MirEventKey event{
                MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
            if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                                 value.place().resultType())) {
              return zc::none;
            }
          }
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
        const auto& call = block.terminator.indirectCallValue();
        if (call.unwindTarget != zc::none) return zc::none;
        if (call.effect.kind() != mir::MirCallEffectKind::NoActivation) return zc::none;
        // Receiver operand at ordinal 0.
        {
          zc::Vector<EventRole> receiverRoles;
          switch (call.receiver.kind()) {
            case mir::MirOperandKind::Copy:
              receiverRoles.add(EventRole::OperandRead);
              receiverRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              receiverRoles.add(EventRole::OperandRead);
              receiverRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              receiverRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(receiverRoles)});
          if (call.receiver.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               call.receiver.place().resultType())) {
            return zc::none;
          }
        }
        // Arguments at ordinal 1+.
        for (const auto& argument : call.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)},
                        0},
            EventStage::Commit, zc::mv(commitRoles)});
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             call.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             call.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   call.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
        const auto& pointerCall = block.terminator.codePointerCallValue();
        if (pointerCall.unwindTarget != zc::none) return zc::none;
        if (pointerCall.effect.kind() != mir::MirCallEffectKind::NoActivation) return zc::none;
        // Function pointer operand at ordinal 0.
        {
          zc::Vector<EventRole> pointerRoles;
          switch (pointerCall.function.kind()) {
            case mir::MirOperandKind::Copy:
              pointerRoles.add(EventRole::OperandRead);
              pointerRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              pointerRoles.add(EventRole::OperandRead);
              pointerRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              pointerRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(pointerRoles)});
          if (pointerCall.function.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               pointerCall.function.place().resultType())) {
            return zc::none;
          }
        }
        // Arguments at ordinal 1+.
        for (const auto& argument : pointerCall.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{
                MirLocation{function.owner, MirPoint::edge(block.id, 0, pointerCall.normalTarget)},
                0},
            EventStage::Commit, zc::mv(commitRoles)});
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, pointerCall.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             pointerCall.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             pointerCall.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   pointerCall.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
        const auto& call = block.terminator.callValue();
        if (call.unwindTarget != zc::none) return zc::none;
        for (const auto& argument : call.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)},
                        0},
            EventStage::Commit, zc::mv(commitRoles)});
        if (call.effect.commitsOnNormalEdge()) {
          if (call.effect.activatedMutableReceiver() == zc::none) return zc::none;
          zc::Vector<EventRole> activationRoles;
          activationRoles.add(EventRole::BorrowActivation);
          slots.add(MirEventSlot{
              MirEventKey{
                  MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 1},
              EventStage::Commit, zc::mv(activationRoles)});
          auto deferred = projectDeferredActivation(sourceCalls, function, block, call);
          if (deferred == zc::none) return zc::none;
          ZC_IF_SOME(value, deferred) { deferredActivations.add(zc::mv(value)); }
        }
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             call.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             call.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   call.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
        const auto& discriminant = block.terminator.switchIntValue().discriminant;
        zc::Vector<EventRole> operandRoles;
        switch (discriminant.kind()) {
          case mir::MirOperandKind::Copy:
            operandRoles.add(EventRole::OperandRead);
            operandRoles.add(EventRole::OperandCopy);
            break;
          case mir::MirOperandKind::Move:
            operandRoles.add(EventRole::OperandRead);
            operandRoles.add(EventRole::OperandMove);
            break;
          case mir::MirOperandKind::Constant:
            operandRoles.add(EventRole::ConstantOperand);
            break;
        }
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                        terminatorOrdinal++},
            EventStage::Source, zc::mv(operandRoles)});
        if (discriminant.kind() == mir::MirOperandKind::Copy) {
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  0};
          if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                               discriminant.place().resultType())) {
            return zc::none;
          }
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn ||
                 block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
        if (!appendTaskTerminatorOverlay(function, block, input, proofs, copy, linear, slots,
                                         markerUses, logicalDropPlans, terminatorOrdinal)) {
          return zc::none;
        }
      } else if (block.terminator.kind() != mir::MirTerminatorKind::Goto &&
                 block.terminator.kind() != mir::MirTerminatorKind::Unreachable) {
        // Goto and Unreachable carry no operands and emit only the Effect slot.
        // Any other terminator kind is outside the overlay's closed algebra.
        return zc::none;
      }
      zc::Vector<EventRole> effectRoles;
      effectRoles.add(EventRole::Operation);
      slots.add(MirEventSlot{
          MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                      terminatorOrdinal},
          EventStage::Effect, zc::mv(effectRoles)});
      if (terminatorHasRawPointerDereference(block.terminator, input.body.semanticTypes)) {
        appendUnsafeOccurrence(
            unsafeOccurrences,
            MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0},
            unsafeEnterStack, block.terminator.sourceSpan());
      }
    }
    sortSlots(slots);
    sortDeferredActivations(deferredActivations);
    if (!sortMarkerUses(markerUses, identities, input.body.semanticTypes)) return zc::none;
    if (!sortLogicalDropPlans(logicalDropPlans, identities)) return zc::none;
    if (!sortCastResourcePlans(castResourcePlans, identities)) return zc::none;
    auto sourceMap = projectSourceMap(function, slots);
    if (sourceMap == zc::none) return zc::none;
    ZC_IF_SOME(value, sourceMap) {
      functions.add(FunctionEventOverlay{function.owner, zc::mv(slots), zc::mv(value),
                                         zc::mv(deferredActivations), zc::mv(markerUses),
                                         zc::mv(logicalDropPlans), zc::mv(unsafeOccurrences),
                                         zc::mv(castResourcePlans)});
    }
  }
  if (!sortFunctions(functions, identities)) return zc::none;
  return functions;
}

bool hasRawToReferenceCast(const VerifiedCastResourcePlanFact& plan,
                           const type::SemanticTypeStore& semanticTypes) {
  if (!isRawPointerType(semanticTypes, plan.carrierType)) return false;
  return isReferenceType(semanticTypes, plan.targetType) ||
         isReferenceType(semanticTypes, plan.resultType);
}

}  // namespace zomlang::compiler::ownership::overlay_detail
