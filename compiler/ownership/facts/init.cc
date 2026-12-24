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

#include "compiler/ownership/facts/init.h"

#include "compiler/basic/sort.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/flow-subset.h"
#include "compiler/ownership/facts/init-internal.h"

namespace zomlang::compiler::ownership::facts {

namespace detail {

zc::Maybe<const FunctionEventOverlay&> overlayFor(const VerifiedOwnershipEventOverlay& overlay,
                                                  identity::DefId owner) {
  for (const auto& function : overlay.functions()) {
    if (function.owner == owner) return function;
  }
  return zc::none;
}

MirEventKey cloneEvent(const MirEventKey& event) {
  return eventAt(event.location.owner, MirPoint(event.location.point), event.operandOrdinal);
}

MovePathKey rootKey(identity::DefId owner, const mir::MirLocalDeclaration& local) {
  zc::Vector<mir::MirProjection> projections;
  return MovePathKey{owner, mir::MirPlace(local.id, local.type, zc::mv(projections), local.type)};
}

bool canStartStorage(const MovePathFunction& paths, const MovePathKey& root,
                     const zc::Vector<InitializationPathState>& states) {
  for (size_t index = 0; index < paths.facts.size(); ++index) {
    if (isPathWithin(root.place, paths.facts[index].key.place) &&
        states[index].state != InitializationState::dead()) {
      return false;
    }
  }
  return true;
}

bool canEndStorage(const MovePathFunction& paths, const MovePathKey& root,
                   const zc::Vector<InitializationPathState>& states) {
  for (size_t index = 0; index < paths.facts.size(); ++index) {
    if (!isPathWithin(root.place, paths.facts[index].key.place)) continue;
    if (states[index].state != InitializationState::uninitialized() &&
        !(states[index].state.storageLive && states[index].state.mayBeInitialized)) {
      return false;
    }
  }
  return true;
}

}  // namespace detail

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
  ZC_IREQUIRE(fallback != zc::none, "Initialization failure fallback must be legal");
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

bool hasInitializationPlan(const FunctionEventOverlay& overlay, const MirEventKey& initialization,
                           const mir::MirPlace& root) {
  bool found = false;
  for (const auto& plan : overlay.logicalDropPlans) {
    if (plan.initialization != initialization) continue;
    if (found || !detail::samePlace(plan.root, root)) return false;
    found = true;
  }
  return found;
}

bool hasCompleteInitializationPlans(const mir::MirFunction& function,
                                    const FunctionEventOverlay& overlay) {
  size_t expectedPlans = 0;
  for (const auto& plan : overlay.logicalDropPlans) {
    if (plan.initialization.location.point.kind() != MirPointKind::Entry) continue;
    const auto ordinal = plan.initialization.operandOrdinal;
    if (ordinal >= function.locals.size()) return false;
    const auto& parameter = function.locals[ordinal];
    if (parameter.kind != mir::MirLocalKind::Parameter || plan.root.local() != parameter.id ||
        plan.root.projections().size() != 0 || plan.components.empty()) {
      return false;
    }
    ++expectedPlans;
  }
  for (const auto& block : function.blocks) {
    for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
      const auto& statement = block.statements[ordinal];
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& rvalue = statement.assignmentValue().value;
      const auto rvalueKind = rvalue.kind();
      if (rvalueKind != mir::MirRvalueKind::Use && rvalueKind != mir::MirRvalueKind::PointerCast &&
          !aggregate_detail::isClosureEnvironmentAssignment(rvalue) &&
          rvalueKind != mir::MirRvalueKind::NominalAggregate &&
          rvalueKind != mir::MirRvalueKind::TupleAggregate &&
          rvalueKind != mir::MirRvalueKind::ArrayAggregate &&
          rvalueKind != mir::MirRvalueKind::Comparison &&
          rvalueKind != mir::MirRvalueKind::Arithmetic &&
          rvalueKind != mir::MirRvalueKind::FunctionAddress &&
          rvalueKind != mir::MirRvalueKind::ErrorUnion && rvalueKind != mir::MirRvalueKind::Erase) {
        continue;
      }
      ++expectedPlans;
      const MirEventKey initialization{
          MirLocation{function.owner, MirPoint::beforeStatement(block.id, ordinal)},
          aggregate_detail::assignmentCommitOrdinal(rvalue)};
      if (!hasInitializationPlan(overlay, initialization,
                                 statement.assignmentValue().destination)) {
        return false;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
      ++expectedPlans;
      const auto& call = block.terminator.callValue();
      const MirEventKey initialization{
          MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
      if (!hasInitializationPlan(overlay, initialization, call.destination)) return false;
    } else if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
      ++expectedPlans;
      const auto& call = block.terminator.indirectCallValue();
      const MirEventKey initialization{
          MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
      if (!hasInitializationPlan(overlay, initialization, call.destination)) return false;
    } else if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
      ++expectedPlans;
      const auto& call = block.terminator.codePointerCallValue();
      const MirEventKey initialization{
          MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
      if (!hasInitializationPlan(overlay, initialization, call.destination)) return false;
    } else if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
      ++expectedPlans;
      const auto& spawn = block.terminator.taskSpawnValue();
      const MirEventKey initialization{
          MirLocation{function.owner, MirPoint::edge(block.id, 0, spawn.normalTarget)}, 0};
      if (!hasInitializationPlan(overlay, initialization, spawn.destination)) return false;
    } else if (block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
      ++expectedPlans;
      const auto& join = block.terminator.taskJoinValue();
      const MirEventKey initialization{
          MirLocation{function.owner, MirPoint::edge(block.id, 0, join.normalTarget)}, 0};
      if (!hasInitializationPlan(overlay, initialization, join.destination)) return false;
    }
  }
  return overlay.logicalDropPlans.size() == expectedPlans;
}

}  // namespace

