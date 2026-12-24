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

#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/init-internal.h"
#include "compiler/ownership/facts/linear-analysis.h"
#include "zc/core/map.h"

namespace zomlang::compiler::ownership::facts {
namespace {

using detail::cloneKey;
using detail::isPathWithin;
using ownership::detail::equalMovePath;
using ownership::detail::equalPlace;
using ownership::detail::lessEvent;
using ownership::detail::lessMovePath;

bool sameKey(const LinearObligationKey& left, const LinearObligationKey& right) {
  return left.introduction == right.introduction && equalMovePath(left.place, right.place);
}

bool lessKey(const LinearObligationKey& left, const LinearObligationKey& right) {
  if (left.introduction != right.introduction)
    return lessEvent(left.introduction, right.introduction);
  return lessMovePath(left.place, right.place);
}

bool sameCarrier(const LinearCarrierKey& left, const LinearCarrierKey& right) {
  return sameKey(left.obligation, right.obligation) && left.creation == right.creation &&
         equalMovePath(left.place, right.place);
}

bool lessCarrier(const LinearCarrierKey& left, const LinearCarrierKey& right) {
  if (!sameKey(left.obligation, right.obligation))
    return lessKey(left.obligation, right.obligation);
  if (left.creation != right.creation) return lessEvent(left.creation, right.creation);
  return lessMovePath(left.place, right.place);
}

bool sameTransfer(const auto& left, const auto& right) {
  return left.event == right.event && equalMovePath(left.from, right.from) &&
         equalMovePath(left.to, right.to);
}

bool lessTransfer(const auto& left, const auto& right) {
  if (left.event != right.event) return lessEvent(left.event, right.event);
  if (!equalMovePath(left.from, right.from)) return lessMovePath(left.from, right.from);
  return lessMovePath(left.to, right.to);
}

bool sameConsumption(const LinearConsumption& left, const LinearConsumption& right) {
  return left.event == right.event && left.kind == right.kind &&
         equalMovePath(left.place, right.place);
}

bool lessConsumption(const LinearConsumption& left, const LinearConsumption& right) {
  if (left.event != right.event) return lessEvent(left.event, right.event);
  if (!equalMovePath(left.place, right.place)) return lessMovePath(left.place, right.place);
  return left.kind < right.kind;
}

// A destination component is either a fresh generation (including a copy) or
// the image of one source component. Strip the aggregate element selector
// before rebasing the rest of the projection path onto the operand.
zc::Maybe<LinearTransfer> movement(const mir::MirFunction& function, const LogicalDropPlan& plan,
                                   const mir::MirPlace& component) {
  const auto& point = plan.initialization.location.point;
  if (point.kind() != MirPointKind::BeforeStatement) return zc::none;
  const auto& location = point.beforeStatementValue();
  const auto& statement =
      function.blocks[location.block.ordinal() - 1].statements[location.ordinal];
  const auto& value = statement.assignmentValue().value;
  const auto path = component.projections();
  size_t suffix = plan.root.projections().size();
  uint32_t sourceOrdinal = 0;
  if (aggregate_detail::aggregateOperandCount(value) != zc::none) {
    if (path.size() == suffix) return zc::none;
    const auto& selector = path[suffix++];
    if (selector.kind() == mir::MirProjectionKind::Field &&
        value.kind() == mir::MirRvalueKind::NominalAggregate) {
      const auto& fields = value.nominalAggregateValue().elements;
      while (sourceOrdinal < fields.size() &&
             fields[sourceOrdinal].field != selector.fieldValue().field)
        ++sourceOrdinal;
    } else if (selector.kind() == mir::MirProjectionKind::PositionalField) {
      sourceOrdinal = selector.positionalFieldValue().index;
    } else {
      return zc::none;
    }
  }
  zc::Maybe<LinearTransfer> result;
  aggregate_detail::visitRvalueOperands(
      value, [&](const mir::MirOperand& operand, uint32_t ordinal) {
        if (ordinal != sourceOrdinal) return true;
        bool moved = operand.kind() == mir::MirOperandKind::Move;
        if (!moved && value.kind() == mir::MirRvalueKind::Erase &&
            operand.kind() == mir::MirOperandKind::Copy) {
          const auto local = operand.place().local();
          moved = local.isValid() && local.ordinal() <= function.locals.size() &&
                  function.locals[local.ordinal() - 1].kind == mir::MirLocalKind::Temporary;
        }
        if (!moved) return true;
        const auto& source = operand.place();
        zc::Vector<mir::MirProjection> projections;
        for (const auto& projection : source.projections()) projections.add(projection.clone());
        auto type = source.resultType();
        for (size_t i = suffix; i < path.size(); ++i) {
          projections.add(path[i].clone());
          type = path[i].resultType();
        }
        const auto event = type == component.resultType()
                               ? MirEventKey{plan.initialization.location, ordinal}
                               : plan.initialization;
        result = LinearTransfer{{function.owner, mir::MirPlace(source.local(), source.rootType(),
                                                               zc::mv(projections), type)},
                                {function.owner, component.clone()},
                                event};
        return true;
      });
  return result;
}

void tarjanLinearScc(uint32_t node, const zc::Vector<zc::Vector<uint32_t>>& adjacency,
                     zc::Vector<uint32_t>& indices, zc::Vector<uint32_t>& lowlinks,
                     zc::Vector<bool>& onStack, zc::Vector<uint32_t>& stack, uint32_t& nextIndex,
                     zc::Vector<zc::Vector<uint32_t>>& sccs) {
  indices[node] = nextIndex;
  lowlinks[node] = nextIndex;
  ++nextIndex;
  stack.add(node);
  onStack[node] = true;
  for (uint32_t successor : adjacency[node]) {
    if (indices[successor] == UINT32_MAX) {
      tarjanLinearScc(successor, adjacency, indices, lowlinks, onStack, stack, nextIndex, sccs);
      if (lowlinks[successor] < lowlinks[node]) lowlinks[node] = lowlinks[successor];
    } else if (onStack[successor]) {
      if (indices[successor] < lowlinks[node]) lowlinks[node] = indices[successor];
    }
  }
  if (lowlinks[node] == indices[node]) {
    zc::Vector<uint32_t> scc;
    while (true) {
      uint32_t top = stack[stack.size() - 1];
      stack.resize(stack.size() - 1);
      onStack[top] = false;
      scc.add(top);
      if (top == node) break;
    }
    sccs.add(zc::mv(scc));
  }
}

void canonicalize(ResourceFunction& output) {
  auto& carriers = output.linearCarriers;
  basic::stableSort(carriers.asPtr(),
                    [](const auto& a, const auto& b) { return lessCarrier(a.key, b.key); });
  for (auto& obligation : output.linearObligations) {
    basic::stableSort(obligation.transfers.asPtr(),
                      [](const auto& a, const auto& b) { return lessTransfer(a, b); });
    basic::stableSort(obligation.consumptions.asPtr(), lessConsumption);
  }

  zc::Vector<zc::Vector<uint32_t>> adjacency;
  zc::Vector<uint32_t> indices;
  zc::Vector<uint32_t> lowlinks;
  zc::Vector<bool> onStack;
  for (auto& carrier : carriers) {
    basic::stableSort(carrier.incoming.asPtr(), [](const auto& a, const auto& b) {
      if (!sameCarrier(a.predecessor, b.predecessor))
        return lessCarrier(a.predecessor, b.predecessor);
      return lessTransfer(a.transfer, b.transfer);
    });
    adjacency.add(zc::Vector<uint32_t>{});
    indices.add(UINT32_MAX);
    lowlinks.add(0);
    onStack.add(false);
  }
  for (uint32_t i = 0; i < carriers.size(); ++i) {
    for (const auto& transition : carriers[i].incoming) {
      for (uint32_t pred = 0; pred < carriers.size(); ++pred) {
        if (sameCarrier(carriers[pred].key, transition.predecessor)) {
          adjacency[pred].add(i);
          break;
        }
      }
    }
  }
  zc::Vector<uint32_t> stack;
  uint32_t next = 0;
  zc::Vector<zc::Vector<uint32_t>> components;
  for (uint32_t i = 0; i < carriers.size(); ++i) {
    if (indices[i] == UINT32_MAX) {
      tarjanLinearScc(i, adjacency, indices, lowlinks, onStack, stack, next, components);
    }
  }
  for (auto& component : components) {
    basic::stableSort(component.asPtr(), [](auto a, auto b) { return a < b; });
    LinearCarrierScc group{};
    for (auto index : component) group.carriers.add(carriers[index].key.clone());
    output.linearSccs.add(zc::mv(group));
  }
}

// Indices refer to the append-only inventories until the fixed point closes.
// Consumed retains the first event and its carrier in the same alternative.
enum class Phase { Absent, Pending, Consumed };
struct State final {
  Phase phase = Phase::Absent;
  uint32_t carrier = 0;
  uint32_t first = 0;
  bool operator==(const State&) const = default;
};
using Slots = zc::Vector<State>;
struct Alternative final {
  Slots slots;
  // A call result exists only on alternatives where the operands succeeded.
  bool rejectedCall = false;
};

struct Node final {
  zc::Vector<size_t> successors;
  zc::Vector<Alternative> reached;
};
struct Work final {
  size_t point;
  size_t alternative;
};

struct Violation final {
  uint32_t obligation;
  MirEventKey primary;
  bool twice;
  zc::Vector<MirEventKey> causes;
};

class Solver final {
public:
  Solver(ResourceFunction& result, const mir::MirFunction& body,
         zc::ArrayPtr<const SourceFailure> prior)
      : output(result),
        function(body),
        prior(prior),
        obligations(result.linearObligations),
        carriers(result.linearCarriers) {}

