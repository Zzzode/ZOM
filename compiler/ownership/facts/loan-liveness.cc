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

#include "compiler/ownership/facts/loan-liveness.h"

#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/loan-access.h"
#include "zc/core/map.h"

namespace zomlang::compiler::ownership::facts {
namespace {

using reference_detail::ReferenceUse;
using reference_detail::UseKind;

// Components distinguish references carried inside aggregates and pointees
// from the references used to access those values.
enum class ComponentKind { Position, Field, AnyIndex, Subslice, Dereference, AnySuffix };

struct Component final {
  ComponentKind kind;
  uint32_t position = 0;
  uint32_t pastLast = 0;
  identity::DefId field;
  bool operator==(const Component&) const noexcept = default;
};

Component position(uint32_t index) { return Component{ComponentKind::Position, index, 0, {}}; }

struct Carrier final {
  mir::MirLocalId local;
  zc::Vector<Component> path;

  bool operator==(const Carrier& other) const {
    if (local != other.local || path.size() != other.path.size()) return false;
    for (size_t i = 0; i < path.size(); ++i) {
      if (path[i] != other.path[i]) return false;
    }
    return true;
  }
};

struct Access final {
  Carrier carrier;
  bool indirect = false;
};

Access accessOf(const mir::MirPlace& place, zc::Maybe<uint32_t> field = zc::none) {
  Access access{{place.local(), {}}};
  for (const auto& projection : place.projections()) {
    switch (projection.kind()) {
      case mir::MirProjectionKind::Dereference:
        access.indirect = true;
        access.carrier.path.add(Component{ComponentKind::Dereference, 0, 0, {}});
        break;
      case mir::MirProjectionKind::Field:
        access.carrier.path.add(
            Component{ComponentKind::Field, 0, 0, projection.fieldValue().field});
        break;
      case mir::MirProjectionKind::PositionalField:
        access.carrier.path.add(position(projection.positionalFieldValue().index));
        break;
      case mir::MirProjectionKind::Index:
        access.carrier.path.add(Component{ComponentKind::AnyIndex, 0, 0, {}});
        break;
      case mir::MirProjectionKind::Subslice: {
        const auto& range = projection.subsliceValue();
        access.carrier.path.add(
            Component{ComponentKind::Subslice, range.first, range.pastLast, {}});
        break;
      }
      case mir::MirProjectionKind::Downcast:
        break;
    }
  }
  ZC_IF_SOME(index, field) { access.carrier.path.add(position(index)); }
  return access;
}

bool componentsOverlap(const Component& left, const Component& right) {
  if (left == right) return true;
  if (left.kind == ComponentKind::Field || right.kind == ComponentKind::Field ||
      left.kind == ComponentKind::Dereference || right.kind == ComponentKind::Dereference) {
    return false;
  }
  if (left.kind == ComponentKind::AnyIndex || right.kind == ComponentKind::AnyIndex) return true;
  if (left.kind == ComponentKind::Subslice && right.kind == ComponentKind::Subslice) {
    return left.position < right.pastLast && right.position < left.pastLast;
  }
  const auto& slice = left.kind == ComponentKind::Subslice ? left : right;
  const auto& element = left.kind == ComponentKind::Subslice ? right : left;
  return slice.kind == ComponentKind::Subslice && slice.position <= element.position &&
         element.position < slice.pastLast;
}

bool overlaps(const Carrier& left, const Carrier& right) {
  if (left.local != right.local) return false;
  const auto shared = zc::min(left.path.size(), right.path.size());
  for (size_t i = 0; i < shared; ++i) {
    if (left.path[i].kind == ComponentKind::AnySuffix ||
        right.path[i].kind == ComponentKind::AnySuffix) {
      return true;
    }
    if (!componentsOverlap(left.path[i], right.path[i])) return false;
  }
  return true;
}

bool overwrites(const Access& write, const Carrier& current) {
  const auto& destination = write.carrier;
  if (write.indirect || destination.path.size() > current.path.size() ||
      !overlaps(destination, current)) {
    return false;
  }
  for (size_t i = 0; i < destination.path.size(); ++i) {
    const auto& component = destination.path[i];
    const auto& selected = current.path[i];
    if (component.kind == ComponentKind::AnyIndex || selected.kind == ComponentKind::AnyIndex ||
        selected.kind == ComponentKind::AnySuffix) {
      return false;
    }
    if (selected.kind == ComponentKind::Subslice && component != selected) return false;
  }
  return true;
}

struct Use final {
  Access source;
  bool move;
  bool projectedWrite;
};

enum class TransferKind { Value, Reborrow, Hold };

// An operand in flight survives an operand move and the write of its
// result slot. It becomes a carrier at the destination commit.
struct Transfer final {
  Access source;
  Carrier destination;
  size_t completedAt;
  TransferKind kind;
  zc::Maybe<size_t> neededAt;
};

struct Step final {
  zc::Vector<size_t> successors;
  zc::Vector<Use> uses;
  zc::Vector<Transfer> transfers;
  zc::Maybe<Access> write;
};

zc::Maybe<Carrier> transferredCarrier(const Transfer& transfer, const Carrier& current) {
  if (!overlaps(transfer.source.carrier, current)) return zc::none;
  Carrier result{transfer.destination.local, {}};
  result.path.addAll(transfer.destination.path.asPtr());
  if (transfer.kind == TransferKind::Hold) return result;

  const auto selection = transfer.source.carrier.path.asPtr();
  const auto prefix = selection.size();
  const bool summarized =
      current.path.size() != 0 && current.path.back().kind == ComponentKind::AnySuffix;
  if (prefix > current.path.size() && !summarized) {
    if (transfer.kind == TransferKind::Reborrow &&
        selection[current.path.size()].kind == ComponentKind::Dereference) {
      return result;
    }
    return zc::none;
  }
  if (transfer.kind == TransferKind::Reborrow) {
    result.path.add(Component{ComponentKind::Dereference, 0, 0, {}});
  }
  if (summarized && prefix >= current.path.size()) {
    result.path.add(current.path.back());
    return result;
  }
  if (prefix != 0 && selection[prefix - 1].kind == ComponentKind::Subslice) {
    Component element = current.path[prefix - 1];
    if (element.kind == ComponentKind::Position) {
      element.position -= selection[prefix - 1].position;
    }
    result.path.add(element);
  }
  result.path.addAll(current.path.asPtr().slice(prefix));
  return result;
}

struct State final {
  size_t point;
  size_t carrier;
  zc::Maybe<size_t> completedAt;
  zc::Maybe<size_t> neededAt;
  bool active;
  bool hold;
  bool operator==(const State&) const noexcept = default;
  uint32_t hashCode() const noexcept {
    return zc::hashCode(point, carrier, completedAt.orDefault(0), neededAt.orDefault(0), active,
                        hold);
  }
};

struct ReachedState final {
  State state;
  zc::Vector<size_t> predecessors;
};

}  // namespace

struct LoanLiveness::Impl final {
  zc::HashMap<Point, size_t> index;
  zc::Array<Step> steps;
  size_t pathLimit = 1;

