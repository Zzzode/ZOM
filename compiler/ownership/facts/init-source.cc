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
#include "compiler/ownership/diagnostics/source-suppression.h"
#include "compiler/ownership/facts/init-internal.h"
#include "compiler/ownership/facts/init.h"

namespace zomlang::compiler::ownership::facts {
namespace {

zc::Maybe<const InitializationFunction&> initializationFor(
    const VerifiedInitializationFacts& initialization, identity::DefId owner) {
  for (const auto& function : initialization.functions()) {
    if (function.owner == owner) return function;
  }
  return zc::none;
}

zc::Maybe<const InitializationFact&> initializationAt(const InitializationFunction& function,
                                                      const MirPoint& point,
                                                      const mir::MirPlace& place) {
  for (const auto& fact : function.facts) {
    if (fact.point == point && detail::samePlace(fact.key.place, place)) return fact;
  }
  return zc::none;
}

bool sameMarkerUseKey(const MarkerUseKey& left, const MarkerUseKey& right) {
  return left.event == right.event && left.marker == right.marker &&
         left.subject == right.subject &&
         left.markerPolicyRevision.digest() == right.markerPolicyRevision.digest() &&
         left.coherenceRevision.digest() == right.coherenceRevision.digest();
}

/// \brief Returns the places carrying a Positive Linear obligation, derived
/// from the overlay's logical-drop plans and their marker decisions.
///
/// Each drop-plan component records the marker-use key queried for its Linear
/// obligation; the place is Linear-positive exactly when that key resolves to
/// an `MarkerDecisionPositive` in the overlay's marker-use inventory.
zc::Vector<mir::MirPlace> linearPositivePlaces(const FunctionEventOverlay& overlay) {
  zc::Vector<mir::MirPlace> places;
  for (const auto& plan : overlay.logicalDropPlans) {
    for (const auto& component : plan.components) {
      for (const auto& use : overlay.markerUses) {
        if (!sameMarkerUseKey(use.key, component.linearDecision)) continue;
        if (use.decision.is<MarkerDecisionPositive>()) { places.add(component.place.clone()); }
        break;
      }
    }
  }
  return places;
}

bool isLinearPositive(const mir::MirPlace& place, const zc::Vector<mir::MirPlace>& linearPlaces) {
  for (const auto& linear : linearPlaces) {
    if (detail::samePlace(place, linear)) return true;
  }
  return false;
}

enum class InitializationRead { WholeValue, Discriminant };

struct SourceChecks final {
  const ir::SourceFileTable& sourceFiles;
  const mir::MirFunction& function;
  const FunctionEventOverlay& overlay;
  const InitializationFunction& initialization;
  uint32_t& traversalOrdinal;
  zc::Vector<SourceFailure>& failures;
  const zc::Vector<mir::MirPlace>& linearPlaces;

