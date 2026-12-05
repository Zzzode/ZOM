// Copyright (c) 2024-2025 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/driver/session/session-impl.h"
#include "compiler/identity/diagnostics/identity-diagnostic-projector.h"
#include "compiler/ir/diagnostics/ir-diagnostic-projector.h"
#include "compiler/mono/instance-set-builder.h"
#include "compiler/ownership/diagnostics/ownership-source-diagnostic-projector.h"

namespace zomlang::compiler::driver {

bool CompilerSession::Impl::BackendPipeline::lower(Impl& session, const Input& input,
                                                   Products& staged) {
  const auto rejectIrIdentity = [&](const ir::SortedIdentityInvariantFacts& failures) {
    auto projected = identity::IdentityDiagnosticProjector::projectAll(failures.facts());
    ZC_REQUIRE(projected != zc::none && session.incidents.merge(ZC_ASSERT_NONNULL(projected)),
               "IR identity incident projection must fit the registered inventory");
    for (const auto& failure : failures.facts()) {
      irIdentityInvariantFailures.add(failure.clone());
    }
    return false;
  };
  const auto rejectIrCapability = [&](const ir::SortedCapabilityFailureFacts& failures) {
    auto projection = ir::projectIrCapabilityFailures(failures, input.authority);
    if (!projection.is<ir::IrCapabilityFailureProjection>()) {
      return session.recordDiagnosticIncident(
          diagnostics::DiagnosticIncidentPhase::Projection,
          diagnostics::DiagnosticIncidentKind::ProjectionRejected,
          diagnostics::DiagnosticIncidentProducer::Ir);
    }
    auto projected = zc::mv(projection).get<ir::IrCapabilityFailureProjection>();
    irCapabilityFailureGroups = zc::mv(projected.operationalFailures);
    if (!session.collectSemanticDiagnostics(zc::mv(projected.sourceDiagnostics),
                                            diagnostics::DiagnosticIncidentProducer::Ir)) {
      return false;
    }
    return false;
  };
  const auto rejectIrInvariant = [&](const ir::SortedIrInvariantFailureFacts& failures) {
    auto projected = ir::IrDiagnosticProjector::projectAll(failures);
    ZC_REQUIRE(projected != zc::none && session.incidents.merge(ZC_ASSERT_NONNULL(projected)),
               "IR incident projection must fit the registered inventory");
    return false;
  };

  zc::Vector<mir::VerifiedBuiltMir> stagedBuiltMirModules;
  zc::Vector<ownership::VerifiedOwnershipEventOverlay> stagedOwnershipEventOverlays;
  zc::Vector<ownership::facts::VerifiedOwnershipInputs> stagedOwnershipInputs;
  for (size_t ordinaryIndex = 0; ordinaryIndex < input.ordinaryModuleIndices.size();
       ++ordinaryIndex) {
    const auto boundIndex = input.ordinaryModuleIndices[ordinaryIndex];
    const auto& checkerBound = input.modules[boundIndex];
    auto checkedModule = hir::CheckedModuleBuilder::build(hir::CheckedModuleBuildInput{
        checkerBound, input.signatures[ordinaryIndex], input.interfaces[ordinaryIndex],
        input.importedSignatures[ordinaryIndex], input.interfaceSources,
        input.checkedEvidence[ordinaryIndex], input.checkedRepository,
        input.dispatchFacts[ordinaryIndex], input.borrowRepository, input.authority,
        *session.semanticTypeStore});
    if (checkedModule.isCapabilityRejected()) {
      return rejectIrCapability(checkedModule.capabilityFailures());
    }
    if (checkedModule.isIdentityInvariantRejected()) {
      return rejectIrIdentity(checkedModule.identityFailures());
    }
    if (checkedModule.isIrInvariantRejected()) {
      return rejectIrInvariant(checkedModule.invariantFailures());
    }

    auto hirCandidate =
        hir::HirBuilder::build(zc::mv(checkedModule).takeVerified(), *session.semanticTypeStore,
                               &session.frontend.intrinsicRoleRegistry);
    if (hirCandidate.isCapabilityRejected()) {
      return rejectIrCapability(hirCandidate.capabilityFailures());
    }
    if (hirCandidate.isIdentityInvariantRejected()) {
      return rejectIrIdentity(hirCandidate.identityFailures());
    }
    if (hirCandidate.isIrInvariantRejected()) {
      return rejectIrInvariant(hirCandidate.invariantFailures());
    }

    auto verifiedHir = hir::HirVerifier::verify(zc::mv(hirCandidate).takeVerified());
    if (verifiedHir.isCapabilityRejected()) {
      return rejectIrCapability(verifiedHir.capabilityFailures());
    }
    if (verifiedHir.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedHir.identityFailures());
    }
    if (verifiedHir.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedHir.invariantFailures());
    }
    staged.hirModules.add(zc::mv(verifiedHir).takeVerified());

