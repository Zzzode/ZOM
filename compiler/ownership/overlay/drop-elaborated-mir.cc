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

#include "compiler/ownership/overlay/drop-elaborated-mir.h"

#include "compiler/basic/sort.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/built-mir.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/flow-subset.h"
#include "zc/core/map.h"

namespace zomlang::compiler::ownership {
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
  ZC_IREQUIRE(fallback != zc::none, "Drop elaboration failure fallback must be legal");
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
    if (admitted.is<ir::AcceptedIrFailureDescriptor>()) {
      failures.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    } else {
      failures.add(zc::mv(admitted).get<ir::FallbackIrFailureDescriptor>().fact);
    }
    auto sorted = ir::SortedIrInvariantFailureFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<Result>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

bool matches(const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
             const facts::VerifiedOwnershipInputs& facts,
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
         facts.semanticContext() == builtMir.semanticContext() &&
         facts.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         facts.module() == builtMir.module() &&
         facts.builtRevision().digest() == builtMir.revision().digest() &&
         facts.overlayRevision() == overlay.revision() &&
         facts.borrowEvidenceRevision().digest() == builtMir.borrowEvidenceRevision().digest();
}

const mir::MirFunction* findFunction(zc::ArrayPtr<const mir::MirFunction> functions,
                                     identity::DefId owner) {
  for (const auto& function : functions) {
    if (function.owner == owner) return &function;
  }
  return nullptr;
}

using detail::equalMovePath;
using facts::detail::isPathWithin;

/// \brief Finds the linear obligation whose key matches the given subject.
zc::Maybe<uint32_t> findLinearObligation(
    zc::ArrayPtr<const facts::LinearObligationFact> obligations,
    const facts::DropResourceSubject& subject) {
  for (uint32_t index = 0; index < obligations.size(); ++index) {
    if (obligations[index].key.introduction == subject.introduction &&
        equalMovePath(obligations[index].key.place, subject.origin)) {
      return index;
    }
  }
  return zc::none;
}

/// \brief Maps a verified linear-consumption kind to its discharge kind.
DropDischargeKind dischargeKind(facts::LinearConsumptionKind kind) {
  switch (kind) {
    case facts::LinearConsumptionKind::Return:
      return DropDischargeKind::ReturnTransfer;
    case facts::LinearConsumptionKind::ConsumingCall:
      return DropDischargeKind::ConsumingCallTransfer;
    case facts::LinearConsumptionKind::LogicalDrop:
      return DropDischargeKind::LogicalDrop;
  }
  ZC_UNREACHABLE
}

/// \brief Finds the initialization inventory for one function owner.
const facts::InitializationFunction* findInitialization(
    zc::ArrayPtr<const facts::InitializationFunction> initialization, identity::DefId owner) {
  for (const auto& function : initialization) {
    if (function.owner == owner) return &function;
  }
  return nullptr;
}

// A component may be initialized by several assignments or call edges. The
// reaching initialization lattice decides whether its slot needs cleanup.
// Keep the declaration order from the enclosing aggregate across field writes.
void addCarrier(zc::Vector<DropDischargeComponent>& carriers, const facts::MovePathKey& path,
                const facts::ResourceFact& fact) {
  for (const auto& existing : carriers) {
    if (equalMovePath(existing.place, path)) return;
  }
  carriers.add(DropDischargeComponent{{path.owner, path.place.clone()},
                                      fact.subject.clone(),
                                      path.place.resultType(),
                                      fact.dropAction,
                                      fact.declarationOrdinal});
}

zc::Maybe<const mir::MirPlace&> callDestination(const mir::MirTerminator& end) {
  switch (end.kind()) {
    case mir::MirTerminatorKind::Call:
      return end.callValue().destination;
    case mir::MirTerminatorKind::IndirectCall:
      return end.indirectCallValue().destination;
    case mir::MirTerminatorKind::CodePointerCall:
      return end.codePointerCallValue().destination;
    case mir::MirTerminatorKind::TaskSpawn:
      return end.taskSpawnValue().destination;
    case mir::MirTerminatorKind::TaskJoin:
      return end.taskJoinValue().destination;
    case mir::MirTerminatorKind::Return:
    case mir::MirTerminatorKind::Unreachable:
    case mir::MirTerminatorKind::Goto:
    case mir::MirTerminatorKind::SwitchInt:
      return zc::none;
  }
  ZC_UNREACHABLE
}

// BeforeStatement and BeforeTerminator precede operand evaluation. A move on
// the RHS transfers the old generation before the destination is replaced.
bool survivesOperands(const mir::MirPlace& place, const mir::MirRvalue& value) {
  return aggregate_detail::visitRvalueOperands(value, [&](const auto& operand, uint32_t) {
    return operand.kind() != mir::MirOperandKind::Move ||
           (!isPathWithin(operand.place(), place) && !isPathWithin(place, operand.place()));
  });
}

bool survivesOperands(const mir::MirPlace& place, const mir::MirTerminator& end) {
  if (end.kind() == mir::MirTerminatorKind::Call &&
      end.callValue().effect.consumedClosureEnvironment() == place.local())
    return false;
  return aggregate_detail::visitTerminatorOperands(end, [&](const auto& operand, uint32_t) {
    return operand.kind() != mir::MirOperandKind::Move ||
           (!isPathWithin(operand.place(), place) && !isPathWithin(place, operand.place()));
  });
}

// Independent field assignments have local component ordinal zero, and a
// transferred fact retains its source ordinal. Order the destination paths by
// their first differing selector, using the declaring field's source position.
bool dropsFirst(const DropDischargeComponent& left, const DropDischargeComponent& right,
                zc::Maybe<const checker::CheckerIdentityAuthority&> identities) {
  const auto& a = left.place.place;
  const auto& b = right.place.place;
  if (a.local() != b.local()) return a.local().ordinal() > b.local().ordinal();
  const auto x = a.projections();
  const auto y = b.projections();
  for (size_t i = 0; i < zc::min(x.size(), y.size()); ++i) {
    if (detail::equalProjection(x[i], y[i])) continue;
    if (x[i].kind() != y[i].kind()) return x[i].kind() < y[i].kind();
    if (x[i].kind() == mir::MirProjectionKind::PositionalField) {
      const auto& first = x[i].positionalFieldValue();
      const auto& second = y[i].positionalFieldValue();
      if (first.variant == second.variant) return first.index > second.index;
    }
    ZC_IF_SOME(authority, identities) {
      const auto declaration = [&](const auto& projection) {
        auto field = identity::DefId{};
        if (projection.kind() == mir::MirProjectionKind::Field)
          field = projection.fieldValue().field;
        if (projection.kind() == mir::MirProjectionKind::PositionalField)
          field = projection.positionalFieldValue().variant;
        return authority.definitionDeclaration(field);
      };
      ZC_IF_SOME(first, declaration(x[i])) {
        ZC_IF_SOME(second, declaration(y[i])) {
          return first.source.byteStart() > second.source.byteStart();
        }
      }
    }
    return left.declarationOrdinal > right.declarationOrdinal;
  }
  // A maximal destructor must run before any conditional fallback for a field.
  if (x.size() != y.size()) return x.size() < y.size();
  return left.declarationOrdinal > right.declarationOrdinal;
}

bool appendLogicalDischarges(const mir::MirFunction& function,
                             const facts::InitializationFunction& initialization,
                             zc::Vector<DropDischargeComponent>& carriers,
                             zc::Vector<DropDischargeRecord>& discharges,
                             zc::Maybe<const checker::CheckerIdentityAuthority&> identities) {
  basic::stableSort(carriers.asPtr(), [&](const auto& left, const auto& right) {
    return dropsFirst(left, right, identities);
  });

  // Index the verified table once. A loop with many live slots otherwise
  // rescans every block's facts for each individual cleanup component.
  zc::HashMap<MirPoint, zc::Vector<size_t>> byPoint;
  for (size_t i = 0; i < initialization.facts.size(); ++i) {
    const auto& point = initialization.facts[i].point;
    if (point.kind() == MirPointKind::BeforeStatement ||
        point.kind() == MirPointKind::BeforeTerminator || point.kind() == MirPointKind::Exit)
      byPoint.findOrCreate(point, [&] { return decltype(byPoint)::Entry{point, {}}; }).add(i);
  }

  const auto emit = [&](MirPoint point, DropDischargeKind kind, auto applies) {
    const auto atPoint = byPoint.find(point);
    const size_t start = discharges.size();
    for (const auto& carrier : carriers) {
      const auto& path = carrier.place;
      if (!applies(path.place)) continue;
      // A live maximal destructor owns all its fields. A conditional parent
      // clears the child flags only on paths where it actually runs.
      bool covered = false;
      bool conditional = false;
      for (size_t i = start; i < discharges.size(); ++i) {
        const auto& parent = discharges[i];
        if (!parent.nativeDrop || !isPathWithin(parent.place.place, path.place)) continue;
        if (parent.mode == facts::DropPlanMode::Closed)
          covered = true;
        else
          conditional = true;
      }
      if (covered) continue;
      zc::Maybe<facts::InitializationState> state;
      if (atPoint == zc::none) return false;
      for (const auto index : ZC_ASSERT_NONNULL(atPoint)) {
        const auto& fact = initialization.facts[index];
        if (equalMovePath(fact.key, path)) {
          state = fact.state;
          break;
        }
      }
      if (state == zc::none) return false;
      const auto live = ZC_ASSERT_NONNULL(state);
      if (!live.mayBeInitialized) continue;
      const auto mode = live.mustBeInitialized && !conditional ? facts::DropPlanMode::Closed
                                                               : facts::DropPlanMode::Open;
      zc::Vector<DropDischargeComponent> steps;
      steps.add(DropDischargeComponent{{path.owner, path.place.clone()},
                                       carrier.subject.clone(),
                                       carrier.valueType,
                                       carrier.action,
                                       carrier.declarationOrdinal});
      discharges.add(DropDischargeRecord{{{function.owner, point}, 0},
                                         {path.owner, path.place.clone()},
                                         kind,
                                         mode,
                                         zc::mv(steps),
                                         zc::none,
                                         carrier.action != zc::none});
    }
    return true;
  };

  for (const auto& block : function.blocks) {
    for (uint32_t index = 0; index < block.statements.size(); ++index) {
      const auto& statement = block.statements[index];
      const auto point = MirPoint::beforeStatement(block.id, index);
      if (statement.kind() == mir::MirStatementKind::StorageDead) {
        if (!emit(point, DropDischargeKind::LogicalDrop,
                  [&](const auto& place) { return statement.storageLocal() == place.local(); }))
          return false;
      } else if (statement.kind() == mir::MirStatementKind::Deinitialize) {
        if (!emit(point, DropDischargeKind::LogicalDrop, [&](const auto& place) {
              return isPathWithin(statement.deinitializeValue().destination, place);
            }))
          return false;
      } else if (statement.kind() == mir::MirStatementKind::Assign) {
        const auto& assign = statement.assignmentValue();
        if (!emit(point, DropDischargeKind::OverwriteDrop, [&](const auto& place) {
              return isPathWithin(assign.destination, place) &&
                     survivesOperands(place, assign.value);
            }))
          return false;
      }
    }
    const auto& end = block.terminator;
    if (end.kind() == mir::MirTerminatorKind::Return) {
      // Return exit facts already reflect the result operand's move.
      if (!emit(MirPoint::exit(block.id, MirExitKind::Return), DropDischargeKind::LogicalDrop,
                [](const auto&) { return true; }))
        return false;
    }
    ZC_IF_SOME(destination, callDestination(end)) {
      if (!emit(MirPoint::beforeTerminator(block.id), DropDischargeKind::OverwriteDrop,
                [&](const auto& place) {
                  return isPathWithin(destination, place) && survivesOperands(place, end);
                }))
        return false;
    }
  }
  return true;
}

bool elaborateLinear(const facts::ResourceFunction& resourceFunction,
                     const facts::LinearObligationFact& obligation, const facts::DropPlan& plan,
                     zc::Vector<DropDischargeRecord>& discharges) {
  if (obligation.consumptions.empty()) {
    // A verified introduction can reach only divergent paths. No
    // discharge is due there. Require a real root in the verified graph.
    bool rooted = false;
    for (const auto& carrier : resourceFunction.linearCarriers) {
      rooted |= carrier.incoming.empty() && carrier.key.creation == obligation.key.introduction &&
                equalMovePath(carrier.key.place, obligation.key.place);
    }
    if (!rooted) return false;
  }
  for (const auto& consumption : obligation.consumptions) {
    const auto& step = plan.components[0];
    const auto& fact = resourceFunction.facts[step.factOrdinal];
    zc::Vector<DropDischargeComponent> components;
    components.add(
        DropDischargeComponent{{consumption.place.owner, consumption.place.place.clone()},
                               fact.subject.clone(),
                               consumption.place.place.resultType(),
                               step.action,
                               fact.declarationOrdinal});
    const auto kind = dischargeKind(consumption.kind);
    discharges.add(
        DropDischargeRecord{consumption.event,
                            {consumption.place.owner, consumption.place.place.clone()},
                            kind,
                            plan.mode,
                            zc::mv(components),
                            consumption.clone(),
                            kind == DropDischargeKind::LogicalDrop && step.action != zc::none});
  }
  return true;
}

zc::Maybe<zc::Vector<DropDischargeRecord>> elaborateResources(
    zc::ArrayPtr<const facts::ResourceFunction> resources,
    zc::ArrayPtr<const mir::MirFunction> mirFunctions,
    zc::ArrayPtr<const facts::InitializationFunction> initialization,
    zc::Maybe<const checker::CheckerIdentityAuthority&> identities) {
  zc::Vector<DropDischargeRecord> discharges;
  for (const auto& resourceFunction : resources) {
    const auto* mirFunction = findFunction(mirFunctions, resourceFunction.owner);
    if (mirFunction == nullptr || mirFunction->blocks.size() == 0) return zc::none;
    // Only walk topologies the flow subset admits (reducible CFG of Call, Goto,
    // and SwitchInt edges ending in Return or Unreachable, no unwind edges).
    if (!facts::isAdmittedFlowSubset(*mirFunction)) return zc::none;
    const auto* initFunction = findInitialization(initialization, resourceFunction.owner);
    zc::Vector<DropDischargeComponent> carriers;
    const auto& facts = resourceFunction.facts;
    const auto& plans = resourceFunction.dropPlans;
    const auto& obligations = resourceFunction.linearObligations;

    // Track which fact ordinals have at least one discharge path. A resource
    // moved between places legitimately appears in multiple closed drop plans,
    // one per move site, so a fact may be covered by more than one plan; only a
    // fact with no plan at all is a missing discharge.
    zc::Vector<bool> discharged;
    for (size_t i = 0; i < facts.size(); ++i) discharged.add(false);

    // Track which linear obligations are consumed by the emitted cleanup. Every
    // Positive Linear obligation must be consumed by the emitted discharges.
    zc::Vector<bool> consumedObligations;
    for (size_t i = 0; i < obligations.size(); ++i) consumedObligations.add(false);

    for (const auto& plan : plans) {
      if (plan.components.size() == 0) return zc::none;
      if (plan.mode == facts::DropPlanMode::Open && plan.components.size() != 1) return zc::none;
      for (size_t index = 0; index < plan.components.size(); ++index) {
        const auto factOrdinal = plan.components[index].factOrdinal;
        if (factOrdinal >= facts.size()) return zc::none;
        discharged[factOrdinal] = true;

        // Components must be in reverse declaration order so each child is
        // pre-consumed before its parent's action.
        if (index > 0) {
          const auto previousOrdinal = plan.components[index - 1].factOrdinal;
          if (facts[previousOrdinal].declarationOrdinal <= facts[factOrdinal].declarationOrdinal) {
            return zc::none;
          }
        }
      }

      ZC_IF_SOME(obligationIndex, findLinearObligation(obligations, plan.subject)) {
        if (consumedObligations[obligationIndex] || plan.mode != facts::DropPlanMode::Closed ||
            plan.components.size() != 1)
          return zc::none;
        consumedObligations[obligationIndex] = true;
        if (!elaborateLinear(resourceFunction, obligations[obligationIndex], plan, discharges))
          return zc::none;
      } else {
        for (const auto& step : plan.components) {
          const auto& fact = facts[step.factOrdinal];
          if (fact.requirement != facts::DropRequirement::Logical) return zc::none;
          const auto& path =
              plan.components.size() == 1 ? plan.subject.origin : fact.subject.origin;
          const size_t first = carriers.size();
          addCarrier(carriers, path, fact);
          // Closed plans preserve the introduction subject. Grow a worklist
          // from each new action-free carrier to its move destinations.
          if (step.action != zc::none) continue;
          for (size_t i = first; i < carriers.size(); ++i) {
            for (const auto& transfer : resourceFunction.transfers) {
              if (equalMovePath(carriers[i].place, transfer.from))
                addCarrier(carriers, transfer.to, fact);
            }
          }
        }
      }
    }
    if (!carriers.empty()) {
      if (initFunction == nullptr ||
          !appendLogicalDischarges(*mirFunction, *initFunction, carriers, discharges, identities)) {
        return zc::none;
      }
    }

    // Every pending drop obligation must have a complete discharge path.
    for (bool done : discharged) {
      if (!done) return zc::none;
    }
    // Every Positive Linear obligation must be consumed by the emitted cleanup.
    for (bool consumed : consumedObligations) {
      if (!consumed) return zc::none;
    }
  }
  return discharges;
}

/// \brief Match each discharge to its exact introduction and reached carrier.
/// Different components or generations can share one static call or return.
bool cleanupConsumed(const DropElaboratedMir& elaborated) {
  const auto discharges = elaborated.discharges();
  size_t expected = 0;
  for (const auto& function : elaborated.checkedMir().facts().resources().functions()) {
    for (const auto& obligation : function.linearObligations) {
      for (const auto& consumption : obligation.consumptions) {
        ++expected;
        size_t matches = 0;
        for (const auto& discharge : discharges) {
          if (discharge.event != consumption.event || discharge.components.size() != 1 ||
              !equalMovePath(discharge.place, consumption.place))
            continue;
          const auto& subject = discharge.components[0].subject;
          if (subject.introduction != obligation.key.introduction ||
              !equalMovePath(subject.origin, obligation.key.place))
            continue;
          ZC_IF_SOME(link, discharge.linearConsume) {
            if (link.event == consumption.event && link.kind == consumption.kind &&
                equalMovePath(link.place, consumption.place))
              ++matches;
          }
        }
        if (matches != 1) return false;
      }
    }
  }
  size_t actual = 0;
  for (const auto& discharge : discharges) actual += discharge.linearConsume != zc::none;
  return expected == actual;
}

}  // namespace