  bool collect(const FunctionEventOverlay& overlay) {
    for (const auto& plan : overlay.logicalDropPlans) {
      for (const auto& component : plan.components) {
        auto requirement = detail::requirement(component, overlay);
        if (requirement == zc::none) return false;
        const auto kind = ZC_ASSERT_NONNULL(requirement);
        if (kind == DropRequirement::Logical) continue;
        ZC_IF_SOME(move, movement(function, plan, component.place)) {
          if (move.from.place.resultType() != move.to.place.resultType()) {
            bool matched = false;
            for (const auto& cast : overlay.castResourcePlans) {
              if (cast.successPlan != move.event) continue;
              if (matched || cast.routes.size() != 1 ||
                  !equalPlace(cast.routes[0].carrier, move.from.place) ||
                  !equalPlace(cast.routes[0].result, move.to.place))
                return false;
              matched = true;
            }
            if (!matched) return false;
          }
          if (component.dropAction != zc::none) {
            const auto& action = ZC_ASSERT_NONNULL(component.dropAction);
            for (const uint32_t factIndex : obligationFacts) {
              const MovePathKey* current = &output.facts[factIndex].subject.origin;
              for (const auto& previous : moves) {
                if (equalMovePath(*current, previous.from)) current = &previous.to;
              }
              if (!equalMovePath(*current, move.from)) continue;
              output.facts[factIndex].dropAction = action;
              for (auto& dropPlan : output.dropPlans) {
                for (auto& step : dropPlan.components) {
                  if (step.factOrdinal == factIndex) step.action = action;
                }
              }
            }
          }
          moves.add(zc::mv(move));
          continue;
        }
        // A maximal Linear aggregate subsumes its fields in the drop plan.
        // Already pending inputs travel with that owner on subsequent moves.
        if (equalPlace(plan.root, component.place) &&
            plan.initialization.location.point.kind() == MirPointKind::BeforeStatement) {
          const auto& at = plan.initialization.location.point.beforeStatementValue();
          const auto& value = function.blocks[at.block.ordinal() - 1]
                                  .statements[at.ordinal]
                                  .assignmentValue()
                                  .value;
          if (aggregate_detail::aggregateOperandCount(value) != zc::none) {
            aggregate_detail::visitAggregateOperands(
                value, [&](const auto& operand, uint32_t ordinal) {
                  if (operand.kind() == mir::MirOperandKind::Move) {
                    moves.add(LinearTransfer{{function.owner, operand.place().clone()},
                                             {function.owner, component.place.clone()},
                                             {plan.initialization.location, ordinal}});
                  }
                  return true;
                });
          }
        }
        const auto index = static_cast<uint32_t>(output.facts.size());
        DropResourceSubject subject{
            plan.initialization, {function.owner, component.place.clone()}, component.valueType};
        obligations.add(LinearObligationFact{
            {plan.initialization, cloneKey(subject.origin)}, component.valueType, {}, {}});
        obligationFacts.add(index);
        output.facts.add(ResourceFact{subject.clone(), kind, component.dropAction,
                                      component.declarationOrdinal});
        zc::Vector<DropPlanComponent> steps;
        steps.add(DropPlanComponent{index, component.dropAction});
        output.dropPlans.add(DropPlan{zc::mv(subject), DropPlanMode::Closed, zc::mv(steps)});
      }
    }
    basic::stableSort(obligations.asPtr(),
                      [](const auto& a, const auto& b) { return lessKey(a.key, b.key); });
    for (const auto& obligation : obligations) {
      carriers.add(LinearCarrierFact{
          {obligation.key.clone(), obligation.key.introduction, cloneKey(obligation.key.place)},
          {}});
    }
    return true;
  }

