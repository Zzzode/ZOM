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

#include "compiler/ownership/facts/borrow-source.h"

#include "compiler/identity/canonical/overload-header.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/mir-cfg.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/diagnostics/source-suppression.h"
#include "compiler/ownership/facts/flow-subset.h"

namespace zomlang::compiler::ownership::facts {
namespace {

identity::IdentityInvariant invalidIdentity(identity::IdentityAllocationPhase phase,
                                            uint32_t ordinal) {
  zc::Maybe<zc::Array<uint8_t>> noKey;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto invariant = identity::IdentityInvariant::from(
      identity::IdentityInvariantKind::InvalidHandle, phase, zc::mv(noKey), zc::mv(noRange),
      identity::IdentityApiSite::HandleLookup, ordinal);
  ZC_IF_SOME(value, invariant) { return zc::mv(value); }
  ZC_UNREACHABLE
}

class AuthorityIdentityResolver final : public ir::IrFailureIdentityResolver {
public:
  explicit AuthorityIdentityResolver(const checker::CheckerIdentityAuthority& identities) noexcept
      : identities(identities) {}

  ir::ExpandedIrIdentityResult expand(identity::ModuleId module) const override {
    auto key = identities.module(module);
    if (key == zc::none) {
      return ir::RejectedIrIdentityValue{
          invalidIdentity(identity::IdentityAllocationPhase::Module, 0)};
    }
    ZC_IF_SOME(value, key) {
      auto expanded = ir::ExpandedIrIdentity::from(value.key().encode());
      ZC_IF_SOME(bytes, expanded) { return ir::ExpandedIrIdentityValue{zc::mv(bytes)}; }
    }
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Encoding, 0)};
  }

  ir::ExpandedIrIdentityResult expand(identity::DefId definition) const override {
    auto key = identities.definition(definition);
    if (key == zc::none) {
      return ir::RejectedIrIdentityValue{
          invalidIdentity(identity::IdentityAllocationPhase::Definition, 0)};
    }
    ZC_IF_SOME(value, key) {
      auto expanded = ir::ExpandedIrIdentity::from(value.key().encode());
      ZC_IF_SOME(bytes, expanded) { return ir::ExpandedIrIdentityValue{zc::mv(bytes)}; }
    }
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Encoding, 0)};
  }

  ir::ExpandedIrIdentityResult expand(ir::InstanceId) const override {
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Definition, 0)};
  }

private:
  const checker::CheckerIdentityAuthority& identities;
};

template <typename Result>
ir::IrOperationResult<Result> rejectInvariant(const mir::VerifiedBuiltMir& builtMir,
                                              const checker::CheckerIdentityAuthority& identities,
                                              ir::IrFailureKind kind, uint32_t ordinal) {
  identity::DefId definition;
  if (builtMir.functions().size() != 0) definition = builtMir.functions()[0].owner;
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::ProofValidation,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Borrow source failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> noPath;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, ir::IrFailurePhase::ProofValidation, kind,
      ir::IrFailureOwner::definition(definition), zc::mv(noSite), ir::IrFailureDetail::none(),
      zc::mv(noSpan), zc::mv(noPath), ordinal);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    if (admitted.is<ir::IdentityRejectedIrFailureDescriptor>()) {
      zc::Vector<identity::IdentityInvariant> failures;
      failures.add(zc::mv(admitted).get<ir::IdentityRejectedIrFailureDescriptor>().failure);
      auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
      ZC_IF_SOME(values, sorted) {
        return ir::IrOperationResult<Result>::identityInvariantRejected(zc::mv(values));
      }
      ZC_UNREACHABLE
    }
    zc::Vector<ir::IrFailureFact> failureFacts;
    failureFacts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto facts = ir::SortedIrInvariantFailureFacts::from(zc::mv(failureFacts));
    ZC_IF_SOME(values, facts) {
      return ir::IrOperationResult<Result>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

zc::Maybe<const FunctionEventOverlay&> overlayFor(const VerifiedOwnershipEventOverlay& overlay,
                                                  identity::DefId owner) {
  for (const auto& function : overlay.functions()) {
    if (function.owner == owner) return function;
  }
  return zc::none;
}

bool allFunctionsAdmitted(const mir::VerifiedBuiltMir& builtMir) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    if (!isAdmittedFlowSubset(function)) return false;
  }
  return true;
}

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

zc::Maybe<MovePathKey> findMovePath(const VerifiedMovePaths& movePaths, identity::DefId owner,
                                    const mir::MirPlace& place) {
  zc::Maybe<MovePathKey> result;
  for (const auto& function : movePaths.functions()) {
    if (function.owner != owner) continue;
    for (const auto& fact : function.facts) {
      if (!samePlace(fact.key.place, place)) continue;
      if (result != zc::none) return zc::none;
      result = MovePathKey{fact.key.owner, fact.key.place.clone()};
    }
  }
  return result;
}

/// \brief Block position and intra-block index for one MIR point in program order.
struct EventPosition final {
  uint32_t blockIndex;
  uint64_t localIndex;

  bool operator<(const EventPosition& other) const noexcept {
    if (blockIndex != other.blockIndex) return blockIndex < other.blockIndex;
    return localIndex < other.localIndex;
  }
  bool operator<=(const EventPosition& other) const noexcept { return !(other < *this); }
};

zc::Maybe<uint32_t> findBlockIndex(const mir::MirFunction& function, mir::MirBlockId block) {
  for (uint32_t i = 0; i < function.blocks.size(); ++i) {
    if (function.blocks[i].id == block) return i;
  }
  return zc::none;
}

zc::Maybe<EventPosition> eventPosition(const mir::MirFunction& function, const MirPoint& point) {
  switch (point.kind()) {
    case MirPointKind::Entry: {
      if (function.blocks.size() == 0) return zc::none;
      return EventPosition{0, 0};
    }
    case MirPointKind::BeforeStatement: {
      auto idx = findBlockIndex(function, point.beforeStatementValue().block);
      ZC_IF_SOME(value, idx) {
        return EventPosition{value, 1 + 2 * point.beforeStatementValue().ordinal};
      }
      return zc::none;
    }
    case MirPointKind::AfterStatement: {
      auto idx = findBlockIndex(function, point.afterStatementValue().block);
      ZC_IF_SOME(value, idx) {
        return EventPosition{value, 2 + 2 * point.afterStatementValue().ordinal};
      }
      return zc::none;
    }
    case MirPointKind::BeforeTerminator: {
      auto idx = findBlockIndex(function, point.beforeTerminatorValue().block);
      ZC_IF_SOME(value, idx) {
        return EventPosition{value, 1 + 2 * function.blocks[value].statements.size()};
      }
      return zc::none;
    }
    case MirPointKind::Edge: {
      auto idx = findBlockIndex(function, point.edgeValue().from);
      ZC_IF_SOME(value, idx) {
        return EventPosition{value, 2 + 2 * function.blocks[value].statements.size()};
      }
      return zc::none;
    }
    case MirPointKind::Exit: {
      auto idx = findBlockIndex(function, point.exitValue().block);
      ZC_IF_SOME(value, idx) {
        return EventPosition{value, 3 + 2 * function.blocks[value].statements.size()};
      }
      return zc::none;
    }
  }
  return zc::none;
}

