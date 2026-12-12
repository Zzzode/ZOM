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

#include "compiler/mir/mir-cfg.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/flow-subset.h"
#include "compiler/ownership/facts/init-internal.h"

namespace zomlang::compiler::ownership::facts {
namespace detail {
namespace {

bool sameProjection(const mir::MirProjection& left, const mir::MirProjection& right) {
  if (left.kind() != right.kind() || left.inputType() != right.inputType() ||
      left.resultType() != right.resultType()) {
    return false;
  }
  switch (left.kind()) {
    case mir::MirProjectionKind::Field:
      return left.fieldValue().field == right.fieldValue().field;
    case mir::MirProjectionKind::Index:
      return left.indexValue().index == right.indexValue().index;
    case mir::MirProjectionKind::Dereference:
      return true;
    case mir::MirProjectionKind::Downcast:
      return left.downcastValue().variant == right.downcastValue().variant;
    case mir::MirProjectionKind::PositionalField:
      return left.positionalFieldValue() == right.positionalFieldValue();
    case mir::MirProjectionKind::Subslice:
      return left.subsliceValue().first == right.subsliceValue().first &&
             left.subsliceValue().pastLast == right.subsliceValue().pastLast;
  }
  return false;
}

zc::Maybe<size_t> localIndex(const mir::MirFunction& function, mir::MirLocalId local) {
  for (size_t index = 0; index < function.locals.size(); ++index) {
    if (function.locals[index].id == local) return index;
  }
  return zc::none;
}

}  // namespace

MirEventKey eventAt(identity::DefId owner, MirPoint&& point, uint32_t ordinal) {
  return MirEventKey{MirLocation{owner, zc::mv(point)}, ordinal};
}

bool isPathWithin(const mir::MirPlace& root, const mir::MirPlace& candidate) {
  if (root.local() != candidate.local() || root.rootType() != candidate.rootType() ||
      root.projections().size() > candidate.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < root.projections().size(); ++index) {
    if (!sameProjection(root.projections()[index], candidate.projections()[index])) return false;
  }
  return true;
}

bool validLocalPlace(const mir::MirFunction& function, const mir::MirPlace& place) {
  if (!place.hasConsistentTypeChain()) { return false; }
  auto index = localIndex(function, place.local());
  if (index == zc::none) { return false; }
  ZC_IF_SOME(value, index) {
    const auto& local = function.locals[value];
    if (place.rootType() != local.type) { return false; }
    for (const auto& projection : place.projections()) {
      if (!projection.isStructurallyValid()) return false;
      if (projection.kind() != mir::MirProjectionKind::Index) continue;
      if (localIndex(function, projection.indexValue().index) == zc::none) return false;
    }
    return place.projections().size() != 0 || place.resultType() == local.type;
  }
  ZC_UNREACHABLE
}

bool samePlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  if (left.local() != right.local() || left.rootType() != right.rootType() ||
      left.resultType() != right.resultType() ||
      left.projections().size() != right.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < left.projections().size(); ++index) {
    if (!sameProjection(left.projections()[index], right.projections()[index])) return false;
  }
  return true;
}

MovePathKey cloneKey(const MovePathKey& key) { return MovePathKey{key.owner, key.place.clone()}; }

namespace {

zc::Vector<InitializationLossCause> oneLossCause(InitializationLossKind kind, MirEventKey&& event,
                                                 MovePathKey&& path) {
  zc::Vector<InitializationLossCause> causes;
  causes.add(InitializationLossCause{kind, zc::mv(event), zc::mv(path)});
  return causes;
}

zc::Vector<InitializationLossCause> cloneLossCauses(
    zc::ArrayPtr<const InitializationLossCause> causes) {
  zc::Vector<InitializationLossCause> cloned;
  for (const auto& cause : causes) {
    cloned.add(InitializationLossCause{cause.kind, cloneEvent(cause.event),
                                       MovePathKey{cause.path.owner, cause.path.place.clone()}});
  }
  return cloned;
}

zc::Vector<InitializationPathState> cloneStates(
    zc::ArrayPtr<const InitializationPathState> states) {
  zc::Vector<InitializationPathState> cloned;
  for (const auto& state : states) {
    cloned.add(InitializationPathState{state.state, cloneLossCauses(state.lossCauses.asPtr())});
  }
  return cloned;
}

bool joinPathStates(zc::ArrayPtr<const InitializationPathState> left,
                    zc::ArrayPtr<const InitializationPathState> right,
                    zc::Vector<InitializationPathState>& joined) {
  if (left.size() != right.size()) return false;
  for (size_t index = 0; index < left.size(); ++index) {
    joined.add(InitializationPathState{
        InitializationLattice::joinState(left[index].state, right[index].state),
        InitializationLattice::mergeLossCauses(left[index].lossCauses.asPtr(),
                                               right[index].lossCauses.asPtr())});
  }
  return true;
}

void setUnavailable(InitializationPathState& state, InitializationLossKind kind,
                    MirEventKey&& event, MovePathKey&& path, InitializationState unavailable) {
  state.state = unavailable;
  state.lossCauses = oneLossCause(kind, zc::mv(event), zc::mv(path));
}

void setInitialized(InitializationPathState& state) {
  state.state = InitializationState::initialized();
  zc::Vector<InitializationLossCause> noCauses;
  state.lossCauses = zc::mv(noCauses);
}

zc::Maybe<size_t> pathIndex(const MovePathFunction& paths, const mir::MirPlace& place) {
  for (size_t index = 0; index < paths.facts.size(); ++index) {
    if (samePlace(paths.facts[index].key.place, place)) return index;
  }
  return zc::none;
}

bool setUnavailable(const MovePathFunction& paths, zc::Vector<InitializationPathState>& states,
                    const mir::MirPlace& place, InitializationLossKind kind, MirEventKey&& event,
                    InitializationState unavailable) {
  if (states.size() != paths.facts.size()) return false;
  // A loss at `place` reaches the place itself, every descendant (the moved projection carries
  // its children with it), and every ancestor (a partial move makes the aggregate unavailable).
  // The causal path is always the operation place, so an ancestor fact records exactly which
  // descendant moved. For a root place the ancestor test matches only the root itself, leaving
  // storage-live and storage-dead behavior unchanged.
  MovePathKey causePath{paths.owner, place.clone()};
  bool found = false;
  for (size_t index = 0; index < paths.facts.size(); ++index) {
    const auto& path = paths.facts[index].key.place;
    if (!isPathWithin(place, path) && !isPathWithin(path, place)) continue;
    setUnavailable(states[index], kind, cloneEvent(event),
                   MovePathKey{causePath.owner, causePath.place.clone()}, unavailable);
    found = true;
  }
  return found;
}

bool setInitialized(const MovePathFunction& paths, zc::Vector<InitializationPathState>& states,
                    const mir::MirPlace& place) {
  if (states.size() != paths.facts.size()) return false;
  bool found = false;
  for (size_t index = 0; index < paths.facts.size(); ++index) {
    if (!isPathWithin(place, paths.facts[index].key.place)) continue;
    setInitialized(states[index]);
    found = true;
  }
  return found;
}

}  // namespace

bool applyOperand(const mir::MirFunction& function, const MovePathFunction& paths,
                  const mir::MirOperand& operand, MirEventKey&& event,
                  zc::Vector<InitializationPathState>& states) {
  if (operand.kind() == mir::MirOperandKind::Constant) return true;
  if (!validLocalPlace(function, operand.place())) { return false; }
  if (operand.kind() == mir::MirOperandKind::Move) {
    return setUnavailable(paths, states, operand.place(), InitializationLossKind::Moved,
                          zc::mv(event), InitializationState::uninitialized());
  }
  return true;
}

namespace {

bool applyRvalue(const mir::MirFunction& function, const MovePathFunction& paths,
                 const mir::MirRvalue& rvalue, MirEventKey&& event,
                 zc::Vector<InitializationPathState>& states) {
  if (rvalue.kind() == mir::MirRvalueKind::Use) {
    return applyOperand(function, paths, rvalue.useValue().operand, zc::mv(event), states);
  }
  if (rvalue.kind() == mir::MirRvalueKind::TakeClosureEnvironment) {
    const auto operand = mir::MirOperand::move(rvalue.takeClosureEnvironmentValue().source.clone());
    return applyOperand(function, paths, operand, zc::mv(event), states);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Comparison) {
    const auto& comparison = rvalue.comparisonValue();
    MirEventKey leftEvent = event;
    ++event.operandOrdinal;
    return applyOperand(function, paths, comparison.left, zc::mv(leftEvent), states) &&
           applyOperand(function, paths, comparison.right, zc::mv(event), states);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Arithmetic) {
    const auto& arithmetic = rvalue.arithmeticValue();
    MirEventKey leftEvent = event;
    ++event.operandOrdinal;
    return applyOperand(function, paths, arithmetic.left, zc::mv(leftEvent), states) &&
           applyOperand(function, paths, arithmetic.right, zc::mv(event), states);
  }
  if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
    return applyOperand(function, paths, rvalue.extractFieldValue().source, zc::mv(event), states);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Discriminant) {
    return validLocalPlace(function, rvalue.discriminantValue().source);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Erase) {
    return applyOperand(function, paths, rvalue.eraseValue().source, zc::mv(event), states);
  }
  if (rvalue.kind() == mir::MirRvalueKind::ErrorUnion) {
    return applyOperand(function, paths, rvalue.errorUnionValue().payload, zc::mv(event), states);
  }
  if (rvalue.kind() == mir::MirRvalueKind::FunctionAddress) {
    // A code pointer reads no owner local; only the destination becomes
    // initialized through the assign event.
    return true;
  }
  if (aggregate_detail::aggregateOperandCount(rvalue) != zc::none) {
    return aggregate_detail::visitAggregateOperands(
        rvalue, [&](const mir::MirOperand& operand, uint32_t ordinal) {
          MirEventKey source = event;
          source.operandOrdinal += ordinal;
          return applyOperand(function, paths, operand, zc::mv(source), states);
        });
  }
  const auto& aggregate = rvalue.nominalAggregateValue();
  if (!aggregate.definition.isValid() || !aggregate.type.isValid()) return false;
  for (const auto& element : aggregate.elements) {
    if (!element.field.isValid()) return false;
    MirEventKey elementEvent = event;
    if (!applyOperand(function, paths, element.operand, zc::mv(elementEvent), states)) {
      return false;
    }
  }
  return true;
}

}  // namespace