  bool solve(const VerifiedFlow& flow) {
    if (obligations.empty() && moves.empty()) return true;
    for (const auto& graph : flow.functions()) {
      if (graph.owner != function.owner) continue;
      zc::HashMap<Point, size_t> indices;
      for (const auto& point : graph.points) {
        indices.insert(point, nodes.size());
        nodes.add(Node{});
      }
      for (const auto& edge : graph.edges) {
        const auto from = indices.find(edge.from);
        const auto to = indices.find(edge.to);
        if (from == zc::none || to == zc::none) return false;
        nodes[ZC_ASSERT_NONNULL(from)].successors.add(ZC_ASSERT_NONNULL(to));
      }
      const auto entry = indices.find(Point::cfg(MirPoint::entry()));
      if (entry == zc::none) return false;
      Alternative seed;
      for (size_t i = 0; i < obligations.size(); ++i) seed.slots.add(State{});
      join(ZC_ASSERT_NONNULL(entry), seed);
      // Each (point, complete alternative) is explored once. Adding another
      // incoming edge to an existing carrier does not change its identity.
      for (size_t i = 0; i < work.size(); ++i) {
        const auto item = work[i];
        const auto& node = nodes[item.point];
        Alternative state;
        state.slots.addAll(node.reached[item.alternative].slots.asPtr());
        state.rejectedCall = node.reached[item.alternative].rejectedCall;
        const auto& point = graph.points[item.point];
        if (point.kind() == PointKind::BeforeEvent) {
          if (!apply(state, point.beforeEventValue().event)) return false;
        } else if (point.kind() == PointKind::Cfg &&
                   point.cfgValue().point.kind() == MirPointKind::Exit) {
          const auto& exit = point.cfgValue().point.exitValue();
          if (exit.kind == MirExitKind::Return || exit.kind == MirExitKind::ResidualReturn) {
            finish(state.slots, MirEventKey{{function.owner, point.cfgValue().point}, 0}, zc::none);
          }
        }
        for (auto successor : node.successors) join(successor, state);
      }
      canonicalize(output);
      return true;
    }
    return false;
  }