    auto crate = input.authority.crate(checkerBound.crate());
    if (crate == zc::none) {
      return session.rejectOne(checkerBound.module(),
                               checker::signature::CheckerInvariantKind::InvalidFact,
                               checker::signature::CheckerInvariantStage::Verification, 0);
    }
    checker::body::BodyCheckingInput bodyInput{checkerBound.boundModule().retain(),
                                               input.authority,
                                               input.markerPolicies,
                                               input.standardMarkers,
                                               input.signatures[ordinaryIndex],
                                               input.importedSignatures[ordinaryIndex],
                                               input.coherence,
                                               *session.semanticTypeStore,
                                               input.bodyRequirements[ordinaryIndex],
                                               ZC_ASSERT_NONNULL(crate).key().semanticOptions()};
    zc::Maybe<checker::checked::CheckedFactsRecordView> mirRecords;
    mirRecords.emplace(input.checkedRepository, input.checkedEvidence[ordinaryIndex]);
    const mir::BuiltMirInput mirInput{staged.hirModules[ordinaryIndex], bodyInput, mirRecords};
    auto mirCandidate = mir::BuiltMirBuilder::build(mirInput);
    if (mirCandidate.isCapabilityRejected()) {
      return rejectIrCapability(mirCandidate.capabilityFailures());
    }
    if (mirCandidate.isIdentityInvariantRejected()) {
      return rejectIrIdentity(mirCandidate.identityFailures());
    }
    if (mirCandidate.isIrInvariantRejected()) {
      return rejectIrInvariant(mirCandidate.invariantFailures());
    }