namespace detail {

/// \brief Runs one block's forward transfer from `states` (its entry state),
/// mutating `states` into the block exit state.
///
/// When `facts` is present, initialization facts are appended at every point
/// (entry emission pass); otherwise, the block is transferred silently (the
/// convergence fixpoint). The two modes share one body so the emitted facts of
/// an acyclic function are identical to a single topological pass.
bool transferBlock(const mir::MirFunction& function, const MovePathFunction& paths,
                   const mir::MirBasicBlock& block, zc::Vector<InitializationPathState>& states,
                   zc::Maybe<zc::Vector<InitializationFact>&> facts) {
  for (size_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
    if (facts != zc::none &&
        !appendFacts(ZC_ASSERT_NONNULL(facts),
                     MirPoint::beforeStatement(block.id, static_cast<uint32_t>(ordinal)), function,
                     paths, states.asPtr())) {
      return false;
    }
    if (!applyStatement(function, paths, block.statements[ordinal], block.id,
                        static_cast<uint32_t>(ordinal), states)) {
      return false;
    }
    if (facts != zc::none &&
        !appendFacts(ZC_ASSERT_NONNULL(facts),
                     MirPoint::afterStatement(block.id, static_cast<uint32_t>(ordinal)), function,
                     paths, states.asPtr())) {
      return false;
    }
  }
  if (facts != zc::none &&
      !appendFacts(ZC_ASSERT_NONNULL(facts), MirPoint::beforeTerminator(block.id), function, paths,
                   states.asPtr())) {
    return false;
  }
  const auto& end = block.terminator;
  const auto consume = [&](const mir::MirOperand& value, uint32_t ordinal) {
    return applyOperand(function, paths, value,
                        eventAt(function.owner, MirPoint::beforeTerminator(block.id), ordinal),
                        states);
  };
  if (!aggregate_detail::visitTerminatorOperands(end, consume)) return false;
  const auto emit = [&](MirPoint point) {
    return facts == zc::none ||
           appendFacts(ZC_ASSERT_NONNULL(facts), point, function, paths, states.asPtr());
  };
  const auto commit = [&](const auto& call) {
    return initialize(function, paths, call.destination, states, true) &&
           emit(MirPoint::edge(block.id, 0, call.normalTarget));
  };
  switch (end.kind()) {
    case mir::MirTerminatorKind::Return:
      return emit(MirPoint::exit(block.id, MirExitKind::Return));
    case mir::MirTerminatorKind::Unreachable:
      return emit(MirPoint::exit(block.id, MirExitKind::Unreachable));
    case mir::MirTerminatorKind::Goto:
      return emit(MirPoint::edge(block.id, 0, end.gotoValue().target));
    case mir::MirTerminatorKind::SwitchInt: {
      const auto& branch = end.switchIntValue();
      uint32_t ordinal = 0;
      for (const auto& arm : branch.arms) {
        if (!emit(MirPoint::edge(block.id, ordinal++, arm.target))) return false;
      }
      return emit(MirPoint::edge(block.id, ordinal, branch.defaultTarget));
    }
    case mir::MirTerminatorKind::Call: {
      const auto& call = end.callValue();
      // The leading argument's borrow checks availability. The call transfers
      // the environment after all explicit arguments have been evaluated.
      ZC_IF_SOME(environment, aggregate_detail::consumedEnvironmentPlace(function, call)) {
        if (!consume(mir::MirOperand::move(zc::mv(environment)),
                     static_cast<uint32_t>(call.arguments.size()))) {
          return false;
        }
      }
      return commit(call);
    }
    case mir::MirTerminatorKind::IndirectCall:
      return commit(end.indirectCallValue());
    case mir::MirTerminatorKind::CodePointerCall:
      return commit(end.codePointerCallValue());
    case mir::MirTerminatorKind::TaskSpawn:
      return commit(end.taskSpawnValue());
    case mir::MirTerminatorKind::TaskJoin:
      return commit(end.taskJoinValue());
  }
  return false;
}

}  // namespace detail