  bool accepted() const { return violations.empty(); }

  bool diagnose(const mir::VerifiedBuiltMir& built, zc::Vector<SourceFailure>& failures) {
    basic::stableSort(violations.asPtr(), [](const auto& a, const auto& b) {
      if (a.primary != b.primary) return lessEvent(a.primary, b.primary);
      return a.obligation < b.obligation;
    });
    for (auto& violation : violations) {
      const auto& key = obligations[violation.obligation].key;
      const auto span = sourceForEvent(function, violation.primary);
      if (span == zc::none) return false;
      const auto ordinal = static_cast<uint32_t>(failures.size());
      zc::Vector<LinearConsumptionCause> causes;
      basic::stableSort(violation.causes.asPtr(), lessEvent);
      for (const auto& cause : violation.causes) {
        const auto witness = sourceForEvent(function, cause);
        if (witness == zc::none) return false;
        causes.add(
            LinearConsumptionCause{cause, built.sourceFiles().expand(ZC_ASSERT_NONNULL(witness))});
      }
      auto primary = built.sourceFiles().expand(ZC_ASSERT_NONNULL(span));
      if (violation.twice) {
        failures.add(LinearConsumedTwiceFailure{function.owner, violation.primary, zc::mv(primary),
                                                cloneKey(key.place), ordinal, zc::mv(causes)});
      } else {
        failures.add(LinearNotConsumedFailure{function.owner, violation.primary, zc::mv(primary),
                                              cloneKey(key.place), ordinal, zc::mv(causes)});
      }
    }
    return true;
  }

private:
  ResourceFunction& output;
  const mir::MirFunction& function;
  zc::ArrayPtr<const SourceFailure> prior;
  zc::Vector<LinearObligationFact>& obligations;
  zc::Vector<LinearCarrierFact>& carriers;
  zc::Vector<uint32_t> obligationFacts;
  zc::Vector<LinearTransfer> moves;
  zc::Vector<Node> nodes;
  zc::Vector<Work> work;
  zc::Vector<Violation> violations;

