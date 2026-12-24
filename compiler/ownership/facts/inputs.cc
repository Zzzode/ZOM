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

#include "compiler/ownership/facts/inputs.h"

#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ownership/facts/init-internal.h"
#include "compiler/ownership/facts/linear-analysis.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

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

ir::IrOperationResult<VerifiedOwnershipInputs> reject(
    const mir::VerifiedBuiltMir& builtMir, const checker::CheckerIdentityAuthority& identities,
    ir::IrFailureKind kind) {
  identity::DefId definition;
  if (builtMir.functions().size() != 0) definition = builtMir.functions()[0].owner;
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::ProofValidation,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Ownership input failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> noPath;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, ir::IrFailurePhase::ProofValidation, kind,
      ir::IrFailureOwner::definition(definition), zc::mv(noSite), ir::IrFailureDetail::none(),
      zc::mv(noSpan), zc::mv(noPath), 0);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    if (admitted.is<ir::IdentityRejectedIrFailureDescriptor>()) {
      zc::Vector<identity::IdentityInvariant> failures;
      failures.add(zc::mv(admitted).get<ir::IdentityRejectedIrFailureDescriptor>().failure);
      auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
      ZC_IF_SOME(values, sorted) {
        return ir::IrOperationResult<VerifiedOwnershipInputs>::identityInvariantRejected(
            zc::mv(values));
      }
      ZC_UNREACHABLE
    }
    zc::Vector<ir::IrFailureFact> failures;
    failures.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto sorted = ir::SortedIrInvariantFailureFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedOwnershipInputs>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