    auto verifiedMir = mir::BuiltMirVerifier::verify(zc::mv(mirCandidate).takeVerified(), mirInput);
    if (verifiedMir.isCapabilityRejected()) {
      return rejectIrCapability(verifiedMir.capabilityFailures());
    }
    if (verifiedMir.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedMir.identityFailures());
    }
    if (verifiedMir.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedMir.invariantFailures());
    }
    stagedBuiltMirModules.add(zc::mv(verifiedMir).takeVerified());

    const auto& hirModule = staged.hirModules[staged.hirModules.size() - 1];
    const auto& builtMir = stagedBuiltMirModules[stagedBuiltMirModules.size() - 1];
    ownership::EventOverlayInput ownershipInput{checkerBound, hirModule.admittedCheckedModule(),
                                                hirModule, builtMir, zc::mv(bodyInput)};
    auto ownershipCandidate = ownership::EventOverlayBuilder::build(ownershipInput);
    if (ownershipCandidate.isCapabilityRejected()) {
      return rejectIrCapability(ownershipCandidate.capabilityFailures());
    }
    if (ownershipCandidate.isIdentityInvariantRejected()) {
      return rejectIrIdentity(ownershipCandidate.identityFailures());
    }
    if (ownershipCandidate.isIrInvariantRejected()) {
      return rejectIrInvariant(ownershipCandidate.invariantFailures());
    }
    auto verifiedOwnership = ownership::EventOverlayVerifier::verify(
        zc::mv(ownershipCandidate).takeVerified(), ownershipInput);
    if (verifiedOwnership.isCapabilityRejected()) {
      return rejectIrCapability(verifiedOwnership.capabilityFailures());
    }
    if (verifiedOwnership.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedOwnership.identityFailures());
    }
    if (verifiedOwnership.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedOwnership.invariantFailures());
    }
    stagedOwnershipEventOverlays.add(zc::mv(verifiedOwnership).takeVerified());

    auto verifiedMovePaths = ownership::facts::MovePathBuilder::build(
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedMovePaths.isCapabilityRejected()) {
      return rejectIrCapability(verifiedMovePaths.capabilityFailures());
    }
    if (verifiedMovePaths.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedMovePaths.identityFailures());
    }
    if (verifiedMovePaths.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedMovePaths.invariantFailures());
    }
    auto verifiedFlow = ownership::facts::FlowBuilder::build(
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedFlow.isCapabilityRejected()) {
      return rejectIrCapability(verifiedFlow.capabilityFailures());
    }
    if (verifiedFlow.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedFlow.identityFailures());
    }
    if (verifiedFlow.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedFlow.invariantFailures());
    }
    auto verifiedInitialization = ownership::facts::InitializationBuilder::build(
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1],
        verifiedFlow.verifiedValue(), verifiedMovePaths.verifiedValue());
    if (verifiedInitialization.isCapabilityRejected()) {
      return rejectIrCapability(verifiedInitialization.capabilityFailures());
    }
    if (verifiedInitialization.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedInitialization.identityFailures());
    }
    if (verifiedInitialization.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedInitialization.invariantFailures());
    }
    auto initializationSource = ownership::facts::InitializationSourceVerifier::verify(
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1],
        verifiedInitialization.verifiedValue());
    if (initializationSource.isSourceRejected()) {
      auto failures = zc::mv(initializationSource).takeSourceFailures();
      if (!session.collectSemanticDiagnostics(
              ownership::projectOwnershipSourceFailures(input.authority, failures.facts()),
              diagnostics::DiagnosticIncidentProducer::Ownership)) {
        return false;
      }
      return false;
    }
    if (initializationSource.isIdentityInvariantRejected()) {
      return rejectIrIdentity(zc::mv(initializationSource).takeIdentityFailures());
    }
    if (initializationSource.isIrInvariantRejected()) {
      return rejectIrInvariant(zc::mv(initializationSource).takeInvariantFailures());
    }
    auto verifiedLoans = ownership::facts::LoanBuilder::build(
        verifiedMovePaths.verifiedValue(), stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedLoans.isCapabilityRejected()) {
      return rejectIrCapability(verifiedLoans.capabilityFailures());
    }
    if (verifiedLoans.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedLoans.identityFailures());
    }
    if (verifiedLoans.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedLoans.invariantFailures());
    }
    auto verifiedReferences = ownership::facts::ReferenceDefinitionBuilder::build(
        verifiedMovePaths.verifiedValue(), verifiedLoans.verifiedValue(),
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedReferences.isCapabilityRejected()) {
      return rejectIrCapability(verifiedReferences.capabilityFailures());
    }
    if (verifiedReferences.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedReferences.identityFailures());
    }
    if (verifiedReferences.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedReferences.invariantFailures());
    }
    // Reject borrow-source violations (conflicting loans, move-out-of-borrow,
    // and returned references whose origin is a function-local binding) before
    // deriving the reborrow regions. The verifier independently reconstructs
    // each loan's liveness from the verified loan and reference inventories; a
    // rejected source emits closed ownership diagnostics and fails the check.
    auto borrowSource = ownership::facts::BorrowSourceVerifier::verify(
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1],
        verifiedMovePaths.verifiedValue(), verifiedLoans.verifiedValue(),
        verifiedReferences.verifiedValue());
    if (borrowSource.isSourceRejected()) {
      auto failures = zc::mv(borrowSource).takeSourceFailures();
      if (!session.collectSemanticDiagnostics(
              ownership::projectOwnershipSourceFailures(input.authority, failures.facts()),
              diagnostics::DiagnosticIncidentProducer::Ownership)) {
        return false;
      }
      return false;
    }
    if (borrowSource.isIdentityInvariantRejected()) {
      return rejectIrIdentity(zc::mv(borrowSource).takeIdentityFailures());
    }
    if (borrowSource.isIrInvariantRejected()) {
      return rejectIrInvariant(zc::mv(borrowSource).takeInvariantFailures());
    }
    auto verifiedRegions = ownership::facts::ReborrowRegionBuilder::build(
        verifiedFlow.verifiedValue(), verifiedLoans.verifiedValue(),
        verifiedReferences.verifiedValue(), stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedRegions.isCapabilityRejected()) {
      return rejectIrCapability(verifiedRegions.capabilityFailures());
    }
    if (verifiedRegions.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedRegions.identityFailures());
    }
    if (verifiedRegions.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedRegions.invariantFailures());
    }
    auto verifiedReferenceStates = ownership::facts::ReborrowStateBuilder::build(
        verifiedReferences.verifiedValue(), verifiedRegions.verifiedValue(),
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedReferenceStates.isCapabilityRejected()) {
      return rejectIrCapability(verifiedReferenceStates.capabilityFailures());
    }
    if (verifiedReferenceStates.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedReferenceStates.identityFailures());
    }
    if (verifiedReferenceStates.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedReferenceStates.invariantFailures());
    }
    auto verifiedResources = ownership::facts::ResourceBuilder::build(
        verifiedMovePaths.verifiedValue(), stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedResources.isCapabilityRejected()) {
      return rejectIrCapability(verifiedResources.capabilityFailures());
    }
    if (verifiedResources.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedResources.identityFailures());
    }
    if (verifiedResources.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedResources.invariantFailures());
    }
    auto verifiedCaptures = ownership::facts::CaptureBuilder::build(
        verifiedMovePaths.verifiedValue(), stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedCaptures.isCapabilityRejected()) {
      return rejectIrCapability(verifiedCaptures.capabilityFailures());
    }
    if (verifiedCaptures.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedCaptures.identityFailures());
    }
    if (verifiedCaptures.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedCaptures.invariantFailures());
    }
    auto verifiedRegionMemberships = ownership::facts::RegionMembershipBuilder::build(
        verifiedFlow.verifiedValue(), verifiedLoans.verifiedValue(),
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedRegionMemberships.isCapabilityRejected()) {
      return rejectIrCapability(verifiedRegionMemberships.capabilityFailures());
    }
    if (verifiedRegionMemberships.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedRegionMemberships.identityFailures());
    }
    if (verifiedRegionMemberships.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedRegionMemberships.invariantFailures());
    }
    auto verifiedEscapes = ownership::facts::EscapeBuilder::build(
        verifiedFlow.verifiedValue(), verifiedLoans.verifiedValue(),
        verifiedReferences.verifiedValue(), verifiedResources.verifiedValue(),
        verifiedCaptures.verifiedValue(), verifiedRegionMemberships.verifiedValue(),
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedEscapes.isCapabilityRejected()) {
      return rejectIrCapability(verifiedEscapes.capabilityFailures());
    }
    if (verifiedEscapes.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedEscapes.identityFailures());
    }
    if (verifiedEscapes.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedEscapes.invariantFailures());
    }
    auto verifiedRegionOutlives = ownership::facts::RegionOutlivesBuilder::build(
        verifiedRegionMemberships.verifiedValue(),
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1]);
    if (verifiedRegionOutlives.isCapabilityRejected()) {
      return rejectIrCapability(verifiedRegionOutlives.capabilityFailures());
    }
    if (verifiedRegionOutlives.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedRegionOutlives.identityFailures());
    }
    if (verifiedRegionOutlives.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedRegionOutlives.invariantFailures());
    }
    auto verifiedOwnershipInputs = ownership::facts::InputVerifier::verify(
        zc::mv(verifiedMovePaths).takeVerified(), zc::mv(verifiedFlow).takeVerified(),
        zc::mv(verifiedInitialization).takeVerified(), zc::mv(verifiedLoans).takeVerified(),
        zc::mv(verifiedReferences).takeVerified(), zc::mv(verifiedRegions).takeVerified(),
        zc::mv(verifiedReferenceStates).takeVerified(), zc::mv(verifiedResources).takeVerified(),
        zc::mv(verifiedEscapes).takeVerified(), zc::mv(verifiedCaptures).takeVerified(),
        zc::mv(verifiedRegionOutlives).takeVerified(), verifiedRegionMemberships.verifiedValue(),
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1],
        stagedOwnershipEventOverlays[stagedOwnershipEventOverlays.size() - 1],
        stagedBuiltMirModules[stagedBuiltMirModules.size() - 1].borrowEvidenceLease(),
        input.borrowRepository.capability(), *session.semanticTypeStore);
    if (verifiedOwnershipInputs.isCapabilityRejected()) {
      return rejectIrCapability(verifiedOwnershipInputs.capabilityFailures());
    }
    if (verifiedOwnershipInputs.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedOwnershipInputs.identityFailures());
    }
    if (verifiedOwnershipInputs.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedOwnershipInputs.invariantFailures());
    }
    stagedOwnershipInputs.add(zc::mv(verifiedOwnershipInputs).takeVerified());
    staged.ownershipAdmittedModules.add(checkerBound.retain());
  }
  // Finalize ownership, elaborate drops, elaborate coroutines, and verify
  // executable MIR: consume Built MIR, the verified event overlay, and the
  // verified facts into one fail-closed CheckedMir wrapper per
  // module, then run the RFC 0007 successor chain (elaborateDrops,
  // elaborateCoroutines, verifyExecutableMir) so every pending drop
  // obligation is discharged by the emitted cleanup and every Positive
  // Linear obligation is consumed exactly once. A rejected stage destroys
  // its consumed local input and publishes no predecessor or partial
  // successor; the session retains its previous transaction until every
  // wrapper is committed atomically below.
  for (size_t index = 0; index < stagedBuiltMirModules.size(); ++index) {
    auto checked = ownership::Finalizer::finalizeOwnership(
        zc::mv(stagedBuiltMirModules[index]), zc::mv(stagedOwnershipEventOverlays[index]),
        zc::mv(stagedOwnershipInputs[index]), input.borrowRepository.capability());
    if (checked.isCapabilityRejected()) { return rejectIrCapability(checked.capabilityFailures()); }
    if (checked.isIdentityInvariantRejected()) {
      return rejectIrIdentity(checked.identityFailures());
    }
    if (checked.isIrInvariantRejected()) { return rejectIrInvariant(checked.invariantFailures()); }
    auto elaborated = ownership::DropElaborator::elaborateDrops(
        zc::mv(checked).takeVerified(), input.borrowRepository.capability());
    if (elaborated.isCapabilityRejected()) {
      return rejectIrCapability(elaborated.capabilityFailures());
    }
    if (elaborated.isIdentityInvariantRejected()) {
      return rejectIrIdentity(elaborated.identityFailures());
    }
    if (elaborated.isIrInvariantRejected()) {
      return rejectIrInvariant(elaborated.invariantFailures());
    }
    auto coroutineElaborated = ownership::CoroutineElaborator::elaborateCoroutines(
        zc::mv(elaborated).takeVerified(), input.borrowRepository.capability());
    if (coroutineElaborated.isCapabilityRejected()) {
      return rejectIrCapability(coroutineElaborated.capabilityFailures());
    }
    if (coroutineElaborated.isIdentityInvariantRejected()) {
      return rejectIrIdentity(coroutineElaborated.identityFailures());
    }
    if (coroutineElaborated.isIrInvariantRejected()) {
      return rejectIrInvariant(coroutineElaborated.invariantFailures());
    }
    auto executable = ownership::ExecutableMirVerifier::verifyExecutableMir(
        zc::mv(coroutineElaborated).takeVerified(), input.borrowRepository.capability());
    if (executable.isCapabilityRejected()) {
      return rejectIrCapability(executable.capabilityFailures());
    }
    if (executable.isIdentityInvariantRejected()) {
      return rejectIrIdentity(executable.identityFailures());
    }
    if (executable.isIrInvariantRejected()) {
      return rejectIrInvariant(executable.invariantFailures());
    }
    auto verified = zc::mv(executable).takeVerified();
    staged.ownershipCheckedMirModules.add(zc::mv(verified).takeCheckedMir());
    staged.verifiedExecutableMirModules.add(zc::mv(verified));
  }
  // RFC 0056 phase 0x0a: monomorphization runs immediately after executable
  // MIR verification, still inside checkSources so compile --check observes
  // ZOM6010/ZOM6011/ZOM4099. Each module's post-elaboration Source templates
  // and frozen substitution evidence produce one independently verified
  // instance set (empty for a module with zero Instance edges); rejection is
  // instance-owned from this stage on.
  for (size_t index = 0; index < staged.ownershipCheckedMirModules.size(); ++index) {
    zc::Maybe<checker::checked::CheckedFactsRecordView> monoRecords;
    monoRecords.emplace(input.checkedRepository, input.checkedEvidence[index]);
    mono::MonomorphizationInput monoInput{staged.ownershipCheckedMirModules[index],
                                          input.signatures[index], ZC_ASSERT_NONNULL(monoRecords),
                                          input.authority, *session.semanticTypeStore};
    auto monoCandidate = mono::MonoInstanceSetBuilder::build(monoInput);
    if (monoCandidate.isCapabilityRejected()) {
      return rejectIrCapability(monoCandidate.capabilityFailures());
    }
    if (monoCandidate.isIdentityInvariantRejected()) {
      return rejectIrIdentity(monoCandidate.identityFailures());
    }
    if (monoCandidate.isIrInvariantRejected()) {
      return rejectIrInvariant(monoCandidate.invariantFailures());
    }
    auto verifiedMono =
        mono::MonoInstanceSetVerifier::verify(zc::mv(monoCandidate).takeVerified(), monoInput);
    if (verifiedMono.isCapabilityRejected()) {
      return rejectIrCapability(verifiedMono.capabilityFailures());
    }
    if (verifiedMono.isIdentityInvariantRejected()) {
      return rejectIrIdentity(verifiedMono.identityFailures());
    }
    if (verifiedMono.isIrInvariantRejected()) {
      return rejectIrInvariant(verifiedMono.invariantFailures());
    }
    staged.monoInstanceSets.add(zc::mv(verifiedMono).takeVerified());
  }
  if (staged.hirModules.size() != input.ordinaryModuleIndices.size() ||
      staged.ownershipCheckedMirModules.size() != input.ordinaryModuleIndices.size() ||
      staged.verifiedExecutableMirModules.size() != input.ordinaryModuleIndices.size() ||
      staged.monoInstanceSets.size() != input.ordinaryModuleIndices.size() ||
      staged.ownershipAdmittedModules.size() != input.ordinaryModuleIndices.size() ||
      session.diagnosticCollector.hasErrors()) {
    return false;
  }
  return true;
}