/// \brief Returns true when left comes strictly before right in one function's program order.
bool beforeInFunction(const mir::MirFunction& function, const MirEventKey& left,
                      const MirEventKey& right) {
  auto leftPos = eventPosition(function, left.location.point);
  auto rightPos = eventPosition(function, right.location.point);
  ZC_IF_SOME(leftValue, leftPos) {
    ZC_IF_SOME(rightValue, rightPos) {
      if (leftValue < rightValue) return true;
      if (rightValue < leftValue) return false;
      return left.operandOrdinal < right.operandOrdinal;
    }
  }
  return false;
}

/// \brief Finds the last read of one destination local in program order.
zc::Maybe<MirEventKey> lastUseOfDestination(const mir::MirFunction& function,
                                            const mir::MirPlace& destination) {
  zc::Maybe<MirEventKey> lastUse;
  auto consider = [&](const MirEventKey& event) {
    ZC_IF_SOME(current, lastUse) {
      if (beforeInFunction(function, current, event)) { lastUse = event; }
      return;
    }
    lastUse = event;
  };
  for (const auto& block : function.blocks) {
    for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
      const auto& statement = block.statements[ordinal];
      if (statement.kind() == mir::MirStatementKind::Assign) {
        const auto& rvalue = statement.assignmentValue().value;
        const auto operandUse = [&](const mir::MirOperand& operand, uint32_t eventOrdinal) {
          if (operand.kind() != mir::MirOperandKind::Constant &&
              operand.place().local() == destination.local()) {
            consider(MirEventKey{
                MirLocation{function.owner, MirPoint::beforeStatement(block.id, ordinal)},
                eventOrdinal});
          }
          return true;
        };
        if (rvalue.kind() == mir::MirRvalueKind::Use) {
          operandUse(rvalue.useValue().operand, 0);
        } else if (aggregate_detail::aggregateOperandCount(rvalue) != zc::none) {
          aggregate_detail::visitAggregateOperands(rvalue, operandUse);
        }
      }
      if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
        const auto& borrow = statement.borrowCreationValue();
        if (borrow.source.local() == destination.local()) {
          consider(MirEventKey{
              MirLocation{function.owner, MirPoint::beforeStatement(block.id, ordinal)}, 1});
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
      const auto& ret = block.terminator.returnValue();
      if (ret.value != zc::none) {
        ZC_IF_SOME(value, ret.value) {
          if ((value.kind() == mir::MirOperandKind::Copy ||
               value.kind() == mir::MirOperandKind::Move) &&
              value.place().local() == destination.local()) {
            consider(
                MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0});
          }
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
      const auto& call = block.terminator.callValue();
      for (uint32_t argIndex = 0; argIndex < call.arguments.size(); ++argIndex) {
        const auto& arg = call.arguments[argIndex];
        if ((arg.kind() == mir::MirOperandKind::Copy || arg.kind() == mir::MirOperandKind::Move) &&
            arg.place().local() == destination.local()) {
          consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                               argIndex});
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
      const auto& call = block.terminator.indirectCallValue();
      if ((call.receiver.kind() == mir::MirOperandKind::Copy ||
           call.receiver.kind() == mir::MirOperandKind::Move) &&
          call.receiver.place().local() == destination.local()) {
        consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0});
      }
      for (uint32_t argIndex = 0; argIndex < call.arguments.size(); ++argIndex) {
        const auto& arg = call.arguments[argIndex];
        if ((arg.kind() == mir::MirOperandKind::Copy || arg.kind() == mir::MirOperandKind::Move) &&
            arg.place().local() == destination.local()) {
          consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                               argIndex + 1});
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
      const auto& call = block.terminator.codePointerCallValue();
      if ((call.function.kind() == mir::MirOperandKind::Copy ||
           call.function.kind() == mir::MirOperandKind::Move) &&
          call.function.place().local() == destination.local()) {
        consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0});
      }
      for (uint32_t argIndex = 0; argIndex < call.arguments.size(); ++argIndex) {
        const auto& arg = call.arguments[argIndex];
        if ((arg.kind() == mir::MirOperandKind::Copy || arg.kind() == mir::MirOperandKind::Move) &&
            arg.place().local() == destination.local()) {
          consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                               argIndex + 1});
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
      const auto& argument = block.terminator.taskSpawnValue().argument;
      if ((argument.kind() == mir::MirOperandKind::Copy ||
           argument.kind() == mir::MirOperandKind::Move) &&
          argument.place().local() == destination.local()) {
        consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0});
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
      const auto& handle = block.terminator.taskJoinValue().handle;
      if ((handle.kind() == mir::MirOperandKind::Copy ||
           handle.kind() == mir::MirOperandKind::Move) &&
          handle.place().local() == destination.local()) {
        consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0});
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
      const auto& discriminant = block.terminator.switchIntValue().discriminant;
      if ((discriminant.kind() == mir::MirOperandKind::Copy ||
           discriminant.kind() == mir::MirOperandKind::Move) &&
          discriminant.place().local() == destination.local()) {
        consider(MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0});
      }
    }
  }
  return lastUse;
}

/// \brief Converts a loan's AfterEvent activation point to a comparable event key.
zc::Maybe<MirEventKey> activationEvent(const mir::MirFunction& function, const LoanFact& loan) {
  if (loan.activeFrom.kind() != PointKind::AfterEvent) return zc::none;
  const auto& issue = loan.activeFrom.afterEventValue().event;
  const auto& point = issue.location.point;
  if (point.kind() == MirPointKind::BeforeStatement) {
    return MirEventKey{
        MirLocation{function.owner, MirPoint::afterStatement(point.beforeStatementValue().block,
                                                             point.beforeStatementValue().ordinal)},
        0};
  }
  return zc::none;
}

/// \brief Returns true when the loan is live at the given event.
///
/// The loan is live from its activation point (AfterEvent of the issue, or
/// AfterEvent of a deferred receiver activation) until the last read of its
/// destination temporary. This is the event-granular NLL liveness region:
/// every event at or after activation and at or before the last destination
/// read carries the loan.
bool loanActiveAt(const mir::MirFunction& function, const LoanFact& loan,
                  const MirEventKey& event) {
  auto activation = activationEvent(function, loan);
  ZC_IF_SOME(activationValue, activation) {
    if (beforeInFunction(function, event, activationValue)) return false;
    auto lastUse = lastUseOfDestination(function, loan.destination.place);
    ZC_IF_SOME(lastUseValue, lastUse) { return !beforeInFunction(function, lastUseValue, event); }
  }
  return false;
}