  void join(size_t point, const Alternative& state) {
    auto& alternatives = nodes[point].reached;
    for (const auto& existing : alternatives) {
      if (existing.rejectedCall == state.rejectedCall &&
          existing.slots.asPtr() == state.slots.asPtr())
        return;
    }
    work.add(Work{point, alternatives.size()});
    alternatives.add(Alternative{{}, state.rejectedCall}).slots.addAll(state.slots.asPtr());
  }

  void report(uint32_t index, MirEventKey event, zc::Maybe<MirEventKey> first = zc::none) {
    const auto cause =
        first == zc::none ? obligations[index].key.introduction : ZC_ASSERT_NONNULL(first);
    for (auto& failure : violations) {
      if (failure.obligation != index || failure.primary != event ||
          failure.twice != (first != zc::none))
        continue;
      if (!failure.causes.contains(cause)) failure.causes.add(cause);
      return;
    }
    violations.add(Violation{index, event, first != zc::none, {}}).causes.add(cause);
  }

  void finish(Slots& state, MirEventKey event, zc::Maybe<mir::MirLocalId> dead) {
    for (uint32_t i = 0; i < state.size(); ++i) {
      auto& slot = state[i];
      if (slot.phase == Phase::Absent) continue;
      if (dead != zc::none &&
          carriers[slot.carrier].key.place.place.local() != ZC_ASSERT_NONNULL(dead))
        continue;
      if (slot.phase == Phase::Pending) {
        bool dynamicAction = false;
        if (i < obligationFacts.size()) {
          const auto factIndex = obligationFacts[i];
          if (factIndex < output.facts.size()) {
            ZC_IF_SOME(action, output.facts[factIndex].dropAction) {
              dynamicAction = action.is<LogicalDropDynamicAction>();
            }
          }
        }
        if (dynamicAction) {
          LinearConsumption use{cloneKey(carriers[slot.carrier].key.place), event,
                                LinearConsumptionKind::LogicalDrop};
          auto& consumptions = obligations[i].consumptions;
          bool found = false;
          for (const auto& existing : consumptions) { found |= sameConsumption(existing, use); }
          if (!found) consumptions.add(zc::mv(use));
        } else {
          report(i, event);
        }
      }
      slot = {};
    }
  }

  // A new value in the same storage ends the old carrier's lifetime. In
  // particular a consumed generation cannot witness a later generation's use.
  void overwrite(Slots& state, const MovePathKey& place, MirEventKey event, uint32_t writing) {
    for (uint32_t i = 0; i < state.size(); ++i) {
      if (i == writing || state[i].phase == Phase::Absent) continue;
      const auto& previous = carriers[state[i].carrier].key.place;
      if (!equalMovePath(previous, place)) continue;
      if (state[i].phase == Phase::Pending) report(i, event);
      state[i] = {};
    }
  }

  bool aggregateSource(const MirEventKey& event) const {
    const auto& at = event.location.point.beforeStatementValue();
    const auto& value =
        function.blocks[at.block.ordinal() - 1].statements[at.ordinal].assignmentValue().value;
    return aggregate_detail::aggregateOperandCount(value) != zc::none;
  }

