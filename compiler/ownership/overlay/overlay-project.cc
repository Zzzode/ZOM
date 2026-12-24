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
#include "compiler/mir/mir-unsafe-scopes.h"
#include "compiler/ownership/aggregate-events.h"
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

/// \brief Returns true when the semantic type is a raw pointer.
bool isRawPointerType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::RawPointerTypeData>();
}

// A direct move into fresh local storage before any effect has no separate
// parameter cleanup point. Its destination plan retains the entry subject.
bool forwardedAtEntry(const mir::MirFunction& function, const mir::MirLocalDeclaration& parameter) {
  if (function.blocks.empty()) return false;
  for (const auto& statement : function.blocks[0].statements) {
    if (statement.kind() == mir::MirStatementKind::StorageLive) continue;
    if (statement.kind() != mir::MirStatementKind::Assign) return false;
    const auto& assignment = statement.assignmentValue();
    if (assignment.initialization != mir::MirInitializationKind::Initialize ||
        assignment.destination.projections().size() != 0 ||
        assignment.destination.resultType() != parameter.type ||
        assignment.value.kind() != mir::MirRvalueKind::Use)
      return false;
    const auto& source = assignment.value.useValue().operand;
    return source.kind() == mir::MirOperandKind::Move && source.place().local() == parameter.id &&
           source.place().projections().size() == 0;
  }
  return false;
}

bool appendOperand(zc::Vector<MirEventSlot>& slots, zc::Vector<MarkerUse>& markerUses,
                   checker::marker::MarkerProofEngine& proofs, const EventOverlayInput& input,
                   const MirEventKey& event, const mir::MirOperand& operand, identity::DefId copy,
                   bool typeChangingCast = false) {
  zc::Vector<EventRole> roles;
  switch (operand.kind()) {
    case mir::MirOperandKind::Copy:
      roles.add(EventRole::OperandRead);
      roles.add(EventRole::OperandCopy);
      if (!appendMarkerUse(markerUses, proofs, input, event, copy, operand.place().resultType()))
        return false;
      break;
    case mir::MirOperandKind::Move:
      roles.add(EventRole::OperandRead);
      roles.add(EventRole::OperandMove);
      if (typeChangingCast) roles.add(EventRole::CastCarrierInitialize);
      break;
    case mir::MirOperandKind::Constant:
      roles.add(EventRole::ConstantOperand);
      break;
  }
  slots.add(MirEventSlot{event, EventStage::Source, zc::mv(roles)});
  return true;
}

bool isReferenceType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ReferenceTypeData>();
}

