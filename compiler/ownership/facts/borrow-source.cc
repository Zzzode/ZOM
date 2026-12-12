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
#include "compiler/ownership/facts/loan-access.h"
#include "compiler/ownership/facts/loan-liveness.h"
#include "compiler/ownership/facts/reference-provenance.h"
#include "compiler/type/semantic-type-store.h"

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

zc::Maybe<MovePathKey> findMovePath(const VerifiedMovePaths& movePaths, identity::DefId owner,
                                    const mir::MirPlace& place) {
  zc::Maybe<MovePathKey> result;
  for (const auto& function : movePaths.functions()) {
    if (function.owner != owner) continue;
    for (const auto& fact : function.facts) {
      if (!ownership::detail::equalPlace(fact.key.place, place)) continue;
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

MirEventKey entryEvent(const mir::MirFunction& body, mir::MirLocalId parameter) {
  return {{body.owner, MirPoint::entry()}, parameter.ordinal() - 1};
}

// One primary per escaping operand, including when several branches or fields
// carry different invalid origins to the same use.
class EscapeFailures final {
public:
  EscapeFailures(const mir::VerifiedBuiltMir& builtMir, const mir::MirFunction& body,
                 zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal)
      : builtMir(builtMir),
        body(body),
        failures(failures),
        traversalOrdinal(traversalOrdinal),
        first(failures.size()) {}

  bool add(const MirEventKey& event, const MirEventKey& origin, const mir::MirPlace& source) {
    const auto span = sourceForEvent(body, event);
    const auto note = sourceForEvent(body, origin);
    if (span == zc::none || note == zc::none) return false;
    for (size_t i = first; i < failures.size(); ++i) {
      auto& failure = failures[i].get<BorrowDoesNotLiveLongEnoughFailure>();
      if (failure.primary != event) continue;
      for (const auto& cause : failure.causes) {
        if (cause.event == origin) return true;
      }
      failure.causes.add(EscapeFailureCause{origin, expand(note)});
      basic::stableSort(failure.causes.asPtr(), [](const auto& left, const auto& right) {
        return ownership::detail::lessCause(left, right);
      });
      if (failure.causes[0].event == origin) failure.place = {body.owner, source.clone()};
      return true;
    }
    zc::Vector<EscapeFailureCause> causes;
    causes.add(EscapeFailureCause{origin, expand(note)});
    failures.add(BorrowDoesNotLiveLongEnoughFailure{body.owner,
                                                    event,
                                                    expand(span),
                                                    {body.owner, source.clone()},
                                                    traversalOrdinal++,
                                                    zc::mv(causes)});
    return true;
  }

private:
  identity::SourceSpan expand(const zc::Maybe<ir::CompactSpan>& span) const {
    return builtMir.sourceFiles().expand(ZC_ASSERT_NONNULL(span));
  }

  const mir::VerifiedBuiltMir& builtMir;
  const mir::MirFunction& body;
  zc::Vector<SourceFailure>& failures;
  uint32_t& traversalOrdinal;
  size_t first;
};

bool appendStorageEscapes(const mir::MirFunction& body, zc::ArrayPtr<const LoanFact> loans,
                          const BlockPredecessors& predecessors,
                          const checker::CheckerIdentityAuthority& identities,
                          const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
                          EscapeFailures& escapes) {
  zc::Maybe<zc::Vector<LoanUse>> uses;
  for (const auto& loan : loans) {
    if (loan.owner != body.owner || dereferenceIndex(loan.source.place) != zc::none) continue;
    bool endsStorage = false;
    for (const auto& block : body.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() == mir::MirStatementKind::StorageDead &&
            statement.storageLocal() == loan.source.place.local()) {
          endsStorage = true;
          break;
        }
      }
    }
    if (!endsStorage) continue;
    if (uses == zc::none) uses = loanUses(body, predecessors, identities, evidence);
    for (const auto& use : ZC_ASSERT_NONNULL(uses)) {
      if (use.issue == loan.issue && useAfterStorageEnd(body, loan, use.use) &&
          !escapes.add(use.use, loan.issue, loan.source.place)) {
        return false;
      }
    }
  }
  return true;
}

bool escapeFailures(const mir::VerifiedBuiltMir& builtMir, const VerifiedLoanFacts& loans,
                    const type::SemanticTypeStore& types,
                    const checker::CheckerIdentityAuthority& identities,
                    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
                    zc::Vector<SourceFailure>& failures, uint32_t& traversalOrdinal) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    EscapeFailures escapes(builtMir, function, failures, traversalOrdinal);
    const auto predecessors = predecessorsOf(function);
    if (!appendStorageEscapes(function, loans.loans(), predecessors, identities, evidence, escapes))
      return false;
    const auto checkOrigins = [&](const MirEventKey& event,
                                  zc::ArrayPtr<const MirEventKey> origins) {
      for (const auto& loan : loans.loans()) {
        if (origins.findFirst(loan.issue) != zc::none &&
            !escapes.add(event, loan.issue, loan.source.place))
          return false;
      }
      return true;
    };
    for (const auto& block : function.blocks) {
      for (uint32_t index = 0; index < block.statements.size(); ++index) {
        const auto& statement = block.statements[index];
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& assignment = statement.assignmentValue();
        const auto& dest = assignment.destination;
        if (dereferenceIndex(dest) == zc::none) continue;
        // A local slot only has to retain the loan until its last use. A
        // caller-owned slot can survive every local and input region.
        zc::Vector<mir::MirLocalId> targets;
        reachingLoans(function, predecessors,
                      {block.id, index, dest.local(), zc::none, dest.projections()}, identities,
                      evidence, LoanTrace::Ancestry, targets);
        if (targets.empty()) continue;
        const MirEventKey store{{function.owner, MirPoint::beforeStatement(block.id, index)},
                                aggregate_detail::assignmentCommitOrdinal(assignment.value)};
        zc::Vector<mir::MirLocalId> inputs;
        const auto origins = storedLoans(function, predecessors, block.id, index, identities,
                                         evidence, types, inputs);
        if (!checkOrigins(store, origins.asPtr())) return false;
        for (const auto input : inputs) {
          const auto& decl = function.locals[input.ordinal() - 1];
          if (!escapes.add(store, entryEvent(function, input),
                           mir::MirPlace(input, decl.type, {}, decl.type)))
            return false;
        }
      }
      if (block.terminator.kind() != mir::MirTerminatorKind::Return) continue;
      ZC_IF_SOME(result, block.terminator.returnValue().value) {
        if (result.kind() == mir::MirOperandKind::Constant) continue;
        const auto& place = result.place();
        const auto origins =
            reachingLoans(function, predecessors,
                          {block.id, static_cast<uint32_t>(block.statements.size()), place.local(),
                           zc::none, place.projections()},
                          identities, evidence, LoanTrace::Origin);
        if (!checkOrigins({{function.owner, MirPoint::beforeTerminator(block.id)}, 0},
                          origins.asPtr()))
          return false;
      }
    }
  }
  return true;
}