bool matches(const VerifiedMovePaths& movePaths, const VerifiedFlow& flow,
             const VerifiedInitializationFacts& initialization, const VerifiedLoanFacts& loans,
             const VerifiedReferenceDefinitions& references, const VerifiedReborrowRegions& regions,
             const VerifiedReborrowStates& states, const VerifiedOwnershipResourceFacts& resources,
             const VerifiedEscapeFacts& escapes, const VerifiedCaptureFacts& captures,
             const VerifiedRegionOutlives& outlives, const mir::VerifiedBuiltMir& builtMir,
             const VerifiedOwnershipEventOverlay& overlay,
             const interface::borrow_evidence::VerifiedBorrowEvidenceLease& lease,
             const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& capability,
             const interface::borrow_evidence::BorrowEvidenceLookupResult& evidence) {
  if (!evidence.isResolved() ||
      evidence.evidence().semanticContext() != builtMir.semanticContext() ||
      evidence.evidence().contextFingerprint().digest() != builtMir.contextFingerprint().digest() ||
      evidence.evidence().module() != builtMir.module() ||
      evidence.evidence().revision().digest() != builtMir.borrowEvidenceRevision().digest() ||
      lease.semanticContext() != builtMir.semanticContext() ||
      lease.key().module != builtMir.module() ||
      lease.key().revision.digest() != builtMir.borrowEvidenceRevision().digest() ||
      capability.semanticContext() != builtMir.semanticContext()) {
    return false;
  }
  return overlay.semanticContext() == builtMir.semanticContext() &&
         overlay.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         overlay.module() == builtMir.module() &&
         overlay.checkedFactsRevision().digest() == builtMir.checkedFactsRevision().digest() &&
         overlay.builtRevision().digest() == builtMir.revision().digest() &&
         movePaths.semanticContext() == builtMir.semanticContext() &&
         flow.semanticContext() == builtMir.semanticContext() &&
         initialization.semanticContext() == builtMir.semanticContext() &&
         loans.semanticContext() == builtMir.semanticContext() &&
         references.semanticContext() == builtMir.semanticContext() &&
         regions.semanticContext() == builtMir.semanticContext() &&
         states.semanticContext() == builtMir.semanticContext() &&
         resources.semanticContext() == builtMir.semanticContext() &&
         escapes.semanticContext() == builtMir.semanticContext() &&
         captures.semanticContext() == builtMir.semanticContext() &&
         outlives.semanticContext() == builtMir.semanticContext() &&
         movePaths.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         flow.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         initialization.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         loans.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         references.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         regions.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         states.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         resources.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         escapes.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         captures.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         outlives.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         movePaths.module() == builtMir.module() && flow.module() == builtMir.module() &&
         initialization.module() == builtMir.module() && loans.module() == builtMir.module() &&
         references.module() == builtMir.module() && regions.module() == builtMir.module() &&
         states.module() == builtMir.module() && resources.module() == builtMir.module() &&
         escapes.module() == builtMir.module() && captures.module() == builtMir.module() &&
         outlives.module() == builtMir.module() &&
         movePaths.builtRevision().digest() == builtMir.revision().digest() &&
         flow.builtRevision().digest() == builtMir.revision().digest() &&
         initialization.builtRevision().digest() == builtMir.revision().digest() &&
         loans.builtRevision().digest() == builtMir.revision().digest() &&
         references.builtRevision().digest() == builtMir.revision().digest() &&
         regions.builtRevision().digest() == builtMir.revision().digest() &&
         states.builtRevision().digest() == builtMir.revision().digest() &&
         resources.builtRevision().digest() == builtMir.revision().digest() &&
         escapes.builtRevision().digest() == builtMir.revision().digest() &&
         captures.builtRevision().digest() == builtMir.revision().digest() &&
         outlives.builtRevision().digest() == builtMir.revision().digest() &&
         movePaths.overlayRevision() == overlay.revision() &&
         flow.overlayRevision() == overlay.revision() &&
         initialization.overlayRevision() == overlay.revision() &&
         loans.overlayRevision() == overlay.revision() &&
         references.overlayRevision() == overlay.revision() &&
         regions.overlayRevision() == overlay.revision() &&
         states.overlayRevision() == overlay.revision() &&
         resources.overlayRevision() == overlay.revision() &&
         escapes.overlayRevision() == overlay.revision() &&
         captures.overlayRevision() == overlay.revision() &&
         outlives.overlayRevision() == overlay.revision() &&
         loans.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest() &&
         references.borrowEvidenceRevision().digest() ==
             builtMir.borrowEvidenceRevision().digest() &&
         regions.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest() &&
         states.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest() &&
         escapes.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest() &&
         captures.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest() &&
         outlives.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest();
}

bool sameProjection(const mir::MirProjection& left, const mir::MirProjection& right) {
  return left.inputType() == right.inputType() && left.resultType() == right.resultType() &&
         !lessProjectionKey(left, right) && !lessProjectionKey(right, left);
}

bool isImmediateParent(const mir::MirPlace& parent, const mir::MirPlace& child) {
  if (parent.local() != child.local() || parent.rootType() != child.rootType() ||
      parent.projections().size() + 1 != child.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < parent.projections().size(); ++index) {
    if (!sameProjection(parent.projections()[index], child.projections()[index])) return false;
  }
  return true;
}

struct PlaceKey final {
  const mir::MirPlace& place;

  bool operator==(const PlaceKey& other) const noexcept {
    if (place.local() != other.place.local() || place.rootType() != other.place.rootType() ||
        place.resultType() != other.place.resultType() ||
        place.projections().size() != other.place.projections().size()) {
      return false;
    }
    for (size_t index = 0; index < place.projections().size(); ++index) {
      if (!sameProjection(place.projections()[index], other.place.projections()[index])) {
        return false;
      }
    }
    return true;
  }