  bool check(const MirPoint& point, const mir::MirPlace& source, ir::CompactSpan useSpan,
             uint32_t operandOrdinal, zc::Vector<InitializationLossCause>& movedHere,
             bool moving = false, EventRole use = EventRole::OperandRead,
             InitializationRead read = InitializationRead::WholeValue) const {
    const auto primary = detail::eventAt(function.owner, MirPoint(point), operandOrdinal);
    if (!detail::validSourceSlot(overlay, primary, use)) return false;
    const auto fact = initializationAt(initialization, point, source);
    if (fact == zc::none) return false;
    ZC_IF_SOME(state, fact) {
      if (!state.state.mustBeInitialized && state.lossCauses.empty()) return false;
      // The published fact precedes the entire instruction. Earlier operands
      // of this same instruction may already have consumed this move path.
      zc::Vector<InitializationLossCause> overlapping;
      for (const auto& prior : movedHere) {
        if (detail::isPathWithin(prior.path.place, source) ||
            detail::isPathWithin(source, prior.path.place)) {
          overlapping.add(
              InitializationLossCause{prior.kind, prior.event, detail::cloneKey(prior.path)});
        }
      }
      if (state.state.mustBeInitialized && overlapping.empty()) {
        if (moving && !detail::throughDereference(source)) {
          movedHere.add(InitializationLossCause{InitializationLossKind::Moved, primary,
                                                MovePathKey{function.owner, source.clone()}});
        }
        return true;
      }
      const auto losses =
          InitializationLattice::mergeLossCauses(state.lossCauses.asPtr(), overlapping.asPtr());
      bool allMoves = true;
      zc::Vector<InitializationFailureCause> causes;
      causes.reserve(losses.size());
      for (const auto& cause : losses) {
        const bool moved = cause.kind == InitializationLossKind::Moved;
        if (read == InitializationRead::Discriminant && moved &&
            cause.path.place.projections().size() > source.projections().size() &&
            detail::isPathWithin(source, cause.path.place)) {
          // A partial move consumes an enum payload, leaving the tag readable.
          continue;
        }
        allMoves &= moved;
        auto span = sourceForEvent(function, cause.event);
        if (span == zc::none) return false;
        causes.add(InitializationFailureCause{cause.kind, cause.event,
                                              sourceFiles.expand(ZC_ASSERT_NONNULL(span))});
      }
      if (causes.empty()) return true;
      auto place = MovePathKey{function.owner, source.clone()};
      if (allMoves) {
        // Rule 3: a second consumption of a Positive Linear obligation emits
        // LinearConsumedTwice with every sorted reaching first-consumption cause.
        // The suppression pass removes the UseAfterMove cascade at this event.
        if (moving && isLinearPositive(source, linearPlaces)) {
          zc::Vector<LinearConsumptionCause> consumptionCauses;
          consumptionCauses.reserve(causes.size());
          for (const auto& cause : causes) {
            consumptionCauses.add(LinearConsumptionCause{cause.event, cause.span.clone()});
          }
          ZC_IREQUIRE(traversalOrdinal != UINT32_MAX, "ownership source traversal overflow");
          failures.add(LinearConsumedTwiceFailure{
              function.owner, primary, sourceFiles.expand(useSpan), detail::cloneKey(place),
              traversalOrdinal++, zc::mv(consumptionCauses)});
        }
        ZC_IREQUIRE(traversalOrdinal != UINT32_MAX, "ownership source traversal overflow");
        failures.add(UseAfterMoveFailure{function.owner, primary, sourceFiles.expand(useSpan),
                                         zc::mv(place), traversalOrdinal++, zc::mv(causes)});
      } else {
        ZC_IREQUIRE(traversalOrdinal != UINT32_MAX, "ownership source traversal overflow");
        failures.add(UninitializedPlaceUseFailure{function.owner, primary,
                                                  sourceFiles.expand(useSpan), zc::mv(place),
                                                  traversalOrdinal++, zc::mv(causes)});
      }
      return true;
    }
    ZC_UNREACHABLE
  }

  bool instruction(const mir::MirBasicBlock& block, uint32_t index) const {
    const bool atEnd = index == block.statements.size();
    const auto point =
        atEnd ? MirPoint::beforeTerminator(block.id) : MirPoint::beforeStatement(block.id, index);
    const auto span = atEnd ? block.terminator.sourceSpan() : block.statements[index].sourceSpan();
    zc::Vector<InitializationLossCause> movedHere;
    const auto operand = [&](const mir::MirOperand& value, uint32_t ordinal) {
      return value.kind() == mir::MirOperandKind::Constant ||
             check(point, value.place(), span, ordinal, movedHere,
                   value.kind() == mir::MirOperandKind::Move);
    };
    if (atEnd) return aggregate_detail::visitTerminatorOperands(block.terminator, operand);
    const auto& statement = block.statements[index];
    switch (statement.kind()) {
      case mir::MirStatementKind::Assign: {
        const auto& assignment = statement.assignmentValue();
        const auto& rvalue = assignment.value;
        if (!aggregate_detail::visitRvalueOperands(rvalue, operand)) return false;
        if (rvalue.kind() == mir::MirRvalueKind::Discriminant &&
            !check(point, rvalue.discriminantValue().source, span, 0, movedHere, false,
                   EventRole::OperandRead, InitializationRead::Discriminant)) {
          return false;
        }
        const auto& destination = assignment.destination;
        zc::Vector<mir::MirProjection> address;
        for (const auto& projection : destination.projections()) {
          if (projection.kind() == mir::MirProjectionKind::Dereference) {
            const auto parent = mir::MirPlace(destination.local(), destination.rootType(),
                                              zc::mv(address), projection.inputType());
            return check(point, parent, span, aggregate_detail::assignmentCommitOrdinal(rvalue),
                         movedHere, false, EventRole::DestinationWrite);
          }
          address.add(projection.clone());
        }
        return true;
      }
      case mir::MirStatementKind::BorrowCreation:
        return check(point, statement.borrowCreationValue().source, span, 0, movedHere);
      case mir::MirStatementKind::StorageLive:
      case mir::MirStatementKind::StorageDead:
      case mir::MirStatementKind::SetDiscriminant:
      case mir::MirStatementKind::Deinitialize:
      case mir::MirStatementKind::UnsafeScopeBoundary:
        return true;
    }
    return false;
  }
};

/// \brief Rule 7: each missing unsafe acknowledgement emits the failure for its
/// complete boundary key.
///
/// Acknowledged occurrences are skipped. Unsafe primaries are independent: they
/// neither suppress another unsafe occurrence nor any independent safe
/// ownership failure, so the caller retains every emitted failure and the
/// suppression pass leaves them untouched.
bool appendUnsafeAcknowledgementFailures(zc::Vector<SourceFailure>& failures,
                                         const mir::VerifiedBuiltMir& builtMir,
                                         const VerifiedOwnershipEventOverlay& overlay,
                                         uint32_t& traversalOrdinal) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    auto functionOverlay = detail::overlayFor(overlay, function.owner);
    if (functionOverlay == zc::none) return false;
    ZC_IF_SOME(slice, functionOverlay) {
      for (const auto& occurrence : slice.unsafeOccurrences) {
        if (occurrence.acknowledgement != zc::none) continue;
        ZC_IREQUIRE(traversalOrdinal != UINT32_MAX, "ownership source traversal overflow");
        failures.add(RawPointerBoundaryRequiresUnsafeFailure{
            occurrence.key.event.location.owner, occurrence.key.event,
            overlay.sourceFiles().expand(occurrence.sourceSpan), traversalOrdinal++,
            occurrence.key});
      }
    }
  }
  return true;
}