struct ReferenceUse final {
  mir::MirBlockId block;
  uint32_t statementLimit;
  mir::MirLocalId local;
  zc::Maybe<uint32_t> field = zc::none;
  zc::ArrayPtr<const mir::MirProjection> projections{};

  bool operator==(const ReferenceUse& other) const noexcept {
    // Projections are interned in the traversal before it enters the worklist.
    return block == other.block && statementLimit == other.statementLimit && local == other.local &&
           field == other.field;
  }
};

bool canTraceReference(const mir::MirPlace& place) {
  if (place.projections().size() == 0) return true;
  const auto kind = place.projections()[0].kind();
  return kind == mir::MirProjectionKind::Dereference ||
         kind == mir::MirProjectionKind::PositionalField || kind == mir::MirProjectionKind::Index;
}

bool writesReferenceRoot(const mir::MirPlace& place, mir::MirLocalId local) {
  return place.local() == local && place.projections().size() == 0;
}

zc::Maybe<checker::borrow::BorrowInputRegion> borrowedCallResult(
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence, identity::DefId callee) {
  const auto find = [&](zc::ArrayPtr<const checker::borrow::BorrowSignatureSummary> summaries)
      -> zc::Maybe<checker::borrow::BorrowInputRegion> {
    for (const auto& summary : summaries) {
      if (summary.callable == callee &&
          summary.returnRelation.tag() == checker::borrow::BorrowReturnRelationTag::DirectRoot) {
        return summary.returnRelation.source();
      }
    }
    return zc::none;
  };
  ZC_IF_SOME(source, find(evidence.localSummaries())) { return source; }
  for (const auto& imported : evidence.importedSurfaces()) {
    ZC_IF_SOME(source, find(imported.surface().summaries())) { return source; }
  }
  return zc::none;
}

zc::Maybe<const mir::MirOperand&> borrowedArgument(
    const mir::MirCallTerminator& call, const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  if (call.callee.kind() != mir::MirCallableIdentityKind::Source) return zc::none;
  const auto callee = call.callee.sourceValue();
  const auto input = borrowedCallResult(evidence, callee);
  if (input == zc::none) return zc::none;
  const auto& region = ZC_ASSERT_NONNULL(input);
  if (region.tag() == checker::borrow::BorrowInputRegionTag::Receiver) {
    if (call.arguments.empty()) return zc::none;
    return call.arguments[0];
  }
  size_t index = region.parameterIndex();
  ZC_IF_SOME(authority, identities.definitionAuthority(callee)) {
    ZC_IF_SOME(overload, authority.overloadHeaderAuthority()) {
      if (overload.header().receiver() != zc::none) ++index;
    }
  }
  if (index >= call.arguments.size()) return zc::none;
  return call.arguments[index];
}

zc::Maybe<const mir::MirOperand&> borrowedArgument(
    const mir::MirIndirectCallTerminator& call,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  ZC_IF_SOME(region, borrowedCallResult(evidence, call.method)) {
    if (region.tag() == checker::borrow::BorrowInputRegionTag::Receiver) return call.receiver;
    if (region.parameterIndex() < call.arguments.size()) {
      return call.arguments[region.parameterIndex()];
    }
  }
  return zc::none;
}

using BlockPredecessors = zc::Array<zc::Vector<mir::MirBlockId>>;

BlockPredecessors predecessorsOf(const mir::MirFunction& function) {
  auto predecessors = zc::heapArray<zc::Vector<mir::MirBlockId>>(function.blocks.size());
  for (const auto& block : function.blocks) {
    mir::forEachMirSuccessor(block.terminator, [&](mir::MirBlockId next) {
      predecessors[next.ordinal() - 1].add(block.id);
      return true;
    });
  }
  return predecessors;
}

// Trace a reference to the reachable definitions of its slot. Each
// work item reads a specific local at a specific position before a write.
// Returning or forwarding the value through a call must retain the loan from
// which the reference originated.
enum class LoanTrace { Origin, Immediate, Ancestry };