zc::ArrayPtr<const hir::VerifiedHirModule> CompilerSession::getVerifiedHirModules() const noexcept {
  return impl->backend.products.hirModules;
}

zc::ArrayPtr<const ownership::CheckedMir> CompilerSession::getOwnershipCheckedMirModules()
    const noexcept {
  return impl->backend.products.ownershipCheckedMirModules;
}

zc::ArrayPtr<const ownership::VerifiedExecutableMir>
CompilerSession::getVerifiedExecutableMirModules() const noexcept {
  return impl->backend.products.verifiedExecutableMirModules;
}

zc::ArrayPtr<const mono::VerifiedMonoInstanceSet> CompilerSession::getVerifiedMonoInstanceSets()
    const noexcept {
  return impl->backend.products.monoInstanceSets;
}

zc::Maybe<ownership::EventOverlayInput> CompilerSession::getOwnershipEventOverlayInput(
    identity::ModuleId module) const noexcept {
  if (impl->frontend.checkerIdentityAuthority == zc::none ||
      impl->frontend.markerPolicies == zc::none ||
      impl->frontend.standardMarkerAuthority == zc::none ||
      impl->frontend.coherenceView == zc::none || impl->semanticTypeStore.get() == nullptr ||
      impl->frontend.signatureFacts.size() != impl->frontend.importedSignatureViews.size() ||
      impl->frontend.signatureFacts.size() != impl->frontend.bodyRequirements.size() ||
      impl->frontend.signatureFacts.size() != impl->backend.products.hirModules.size() ||
      impl->frontend.signatureFacts.size() !=
          impl->backend.products.ownershipCheckedMirModules.size() ||
      impl->frontend.signatureFacts.size() != impl->backend.products.monoInstanceSets.size() ||
      impl->frontend.signatureFacts.size() !=
          impl->backend.products.ownershipAdmittedModules.size()) {
    return zc::none;
  }
  for (size_t index = 0; index < impl->backend.products.hirModules.size(); ++index) {
    const auto& hirModule = impl->backend.products.hirModules[index];
    const auto& builtMir = impl->backend.products.ownershipCheckedMirModules[index].builtMir();
    const auto& admittedModule = impl->backend.products.ownershipAdmittedModules[index];
    if (hirModule.module() != module || builtMir.module() != module) continue;
    const auto& authority = ZC_ASSERT_NONNULL(impl->frontend.checkerIdentityAuthority);
    const auto& coherence = ZC_ASSERT_NONNULL(impl->frontend.coherenceView);
    auto crate = authority.crate(admittedModule.crate());
    if (crate == zc::none) return zc::none;
    ZC_IF_SOME(crateEntry, crate) {
      const auto& standardMarkers = ZC_ASSERT_NONNULL(impl->frontend.standardMarkerAuthority);
      return ownership::EventOverlayInput{
          admittedModule, hirModule.admittedCheckedModule(), hirModule, builtMir,
          checker::body::BodyCheckingInput{
              admittedModule.boundModule().retain(), authority,
              ZC_ASSERT_NONNULL(impl->frontend.markerPolicies), standardMarkers,
              impl->frontend.signatureFacts[index], impl->frontend.importedSignatureViews[index],
              coherence, *impl->semanticTypeStore, impl->frontend.bodyRequirements[index],
              crateEntry.key().semanticOptions()}};
    }
    return zc::none;
  }
  return zc::none;
}

zc::ArrayPtr<const ir::IrCapabilityFailureGroup> CompilerSession::getIrCapabilityFailureGroups()
    const noexcept {
  return impl->backend.irCapabilityFailureGroups;
}

zc::ArrayPtr<const identity::IdentityInvariant> CompilerSession::getIrIdentityInvariantFailures()
    const noexcept {
  return impl->backend.irIdentityInvariantFailures;
}

}  // namespace zomlang::compiler::driver