  explicit Impl(const FlowFunction& flow) : steps(zc::heapArray<Step>(flow.points.size())) {
    index.reserve(flow.points.size());
    for (size_t point = 0; point < flow.points.size(); ++point) {
      index.insert(flow.points[point], point);
    }
    for (const auto& edge : flow.edges) {
      steps[pointIndex(edge.from)].successors.add(pointIndex(edge.to));
    }
  }

  size_t pointIndex(const Point& point) const { return ZC_ASSERT_NONNULL(index.find(point)); }

  void write(const MirEventKey& event, Access destination) {
    steps[pointIndex(Point::beforeEvent(event))].write = zc::mv(destination);
  }

  void transfer(const MirEventKey& event, Access source, Carrier destination,
                const MirEventKey& commit, TransferKind kind, bool keepsThroughCommit = false) {
    const auto from = pointIndex(Point::beforeEvent(event));
    const auto to = pointIndex(Point::afterEvent(commit));
    // A path that grows beyond the composition of all syntactic transfers
    // has revisited a transfer in a recursive carrier chain.
    pathLimit += source.carrier.path.size() + destination.path.size();
    if (kind == TransferKind::Reborrow) ++pathLimit;
    zc::Maybe<size_t> neededAt;
    if (keepsThroughCommit) neededAt = pointIndex(Point::beforeEvent(commit));
    steps[from].transfers.add(Transfer{zc::mv(source), zc::mv(destination), to, kind, neededAt});
  }

