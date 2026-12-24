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

#include "compiler/ownership/overlay/ownership-event-overlay.h"

#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/overlay/overlay-internal.h"
#include "zc/core/hash.h"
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

template <typename VerifiedValue>
ir::IrOperationResult<VerifiedValue> rejectOwnership(
    ir::IrFailurePhase phase, ir::IrFailureKind kind, identity::ModuleId module,
    zc::Maybe<identity::DefId> definition, const checker::CheckerIdentityAuthority& identities,
    uint32_t ordinal, zc::Vector<uint32_t>&& fieldPath = zc::Vector<uint32_t>()) {
  AuthorityIdentityResolver resolver(identities);
  if (definition == zc::none) {
    zc::Vector<identity::IdentityInvariant> failures;
    failures.add(invalidIdentity(identity::IdentityAllocationPhase::Definition, ordinal));
    auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::identityInvariantRejected(zc::mv(values));
    }
    ZC_UNREACHABLE
  }
  identity::DefId owner;
  ZC_IF_SOME(value, definition) { owner = value; }
  auto fallback = ir::IrFailureFallbackContext::from(phase, ir::IrFailureOwner::definition(owner));
  ZC_IREQUIRE(fallback != zc::none, "Ownership event overlay failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  zc::Maybe<identity::SourceSpan> noSpan;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, phase, kind, ir::IrFailureOwner::definition(owner),
      zc::mv(noSite), ir::IrFailureDetail::none(), zc::mv(noSpan), zc::mv(fieldPath), ordinal);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    if (admitted.is<ir::IdentityRejectedIrFailureDescriptor>()) {
      zc::Vector<identity::IdentityInvariant> failures;
      failures.add(zc::mv(admitted).get<ir::IdentityRejectedIrFailureDescriptor>().failure);
      auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
      ZC_IF_SOME(values, sorted) {
        return ir::IrOperationResult<VerifiedValue>::identityInvariantRejected(zc::mv(values));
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
      return ir::IrOperationResult<VerifiedValue>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

zc::Maybe<identity::DefId> firstFunctionDefinition(const mir::VerifiedBuiltMir& builtMir) {
  if (builtMir.functions().size() != 0) return builtMir.functions()[0].owner;
  return zc::none;
}

bool hasExactOverlayInput(const EventOverlayInput& input) {
  const auto& admitted = input.admitted;
  const auto& checked = input.checked;
  const auto& hir = input.hir;
  const auto& built = input.built;
  const auto& body = input.body;
  const auto& bound = body.boundModule;
  const auto& admittedBound = admitted.boundModule();
  const auto& requirements = body.requirements;

  return admitted.semanticContext() == bound.semanticContext() &&
         admitted.semanticContext() == admittedBound.semanticContext() &&
         admitted.compilationUnit() == admittedBound.compilationUnit() &&
         admitted.crate() == admittedBound.crate() && admitted.module() == admittedBound.module() &&
         admitted.sourceFile() == admittedBound.sourceFile() &&
         admitted.semanticFingerprint().digest() == admittedBound.semanticFingerprint().digest() &&
         admitted.parsedModule().contentDigest() == admittedBound.parsedModule().contentDigest() &&
         admitted.parsedModule().receipt().digest() ==
             admittedBound.parsedModule().receipt().digest() &&
         admitted.module() == bound.module() && admitted.crate() == bound.crate() &&
         admitted.compilationUnit() == bound.compilationUnit() &&
         admitted.sourceFile() == bound.sourceFile() &&
         admitted.semanticFingerprint().digest() == bound.semanticFingerprint().digest() &&
         admitted.parsedModule().contentDigest() == bound.parsedModule().contentDigest() &&
         admitted.parsedModule().receipt().digest() == bound.parsedModule().receipt().digest() &&
         checked.semanticContext() == hir.semanticContext() &&
         checked.semanticContext() == built.semanticContext() &&
         checked.semanticContext() == bound.semanticContext() &&
         checked.contextFingerprint().digest() == hir.contextFingerprint().digest() &&
         checked.contextFingerprint().digest() == built.contextFingerprint().digest() &&
         checked.contextFingerprint().digest() == bound.semanticFingerprint().digest() &&
         checked.compilationUnit() == hir.compilationUnit() &&
         checked.compilationUnit() == built.compilationUnit() && checked.crate() == hir.crate() &&
         checked.crate() == built.crate() && checked.module() == hir.module() &&
         checked.module() == built.module() && checked.module() == bound.module() &&
         checked.sourceContentDigest() == hir.sourceContentDigest() &&
         checked.sourceContentDigest() == bound.parsedModule().contentDigest() &&
         checked.parsedModuleReceipt().digest() == hir.parsedModuleReceiptDigest() &&
         checked.parsedModuleReceipt().digest() == bound.parsedModule().receipt().digest() &&
         checked.checkedFactsRevision().digest() == hir.checkedFactsRevision().digest() &&
         checked.checkedFactsRevision().digest() == built.checkedFactsRevision().digest() &&
         checked.dispatchFactsRevision().digest() == hir.dispatchFactsRevision().digest() &&
         checked.dispatchFactsRevision().digest() == built.dispatchFactsRevision().digest() &&
         checked.borrowEvidenceRevision().digest() == hir.borrowEvidenceRevision().digest() &&
         checked.borrowEvidenceRevision().digest() == built.borrowEvidenceRevision().digest() &&
         body.identities.semanticContext() == checked.semanticContext() &&
         body.identities.fingerprint().digest() == checked.contextFingerprint().digest() &&
         body.signatureFacts.semanticContext() == checked.semanticContext() &&
         body.signatureFacts.contextFingerprint().digest() ==
             checked.contextFingerprint().digest() &&
         body.signatureFacts.module() == checked.module() &&
         body.signatureFacts.sourceContentDigest() == checked.sourceContentDigest() &&
         body.signatureFacts.parsedModuleReceipt().digest() ==
             checked.parsedModuleReceipt().digest() &&
         body.importedSignatures.semanticContext() == checked.semanticContext() &&
         body.importedSignatures.contextFingerprint().digest() ==
             checked.contextFingerprint().digest() &&
         body.importedSignatures.requester() == checked.module() &&
         body.coherence.semanticContext() == checked.semanticContext() &&
         body.coherence.contextFingerprint().digest() == checked.contextFingerprint().digest() &&
         body.signatureFacts.markerPolicyRegistryRevision().digest() ==
             body.coherence.markerPolicyRegistryRevision().digest() &&
         body.standardMarkers.context() == checked.semanticContext() &&
         body.standardMarkers.fingerprint().digest() == checked.contextFingerprint().digest() &&
         body.semanticTypes.context() == checked.semanticContext() &&
         requirements.semanticContext() == checked.semanticContext() &&
         requirements.module() == checked.module() &&
         requirements.sourceContentDigest() == checked.sourceContentDigest() &&
         requirements.parsedModuleReceipt().digest() == checked.parsedModuleReceipt().digest();
}

bool validBlock(const mir::MirFunction& function, mir::MirBlockId block) {
  return block.isValid() && block.ordinal() <= function.blocks.size();
}

bool validEdge(const mir::MirFunction& function, const MirEdgePoint& edge) {
  if (!validBlock(function, edge.from) || !validBlock(function, edge.to)) return false;
  const auto& terminator = function.blocks[edge.from.ordinal() - 1].terminator;
  const auto callEdge = [&](const auto& call) {
    if (edge.edgeOrdinal == 0) return edge.to == call.normalTarget;
    return edge.edgeOrdinal == 1 && call.unwindTarget == edge.to;
  };
  switch (terminator.kind()) {
    case mir::MirTerminatorKind::Goto:
      return edge.edgeOrdinal == 0 && edge.to == terminator.gotoValue().target;
    case mir::MirTerminatorKind::SwitchInt: {
      const auto& branch = terminator.switchIntValue();
      if (edge.edgeOrdinal < branch.arms.size()) {
        return edge.to == branch.arms[edge.edgeOrdinal].target;
      }
      return edge.edgeOrdinal == branch.arms.size() && edge.to == branch.defaultTarget;
    }
    case mir::MirTerminatorKind::Call:
      return callEdge(terminator.callValue());
    case mir::MirTerminatorKind::IndirectCall:
      return callEdge(terminator.indirectCallValue());
    case mir::MirTerminatorKind::CodePointerCall:
      return callEdge(terminator.codePointerCallValue());
    case mir::MirTerminatorKind::TaskSpawn:
      return edge.edgeOrdinal == 0 && edge.to == terminator.taskSpawnValue().normalTarget;
    case mir::MirTerminatorKind::TaskJoin:
      return edge.edgeOrdinal == 0 && edge.to == terminator.taskJoinValue().normalTarget;
    case mir::MirTerminatorKind::Return:
    case mir::MirTerminatorKind::Unreachable:
      return false;
  }
  ZC_UNREACHABLE
}

}  // namespace

namespace overlay_detail {

static bool isPlacePrefix(const mir::MirPlace& left, const mir::MirPlace& right) {
  if (left.local() != right.local() || left.rootType() != right.rootType() ||
      left.projections().size() > right.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < left.projections().size(); ++index) {
    const auto& lp = left.projections()[index];
    const auto& rp = right.projections()[index];
    if (lp.kind() != rp.kind() || lp.inputType() != rp.inputType() ||
        lp.resultType() != rp.resultType()) {
      return false;
    }
    switch (lp.kind()) {
      case mir::MirProjectionKind::Field:
        if (lp.fieldValue().field != rp.fieldValue().field) return false;
        break;
      case mir::MirProjectionKind::Index:
        if (lp.indexValue().index != rp.indexValue().index) return false;
        break;
      case mir::MirProjectionKind::Dereference:
        break;
      case mir::MirProjectionKind::Downcast:
        if (lp.downcastValue().variant != rp.downcastValue().variant) return false;
        break;
      case mir::MirProjectionKind::PositionalField:
        if (lp.positionalFieldValue() != rp.positionalFieldValue()) return false;
        break;
      case mir::MirProjectionKind::Subslice:
        if (lp.subsliceValue().first != rp.subsliceValue().first ||
            lp.subsliceValue().pastLast != rp.subsliceValue().pastLast) {
          return false;
        }
        break;
    }
  }
  return true;
}

bool sameMirPlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  return left.projections().size() == right.projections().size() &&
         left.resultType() == right.resultType() && isPlacePrefix(left, right);
}

/// \brief Returns true when a move assignment reinterprets a value to a different type.
///
/// A type-changing move is the MIR projection of a checked-cast transmute: the
/// operand's bits are preserved but its result type differs from the destination.
/// The overlay emits cast-carrier roles and a resource plan for each such move.
bool isTypeChangingMove(const mir::MirAssignmentStatement& assignment) {
  if (assignment.value.kind() != mir::MirRvalueKind::Use) return false;
  const auto& operand = assignment.value.useValue().operand;
  if (operand.kind() != mir::MirOperandKind::Move) return false;
  return operand.place().resultType() != assignment.destination.resultType();
}

/// \brief Builds one verified cast-resource plan for a type-changing move assignment.
///
/// The carrier is initialized at the source event and transferred at the commit
/// event. A type-changing move has no failure edge, so the mode is Guaranteed and
/// the route proof is Identity (the resource subject is preserved unchanged).
zc::Maybe<VerifiedCastResourcePlanFact> buildCastResourcePlan(
    const mir::MirFunction& function, const mir::MirBasicBlock& block, uint32_t statementOrdinal,
    const mir::MirAssignmentStatement& assignment) {
  const MirEventKey carrierEvent{
      MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)}, 0};
  const MirEventKey successEvent{
      MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)},
      aggregate_detail::assignmentCommitOrdinal(assignment.value)};
  if (assignment.value.kind() == mir::MirRvalueKind::Erase) {
    const auto& erase = assignment.value.eraseValue();
    if (erase.source.kind() == mir::MirOperandKind::Constant) return zc::none;
    zc::Vector<CastResourceRoute> routes;
    routes.add(CastResourceRoute{erase.source.place().clone(), assignment.destination.clone(),
                                 CastResourceRouteProof(CastResourceRouteIdentity{})});
    return VerifiedCastResourcePlanFact{CastCarrierKey{carrierEvent},
                                        checker::checked::CastMode::Guaranteed,
                                        checker::checked::CastKind::DynErase,
                                        erase.sourceType,
                                        erase.targetType,
                                        assignment.destination.resultType(),
                                        carrierEvent,
                                        successEvent,
                                        zc::mv(routes)};
  }
  if (assignment.value.kind() != mir::MirRvalueKind::Use) return zc::none;
  const auto& operand = assignment.value.useValue().operand;
  if (operand.kind() == mir::MirOperandKind::Constant) return zc::none;
  zc::Vector<CastResourceRoute> routes;
  routes.add(CastResourceRoute{operand.place().clone(), assignment.destination.clone(),
                               CastResourceRouteProof(CastResourceRouteIdentity{})});
  return VerifiedCastResourcePlanFact{CastCarrierKey{carrierEvent},
                                      checker::checked::CastMode::Guaranteed,
                                      checker::checked::CastKind::RawPointerReinterpret,
                                      operand.place().resultType(),
                                      assignment.destination.resultType(),
                                      assignment.destination.resultType(),
                                      carrierEvent,
                                      successEvent,
                                      zc::mv(routes)};
}

}  // namespace overlay_detail

