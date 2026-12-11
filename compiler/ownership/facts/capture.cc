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

#include "compiler/ownership/facts/capture.h"

#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/capture-detail.h"
#include "compiler/ownership/facts/init-internal.h"

namespace zomlang::compiler::ownership::facts {
namespace capture_detail {

zc::Maybe<LocalBorrow> localBorrow(const mir::MirBasicBlock& block, uint32_t limit,
                                   const mir::MirPlace& destination) {
  if (destination.projections().size() != 0) return zc::none;
  for (uint32_t index = limit; index > 0; --index) {
    const auto& statement = block.statements[index - 1];
    if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
      const auto& borrow = statement.borrowCreationValue();
      if (detail::samePlace(borrow.destination, destination)) {
        return LocalBorrow{index - 1, borrow};
      }
    } else if (statement.kind() == mir::MirStatementKind::Assign &&
               statement.assignmentValue().destination.local() == destination.local()) {
      break;
    } else if ((statement.kind() == mir::MirStatementKind::StorageLive ||
                statement.kind() == mir::MirStatementKind::StorageDead) &&
               statement.storageLocal() == destination.local()) {
      break;
    }
  }
  return zc::none;
}

zc::Maybe<LocalBorrow> callEnvironmentBorrow(const mir::MirFunction& function,
                                             const mir::MirBasicBlock& block) {
  if (block.terminator.kind() != mir::MirTerminatorKind::Call) return zc::none;
  const auto& call = block.terminator.callValue();
  if (call.callee.kind() != mir::MirCallableIdentityKind::Source || call.arguments.empty() ||
      call.arguments[0].kind() == mir::MirOperandKind::Constant) {
    return zc::none;
  }
  auto loan =
      localBorrow(block, static_cast<uint32_t>(block.statements.size()), call.arguments[0].place());
  ZC_IF_SOME(borrow, loan) {
    for (const auto& candidate : function.blocks) {
      for (const auto& statement : candidate.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& assignment = statement.assignmentValue();
        if (assignment.value.kind() == mir::MirRvalueKind::ClosureEnvironment &&
            assignment.value.closureEnvironmentValue().closure == call.callee.sourceValue() &&
            detail::samePlace(assignment.destination, borrow.value.source)) {
          return borrow;
        }
      }
    }
  }
  return zc::none;
}

}  // namespace capture_detail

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

/// \brief Identity resolver that rejects all expansion requests.
///
/// Capture verification does not need identity expansion; this resolver
/// satisfies the IrFailureFactory contract without retaining authority.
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
ir::IrOperationResult<Result> reject(const mir::VerifiedBuiltMir& builtMir,
                                     const checker::CheckerIdentityAuthority& identities,
                                     ir::IrFailureKind kind, uint32_t ordinal) {
  identity::DefId definition;
  if (builtMir.functions().size() != 0) definition = builtMir.functions()[0].owner;
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::ProofValidation,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Capture failure fallback must be legal");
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
    zc::Vector<ir::IrFailureFact> failures;
    failures.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto sorted = ir::SortedIrInvariantFailureFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<Result>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

/// \brief Checks that all verified inputs share the same lineage.
bool inputsMatch(const VerifiedMovePaths& movePaths, const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay) {
  return movePaths.semanticContext() == builtMir.semanticContext() &&
         movePaths.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         movePaths.module() == builtMir.module() &&
         movePaths.builtRevision().digest() == builtMir.revision().digest() &&
         movePaths.overlayRevision() == overlay.revision() &&
         overlay.semanticContext() == builtMir.semanticContext() &&
         overlay.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         overlay.module() == builtMir.module() &&
         overlay.builtRevision().digest() == builtMir.revision().digest();
}

bool hasEvent(const FunctionEventOverlay& overlay, const MirEventKey& key, EventStage stage,
              EventRole role) {
  for (const auto& slot : overlay.slots) {
    if (slot.key == key) return slot.stage == stage && slot.roles.contains(role);
  }
  return false;
}

bool hasPath(const MovePathFunction& paths, const mir::MirPlace& place) {
  for (const auto& path : paths.facts) {
    if (detail::samePlace(path.key.place, place)) return true;
  }
  return false;
}

bool appendCaptureFacts(const mir::MirBasicBlock& block, uint32_t statement,
                        const mir::MirAssignmentStatement& assignment,
                        const FunctionEventOverlay& overlay, const MovePathFunction& paths,
                        zc::Vector<CaptureFact>& captures) {
  using checker::checked::CaptureMode;
  const auto& layout = assignment.value.closureEnvironmentValue();
  const MirLocation location{overlay.owner, MirPoint::beforeStatement(block.id, statement)};
  const MirEventKey construction{location,
                                 aggregate_detail::assignmentCommitOrdinal(assignment.value)};
  if (!hasEvent(overlay, construction, EventStage::Commit, EventRole::Capture) ||
      !hasPath(paths, assignment.destination) || layout.elements.empty() ||
      layout.elements.size() != layout.modes.size()) {
    return false;
  }
  for (uint32_t index = 0; index < layout.elements.size(); ++index) {
    const auto mode = layout.modes[index];
    const bool copies = mode == CaptureMode::Copy || mode == CaptureMode::SharedReference;
    const auto& operand = layout.elements[index];
    const MirEventKey source{location, index};
    if (operand.kind() != (copies ? mir::MirOperandKind::Copy : mir::MirOperandKind::Move) ||
        !hasEvent(overlay, source, EventStage::Source,
                  copies ? EventRole::OperandCopy : EventRole::OperandMove)) {
      return false;
    }
    zc::Maybe<RegionKey> region;
    zc::Maybe<const mir::MirPlace&> captured = operand.place();
    if (mode == CaptureMode::SharedReference || mode == CaptureMode::MutableReference) {
      const auto borrow = capture_detail::localBorrow(block, statement, operand.place());
      if (borrow == zc::none) return false;
      const auto& borrowed = ZC_ASSERT_NONNULL(borrow);
      const auto kind = mode == CaptureMode::SharedReference ? mir::MirBorrowKind::Shared
                                                             : mir::MirBorrowKind::Mutable;
      const MirEventKey issue{
          MirLocation{overlay.owner, MirPoint::beforeStatement(block.id, borrowed.ordinal)}, 1};
      if (borrowed.value.kind != kind ||
          !hasEvent(overlay, issue, EventStage::Effect, EventRole::BorrowIssue)) {
        return false;
      }
      region = RegionKey::loanRegion(LoanKey{issue});
      captured = borrowed.value.source;
    }
    const auto& place = ZC_ASSERT_NONNULL(captured);
    if (!hasPath(paths, place)) return false;
    captures.add(
        CaptureFact{construction, source, layout.closure, mode,
                    MovePathKey{overlay.owner, assignment.destination.clone()},
                    MovePathKey{overlay.owner, place.clone()},
                    RegionKey::closureValueRegion(
                        construction, MovePathKey{overlay.owner, assignment.destination.clone()}),
                    zc::mv(region)});
  }
  return true;
}

zc::Maybe<zc::Vector<CaptureFact>> derive(const VerifiedMovePaths& movePaths,
                                          const mir::VerifiedBuiltMir& builtMir,
                                          const VerifiedOwnershipEventOverlay& overlay) {
  zc::Vector<CaptureFact> captures;
  for (const auto& view : overlay.functions()) {
    zc::Maybe<const mir::MirFunction&> function;
    zc::Maybe<const MovePathFunction&> paths;
    for (const auto& body : builtMir.functions()) {
      if (body.owner == view.owner) function = body;
    }
    for (const auto& body : movePaths.functions()) {
      if (body.owner == view.owner) paths = body;
    }
    if (function == zc::none || paths == zc::none) return zc::none;
    for (const auto& block : ZC_ASSERT_NONNULL(function).blocks) {
      for (uint32_t index = 0; index < block.statements.size(); ++index) {
        const auto& statement = block.statements[index];
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& assignment = statement.assignmentValue();
        if (assignment.value.kind() != mir::MirRvalueKind::ClosureEnvironment) continue;
        const auto target = assignment.value.closureEnvironmentValue().closure;
        bool buildsClosure = false;
        for (const auto& callable : builtMir.functions()) {
          if (callable.owner == target &&
              callable.sourceDefinitionKind == identity::DefinitionKind::Closure) {
            buildsClosure = true;
            break;
          }
        }
        if (!buildsClosure) return zc::none;
        if (!appendCaptureFacts(block, index, assignment, view, ZC_ASSERT_NONNULL(paths),
                                captures)) {
          return zc::none;
        }
      }
    }
  }
  return captures;
}

}  // namespace