  void collectAssignment(const MirLocation& location, const mir::MirAssignmentStatement& assignment,
                         const mir::MirPlace& target, bool strong) {
    const auto& rvalue = assignment.value;
    const MirEventKey commit{location, aggregate_detail::assignmentCommitOrdinal(rvalue)};
    auto destination = accessOf(target);
    const auto propagate = [&](const mir::MirPlace& source, uint32_t ordinal,
                               zc::Maybe<uint32_t> selected, zc::Maybe<Component> component,
                               bool capture) {
      if (destination.indirect) return;
      auto output = accessOf(target).carrier;
      ZC_IF_SOME(element, component) { output.path.add(element); }
      transfer(MirEventKey{location, ordinal}, accessOf(source, selected), zc::mv(output), commit,
               TransferKind::Value, capture);
    };
    const auto operand = [&](const mir::MirOperand& source, uint32_t ordinal,
                             zc::Maybe<uint32_t> selected = zc::none,
                             zc::Maybe<Component> component = zc::none, bool capture = false) {
      if (source.kind() != mir::MirOperandKind::Constant) {
        propagate(source.place(), ordinal, selected, component, capture);
      }
    };
    if (rvalue.kind() == mir::MirRvalueKind::Use) {
      operand(rvalue.useValue().operand, 0);
    } else if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
      const auto& field = rvalue.extractFieldValue();
      operand(field.source, 0, field.fieldIndex);
    } else if (rvalue.kind() == mir::MirRvalueKind::Erase) {
      operand(rvalue.eraseValue().source, 0);
    } else if (rvalue.kind() == mir::MirRvalueKind::ErrorUnion) {
      operand(rvalue.errorUnionValue().payload, 0, zc::none, position(1));
    } else if (rvalue.kind() == mir::MirRvalueKind::TakeClosureEnvironment) {
      propagate(rvalue.takeClosureEnvironmentValue().source, 0, zc::none, zc::none, false);
    } else if (rvalue.kind() == mir::MirRvalueKind::NominalAggregate &&
               !aggregate_detail::isRuntimeEnumAggregate(rvalue.nominalAggregateValue())) {
      uint32_t ordinal = 0;
      for (const auto& field : rvalue.nominalAggregateValue().elements) {
        operand(field.operand, ordinal++, zc::none,
                Component{ComponentKind::Field, 0, 0, field.field});
      }
    } else if (aggregate_detail::aggregateOperandCount(rvalue) != zc::none) {
      aggregate_detail::visitAggregateOperands(
          rvalue, [&](const mir::MirOperand& item, uint32_t n) {
            operand(item, n, zc::none, position(n),
                    rvalue.kind() == mir::MirRvalueKind::ClosureEnvironment);
            return true;
          });
    }
    if (strong) write(commit, zc::mv(destination));
  }

  void collectStatement(const MirLocation& location, const mir::MirStatement& statement,
                        const reference_detail::LoanAccesses& accesses) {
    switch (statement.kind()) {
      case mir::MirStatementKind::Assign: {
        const auto& assignment = statement.assignmentValue();
        const auto& dest = assignment.destination;
        if (reference_detail::dereferenceIndex(dest) == zc::none) {
          collectAssignment(location, assignment, dest, true);
          break;
        }
        // A local reference can receive a loan through a pointer. Propagate
        // into every reaching slot and kill old values only for a unique slot.
        const auto& point = location.point.beforeStatementValue();
        const auto targets = accesses.resolve(dest, {point.block, point.ordinal, dest.local()});
        for (const auto& target : targets) {
          collectAssignment(location, assignment, target.place, targets.size() == 1);
        }
        break;
      }
      case mir::MirStatementKind::BorrowCreation: {
        const auto& borrow = statement.borrowCreationValue();
        const MirEventKey commit{location, 2};
        auto destination = accessOf(borrow.destination);
        if (!destination.indirect) {
          auto output = accessOf(borrow.destination).carrier;
          transfer(MirEventKey{location, 0}, accessOf(borrow.source), zc::mv(output), commit,
                   TransferKind::Reborrow, true);
        }
        write(commit, zc::mv(destination));
        break;
      }
      case mir::MirStatementKind::StorageLive:
      case mir::MirStatementKind::StorageDead:
        write({location, 0}, Access{{statement.storageLocal(), {}}});
        break;
      case mir::MirStatementKind::Deinitialize:
        write({location, 0}, accessOf(statement.deinitializeValue().destination));
        break;
      case mir::MirStatementKind::SetDiscriminant:
      case mir::MirStatementKind::UnsafeScopeBoundary:
        break;
    }
  }

