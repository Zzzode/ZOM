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

#include "compiler/ownership/facts/region-outlives.h"

#include "compiler/basic/sort.h"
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
  ZC_IREQUIRE(fallback != zc::none, "Region outlives failure fallback must be legal");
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
// Outlives derivation
// ---------------------------------------------------------------------------

/// \brief Orders two outlives facts canonically by `from` then `to`.
bool lessOutlives(const RegionOutlivesFact& left, const RegionOutlivesFact& right) noexcept {
  if (left.from != right.from) return left.from < right.from;
  return left.to < right.to;
}

/// \brief Sorts outlives facts into canonical (from, to) order.
void sortOutlives(zc::Vector<RegionOutlivesFact>& outlives) {
  basic::stableSort(outlives.asPtr(),
                    [&](const auto& left, const auto& right) { return lessOutlives(left, right); });
}

/// \brief Returns true when every point in `subset` is also in `superset`.
bool isSubset(zc::ArrayPtr<const Point> subset, zc::ArrayPtr<const Point> superset) {
  for (const auto& point : subset) {
    bool found = false;
    for (const auto& candidate : superset) {
      if (point == candidate) {
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  return true;
}

/// \brief Sorts region keys into canonical order.
void sortRegions(zc::Vector<RegionKey>& regions) {
  basic::stableSort(regions.asPtr(),
                    [&](const auto& left, const auto& right) { return left < right; });
}

identity::DefId regionOwner(const RegionKey& region) {
  if (region.isStatic()) return region.staticValue().owner;
  if (region.isInput()) return region.inputValue().owner;
  if (region.isLoan()) return region.loanValue().loan.issue.location.owner;
  if (region.isStorage()) return region.storageValue().live.location.owner;
  if (region.isLocalValue()) return region.localValueValue().introduction.location.owner;
  return region.closureValueValue().construction.location.owner;
}

zc::Vector<RegionOutlivesFact> deriveOutlives(zc::ArrayPtr<const RegionMembership> memberships) {
  // Collect the distinct regions present in the membership inventory.
  zc::Vector<RegionKey> regions;
  for (const auto& membership : memberships) {
    bool present = false;
    for (const auto& existing : regions) {
      if (existing == membership.region) {
        present = true;
        break;
      }
    }
    if (!present) regions.add(membership.region.clone());
  }
  sortRegions(regions);

  // Build the live-point set of each region. The admitted subset carries only
  // a handful of points per region, so a linear scan per membership suffices.
  zc::Vector<zc::Vector<Point>> livePoints;
  livePoints.resize(regions.size());
  for (const auto& membership : memberships) {
    for (size_t index = 0; index < regions.size(); ++index) {
      if (regions[index] == membership.region) {
        livePoints[index].add(membership.point);
        break;
      }
    }
  }

  // CFG points are local to one function. Derive the primitive relation for
  // distinct regions of that function by live-point inclusion.
  zc::Vector<RegionOutlivesFact> result;
  for (size_t from = 0; from < regions.size(); ++from) {
    const auto owner = regionOwner(regions[from]);
    for (size_t to = 0; to < regions.size(); ++to) {
      if (from == to || regionOwner(regions[to]) != owner) continue;
      if (isSubset(livePoints[to].asPtr(), livePoints[from].asPtr())) {
        result.add(RegionOutlivesFact{regions[from].clone(), regions[to].clone()});
      }
    }
  }
  sortOutlives(result);
  return result;
}

// ---------------------------------------------------------------------------
// Lineage comparison
// ---------------------------------------------------------------------------

bool inputsMatch(const VerifiedRegionMemberships& memberships,
                 const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay) {
  return memberships.semanticContext() == builtMir.semanticContext() &&
         memberships.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         memberships.module() == builtMir.module() &&
         memberships.builtRevision().digest() == builtMir.revision().digest() &&
         memberships.overlayRevision() == overlay.revision() &&
         memberships.borrowEvidenceRevision().digest() ==
             builtMir.borrowEvidenceRevision().digest();
}

}  // namespace

struct VerifiedRegionOutlives::Impl final {
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  mir::MirRevisionId builtRevision;
  EventOverlayRevision overlayRevision;
  interface::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  zc::Vector<RegionOutlivesFact> outlives;
};

VerifiedRegionOutlives::VerifiedRegionOutlives(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedRegionOutlives::~VerifiedRegionOutlives() noexcept(false) = default;
VerifiedRegionOutlives::VerifiedRegionOutlives(VerifiedRegionOutlives&&) noexcept = default;
VerifiedRegionOutlives& VerifiedRegionOutlives::operator=(VerifiedRegionOutlives&&) noexcept =
    default;
identity::SemanticContextBrand VerifiedRegionOutlives::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedRegionOutlives::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedRegionOutlives::module() const noexcept { return impl->module; }
const mir::MirRevisionId& VerifiedRegionOutlives::builtRevision() const noexcept {
  return impl->builtRevision;
}
const EventOverlayRevision& VerifiedRegionOutlives::overlayRevision() const noexcept {
  return impl->overlayRevision;
}
const interface::borrow_evidence::BorrowEvidenceRevision&
VerifiedRegionOutlives::borrowEvidenceRevision() const noexcept {
  return impl->borrowEvidenceRevision;
}
zc::ArrayPtr<const RegionOutlivesFact> VerifiedRegionOutlives::outlives() const noexcept {
  return impl->outlives.asPtr();
}

zc::Vector<RegionOutlivesFact> RegionOutlivesBuilder::derive(
    zc::ArrayPtr<const RegionMembership> memberships) {
  return deriveOutlives(memberships);
}

ir::IrOperationResult<VerifiedRegionOutlives> RegionOutlivesBuilder::build(
    const VerifiedRegionMemberships& memberships, const mir::VerifiedBuiltMir& builtMir,
    const VerifiedOwnershipEventOverlay& overlay) {
  const auto identities = builtMir.retainIdentityAuthority();
  if (!inputsMatch(memberships, builtMir, overlay)) {
    return reject<VerifiedRegionOutlives>(builtMir, identities,
                                          ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  auto outlives = deriveOutlives(memberships.memberships());
  return ir::IrOperationResult<VerifiedRegionOutlives>::verified(
      VerifiedRegionOutlives(zc::heap<VerifiedRegionOutlives::Impl>(VerifiedRegionOutlives::Impl{
          builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
          builtMir.revision(), overlay.revision(), builtMir.borrowEvidenceRevision(),
          zc::mv(outlives)})));
}

}  // namespace zomlang::compiler::ownership::facts