namespace {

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
    case mir::MirProjectionKind::PositionalField: {
      const auto& l = left.positionalFieldValue();
      const auto& r = right.positionalFieldValue();
      if (l.index != r.index) return l.index < r.index;
      return l.variant < r.variant;
    }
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

size_t analyzedFunctionCount(const mir::VerifiedBuiltMir& builtMir) {
  size_t count = 0;
  for (const auto& function : builtMir.functions()) {
    if (mir::isOwnershipAnalyzedFunction(function)) ++count;
  }
  return count;
}

bool inputsMatch(const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay, const VerifiedFlow& flow,
                 const VerifiedMovePaths& movePaths) {
  const size_t analyzedCount = analyzedFunctionCount(builtMir);
  if (overlay.semanticContext() != builtMir.semanticContext() ||
      overlay.module() != builtMir.module() ||
      overlay.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      overlay.builtRevision().digest() != builtMir.revision().digest() ||
      flow.semanticContext() != builtMir.semanticContext() || flow.module() != builtMir.module() ||
      flow.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      flow.builtRevision().digest() != builtMir.revision().digest() ||
      flow.overlayRevision() != overlay.revision() || flow.functions().size() != analyzedCount ||
      movePaths.semanticContext() != builtMir.semanticContext() ||
      movePaths.module() != builtMir.module() ||
      movePaths.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      movePaths.builtRevision().digest() != builtMir.revision().digest() ||
      movePaths.overlayRevision() != overlay.revision() ||
      movePaths.functions().size() != analyzedCount) {
    return false;
  }
  return true;
}

bool allFunctionsAdmitted(const mir::VerifiedBuiltMir& builtMir) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    if (!isAdmittedFlowSubset(function)) return false;
  }
  return true;
}