  void collectCall(const MirLocation& location, mir::MirBlockId block, mir::MirBlockId normalTarget,
                   const mir::MirPlace& place,
                   zc::Maybe<reference_detail::BorrowedArgument> borrowed = zc::none) {
    const MirEventKey commit{MirLocation{location.owner, MirPoint::edge(block, 0, normalTarget)},
                             0};
    auto destination = accessOf(place);
    ZC_IF_SOME(argument, borrowed) {
      if (!destination.indirect && argument.operand.kind() != mir::MirOperandKind::Constant) {
        transfer({location, argument.ordinal}, accessOf(argument.operand.place()),
                 accessOf(place).carrier, commit, TransferKind::Value);
      }
    }
    write(commit, zc::mv(destination));
  }

  void collect(const mir::MirFunction& body, const FunctionEventOverlay& overlay,
               const checker::CheckerIdentityAuthority& identities,
               const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
    const reference_detail::LoanAccesses accesses(body, identities, evidence);
    for (const auto& block : body.blocks) {
      for (uint32_t i = 0; i < block.statements.size(); ++i) {
        collectStatement({body.owner, MirPoint::beforeStatement(block.id, i)}, block.statements[i],
                         accesses);
      }
      const MirLocation location{body.owner, MirPoint::beforeTerminator(block.id)};
      const auto& terminator = block.terminator;
      switch (terminator.kind()) {
        case mir::MirTerminatorKind::Call: {
          const auto& call = terminator.callValue();
          collectCall(location, block.id, call.normalTarget, call.destination,
                      reference_detail::borrowedArgument(call, identities, evidence));
          break;
        }
        case mir::MirTerminatorKind::IndirectCall: {
          const auto& call = terminator.indirectCallValue();
          collectCall(location, block.id, call.normalTarget, call.destination,
                      reference_detail::borrowedArgument(call, evidence));
          break;
        }
        case mir::MirTerminatorKind::CodePointerCall: {
          const auto& call = terminator.codePointerCallValue();
          collectCall(location, block.id, call.normalTarget, call.destination);
          break;
        }
        case mir::MirTerminatorKind::TaskSpawn: {
          const auto& task = terminator.taskSpawnValue();
          collectCall(location, block.id, task.normalTarget, task.destination);
          break;
        }
        case mir::MirTerminatorKind::TaskJoin: {
          const auto& task = terminator.taskJoinValue();
          collectCall(location, block.id, task.normalTarget, task.destination);
          break;
        }
        case mir::MirTerminatorKind::Return:
        case mir::MirTerminatorKind::SwitchInt:
        case mir::MirTerminatorKind::Goto:
        case mir::MirTerminatorKind::Unreachable:
          break;
      }
    }
    reference_detail::visitReferenceUses(body, [&](ReferenceUse use, const MirEventKey& event,
                                                   const mir::MirPlace& place, UseKind kind) {
      auto source = accessOf(place, use.field);
      bool projectedWrite = false;
      const auto& point = event.location.point;
      if (kind == UseKind::Lineage && point.kind() == MirPointKind::BeforeStatement) {
        const auto& statement = point.beforeStatementValue();
        projectedWrite =
            body.blocks[statement.block.ordinal() - 1].statements[statement.ordinal].kind() ==
            mir::MirStatementKind::Assign;
      }
      steps[pointIndex(Point::beforeEvent(event))].uses.add(
          Use{zc::mv(source), kind == UseKind::Move, projectedWrite});
    });
    for (const auto& deferred : overlay.deferredActivations) {
      const auto& event = deferred.receiverSource;
      const auto block = event.location.point.beforeTerminatorValue().block;
      const auto& receiver =
          body.blocks[block.ordinal() - 1].terminator.callValue().arguments[event.operandOrdinal];
      if (receiver.kind() != mir::MirOperandKind::Constant) {
        transfer(event, accessOf(receiver.place()), Carrier{receiver.place().local(), {}},
                 deferred.activation, TransferKind::Hold, true);
      }
    }
  }

