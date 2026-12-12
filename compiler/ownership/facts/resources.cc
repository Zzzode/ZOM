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

#include "compiler/ownership/facts/resources.h"

#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/flow-subset.h"
#include "compiler/ownership/facts/linear-analysis.h"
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

template <typename Result>
ir::IrOperationResult<Result> rejectInvariant(const mir::VerifiedBuiltMir& builtMir,
                                              const checker::CheckerIdentityAuthority& identities,
                                              ir::IrFailureKind kind, uint32_t ordinal) {
  identity::DefId definition;
  if (builtMir.functions().size() != 0) definition = builtMir.functions()[0].owner;
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::ProofValidation,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Resource fact failure fallback must be legal");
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

using ownership::detail::equalPlace;

bool positive(const MarkerUseKey& key, const FunctionEventOverlay& overlay) {
  for (const auto& use : overlay.markerUses) {
    if (use.key.event != key.event || use.key.marker != key.marker ||
        use.key.subject != key.subject ||
        use.key.markerPolicyRevision.digest() != key.markerPolicyRevision.digest() ||
        use.key.coherenceRevision.digest() != key.coherenceRevision.digest()) {
      continue;
    }
    return use.decision.is<MarkerDecisionPositive>();
  }
  return false;
}

bool containsMovePath(const VerifiedMovePaths& movePaths, identity::DefId owner,
                      const mir::MirPlace& place) {
  for (const auto& function : movePaths.functions()) {
    if (function.owner != owner) continue;
    for (const auto& fact : function.facts) {
      if (fact.key.owner == owner && equalPlace(fact.key.place, place)) return true;
    }
    return false;
  }
  return false;
}

bool inputsMatch(const VerifiedMovePaths& movePaths, const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay) {
  return movePaths.semanticContext() == builtMir.semanticContext() &&
         movePaths.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         movePaths.module() == builtMir.module() &&
         movePaths.builtRevision().digest() == builtMir.revision().digest() &&
         movePaths.overlayRevision() == overlay.revision() &&
         builtMir.semanticContext() == overlay.semanticContext() &&
         builtMir.contextFingerprint().digest() == overlay.contextFingerprint().digest() &&
         builtMir.module() == overlay.module() &&
         builtMir.checkedFactsRevision().digest() == overlay.checkedFactsRevision().digest() &&
         builtMir.revision().digest() == overlay.builtRevision().digest();
}

bool allFunctionsAdmitted(const mir::VerifiedBuiltMir& builtMir) {
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    if (!isAdmittedFlowSubset(function)) return false;
  }
  return true;
}

}  // namespace

namespace detail {

zc::Maybe<DropRequirement> requirement(const LogicalDropPlanComponent& component,
                                       const FunctionEventOverlay& overlay) {
  const bool copy = positive(component.copyDecision, overlay);
  const bool linear = positive(component.linearDecision, overlay);
  if (component.dropAction != zc::none && copy) return zc::none;
  if (!copy && !linear) return DropRequirement::Logical;
  if (copy && linear) return DropRequirement::Linear;
  if (!copy && linear) return DropRequirement::LinearLogical;
  return zc::none;
}

}  // namespace detail

