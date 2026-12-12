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

#include "compiler/ownership/facts/region-membership.h"

#include "compiler/basic/sort.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ownership/facts/loan-liveness.h"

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
ir::IrOperationResult<Result> reject(const mir::VerifiedBuiltMir& builtMir,
                                     const checker::CheckerIdentityAuthority& identities,
                                     ir::IrFailureKind kind, uint32_t ordinal) {
  identity::DefId definition;
  if (builtMir.functions().size() != 0) definition = builtMir.functions()[0].owner;
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::ProofValidation,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Region membership failure fallback must be legal");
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

// ---------------------------------------------------------------------------
// Comparison helpers
// ---------------------------------------------------------------------------

/// \brief Orders two ownership points by kind then canonical location.
bool lessPoint(const Point& left, const Point& right) noexcept {
  if (left.kind() != right.kind()) {
    return static_cast<uint8_t>(left.kind()) < static_cast<uint8_t>(right.kind());
  }
  switch (left.kind()) {
    case PointKind::Cfg:
      return left.cfgValue().point < right.cfgValue().point;
    case PointKind::BeforeEvent:
      return lessEventKey(left.beforeEventValue().event, right.beforeEventValue().event);
    case PointKind::AfterEvent:
      return lessEventKey(left.afterEventValue().event, right.afterEventValue().event);
  }
  return false;
}

/// \brief Orders two memberships canonically by region then point.
bool lessMembership(const RegionMembership& left, const RegionMembership& right) noexcept {
  if (left.region != right.region) return left.region < right.region;
  return lessPoint(left.point, right.point);
}

/// \brief Sorts memberships into canonical (region, point) order.
void sortMemberships(zc::Vector<RegionMembership>& memberships) {
  basic::stableSort(memberships.asPtr(), [&](const auto& left, const auto& right) {
    return lessMembership(left, right);
  });
}

// ---------------------------------------------------------------------------
// Membership and lineage comparison
// ---------------------------------------------------------------------------

bool inputsMatch(const VerifiedFlow& flow, const VerifiedLoanFacts& loans,
                 const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay) {
  return flow.semanticContext() == builtMir.semanticContext() &&
         loans.semanticContext() == builtMir.semanticContext() &&
         flow.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         loans.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         flow.module() == builtMir.module() && loans.module() == builtMir.module() &&
         flow.builtRevision().digest() == builtMir.revision().digest() &&
         loans.builtRevision().digest() == builtMir.revision().digest() &&
         flow.overlayRevision() == overlay.revision() &&
         loans.overlayRevision() == overlay.revision() &&
         loans.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest();
}

// ---------------------------------------------------------------------------
// Function lookup
// ---------------------------------------------------------------------------

zc::Maybe<const FunctionEventOverlay&> overlayFor(const VerifiedOwnershipEventOverlay& overlay,
                                                  identity::DefId owner) {
  zc::Maybe<const FunctionEventOverlay&> result;
  for (const auto& function : overlay.functions()) {
    if (function.owner != owner) continue;
    if (result != zc::none) return zc::none;
    result = function;
  }
  return result;
}

zc::Maybe<const mir::MirFunction&> mirFunctionFor(const mir::VerifiedBuiltMir& builtMir,
                                                  identity::DefId owner) {
  zc::Maybe<const mir::MirFunction&> result;
  for (const auto& function : builtMir.functions()) {
    if (function.owner != owner) continue;
    if (result != zc::none) return zc::none;
    result = function;
  }
  return result;
}

/// \brief Input regions cover the entire reachable graph, including Entry.
bool appendInputMemberships(const FlowFunction& flow, const mir::MirFunction& function,
                            const FunctionEventOverlay& overlay,
                            zc::Vector<RegionMembership>& memberships) {
  size_t entries = 0;
  for (const auto& point : flow.points) {
    if (point.kind() == PointKind::Cfg && point.cfgValue().point.kind() == MirPointKind::Entry) {
      ++entries;
    }
  }
  if (entries != 1) return false;
  for (const auto& slot : overlay.slots) {
    if (slot.key.location.point.kind() != MirPointKind::Entry || slot.stage != EventStage::Commit ||
        slot.roles.size() != 1 || slot.roles[0] != EventRole::EntryRoot) {
      continue;
    }
    const uint32_t ordinal = slot.key.operandOrdinal;
    if (ordinal >= function.locals.size()) return false;
    if (function.locals[ordinal].kind != mir::MirLocalKind::Parameter) continue;
    const auto region = RegionKey::inputRegion(function.owner, BorrowInputKey::parameter(ordinal));
    for (const auto& point : flow.points) {
      memberships.add(RegionMembership{region.clone(), point});
    }
  }
  return true;
}

zc::Maybe<zc::Vector<RegionMembership>> derive(
    const VerifiedFlow& flow, const VerifiedLoanFacts& loans, const mir::VerifiedBuiltMir& builtMir,
    const VerifiedOwnershipEventOverlay& overlay,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  zc::Vector<RegionMembership> memberships;
  for (const auto& flowFunction : flow.functions()) {
    auto mirFunction = mirFunctionFor(builtMir, flowFunction.owner);
    auto functionOverlay = overlayFor(overlay, flowFunction.owner);
    if (mirFunction == zc::none || functionOverlay == zc::none) return zc::none;
    const auto& function = ZC_ASSERT_NONNULL(mirFunction);
    const auto& events = ZC_ASSERT_NONNULL(functionOverlay);
    if (!appendInputMemberships(flowFunction, function, events, memberships)) return zc::none;

    zc::Maybe<LoanLiveness> liveness;
    for (const auto& loan : loans.loans()) {
      if (loan.owner != function.owner) continue;
      if (liveness == zc::none)
        liveness.emplace(flowFunction, function, events, identities, evidence);
      const auto live = ZC_ASSERT_NONNULL(liveness).livePoints(loan);
      if (live.size() != flowFunction.points.size()) return zc::none;
      const auto region = RegionKey::loanRegion(LoanKey{loan.issue});
      bool hasActivation = false;
      for (size_t index = 0; index < live.size(); ++index) {
        if (!live[index]) continue;
        const auto& point = flowFunction.points[index];
        if (point == loan.activeFrom) hasActivation = true;
        memberships.add(RegionMembership{region.clone(), point});
      }
      if (!hasActivation) return zc::none;
    }
  }
  sortMemberships(memberships);
  return memberships;
}

}  // namespace