  uint32_t hashCode() const noexcept {
    uint32_t hash = zc::hashCode(place.local().ordinal(), place.rootType(), place.resultType());
    for (const auto& projection : place.projections()) {
      hash = zc::hashCode(hash, static_cast<uint8_t>(projection.kind()), projection.inputType(),
                          projection.resultType());
      switch (projection.kind()) {
        case mir::MirProjectionKind::Field:
          hash = zc::hashCode(hash, projection.fieldValue().field);
          break;
        case mir::MirProjectionKind::Index:
          hash = zc::hashCode(hash, projection.indexValue().index.ordinal());
          break;
        case mir::MirProjectionKind::Downcast:
          hash = zc::hashCode(hash, projection.downcastValue().variant);
          break;
        case mir::MirProjectionKind::PositionalField:
          hash = zc::hashCode(hash, projection.positionalFieldValue().index,
                              projection.positionalFieldValue().variant);
          break;
        case mir::MirProjectionKind::Subslice:
          hash = zc::hashCode(hash, projection.subsliceValue().first,
                              projection.subsliceValue().pastLast);
          break;
        case mir::MirProjectionKind::Dereference:
          break;
      }
    }
    return hash;
  }
};

struct FunctionStructure final {
  const mir::MirFunction& body;
  zc::HashSet<PlaceKey> places;
  zc::HashSet<MirEventKey> events;
  zc::HashSet<Point> points;
  zc::HashSet<MirEventKey> loans;
  zc::HashSet<MirEventKey> regions;
  zc::HashSet<MirEventKey> references;

  bool hasPlace(const MovePathKey& path) const {
    return path.owner == body.owner && places.contains(PlaceKey{path.place});
  }

  bool validPoint(const Point& point) const {
    switch (point.kind()) {
      case PointKind::Cfg:
        return isOwnershipPointInFunction(point.cfgValue().point, body);
      case PointKind::BeforeEvent:
        return events.contains(point.beforeEventValue().event);
      case PointKind::AfterEvent:
        return events.contains(point.afterEventValue().event);
    }
    ZC_UNREACHABLE
  }

  bool hasRegion(const RegionKey& region) const {
    if (region.isStatic()) return region.staticValue().owner == body.owner;
    if (region.isInput()) {
      const auto& input = region.inputValue();
      return input.owner == body.owner && (!input.input.isParameter() ||
                                           input.input.parameterValue().index < body.locals.size());
    }
    if (region.isLoan()) return loans.contains(region.loanValue().loan.issue);
    if (region.isStorage()) {
      return events.contains(region.storageValue().live) && hasPlace(region.storageValue().root);
    }
    if (region.isLocalValue()) {
      return events.contains(region.localValueValue().introduction) &&
             hasPlace(region.localValueValue().destination);
    }
    return events.contains(region.closureValueValue().construction) &&
           hasPlace(region.closureValueValue().closure);
  }

  bool hasRawCarrier(const RawProvenanceCarrierKey& carrier) const {
    return events.contains(carrier.introduction) && hasPlace(carrier.destination);
  }
};

identity::DefId regionOwner(const RegionKey& region) {
  if (region.isStatic()) return region.staticValue().owner;
  if (region.isInput()) return region.inputValue().owner;
  if (region.isLoan()) return region.loanValue().loan.issue.location.owner;
  if (region.isStorage()) return region.storageValue().live.location.owner;
  if (region.isLocalValue()) return region.localValueValue().introduction.location.owner;
  return region.closureValueValue().construction.location.owner;
}