bool isOwnershipPointInFunction(const MirPoint& point, const mir::MirFunction& function) {
  switch (point.kind()) {
    case MirPointKind::Entry:
      return true;
    case MirPointKind::BeforeStatement: {
      const auto& statement = point.beforeStatementValue();
      return validBlock(function, statement.block) &&
             statement.ordinal < function.blocks[statement.block.ordinal() - 1].statements.size();
    }
    case MirPointKind::AfterStatement: {
      const auto& statement = point.afterStatementValue();
      return validBlock(function, statement.block) &&
             statement.ordinal < function.blocks[statement.block.ordinal() - 1].statements.size();
    }
    case MirPointKind::BeforeTerminator:
      return validBlock(function, point.beforeTerminatorValue().block);
    case MirPointKind::Edge:
      return validEdge(function, point.edgeValue());
    case MirPointKind::Exit: {
      const auto& exit = point.exitValue();
      if (!validBlock(function, exit.block)) return false;
      const auto terminator = function.blocks[exit.block.ordinal() - 1].terminator.kind();
      return (exit.kind == MirExitKind::Return && terminator == mir::MirTerminatorKind::Return) ||
             (exit.kind == MirExitKind::Unreachable &&
              terminator == mir::MirTerminatorKind::Unreachable);
    }
  }
  ZC_UNREACHABLE
}