bool initialize(const mir::MirFunction& function, const MovePathFunction& paths,
                const mir::MirPlace& place, zc::Vector<InitializationPathState>& states,
                bool overwrite) {
  if (!validLocalPlace(function, place)) { return false; }
  auto index = pathIndex(paths, place);
  if (index == zc::none) { return false; }
  ZC_IF_SOME(value, index) {
    const auto state = states[value].state;
    if (!state.storageLive) { return false; }
    if (!overwrite && state.mayBeInitialized) { return false; }
    return setInitialized(paths, states, place);
  }
  ZC_UNREACHABLE
}

bool appendFacts(zc::Vector<InitializationFact>& facts, MirPoint point,
                 const mir::MirFunction& function, const MovePathFunction& paths,
                 zc::ArrayPtr<const InitializationPathState> states) {
  for (const auto& path : paths.facts) {
    if (path.key.owner != function.owner || !validLocalPlace(function, path.key.place)) {
      return false;
    }
    auto index = pathIndex(paths, path.key.place);
    if (index == zc::none) return false;
    ZC_IF_SOME(value, index) {
      facts.add(InitializationFact{point, cloneKey(path.key), states[value].state,
                                   cloneLossCauses(states[value].lossCauses.asPtr())});
    }
  }
  return true;
}