namespace {

bool sameActions(const zc::Maybe<LogicalDropAction>& left,
                 const zc::Maybe<LogicalDropAction>& right) {
  if (left == zc::none) return right == zc::none;
  if (right == zc::none) return false;
  ZC_IF_SOME(leftAction, left) {
    ZC_IF_SOME(rightAction, right) {
      if (leftAction.is<LogicalDropDeclaredAction>() !=
              rightAction.is<LogicalDropDeclaredAction>() ||
          leftAction.is<LogicalDropBuiltinAction>() != rightAction.is<LogicalDropBuiltinAction>()) {
        return false;
      }
      if (leftAction.is<LogicalDropDeclaredAction>()) {
        return leftAction.get<LogicalDropDeclaredAction>().deinitializer ==
               rightAction.get<LogicalDropDeclaredAction>().deinitializer;
      }
      if (leftAction.is<LogicalDropBuiltinAction>()) {
        return leftAction.get<LogicalDropBuiltinAction>().ownerType ==
               rightAction.get<LogicalDropBuiltinAction>().ownerType;
      }
      return leftAction.get<LogicalDropDynamicAction>().existentialType ==
             rightAction.get<LogicalDropDynamicAction>().existentialType;
    }
  }
  ZC_UNREACHABLE
}

bool sameMovePath(const MovePathKey& left, const MovePathKey& right) {
  return left.owner == right.owner && equalPlace(left.place, right.place);
}

zc::Maybe<uint32_t> resourceAt(const zc::Vector<ResourceFact>& facts,
                               const zc::Vector<DropTransfer>& transfers,
                               const zc::Vector<CastResourceRoute>& castRoutes,
                               const MovePathKey& place) {
  for (uint32_t ordinal = 0; ordinal < facts.size(); ++ordinal) {
    MovePathKey current{facts[ordinal].subject.origin.owner,
                        facts[ordinal].subject.origin.place.clone()};
    for (const auto& transfer : transfers) {
      if (sameMovePath(current, transfer.from)) {
        current = MovePathKey{transfer.to.owner, transfer.to.place.clone()};
      }
    }
    for (const auto& route : castRoutes) {
      if (sameMovePath(current, route.from)) {
        current = MovePathKey{route.to.owner, route.to.place.clone()};
      }
    }
    if (sameMovePath(current, place)) return ordinal;
  }
  return zc::none;
}

struct MoveTransferInitialization final {
  MirEventKey event;
  mir::MirPlace source;
};

zc::Maybe<MoveTransferInitialization> moveTransferInitialization(const mir::MirFunction& function,
                                                                 const LogicalDropPlan& plan) {
  if (plan.initialization.location.owner != function.owner ||
      plan.initialization.location.point.kind() != MirPointKind::BeforeStatement ||
      plan.initialization.operandOrdinal != 2) {
    return zc::none;
  }
  const auto& point = plan.initialization.location.point.beforeStatementValue();
  for (const auto& block : function.blocks) {
    if (block.id != point.block || point.ordinal >= block.statements.size()) continue;
    const auto& statement = block.statements[point.ordinal];
    if (statement.kind() != mir::MirStatementKind::Assign) return zc::none;
    const auto& assignment = statement.assignmentValue();
    if (assignment.value.kind() != mir::MirRvalueKind::Use ||
        assignment.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        !equalPlace(assignment.destination, plan.root)) {
      return zc::none;
    }
    return MoveTransferInitialization{
        MirEventKey{MirLocation{function.owner, MirPoint::beforeStatement(block.id, point.ordinal)},
                    0},
        assignment.value.useValue().operand.place().clone()};
  }
  return zc::none;
}

zc::Maybe<uint32_t> parameterEntryOrdinal(const mir::MirFunction& function,
                                          const mir::MirPlace& place) {
  if (place.projections().size() != 0) return zc::none;
  for (uint32_t ordinal = 0; ordinal < function.locals.size(); ++ordinal) {
    const auto& local = function.locals[ordinal];
    if (local.id == place.local() && local.kind == mir::MirLocalKind::Parameter &&
        local.type == place.rootType() && local.type == place.resultType()) {
      return ordinal;
    }
  }
  return zc::none;
}

bool isParameterRootTransfer(const LogicalDropPlan& plan, const LogicalDropPlanComponent& component,
                             const MoveTransferInitialization& transfer) {
  return transfer.source.projections().size() == 0 && equalPlace(plan.root, component.place) &&
         component.valueType == transfer.source.resultType();
}

zc::Maybe<zc::Vector<ResourceFunction>> derive(const VerifiedMovePaths& movePaths,
                                               const mir::VerifiedBuiltMir& builtMir,
                                               const VerifiedOwnershipEventOverlay& overlay,
                                               zc::Maybe<const VerifiedFlow&> flow) {
  zc::Maybe<VerifiedFlow> localFlow;
  zc::Vector<ResourceFunction> functions;
  const bool scopedDropPlans = aggregate_detail::hasClosureEnvironment(builtMir.functions());
  for (const auto& mirFunction : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(mirFunction)) continue;
    zc::HashSet<uint32_t> scopedTemporaries;
    for (const auto& block : mirFunction.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::StorageDead) continue;
        const auto local = statement.storageLocal();
        if (mirFunction.locals[local.ordinal() - 1].kind == mir::MirLocalKind::Temporary &&
            !scopedTemporaries.contains(local.ordinal())) {
          scopedTemporaries.insert(local.ordinal());
        }
      }
    }
    zc::Maybe<const FunctionEventOverlay&> overlayFunction;
    for (const auto& candidate : overlay.functions()) {
      if (candidate.owner == mirFunction.owner) {
        overlayFunction = candidate;
        break;
      }
    }
    if (overlayFunction == zc::none) { return zc::none; }
    ZC_IF_SOME(value, overlayFunction) {
      bool hasLinear = false;
      zc::Vector<ResourceFact> facts;
      zc::Vector<DropTransfer> transfers;
      zc::Vector<CastResourceRoute> castRoutes;
      zc::Vector<DropPlan> dropPlans;
      for (uint32_t pass = 0; pass < 2; ++pass) {
        for (const auto& plan : value.logicalDropPlans) {
          if (plan.initialization.location.owner != mirFunction.owner ||
              !containsMovePath(movePaths, mirFunction.owner, plan.root)) {
            return zc::none;
          }
          auto transfer = moveTransferInitialization(mirFunction, plan);
          if ((pass == 0 && transfer != zc::none) || (pass == 1 && transfer == zc::none)) {
            continue;
          }
          zc::Maybe<uint32_t> parameterOrdinal;
          if (transfer != zc::none) {
            ZC_IF_SOME(transferValue, transfer) {
              parameterOrdinal = parameterEntryOrdinal(mirFunction, transferValue.source);
            }
          }
          zc::Vector<DropPlanComponent> planComponents;
          zc::Maybe<DropResourceSubject> rootSubject;
          for (const auto& component : plan.components) {
            if (!containsMovePath(movePaths, mirFunction.owner, component.place)) {
              return zc::none;
            }
            auto componentRequirement = detail::requirement(component, value);
            if (componentRequirement == zc::none) { return zc::none; }
            ZC_IF_SOME(expectedRequirement, componentRequirement) {
              // Linear component origins and their projected transfers depend on
              // every reaching carrier. Derive them together over the verified CFG.
              if (expectedRequirement != DropRequirement::Logical) {
                hasLinear = true;
                continue;
              }
              auto introduction = plan.initialization;
              auto origin = MovePathKey{mirFunction.owner, component.place.clone()};
              zc::Maybe<identity::SemanticTypeId> castOriginType;
              zc::Maybe<uint32_t> factOrdinal;
              if (transfer != zc::none) {
                ZC_IF_SOME(transferValue, transfer) {
                  const auto source = MovePathKey{mirFunction.owner, transferValue.source.clone()};
                  const auto resource = resourceAt(facts, transfers, castRoutes, source);
                  if (isParameterRootTransfer(plan, component, transferValue) &&
                      parameterOrdinal != zc::none && resource == zc::none) {
                    ZC_IF_SOME(entryOrdinal, parameterOrdinal) {
                      introduction = MirEventKey{MirLocation{mirFunction.owner, MirPoint::entry()},
                                                 entryOrdinal};
                      origin = MovePathKey{source.owner, source.place.clone()};
                      transfers.add(
                          DropTransfer{MovePathKey{mirFunction.owner, transferValue.source.clone()},
                                       MovePathKey{mirFunction.owner, component.place.clone()},
                                       transferValue.event});
                    }
                  } else {
                    if (resource == zc::none) {
                      // A parameter root moved through a type-changing cast
                      // introduces the resource at the parameter entry and
                      // preserves its subject across the cast.
                      if (parameterOrdinal != zc::none &&
                          transferValue.source.projections().size() == 0 &&
                          equalPlace(plan.root, component.place)) {
                        ZC_IF_SOME(entryOrdinal, parameterOrdinal) {
                          introduction = MirEventKey{
                              MirLocation{mirFunction.owner, MirPoint::entry()}, entryOrdinal};
                          origin = MovePathKey{source.owner, source.place.clone()};
                          castOriginType = transferValue.source.resultType();
                          castRoutes.add(CastResourceRoute{
                              DropResourceSubject{introduction,
                                                  MovePathKey{source.owner, source.place.clone()},
                                                  transferValue.source.resultType()},
                              MovePathKey{mirFunction.owner, transferValue.source.clone()},
                              MovePathKey{mirFunction.owner, component.place.clone()},
                              transferValue.event});
                        }
                      } else {
                        continue;
                      }
                    } else {
                      ZC_IF_SOME(resourceOrdinal, resource) {
                        const auto& sourceFact = facts[resourceOrdinal];
                        if (sourceFact.requirement != expectedRequirement ||
                            !sameActions(sourceFact.dropAction, component.dropAction)) {
                          return zc::none;
                        }
                        if (sourceFact.subject.originType != component.valueType) {
                          // Type-changing cast: preserve the resource subject
                          // across the cast and record the exact route.
                          castRoutes.add(CastResourceRoute{
                              sourceFact.subject.clone(),
                              MovePathKey{mirFunction.owner, transferValue.source.clone()},
                              MovePathKey{mirFunction.owner, component.place.clone()},
                              transferValue.event});
                        } else {
                          transfers.add(DropTransfer{
                              MovePathKey{mirFunction.owner, transferValue.source.clone()},
                              MovePathKey{mirFunction.owner, component.place.clone()},
                              transferValue.event});
                        }
                        factOrdinal = resourceOrdinal;
                      }
                    }
                  }
                }
              }
              if (factOrdinal == zc::none) {
                factOrdinal = static_cast<uint32_t>(facts.size());
                identity::SemanticTypeId subjectType = component.valueType;
                if (castOriginType != zc::none) subjectType = ZC_ASSERT_NONNULL(castOriginType);
                facts.add(ResourceFact{
                    DropResourceSubject{introduction, zc::mv(origin), subjectType},
                    expectedRequirement, component.dropAction, component.declarationOrdinal});
              }
              ZC_IF_SOME(ordinal, factOrdinal) {
                if (expectedRequirement == DropRequirement::Logical &&
                    (scopedDropPlans || scopedTemporaries.contains(plan.root.local().ordinal()))) {
                  zc::Vector<DropPlanComponent> components;
                  components.add(DropPlanComponent{ordinal, component.dropAction});
                  dropPlans.add(DropPlan{
                      DropResourceSubject{plan.initialization,
                                          MovePathKey{mirFunction.owner, component.place.clone()},
                                          component.valueType},
                      DropPlanMode::Open, zc::mv(components)});
                  continue;
                }
                if (rootSubject == zc::none && equalPlace(component.place, plan.root)) {
                  rootSubject = facts[ordinal].subject.clone();
                }
                planComponents.add(DropPlanComponent{ordinal, component.dropAction});
              }
            }
          }
          ZC_IF_SOME(subject, rootSubject) {
            dropPlans.add(DropPlan{zc::mv(subject), DropPlanMode::Closed, zc::mv(planComponents)});
          } else if (planComponents.size() > 0) {
            // The projection fold omitted the root (a Linear- root whose
            // children carry the drop obligations). Build a subject from the
            // plan's root so the children's facts receive a discharge plan.
            dropPlans.add(
                DropPlan{DropResourceSubject{plan.initialization,
                                             MovePathKey{mirFunction.owner, plan.root.clone()},
                                             plan.root.resultType()},
                         DropPlanMode::Closed, zc::mv(planComponents)});
          }
        }
      }
      auto& resources = functions.add(ResourceFunction{mirFunction.owner,
                                                       zc::mv(facts),
                                                       zc::mv(transfers),
                                                       zc::mv(castRoutes),
                                                       zc::mv(dropPlans),
                                                       {},
                                                       {},
                                                       {},
                                                       {},
                                                       {}});
      if (hasLinear) {
        // Standalone resource construction can materialize its own flow. The
        // session shares the verified graph with initialization and loans.
        if (flow == zc::none) {
          auto graph = FlowBuilder::build(builtMir, overlay);
          if (!graph.isVerified()) return zc::none;
          localFlow = zc::mv(graph).takeVerified();
          flow = ZC_ASSERT_NONNULL(localFlow);
        }
        if (!detail::buildLinear(resources, mirFunction, value, ZC_ASSERT_NONNULL(flow))) {
          return zc::none;
        }
      }
    }
  }
  return functions;
}

}  // namespace