struct VerifiedRegionMemberships::Impl final {
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  mir::MirRevisionId builtRevision;
  EventOverlayRevision overlayRevision;
  interface::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  zc::Vector<RegionMembership> memberships;
};

VerifiedRegionMemberships::VerifiedRegionMemberships(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedRegionMemberships::~VerifiedRegionMemberships() noexcept(false) = default;
VerifiedRegionMemberships::VerifiedRegionMemberships(VerifiedRegionMemberships&&) noexcept =
    default;
VerifiedRegionMemberships& VerifiedRegionMemberships::operator=(
    VerifiedRegionMemberships&&) noexcept = default;
identity::SemanticContextBrand VerifiedRegionMemberships::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedRegionMemberships::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedRegionMemberships::module() const noexcept { return impl->module; }
const mir::MirRevisionId& VerifiedRegionMemberships::builtRevision() const noexcept {
  return impl->builtRevision;
}
const EventOverlayRevision& VerifiedRegionMemberships::overlayRevision() const noexcept {
  return impl->overlayRevision;
}
const interface::borrow_evidence::BorrowEvidenceRevision&
VerifiedRegionMemberships::borrowEvidenceRevision() const noexcept {
  return impl->borrowEvidenceRevision;
}
zc::ArrayPtr<const RegionMembership> VerifiedRegionMemberships::memberships() const noexcept {
  return impl->memberships.asPtr();
}

ir::IrOperationResult<VerifiedRegionMemberships> RegionMembershipBuilder::build(
    const VerifiedFlow& flow, const VerifiedLoanFacts& loans, const mir::VerifiedBuiltMir& builtMir,
    const VerifiedOwnershipEventOverlay& overlay) {
  const auto identities = builtMir.retainIdentityAuthority();
  if (!inputsMatch(flow, loans, builtMir, overlay)) {
    return reject<VerifiedRegionMemberships>(builtMir, identities,
                                             ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  const auto evidence = builtMir.borrowEvidence();
  if (!evidence.isResolved() ||
      evidence.evidence().revision().digest() != builtMir.borrowEvidenceRevision().digest()) {
    return reject<VerifiedRegionMemberships>(builtMir, identities,
                                             ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  auto memberships = derive(flow, loans, builtMir, overlay, identities, evidence.evidence());
  if (memberships == zc::none) {
    return reject<VerifiedRegionMemberships>(builtMir, identities,
                                             ir::IrFailureKind::InvalidOwnershipProof, 1);
  }
  ZC_IF_SOME(value, memberships) {
    return ir::IrOperationResult<VerifiedRegionMemberships>::verified(VerifiedRegionMemberships(
        zc::heap<VerifiedRegionMemberships::Impl>(VerifiedRegionMemberships::Impl{
            builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
            builtMir.revision(), overlay.revision(), builtMir.borrowEvidenceRevision(),
            zc::mv(value)})));
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::ownership::facts