bool verifyResourceStructure(const ResourceFunction& resources, const FunctionStructure& index,
                             const type::SemanticTypeStore& types) {
  const auto validDropSubject = [&](const DropResourceSubject& subject) {
    return index.events.contains(subject.introduction) && index.hasPlace(subject.origin) &&
           types.get(subject.originType).is<type::SemanticTypeLookup>();
  };
  for (const auto& resource : resources.facts) {
    if (!validDropSubject(resource.subject)) return false;
  }
  const auto validTransfer = [&](const auto& transfer) {
    return index.events.contains(transfer.event) && index.hasPlace(transfer.from) &&
           index.hasPlace(transfer.to);
  };
  for (const auto& transfer : resources.transfers) {
    if (!validTransfer(transfer)) return false;
  }
  for (const auto& route : resources.castRoutes) {
    if (!validDropSubject(route.subject) || !validTransfer(route)) return false;
  }
  for (const auto& plan : resources.dropPlans) {
    if (!validDropSubject(plan.subject)) return false;
    for (const auto& component : plan.components) {
      if (component.factOrdinal >= resources.facts.size()) return false;
    }
  }
  const auto validObligation = [&](const LinearObligationKey& obligation) {
    return index.events.contains(obligation.introduction) && index.hasPlace(obligation.place);
  };
  const auto validCarrier = [&](const LinearCarrierKey& carrier) {
    return validObligation(carrier.obligation) && index.events.contains(carrier.creation) &&
           index.hasPlace(carrier.place);
  };
  for (const auto& obligation : resources.linearObligations) {
    if (!validObligation(obligation.key) ||
        !types.get(obligation.subject).is<type::SemanticTypeLookup>()) {
      return false;
    }
    for (const auto& transfer : obligation.transfers) {
      if (!validTransfer(transfer)) return false;
    }
    for (const auto& consumption : obligation.consumptions) {
      bool validEvent = index.events.contains(consumption.event);
      if (!validEvent && consumption.kind == facts::LinearConsumptionKind::LogicalDrop &&
          consumption.event.location.owner == index.body.owner) {
        validEvent = consumption.event.location.point.kind() == MirPointKind::Exit &&
                     isOwnershipPointInFunction(consumption.event.location.point, index.body);
      }
      if (!index.hasPlace(consumption.place) || !validEvent) { return false; }
    }
  }
  for (const auto& carrier : resources.linearCarriers) {
    if (!validCarrier(carrier.key)) return false;
    for (const auto& incoming : carrier.incoming) {
      if (!validCarrier(incoming.predecessor) || !validTransfer(incoming.transfer)) return false;
    }
  }
  for (const auto& component : resources.linearSccs) {
    for (const auto& carrier : component.carriers) {
      if (!validCarrier(carrier)) return false;
    }
  }
  for (const auto& carrier : resources.rawProvenance) {
    if (!index.hasRawCarrier(carrier.key)) return false;
    for (const auto& predecessor : carrier.predecessors) {
      if (!index.hasRawCarrier(predecessor)) return false;
    }
  }
  return true;
}

