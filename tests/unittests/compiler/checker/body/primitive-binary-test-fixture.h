// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/diagnostics/checker-diagnostic-id.h"
#include "compiler/checker/diagnostics/checker-source-diagnostic-projector.h"
#include "compiler/checker/facts/checked-facts-repository.h"
#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface.h"
#include "compiler/type/core-distribution.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::body::primitive_binary_test {

namespace packageFixture = tests::checker_fixture;

/// \brief Runs body checking and checked-fact verification for one user module.
class PrimitiveBinaryFixture final {
public:
  explicit PrimitiveBinaryFixture(zc::StringPtr sourceText, bool standardMarkerPolicies = true)
      : session(contextFactory, languageOptions, compilerOptions) {
    auto registry = packageFixture::targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        packageFixture::compilationRequest(registry),
        packageFixture::verifiedTargetSelection(registry),
        packageFixture::verifiedTargetSelection(registry),
        packageFixture::resolution(session.getPackageResolutionMemoryResource(), sourceText),
        packageFixture::resolvedSnapshots(sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    driver::core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_REQUIRE(!session.hasDiagnosticErrors());
    identityAuthority = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(identityAuthority != zc::none);
    const auto& identities = ZC_REQUIRE_NONNULL(identityAuthority);
    auto authority = driver::core_library_test::standardMarkerAuthority(
        identities, session.getSemanticContextBrand(), contextFingerprint().clone());
    ZC_REQUIRE(authority != zc::none);
    markerAuthority = zc::mv(ZC_REQUIRE_NONNULL(authority));
    ZC_REQUIRE(driver::core_library_test::userBoundModuleCount(identities) == 1);
    userModule = driver::core_library_test::soleUserBoundModule(identities).module();

    zc::Vector<ownership::AdmittedBoundModule> admittedModules(identities.modules().size());
    zc::Vector<signature::MarkerShapeModuleInput> shapeInputs(identities.modules().size());
    for (const auto& candidate : identities.modules()) {
      auto admission = ownership::SurfaceAdmissionBuilder::admit(candidate.retain());
      ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
      admittedModules.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
      shapeInputs.add(signature::MarkerShapeModuleInput{admittedModules.back()});
    }
    auto shapeResult = signature::MarkerShapeInventoryBuilder::build(
        session.getSemanticContextBrand(), contextFingerprint(), userModule, shapeInputs.asPtr(),
        identities);
    ZC_REQUIRE(shapeResult.is<signature::VerifiedMarkerShapeInventory>());
    markerShapes = zc::mv(shapeResult).get<signature::VerifiedMarkerShapeInventory>();

    auto configuration = signature::MarkerPolicyConfiguration::explicitOnly();
    zc::Vector<identity::ModuleId> authorizedPreludeModules;
    if (standardMarkerPolicies) {
      const auto& markers = ZC_REQUIRE_NONNULL(markerAuthority);
      auto policies = checker::core::buildMarkerPolicyConfiguration(
          ZC_REQUIRE_NONNULL(source::core::initialCoreMarkerPolicyTemplate()), markers);
      configuration = zc::mv(ZC_REQUIRE_NONNULL(policies));
      for (const auto role :
           {source::core::CoreSemanticRole::Copy, source::core::CoreSemanticRole::Linear,
            source::core::CoreSemanticRole::Send, source::core::CoreSemanticRole::Sync}) {
        const auto definition = identities.definition(markers.definition(role));
        const auto owner = identities.module(ZC_REQUIRE_NONNULL(definition).record().module());
        const auto module = ZC_REQUIRE_NONNULL(owner).handle();
        bool known = false;
        for (const auto authorized : authorizedPreludeModules) { known |= authorized == module; }
        if (!known) authorizedPreludeModules.add(module);
      }
    }
    auto policyResult = signature::MarkerPolicyRegistryBuilder::build(
        userModule, configuration, markerShapeInventory(), authorizedPreludeModules.asPtr(),
        identities);
    ZC_REQUIRE(policyResult.is<signature::VerifiedMarkerPolicyRegistry>());
    markerPolicies = zc::mv(policyResult).get<signature::VerifiedMarkerPolicyRegistry>();

    const auto& standardMarkers = ZC_REQUIRE_NONNULL(markerAuthority);
    const auto copyMarker = standardMarkers.definition(source::core::CoreSemanticRole::Copy);
    const auto linearMarker = standardMarkers.definition(source::core::CoreSemanticRole::Linear);
    zc::Vector<signature::VerifiedSignatureFacts> moduleSignatures;
    zc::Vector<cross_module::ImportedSignatureView> moduleImportedViews;
    zc::Vector<interface::VerifiedModuleInterface> interfaces;
    zc::Maybe<size_t> userModuleIndex;
    for (size_t candidateIndex = 0; candidateIndex < identities.modules().size();
         ++candidateIndex) {
      const auto& candidate = identities.modules()[candidateIndex];
      auto signatureResult =
          signature::SignatureFactsBuilder::build(signature::SignatureFactsBuildInput{
              admittedModules[candidateIndex], semanticTypes(), markerShapeInventory(),
              markerPolicyRegistry(), identities, nullptr, nullptr, copyMarker, linearMarker});
      ZC_REQUIRE(signatureResult.is<signature::VerifiedSignatureFacts>());
      moduleSignatures.add(zc::mv(signatureResult).get<signature::VerifiedSignatureFacts>());

      zc::Vector<interface::VerifiedInterfaceSource> interfaceSources(interfaces.size());
      for (const auto& interface : interfaces) {
        interfaceSources.add(interface::VerifiedInterfaceSource{interface});
      }
      auto importedResult = interface::ImportedSignatureViewProjector::build(
          admittedModules[candidateIndex], interfaceSources.asPtr(), semanticTypes(), identities);
      ZC_REQUIRE(importedResult != zc::none);
      ZC_IF_SOME(value, importedResult) { moduleImportedViews.add(zc::mv(value)); }

      const auto& signatures = moduleSignatures.back();
      const auto& imported = moduleImportedViews.back();
      auto borrowResult = borrow::BorrowInterfaceBuilder::build(borrow::BorrowInterfaceBuildInput{
          session.getSemanticContextBrand(), contextFingerprint(), candidate.module(),
          signatures.revision(), imported.revision(), signatures.signatures(),
          zc::ArrayPtr<const signature::SemanticSignature>(), identities, semanticTypes()});
      ZC_REQUIRE(borrowResult.is<borrow::VerifiedBorrowInterfaceSurface>());
      auto interfaceResult =
          interface::ModuleInterfaceVerifier::build(interface::ModuleInterfaceBuildInput{
              admittedModules[candidateIndex], signatures, imported, markerPolicyRegistry(),
              zc::mv(borrowResult).get<borrow::VerifiedBorrowInterfaceSurface>(), semanticTypes(),
              identities});
      ZC_REQUIRE(interfaceResult.is<interface::VerifiedModuleInterface>());
      interfaces.add(zc::mv(interfaceResult).get<interface::VerifiedModuleInterface>());
      if (candidate.module() == userModule) {
        ZC_REQUIRE(userModuleIndex == zc::none);
        userModuleIndex = interfaces.size() - 1;
      }
    }
    ZC_REQUIRE(interfaces.size() == identities.modules().size());
    ZC_REQUIRE(userModuleIndex != zc::none);
    auto coherenceResult = interface::CoherenceBuilder::build(
        interface::CoherenceBuildInput{session.getSemanticContextBrand(), contextFingerprint(),
                                       markerPolicyRegistry(), interfaces.asPtr(), identities});
    ZC_REQUIRE(coherenceResult.is<coherence::CoherenceFrozen>());
    coherenceFacts = zc::mv(coherenceResult).get<coherence::CoherenceFrozen>();
    ZC_IF_SOME(index, userModuleIndex) {
      signatureFacts = zc::mv(moduleSignatures[index]);
      importedSignatures = zc::mv(moduleImportedViews[index]);
    }

    auto inventoryResult = BodyFactRequirementInventoryBuilder::build(
        {boundModule(), identities, semanticTypes(), &verifiedSignatureFacts(),
         &importedSignatureView()});
    ZC_REQUIRE(inventoryResult.is<VerifiedBodyFactRequirementInventory>());
    bodyRequirements = zc::mv(inventoryResult).get<VerifiedBodyFactRequirementInventory>();
  }

  void setConstantEvaluationLimits(const constant_evaluation::EvaluationLimits& limits) {
    constantLimits = limits;
  }

  BodyCheckingResult runBodyChecker() {
    BodyChecker checker;
    return checker.check(bodyInput(), factStoreBrands());
  }

  /// \brief Runs the body checker, verifies the checked facts, and returns the
  /// adopted verified facts plus lease so dispatch projection can be exercised.
  const checked::VerifiedCheckedFacts& adoptVerifiedFacts() {
    auto result = runBodyChecker();
    ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
    auto candidate = zc::mv(result).get<checked::CheckedFactsCandidate>();
    auto verified = checked::CheckedFactsVerifier::verify(zc::mv(candidate), verificationInput());
    ZC_REQUIRE(verified.is<checked::VerifiedCheckedFacts>());
    repository = zc::heap<checked::CheckedFactsRepository>(session.getSemanticContextBrand());
    auto adoption = repository->adopt(zc::mv(verified).get<checked::VerifiedCheckedFacts>());
    ZC_REQUIRE(adoption.is<checked::CheckedEvidenceLease>());
    lease = zc::heap<checked::CheckedEvidenceLease>(
        zc::mv(adoption).get<checked::CheckedEvidenceLease>());
    auto facts = repository->lookup(*lease);
    ZC_REQUIRE(facts != zc::none);
    ZC_IF_SOME(value, facts) { return value; }
    ZC_UNREACHABLE
  }

  dispatch::VerifiedDispatchFacts buildDispatchFacts(const checked::VerifiedCheckedFacts& facts) {
    auto inventoryResult =
        dispatch::DispatchSiteInventoryBuilder::build(boundModule(), bodyRequirementInventory());
    ZC_REQUIRE(inventoryResult.is<dispatch::VerifiedDispatchSiteInventory>());
    auto inventory = zc::mv(inventoryResult).get<dispatch::VerifiedDispatchSiteInventory>();
    auto build = dispatch::DispatchFactsBuilder::build(inventory, contextFingerprint(), *lease,
                                                       facts, ZC_REQUIRE_NONNULL(identityAuthority),
                                                       semanticTypes());
    ZC_REQUIRE(build.is<dispatch::DispatchFactsCandidate>());
    auto verification = dispatch::DispatchFactsVerifier::verify(
        zc::mv(build).get<dispatch::DispatchFactsCandidate>(),
        dispatch::DispatchFactsVerificationInput{
            contextFingerprint(), userModule, boundModule().parsedModule().source(),
            inventory.requirements(), inventory.nodeProjections(), *lease, facts,
            ZC_REQUIRE_NONNULL(identityAuthority), semanticTypes()});
    ZC_REQUIRE(verification.is<dispatch::VerifiedDispatchFacts>());
    return zc::mv(verification).get<dispatch::VerifiedDispatchFacts>();
  }

  type::SemanticTypeStore& semanticTypes() {
    ZC_IF_SOME(value, session.getSemanticTypeStore()) {
      return const_cast<type::SemanticTypeStore&>(value);
    }
    ZC_UNREACHABLE
  }

  identity::SemanticTypeId primitive(type::semantic::PrimitiveKind kind) {
    auto canonical = semanticTypes().canonicalizeClosed(
        type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
    ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
    auto result =
        semanticTypes().intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    ZC_REQUIRE(result.is<type::SemanticTypeInterned>());
    return result.get<type::SemanticTypeInterned>().id;
  }

  const ast::Tree& tree() const { return boundModule().tree(); }
  zc::ArrayPtr<const binder::MaterializedClosureDefinitionEntry> closureDefinitions() const {
    return boundModule().definitions().closureDefinitions();
  }

  zc::String render(const checked::CheckerDisplayArgument& argument) {
    return renderCheckerDisplayArgument(argument, ZC_REQUIRE_NONNULL(identityAuthority),
                                        semanticTypes());
  }

private:
  BodyCheckingInput bodyInput() {
    auto crateEntry = ZC_REQUIRE_NONNULL(identityAuthority).crate(boundModule().crate());
    ZC_REQUIRE(crateEntry != zc::none);
    ZC_IF_SOME(crate, crateEntry) {
      return BodyCheckingInput{boundModule().retain(),
                               ZC_REQUIRE_NONNULL(identityAuthority),
                               markerPolicyRegistry(),
                               standardMarkers(),
                               verifiedSignatureFacts(),
                               importedSignatureView(),
                               coherenceView(),
                               semanticTypes(),
                               bodyRequirementInventory(),
                               crate.key().semanticOptions(),
                               nullptr,
                               constantLimits};
    }
    ZC_UNREACHABLE
  }

  checked::CheckedFactsVerificationInput verificationInput() {
    zc::Vector<identity::DefId> importedDefinitions;
    for (const auto& module : importedSignatureView().modules()) {
      for (const auto& definition : module.lookupDefinitions()) {
        bool duplicate = false;
        for (const auto existing : importedDefinitions) {
          if (existing == definition.definition) {
            duplicate = true;
            break;
          }
        }
        if (!duplicate) { importedDefinitions.add(definition.definition); }
      }
    }
    coherentImpls.clear();
    for (const auto& implementation : coherenceView().implHeads()) {
      coherentImpls.add(implementation.impl);
    }
    verificationImportedDefinitions = zc::mv(importedDefinitions);
    verificationSemanticOptions =
        zc::heap<identity::SemanticCompilerOptionsKey>(crateSemanticOptions());
    return checked::CheckedFactsVerificationInput{
        session.getSemanticContextBrand(),
        contextFingerprint(),
        userModule,
        boundModule().parsedModule().source(),
        boundModule().parsedModule().contentDigest(),
        boundModule().parsedModule().receipt(),
        verifiedSignatureFacts().revision(),
        importedSignatureView().revision(),
        coherenceView().revision(),
        *verificationSemanticOptions,
        bodyRequirementInventory().nodeRequirements(),
        bodyRequirementInventory().definitionRequirements(),
        bodyRequirementInventory().captureRequirements(),
        verificationImportedDefinitions.asPtr(),
        coherentImpls.asPtr(),
        zc::ArrayPtr<const checked::CheckerFailureRef>(),
        boundModule().definitions().ownerLocalBindings(),
        boundModule().definitions().anonymousEntities(),
        ZC_REQUIRE_NONNULL(identityAuthority),
        semanticTypes()};
  }

  identity::SemanticCompilerOptionsKey crateSemanticOptions() {
    auto crateEntry = ZC_REQUIRE_NONNULL(identityAuthority).crate(boundModule().crate());
    ZC_REQUIRE(crateEntry != zc::none);
    ZC_IF_SOME(crate, crateEntry) { return crate.key().semanticOptions(); }
    ZC_UNREACHABLE
  }

  const identity::RegistryBrandIssuer& factStoreBrands() const {
    auto issuer = session.getFactStoreBrandIssuer();
    ZC_REQUIRE(issuer != zc::none);
    ZC_IF_SOME(value, issuer) { return value; }
    ZC_UNREACHABLE
  }

  const checker::CheckerBoundModuleView& boundModule() const {
    return ZC_REQUIRE_NONNULL(ZC_REQUIRE_NONNULL(identityAuthority).boundModule(userModule));
  }

  const identity::ContextFingerprint& contextFingerprint() const {
    return ZC_REQUIRE_NONNULL(identityAuthority).fingerprint();
  }

  const signature::VerifiedMarkerShapeInventory& markerShapeInventory() const {
    ZC_IF_SOME(value, markerShapes) { return value; }
    ZC_UNREACHABLE
  }

  const signature::VerifiedMarkerPolicyRegistry& markerPolicyRegistry() const {
    ZC_IF_SOME(value, markerPolicies) { return value; }
    ZC_UNREACHABLE
  }

  const checker::core::VerifiedCoreStandardMarkerAuthority& standardMarkers() const {
    return ZC_REQUIRE_NONNULL(markerAuthority);
  }

  const signature::VerifiedSignatureFacts& verifiedSignatureFacts() const {
    ZC_IF_SOME(value, signatureFacts) { return value; }
    ZC_UNREACHABLE
  }

  const cross_module::ImportedSignatureView& importedSignatureView() const {
    ZC_IF_SOME(value, importedSignatures) { return value; }
    ZC_UNREACHABLE
  }

  const coherence::FrozenCoherenceView& coherenceView() const {
    ZC_IF_SOME(value, coherenceFacts) { return value.view; }
    ZC_UNREACHABLE
  }

  const VerifiedBodyFactRequirementInventory& bodyRequirementInventory() const {
    ZC_IF_SOME(value, bodyRequirements) { return value; }
    ZC_UNREACHABLE
  }

  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
  identity::ModuleId userModule;
  zc::Maybe<CheckerIdentityAuthority> identityAuthority;
  zc::Maybe<checker::core::VerifiedCoreStandardMarkerAuthority> markerAuthority;
  zc::Maybe<signature::VerifiedMarkerShapeInventory> markerShapes;
  zc::Maybe<signature::VerifiedMarkerPolicyRegistry> markerPolicies;
  zc::Maybe<signature::VerifiedSignatureFacts> signatureFacts;
  zc::Maybe<cross_module::ImportedSignatureView> importedSignatures;
  zc::Maybe<coherence::CoherenceFrozen> coherenceFacts;
  zc::Maybe<VerifiedBodyFactRequirementInventory> bodyRequirements;
  zc::Own<checked::CheckedFactsRepository> repository;
  zc::Own<checked::CheckedEvidenceLease> lease;
  zc::Vector<identity::DefId> verificationImportedDefinitions;
  zc::Vector<identity::ImplId> coherentImpls;
  zc::Own<identity::SemanticCompilerOptionsKey> verificationSemanticOptions;
  constant_evaluation::EvaluationLimits constantLimits =
      constant_evaluation::EvaluationLimits::defaults();
};

using Error = checked::CheckerErrorId;
using Producer = checked::CheckerDiagnosticProducer;

inline zc::String sourceTextAt(zc::StringPtr source, const identity::SourceSpan& span) {
  ZC_REQUIRE(span.byteStart() < span.byteEnd());
  ZC_REQUIRE(span.byteEnd() <= source.size());
  return zc::heapString(source.slice(span.byteStart(), span.byteEnd()));
}

inline void expectBodyFailure(zc::StringPtr source, Error error, Producer producer,
                              zc::StringPtr primaryText,
                              zc::ArrayPtr<const zc::StringPtr> displayArguments = {}) {
  PrimitiveBinaryFixture fixture(source);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>(), source);
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  const auto& failure = rejection.failures[0];
  ZC_EXPECT(failure.diagnostic == error, source);
  ZC_EXPECT(failure.stage == checked::CheckerDiagnosticStage::Body);
  ZC_EXPECT(failure.producer == producer);
  ZC_EXPECT(sourceTextAt(source, failure.primarySpan) == primaryText, source);
  ZC_REQUIRE(rejection.recoveryLedgers.size() == 1);
  ZC_EXPECT(rejection.recoveryLedgers[0].errorCount() == 1);
  ZC_EXPECT(failure.recovery != zc::none);
  ZC_REQUIRE(failure.arguments.size() == displayArguments.size());
  for (size_t i = 0; i < displayArguments.size(); ++i) {
    ZC_EXPECT(fixture.render(failure.arguments[i]) == displayArguments[i]);
  }
}

}  // namespace zomlang::compiler::checker::body::primitive_binary_test