zc::Vector<MirEventKey> reachingLoans(
    const mir::MirFunction& function, const BlockPredecessors& predecessors, ReferenceUse start,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence, LoanTrace trace) {
  struct SelectedField final {
    zc::Maybe<uint32_t> index;
    size_t tail;
    bool operator==(const SelectedField&) const noexcept = default;
  };
  struct Traversal final {
    ReferenceUse use;
    size_t selection;
    bool operator==(const Traversal&) const noexcept = default;
  };
  zc::Vector<SelectedField> fields;
  fields.add(SelectedField{zc::none, 0});
  const auto select = [&](zc::Maybe<uint32_t> index, size_t tail) {
    const SelectedField requested{index, tail};
    for (size_t field = 1; field < fields.size(); ++field) {
      if (fields[field] == requested) return field;
    }
    fields.add(requested);
    return fields.size() - 1;
  };
  zc::Vector<MirEventKey> origins;
  zc::Vector<Traversal> pending;
  zc::Vector<Traversal> visited;
  const auto selectPlace = [&](zc::ArrayPtr<const mir::MirProjection> projections,
                               size_t selection) {
    // Record the longest prefix that selects fields of evaluated aggregates.
    size_t count = 0;
    for (const auto& projection : projections) {
      if (projection.kind() != mir::MirProjectionKind::PositionalField &&
          projection.kind() != mir::MirProjectionKind::Index) {
        break;
      }
      ++count;
    }
    while (count != 0) {
      const auto& projection = projections[--count];
      zc::Maybe<uint32_t> index;
      if (projection.kind() == mir::MirProjectionKind::PositionalField) {
        index = projection.positionalFieldValue().index;
      }
      selection = select(index, selection);
    }
    return selection;
  };
  const auto follow = [&](mir::MirBlockId block, uint32_t limit, const mir::MirOperand& value,
                          size_t selection) {
    if (value.kind() == mir::MirOperandKind::Constant) return;
    const auto& place = value.place();
    if (place.projections().size() != 0 &&
        place.projections()[0].kind() != mir::MirProjectionKind::PositionalField &&
        place.projections()[0].kind() != mir::MirProjectionKind::Index) {
      return;
    }
    pending.add(
        Traversal{{block, limit, place.local()}, selectPlace(place.projections(), selection)});
  };
  size_t selection = 0;
  ZC_IF_SOME(field, start.field) { selection = select(field, 0); }
  selection = selectPlace(start.projections, selection);
  start.field = zc::none;
  start.projections = {};
  pending.add(Traversal{start, selection});
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.removeLast();
    if (visited.contains(current)) continue;
    visited.add(current);
    const auto& use = current.use;
    const auto& block = function.blocks[use.block.ordinal() - 1];
    bool foundDefinition = false;
    for (uint32_t index = use.statementLimit; index > 0; --index) {
      const auto ordinal = index - 1;
      const auto& statement = block.statements[ordinal];
      if (statement.kind() == mir::MirStatementKind::Assign) {
        const auto& assignment = statement.assignmentValue();
        if (!writesReferenceRoot(assignment.destination, use.local)) continue;
        const auto& rvalue = assignment.value;
        if (rvalue.kind() == mir::MirRvalueKind::Use) {
          follow(block.id, ordinal, rvalue.useValue().operand, current.selection);
        } else if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
          const auto& extraction = rvalue.extractFieldValue();
          follow(block.id, ordinal, extraction.source,
                 select(extraction.fieldIndex, current.selection));
        } else if (aggregate_detail::aggregateOperandCount(rvalue) != zc::none) {
          const auto& selected = fields[current.selection];
          const bool selectsEveryField = current.selection == 0 || selected.index == zc::none;
          const auto selectedIndex = selectsEveryField ? 0u : ZC_ASSERT_NONNULL(selected.index);
          const auto tail = selected.tail;
          aggregate_detail::visitAggregateOperands(
              rvalue, [&](const mir::MirOperand& element, uint32_t index) {
                if (selectsEveryField || selectedIndex == index) {
                  follow(block.id, ordinal, element, tail);
                }
                return true;
              });
        }
      } else if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
        const auto& borrow = statement.borrowCreationValue();
        if (!writesReferenceRoot(borrow.destination, use.local)) continue;
        const bool reborrow =
            borrow.source.projections().size() != 0 &&
            borrow.source.projections()[0].kind() == mir::MirProjectionKind::Dereference;
        if (reborrow && trace != LoanTrace::Immediate) {
          pending.add(Traversal{{block.id, ordinal, borrow.source.local()}, 0});
        }
        if (!reborrow || trace != LoanTrace::Origin) {
          origins.add(MirEventKey{
              MirLocation{function.owner, MirPoint::beforeStatement(block.id, ordinal)}, 1});
        }
      } else if (statement.kind() == mir::MirStatementKind::StorageLive ||
                 statement.kind() == mir::MirStatementKind::StorageDead) {
        if (statement.storageLocal() != use.local) continue;
      } else if (statement.kind() == mir::MirStatementKind::Deinitialize) {
        if (!writesReferenceRoot(statement.deinitializeValue().destination, use.local)) continue;
      } else {
        continue;
      }
      foundDefinition = true;
      break;
    }
    if (foundDefinition) continue;
    for (const auto predecessor : predecessors[use.block.ordinal() - 1]) {
      const auto& incoming = function.blocks[predecessor.ordinal() - 1];
      const auto limit = static_cast<uint32_t>(incoming.statements.size());
      const auto& end = incoming.terminator;
      if (end.kind() == mir::MirTerminatorKind::Call) {
        const auto& call = end.callValue();
        if (call.normalTarget == use.block && writesReferenceRoot(call.destination, use.local)) {
          ZC_IF_SOME(value, borrowedArgument(call, identities, evidence)) {
            follow(predecessor, limit, value, current.selection);
          }
          continue;
        }
      } else if (end.kind() == mir::MirTerminatorKind::IndirectCall) {
        const auto& call = end.indirectCallValue();
        if (call.normalTarget == use.block && writesReferenceRoot(call.destination, use.local)) {
          ZC_IF_SOME(value, borrowedArgument(call, evidence)) {
            follow(predecessor, limit, value, current.selection);
          }
          continue;
        }
      } else if (end.kind() == mir::MirTerminatorKind::CodePointerCall &&
                 end.codePointerCallValue().normalTarget == use.block &&
                 writesReferenceRoot(end.codePointerCallValue().destination, use.local)) {
        continue;
      }
      pending.add(Traversal{{predecessor, limit, use.local}, current.selection});
    }
  }
  return origins;
}

struct LoanUse final {
  MirEventKey issue;
  MirEventKey use;
  ir::CompactSpan sourceSpan;
};

template <typename Observe>
void visitReferenceUses(const mir::MirFunction& function, Observe&& observe) {
  for (const auto& block : function.blocks) {
    for (uint32_t index = 0; index < block.statements.size(); ++index) {
      const auto& statement = block.statements[index];
      const auto visit = [&](const mir::MirPlace& place, uint32_t ordinal,
                             zc::Maybe<uint32_t> field = zc::none) {
        if (canTraceReference(place)) {
          observe(
              ReferenceUse{block.id, index, place.local(), field, place.projections()},
              MirEventKey{MirLocation{function.owner, MirPoint::beforeStatement(block.id, index)},
                          ordinal},
              statement.sourceSpan());
        }
      };
      const auto operand = [&](const mir::MirOperand& value, uint32_t ordinal) {
        if (value.kind() != mir::MirOperandKind::Constant) visit(value.place(), ordinal);
      };
      if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
        const auto& source = statement.borrowCreationValue().source;
        if (source.projections().size() != 0) visit(source, 0);
      } else if (statement.kind() == mir::MirStatementKind::Assign) {
        const auto& assign = statement.assignmentValue();
        const auto& rvalue = assign.value;
        switch (rvalue.kind()) {
          case mir::MirRvalueKind::Use:
            operand(rvalue.useValue().operand, 0);
            break;
          case mir::MirRvalueKind::Arithmetic:
            operand(rvalue.arithmeticValue().left, 0);
            operand(rvalue.arithmeticValue().right, 1);
            break;
          case mir::MirRvalueKind::Comparison:
            operand(rvalue.comparisonValue().left, 0);
            operand(rvalue.comparisonValue().right, 1);
            break;
          case mir::MirRvalueKind::ExtractField: {
            const auto& extraction = rvalue.extractFieldValue();
            if (extraction.source.kind() != mir::MirOperandKind::Constant) {
              visit(extraction.source.place(), 0, extraction.fieldIndex);
            }
            break;
          }
          case mir::MirRvalueKind::NominalAggregate:
            if (!aggregate_detail::isRuntimeEnumAggregate(rvalue.nominalAggregateValue())) {
              for (const auto& element : rvalue.nominalAggregateValue().elements) {
                operand(element.operand, 0);
              }
              break;
            }
            [[fallthrough]];
          case mir::MirRvalueKind::ArrayAggregate:
          case mir::MirRvalueKind::TupleAggregate:
            aggregate_detail::visitAggregateOperands(
                rvalue, [&](const mir::MirOperand& element, uint32_t operandOrdinal) {
                  operand(element, operandOrdinal);
                  return true;
                });
            break;
          case mir::MirRvalueKind::Discriminant:
            visit(rvalue.discriminantValue().source, 0);
            break;
          case mir::MirRvalueKind::Erase:
            operand(rvalue.eraseValue().source, 0);
            break;
          case mir::MirRvalueKind::ErrorUnion:
            operand(rvalue.errorUnionValue().payload, 0);
            break;
          case mir::MirRvalueKind::FunctionAddress:
            break;
        }
        if (assign.destination.projections().size() != 0) {
          visit(assign.destination, aggregate_detail::assignmentCommitOrdinal(rvalue));
        }
      }
    }
    const auto& end = block.terminator;
    const auto use = [&](const mir::MirOperand& value, uint32_t ordinal) {
      if (value.kind() == mir::MirOperandKind::Constant) return;
      const auto& place = value.place();
      if (!canTraceReference(place)) return;
      observe(
          ReferenceUse{block.id, static_cast<uint32_t>(block.statements.size()), place.local(),
                       zc::none, place.projections()},
          MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, ordinal},
          end.sourceSpan());
    };
    const auto arguments = [&](const auto& call, uint32_t first) {
      for (const auto& argument : call.arguments) { use(argument, first++); }
    };
    switch (end.kind()) {
      case mir::MirTerminatorKind::Return:
        ZC_IF_SOME(value, end.returnValue().value) { use(value, 0); }
        break;
      case mir::MirTerminatorKind::Call:
        arguments(end.callValue(), 0);
        break;
      case mir::MirTerminatorKind::IndirectCall:
        use(end.indirectCallValue().receiver, 0);
        arguments(end.indirectCallValue(), 1);
        break;
      case mir::MirTerminatorKind::CodePointerCall:
        use(end.codePointerCallValue().function, 0);
        arguments(end.codePointerCallValue(), 1);
        break;
      case mir::MirTerminatorKind::SwitchInt:
        use(end.switchIntValue().discriminant, 0);
        break;
      case mir::MirTerminatorKind::TaskSpawn:
        use(end.taskSpawnValue().argument, 0);
        break;
      case mir::MirTerminatorKind::TaskJoin:
        use(end.taskJoinValue().handle, 0);
        break;
      case mir::MirTerminatorKind::Goto:
      case mir::MirTerminatorKind::Unreachable:
        break;
    }
  }
}