  uint32_t transfer(uint32_t index, uint32_t source, const LinearTransfer& move) {
    auto& obligation = obligations[index];
    auto& transfers = obligation.transfers;
    bool seen = false;
    for (const auto& previous : transfers) seen |= sameTransfer(previous, move);
    if (!seen) {
      transfers.add(move.clone());
      if (move.from.place.resultType() != move.to.place.resultType() &&
          !aggregateSource(move.event)) {
        output.castRoutes.add(CastResourceRoute{
            {obligation.key.introduction, cloneKey(obligation.key.place), obligation.subject},
            cloneKey(move.from),
            cloneKey(move.to),
            move.event});
      } else {
        bool recorded = false;
        for (const auto& previous : output.transfers) recorded |= sameTransfer(previous, move);
        if (!recorded)
          output.transfers.add(DropTransfer{cloneKey(move.from), cloneKey(move.to), move.event});
      }
    }
    LinearCarrierKey key{obligation.key.clone(), move.event, cloneKey(move.to)};
    uint32_t target = 0;
    while (target < carriers.size() && !sameCarrier(carriers[target].key, key)) ++target;
    if (target == carriers.size()) carriers.add(LinearCarrierFact{zc::mv(key), {}});
    auto& incoming = carriers[target].incoming;
    for (const auto& edge : incoming) {
      if (sameCarrier(edge.predecessor, carriers[source].key) && sameTransfer(edge.transfer, move))
        return target;
    }
    incoming.add(LinearCarrierTransition{carriers[source].key.clone(), move.clone()});
    return target;
  }

  bool consume(Slots& state, const mir::MirPlace& operand, MirEventKey event,
               LinearConsumptionKind kind) {
    bool accepted = true;
    for (uint32_t i = 0; i < state.size(); ++i) {
      auto& slot = state[i];
      if (slot.phase == Phase::Absent) continue;
      const auto& place = carriers[slot.carrier].key.place;
      if (!isPathWithin(operand, place.place)) continue;
      auto& consumptions = obligations[i].consumptions;
      if (slot.phase == Phase::Consumed) {
        report(i, event, consumptions[slot.first].event);
        accepted = false;
        continue;
      }
      LinearConsumption use{cloneKey(place), event, kind};
      uint32_t first = 0;
      while (first < consumptions.size() && !sameConsumption(consumptions[first], use)) ++first;
      if (first == consumptions.size()) consumptions.add(zc::mv(use));
      slot = {Phase::Consumed, slot.carrier, first};
    }
    return accepted;
  }

  bool blocked(const MirEventKey& event) const {
    for (const auto& failure : prior) {
      if (!failure.is<MoveOutOfBorrowFailure>() && !failure.is<UninitializedPlaceUseFailure>())
        continue;
      if (ownership::detail::primaryEvent(failure) == event) return true;
    }
    return false;
  }

  bool rejectedInput(const Slots& state, MirEventKey event, bool assignment) const {
    for (const auto& failure : prior) {
      const auto& use = ownership::detail::primaryEvent(failure);
      if (assignment ? use.location != event.location : use != event) continue;
      if (failure.is<MoveOutOfBorrowFailure>() || failure.is<UninitializedPlaceUseFailure>())
        return true;
      if (!failure.is<UseAfterMoveFailure>()) continue;
      // The initialization diagnostic can originate on another predecessor,
      // including a backedge from the very call we are evaluating.
      const auto& place = failure.get<UseAfterMoveFailure>().place.place;
      // A remaining sibling does not prove availability of a partially
      // moved aggregate. Check each declared component, including those
      // initialized by transferring an existing obligation.
      bool available = false;
      const auto present = [&](const MovePathKey& component) {
        if (!isPathWithin(place, component.place)) return true;
        available = true;
        for (const auto& slot : state) {
          if (slot.phase == Phase::Pending &&
              equalMovePath(carriers[slot.carrier].key.place, component))
            return true;
        }
        return false;
      };
      for (const auto& obligation : obligations) {
        if (!present(obligation.key.place)) return true;
      }
      for (const auto& move : moves) {
        if (!present(move.to)) return true;
      }
      if (!available) return true;
    }
    return false;
  }

  // Read every operand from the incoming alternative before committing the
  // destination. An aggregate assignment can permute fields of its own root.
  void write(Slots& state, MirEventKey event, bool assignment) {
    struct Update final {
      uint32_t obligation;
      uint32_t target;
    };
    const bool rejected = assignment && rejectedInput(state, event, true);
    zc::Vector<Update> updates;
    if (assignment) {
      for (const auto& move : moves) {
        if (move.event.location != event.location || blocked(move.event)) continue;
        for (uint32_t i = 0; i < state.size(); ++i) {
          auto& slot = state[i];
          if (slot.phase != Phase::Pending ||
              !equalMovePath(carriers[slot.carrier].key.place, move.from))
            continue;
          updates.add(Update{i, transfer(i, slot.carrier, move)});
          slot = {};
        }
      }
      for (auto update : updates) {
        overwrite(state, carriers[update.target].key.place, event, update.obligation);
      }
    }
    if (!rejected) {
      for (uint32_t i = 0; i < obligations.size(); ++i) {
        const auto& key = obligations[i].key;
        if (key.introduction != event) continue;
        if (state[i].phase == Phase::Pending) {
          report(i, event);
          continue;
        }
        overwrite(state, key.place, event, i);
        state[i] = {Phase::Pending, i, 0};
      }
    }
    for (auto update : updates) state[update.obligation] = {Phase::Pending, update.target, 0};
  }