zc::Maybe<ir::CompactSpan> sourceForEvent(const mir::MirFunction& function,
                                          const MirEventKey& event) {
  if (event.location.owner != function.owner ||
      !isOwnershipPointInFunction(event.location.point, function)) {
    return zc::none;
  }
  const auto& point = event.location.point;
  switch (point.kind()) {
    case MirPointKind::Entry:
      if (event.operandOrdinal >= function.locals.size()) return zc::none;
      return function.locals[event.operandOrdinal].sourceSpan;
    case MirPointKind::BeforeStatement: {
      const auto& statement = point.beforeStatementValue();
      return function.blocks[statement.block.ordinal() - 1]
          .statements[statement.ordinal]
          .sourceSpan();
    }
    case MirPointKind::AfterStatement: {
      const auto& statement = point.afterStatementValue();
      return function.blocks[statement.block.ordinal() - 1]
          .statements[statement.ordinal]
          .sourceSpan();
    }
    case MirPointKind::BeforeTerminator:
      return function.blocks[point.beforeTerminatorValue().block.ordinal() - 1]
          .terminator.sourceSpan();
    case MirPointKind::Edge:
      return function.blocks[point.edgeValue().from.ordinal() - 1].terminator.sourceSpan();
    case MirPointKind::Exit:
      return function.blocks[point.exitValue().block.ordinal() - 1].terminator.sourceSpan();
  }
  ZC_UNREACHABLE
}