bool applyStatement(const mir::MirFunction& function, const MovePathFunction& paths,
                    const mir::MirStatement& statement, mir::MirBlockId block, uint32_t ordinal,
                    zc::Vector<InitializationPathState>& states) {
  auto statementEvent = [&]() {
    return eventAt(function.owner, MirPoint::beforeStatement(block, ordinal), 0);
  };
  switch (statement.kind()) {
    case mir::MirStatementKind::Assign: {
      const auto& assignment = statement.assignmentValue();
      if (!applyRvalue(function, paths, assignment.value, statementEvent(), states)) {
        return false;
      }
      if (!initialize(function, paths, assignment.destination, states,
                      assignment.initialization == mir::MirInitializationKind::Overwrite)) {
        return false;
      }
      return true;
    }
    case mir::MirStatementKind::StorageLive: {
      auto root = rootKey(
          function.owner,
          function.locals[ZC_ASSERT_NONNULL(localIndex(function, statement.storageLocal()))]);
      if (!canStartStorage(paths, root, states)) return false;
      return setUnavailable(paths, states, root.place, InitializationLossKind::NeverInitialized,
                            statementEvent(), InitializationState::uninitialized());
    }
    case mir::MirStatementKind::StorageDead: {
      auto root = rootKey(
          function.owner,
          function.locals[ZC_ASSERT_NONNULL(localIndex(function, statement.storageLocal()))]);
      const bool dropsAtExit =
          aggregate_detail::hasClosureEnvironment(function, root.place.local());
      if (!canEndStorage(paths, root, states, dropsAtExit)) return false;
      return setUnavailable(paths, states, root.place, InitializationLossKind::StorageEnded,
                            statementEvent(), InitializationState::dead());
    }
    case mir::MirStatementKind::BorrowCreation: {
      const auto& borrow = statement.borrowCreationValue();
      return validLocalPlace(function, borrow.source) &&
             initialize(function, paths, borrow.destination, states, false);
    }
    case mir::MirStatementKind::SetDiscriminant:
      return validLocalPlace(function, statement.setDiscriminantValue().destination);
    case mir::MirStatementKind::Deinitialize: {
      const auto& deinitialization = statement.deinitializeValue();
      if (!validLocalPlace(function, deinitialization.destination)) return false;
      return setUnavailable(paths, states, deinitialization.destination,
                            InitializationLossKind::Deinitialized, statementEvent(),
                            InitializationState::uninitialized());
    }
    case mir::MirStatementKind::UnsafeScopeBoundary:
      return true;
  }
  return false;
}