bool verifyOwnershipStructure(
    const VerifiedMovePaths& movePaths, const VerifiedFlow& flow,
    const VerifiedInitializationFacts& initialization, const VerifiedLoanFacts& loans,
    const VerifiedReferenceDefinitions& references, const VerifiedReborrowRegions& regions,
    const VerifiedReborrowStates& states, const VerifiedOwnershipResourceFacts& resources,
    const VerifiedEscapeFacts& escapes, const VerifiedCaptureFacts& captures,
    const VerifiedRegionMemberships& memberships, const VerifiedRegionOutlives& outlives,
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const type::SemanticTypeStore& types) {
  if (types.context() != builtMir.semanticContext()) return false;

  zc::Vector<FunctionStructure> indices;
  zc::HashMap<identity::DefId, size_t> functionIndex;
  for (const auto& body : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(body)) continue;
    functionIndex.insert(body.owner, indices.size());
    indices.add(FunctionStructure{body, {}, {}, {}, {}, {}, {}});
  }
  const auto at = [&](identity::DefId owner) -> zc::Maybe<FunctionStructure&> {
    ZC_IF_SOME(index, functionIndex.find(owner)) { return indices[index]; }
    return zc::none;
  };
  if (movePaths.functions().size() != indices.size() || flow.functions().size() != indices.size() ||
      initialization.functions().size() != indices.size() ||
      resources.functions().size() != indices.size()) {
    return false;
  }

  for (const auto& function : overlay.functions()) {
    auto index = at(function.owner);
    if (index == zc::none) return false;
    auto& view = ZC_ASSERT_NONNULL(index);
    for (const auto& slot : function.slots) { view.events.insert(slot.key); }
  }
  for (const auto& function : movePaths.functions()) {
    auto index = at(function.owner);
    if (index == zc::none) return false;
    auto& view = ZC_ASSERT_NONNULL(index);
    for (const auto& path : function.facts) {
      if (path.key.owner != function.owner ||
          !isOwnershipPlaceInFunction(path.key.place, view.body, types) ||
          view.places.contains(PlaceKey{path.key.place})) {
        return false;
      }
      view.places.insert(PlaceKey{path.key.place});
    }
    for (const auto& path : function.facts) {
      ZC_IF_SOME(parent, path.parent) {
        if (!view.hasPlace(parent) || !isImmediateParent(parent.place, path.key.place)) {
          return false;
        }
      } else if (path.key.place.projections().size() != 0) {
        return false;
      }
    }
    for (const auto& conflict : function.conflicts) {
      if (!view.hasPlace(conflict.first) || !view.hasPlace(conflict.second) ||
          PlaceKey{conflict.first.place} == PlaceKey{conflict.second.place}) {
        return false;
      }
    }
  }
  for (const auto& function : flow.functions()) {
    auto index = at(function.owner);
    if (index == zc::none) return false;
    auto& view = ZC_ASSERT_NONNULL(index);
    for (const auto& point : function.points) {
      if (!view.validPoint(point) || view.points.contains(point)) return false;
      view.points.insert(point);
    }
    for (const auto& edge : function.edges) {
      if (edge.from == edge.to || !view.points.contains(edge.from) ||
          !view.points.contains(edge.to)) {
        return false;
      }
    }
  }
  for (const auto& function : initialization.functions()) {
    const auto index = at(function.owner);
    if (index == zc::none) return false;
    const auto& view = ZC_ASSERT_NONNULL(index);
    for (const auto& fact : function.facts) {
      if (!view.hasPlace(fact.key) || !view.points.contains(Point::cfg(fact.point)) ||
          (fact.state.mustBeInitialized && !fact.state.mayBeInitialized)) {
        return false;
      }
      for (const auto& loss : fact.lossCauses) {
        if (!view.events.contains(loss.event) || !view.hasPlace(loss.path) ||
            loss.path.place.local() != fact.key.place.local()) {
          return false;
        }
      }
    }
  }
  for (const auto& loan : loans.loans()) {
    auto index = at(loan.owner);
    if (index == zc::none) return false;
    auto& view = ZC_ASSERT_NONNULL(index);
    if (!view.events.contains(loan.issue) || view.loans.contains(loan.issue) ||
        !view.events.contains(loan.commit) || !view.points.contains(loan.activeFrom) ||
        !view.hasPlace(loan.source) || !view.hasPlace(loan.destination)) {
      return false;
    }
    view.loans.insert(loan.issue);
  }
  for (const auto& reference : references.definitions()) {
    auto index = at(reference.owner);
    if (index == zc::none) return false;
    auto& view = ZC_ASSERT_NONNULL(index);
    const auto& live = reference.livePoints;
    if (!view.events.contains(reference.introduction) ||
        view.references.contains(reference.introduction) || !view.loans.contains(reference.loan) ||
        !view.events.contains(reference.origin.entry) ||
        !view.events.contains(reference.returned) || !view.hasPlace(reference.origin.referent) ||
        !view.hasPlace(reference.destination) ||
        !view.points.contains(reference.origin.activation) ||
        !view.points.contains(live.afterCommit) || !view.points.contains(live.afterCommitCfg) ||
        !view.points.contains(live.beforeReturnCfg) || !view.points.contains(live.beforeReturn) ||
        !view.points.contains(live.afterReturn)) {
      return false;
    }
    view.references.insert(reference.introduction);
  }
  for (const auto& region : regions.regions()) {
    auto index = at(region.owner);
    if (index == zc::none) return false;
    auto& view = ZC_ASSERT_NONNULL(index);
    if (!view.events.contains(region.entry) || !view.loans.contains(region.loan) ||
        view.regions.contains(region.loan)) {
      return false;
    }
    view.regions.insert(region.loan);
    for (const auto& point : region.members) {
      if (!view.points.contains(point)) return false;
    }
  }
  for (const auto& state : states.states()) {
    const auto index = at(state.owner);
    if (index == zc::none) return false;
    const auto& view = ZC_ASSERT_NONNULL(index);
    if (!view.regions.contains(state.loan) || !view.points.contains(state.point) ||
        !view.hasPlace(state.destination)) {
      return false;
    }
  }
  for (const auto& function : resources.functions()) {
    const auto index = at(function.owner);
    if (index == zc::none || !verifyResourceStructure(function, ZC_ASSERT_NONNULL(index), types)) {
      return false;
    }
    const auto slice = detail::overlayFor(overlay, function.owner);
    if (slice == zc::none || !detail::verifyLinearInventory(function, ZC_ASSERT_NONNULL(index).body,
                                                            ZC_ASSERT_NONNULL(slice), flow)) {
      return false;
    }
  }
  for (const auto& row : memberships.memberships()) {
    const auto index = at(regionOwner(row.region));
    if (index == zc::none || !ZC_ASSERT_NONNULL(index).hasRegion(row.region) ||
        !ZC_ASSERT_NONNULL(index).points.contains(row.point)) {
      return false;
    }
  }
  for (const auto& edge : outlives.outlives()) {
    const auto index = at(regionOwner(edge.from));
    if (index == zc::none || edge.from == edge.to ||
        !ZC_ASSERT_NONNULL(index).hasRegion(edge.from) ||
        !ZC_ASSERT_NONNULL(index).hasRegion(edge.to)) {
      return false;
    }
  }
  for (const auto& capture : captures.captures()) {
    const auto index = at(capture.construction.location.owner);
    if (index == zc::none) return false;
    const auto& view = ZC_ASSERT_NONNULL(index);
    const bool borrowed = capture.mode == checker::checked::CaptureMode::SharedReference ||
                          capture.mode == checker::checked::CaptureMode::MutableReference;
    if (!view.events.contains(capture.construction) || !view.events.contains(capture.operand) ||
        !view.hasPlace(capture.closure) || !view.hasPlace(capture.captured) ||
        !view.hasRegion(capture.closureRegion) ||
        borrowed != (capture.capturedRegion != zc::none)) {
      return false;
    }
    ZC_IF_SOME(region, capture.capturedRegion) {
      if (!region.isLoan() || !view.hasRegion(region)) return false;
    }
  }
  for (const auto& escape : escapes.escapes()) {
    const auto index = at(escape.key.location.owner);
    if (index == zc::none) return false;
    const auto& view = ZC_ASSERT_NONNULL(index);
    if (!view.events.contains(escape.key) || !view.hasPlace(escape.source)) return false;
    for (const auto& cause : escape.origins) {
      const auto& origin = cause.origin;
      if (!view.hasRegion(origin.root.region) || !view.hasRegion(origin.active) ||
          !view.hasPlace(origin.root.referent) || !view.events.contains(origin.root.introduction) ||
          !view.events.contains(origin.activation)) {
        return false;
      }
    }
    for (const auto& carrier : escape.rawCarriers) {
      if (!view.hasRawCarrier(carrier)) return false;
    }
    if (escape.proof.isContained()) {
      for (const auto& point : escape.proof.containedValue().requiredPoints) {
        if (!view.points.contains(point)) return false;
      }
    }
  }
  return true;
}

}  // namespace