zc::Vector<LoanUse> loanUses(const mir::MirFunction& function,
                             const BlockPredecessors& predecessors,
                             const checker::CheckerIdentityAuthority& identities,
                             const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  zc::Vector<LoanUse> result;
  visitReferenceUses(
      function, [&](ReferenceUse source, const MirEventKey& use, ir::CompactSpan span) {
        for (const auto& origin : reachingLoans(function, predecessors, source, identities,
                                                evidence, LoanTrace::Ancestry)) {
          result.add(LoanUse{origin, use, span});
        }
      });
  return result;
}

struct WalkPoint final {
  mir::MirBlockId block;
  uint32_t statement;
  bool ended;

  bool operator==(const WalkPoint&) const noexcept = default;
};

bool useAfterStorageEnd(const mir::MirFunction& function, const LoanFact& loan,
                        const MirEventKey& use) {
  const auto issue = loan.issue.location.point.beforeStatementValue();
  const auto& point = use.location.point;
  const bool statementUse = point.kind() == MirPointKind::BeforeStatement;
  const auto useBlock =
      statementUse ? point.beforeStatementValue().block : point.beforeTerminatorValue().block;
  const auto useOrdinal = statementUse ? point.beforeStatementValue().ordinal
                                       : function.blocks[useBlock.ordinal() - 1].statements.size();
  zc::Vector<WalkPoint> pending;
  zc::Vector<WalkPoint> visited;
  pending.add(WalkPoint{issue.block, issue.ordinal + 1, false});
  while (!pending.empty()) {
    auto here = pending.back();
    pending.removeLast();
    bool seen = false;
    for (const auto& existing : visited) {
      if (existing == here) {
        seen = true;
        break;
      }
    }
    if (seen) continue;
    visited.add(here);
    const auto& block = function.blocks[here.block.ordinal() - 1];
    bool hitsReissue = false;
    for (auto ordinal = here.statement; ordinal < block.statements.size(); ++ordinal) {
      if (here.block == useBlock && ordinal == useOrdinal && here.ended) return true;
      if (here.block == issue.block && ordinal == issue.ordinal) {
        hitsReissue = true;
        break;
      }
      const auto& statement = block.statements[ordinal];
      if (statement.kind() == mir::MirStatementKind::StorageDead &&
          statement.storageLocal() == loan.source.place.local()) {
        here.ended = true;
      }
    }
    if (hitsReissue) continue;
    if (here.block == useBlock && !statementUse && here.ended) return true;
    mir::forEachMirSuccessor(block.terminator, [&](mir::MirBlockId next) {
      pending.add(WalkPoint{next, 0, here.ended});
      return true;
    });
  }
  return false;
}

bool appendBorrowEscapeFailure(const mir::VerifiedBuiltMir& builtMir, const mir::MirFunction& body,
                               const LoanFact& loan, const MirEventKey& use, ir::CompactSpan span,
                               zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal) {
  const auto origin = sourceForEvent(body, loan.issue);
  if (origin == zc::none) return false;
  zc::Vector<EscapeFailureCause> causes;
  causes.add(
      EscapeFailureCause{loan.issue, builtMir.sourceFiles().expand(ZC_ASSERT_NONNULL(origin))});
  failures.add(
      BorrowDoesNotLiveLongEnoughFailure{body.owner, use, builtMir.sourceFiles().expand(span),
                                         MovePathKey{loan.source.owner, loan.source.place.clone()},
                                         traversalOrdinal++, zc::mv(causes)});
  return true;
}

bool returnsReferenceSlot(const mir::MirFunction& body, const MirEventKey& use) {
  const auto& point = use.location.point;
  if (point.kind() != MirPointKind::BeforeTerminator) return false;
  const auto& block = body.blocks[point.beforeTerminatorValue().block.ordinal() - 1];
  if (block.terminator.kind() != mir::MirTerminatorKind::Return) return false;
  ZC_IF_SOME(result, block.terminator.returnValue().value) {
    return result.kind() != mir::MirOperandKind::Constant &&
           result.place().projections().size() == 0;
  }
  return false;
}

bool appendStorageEscapes(const mir::VerifiedBuiltMir& builtMir, const mir::MirFunction& body,
                          zc::ArrayPtr<const LoanFact> loans, zc::ArrayPtr<const LoanUse> uses,
                          zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal) {
  for (const auto& loan : loans) {
    if (loan.owner != body.owner) continue;
    const auto& source = loan.source.place;
    if (source.projections().size() != 0 &&
        source.projections()[0].kind() == mir::MirProjectionKind::Dereference) {
      continue;
    }
    bool endsStorage = false;
    for (const auto& block : body.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() == mir::MirStatementKind::StorageDead &&
            statement.storageLocal() == source.local()) {
          endsStorage = true;
          break;
        }
      }
    }
    if (!endsStorage) continue;
    for (const auto& use : uses) {
      // The return analysis already covers bare reference transfers. A
      // projected return operand still needs its storage lifetime checked.
      if (use.issue != loan.issue || returnsReferenceSlot(body, use.use) ||
          !useAfterStorageEnd(body, loan, use.use)) {
        continue;
      }
      if (!appendBorrowEscapeFailure(builtMir, body, loan, use.use, use.sourceSpan, failures,
                                     traversalOrdinal)) {
        return false;
      }
    }
  }
  return true;
}