bool isExistentialType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ExistentialTypeData>();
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
    zc::Vector<ErasureSiteFact> erasureSites;
    zc::Vector<VerifiedCastResourcePlanFact> castResourcePlans;
    zc::Vector<mir::MirPlace> castDestinations;
    zc::Vector<MirUnsafeOccurrence> unsafeOccurrences;
    zc::HashSet<uint64_t> rawAccesses;
    const auto unsafeEntries = mir::computeUnsafeScopeEntries(function);
    if (unsafeEntries == zc::none) return zc::none;
    for (uint32_t ordinal = 0; ordinal < function.locals.size(); ++ordinal) {
      zc::Vector<EventRole> roles;
      const MirEventKey event{MirLocation{function.owner, MirPoint::entry()}, ordinal};
      roles.add(EventRole::EntryRoot);
      slots.add(MirEventSlot{event, EventStage::Commit, zc::mv(roles)});
      const auto& parameter = function.locals[ordinal];
      if (parameter.kind != mir::MirLocalKind::Parameter ||
          isReferenceType(input.body.semanticTypes, parameter.type)) {
        continue;
      }
      const auto drop = proofs.hasDropComponent(parameter.type);
      if (drop == zc::none) return zc::none;
      if (!ZC_ASSERT_NONNULL(drop) &&
          !isExistentialType(input.body.semanticTypes, parameter.type)) {
        continue;
      }
      if (forwardedAtEntry(function, parameter)) {
        const auto storage = proofs.ownedStructure(parameter.type);
        if (storage == zc::none) return zc::none;
        if (ZC_ASSERT_NONNULL(storage).deinitializer != zc::none) {
          const auto marker = proofs.prove(linear, parameter.type);
          if (marker.is<checker::marker::MarkerProofInvariantRejected>()) return zc::none;
          if (!marker.is<checker::marker::MarkerProofPositive>()) continue;
        }
      }
      const auto root = mir::MirPlace(parameter.id, parameter.type, {}, parameter.type);
      if (!appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, event, root, copy,
                                 linear))
        return zc::none;
    }
    for (const auto& block : function.blocks) {
      zc::Vector<MirEventKey> unsafeEnterStack;
      for (const auto& entry : ZC_ASSERT_NONNULL(unsafeEntries)[block.id.ordinal() - 1]) {
        unsafeEnterStack.add(
            MirEventKey{MirLocation{function.owner,
                                    MirPoint::beforeStatement(entry.block, entry.statementOrdinal)},
                        0});
      }
      // A projection chain and its enclosing cast share one carrier event.
      // Different operand slots keep their own event and restart at zero.
      const auto occurrence = [&](const MirEventKey& event,
                                  checker::checked::UnsafeOperation operation,
                                  ir::CompactSpan span) {
        uint32_t ordinal = 0;
        if (!unsafeOccurrences.empty() && unsafeOccurrences.back().key.event == event) {
          ordinal = unsafeOccurrences.back().key.unsafeOrdinal + 1;
        }
        zc::Maybe<MirEventKey> acknowledgement;
        if (!unsafeEnterStack.empty()) acknowledgement = unsafeEnterStack.back();
        unsafeOccurrences.add(MirUnsafeOccurrence{
            UnsafeBoundaryKey{event, ordinal}, operation,
            checker::checked::UnsafeRequirement::RawPointerBoundary, acknowledgement, span});
      };
      const auto access = [&](const MirEventKey& event, const mir::MirPlace& place) {
        for (const auto& step : place.projections()) {
          if (step.kind() != mir::MirProjectionKind::Dereference) continue;
          ZC_IF_SOME(span, step.dereferenceValue().rawAccess) {
            // Compound updates clone a single checked place for the read and
            // the write. Count that syntax once, even across a call or join.
            const auto key = unsafeSourceKey(span);
            if (rawAccesses.contains(key)) continue;
            rawAccesses.insert(key);
            occurrence(event, checker::checked::UnsafeOperation::RawDereference, span);
          }
        }
      };
      uint32_t statementOrdinal = 0;
      for (const auto& statement : block.statements) {
        const MirLocation location{function.owner,
                                   MirPoint::beforeStatement(block.id, statementOrdinal)};
        auto emit = [&](uint32_t eventOrdinal, EventStage stage, zc::Vector<EventRole>&& roles) {
          slots.add(MirEventSlot{MirEventKey{location, eventOrdinal}, stage, zc::mv(roles)});
        };
        switch (statement.kind()) {
          case mir::MirStatementKind::Assign: {
            const auto& rvalue = statement.assignmentValue().value;
            const bool typeChangingCast = isTypeChangingMove(statement.assignmentValue());
            const bool typeChangingErase =
                rvalue.kind() == mir::MirRvalueKind::Erase &&
                rvalue.eraseValue().sourceType !=
                    statement.assignmentValue().destination.resultType() &&
                rvalue.eraseValue().source.kind() != mir::MirOperandKind::Constant;
            uint32_t nextOrdinal = 0;
            const auto emitOperand = [&](const mir::MirOperand& operand, uint32_t ordinal) {
              if (ordinal != nextOrdinal) return false;
              const MirEventKey event{location, nextOrdinal++};
              if (operand.kind() != mir::MirOperandKind::Constant) access(event, operand.place());
              return appendOperand(slots, markerUses, proofs, input, event, operand, copy,
                                   typeChangingCast);
            };
            if (!aggregate_detail::visitRvalueOperands(rvalue, emitOperand)) return zc::none;
            if (rvalue.kind() == mir::MirRvalueKind::PointerCast &&
                rvalue.pointerCastValue().kind ==
                    checker::checked::CastKind::RawPointerReinterpret) {
              occurrence({location, 0}, checker::checked::UnsafeOperation::RawCast,
                         statement.sourceSpan());
            }
            if (rvalue.kind() == mir::MirRvalueKind::Discriminant) {
              access({location, 0}, rvalue.discriminantValue().source);
            }
            if (rvalue.kind() == mir::MirRvalueKind::Discriminant ||
                rvalue.kind() == mir::MirRvalueKind::FunctionAddress) {
              zc::Vector<EventRole> operandRoles;
              operandRoles.add(rvalue.kind() == mir::MirRvalueKind::Discriminant
                                   ? EventRole::OperandRead
                                   : EventRole::ConstantOperand);
              emit(nextOrdinal++, EventStage::Source, zc::mv(operandRoles));
            }
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            emit(nextOrdinal++, EventStage::Effect, zc::mv(effectRoles));
            zc::Vector<EventRole> commitRoles;
            commitRoles.add(EventRole::DestinationWrite);
            if (typeChangingCast) { commitRoles.add(EventRole::CastCarrierTransfer); }
            if (rvalue.kind() == mir::MirRvalueKind::ClosureEnvironment) {
              commitRoles.add(EventRole::Capture);
            }
            emit(nextOrdinal, EventStage::Commit, zc::mv(commitRoles));
            if (typeChangingCast || typeChangingErase) {
              auto plan = buildCastResourcePlan(function, block, statementOrdinal,
                                                statement.assignmentValue());
              if (plan == zc::none) return zc::none;
              ZC_IF_SOME(value, plan) { castResourcePlans.add(zc::mv(value)); }
              if (typeChangingCast) {
                castDestinations.add(statement.assignmentValue().destination.clone());
              }
            }
            const MirEventKey initialization{location, nextOrdinal};
            access(initialization, statement.assignmentValue().destination);
            zc::Maybe<identity::SemanticTypeId> erasedConcreteType;
            const bool existentialErase =
                rvalue.kind() == mir::MirRvalueKind::Erase &&
                isExistentialType(input.body.semanticTypes,
                                  statement.assignmentValue().destination.resultType());
            if (existentialErase &&
                !isExistentialType(input.body.semanticTypes, rvalue.eraseValue().sourceType)) {
              erasedConcreteType = rvalue.eraseValue().sourceType;
              auto closure = proofs.concreteDropClosure(ZC_ASSERT_NONNULL(erasedConcreteType));
              if (closure == zc::none) return zc::none;
              erasureSites.add(ErasureSiteFact{
                  initialization, statement.assignmentValue().destination.clone(),
                  ZC_ASSERT_NONNULL(erasedConcreteType), ZC_ASSERT_NONNULL(closure).cleanup,
                  ZC_ASSERT_NONNULL(closure).linear});
            }
            if (rvalue.kind() == mir::MirRvalueKind::Use ||
                rvalue.kind() == mir::MirRvalueKind::PointerCast ||
                rvalue.kind() == mir::MirRvalueKind::NominalAggregate ||
                rvalue.kind() == mir::MirRvalueKind::TupleAggregate ||
                rvalue.kind() == mir::MirRvalueKind::ArrayAggregate ||
                rvalue.kind() == mir::MirRvalueKind::ErrorUnion ||
                aggregate_detail::isClosureEnvironmentAssignment(rvalue) ||
                rvalue.kind() == mir::MirRvalueKind::Comparison ||
                rvalue.kind() == mir::MirRvalueKind::Arithmetic ||
                rvalue.kind() == mir::MirRvalueKind::FunctionAddress ||
                rvalue.kind() == mir::MirRvalueKind::Erase) {
              if (!appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input,
                                         initialization, statement.assignmentValue().destination,
                                         copy, linear, zc::mv(erasedConcreteType))) {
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
            access({location, 0}, statement.borrowCreationValue().source);
            access({location, 2}, statement.borrowCreationValue().destination);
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
            access({location, 1}, statement.setDiscriminantValue().destination);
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
            access({location, 0}, deinitPlace);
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
              unsafeEnterStack.add(MirEventKey{location, 0});
            } else {
              unsafeEnterStack.removeLast();
            }
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
        }
        ++statementOrdinal;
      }
      const auto& end = block.terminator;
      const auto before = MirLocation{function.owner, MirPoint::beforeTerminator(block.id)};
      uint32_t terminatorOrdinal = 0;
      const auto operandEvent = [&](const mir::MirOperand& operand, uint32_t ordinal) {
        if (ordinal != terminatorOrdinal) return false;
        const MirEventKey event{before, terminatorOrdinal++};
        if (operand.kind() != mir::MirOperandKind::Constant) access(event, operand.place());
        return appendOperand(slots, markerUses, proofs, input, event, operand, copy);
      };
      if (!aggregate_detail::visitTerminatorOperands(end, operandEvent)) return zc::none;

      // All returning calls and task operations commit the destination on
      // their normal edge, after their source operands and effect event.
      const auto commit = [&](const auto& call) {
        const MirEventKey event{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
        access(event, call.destination);
        zc::Vector<EventRole> roles;
        roles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{event, EventStage::Commit, zc::mv(roles)});
        return appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, event,
                                     call.destination, copy, linear);
      };
      const auto indirect = [&](const auto& call) {
        return call.unwindTarget == zc::none &&
               call.effect.kind() == mir::MirCallEffectKind::NoActivation && commit(call);
      };
      switch (end.kind()) {
        case mir::MirTerminatorKind::Call: {
          const auto& call = end.callValue();
          if (call.unwindTarget != zc::none) return zc::none;
          if (call.effect.consumedClosureEnvironment() != zc::none) {
            zc::Vector<EventRole> roles;
            roles.add(EventRole::OperandRead);
            roles.add(EventRole::OperandMove);
            slots.add(MirEventSlot{MirEventKey{before, terminatorOrdinal++}, EventStage::Source,
                                   zc::mv(roles)});
          }
          if (call.callee.kind() == mir::MirCallableIdentityKind::ExternalCdecl) {
            occurrence({before, terminatorOrdinal}, checker::checked::UnsafeOperation::ExternCall,
                       end.sourceSpan());
          }
          if (!commit(call)) return zc::none;
          if (call.effect.kind() == mir::MirCallEffectKind::ActivateMutableReceiver) {
            auto deferred = projectDeferredActivation(sourceCalls, function, block, call);
            if (deferred == zc::none) return zc::none;
            zc::Vector<EventRole> roles;
            roles.add(EventRole::BorrowActivation);
            slots.add(MirEventSlot{ZC_ASSERT_NONNULL(deferred).activation, EventStage::Commit,
                                   zc::mv(roles)});
            deferredActivations.add(zc::mv(ZC_ASSERT_NONNULL(deferred)));
          }
          break;
        }
        case mir::MirTerminatorKind::CodePointerCall:
          if (!indirect(end.codePointerCallValue())) return zc::none;
          break;
        case mir::MirTerminatorKind::IndirectCall:
          if (!indirect(end.indirectCallValue())) return zc::none;
          break;
        case mir::MirTerminatorKind::TaskSpawn:
          if (!commit(end.taskSpawnValue())) return zc::none;
          break;
        case mir::MirTerminatorKind::TaskJoin:
          if (!commit(end.taskJoinValue())) return zc::none;
          break;
        case mir::MirTerminatorKind::Return:
        case mir::MirTerminatorKind::SwitchInt:
        case mir::MirTerminatorKind::Goto:
        case mir::MirTerminatorKind::Unreachable:
          break;
      }
      zc::Vector<EventRole> effectRoles;
      effectRoles.add(EventRole::Operation);
      slots.add(MirEventSlot{
          MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                      terminatorOrdinal},
          EventStage::Effect, zc::mv(effectRoles)});
    }
    sortSlots(slots);
    sortDeferredActivations(deferredActivations);
    if (!sortMarkerUses(markerUses, identities, input.body.semanticTypes)) return zc::none;
    if (!sortLogicalDropPlans(logicalDropPlans, identities)) return zc::none;
    if (!sortErasureSites(erasureSites, identities)) return zc::none;
    if (!sortCastResourcePlans(castResourcePlans, identities)) return zc::none;
    auto sourceMap = projectSourceMap(function, slots);
    if (sourceMap == zc::none) return zc::none;
    ZC_IF_SOME(value, sourceMap) {
      functions.add(FunctionEventOverlay{function.owner, zc::mv(slots), zc::mv(value),
                                         zc::mv(deferredActivations), zc::mv(markerUses),
                                         zc::mv(logicalDropPlans), zc::mv(erasureSites),
                                         zc::mv(unsafeOccurrences), zc::mv(castResourcePlans)});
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