struct VerifiedOwnershipInputs::Impl final {
  Impl(VerifiedMovePaths&& movePaths, VerifiedFlow&& flow,
       VerifiedInitializationFacts&& initialization, VerifiedLoanFacts&& loans,
       VerifiedReferenceDefinitions&& references, VerifiedReborrowRegions&& regions,
       VerifiedReborrowStates&& states, VerifiedOwnershipResourceFacts&& resources,
       VerifiedEscapeFacts&& escapes, VerifiedCaptureFacts&& captures,
       VerifiedRegionOutlives&& outlives,
       interface::borrow_evidence::VerifiedBorrowEvidenceLease&& borrowEvidenceLease,
       interface::borrow_evidence::BorrowEvidenceRepositoryCapability&&
           borrowEvidenceCapability) noexcept
      : movePaths(zc::mv(movePaths)),
        flow(zc::mv(flow)),
        initialization(zc::mv(initialization)),
        loans(zc::mv(loans)),
        references(zc::mv(references)),
        regions(zc::mv(regions)),
        states(zc::mv(states)),
        resources(zc::mv(resources)),
        escapes(zc::mv(escapes)),
        captures(zc::mv(captures)),
        outlives(zc::mv(outlives)),
        borrowEvidenceLease(zc::mv(borrowEvidenceLease)),
        borrowEvidenceCapability(zc::mv(borrowEvidenceCapability)) {}