bool escapeFailures(const mir::VerifiedBuiltMir& builtMir, const VerifiedLoanFacts& loans,
                    const checker::CheckerIdentityAuthority& identities,
                    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
                    zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal) {
  if (loans.loans().size() == 0) return true;
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    bool hasLoan = false;
    for (const auto& loan : loans.loans()) {
      if (loan.owner == function.owner) {
        hasLoan = true;
        break;
      }
    }
    if (!hasLoan) continue;
    const auto predecessors = predecessorsOf(function);
    const auto uses = loanUses(function, predecessors, identities, evidence);
    if (!appendStorageEscapes(builtMir, function, loans.loans(), uses.asPtr(), failures,
                              traversalOrdinal)) {
      return false;
    }

    for (const auto& block : function.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::Return) continue;
      const MirEventKey returned{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                 0};
      ZC_IF_SOME(result, block.terminator.returnValue().value) {
        if (result.kind() == mir::MirOperandKind::Constant ||
            result.place().projections().size() != 0) {
          continue;
        }
        const auto origins =
            reachingLoans(function, predecessors,
                          ReferenceUse{block.id, static_cast<uint32_t>(block.statements.size()),
                                       result.place().local()},
                          identities, evidence, LoanTrace::Origin);
        for (const auto& origin : origins) {
          for (const auto& loan : loans.loans()) {
            if (loan.issue != origin) continue;
            if (!appendBorrowEscapeFailure(builtMir, function, loan, returned,
                                           block.terminator.sourceSpan(), failures,
                                           traversalOrdinal)) {
              return false;
            }
          }
        }
      }
    }
  }
  return true;
}

struct ResolvedAccess final {
  mir::MirPlace place;
  zc::Vector<MirEventKey> throughLoans;
};

bool containsLoan(zc::ArrayPtr<const MirEventKey> keys, const MirEventKey& issue) {
  for (const auto& key : keys) {
    if (key == issue) return true;
  }
  return false;
}

bool eventReaches(const mir::MirFunction& function, const MirEventKey& from,
                  const MirEventKey& to) {
  const auto start = eventPosition(function, from.location.point);
  const auto end = eventPosition(function, to.location.point);
  if (start == zc::none || end == zc::none) return false;
  const auto& first = ZC_ASSERT_NONNULL(start);
  const auto& last = ZC_ASSERT_NONNULL(end);
  if (first.blockIndex == last.blockIndex) return !beforeInFunction(function, to, from);
  auto visited = zc::heapArray<bool>(function.blocks.size());
  for (auto& seen : visited) { seen = false; }
  zc::Vector<uint32_t> pending;
  pending.add(first.blockIndex);
  visited[first.blockIndex] = true;
  while (!pending.empty()) {
    const auto index = pending.back();
    pending.removeLast();
    if (index == last.blockIndex) return true;
    mir::forEachMirSuccessor(function.blocks[index].terminator, [&](mir::MirBlockId next) {
      const auto successor = next.ordinal() - 1;
      if (!visited[successor]) {
        visited[successor] = true;
        pending.add(successor);
      }
      return true;
    });
  }
  return false;
}

class LoanAccesses final {
public:
  LoanAccesses(const mir::MirFunction& body, zc::ArrayPtr<const LoanFact> loans,
               const checker::CheckerIdentityAuthority& identities,
               const interface::borrow_evidence::VerifiedBorrowEvidence& evidence)
      : body(body),
        loans(loans),
        identities(identities),
        evidence(evidence),
        predecessors(predecessorsOf(body)),
        uses(loanUses(body, predecessors, identities, evidence)) {}

  zc::Vector<ResolvedAccess> resolve(const mir::MirPlace& place, ReferenceUse site,
                                     zc::ArrayPtr<const MirEventKey> throughLoans = {}) const {
    zc::Vector<ResolvedAccess> resolved;
    if (place.projections().size() != 0 &&
        place.projections()[0].kind() == mir::MirProjectionKind::Dereference) {
      for (const auto& issue :
           reachingLoans(body, predecessors, site, identities, evidence, LoanTrace::Immediate)) {
        if (containsLoan(throughLoans, issue)) continue;
        for (const auto& loan : loans) {
          if (loan.issue != issue ||
              loan.source.place.resultType() != place.projections()[0].resultType()) {
            continue;
          }
          const auto& point = issue.location.point.beforeStatementValue();
          zc::Vector<MirEventKey> path;
          path.addAll(throughLoans);
          path.add(issue);
          auto sources =
              resolve(loan.source.place,
                      ReferenceUse{point.block, point.ordinal, loan.source.place.local()}, path);
          for (auto& source : sources) {
            zc::Vector<mir::MirProjection> projections;
            for (const auto& projection : source.place.projections()) {
              projections.add(projection.clone());
            }
            for (size_t index = 1; index < place.projections().size(); ++index) {
              projections.add(place.projections()[index].clone());
            }
            resolved.add(ResolvedAccess{mir::MirPlace(source.place.local(), source.place.rootType(),
                                                      zc::mv(projections), place.resultType()),
                                        zc::mv(source.throughLoans)});
          }
        }
      }
    }
    if (resolved.empty()) {
      zc::Vector<MirEventKey> path;
      path.addAll(throughLoans);
      resolved.add(ResolvedAccess{place.clone(), zc::mv(path)});
    }
    return resolved;
  }

  bool conflicts(const LoanFact& loan, zc::ArrayPtr<const ResolvedAccess> requested) const {
    const auto& point = loan.issue.location.point.beforeStatementValue();
    const auto sources = resolve(
        loan.source.place, ReferenceUse{point.block, point.ordinal, loan.source.place.local()});
    for (const auto& access : requested) {
      if (containsLoan(access.throughLoans.asPtr(), loan.issue)) continue;
      for (const auto& source : sources) {
        if (placesConflict(access.place, source.place)) return true;
      }
    }
    return false;
  }

  bool activeAt(const LoanFact& loan, const MirEventKey& event) const {
    const auto activation = activationEvent(body, loan);
    if (activation == zc::none || !eventReaches(body, ZC_ASSERT_NONNULL(activation), event)) {
      return false;
    }
    for (const auto& use : uses) {
      if (use.issue == loan.issue && eventReaches(body, event, use.use)) return true;
    }
    return false;
  }

private:
  const mir::MirFunction& body;
  zc::ArrayPtr<const LoanFact> loans;
  const checker::CheckerIdentityAuthority& identities;
  const interface::borrow_evidence::VerifiedBorrowEvidence& evidence;
  BlockPredecessors predecessors;
  zc::Vector<LoanUse> uses;
};

