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

#include "compiler/ownership/facts/states.h"

#include "compiler/ir/diagnostics/ir-failure.h"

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
  ZC_IREQUIRE(fallback != zc::none, "Reference-state failure fallback must be legal");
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

bool inputsMatch(const VerifiedReferenceDefinitions& references,
                 const VerifiedReborrowRegions& regions, const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay) {
  return references.semanticContext() == builtMir.semanticContext() &&
         regions.semanticContext() == builtMir.semanticContext() &&
         references.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         regions.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         references.module() == builtMir.module() && regions.module() == builtMir.module() &&
         references.builtRevision().digest() == builtMir.revision().digest() &&
         regions.builtRevision().digest() == builtMir.revision().digest() &&
         references.overlayRevision() == overlay.revision() &&
         regions.overlayRevision() == overlay.revision() &&
         references.borrowEvidenceRevision().digest() ==
             builtMir.borrowEvidenceRevision().digest() &&
         regions.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest();
}

zc::Maybe<const ReborrowRegion&> regionFor(const VerifiedReborrowRegions& regions,
                                           const ReferenceDefinition& reference) {
  zc::Maybe<const ReborrowRegion&> result;
  for (const auto& region : regions.regions()) {
    if (region.owner != reference.owner || region.loan != reference.loan ||
        region.origin != reference.origin.detail) {
      continue;
    }
    if (result != zc::none) return zc::none;
    result = region;
  }
  return result;
}

zc::Maybe<zc::Vector<ReborrowState>> derive(const VerifiedReferenceDefinitions& references,
                                            const VerifiedReborrowRegions& regions) {
  zc::Vector<ReborrowState> states;
  for (const auto& reference : references.definitions()) {
    auto region = regionFor(regions, reference);
    if (region == zc::none) return zc::none;
    ZC_IF_SOME(value, region) {
      if (value.entry != reference.origin.entry || value.members.size() != 6 ||
          value.members[1] != reference.livePoints.afterCommit ||
          value.members[2] != reference.livePoints.afterCommitCfg ||
          value.members[3] != reference.livePoints.beforeReturnCfg ||
          value.members[4] != reference.livePoints.beforeReturn ||
          value.members[5] != reference.livePoints.afterReturn) {
        return zc::none;
      }
      for (size_t index = 1; index < value.members.size(); ++index) {
        states.add(ReborrowState{
            reference.owner, value.members[index], reference.loan, reference.origin.detail,
            MovePathKey{reference.destination.owner, reference.destination.place.clone()}});
      }
    }
  }
  return states;
}

}  // namespace

struct VerifiedReborrowStates::Impl final {
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  mir::MirRevisionId builtRevision;
  EventOverlayRevision overlayRevision;
  interface::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  zc::Vector<ReborrowState> states;
};

VerifiedReborrowStates::VerifiedReborrowStates(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedReborrowStates::~VerifiedReborrowStates() noexcept(false) = default;
VerifiedReborrowStates::VerifiedReborrowStates(VerifiedReborrowStates&&) noexcept = default;
VerifiedReborrowStates& VerifiedReborrowStates::operator=(VerifiedReborrowStates&&) noexcept =
    default;
identity::SemanticContextBrand VerifiedReborrowStates::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedReborrowStates::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedReborrowStates::module() const noexcept { return impl->module; }
const mir::MirRevisionId& VerifiedReborrowStates::builtRevision() const noexcept {
  return impl->builtRevision;
}
const EventOverlayRevision& VerifiedReborrowStates::overlayRevision() const noexcept {
  return impl->overlayRevision;
}
const interface::borrow_evidence::BorrowEvidenceRevision&
VerifiedReborrowStates::borrowEvidenceRevision() const noexcept {
  return impl->borrowEvidenceRevision;
}
zc::ArrayPtr<const ReborrowState> VerifiedReborrowStates::states() const noexcept {
  return impl->states.asPtr();
}

ir::IrOperationResult<VerifiedReborrowStates> ReborrowStateBuilder::build(
    const VerifiedReferenceDefinitions& references, const VerifiedReborrowRegions& regions,
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay) {
  const auto identities = builtMir.retainIdentityAuthority();
  if (!inputsMatch(references, regions, builtMir, overlay)) {
    return reject<VerifiedReborrowStates>(builtMir, identities,
                                          ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  auto states = derive(references, regions);
  if (states == zc::none) {
    return reject<VerifiedReborrowStates>(builtMir, identities,
                                          ir::IrFailureKind::InvalidOwnershipProof, 1);
  }
  ZC_IF_SOME(value, states) {
    return ir::IrOperationResult<VerifiedReborrowStates>::verified(
        VerifiedReborrowStates(zc::heap<VerifiedReborrowStates::Impl>(VerifiedReborrowStates::Impl{
            builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
            builtMir.revision(), overlay.revision(), builtMir.borrowEvidenceRevision(),
            zc::mv(value)})));
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::ownership::facts
