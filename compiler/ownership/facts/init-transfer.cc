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

#include "compiler/basic/sort.h"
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

MirEventKey cloneEvent(const MirEventKey& event) {
  return eventAt(event.location.owner, MirPoint(event.location.point), event.operandOrdinal);
}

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

bool applyRvalue(const mir::MirFunction& function, const MovePathFunction& paths,
                 const mir::MirRvalue& rvalue, MirEventKey&& event,
                 zc::Vector<InitializationPathState>& states) {
  if (rvalue.kind() == mir::MirRvalueKind::Use) {
    return applyOperand(function, paths, rvalue.useValue().operand, zc::mv(event), states);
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
      if (!canEndStorage(paths, root, states)) return false;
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

zc::Maybe<zc::Vector<InitializationPathState>> joinPredecessorStates(
    const mir::MirFunction& function, const FlowFunction& flow, mir::MirBlockId target,
    zc::ArrayPtr<const zc::Maybe<zc::Vector<InitializationPathState>>> blockExitStates) {
  const auto predecessors = predecessorBlocks(flow, target);
  if (predecessors.size() == 0) return zc::none;
  zc::Maybe<zc::Vector<InitializationPathState>> joined;
  for (const auto predecessor : predecessors) {
    auto index = blockIndex(function, predecessor);
    if (index == zc::none) return zc::none;
    const auto& exit = blockExitStates[ZC_ASSERT_NONNULL(index)];
    if (exit == zc::none) return zc::none;
    ZC_IF_SOME(states, exit) {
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
  }
  return joined;
}

/// \brief Join of the predecessor exit states that have already been computed,
/// skipping predecessors whose exit state is not yet available.
///
/// This is the monotone step of the convergence fixpoint: a diamond join or a
/// loop header is reached before all of its predecessors are computed, so the
/// strict joinPredecessorStates (which fails closed on any missing predecessor)
/// cannot be used during iteration. The join lattice is idempotent and
/// commutative, so folding whatever predecessors are ready and re-enqueueing on
/// growth converges to the same fixpoint the strict join produces once every
/// predecessor is present. Returns none when no predecessor exit is computed
/// yet, or when a predecessor block cannot be resolved.
zc::Maybe<zc::Vector<InitializationPathState>> joinComputedPredecessors(
    const mir::MirFunction& function, const FlowFunction& flow, mir::MirBlockId target,
    zc::ArrayPtr<const zc::Maybe<zc::Vector<InitializationPathState>>> blockExitStates) {
  const auto predecessors = predecessorBlocks(flow, target);
  if (predecessors.size() == 0) return zc::none;
  zc::Maybe<zc::Vector<InitializationPathState>> joined;
  for (const auto predecessor : predecessors) {
    auto index = blockIndex(function, predecessor);
    if (index == zc::none) return zc::none;
    const auto& exit = blockExitStates[ZC_ASSERT_NONNULL(index)];
    if (exit == zc::none) continue;  // Predecessor not yet computed; fold later.
    ZC_IF_SOME(states, exit) {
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
  }
  return joined;
}

/// \brief Successor block ids of one terminator on its normal edges.
///
/// Call yields its normal target, Goto its target, and SwitchInt every arm
/// target plus the default. Return and Unreachable have no successors.
zc::Vector<mir::MirBlockId> terminatorSuccessors(const mir::MirTerminator& terminator) {
  zc::Vector<mir::MirBlockId> successors;
  if (terminator.kind() == mir::MirTerminatorKind::Call) {
    successors.add(terminator.callValue().normalTarget);
    return successors;
  }
  if (terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
    successors.add(terminator.indirectCallValue().normalTarget);
    return successors;
  }
  if (terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
    successors.add(terminator.codePointerCallValue().normalTarget);
    return successors;
  }
  if (terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
    successors.add(terminator.taskSpawnValue().normalTarget);
    return successors;
  }
  if (terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
    successors.add(terminator.taskJoinValue().normalTarget);
    return successors;
  }
  if (terminator.kind() == mir::MirTerminatorKind::Goto) {
    successors.add(terminator.gotoValue().target);
    return successors;
  }
  if (terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
    const auto& switchInt = terminator.switchIntValue();
    for (const auto& arm : switchInt.arms) successors.add(arm.target);
    successors.add(switchInt.defaultTarget);
  }
  return successors;
}

/// \brief Block indices reachable from the entry block, following terminator
/// successors without rejecting cycles.
///
/// Unlike a topological order, this admits back edges: the initialization
/// analysis converges on reducible loops through a monotone worklist fixpoint
/// (see deriveFunction), so it needs the reachable set, not a linear order.
/// Indices are returned in ascending block-index order for a deterministic
/// emission pass.
zc::Maybe<zc::Vector<size_t>> reachableBlocks(const mir::MirFunction& function) {
  zc::Vector<bool> seen;
  seen.resize(function.blocks.size());
  for (size_t index = 0; index < function.blocks.size(); ++index) seen[index] = false;
  zc::Vector<size_t> stack;
  stack.add(0);
  seen[0] = true;
  while (stack.size() != 0) {
    const size_t index = stack[stack.size() - 1];
    stack.removeLast();
    const auto& block = function.blocks[index];
    for (const auto successor : terminatorSuccessors(block.terminator)) {
      auto next = blockIndex(function, successor);
      if (next == zc::none) return zc::none;
      const size_t nextIndex = ZC_ASSERT_NONNULL(next);
      if (!seen[nextIndex]) {
        seen[nextIndex] = true;
        stack.add(nextIndex);
      }
    }
  }
  zc::Vector<size_t> order;
  for (size_t index = 0; index < function.blocks.size(); ++index) {
    if (seen[index]) order.add(index);
  }
  return order;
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

/// \brief Runs one block's forward transfer from `states` (its entry state),
/// mutating `states` into the block exit state.
///
/// When `facts` is non-null, initialization facts are appended at every point
/// (entry emission pass); when null, the block is transferred silently (the
/// convergence fixpoint). The two modes share one body so the emitted facts of
/// an acyclic function are identical to a single topological pass.
bool transferBlock(const mir::MirFunction& function, const MovePathFunction& paths,
                   const mir::MirBasicBlock& block, zc::Vector<InitializationPathState>& states,
                   zc::Vector<InitializationFact>* facts) {
  for (size_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
    if (facts != nullptr &&
        !appendFacts(*facts, MirPoint::beforeStatement(block.id, static_cast<uint32_t>(ordinal)),
                     function, paths, states.asPtr())) {
      return false;
    }
    if (!applyStatement(function, paths, block.statements[ordinal], block.id,
                        static_cast<uint32_t>(ordinal), states)) {
      return false;
    }
    if (facts != nullptr &&
        !appendFacts(*facts, MirPoint::afterStatement(block.id, static_cast<uint32_t>(ordinal)),
                     function, paths, states.asPtr())) {
      return false;
    }
  }
  if (facts != nullptr &&
      !appendFacts(*facts, MirPoint::beforeTerminator(block.id), function, paths, states.asPtr())) {
    return false;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
    ZC_IF_SOME(value, block.terminator.returnValue().value) {
      if (!applyOperand(function, paths, value,
                        eventAt(function.owner, MirPoint::beforeTerminator(block.id), 0), states)) {
        if (value.kind() == mir::MirOperandKind::Constant ||
            !validLocalPlace(function, value.place())) {
          return false;
        }
      }
    }
    if (facts != nullptr && !appendFacts(*facts, MirPoint::exit(block.id, MirExitKind::Return),
                                         function, paths, states.asPtr())) {
      return false;
    }
    return true;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::Goto) {
    if (facts != nullptr &&
        !appendFacts(*facts, MirPoint::edge(block.id, 0, block.terminator.gotoValue().target),
                     function, paths, states.asPtr())) {
      return false;
    }
    return true;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::Unreachable) {
    if (facts != nullptr && !appendFacts(*facts, MirPoint::exit(block.id, MirExitKind::Unreachable),
                                         function, paths, states.asPtr())) {
      return false;
    }
    return true;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
    const auto& switchInt = block.terminator.switchIntValue();
    if (!applyOperand(function, paths, switchInt.discriminant,
                      eventAt(function.owner, MirPoint::beforeTerminator(block.id), 0), states)) {
      return false;
    }
    if (facts != nullptr) {
      for (uint32_t ordinal = 0; ordinal < switchInt.arms.size(); ++ordinal) {
        if (!appendFacts(*facts, MirPoint::edge(block.id, ordinal, switchInt.arms[ordinal].target),
                         function, paths, states.asPtr())) {
          return false;
        }
      }
      if (!appendFacts(*facts,
                       MirPoint::edge(block.id, static_cast<uint32_t>(switchInt.arms.size()),
                                      switchInt.defaultTarget),
                       function, paths, states.asPtr())) {
        return false;
      }
    }
    return true;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
    const auto& call = block.terminator.indirectCallValue();
    if (call.unwindTarget != zc::none) { return false; }
    if (!applyOperand(function, paths, call.receiver,
                      eventAt(function.owner, MirPoint::beforeTerminator(block.id), 0), states)) {
      return false;
    }
    for (uint32_t ordinal = 0; ordinal < call.arguments.size(); ++ordinal) {
      if (!applyOperand(function, paths, call.arguments[ordinal],
                        eventAt(function.owner, MirPoint::beforeTerminator(block.id), ordinal + 1),
                        states)) {
        return false;
      }
    }
    if (!initialize(function, paths, call.destination, states, false)) { return false; }
    if (facts != nullptr && !appendFacts(*facts, MirPoint::edge(block.id, 0, call.normalTarget),
                                         function, paths, states.asPtr())) {
      return false;
    }
    return true;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
    const auto& call = block.terminator.codePointerCallValue();
    if (call.unwindTarget != zc::none) { return false; }
    if (!applyOperand(function, paths, call.function,
                      eventAt(function.owner, MirPoint::beforeTerminator(block.id), 0), states)) {
      return false;
    }
    for (uint32_t ordinal = 0; ordinal < call.arguments.size(); ++ordinal) {
      if (!applyOperand(function, paths, call.arguments[ordinal],
                        eventAt(function.owner, MirPoint::beforeTerminator(block.id), ordinal + 1),
                        states)) {
        return false;
      }
    }
    if (!initialize(function, paths, call.destination, states, false)) { return false; }
    if (facts != nullptr && !appendFacts(*facts, MirPoint::edge(block.id, 0, call.normalTarget),
                                         function, paths, states.asPtr())) {
      return false;
    }
    return true;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
    const auto& spawn = block.terminator.taskSpawnValue();
    // The i64 user argument is copied; the task-handle destination becomes
    // initialized on the normal edge.
    if (!applyOperand(function, paths, spawn.argument,
                      eventAt(function.owner, MirPoint::beforeTerminator(block.id), 0), states)) {
      return false;
    }
    if (!initialize(function, paths, spawn.destination, states, false)) return false;
    if (facts != nullptr && !appendFacts(*facts, MirPoint::edge(block.id, 0, spawn.normalTarget),
                                         function, paths, states.asPtr())) {
      return false;
    }
    return true;
  }
  if (block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
    const auto& join = block.terminator.taskJoinValue();
    // The Move operand is the single Linear consumption: applyOperand marks
    // the task-handle path moved, then the scalar destination initializes.
    if (!applyOperand(function, paths, join.handle,
                      eventAt(function.owner, MirPoint::beforeTerminator(block.id), 0), states)) {
      return false;
    }
    if (!initialize(function, paths, join.destination, states, false)) return false;
    if (facts != nullptr && !appendFacts(*facts, MirPoint::edge(block.id, 0, join.normalTarget),
                                         function, paths, states.asPtr())) {
      return false;
    }
    return true;
  }
  if (block.terminator.kind() != mir::MirTerminatorKind::Call) return false;
  const auto& call = block.terminator.callValue();
  if (call.unwindTarget != zc::none) return false;
  for (uint32_t ordinal = 0; ordinal < call.arguments.size(); ++ordinal) {
    if (!applyOperand(function, paths, call.arguments[ordinal],
                      eventAt(function.owner, MirPoint::beforeTerminator(block.id), ordinal),
                      states)) {
      return false;
    }
  }
  if (!initialize(function, paths, call.destination, states, false)) return false;
  if (facts != nullptr && !appendFacts(*facts, MirPoint::edge(block.id, 0, call.normalTarget),
                                       function, paths, states.asPtr())) {
    return false;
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
bool lessEvent(const MirEventKey& left, const MirEventKey& right) {
  if (left.location.point < right.location.point) return true;
  if (right.location.point < left.location.point) return false;
  return left.operandOrdinal < right.operandOrdinal;
}

bool lessProjection(const mir::MirProjection& left, const mir::MirProjection& right) {
  if (left.kind() != right.kind()) {
    return static_cast<uint8_t>(left.kind()) < static_cast<uint8_t>(right.kind());
  }
  switch (left.kind()) {
    case mir::MirProjectionKind::Field:
      // Field identities are context handles without a public ordinal; an
      // admitted cause set never ties two distinct fields at one projection
      // position, so validity is a deterministic structural fallback.
      return left.fieldValue().field.isValid() < right.fieldValue().field.isValid();
    case mir::MirProjectionKind::Index:
      return left.indexValue().index.ordinal() < right.indexValue().index.ordinal();
    case mir::MirProjectionKind::Dereference:
      return false;
    case mir::MirProjectionKind::Downcast:
      return left.downcastValue().variant.isValid() < right.downcastValue().variant.isValid();
    case mir::MirProjectionKind::Subslice:
      if (left.subsliceValue().first != right.subsliceValue().first) {
        return left.subsliceValue().first < right.subsliceValue().first;
      }
      return left.subsliceValue().pastLast < right.subsliceValue().pastLast;
  }
  return false;
}

bool lessPlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  if (left.local() != right.local()) return left.local().ordinal() < right.local().ordinal();
  const auto shared = zc::min(left.projections().size(), right.projections().size());
  for (size_t index = 0; index < shared; ++index) {
    if (lessProjection(left.projections()[index], right.projections()[index])) return true;
    if (lessProjection(right.projections()[index], left.projections()[index])) return false;
  }
  return left.projections().size() < right.projections().size();
}

/// \brief Canonical loss-cause ordering: kind, then event, then path.
///
/// Cause sets are function-local, so every path shares one owner; the owner
/// check defends the invariant and the place structure is the effective key.
/// Two causes equal under this ordering are duplicates.
bool lessLossCause(const InitializationLossCause& left, const InitializationLossCause& right) {
  if (left.kind != right.kind) {
    return static_cast<uint8_t>(left.kind) < static_cast<uint8_t>(right.kind);
  }
  if (lessEvent(left.event, right.event)) return true;
  if (lessEvent(right.event, left.event)) return false;
  if (left.path.owner != right.path.owner) return false;
  return lessPlace(left.path.place, right.path.place);
}

}  // namespace

/// \brief Derives the initialization facts for one MIR function.
///
/// The admitted CFG subset is reducible and may carry loop back edges, so the
/// analysis converges the per-block incoming state through a monotone worklist
/// fixpoint (mirroring the flow region-membership dataflow) instead of a single
/// topological pass: each block's incoming state is the join of its
/// predecessors' exit states, and a successor is re-enqueued whenever its
/// incoming state grows up the finite lattice or its canonical loss-cause set
/// enlarges. Once the incoming states are stable, a single deterministic
/// emission pass over the reachable blocks (ascending index order) replays the
/// forward transfer from each converged incoming state and appends every fact,
/// so an acyclic function emits exactly what a topological pass would.
zc::Maybe<InitializationFunction> deriveFunction(const mir::MirFunction& function,
                                                 const FlowFunction& flow,
                                                 const MovePathFunction& paths) {
  if (function.blocks.size() == 0) return zc::none;
  if (!isAdmittedFlowSubset(function)) { return zc::none; }

  auto seeded = seedEntryStates(function, paths);
  if (seeded == zc::none) { return zc::none; }

  auto order = reachableBlocks(function);
  if (order == zc::none) { return zc::none; }
  const auto& reachable = ZC_ASSERT_NONNULL(order);

  // Converge every block's exit state through a monotone worklist fixpoint,
  // without emitting facts. The entry block starts from the parameter/never-init
  // seeds; every other block's incoming state is the join of its already-computed
  // predecessor exit states (a partial join that skips predecessors not yet
  // reached. The join lattice is monotone and idempotent, so re-enqueueing on
  // growth converges to the same fixpoint regardless of visit order).
  zc::Vector<zc::Maybe<zc::Vector<InitializationPathState>>> blockExitStates;
  for (size_t index = 0; index < function.blocks.size(); ++index) blockExitStates.add(zc::none);

  zc::Vector<size_t> worklist;
  zc::Vector<bool> pending;
  pending.resize(function.blocks.size());
  for (size_t index = 0; index < function.blocks.size(); ++index) pending[index] = false;
  for (size_t position = reachable.size(); position != 0; --position) {
    worklist.add(reachable[position - 1]);
    pending[reachable[position - 1]] = true;
  }
  while (worklist.size() != 0) {
    const size_t current = worklist[worklist.size() - 1];
    worklist.removeLast();
    pending[current] = false;

    zc::Vector<InitializationPathState> incoming;
    if (current == 0) {
      incoming = cloneStates(ZC_ASSERT_NONNULL(seeded).asPtr());
    } else {
      auto joined = joinComputedPredecessors(function, flow, function.blocks[current].id,
                                             blockExitStates.asPtr());
      if (joined == zc::none) continue;  // No predecessor exit computed yet.
      incoming = zc::mv(ZC_ASSERT_NONNULL(joined));
    }
    if (!transferBlock(function, paths, function.blocks[current], incoming, nullptr)) {
      return zc::none;
    }
    bool grew = blockExitStates[current] == zc::none ||
                !statesEqual(ZC_ASSERT_NONNULL(blockExitStates[current]).asPtr(), incoming.asPtr());
    if (!grew) continue;
    blockExitStates[current] = cloneStates(incoming.asPtr());
    for (const auto successor : terminatorSuccessors(function.blocks[current].terminator)) {
      auto successorIndex = blockIndex(function, successor);
      if (successorIndex == zc::none) return zc::none;
      const size_t next = ZC_ASSERT_NONNULL(successorIndex);
      if (!pending[next]) {
        pending[next] = true;
        worklist.add(next);
      }
    }
  }

  // Emit facts from the converged states in a deterministic block-index order.
  // Non-entry blocks recompute their incoming state through the strict
  // predecessor join (every reachable predecessor now has a converged exit
  // state), so an acyclic function emits exactly what a single topological pass
  // over the same joins would.
  zc::Vector<InitializationFact> facts;
  if (!appendFacts(facts, MirPoint::entry(), function, paths, ZC_ASSERT_NONNULL(seeded).asPtr())) {
    return zc::none;
  }
  for (const size_t blockIndexValue : reachable) {
    const auto& block = function.blocks[blockIndexValue];
    zc::Vector<InitializationPathState> states;
    if (blockIndexValue == 0) {
      states = cloneStates(ZC_ASSERT_NONNULL(seeded).asPtr());
    } else {
      auto joined = joinPredecessorStates(function, flow, block.id, blockExitStates.asPtr());
      if (joined == zc::none) { return zc::none; }
      states = zc::mv(ZC_ASSERT_NONNULL(joined));
    }
    if (!transferBlock(function, paths, block, states, &facts)) { return zc::none; }
  }
  return InitializationFunction{function.owner, zc::mv(facts)};
}

}  // namespace detail

zc::Vector<InitializationLossCause> InitializationLattice::mergeLossCauses(
    zc::ArrayPtr<const InitializationLossCause> left,
    zc::ArrayPtr<const InitializationLossCause> right) {
  zc::Vector<InitializationLossCause> merged;
  merged.reserve(left.size() + right.size());
  for (const auto& cause : left) {
    merged.add(InitializationLossCause{cause.kind, detail::cloneEvent(cause.event),
                                       MovePathKey{cause.path.owner, cause.path.place.clone()}});
  }
  for (const auto& cause : right) {
    bool duplicate = false;
    for (const auto& existing : merged) {
      if (existing.kind == cause.kind && existing.event == cause.event &&
          existing.path.owner == cause.path.owner &&
          detail::samePlace(existing.path.place, cause.path.place)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      merged.add(InitializationLossCause{cause.kind, detail::cloneEvent(cause.event),
                                         MovePathKey{cause.path.owner, cause.path.place.clone()}});
    }
  }
  // Canonicalize the union: loss causes arrive in arbitrary predecessor order,
  // so the published vector is sorted by (kind, event, path) independent of
  // input order. The dedup above collapsed equal causes to one entry, so the
  // sort is stable for the remaining distinct causes.
  basic::stableSort(merged.asPtr(), [&](const auto& left, const auto& right) {
    return detail::lessLossCause(left, right);
  });
  return merged;
}

}  // namespace zomlang::compiler::ownership::facts