  zc::Array<bool> solve(const LoanFact& loan) const {
    const auto issue = pointIndex(Point::afterEvent(loan.issue));
    const auto commit = pointIndex(Point::afterEvent(loan.commit));
    const auto activation = pointIndex(loan.activeFrom);
    auto live = zc::heapArray<bool>(steps.size());
    for (auto& value : live) { value = false; }
    live[activation] = true;

    zc::Vector<Carrier> carriers;
    zc::HashMap<State, size_t> stateIndex;
    zc::Vector<ReachedState> reached;
    zc::Vector<size_t> needed;
    const auto intern = [&](Carrier value) {
      if (value.path.size() > pathLimit) {
        value.path.truncate(pathLimit);
        value.path.add(Component{ComponentKind::AnySuffix, 0, 0, {}});
      }
      for (size_t i = 0; i < carriers.size(); ++i) {
        if (carriers[i] == value) return i;
      }
      const auto id = carriers.size();
      carriers.add(zc::mv(value));
      return id;
    };
    const auto enqueue = [&](State next, zc::Maybe<size_t> previous) {
      if (next.completedAt == next.point) {
        if (next.hold) return;
        next.completedAt = zc::none;
        next.neededAt = zc::none;
      }
      next.active |= next.point == activation;
      const auto id = stateIndex.findOrCreate(next, [&] {
        const auto id = reached.size();
        reached.add(ReachedState{next, {}});
        return zc::HashMap<State, size_t>::Entry{next, id};
      });
      ZC_IF_SOME(parent, previous) { reached[id].predecessors.add(parent); }
    };

    auto origin = accessOf(loan.destination.place);
    if (origin.indirect) return live;
    const auto initial = intern(zc::mv(origin.carrier));
    enqueue(State{issue, initial, commit, zc::none, false, false}, zc::none);
    // Keep carriers distinct at joins. A use must not make a predecessor
    // live if that predecessor carries the loan in a different slot.
    for (size_t id = 0; id < reached.size(); ++id) {
      const auto state = reached[id].state;
      const auto& step = steps[state.point];
      bool killed = false;
      if (state.neededAt == state.point) needed.add(id);
      if (state.completedAt == zc::none) {
        for (const auto& use : step.uses) {
          const auto& carrier = carriers[state.carrier];
          if (!overlaps(use.source.carrier, carrier) ||
              (use.projectedWrite && !use.source.indirect)) {
            continue;
          }
          needed.add(id);
          killed |= use.move && overwrites(use.source, carrier);
        }
        ZC_IF_SOME(destination, step.write) {
          killed |= overwrites(destination, carriers[state.carrier]);
        }
        for (const auto& transfer : step.transfers) {
          auto output = transferredCarrier(transfer, carriers[state.carrier]);
          ZC_IF_SOME(carrier, output) {
            const auto destination = intern(zc::mv(carrier));
            for (const auto next : step.successors) {
              enqueue(State{next, destination, transfer.completedAt, transfer.neededAt,
                            state.active, transfer.kind == TransferKind::Hold},
                      id);
            }
          }
        }
      }
      if (!killed) {
        for (const auto next : step.successors) {
          enqueue(State{next, state.carrier, state.completedAt, state.neededAt, state.active,
                        state.hold},
                  id);
        }
      }
    }

    auto visited = zc::heapArray<bool>(reached.size());
    for (auto& value : visited) { value = false; }
    while (!needed.empty()) {
      const auto id = needed.back();
      needed.removeLast();
      if (visited[id]) continue;
      visited[id] = true;
      const auto& node = reached[id];
      if (node.state.active) live[node.state.point] = true;
      needed.addAll(node.predecessors.asPtr());
    }
    return live;
  }
};

LoanLiveness::LoanLiveness(const FlowFunction& flow, const mir::MirFunction& body,
                           const FunctionEventOverlay& overlay,
                           const checker::CheckerIdentityAuthority& identities,
                           const interface::borrow_evidence::VerifiedBorrowEvidence& evidence)
    : impl(zc::heap<Impl>(flow)) {
  impl->collect(body, overlay, identities, evidence);
}

LoanLiveness::~LoanLiveness() noexcept(false) = default;

zc::Array<bool> LoanLiveness::livePoints(const LoanFact& loan) const { return impl->solve(loan); }

bool LoanLiveness::liveAt(zc::ArrayPtr<const bool> live, const Point& point) const {
  ZC_IF_SOME(index, impl->index.find(point)) { return live[index]; }
  return false;
}

}  // namespace zomlang::compiler::ownership::facts
