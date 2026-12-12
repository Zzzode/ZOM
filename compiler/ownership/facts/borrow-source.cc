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

#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/mir-cfg.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/diagnostics/source-suppression.h"
#include "compiler/ownership/facts/loan-liveness.h"
#include "compiler/ownership/facts/reference-provenance.h"

namespace zomlang::compiler::ownership::facts {
namespace {

using namespace reference_detail;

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

class LoanAccesses final {
public:
  LoanAccesses(const mir::MirFunction& body, zc::ArrayPtr<const LoanFact> loans,
               const checker::CheckerIdentityAuthority& identities,
               const interface::borrow_evidence::VerifiedBorrowEvidence& evidence)
      : body(body),
        loans(loans),
        identities(identities),
        evidence(evidence),
        predecessors(predecessorsOf(body)) {}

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

private:
  const mir::MirFunction& body;
  zc::ArrayPtr<const LoanFact> loans;
  const checker::CheckerIdentityAuthority& identities;
  const interface::borrow_evidence::VerifiedBorrowEvidence& evidence;
  BlockPredecessors predecessors;
};

enum class AccessKind { Shared, Exclusive, Move };

/// \brief Rejects borrow creation and write access that conflicts with a live loan.
void borrowConflictFailures(const mir::VerifiedBuiltMir& builtMir,
                            const VerifiedOwnershipEventOverlay& overlay,
                            const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
                            const VerifiedFlow& flow,
                            const checker::CheckerIdentityAuthority& identities,
                            const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
                            zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    zc::Vector<size_t> loanIndices;
    for (size_t index = 0; index < loans.loans().size(); ++index) {
      if (loans.loans()[index].owner == function.owner) loanIndices.add(index);
    }
    if (loanIndices.empty()) continue;
    const auto events = overlayFor(overlay, function.owner);
    auto graph = zc::Maybe<const FlowFunction&>();
    for (const auto& candidate : flow.functions()) {
      if (candidate.owner == function.owner) {
        graph = candidate;
        break;
      }
    }
    ZC_IREQUIRE(events != zc::none && graph != zc::none, "Verified flow covers each loan owner");
    const LoanLiveness solver(ZC_ASSERT_NONNULL(graph), function, ZC_ASSERT_NONNULL(events),
                              identities, evidence);
    zc::Vector<zc::Array<bool>> live;
    for (const auto index : loanIndices) live.add(solver.livePoints(loans.loans()[index]));
    const LoanAccesses accesses(function, loans.loans(), identities, evidence);
    const bool closureFrame = aggregate_detail::hasClosureEnvironment(function);
    const auto inspect = [&](const mir::MirPlace& place, AccessKind kind, const MirEventKey& event,
                             ReferenceUse site) {
      const auto requested = accesses.resolve(place, site);
      zc::Vector<LoanFailureCause> causes;
      for (size_t slot = 0; slot < loanIndices.size(); ++slot) {
        const auto& loan = loans.loans()[loanIndices[slot]];
        if ((kind == AccessKind::Shared && loan.kind != mir::MirBorrowKind::Mutable) ||
            !solver.liveAt(live[slot].asPtr(), Point::beforeEvent(event)) ||
            (!(kind == AccessKind::Move && placesConflict(place, loan.source.place)) &&
             !accesses.conflicts(loan, requested.asPtr()))) {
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
      if (kind == AccessKind::Move) {
        failures.add(MoveOutOfBorrowFailure{function.owner, event, zc::mv(source), zc::mv(key),
                                            traversalOrdinal++, zc::mv(causes)});
      } else if (kind == AccessKind::Exclusive) {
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
          const auto kind = borrow.kind == mir::MirBorrowKind::Mutable ? AccessKind::Exclusive
                                                                       : AccessKind::Shared;
          inspect(borrow.source, kind, MirEventKey{location, 1},
                  ReferenceUse{block.id, ordinal, borrow.source.local()});
        } else if (statement.kind() == mir::MirStatementKind::Assign) {
          const auto& assignment = statement.assignmentValue();
          const auto writeOrdinal = aggregate_detail::assignmentCommitOrdinal(assignment.value);
          inspect(assignment.destination, AccessKind::Exclusive,
                  MirEventKey{location, writeOrdinal},
                  ReferenceUse{block.id, ordinal, assignment.destination.local()});
        }
      }
    }
    visitReferenceUses(function, [&](ReferenceUse use, const MirEventKey& event, ir::CompactSpan,
                                     const mir::MirPlace& place, UseKind kind) {
      if (kind == UseKind::Move) inspect(place, AccessKind::Move, event, use);
      if (kind == UseKind::Read && closureFrame) inspect(place, AccessKind::Shared, event, use);
    });
  }
}

zc::Maybe<zc::Vector<SourceFailure>> borrowSourceFailures(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans, const VerifiedFlow& flow,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  zc::Vector<SourceFailure> failures;
  uint32_t traversalOrdinal = 0;
  if (!escapeFailures(builtMir, loans, identities, evidence, failures, traversalOrdinal)) {
    return zc::none;
  }
  borrowConflictFailures(builtMir, overlay, movePaths, loans, flow, identities, evidence, failures,
                         traversalOrdinal);
  return failures;
}

}  // namespace

BorrowSourceVerificationResult BorrowSourceVerifier::verify(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
    const VerifiedReferenceDefinitions& references, const VerifiedFlow& flow) {
  if (flow.semanticContext() != builtMir.semanticContext() ||
      flow.contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      flow.module() != builtMir.module() ||
      flow.builtRevision().digest() != builtMir.revision().digest() ||
      flow.overlayRevision() != overlay.revision() ||
      movePaths.semanticContext() != builtMir.semanticContext() ||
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
  const auto identities = builtMir.retainIdentityAuthority();
  const auto evidence = builtMir.borrowEvidence();
  if (!evidence.isResolved()) {
    return reject(builtMir, identities, ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  auto failures = borrowSourceFailures(builtMir, overlay, movePaths, loans, flow, identities,
                                       evidence.evidence());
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