namespace {

zc::Maybe<size_t> blockIndex(const mir::MirFunction& function, mir::MirBlockId id) {
  for (size_t index = 0; index < function.blocks.size(); ++index) {
    if (function.blocks[index].id == id) return index;
  }
  return zc::none;
}

zc::Vector<mir::MirBlockId> predecessorBlocks(const FlowFunction& flow, mir::MirBlockId target) {
  zc::Vector<mir::MirBlockId> predecessors;
  for (const auto& point : flow.points) {
    if (point.kind() != PointKind::Cfg) continue;
    const auto& location = point.cfgValue().point;
    if (location.kind() != MirPointKind::Edge) continue;
    if (location.edgeValue().to != target) continue;
    bool duplicate = false;
    for (const auto predecessor : predecessors) {
      if (predecessor == location.edgeValue().from) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) predecessors.add(location.edgeValue().from);
  }
  // Deterministic fold order independent of flow point ordering; the canonical
  // loss-cause sort makes joins order-independent, so this is defense-in-depth.
  basic::stableSort(predecessors.asPtr(), [&](const auto& left, const auto& right) {
    return left.ordinal() < right.ordinal();
  });
  return predecessors;
}

enum class PredecessorAvailability { Partial, Complete };

// Iteration joins available predecessor states. Emission requires every
// predecessor. The synthetic incoming edge to entry also supplies its seed.
zc::Maybe<zc::Vector<InitializationPathState>> joinPredecessorStates(
    const mir::MirFunction& function, const FlowFunction& flow, mir::MirBlockId target,
    zc::ArrayPtr<const zc::Maybe<zc::Vector<InitializationPathState>>> blockExitStates,
    zc::Maybe<zc::ArrayPtr<const InitializationPathState>> entrySeed,
    PredecessorAvailability availability) {
  zc::Maybe<zc::Vector<InitializationPathState>> joined;
  ZC_IF_SOME(seed, entrySeed) { joined = cloneStates(seed); }
  for (const auto predecessor : predecessorBlocks(flow, target)) {
    auto index = blockIndex(function, predecessor);
    if (index == zc::none) return zc::none;
    const auto& exit = blockExitStates[ZC_ASSERT_NONNULL(index)];
    if (exit == zc::none) {
      if (availability == PredecessorAvailability::Complete) return zc::none;
      continue;
    }
    const auto& states = ZC_ASSERT_NONNULL(exit);
    if (joined == zc::none) {
      joined = cloneStates(states.asPtr());
    } else {
      zc::Vector<InitializationPathState> merged;
      if (!joinPathStates(ZC_ASSERT_NONNULL(joined).asPtr(), states.asPtr(), merged)) {
        return zc::none;
      }
      joined = zc::mv(merged);
    }
  }
  return joined;
}

/// \brief Equality over one block's incoming state vector for fixpoint
/// convergence: same lattice state and identical canonical loss-cause set at
/// every path. Loss causes are canonically sorted by mergeLossCauses, so an
/// elementwise comparison is order-stable.
bool statesEqual(zc::ArrayPtr<const InitializationPathState> left,
                 zc::ArrayPtr<const InitializationPathState> right) {
  if (left.size() != right.size()) return false;
  for (size_t index = 0; index < left.size(); ++index) {
    if (!(left[index].state == right[index].state)) return false;
    if (left[index].lossCauses.size() != right[index].lossCauses.size()) return false;
    for (size_t cause = 0; cause < left[index].lossCauses.size(); ++cause) {
      const auto& l = left[index].lossCauses[cause];
      const auto& r = right[index].lossCauses[cause];
      if (l.kind != r.kind || l.event != r.event || l.path.owner != r.path.owner ||
          !samePlace(l.path.place, r.path.place)) {
        return false;
      }
    }
  }
  return true;
}

/// \brief Seeds the entry-block incoming state: parameters are initialized,
/// every other move path is dead with a NeverInitialized loss cause.
zc::Maybe<zc::Vector<InitializationPathState>> seedEntryStates(const mir::MirFunction& function,
                                                               const MovePathFunction& paths) {
  zc::Vector<InitializationPathState> states;
  for (const auto& path : paths.facts) {
    if (path.key.owner != function.owner || !validLocalPlace(function, path.key.place)) {
      return zc::none;
    }
    auto localIndexValue = localIndex(function, path.key.place.local());
    if (localIndexValue == zc::none) return zc::none;
    const auto& local = function.locals[ZC_ASSERT_NONNULL(localIndexValue)];
    if (local.kind == mir::MirLocalKind::Parameter) {
      states.add(InitializationPathState{InitializationState::initialized(),
                                         zc::Vector<InitializationLossCause>()});
    } else {
      states.add(InitializationPathState{
          InitializationState::dead(),
          oneLossCause(InitializationLossKind::NeverInitialized,
                       eventAt(function.owner, MirPoint::entry(),
                               static_cast<uint32_t>(ZC_ASSERT_NONNULL(localIndexValue))),
                       cloneKey(path.key))});
    }
  }
  return states;
}
}  // namespace