/// \brief Rejects borrow creation and write access that conflicts with a live loan.
void borrowConflictFailures(const mir::VerifiedBuiltMir& builtMir,
                            const VerifiedOwnershipEventOverlay& overlay,
                            const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
                            const checker::CheckerIdentityAuthority& identities,
                            const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
                            zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function) ||
        overlayFor(overlay, function.owner) == zc::none)
      continue;
    bool hasLoan = false;
    for (const auto& loan : loans.loans()) {
      if (loan.owner == function.owner) {
        hasLoan = true;
        break;
      }
    }
    if (!hasLoan) continue;
    const LoanAccesses accesses(function, loans.loans(), identities, evidence);
    const auto inspect = [&](const mir::MirPlace& place, bool exclusive, const MirEventKey& event,
                             ReferenceUse site) {
      const auto requested = accesses.resolve(place, site);
      zc::Vector<LoanFailureCause> causes;
      for (const auto& loan : loans.loans()) {
        if (loan.owner != function.owner ||
            (!exclusive && loan.kind != mir::MirBorrowKind::Mutable) ||
            !accesses.activeAt(loan, event) || !accesses.conflicts(loan, requested.asPtr())) {
          continue;
        }
        ZC_IF_SOME(span, sourceForEvent(function, loan.issue)) {
          causes.add(LoanFailureCause{LoanKey{loan.issue},
                                      MovePathKey{loan.source.owner, loan.source.place.clone()},
                                      loan.issue, builtMir.sourceFiles().expand(span)});
        }
      }
      if (causes.empty()) return;
      auto path = findMovePath(movePaths, function.owner, place);
      const auto span = sourceForEvent(function, event);
      if (path == zc::none || span == zc::none) return;
      auto key = zc::mv(ZC_ASSERT_NONNULL(path));
      auto source = builtMir.sourceFiles().expand(ZC_ASSERT_NONNULL(span));
      if (exclusive) {
        failures.add(MutableBorrowConflictFailure{function.owner, event, zc::mv(source),
                                                  zc::mv(key), traversalOrdinal++, zc::mv(causes)});
      } else {
        failures.add(SharedBorrowConflictFailure{function.owner, event, zc::mv(source), zc::mv(key),
                                                 traversalOrdinal++, zc::mv(causes)});
      }
    };
    for (const auto& block : function.blocks) {
      for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
        const auto& statement = block.statements[ordinal];
        const MirLocation location{function.owner, MirPoint::beforeStatement(block.id, ordinal)};
        if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
          const auto& borrow = statement.borrowCreationValue();
          inspect(borrow.source, borrow.kind == mir::MirBorrowKind::Mutable,
                  MirEventKey{location, 1}, ReferenceUse{block.id, ordinal, borrow.source.local()});
        } else if (statement.kind() == mir::MirStatementKind::Assign) {
          const auto& assignment = statement.assignmentValue();
          const auto writeOrdinal = aggregate_detail::assignmentCommitOrdinal(assignment.value);
          inspect(assignment.destination, true, MirEventKey{location, writeOrdinal},
                  ReferenceUse{block.id, ordinal, assignment.destination.local()});
        }
      }
    }
  }
}

/// \brief Emits MoveOutOfBorrowFailure for Move operands whose place carries an active loan.
void moveOutOfBorrowFailures(const mir::VerifiedBuiltMir& builtMir,
                             const VerifiedOwnershipEventOverlay& overlay,
                             const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
                             zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    auto functionOverlay = overlayFor(overlay, function.owner);
    if (functionOverlay == zc::none) continue;
    for (const auto& block : function.blocks) {
      for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
        const auto& statement = block.statements[ordinal];
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& assignment = statement.assignmentValue();
        if (assignment.value.kind() != mir::MirRvalueKind::Use) continue;
        const auto& operand = assignment.value.useValue().operand;
        if (operand.kind() != mir::MirOperandKind::Move) continue;
        const MirEventKey moveEvent{
            MirLocation{function.owner, MirPoint::beforeStatement(block.id, ordinal)}, 0};
        zc::Vector<LoanFailureCause> causes;
        for (const auto& loan : loans.loans()) {
          if (loan.owner != function.owner) continue;
          if (!loanActiveAt(function, loan, moveEvent)) continue;
          if (!placesConflict(operand.place(), loan.source.place)) continue;
          auto loanSpan = sourceForEvent(function, loan.issue);
          if (loanSpan == zc::none) continue;
          ZC_IF_SOME(spanValue, loanSpan) {
            causes.add(LoanFailureCause{LoanKey{loan.issue},
                                        MovePathKey{loan.source.owner, loan.source.place.clone()},
                                        loan.issue, builtMir.sourceFiles().expand(spanValue)});
          }
        }
        if (causes.size() == 0) continue;
        auto movePath = findMovePath(movePaths, function.owner, operand.place());
        if (movePath == zc::none) continue;
        auto moveSpan = sourceForEvent(function, moveEvent);
        if (moveSpan == zc::none) continue;
        ZC_IF_SOME(pathValue, movePath) {
          ZC_IF_SOME(spanValue, moveSpan) {
            failures.add(MoveOutOfBorrowFailure{
                function.owner, moveEvent, builtMir.sourceFiles().expand(spanValue),
                MovePathKey{pathValue.owner, pathValue.place.clone()}, traversalOrdinal++,
                zc::mv(causes)});
          }
        }
      }
      if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
        const auto& ret = block.terminator.returnValue();
        if (ret.value == zc::none) continue;
        ZC_IF_SOME(value, ret.value) {
          if (value.kind() != mir::MirOperandKind::Move) continue;
          const MirEventKey moveEvent{
              MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
          zc::Vector<LoanFailureCause> causes;
          for (const auto& loan : loans.loans()) {
            if (loan.owner != function.owner) continue;
            if (!loanActiveAt(function, loan, moveEvent)) continue;
            if (!placesConflict(value.place(), loan.source.place)) continue;
            auto loanSpan = sourceForEvent(function, loan.issue);
            if (loanSpan == zc::none) continue;
            ZC_IF_SOME(spanValue, loanSpan) {
              causes.add(LoanFailureCause{LoanKey{loan.issue},
                                          MovePathKey{loan.source.owner, loan.source.place.clone()},
                                          loan.issue, builtMir.sourceFiles().expand(spanValue)});
            }
          }
          if (causes.size() == 0) continue;
          auto movePath = findMovePath(movePaths, function.owner, value.place());
          if (movePath == zc::none) continue;
          auto moveSpan = sourceForEvent(function, moveEvent);
          if (moveSpan == zc::none) continue;
          ZC_IF_SOME(pathValue, movePath) {
            ZC_IF_SOME(spanValue, moveSpan) {
              failures.add(MoveOutOfBorrowFailure{
                  function.owner, moveEvent, builtMir.sourceFiles().expand(spanValue),
                  MovePathKey{pathValue.owner, pathValue.place.clone()}, traversalOrdinal++,
                  zc::mv(causes)});
            }
          }
        }
      }
      if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
        const auto& discriminant = block.terminator.switchIntValue().discriminant;
        if (discriminant.kind() == mir::MirOperandKind::Move) {
          const MirEventKey moveEvent{
              MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
          zc::Vector<LoanFailureCause> causes;
          for (const auto& loan : loans.loans()) {
            if (loan.owner != function.owner) continue;
            if (!loanActiveAt(function, loan, moveEvent)) continue;
            if (!placesConflict(discriminant.place(), loan.source.place)) continue;
            auto loanSpan = sourceForEvent(function, loan.issue);
            if (loanSpan == zc::none) continue;
            ZC_IF_SOME(spanValue, loanSpan) {
              causes.add(LoanFailureCause{LoanKey{loan.issue},
                                          MovePathKey{loan.source.owner, loan.source.place.clone()},
                                          loan.issue, builtMir.sourceFiles().expand(spanValue)});
            }
          }
          if (causes.size() != 0) {
            auto movePath = findMovePath(movePaths, function.owner, discriminant.place());
            if (movePath != zc::none) {
              auto moveSpan = sourceForEvent(function, moveEvent);
              if (moveSpan != zc::none) {
                ZC_IF_SOME(pathValue, movePath) {
                  ZC_IF_SOME(spanValue, moveSpan) {
                    failures.add(MoveOutOfBorrowFailure{
                        function.owner, moveEvent, builtMir.sourceFiles().expand(spanValue),
                        MovePathKey{pathValue.owner, pathValue.place.clone()}, traversalOrdinal++,
                        zc::mv(causes)});
                  }
                }
              }
            }
          }
        }
      }
      if (block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
        // The join handle Move is the single Linear consumption; an active
        // loan on its place is a move-out-of-borrow failure, same as a Move
        // on a Return or SwitchInt terminator.
        const auto& handle = block.terminator.taskJoinValue().handle;
        if (handle.kind() == mir::MirOperandKind::Move) {
          const MirEventKey moveEvent{
              MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
          zc::Vector<LoanFailureCause> causes;
          for (const auto& loan : loans.loans()) {
            if (loan.owner != function.owner) continue;
            if (!loanActiveAt(function, loan, moveEvent)) continue;
            if (!placesConflict(handle.place(), loan.source.place)) continue;
            auto loanSpan = sourceForEvent(function, loan.issue);
            if (loanSpan == zc::none) continue;
            ZC_IF_SOME(spanValue, loanSpan) {
              causes.add(LoanFailureCause{LoanKey{loan.issue},
                                          MovePathKey{loan.source.owner, loan.source.place.clone()},
                                          loan.issue, builtMir.sourceFiles().expand(spanValue)});
            }
          }
          if (causes.size() != 0) {
            auto movePath = findMovePath(movePaths, function.owner, handle.place());
            if (movePath != zc::none) {
              auto moveSpan = sourceForEvent(function, moveEvent);
              if (moveSpan != zc::none) {
                ZC_IF_SOME(pathValue, movePath) {
                  ZC_IF_SOME(spanValue, moveSpan) {
                    failures.add(MoveOutOfBorrowFailure{
                        function.owner, moveEvent, builtMir.sourceFiles().expand(spanValue),
                        MovePathKey{pathValue.owner, pathValue.place.clone()}, traversalOrdinal++,
                        zc::mv(causes)});
                  }
                }
              }
            }
          }
        }
      }
    }
  }
}