bool isOwnershipPlaceInFunction(const mir::MirPlace& place, const mir::MirFunction& function,
                                const type::SemanticTypeStore& types) {
  const auto ordinal = place.local().ordinal();
  if (ordinal == 0 || ordinal > function.locals.size() ||
      place.rootType() != function.locals[ordinal - 1].type || !place.hasConsistentTypeChain()) {
    return false;
  }
  for (const auto& projection : place.projections()) {
    if (!types.get(projection.resultType()).is<type::SemanticTypeLookup>()) return false;
    if (projection.kind() == mir::MirProjectionKind::Index &&
        projection.indexValue().index.ordinal() > function.locals.size()) {
      return false;
    }
  }
  return true;
}

ir::IrOperationResult<EventOverlayCandidate> EventOverlayBuilder::build(
    const EventOverlayInput& input) {
  const auto& builtMir = input.built;
  const auto identities = builtMir.retainIdentityAuthority();
  const auto module = builtMir.module();
  if (!hasExactOverlayInput(input)) {
    return rejectOwnership<EventOverlayCandidate>(ir::IrFailurePhase::ProofValidation,
                                                  ir::IrFailureKind::InputRevisionMismatch, module,
                                                  firstFunctionDefinition(builtMir), identities, 0);
  }
  auto functions = [&]() -> zc::Maybe<zc::Vector<FunctionEventOverlay>> {
    auto proofInput = checker::marker::MarkerProofInput::from(input.body);
    if (proofInput == zc::none) return zc::none;
    checker::marker::MarkerProofEngine proofs(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
    return overlay_detail::projectCandidateFunctions(input, identities, proofs);
  }();
  if (functions == zc::none) {
    return rejectOwnership<EventOverlayCandidate>(ir::IrFailurePhase::ProofValidation,
                                                  ir::IrFailureKind::InvalidOwnershipProof, module,
                                                  firstFunctionDefinition(builtMir), identities, 0);
  }
  ZC_IF_SOME(value, functions) {
    return ir::IrOperationResult<EventOverlayCandidate>::verified(EventOverlayCandidate(
        builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
        builtMir.checkedFactsRevision(), builtMir.revision(), zc::mv(value)));
  }
  ZC_UNREACHABLE
}

namespace {

bool hasValidType(const type::SemanticTypeStore& types, identity::SemanticTypeId id) {
  return types.get(id).is<type::SemanticTypeLookup>();
}

bool validMarkerDecision(const MarkerUse& use) {
  const auto matches = [&](const checker::signature::MarkerFact& fact,
                           checker::signature::Polarity polarity) {
    return fact.key.marker == use.key.marker && fact.key.subject == use.key.subject &&
           fact.polarity == polarity;
  };
  if (use.decision.is<MarkerDecisionPositive>()) {
    return matches(use.decision.get<MarkerDecisionPositive>().proof,
                   checker::signature::Polarity::Positive);
  }
  if (use.decision.is<MarkerDecisionExplicitNegative>()) {
    return matches(use.decision.get<MarkerDecisionExplicitNegative>().explicitFact,
                   checker::signature::Polarity::Negative);
  }
  return true;
}

bool isExistentialPlaceType(const type::SemanticTypeStore& types, identity::SemanticTypeId type) {
  const auto lookup = types.get(type);
  return lookup.is<type::SemanticTypeLookup>() &&
         lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ExistentialTypeData>();
}

bool validDropAction(const LogicalDropAction& action, identity::SemanticTypeId componentType,
                     const EventOverlayInput& input) {
  if (action.is<LogicalDropBuiltinAction>()) {
    return action.get<LogicalDropBuiltinAction>().ownerType == componentType;
  }
  if (action.is<LogicalDropDynamicAction>()) {
    if (action.get<LogicalDropDynamicAction>().existentialType != componentType) return false;
    const auto lookup = input.body.semanticTypes.get(componentType);
    return lookup.is<type::SemanticTypeLookup>() &&
           lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ExistentialTypeData>();
  }
  const auto deinitializer =
      input.body.identities.definition(action.get<LogicalDropDeclaredAction>().deinitializer);
  if (deinitializer == zc::none) return false;
  const auto& declaration = ZC_ASSERT_NONNULL(deinitializer).record();
  if (declaration.kind() != identity::DefinitionKind::Destructor ||
      declaration.owners().size() == 0) {
    return false;
  }
  const auto type = input.body.semanticTypes.get(componentType);
  if (!type.is<type::SemanticTypeLookup>()) return false;
  const auto& data = type.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) return false;
  const auto nominal =
      input.body.identities.definition(data.get<type::semantic::NominalTypeData>().definition);
  const auto owner = declaration.owners().back().definitionKey();
  return nominal != zc::none && owner != zc::none &&
         ZC_ASSERT_NONNULL(nominal).key() == ZC_ASSERT_NONNULL(owner);
}

// Drop discovery can introduce projections absent from the MIR operands.
// Check each positional step against its storage type before publishing it.
bool validDropField(const mir::MirPositionalFieldProjection& field,
                    const checker::body::BodyCheckingInput& input) {
  const auto lookup = input.semanticTypes.get(field.inputType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (data.is<type::semantic::TupleTypeData>()) {
    const auto& elements = data.get<type::semantic::TupleTypeData>().elements;
    return !field.variant.isValid() && field.index < elements.size() &&
           elements[field.index] == field.resultType;
  }
  if (data.is<type::semantic::FixedArrayTypeData>()) {
    const auto& array = data.get<type::semantic::FixedArrayTypeData>();
    return !field.variant.isValid() && field.index < array.length &&
           array.element == field.resultType;
  }
  if (data.is<type::semantic::ObjectTypeData>()) {
    const auto& fields = data.get<type::semantic::ObjectTypeData>().fields;
    return !field.variant.isValid() && field.index < fields.size() &&
           fields[field.index].presence == type::semantic::FieldPresence::Required &&
           fields[field.index].type == field.resultType;
  }
  if (data.is<type::semantic::UnionTypeData>()) {
    const auto& alternatives = data.get<type::semantic::UnionTypeData>().alternatives;
    return !field.variant.isValid() && field.index < alternatives.size() &&
           alternatives[field.index] == field.resultType;
  }
  if (!data.is<type::semantic::NominalTypeData>() || !field.variant.isValid() || field.index == 0)
    return false;
  using checker::signature::EnumVariantSignature;
  using checker::signature::NominalSignature;
  const auto signature =
      [&](identity::DefId id) -> zc::Maybe<const checker::signature::SemanticSignature&> {
    for (const auto& entry : input.signatureFacts.signatures()) {
      if (entry.definition == id) return entry;
    }
    ZC_IF_SOME(entry, input.importedSignatures.lookupDefinition(id)) { return entry; }
    return input.importedSignatures.supportDefinition(id);
  };
  const auto& nominal = data.get<type::semantic::NominalTypeData>();
  const auto owner = signature(nominal.definition);
  const auto selected = signature(field.variant);
  if (owner == zc::none || selected == zc::none ||
      ZC_ASSERT_NONNULL(owner).definitionKind != identity::DefinitionKind::Enum ||
      !ZC_ASSERT_NONNULL(owner).payload.variant().is<NominalSignature>() ||
      !ZC_ASSERT_NONNULL(selected).payload.variant().is<EnumVariantSignature>())
    return false;
  const auto& declaration = ZC_ASSERT_NONNULL(owner).payload.variant().get<NominalSignature>();
  const auto& payload =
      ZC_ASSERT_NONNULL(selected).payload.variant().get<EnumVariantSignature>().payload;
  if (!declaration.variants.contains(field.variant) || field.index > payload.size()) return false;
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  return checker::signature::nominalTypeSubstitutions(input.identities, nominal.definition,
                                                      declaration, nominal, substitutions) &&
         type::semantic::findSubstitutedType(input.semanticTypes, payload[field.index - 1],
                                             substitutions.asPtr()) == field.resultType;
}

bool verifyOverlayStructure(const FunctionEventOverlay& overlay, const mir::MirFunction& body,
                            const EventOverlayInput& input) {
  if (overlay.slots.size() != overlay.sourceMap.size()) return false;

  const auto& types = input.body.semanticTypes;
  zc::HashMap<MirEventKey, size_t> events;
  zc::HashSet<MirPoint> operationPoints;
  size_t entryRoots = 0;
  for (size_t index = 0; index < overlay.slots.size(); ++index) {
    const auto& slot = overlay.slots[index];
    const auto& source = overlay.sourceMap[index];
    const auto& point = slot.key.location.point;
    const auto expectedSpan = sourceForEvent(body, slot.key);
    if (expectedSpan == zc::none || source.key != slot.key ||
        source.span != ZC_ASSERT_NONNULL(expectedSpan) || slot.roles.size() == 0 ||
        events.find(slot.key) != zc::none) {
      return false;
    }
    if (index > 0 && !overlay_detail::lessEventKey(overlay.slots[index - 1].key, slot.key))
      return false;
    const bool continuesPoint = index > 0 && overlay.slots[index - 1].key.location.point == point;
    if (continuesPoint &&
        (slot.key.operandOrdinal != overlay.slots[index - 1].key.operandOrdinal + 1 ||
         slot.stage < overlay.slots[index - 1].stage)) {
      return false;
    }
    if (!continuesPoint && slot.key.operandOrdinal != 0) return false;
    if (slot.stage != EventStage::Source && slot.stage != EventStage::Effect &&
        slot.stage != EventStage::Commit) {
      return false;
    }
    EventRole previous{};
    for (const auto role : slot.roles) {
      if (role <= previous || role > EventRole::CastCarrierDrop) return false;
      previous = role;
      if ((role == EventRole::DestinationWrite || role == EventRole::BorrowActivation) &&
          slot.stage != EventStage::Commit) {
        return false;
      }
      if (role == EventRole::Operation) {
        if (slot.stage != EventStage::Effect || operationPoints.contains(point)) return false;
        operationPoints.insert(point);
      }
    }
    if (point.kind() == MirPointKind::Entry) {
      if (slot.stage != EventStage::Commit || slot.roles.size() != 1 ||
          slot.roles[0] != EventRole::EntryRoot) {
        return false;
      }
      ++entryRoots;
    }
    events.insert(slot.key, index);
  }
  if (entryRoots != body.locals.size()) return false;
  for (const auto& block : body.blocks) {
    if (!operationPoints.contains(MirPoint::beforeTerminator(block.id))) return false;
    for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
      if (!operationPoints.contains(MirPoint::beforeStatement(block.id, ordinal))) return false;
    }
  }
  const auto hasEvent = [&](const MirEventKey& key) { return events.find(key) != zc::none; };
  const auto hasRole = [&](const MirEventKey& key, EventRole role) {
    ZC_IF_SOME(index, events.find(key)) {
      for (const auto candidate : overlay.slots[index].roles) {
        if (candidate == role) return true;
      }
    }
    return false;
  };
  for (const auto& activation : overlay.deferredActivations) {
    if (!hasRole(activation.loan.issue, EventRole::BorrowIssue) ||
        !hasRole(activation.receiverSource, EventRole::OperandRead) ||
        !hasRole(activation.activation, EventRole::BorrowActivation) ||
        !hasValidType(types, activation.adjustmentSource) ||
        !hasValidType(types, activation.adjustmentDestination)) {
      return false;
    }
  }

  struct MarkerKey final {
    MirEventKey event;
    identity::DefId marker;
    identity::SemanticTypeId subject;

    bool operator==(const MarkerKey&) const = default;
    uint32_t hashCode() const { return zc::hashCode(event, marker, subject); }
  };
  const auto markerKey = [](const MarkerUseKey& use) {
    return MarkerKey{use.event, use.marker, use.subject};
  };
  const auto copyMarker =
      input.body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  const auto linearMarker =
      input.body.standardMarkers.definition(source::core::CoreSemanticRole::Linear);
  zc::HashMap<MarkerKey, size_t> markers;
  for (size_t index = 0; index < overlay.markerUses.size(); ++index) {
    const auto& use = overlay.markerUses[index].key;
    const auto key = markerKey(use);
    if (!hasEvent(use.event) || (use.marker != copyMarker && use.marker != linearMarker) ||
        !hasValidType(types, use.subject) || !validMarkerDecision(overlay.markerUses[index]) ||
        use.markerPolicyRevision.digest() != input.body.markerPolicies.revision().digest() ||
        use.coherenceRevision.digest() != input.body.coherence.revision().digest() ||
        markers.find(key) != zc::none) {
      return false;
    }
    markers.insert(key, index);
  }
  zc::Own<checker::marker::MarkerProofEngine> proofs;
  const auto ensureProofs = [&]() -> bool {
    if (proofs.get() != nullptr) return true;
    auto proofInput = checker::marker::MarkerProofInput::from(input.body);
    if (proofInput == zc::none) return false;
    proofs = zc::heap<checker::marker::MarkerProofEngine>(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
    return true;
  };
  const auto lookupErasureSite = [&](const MirEventKey& event,
                                     const mir::MirPlace& root) -> const ErasureSiteFact* {
    for (const auto& site : overlay.erasureSites) {
      if (site.initialization == event && overlay_detail::sameMirPlace(site.root, root)) {
        return &site;
      }
    }
    return nullptr;
  };
  for (size_t index = 0; index < overlay.erasureSites.size(); ++index) {
    const auto& site = overlay.erasureSites[index];
    const auto& point = site.initialization.location.point;
    if (site.initialization.location.owner != body.owner || !hasEvent(site.initialization) ||
        !hasRole(site.initialization, EventRole::DestinationWrite) ||
        !isOwnershipPlaceInFunction(site.root, body, types) ||
        !hasValidType(types, site.concreteType) || point.kind() != MirPointKind::BeforeStatement) {
      return false;
    }
    if (index > 0 && !overlay_detail::lessEventKey(overlay.erasureSites[index - 1].initialization,
                                                   site.initialization)) {
      return false;
    }
    const auto& statementPoint = point.beforeStatementValue();
    if (statementPoint.block.ordinal() == 0 ||
        statementPoint.block.ordinal() > body.blocks.size()) {
      return false;
    }
    const auto& block = body.blocks[statementPoint.block.ordinal() - 1];
    if (statementPoint.ordinal >= block.statements.size()) return false;
    const auto& statement = block.statements[statementPoint.ordinal];
    if (statement.kind() != mir::MirStatementKind::Assign) return false;
    const auto& assignment = statement.assignmentValue();
    if (assignment.value.kind() != mir::MirRvalueKind::Erase ||
        site.initialization.operandOrdinal !=
            aggregate_detail::assignmentCommitOrdinal(assignment.value) ||
        !overlay_detail::sameMirPlace(assignment.destination, site.root)) {
      return false;
    }
    const auto& erase = assignment.value.eraseValue();
    if (erase.sourceType != site.concreteType || erase.targetType != site.root.resultType() ||
        !isExistentialPlaceType(types, site.root.resultType()) ||
        isExistentialPlaceType(types, site.concreteType) || !ensureProofs()) {
      return false;
    }
    auto closure = proofs->concreteDropClosure(site.concreteType);
    if (closure == zc::none || ZC_ASSERT_NONNULL(closure).cleanup != site.concreteCleanup ||
        ZC_ASSERT_NONNULL(closure).linear != site.concreteLinear) {
      return false;
    }
  }
  // Every concrete erasure in MIR must publish one matching erasure site.
  for (const auto& block : body.blocks) {
    for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
      const auto& statement = block.statements[ordinal];
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != mir::MirRvalueKind::Erase) continue;
      const auto& erase = assignment.value.eraseValue();
      if (isExistentialPlaceType(types, erase.sourceType) ||
          !isExistentialPlaceType(types, assignment.destination.resultType())) {
        continue;
      }
      const MirEventKey event{MirLocation{body.owner, MirPoint::beforeStatement(block.id, ordinal)},
                              aggregate_detail::assignmentCommitOrdinal(assignment.value)};
      const auto* site = lookupErasureSite(event, assignment.destination);
      if (site == nullptr || site->concreteType != erase.sourceType ||
          site->root.resultType() != assignment.destination.resultType()) {
        return false;
      }
    }
  }
  zc::HashSet<MirEventKey> dropEvents;
  for (const auto& plan : overlay.logicalDropPlans) {
    const auto rootType = plan.root.resultType();
    const bool entry = plan.initialization.location.point.kind() == MirPointKind::Entry;
    const auto initializeRole = entry ? EventRole::EntryRoot : EventRole::DestinationWrite;
    if (!hasRole(plan.initialization, initializeRole) || dropEvents.contains(plan.initialization) ||
        !isOwnershipPlaceInFunction(plan.root, body, types) ||
        markers.find(MarkerKey{plan.initialization, copyMarker, rootType}) == zc::none ||
        markers.find(MarkerKey{plan.initialization, linearMarker, rootType}) == zc::none) {
      return false;
    }
    dropEvents.insert(plan.initialization);
    for (size_t index = 0; index < plan.components.size(); ++index) {
      const auto& component = plan.components[index];
      const auto copyUse = markers.find(markerKey(component.copyDecision));
      const auto linearUse = markers.find(markerKey(component.linearDecision));
      if (component.declarationOrdinal != plan.components.size() - 1 - index ||
          !overlay_detail::isPlacePrefix(plan.root, component.place) ||
          component.place.resultType() != component.valueType ||
          !isOwnershipPlaceInFunction(component.place, body, types) ||
          component.copyDecision.event != plan.initialization ||
          component.linearDecision.event != plan.initialization ||
          component.copyDecision.subject != component.valueType ||
          component.linearDecision.subject != component.valueType ||
          component.copyDecision.marker != copyMarker ||
          component.linearDecision.marker != linearMarker || copyUse == zc::none ||
          linearUse == zc::none) {
        return false;
      }
      for (const auto& step : component.place.projections()) {
        if (step.kind() == mir::MirProjectionKind::PositionalField &&
            !validDropField(step.positionalFieldValue(), input.body))
          return false;
      }
      const bool copyPositive =
          overlay.markerUses[ZC_ASSERT_NONNULL(copyUse)].decision.is<MarkerDecisionPositive>();
      const bool linearPositive =
          overlay.markerUses[ZC_ASSERT_NONNULL(linearUse)].decision.is<MarkerDecisionPositive>();
      const bool existentialComponent = isExistentialPlaceType(types, component.valueType);
      const auto* erasureSite = lookupErasureSite(plan.initialization, plan.root);
      const bool concreteCarriesObligation =
          erasureSite != nullptr && (erasureSite->concreteCleanup || erasureSite->concreteLinear) &&
          overlay_detail::sameMirPlace(erasureSite->root, component.place);
      if (existentialComponent && copyPositive && !linearPositive) {
        if (erasureSite != nullptr && concreteCarriesObligation &&
            component.dropAction == zc::none) {
          return false;
        }
        if (component.dropAction != zc::none &&
            (!ZC_ASSERT_NONNULL(component.dropAction).is<LogicalDropDynamicAction>() ||
             (erasureSite != nullptr && !concreteCarriesObligation))) {
          return false;
        }
      }
      if (existentialComponent && copyPositive && linearPositive &&
          component.dropAction == zc::none) {
        return false;
      }
      ZC_IF_SOME(action, component.dropAction) {
        const bool dynamicAction = action.is<LogicalDropDynamicAction>();
        if (!dynamicAction && copyPositive) return false;
        if (!validDropAction(action, component.valueType, input)) return false;
      }
      if (component.dropAction == zc::none && copyPositive && !linearPositive) { return false; }
    }
  }
  for (const auto& use : overlay.markerUses) {
    if (use.key.marker == copyMarker &&
        (hasRole(use.key.event, EventRole::DestinationWrite) ||
         hasRole(use.key.event, EventRole::EntryRoot)) &&
        !dropEvents.contains(use.key.event)) {
      return false;
    }
  }
  zc::HashMap<MirEventKey, uint32_t> unsafeOrdinals;
  for (const auto& occurrence : overlay.unsafeOccurrences) {
    if (!hasEvent(occurrence.key.event) ||
        !input.built.sourceFiles().contains(occurrence.sourceSpan) ||
        occurrence.requirement != checker::checked::UnsafeRequirement::RawPointerBoundary) {
      return false;
    }
    auto& ordinal = unsafeOrdinals.findOrCreate(occurrence.key.event, [&] {
      return decltype(unsafeOrdinals)::Entry{occurrence.key.event, 0};
    });
    if (occurrence.key.unsafeOrdinal != ordinal++) return false;
    ZC_IF_SOME(acknowledgement, occurrence.acknowledgement) {
      if (!hasRole(acknowledgement, EventRole::UnsafeAcknowledgement)) return false;
    }
  }
  zc::HashSet<MirEventKey> castEvents;
  for (const auto& plan : overlay.castResourcePlans) {
    if (!hasEvent(plan.key.check) || castEvents.contains(plan.key.check) ||
        !hasEvent(plan.carrierPlan) || !hasEvent(plan.successPlan) ||
        !hasValidType(types, plan.carrierType) || !hasValidType(types, plan.targetType) ||
        !hasValidType(types, plan.resultType) ||
        overlay_detail::hasRawToReferenceCast(plan, types)) {
      return false;
    }
    castEvents.insert(plan.key.check);
    for (const auto& route : plan.routes) {
      if (!isOwnershipPlaceInFunction(route.carrier, body, types) ||
          !isOwnershipPlaceInFunction(route.result, body, types)) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

ir::IrOperationResult<VerifiedOwnershipEventOverlay> EventOverlayVerifier::verify(
    EventOverlayCandidate&& candidate, const EventOverlayInput& input) {
  const auto& builtMir = input.built;
  const auto identities = builtMir.retainIdentityAuthority();
  const auto module = builtMir.module();
  zc::HashMap<identity::DefId, size_t> bodies;
  for (size_t index = 0; index < builtMir.functions().size(); ++index) {
    const auto& function = builtMir.functions()[index];
    if (mir::isOwnershipAnalyzedFunction(function)) bodies.insert(function.owner, index);
  }
  if (!hasExactOverlayInput(input) || candidate.semanticContext != builtMir.semanticContext() ||
      candidate.contextFingerprint.digest() != builtMir.contextFingerprint().digest() ||
      candidate.module != module ||
      candidate.checkedFactsRevision.digest() != builtMir.checkedFactsRevision().digest() ||
      candidate.builtRevision.digest() != builtMir.revision().digest() ||
      candidate.functions.size() != bodies.size()) {
    return rejectOwnership<VerifiedOwnershipEventOverlay>(
        ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InputRevisionMismatch, module,
        firstFunctionDefinition(builtMir), identities, 0);
  }
  const auto unsafeSites = overlay_detail::checkedUnsafeSites(input);
  if (unsafeSites == zc::none) {
    return rejectOwnership<VerifiedOwnershipEventOverlay>(
        ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InvalidFact, module,
        firstFunctionDefinition(builtMir), identities, 0);
  }
  for (size_t index = 0; index < candidate.functions.size(); ++index) {
    const auto& function = candidate.functions[index];
    auto bodyIndex = bodies.find(function.owner);
    if (bodyIndex == zc::none ||
        !verifyOverlayStructure(function, builtMir.functions()[ZC_ASSERT_NONNULL(bodyIndex)],
                                input) ||
        !overlay_detail::verifyUnsafeSites(function,
                                           builtMir.functions()[ZC_ASSERT_NONNULL(bodyIndex)],
                                           ZC_ASSERT_NONNULL(unsafeSites))) {
      return rejectOwnership<VerifiedOwnershipEventOverlay>(
          ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InvalidFact, module,
          firstFunctionDefinition(builtMir), identities, static_cast<uint32_t>(index + 1));
    }
    bodies.erase(function.owner);
  }
  EventOverlayRevision revision(zc::arc<EventOverlayRevision::Token>());
  auto impl = zc::heap<VerifiedOwnershipEventOverlay::Impl>(
      candidate.semanticContext, zc::mv(candidate.contextFingerprint), candidate.module,
      candidate.checkedFactsRevision, candidate.builtRevision, zc::mv(candidate.functions),
      zc::mv(revision), builtMir.retainAdmittedBoundModule(), builtMir.sourceFiles());
  return ir::IrOperationResult<VerifiedOwnershipEventOverlay>::verified(
      VerifiedOwnershipEventOverlay(zc::mv(impl)));
}

struct VerifiedOwnershipEventOverlay::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint, identity::ModuleId module,
       checker::checked::CheckedFactsRevision checkedFactsRevision,
       mir::MirRevisionId builtRevision, zc::Vector<FunctionEventOverlay>&& functions,
       EventOverlayRevision revision, AdmittedBoundModule&& boundModule,
       const ir::SourceFileTable& sourceFiles)
      : boundModule(zc::mv(boundModule)),
        semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        module(module),
        checkedFactsRevision(checkedFactsRevision),
        builtRevision(builtRevision),
        functions(zc::mv(functions)),
        revision(revision),
        sourceFiles(sourceFiles) {}

  AdmittedBoundModule boundModule;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  checker::checked::CheckedFactsRevision checkedFactsRevision;
  mir::MirRevisionId builtRevision;
  zc::Vector<FunctionEventOverlay> functions;
  EventOverlayRevision revision;
  ir::SourceFileTable sourceFiles;
};

VerifiedOwnershipEventOverlay::VerifiedOwnershipEventOverlay(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedOwnershipEventOverlay::~VerifiedOwnershipEventOverlay() noexcept(false) = default;
VerifiedOwnershipEventOverlay::VerifiedOwnershipEventOverlay(
    VerifiedOwnershipEventOverlay&&) noexcept = default;
VerifiedOwnershipEventOverlay& VerifiedOwnershipEventOverlay::operator=(
    VerifiedOwnershipEventOverlay&&) noexcept = default;

identity::SemanticContextBrand VerifiedOwnershipEventOverlay::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedOwnershipEventOverlay::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedOwnershipEventOverlay::module() const noexcept { return impl->module; }
const checker::checked::CheckedFactsRevision& VerifiedOwnershipEventOverlay::checkedFactsRevision()
    const noexcept {
  return impl->checkedFactsRevision;
}
const mir::MirRevisionId& VerifiedOwnershipEventOverlay::builtRevision() const noexcept {
  return impl->builtRevision;
}
zc::ArrayPtr<const FunctionEventOverlay> VerifiedOwnershipEventOverlay::functions() const noexcept {
  return impl->functions.asPtr();
}
const ir::SourceFileTable& VerifiedOwnershipEventOverlay::sourceFiles() const noexcept {
  return impl->sourceFiles;
}
const EventOverlayRevision& VerifiedOwnershipEventOverlay::revision() const noexcept {
  return impl->revision;
}

}  // namespace zomlang::compiler::ownership