zc::Maybe<zc::Vector<SourceFailure>> sourceFailures(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedInitializationFacts& initialization) {
  zc::Vector<SourceFailure> failures;
  uint32_t traversalOrdinal = 0;
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    auto facts = initializationFor(initialization, function.owner);
    auto functionOverlay = detail::overlayFor(overlay, function.owner);
    if (facts == zc::none || functionOverlay == zc::none) return zc::none;
    const auto linearPlaces = linearPositivePlaces(ZC_ASSERT_NONNULL(functionOverlay));
    const SourceChecks checks{builtMir.sourceFiles(),
                              function,
                              ZC_ASSERT_NONNULL(functionOverlay),
                              ZC_ASSERT_NONNULL(facts),
                              traversalOrdinal,
                              failures,
                              linearPlaces};
    for (const auto& block : function.blocks) {
      for (uint32_t index = 0; index <= block.statements.size(); ++index) {
        if (!checks.instruction(block, index)) return zc::none;
      }
    }
  }
  if (!appendUnsafeAcknowledgementFailures(failures, builtMir, overlay, traversalOrdinal)) {
    return zc::none;
  }
  return failures;
}

}  // namespace

InitializationSourceVerificationResult InitializationSourceVerifier::verify(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedInitializationFacts& initialization) {
  if (initialization.semanticContext() != builtMir.semanticContext() ||
      initialization.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      initialization.module() != builtMir.module() ||
      initialization.builtRevision().digest() != builtMir.revision().digest() ||
      initialization.overlayRevision() != overlay.revision() ||
      overlay.semanticContext() != builtMir.semanticContext() ||
      overlay.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      overlay.module() != builtMir.module() ||
      overlay.builtRevision().digest() != builtMir.revision().digest()) {
    const auto identities = builtMir.retainIdentityAuthority();
    return reject(builtMir, identities, ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  auto failures = sourceFailures(builtMir, overlay, initialization);
  if (failures == zc::none) {
    const auto identities = builtMir.retainIdentityAuthority();
    return reject(builtMir, identities, ir::IrFailureKind::InvalidOwnershipProof, 0);
  }
  ZC_IF_SOME(values, failures) {
    auto suppressed = SourceSuppression::suppress(zc::mv(values));
    auto deduplicated = SourceFailureOrdering::deduplicate(zc::mv(suppressed));
    auto sorted = ir::SortedSourceFailureFacts<SourceFailure, SourceFailureOrdering>::from(
        zc::mv(deduplicated));
    ZC_IF_SOME(value, sorted) {
      return InitializationSourceVerificationResult::sourceRejected(zc::mv(value));
    }
  }
  return InitializationSourceVerificationResult::verified(InitializationSourceAccepted{});
}

}  // namespace zomlang::compiler::ownership::facts