// ---------------------------------------------------------------------------
// VerifiedCaptureFacts
// ---------------------------------------------------------------------------

struct VerifiedCaptureFacts::Impl final {
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  mir::MirRevisionId builtRevision;
  EventOverlayRevision overlayRevision;
  interface::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  zc::Vector<CaptureFact> captures;
};

VerifiedCaptureFacts::VerifiedCaptureFacts(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedCaptureFacts::VerifiedCaptureFacts(VerifiedCaptureFacts&&) noexcept = default;
VerifiedCaptureFacts& VerifiedCaptureFacts::operator=(VerifiedCaptureFacts&&) noexcept = default;
VerifiedCaptureFacts::~VerifiedCaptureFacts() noexcept(false) = default;

identity::SemanticContextBrand VerifiedCaptureFacts::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedCaptureFacts::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedCaptureFacts::module() const noexcept { return impl->module; }
const mir::MirRevisionId& VerifiedCaptureFacts::builtRevision() const noexcept {
  return impl->builtRevision;
}
const EventOverlayRevision& VerifiedCaptureFacts::overlayRevision() const noexcept {
  return impl->overlayRevision;
}
const interface::borrow_evidence::BorrowEvidenceRevision&
VerifiedCaptureFacts::borrowEvidenceRevision() const noexcept {
  return impl->borrowEvidenceRevision;
}
zc::ArrayPtr<const CaptureFact> VerifiedCaptureFacts::captures() const noexcept {
  return impl->captures.asPtr();
}

// ---------------------------------------------------------------------------
// CaptureBuilder
// ---------------------------------------------------------------------------

ir::IrOperationResult<VerifiedCaptureFacts> CaptureBuilder::build(
    const VerifiedMovePaths& movePaths, const mir::VerifiedBuiltMir& builtMir,
    const VerifiedOwnershipEventOverlay& overlay) {
  const auto identities = builtMir.retainIdentityAuthority();
  if (!inputsMatch(movePaths, builtMir, overlay)) {
    return reject<VerifiedCaptureFacts>(builtMir, identities,
                                        ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  auto captures = derive(movePaths, builtMir, overlay);
  ZC_IF_SOME(values, captures) {
    return ir::IrOperationResult<VerifiedCaptureFacts>::verified(
        VerifiedCaptureFacts(zc::heap<VerifiedCaptureFacts::Impl>(VerifiedCaptureFacts::Impl{
            builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
            builtMir.revision(), overlay.revision(), builtMir.borrowEvidenceRevision(),
            zc::mv(values)})));
  }
  return reject<VerifiedCaptureFacts>(builtMir, identities,
                                      ir::IrFailureKind::InvalidOwnershipProof, 0);
}

}  // namespace zomlang::compiler::ownership::facts