bool hasFlowPoint(const FlowFunction& flow, const MirPoint& point) {
  for (const auto& candidate : flow.points) {
    if (candidate.kind() != PointKind::Cfg || candidate.cfgValue().point != point) { continue; }
    return true;
  }
  return false;
}

bool factsUseFlow(const InitializationFunction& facts, const FlowFunction& flow) {
  if (facts.owner != flow.owner) return false;
  for (const auto& fact : facts.facts) {
    if (!hasFlowPoint(flow, fact.point)) return false;
  }
  return true;
}

bool validInputs(const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay, const VerifiedFlow& flow,
                 const VerifiedMovePaths& movePaths) {
  if (!inputsMatch(builtMir, overlay, flow, movePaths)) { return false; }
  if (overlay.functions().size() != analyzedFunctionCount(builtMir)) { return false; }
  size_t analyzedIndex = 0;
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    const auto& paths = movePaths.functions()[analyzedIndex];
    const auto& flowFunction = flow.functions()[analyzedIndex];
    ++analyzedIndex;
    if (paths.owner != function.owner || flowFunction.owner != function.owner) { return false; }
    for (size_t local = 0; local < function.locals.size(); ++local) {
      const auto root = detail::rootKey(function.owner, function.locals[local]);
      bool found = false;
      for (const auto& fact : paths.facts) {
        if (fact.parent != zc::none || fact.key.owner != function.owner ||
            !detail::samePlace(fact.key.place, root.place)) {
          continue;
        }
        if (found || !detail::validLocalPlace(function, fact.key.place)) { return false; }
        found = true;
      }
      if (!found) { return false; }
    }
    for (const auto& fact : paths.facts) {
      if (fact.key.owner != function.owner || !detail::validLocalPlace(function, fact.key.place)) {
        return false;
      }
    }
    auto functionOverlay = detail::overlayFor(overlay, function.owner);
    if (functionOverlay == zc::none) { return false; }
    ZC_IF_SOME(value, functionOverlay) {
      if (!hasCompleteInitializationPlans(function, value)) { return false; }
    }
  }
  return true;
}

bool hasRole(const MirEventSlot& slot, EventRole role) {
  for (const auto candidate : slot.roles) {
    if (candidate == role) return true;
  }
  return false;
}

bool hasOperandRead(const FunctionEventOverlay& overlay, const MirEventKey& event) {
  for (const auto& slot : overlay.slots) {
    if (slot.key == event) {
      return slot.stage == EventStage::Source && hasRole(slot, EventRole::OperandRead);
    }
  }
  return false;
}

bool hasDestinationWrite(const FunctionEventOverlay& overlay, const MirEventKey& event) {
  for (const auto& slot : overlay.slots) {
    if (slot.key == event) {
      return slot.stage == EventStage::Commit && hasRole(slot, EventRole::DestinationWrite);
    }
  }
  return false;
}

}  // namespace

bool detail::validSourceSlot(const FunctionEventOverlay& overlay, const MirEventKey& primary,
                             EventRole use) {
  if (use == EventRole::DestinationWrite) {
    if (!hasDestinationWrite(overlay, primary)) return false;
  } else {
    if (!hasOperandRead(overlay, primary)) return false;
  }
  return true;
}

namespace {

zc::Maybe<zc::Vector<InitializationFunction>> derive(const mir::VerifiedBuiltMir& builtMir,
                                                     const VerifiedOwnershipEventOverlay& overlay,
                                                     const VerifiedFlow& flow,
                                                     const VerifiedMovePaths& movePaths) {
  if (!validInputs(builtMir, overlay, flow, movePaths)) { return zc::none; }
  zc::Vector<InitializationFunction> functions;
  size_t analyzedIndex = 0;
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    const auto& flowFunction = flow.functions()[analyzedIndex];
    const auto& pathsFunction = movePaths.functions()[analyzedIndex];
    ++analyzedIndex;
    auto facts = detail::deriveFunction(function, flowFunction, pathsFunction);
    if (facts == zc::none) { return zc::none; }
    ZC_IF_SOME(value, facts) {
      if (!factsUseFlow(value, flowFunction)) { return zc::none; }
      functions.add(zc::mv(value));
    }
  }
  return functions;
}

}  // namespace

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
    return lessLossCause(left, right);
  });
  return merged;
}