enum class AccessKind { Shared, Exclusive, Move };

struct IndirectAccess final {
  MirEventKey event;
  zc::Vector<ResolvedAccess> routes;
};

// Through-loan exclusions apply in both directions. An access authorized
// only by a rejected borrow cannot produce a second, independent conflict.
zc::Vector<SourceFailure> suppressConflicts(zc::Vector<SourceFailure>&& failures,
                                            zc::ArrayPtr<const IndirectAccess> indirect) {
  auto checked = SourceSuppression::suppress(zc::mv(failures));
  if (indirect.size() == 0) return checked;
  zc::Vector<MirEventKey> conflicts;
  for (const auto& failure : checked) {
    if (failure.is<MutableBorrowConflictFailure>() || failure.is<SharedBorrowConflictFailure>()) {
      conflicts.add(ownership::detail::primaryEvent(failure));
    }
  }
  if (conflicts.empty()) return checked;
  const auto invalid = [&](const MirEventKey& event) {
    for (const auto& access : indirect) {
      if (access.event != event) continue;
      for (const auto& route : access.routes) {
        bool rejected = false;
        for (const auto& issue : route.throughLoans) {
          if (conflicts.contains(issue)) {
            rejected = true;
            break;
          }
        }
        if (!rejected) return false;
      }
      return true;
    }
    return false;
  };
  zc::Vector<SourceFailure> retained;
  for (auto& failure : checked) {
    if (failure.is<BorrowDoesNotLiveLongEnoughFailure>() ||
        !invalid(ownership::detail::primaryEvent(failure)))
      retained.add(zc::mv(failure));
  }
  return retained;
}