  bool apply(Alternative& path, MirEventKey event) {
    auto& state = path.slots;
    const auto& point = event.location.point;
    if (point.kind() == MirPointKind::BeforeStatement) {
      const auto& location = point.beforeStatementValue();
      const auto& statement =
          function.blocks[location.block.ordinal() - 1].statements[location.ordinal];
      if (statement.kind() == mir::MirStatementKind::StorageDead) {
        finish(state, event, statement.storageLocal());
      } else if (statement.kind() == mir::MirStatementKind::Assign &&
                 event.operandOrdinal ==
                     aggregate_detail::assignmentCommitOrdinal(statement.assignmentValue().value)) {
        write(state, event, true);
      }
      return true;
    }
    if (point.kind() == MirPointKind::Entry || point.kind() == MirPointKind::Edge) {
      if (!path.rejectedCall) write(state, event, false);
      path.rejectedCall = false;
      return true;
    }
    if (point.kind() != MirPointKind::BeforeTerminator) return true;
    const auto& end = function.blocks[point.beforeTerminatorValue().block.ordinal() - 1].terminator;
    if (end.kind() == mir::MirTerminatorKind::SwitchInt) return true;
    if (rejectedInput(state, event, false)) path.rejectedCall = true;
    if (blocked(event)) return true;
    const auto kind = end.kind() == mir::MirTerminatorKind::Return
                          ? LinearConsumptionKind::Return
                          : LinearConsumptionKind::ConsumingCall;
    return aggregate_detail::visitTerminatorOperands(
        end, [&](const mir::MirOperand& operand, uint32_t ordinal) {
          if (ordinal == event.operandOrdinal && operand.kind() != mir::MirOperandKind::Constant) {
            if (!consume(state, operand.place(), event, kind)) path.rejectedCall = true;
          }
          return true;
        });
  }
};

bool sameSequence(const auto& left, const auto& right, auto compare) {
  if (left.size() != right.size()) return false;
  for (size_t i = 0; i < left.size(); ++i) {
    if (!compare(left[i], right[i])) return false;
  }
  return true;
}

bool sameInventory(const ResourceFunction& actual, const ResourceFunction& expected) {
  const auto sameFact = [](const LinearObligationFact& a, const LinearObligationFact& b) {
    return sameKey(a.key, b.key) && a.subject == b.subject &&
           sameSequence(a.transfers, b.transfers,
                        [](const auto& x, const auto& y) { return sameTransfer(x, y); }) &&
           sameSequence(a.consumptions, b.consumptions, sameConsumption);
  };
  const auto sameEdge = [](const LinearCarrierTransition& a, const LinearCarrierTransition& b) {
    return sameCarrier(a.predecessor, b.predecessor) && sameTransfer(a.transfer, b.transfer);
  };
  return sameSequence(actual.linearObligations, expected.linearObligations, sameFact) &&
         sameSequence(actual.linearCarriers, expected.linearCarriers,
                      [&](const auto& a, const auto& b) {
                        return sameCarrier(a.key, b.key) &&
                               sameSequence(a.incoming, b.incoming, sameEdge);
                      }) &&
         sameSequence(actual.linearSccs, expected.linearSccs, [](const auto& a, const auto& b) {
           return sameSequence(a.carriers, b.carriers, sameCarrier);
         });
}

ResourceFunction emptyFunction(identity::DefId owner) {
  return ResourceFunction{owner, {}, {}, {}, {}, {}, {}, {}, {}, {}};
}

}  // namespace

bool detail::matchesFlow(const VerifiedFlow& flow, const mir::VerifiedBuiltMir& builtMir,
                         const VerifiedOwnershipEventOverlay& overlay) {
  return flow.semanticContext() == builtMir.semanticContext() &&
         flow.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         flow.module() == builtMir.module() &&
         flow.builtRevision().digest() == builtMir.revision().digest() &&
         flow.overlayRevision() == overlay.revision();
}

bool detail::buildLinear(ResourceFunction& resources, const mir::MirFunction& function,
                         const FunctionEventOverlay& overlay, const VerifiedFlow& flow) {
  Solver solver(resources, function, {});
  return solver.collect(overlay) && solver.solve(flow);
}

bool detail::verifyLinearInventory(const ResourceFunction& resources,
                                   const mir::MirFunction& function,
                                   const FunctionEventOverlay& overlay, const VerifiedFlow& flow) {
  auto expected = emptyFunction(function.owner);
  Solver solver(expected, function, {});
  if (!solver.collect(overlay) || !solver.solve(flow) || !solver.accepted() ||
      !sameInventory(resources, expected))
    return false;
  size_t linear = 0;
  for (const auto& fact : resources.facts) {
    if (fact.requirement == DropRequirement::Logical) continue;
    if (linear == expected.facts.size()) return false;
    const auto& origin = expected.facts[linear++];
    if (origin.subject.introduction != fact.subject.introduction ||
        !equalMovePath(origin.subject.origin, fact.subject.origin) ||
        origin.subject.originType != fact.subject.originType ||
        origin.requirement != fact.requirement)
      return false;
  }
  if (linear != expected.facts.size()) return false;
  for (const auto& transfer : expected.transfers) {
    size_t matches = 0;
    for (const auto& actual : resources.transfers) matches += sameTransfer(actual, transfer);
    if (matches != 1) return false;
  }
  for (const auto& route : expected.castRoutes) {
    size_t matches = 0;
    for (const auto& actual : resources.castRoutes) {
      matches += sameTransfer(actual, route) &&
                 route.subject.introduction == actual.subject.introduction &&
                 equalMovePath(route.subject.origin, actual.subject.origin) &&
                 route.subject.originType == actual.subject.originType;
    }
    if (matches != 1) return false;
  }
  return true;
}

LinearSourceVerificationResult LinearSourceVerifier::verify(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedOwnershipResourceFacts& resources, const VerifiedFlow& flow,
    zc::ArrayPtr<const SourceFailure> priorFailures) {
  if (!detail::matchesFlow(flow, builtMir, overlay) ||
      resources.semanticContext() != builtMir.semanticContext() ||
      resources.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      resources.module() != builtMir.module() ||
      resources.builtRevision().digest() != builtMir.revision().digest() ||
      resources.overlayRevision() != overlay.revision() ||
      overlay.semanticContext() != builtMir.semanticContext() ||
      overlay.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      overlay.module() != builtMir.module() ||
      overlay.builtRevision().digest() != builtMir.revision().digest()) {
    return reject(builtMir, builtMir.retainIdentityAuthority(),
                  ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  zc::Vector<SourceFailure> failures;
  for (const auto& resource : resources.functions()) {
    if (resource.linearObligations.empty()) continue;
    const auto slice = detail::overlayFor(overlay, resource.owner);
    zc::Maybe<const mir::MirFunction&> body;
    for (const auto& function : builtMir.functions()) {
      if (function.owner == resource.owner) body = function;
    }
    auto expected = emptyFunction(resource.owner);
    if (body == zc::none || slice == zc::none) {
      return reject(builtMir, builtMir.retainIdentityAuthority(),
                    ir::IrFailureKind::InvalidOwnershipProof, 0);
    }
    Solver solver(expected, ZC_ASSERT_NONNULL(body), priorFailures);
    if (!solver.collect(ZC_ASSERT_NONNULL(slice)) || !solver.solve(flow) ||
        (priorFailures.size() == 0 && !sameInventory(resource, expected)) ||
        !solver.diagnose(builtMir, failures)) {
      return reject(builtMir, builtMir.retainIdentityAuthority(),
                    ir::IrFailureKind::InvalidOwnershipProof, 0);
    }
  }
  auto sorted = LinearSourceVerificationResult::SourceFailures::from(
      SourceFailureOrdering::deduplicate(zc::mv(failures)));
  ZC_IF_SOME(value, sorted) {
    return LinearSourceVerificationResult::sourceRejected(zc::mv(value));
  }
  return LinearSourceVerificationResult::verified(LinearSourceAccepted{});
}

}  // namespace zomlang::compiler::ownership::facts