struct DropElaboratedMir::Impl final {
  Impl(CheckedMir&& checked, zc::Vector<DropDischargeRecord>&& discharges) noexcept
      : semanticContext(checked.semanticContext()),
        contextFingerprint(checked.contextFingerprint().clone()),
        module(checked.module()),
        checked(zc::mv(checked)),
        discharges(zc::mv(discharges)) {}

  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  CheckedMir checked;
  zc::Vector<DropDischargeRecord> discharges;
};

DropElaboratedMir::DropElaboratedMir(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
DropElaboratedMir::~DropElaboratedMir() noexcept(false) = default;
DropElaboratedMir::DropElaboratedMir(DropElaboratedMir&&) noexcept = default;
DropElaboratedMir& DropElaboratedMir::operator=(DropElaboratedMir&&) noexcept = default;

identity::SemanticContextBrand DropElaboratedMir::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& DropElaboratedMir::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId DropElaboratedMir::module() const noexcept { return impl->module; }
const CheckedMir& DropElaboratedMir::checkedMir() const noexcept { return impl->checked; }
zc::ArrayPtr<const DropDischargeRecord> DropElaboratedMir::discharges() const noexcept {
  return impl->discharges.asPtr();
}
CheckedMir DropElaboratedMir::takeCheckedMir() && noexcept { return zc::mv(impl->checked); }

ir::IrOperationResult<DropElaboratedMir> DropElaborator::elaborateDrops(
    CheckedMir&& checked,
    const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& repository) {
  const auto& builtMir = checked.builtMir();
  const auto identities = retainIdentityAuthority(builtMir);
  if (!recheckLineage(checked, repository)) {
    return reject<DropElaboratedMir>(builtMir, identities, ir::IrFailureKind::InputRevisionMismatch,
                                     0);
  }
  auto discharges = DropElaborator::computeDischarges(
      checked.facts().resources().functions(), builtMir.functions(),
      checked.facts().initialization().functions(), identities);
  if (discharges == zc::none) {
    return reject<DropElaboratedMir>(builtMir, identities, ir::IrFailureKind::InvalidCleanup, 1);
  }
  ZC_IF_SOME(value, discharges) {
    return ir::IrOperationResult<DropElaboratedMir>::verified(
        DropElaboratedMir(zc::heap<DropElaboratedMir::Impl>(zc::mv(checked), zc::mv(value))));
  }
  ZC_UNREACHABLE
}

zc::Maybe<zc::Vector<DropDischargeRecord>> DropElaborator::computeDischarges(
    zc::ArrayPtr<const facts::ResourceFunction> resources,
    zc::ArrayPtr<const mir::MirFunction> mirFunctions,
    zc::ArrayPtr<const facts::InitializationFunction> initialization,
    zc::Maybe<const checker::CheckerIdentityAuthority&> identities) {
  return elaborateResources(resources, mirFunctions, initialization, identities);
}

bool DropElaborator::recheckLineage(
    const CheckedMir& checked,
    const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& capability) {
  const auto& builtMir = checked.builtMir();
  const auto& overlay = checked.eventOverlay();
  const auto& facts = checked.facts();
  const auto& lease = builtMir.borrowEvidenceLease();
  const auto evidence = capability.lookup(lease);
  return matches(builtMir, overlay, facts, lease, capability, evidence) &&
         builtMir.matchesBorrowEvidenceInput(lease, capability);
}

checker::CheckerIdentityAuthority DropElaborator::retainIdentityAuthority(
    const mir::VerifiedBuiltMir& builtMir) {
  return builtMir.retainIdentityAuthority();
}

struct CoroutineElaboratedMir::Impl final {
  explicit Impl(DropElaboratedMir&& elaborated) noexcept : elaborated(zc::mv(elaborated)) {}

  DropElaboratedMir elaborated;
};

CoroutineElaboratedMir::CoroutineElaboratedMir(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
CoroutineElaboratedMir::~CoroutineElaboratedMir() noexcept(false) = default;
CoroutineElaboratedMir::CoroutineElaboratedMir(CoroutineElaboratedMir&&) noexcept = default;
CoroutineElaboratedMir& CoroutineElaboratedMir::operator=(CoroutineElaboratedMir&&) noexcept =
    default;

identity::SemanticContextBrand CoroutineElaboratedMir::semanticContext() const noexcept {
  return impl->elaborated.semanticContext();
}
const identity::ContextFingerprint& CoroutineElaboratedMir::contextFingerprint() const noexcept {
  return impl->elaborated.contextFingerprint();
}
identity::ModuleId CoroutineElaboratedMir::module() const noexcept {
  return impl->elaborated.module();
}
zc::ArrayPtr<const DropDischargeRecord> CoroutineElaboratedMir::discharges() const noexcept {
  return impl->elaborated.discharges();
}
DropElaboratedMir CoroutineElaboratedMir::takeDropElaboratedMir() && noexcept {
  return zc::mv(impl->elaborated);
}
CheckedMir CoroutineElaboratedMir::takeCheckedMir() && noexcept {
  return zc::mv(impl->elaborated).takeCheckedMir();
}

ir::IrOperationResult<CoroutineElaboratedMir> CoroutineElaborator::elaborateCoroutines(
    DropElaboratedMir&& elaborated,
    const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& repository) {
  const auto& builtMir = elaborated.checkedMir().builtMir();
  const auto identities = DropElaborator::retainIdentityAuthority(builtMir);
  if (!DropElaborator::recheckLineage(elaborated.checkedMir(), repository)) {
    return reject<CoroutineElaboratedMir>(builtMir, identities,
                                          ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  // The current MIR subset admits no coroutine suspension points: the closed
  // terminator algebra (Return, Unreachable, Call) cannot represent one. A
  // future coroutine subset must extend the algebra and reject any suspension
  // point here before publication.
  return ir::IrOperationResult<CoroutineElaboratedMir>::verified(
      CoroutineElaboratedMir(zc::heap<CoroutineElaboratedMir::Impl>(zc::mv(elaborated))));
}

struct VerifiedExecutableMir::Impl final {
  explicit Impl(CoroutineElaboratedMir&& elaborated) noexcept : elaborated(zc::mv(elaborated)) {}

  CoroutineElaboratedMir elaborated;
};

VerifiedExecutableMir::VerifiedExecutableMir(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedExecutableMir::~VerifiedExecutableMir() noexcept(false) = default;
VerifiedExecutableMir::VerifiedExecutableMir(VerifiedExecutableMir&&) noexcept = default;
VerifiedExecutableMir& VerifiedExecutableMir::operator=(VerifiedExecutableMir&&) noexcept = default;

identity::SemanticContextBrand VerifiedExecutableMir::semanticContext() const noexcept {
  return impl->elaborated.semanticContext();
}
const identity::ContextFingerprint& VerifiedExecutableMir::contextFingerprint() const noexcept {
  return impl->elaborated.contextFingerprint();
}
identity::ModuleId VerifiedExecutableMir::module() const noexcept {
  return impl->elaborated.module();
}
zc::ArrayPtr<const DropDischargeRecord> VerifiedExecutableMir::discharges() const noexcept {
  return impl->elaborated.discharges();
}
CheckedMir VerifiedExecutableMir::takeCheckedMir() && noexcept {
  return zc::mv(impl->elaborated).takeCheckedMir();
}

ir::IrOperationResult<VerifiedExecutableMir> ExecutableMirVerifier::verifyExecutableMir(
    CoroutineElaboratedMir&& elaborated,
    const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& repository) {
  const auto& dropElaborated = elaborated.impl->elaborated;
  const auto& builtMir = dropElaborated.checkedMir().builtMir();
  const auto identities = DropElaborator::retainIdentityAuthority(builtMir);
  if (!DropElaborator::recheckLineage(dropElaborated.checkedMir(), repository)) {
    return reject<VerifiedExecutableMir>(builtMir, identities,
                                         ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  if (!cleanupConsumed(dropElaborated)) {
    return reject<VerifiedExecutableMir>(builtMir, identities, ir::IrFailureKind::InvalidCleanup,
                                         1);
  }
  return ir::IrOperationResult<VerifiedExecutableMir>::verified(
      VerifiedExecutableMir(zc::heap<VerifiedExecutableMir::Impl>(zc::mv(elaborated))));
}

}  // namespace zomlang::compiler::ownership