struct VerifiedInitializationFacts::Impl final {
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  mir::MirRevisionId builtRevision;
  EventOverlayRevision overlayRevision;
  zc::Vector<InitializationFunction> functions;
};

VerifiedInitializationFacts::VerifiedInitializationFacts(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedInitializationFacts::~VerifiedInitializationFacts() noexcept(false) = default;
VerifiedInitializationFacts::VerifiedInitializationFacts(VerifiedInitializationFacts&&) noexcept =
    default;
VerifiedInitializationFacts& VerifiedInitializationFacts::operator=(
    VerifiedInitializationFacts&&) noexcept = default;
identity::SemanticContextBrand VerifiedInitializationFacts::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedInitializationFacts::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedInitializationFacts::module() const noexcept { return impl->module; }
const mir::MirRevisionId& VerifiedInitializationFacts::builtRevision() const noexcept {
  return impl->builtRevision;
}
const EventOverlayRevision& VerifiedInitializationFacts::overlayRevision() const noexcept {
  return impl->overlayRevision;
}
zc::ArrayPtr<const InitializationFunction> VerifiedInitializationFacts::functions() const noexcept {
  return impl->functions;
}

InitializationSourceVerificationResult InitializationSourceVerifier::reject(
    const mir::VerifiedBuiltMir& builtMir, const checker::CheckerIdentityAuthority& identities,
    ir::IrFailureKind kind, uint32_t ordinal) {
  auto rejected =
      rejectInvariant<InitializationSourceAccepted>(builtMir, identities, kind, ordinal);
  if (rejected.isIdentityInvariantRejected()) {
    return InitializationSourceVerificationResult::identityInvariantRejected(
        zc::mv(rejected).takeIdentityFailures());
  }
  if (rejected.isIrInvariantRejected()) {
    return InitializationSourceVerificationResult::irInvariantRejected(
        zc::mv(rejected).takeInvariantFailures());
  }
  ZC_UNREACHABLE
}

zc::Maybe<InitializationFunction> InitializationBuilder::deriveFunctionForTesting(
    const mir::MirFunction& function, const FlowFunction& flow, const MovePathFunction& paths) {
  return detail::deriveFunction(function, flow, paths);
}

ir::IrOperationResult<VerifiedInitializationFacts> InitializationBuilder::build(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedFlow& flow, const VerifiedMovePaths& movePaths) {
  const auto identities = builtMir.retainIdentityAuthority();
  if (!inputsMatch(builtMir, overlay, flow, movePaths)) {
    return rejectInvariant<VerifiedInitializationFacts>(
        builtMir, identities, ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  if (!allFunctionsAdmitted(builtMir)) {
    return rejectInvariant<VerifiedInitializationFacts>(builtMir, identities,
                                                        ir::IrFailureKind::InvalidControlFlow, 2);
  }
  auto functions = derive(builtMir, overlay, flow, movePaths);
  if (functions == zc::none) {
    return rejectInvariant<VerifiedInitializationFacts>(
        builtMir, identities, ir::IrFailureKind::InvalidOwnershipProof, 0);
  }
  ZC_IF_SOME(value, functions) {
    return ir::IrOperationResult<VerifiedInitializationFacts>::verified(VerifiedInitializationFacts(
        zc::heap<VerifiedInitializationFacts::Impl>(VerifiedInitializationFacts::Impl{
            builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
            builtMir.revision(), overlay.revision(), zc::mv(value)})));
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::ownership::facts