zc::Maybe<zc::Vector<SourceFailure>> borrowSourceFailures(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  // eventPosition and beforeInFunction compute program order as (blockIndex,
  // localIndex), a linear block-order assumption that is not branch-aware. The
  // admitted subset admits branches, so this ordering is only sound for the
  // current single-path production MIR; branch-aware ordering is tracked
  // separately.
  if (!allFunctionsAdmitted(builtMir)) { return zc::none; }
  zc::Vector<SourceFailure> failures;
  uint32_t traversalOrdinal = 0;
  if (!escapeFailures(builtMir, loans, identities, evidence, failures, traversalOrdinal)) {
    return zc::none;
  }
  borrowConflictFailures(builtMir, overlay, movePaths, loans, identities, evidence, failures,
                         traversalOrdinal);
  moveOutOfBorrowFailures(builtMir, overlay, movePaths, loans, failures, traversalOrdinal);
  return failures;
}

}  // namespace

BorrowSourceVerificationResult BorrowSourceVerifier::verify(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
    const VerifiedReferenceDefinitions& references) {
  if (movePaths.semanticContext() != builtMir.semanticContext() ||
      movePaths.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      movePaths.module() != builtMir.module() ||
      movePaths.builtRevision().digest() != builtMir.revision().digest() ||
      movePaths.overlayRevision() != overlay.revision() ||
      loans.semanticContext() != builtMir.semanticContext() ||
      loans.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      loans.module() != builtMir.module() ||
      loans.builtRevision().digest() != builtMir.revision().digest() ||
      loans.overlayRevision() != overlay.revision() ||
      references.semanticContext() != builtMir.semanticContext() ||
      references.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      references.module() != builtMir.module() ||
      references.builtRevision().digest() != builtMir.revision().digest() ||
      references.overlayRevision() != overlay.revision() ||
      overlay.semanticContext() != builtMir.semanticContext() ||
      overlay.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      overlay.module() != builtMir.module() ||
      overlay.builtRevision().digest() != builtMir.revision().digest()) {
    const auto identities = builtMir.retainIdentityAuthority();
    return reject(builtMir, identities, ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  if (!allFunctionsAdmitted(builtMir)) {
    const auto identities = builtMir.retainIdentityAuthority();
    return reject(builtMir, identities, ir::IrFailureKind::InvalidControlFlow, 2);
  }
  const auto identities = builtMir.retainIdentityAuthority();
  const auto evidence = builtMir.borrowEvidence();
  if (!evidence.isResolved()) {
    return reject(builtMir, identities, ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  auto failures =
      borrowSourceFailures(builtMir, overlay, movePaths, loans, identities, evidence.evidence());
  if (failures == zc::none) {
    return reject(builtMir, identities, ir::IrFailureKind::InvalidOwnershipProof, 0);
  }
  ZC_IF_SOME(values, failures) {
    auto suppressed = SourceSuppression::suppress(zc::mv(values));
    auto deduplicated = SourceFailureOrdering::deduplicate(zc::mv(suppressed));
    auto sorted = ir::SortedSourceFailureFacts<SourceFailure, SourceFailureOrdering>::from(
        zc::mv(deduplicated));
    ZC_IF_SOME(value, sorted) {
      return BorrowSourceVerificationResult::sourceRejected(zc::mv(value));
    }
  }
  return BorrowSourceVerificationResult::verified(BorrowSourceAccepted{});
}

BorrowSourceVerificationResult BorrowSourceVerifier::reject(
    const mir::VerifiedBuiltMir& builtMir, const checker::CheckerIdentityAuthority& identities,
    ir::IrFailureKind kind, uint32_t ordinal) {
  auto rejected = rejectInvariant<BorrowSourceAccepted>(builtMir, identities, kind, ordinal);
  if (rejected.isIdentityInvariantRejected()) {
    return BorrowSourceVerificationResult::identityInvariantRejected(
        zc::mv(rejected).takeIdentityFailures());
  }
  if (rejected.isIrInvariantRejected()) {
    return BorrowSourceVerificationResult::irInvariantRejected(
        zc::mv(rejected).takeInvariantFailures());
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::ownership::facts
