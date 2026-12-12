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

#include "compiler/ownership/diagnostics/source-suppression.h"

namespace zomlang::compiler::ownership {
namespace {

bool removable(const InitializationFailureCause& cause) {
  return cause.kind == facts::InitializationLossKind::Moved;
}

bool removable(const LoanFailureCause& cause) { return cause.loan != zc::none; }
bool removable(const EscapeFailureCause& cause) {
  return cause.event.location.point.kind() != MirPointKind::Entry;
}

template <typename Cause>
bool retainCauses(zc::Vector<Cause>& causes, const zc::Vector<MirEventKey>& excluded) {
  if (excluded.empty()) return true;
  zc::Vector<Cause> retained;
  for (auto& cause : causes) {
    if (!removable(cause) || !excluded.contains(cause.event)) retained.add(zc::mv(cause));
  }
  causes = zc::mv(retained);
  return !causes.empty();
}

enum class Action { Issue, Move };
enum class State { Pending, Accepted, Rejected };

// A rejected issue cannot block a move or another issue. Conversely a
// blocked move cannot make a later borrow operand unavailable. Resolve both
// families before removing causes so the result is independent of producer
// order, including when a chain alternates between them.
class Transitions final {
public:
  template <typename Failure>
  void operand(const Failure& use) {
    if (use.primary.location.point.kind() == MirPointKind::BeforeStatement &&
        use.primary.operandOrdinal == 0) {
      record({use.primary.location, 1}, Action::Issue, use.causes, Action::Move);
    }
  }

  template <typename Failure>
  void conflict(const Failure& failure, Action action) {
    record(failure.primary, action, failure.causes, Action::Issue);
  }

  void resolve(zc::Vector<MirEventKey>& rejected, zc::Vector<MirEventKey>& blocked) {
    while (true) {
      size_t pending = nodes.size();
      bool progress = false;
      for (size_t i = 0; i < nodes.size(); ++i) {
        auto& node = nodes[i];
        if (node.state != State::Pending) continue;
        node.state = evaluate(node);
        if (node.state != State::Pending) {
          progress = true;
        } else if (earlier(i, pending)) {
          pending = i;
        }
      }
      if (pending == nodes.size()) break;
      if (!progress) acceptCycleEntry(pending);
    }
    for (const auto& node : nodes) {
      if (node.state != State::Rejected) continue;
      (node.action == Action::Issue ? rejected : blocked).add(node.event);
    }
  }

private:
  struct Node final {
    MirEventKey event;
    Action action;
    State state = State::Pending;
    zc::Vector<size_t> causes;
    size_t waitingOn = 0;
  };
  zc::Vector<Node> nodes;

  size_t index(const MirEventKey& event, Action action) {
    for (size_t i = 0; i < nodes.size(); ++i) {
      if (nodes[i].action == action && nodes[i].event == event) return i;
    }
    nodes.add(Node{event, action, State::Pending, {}});
    return nodes.size() - 1;
  }

  template <typename Cause>
  void record(const MirEventKey& event, Action action, const zc::Vector<Cause>& causes,
              Action dependency) {
    const auto target = index(event, action);
    for (const auto& cause : causes) {
      if (!removable(cause)) {
        nodes[target].state = State::Rejected;
        return;
      }
      const auto source = index(cause.event, dependency);
      nodes[target].causes.add(source);
    }
  }

  bool earlier(size_t candidate, size_t other) const {
    return other == nodes.size() || detail::lessEvent(nodes[candidate].event, nodes[other].event);
  }

  State evaluate(Node& node) const {
    node.waitingOn = nodes.size();
    for (const auto cause : node.causes) {
      if (nodes[cause].state == State::Accepted) return State::Rejected;
      if (nodes[cause].state == State::Pending && earlier(cause, node.waitingOn)) {
        node.waitingOn = cause;
      }
    }
    return node.waitingOn == nodes.size() ? State::Accepted : State::Pending;
  }

  // Every remaining node waits on a pending predecessor. Following N edges
  // lands inside a cycle, even when the first pending node is downstream.
  // Admit its earliest event as the reaching alternative on the first
  // iteration. Rejecting both ends of a backedge would erase both reports.
  void acceptCycleEntry(size_t pending) {
    for (size_t i = 0; i < nodes.size(); ++i) pending = nodes[pending].waitingOn;
    auto first = pending;
    for (auto i = nodes[pending].waitingOn; i != pending; i = nodes[i].waitingOn) {
      if (earlier(i, first)) first = i;
    }
    nodes[first].state = State::Accepted;
  }
};

}  // namespace

zc::Vector<SourceFailure> SourceSuppression::suppress(
    zc::Vector<SourceFailure>&& failures) noexcept {
  if (failures.empty()) return zc::mv(failures);
  Transitions transitions;
  zc::Vector<MirEventKey> twice;
  for (const auto& failure : failures) {
    if (failure.is<UninitializedPlaceUseFailure>()) {
      transitions.operand(failure.get<UninitializedPlaceUseFailure>());
    } else if (failure.is<UseAfterMoveFailure>()) {
      transitions.operand(failure.get<UseAfterMoveFailure>());
    } else if (failure.is<MutableBorrowConflictFailure>()) {
      transitions.conflict(failure.get<MutableBorrowConflictFailure>(), Action::Issue);
    } else if (failure.is<SharedBorrowConflictFailure>()) {
      transitions.conflict(failure.get<SharedBorrowConflictFailure>(), Action::Issue);
    } else if (failure.is<MoveOutOfBorrowFailure>()) {
      transitions.conflict(failure.get<MoveOutOfBorrowFailure>(), Action::Move);
    } else if (failure.is<LinearConsumedTwiceFailure>()) {
      twice.add(failure.get<LinearConsumedTwiceFailure>().primary);
    }
  }
  zc::Vector<MirEventKey> rejected;
  zc::Vector<MirEventKey> blocked;
  transitions.resolve(rejected, blocked);
  if (blocked.empty() && twice.empty() && rejected.empty()) return zc::mv(failures);
  zc::Vector<SourceFailure> retained;
  retained.reserve(failures.size());
  for (auto& failure : failures) {
    if (failure.is<UseAfterMoveFailure>()) {
      auto& use = failure.get<UseAfterMoveFailure>();
      if (blocked.contains(use.primary) || twice.contains(use.primary) ||
          !retainCauses(use.causes, blocked))
        continue;
    } else if (failure.is<UninitializedPlaceUseFailure>() &&
               !retainCauses(failure.get<UninitializedPlaceUseFailure>().causes, blocked)) {
      continue;
    }
    if (failure.is<MutableBorrowConflictFailure>() &&
        !retainCauses(failure.get<MutableBorrowConflictFailure>().causes, rejected))
      continue;
    if (failure.is<SharedBorrowConflictFailure>() &&
        !retainCauses(failure.get<SharedBorrowConflictFailure>().causes, rejected))
      continue;
    if (failure.is<MoveOutOfBorrowFailure>() &&
        !retainCauses(failure.get<MoveOutOfBorrowFailure>().causes, rejected))
      continue;
    if (failure.is<BorrowDoesNotLiveLongEnoughFailure>() &&
        !retainCauses(failure.get<BorrowDoesNotLiveLongEnoughFailure>().causes, rejected))
      continue;
    retained.add(zc::mv(failure));
  }
  return retained;
}

}  // namespace zomlang::compiler::ownership