  VerifiedMovePaths movePaths;
  VerifiedFlow flow;
  VerifiedInitializationFacts initialization;
  VerifiedLoanFacts loans;
  VerifiedReferenceDefinitions references;
  VerifiedReborrowRegions regions;
  VerifiedReborrowStates states;
  VerifiedOwnershipResourceFacts resources;
  VerifiedEscapeFacts escapes;
  VerifiedCaptureFacts captures;
  VerifiedRegionOutlives outlives;
  interface::borrow_evidence::VerifiedBorrowEvidenceLease borrowEvidenceLease;
  interface::borrow_evidence::BorrowEvidenceRepositoryCapability borrowEvidenceCapability;
};

VerifiedOwnershipInputs::VerifiedOwnershipInputs(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedOwnershipInputs::~VerifiedOwnershipInputs() noexcept(false) = default;
VerifiedOwnershipInputs::VerifiedOwnershipInputs(VerifiedOwnershipInputs&&) noexcept = default;
VerifiedOwnershipInputs& VerifiedOwnershipInputs::operator=(VerifiedOwnershipInputs&&) noexcept =
    default;
identity::SemanticContextBrand VerifiedOwnershipInputs::semanticContext() const noexcept {
  return impl->movePaths.semanticContext();
}
const identity::ContextFingerprint& VerifiedOwnershipInputs::contextFingerprint() const noexcept {
  return impl->movePaths.contextFingerprint();
}
identity::ModuleId VerifiedOwnershipInputs::module() const noexcept {
  return impl->movePaths.module();
}
const mir::MirRevisionId& VerifiedOwnershipInputs::builtRevision() const noexcept {
  return impl->movePaths.builtRevision();
}
const EventOverlayRevision& VerifiedOwnershipInputs::overlayRevision() const noexcept {
  return impl->movePaths.overlayRevision();
}
const interface::borrow_evidence::BorrowEvidenceRevision&
VerifiedOwnershipInputs::borrowEvidenceRevision() const noexcept {
  return impl->loans.borrowEvidenceRevision();
}
bool VerifiedOwnershipInputs::hasLiveBorrowEvidence() const noexcept {
  const auto evidence = impl->borrowEvidenceCapability.lookup(impl->borrowEvidenceLease);
  return evidence.isResolved() && evidence.evidence().semanticContext() == semanticContext() &&
         evidence.evidence().contextFingerprint().digest() == contextFingerprint().digest() &&
         evidence.evidence().module() == module() &&
         evidence.evidence().revision().digest() == borrowEvidenceRevision().digest();
}
const VerifiedMovePaths& VerifiedOwnershipInputs::movePaths() const noexcept {
  return impl->movePaths;
}
const VerifiedFlow& VerifiedOwnershipInputs::flow() const noexcept { return impl->flow; }
const VerifiedInitializationFacts& VerifiedOwnershipInputs::initialization() const noexcept {
  return impl->initialization;
}
const VerifiedLoanFacts& VerifiedOwnershipInputs::loans() const noexcept { return impl->loans; }
const VerifiedReferenceDefinitions& VerifiedOwnershipInputs::references() const noexcept {
  return impl->references;
}
const VerifiedReborrowRegions& VerifiedOwnershipInputs::regions() const noexcept {
  return impl->regions;
}
const VerifiedReborrowStates& VerifiedOwnershipInputs::states() const noexcept {
  return impl->states;
}
const VerifiedOwnershipResourceFacts& VerifiedOwnershipInputs::resources() const noexcept {
  return impl->resources;
}
const VerifiedEscapeFacts& VerifiedOwnershipInputs::escapes() const noexcept {
  return impl->escapes;
}
const VerifiedCaptureFacts& VerifiedOwnershipInputs::captures() const noexcept {
  return impl->captures;
}
const VerifiedRegionOutlives& VerifiedOwnershipInputs::outlives() const noexcept {
  return impl->outlives;
}

ir::IrOperationResult<VerifiedOwnershipInputs> InputVerifier::verify(
    VerifiedMovePaths&& movePaths, VerifiedFlow&& flow,
    VerifiedInitializationFacts&& initialization, VerifiedLoanFacts&& loans,
    VerifiedReferenceDefinitions&& references, VerifiedReborrowRegions&& regions,
    VerifiedReborrowStates&& states, VerifiedOwnershipResourceFacts&& resources,
    VerifiedEscapeFacts&& escapes, VerifiedCaptureFacts&& captures,
    VerifiedRegionOutlives&& outlives, const VerifiedRegionMemberships& memberships,
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const interface::borrow_evidence::VerifiedBorrowEvidenceLease& lease,
    const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& capability,
    const type::SemanticTypeStore& semanticTypes) {
  const auto identities = builtMir.retainIdentityAuthority();
  const auto evidence = capability.lookup(lease);
  if (!matches(movePaths, flow, initialization, loans, references, regions, states, resources,
               escapes, captures, outlives, builtMir, overlay, lease, capability, evidence) ||
      !builtMir.matchesBorrowEvidenceInput(lease, capability)) {
    return reject(builtMir, identities, ir::IrFailureKind::InputRevisionMismatch);
  }
  if (memberships.module() != builtMir.module() ||
      memberships.semanticContext() != builtMir.semanticContext() ||
      memberships.builtRevision().digest() != builtMir.revision().digest() ||
      memberships.overlayRevision() != overlay.revision() ||
      !verifyOwnershipStructure(movePaths, flow, initialization, loans, references, regions, states,
                                resources, escapes, captures, memberships, outlives, builtMir,
                                overlay, semanticTypes)) {
    return reject(builtMir, identities, ir::IrFailureKind::InvalidOwnershipProof);
  }
  auto retainedLease = builtMir.retainBorrowEvidenceLease();
  auto retainedCapability = builtMir.retainBorrowEvidenceCapability();
  auto inputs = VerifiedOwnershipInputs(zc::heap<VerifiedOwnershipInputs::Impl>(
      zc::mv(movePaths), zc::mv(flow), zc::mv(initialization), zc::mv(loans), zc::mv(references),
      zc::mv(regions), zc::mv(states), zc::mv(resources), zc::mv(escapes), zc::mv(captures),
      zc::mv(outlives), zc::mv(retainedLease), zc::mv(retainedCapability)));
  return ir::IrOperationResult<VerifiedOwnershipInputs>::verified(zc::mv(inputs));
}

}  // namespace zomlang::compiler::ownership::facts