struct VerifiedOwnershipResourceFacts::Impl final {
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  mir::MirRevisionId builtRevision;
  EventOverlayRevision overlayRevision;
  zc::Vector<ResourceFunction> functions;
};

VerifiedOwnershipResourceFacts::VerifiedOwnershipResourceFacts(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedOwnershipResourceFacts::~VerifiedOwnershipResourceFacts() noexcept(false) = default;
VerifiedOwnershipResourceFacts::VerifiedOwnershipResourceFacts(
    VerifiedOwnershipResourceFacts&&) noexcept = default;
VerifiedOwnershipResourceFacts& VerifiedOwnershipResourceFacts::operator=(
    VerifiedOwnershipResourceFacts&&) noexcept = default;
identity::SemanticContextBrand VerifiedOwnershipResourceFacts::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedOwnershipResourceFacts::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedOwnershipResourceFacts::module() const noexcept { return impl->module; }
const mir::MirRevisionId& VerifiedOwnershipResourceFacts::builtRevision() const noexcept {
  return impl->builtRevision;
}
const EventOverlayRevision& VerifiedOwnershipResourceFacts::overlayRevision() const noexcept {
  return impl->overlayRevision;
}
zc::ArrayPtr<const ResourceFunction> VerifiedOwnershipResourceFacts::functions() const noexcept {
  return impl->functions.asPtr();
}

ir::IrOperationResult<VerifiedOwnershipResourceFacts> ResourceBuilder::build(
    const VerifiedMovePaths& movePaths, const mir::VerifiedBuiltMir& builtMir,
    const VerifiedOwnershipEventOverlay& overlay, zc::Maybe<const VerifiedFlow&> flow) {
  const auto identities = builtMir.retainIdentityAuthority();
  if (!inputsMatch(movePaths, builtMir, overlay) ||
      (flow != zc::none && !detail::matchesFlow(ZC_ASSERT_NONNULL(flow), builtMir, overlay))) {
    return rejectInvariant<VerifiedOwnershipResourceFacts>(
        builtMir, identities, ir::IrFailureKind::InputRevisionMismatch, 0);
  }
  if (!allFunctionsAdmitted(builtMir)) {
    return rejectInvariant<VerifiedOwnershipResourceFacts>(
        builtMir, identities, ir::IrFailureKind::InvalidControlFlow, 2);
  }
  auto functions = derive(movePaths, builtMir, overlay, flow);
  if (functions == zc::none) {
    return rejectInvariant<VerifiedOwnershipResourceFacts>(
        builtMir, identities, ir::IrFailureKind::InvalidOwnershipProof, 1);
  }
  ZC_IF_SOME(value, functions) {
    return ir::IrOperationResult<VerifiedOwnershipResourceFacts>::verified(
        VerifiedOwnershipResourceFacts(
            zc::heap<VerifiedOwnershipResourceFacts::Impl>(VerifiedOwnershipResourceFacts::Impl{
                builtMir.semanticContext(), builtMir.contextFingerprint().clone(),
                builtMir.module(), builtMir.revision(), overlay.revision(), zc::mv(value)})));
  }
  ZC_UNREACHABLE
}

LinearSourceVerificationResult LinearSourceVerifier::reject(
    const mir::VerifiedBuiltMir& builtMir, const checker::CheckerIdentityAuthority& identities,
    ir::IrFailureKind kind, uint32_t ordinal) {
  auto rejected = rejectInvariant<LinearSourceAccepted>(builtMir, identities, kind, ordinal);
  if (rejected.isIdentityInvariantRejected()) {
    return LinearSourceVerificationResult::identityInvariantRejected(
        zc::mv(rejected).takeIdentityFailures());
  }
  if (rejected.isIrInvariantRejected()) {
    return LinearSourceVerificationResult::irInvariantRejected(
        zc::mv(rejected).takeInvariantFailures());
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::ownership::facts