/// \brief Checks reads, borrows, writes and moves at their ownership events.
void borrowConflictFailures(const mir::VerifiedBuiltMir& builtMir,
                            const VerifiedOwnershipEventOverlay& overlay,
                            const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
                            const VerifiedFlow& flow,
                            const checker::CheckerIdentityAuthority& identities,
                            const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
                            zc::Vector<SourceFailure>& failures,
                            zc::Vector<IndirectAccess>& indirect, uint32_t& traversalOrdinal) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    zc::Vector<size_t> loanIndices;
    for (size_t index = 0; index < loans.loans().size(); ++index) {
      if (loans.loans()[index].owner == function.owner) loanIndices.add(index);
    }
    const auto events = overlayFor(overlay, function.owner);
    auto graph = zc::Maybe<const FlowFunction&>();
    for (const auto& candidate : flow.functions()) {
      if (candidate.owner == function.owner) {
        graph = candidate;
        break;
      }
    }
    ZC_IREQUIRE(events != zc::none && graph != zc::none, "Verified flow covers each loan owner");
    zc::Maybe<LoanLiveness> solver;
    zc::Vector<zc::Array<bool>> live;
    if (!loanIndices.empty()) {
      solver.emplace(ZC_ASSERT_NONNULL(graph), function, ZC_ASSERT_NONNULL(events), identities,
                     evidence);
      for (const auto index : loanIndices) {
        live.add(ZC_ASSERT_NONNULL(solver).livePoints(loans.loans()[index]));
      }
    }
    const LoanAccesses accesses(function, identities, evidence);
    const auto inspect = [&](const mir::MirPlace& place, AccessKind kind, const MirEventKey& event,
                             ReferenceUse site) {
      const bool behind = kind == AccessKind::Move && dereferenceIndex(place) != zc::none;
      if (!behind && loanIndices.empty()) return;
      zc::Vector<LoanFailureCause> causes;
      zc::Vector<MirEventKey> origins;
      if (behind) {
        // Reading or writing via a loan is authorized by that loan. Moving
        // its referent is forbidden even at the last use of the reference.
        zc::Vector<mir::MirLocalId> parameters;
        origins = accesses.moveOrigins(site, parameters);
        for (const auto input : parameters) {
          const auto& local = function.locals[input.ordinal() - 1];
          const auto entry = entryEvent(function, input);
          const auto root = mir::MirPlace(input, local.type, {}, local.type);
          auto path = findMovePath(movePaths, function.owner, root);
          const auto span = sourceForEvent(function, entry);
          ZC_IREQUIRE(
              local.kind == mir::MirLocalKind::Parameter && path != zc::none && span != zc::none,
              "Parameter references have verified entry roots");
          causes.add(LoanFailureCause{zc::none, zc::mv(ZC_ASSERT_NONNULL(path)), entry,
                                      builtMir.sourceFiles().expand(ZC_ASSERT_NONNULL(span))});
        }
      }
      auto requested = accesses.resolve(place, site);
      for (size_t slot = 0; slot < loanIndices.size(); ++slot) {
        const auto& loan = loans.loans()[loanIndices[slot]];
        if (!origins.contains(loan.issue)) {
          if (kind == AccessKind::Shared && loan.kind != mir::MirBorrowKind::Mutable) continue;
          if (!ZC_ASSERT_NONNULL(solver).liveAt(live[slot].asPtr(), Point::beforeEvent(event)))
            continue;
          if (!(kind == AccessKind::Move && placesConflict(place, loan.source.place)) &&
              !accesses.conflicts(loan, requested.asPtr()))
            continue;
        }
        ZC_IF_SOME(span, sourceForEvent(function, loan.issue)) {
          causes.add(LoanFailureCause{LoanKey{loan.issue},
                                      MovePathKey{loan.source.owner, loan.source.place.clone()},
                                      loan.issue, builtMir.sourceFiles().expand(span)});
        }
      }
      if (causes.empty()) return;
      basic::stableSort(causes.asPtr(), [](const auto& left, const auto& right) {
        return ownership::detail::lessCause(left, right);
      });
      auto path = findMovePath(movePaths, function.owner, place);
      const auto span = sourceForEvent(function, event);
      if (path == zc::none || span == zc::none) return;
      if (dereferenceIndex(place) != zc::none)
        indirect.add(IndirectAccess{event, zc::mv(requested)});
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
    visitReferenceUses(function, [&](ReferenceUse use, const MirEventKey& event,
                                     const mir::MirPlace& place, UseKind kind) {
      if (kind == UseKind::Move) inspect(place, AccessKind::Move, event, use);
      if (kind == UseKind::Read) inspect(place, AccessKind::Shared, event, use);
    });
  }
}

zc::Maybe<zc::Vector<SourceFailure>> borrowSourceFailures(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans, const VerifiedFlow& flow,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
    const type::SemanticTypeStore& types) {
  zc::Vector<SourceFailure> failures;
  uint32_t traversalOrdinal = 0;
  if (!escapeFailures(builtMir, loans, types, identities, evidence, failures, traversalOrdinal)) {
    return zc::none;
  }
  zc::Vector<IndirectAccess> indirect;
  borrowConflictFailures(builtMir, overlay, movePaths, loans, flow, identities, evidence, failures,
                         indirect, traversalOrdinal);
  return suppressConflicts(zc::mv(failures), indirect.asPtr());
}

}  // namespace

BorrowSourceVerificationResult BorrowSourceVerifier::verify(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const VerifiedMovePaths& movePaths, const VerifiedLoanFacts& loans,
    const VerifiedReferenceDefinitions& references, const VerifiedFlow& flow,
    const type::SemanticTypeStore& types) {
  if (types.context() != builtMir.semanticContext() ||
      flow.semanticContext() != builtMir.semanticContext() ||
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
                                       evidence.evidence(), types);
  if (failures == zc::none) {
    return reject(builtMir, identities, ir::IrFailureKind::InvalidOwnershipProof, 0);
  }
  ZC_IF_SOME(values, failures) {
    auto deduplicated = SourceFailureOrdering::deduplicate(zc::mv(values));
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