/// \brief Derives the initialization facts for one MIR function.
///
/// The worklist computes the join of predecessor exit states at each block.
/// A successor is re-enqueued when either its predecessor's lattice state or
/// canonical loss-cause set changes. The emission pass replays the transfer
/// from stable incoming states in ascending block-index order.
zc::Maybe<InitializationFunction> deriveFunction(const mir::MirFunction& function,
                                                 const FlowFunction& flow,
                                                 const MovePathFunction& paths) {
  if (!isAdmittedFlowSubset(function)) return zc::none;

  auto seeded = seedEntryStates(function, paths);
  if (seeded == zc::none) return zc::none;
  const zc::ArrayPtr<const InitializationPathState> initialStates =
      ZC_ASSERT_NONNULL(seeded).asPtr();

  zc::Vector<zc::Maybe<zc::Vector<InitializationPathState>>> blockExitStates;
  for (size_t index = 0; index < function.blocks.size(); ++index) blockExitStates.add(zc::none);

  const auto incomingStates = [&](size_t index, PredecessorAvailability availability) {
    zc::Maybe<zc::ArrayPtr<const InitializationPathState>> entrySeed;
    if (index == 0) entrySeed = initialStates;
    return joinPredecessorStates(function, flow, function.blocks[index].id, blockExitStates.asPtr(),
                                 entrySeed, availability);
  };

  zc::Vector<size_t> worklist;
  auto pending = zc::heapArray<bool>(function.blocks.size());
  for (size_t index = function.blocks.size(); index != 0; --index) {
    worklist.add(index - 1);
    pending[index - 1] = true;
  }
  while (worklist.size() != 0) {
    const size_t current = worklist[worklist.size() - 1];
    worklist.removeLast();
    pending[current] = false;

    auto joined = incomingStates(current, PredecessorAvailability::Partial);
    if (joined == zc::none) continue;
    auto incoming = zc::mv(ZC_ASSERT_NONNULL(joined));
    if (!transferBlock(function, paths, function.blocks[current], incoming, zc::none)) {
      return zc::none;
    }
    bool grew = blockExitStates[current] == zc::none ||
                !statesEqual(ZC_ASSERT_NONNULL(blockExitStates[current]).asPtr(), incoming.asPtr());
    if (!grew) continue;
    blockExitStates[current] = cloneStates(incoming.asPtr());
    const auto enqueueSuccessor = [&](mir::MirBlockId successor) {
      auto index = blockIndex(function, successor);
      if (index == zc::none) return false;
      const size_t next = ZC_ASSERT_NONNULL(index);
      if (!pending[next]) {
        pending[next] = true;
        worklist.add(next);
      }
      return true;
    };
    if (!mir::forEachMirSuccessor(function.blocks[current].terminator, enqueueSuccessor)) {
      return zc::none;
    }
  }

  zc::Vector<InitializationFact> facts;
  if (!appendFacts(facts, MirPoint::entry(), function, paths, initialStates)) return zc::none;
  for (size_t index = 0; index < function.blocks.size(); ++index) {
    auto joined = incomingStates(index, PredecessorAvailability::Complete);
    if (joined == zc::none) return zc::none;
    auto& states = ZC_ASSERT_NONNULL(joined);
    if (!transferBlock(function, paths, function.blocks[index], states, facts)) return zc::none;
  }
  return InitializationFunction{function.owner, zc::mv(facts)};
}

}  // namespace detail

}  // namespace zomlang::compiler::ownership::facts
