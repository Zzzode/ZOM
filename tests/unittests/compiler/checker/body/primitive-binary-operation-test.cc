// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/diagnostics/checker-diagnostic-id.h"
#include "compiler/checker/diagnostics/checker-source-diagnostic-projector.h"
#include "compiler/checker/facts/checked-facts-repository.h"
#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/type/core-distribution.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "zc/core/filesystem.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::body {
namespace {

namespace package = ::zomlang::compiler::package;

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid primitive-binary fixture scalar");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid primitive-binary fixture feature set");
}

identity::CanonicalPackageSource packageSource() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  return identity::CanonicalPackageSource::localPath(
      identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(segments)));
}

identity::PackageBaseKey packageBase() {
  return identity::PackageBaseKey::from(packageSource(), scalar<identity::PackageName>("app"_zc),
                                        scalar<identity::ResolvedVersion>("1.0.0"_zc));
}

identity::PackageKey packageKey() {
  return identity::PackageKey::from(packageSource(), scalar<identity::PackageName>("app"_zc),
                                    scalar<identity::ResolvedVersion>("1.0.0"_zc), emptyFeatures());
}

identity::CanonicalRelativePath mainPath() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(scalar<identity::CanonicalPathSegment>("src"_zc));
  segments.add(scalar<identity::CanonicalPathSegment>("main.zom"_zc));
  return identity::CanonicalRelativePath::from(zc::mv(segments));
}

identity::CanonicalTargetSpecificationKey targetProjection() {
  zc::Vector<identity::TargetFeatureName> features;
  auto sorted = identity::SortedTargetFeatureSet::from(zc::mv(features));
  ZC_REQUIRE(sorted != zc::none);
  ZC_IF_SOME(values, sorted) {
    auto result = identity::CanonicalTargetSpecificationKey::from(
        scalar<identity::TargetComponentName>("x86_64"_zc),
        scalar<identity::TargetComponentName>("zom"_zc),
        scalar<identity::TargetComponentName>("none"_zc),
        scalar<identity::TargetComponentName>("unknown"_zc),
        scalar<identity::TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
        zc::mv(values));
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid primitive-binary target projection");
}

target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid primitive-binary target profile name");
}

target::TargetRegistrySnapshot targetRegistry() {
  zc::Vector<target::CanonicalTargetFeature> targetFeatures;
  auto targetSpec = target::CanonicalTargetSpec::from(
      "x86_64-zom-none"_zc, "e-p:64:64"_zc, "generic"_zc, zc::mv(targetFeatures), "zom"_zc,
      target::BackendPanicStrategy::Unwind, target::ObjectFormat::Elf);
  ZC_REQUIRE(targetSpec != zc::none);
  zc::Vector<identity::TargetFeatureName> semanticFeatures;
  zc::Vector<target::CanonicalTargetSpec> specifications;
  ZC_IF_SOME(value, targetSpec) { specifications.add(zc::mv(value)); }
  auto profile = target::RegisteredTargetProfileRecord::from(
      targetProfileName(), targetProjection(), zc::mv(semanticFeatures), zc::mv(specifications));
  ZC_REQUIRE(profile != zc::none);
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  ZC_IF_SOME(value, profile) { profiles.add(zc::mv(value)); }
  auto registry = target::TargetRegistrySnapshot::from(targetProfileName(), zc::mv(profiles));
  ZC_IF_SOME(value, registry) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid primitive-binary target registry");
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid primitive-binary target selection");
}

target::VerifiedTargetSelection verifiedTargetSelection(
    const target::TargetRegistrySnapshot& registry) {
  auto result = registry.verify(targetSelection(registry));
  ZC_REQUIRE(result.is<target::VerifiedTargetSelection>());
  return zc::mv(result.get<target::VerifiedTargetSelection>());
}

package::VerifiedPackageCompilationRequest compilationRequest(
    const target::TargetRegistrySnapshot& registry) {
  zc::Vector<package::VerifiedCompilationRoot> roots;
  roots.add(package::VerifiedCompilationRoot::from(packageKey(), identity::CrateTargetKind::Binary,
                                                   scalar<identity::TargetName>("app"_zc), 2026,
                                                   false, mainPath()));
  auto result = package::VerifiedPackageCompilationRequest::from(
      zc::mv(roots), targetSelection(registry), targetSelection(registry),
      package::SelectedLanguageOptions{}, package::PackageLockMode::PreferLocked);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid primitive-binary compilation request");
}

class MemoryFreshDirectory final : public package::FreshSourceDirectory {
public:
  MemoryFreshDirectory() : rootValue(zc::newInMemoryDirectory(zc::nullClock())) {}
  ~MemoryFreshDirectory() noexcept override = default;
  const zc::Directory& root() const override { return *rootValue; }
  zc::Maybe<package::MaterializationIssue> finish() override { return zc::none; }

private:
  zc::Own<zc::Directory> rootValue;
};

class MemoryFreshDirectoryFactory final : public package::FreshSourceDirectoryFactory {
public:
  package::FreshSourceDirectoryResult create() override {
    zc::Own<package::FreshSourceDirectory> result = zc::heap<MemoryFreshDirectory>();
    return zc::mv(result);
  }
};

package::DigestVerifiedSourceSnapshot sourceSnapshot(zc::StringPtr sourceText) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(sourceText);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::ResolutionOutput resolution(zc::MemoryResource& resource, zc::StringPtr sourceText) {
  package::ManifestParser parser;
  zc::Vector<identity::CanonicalRelativePath> files;
  auto inventory = package::PackageSourceInventory::from(zc::mv(files));
  ZC_REQUIRE(inventory != zc::none);
  package::NormalizedManifest normalized = [&]() {
    ZC_IF_SOME(sourceInventory, inventory) {
      zc::Vector<identity::CanonicalPathSegment> documentSegments;
      documentSegments.add(scalar<identity::CanonicalPathSegment>("Zom.toml"_zc));
      auto parsed = parser.parseWorkspaceManifest(
          identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(documentSegments)),
          "[package]\nname = \"app\"\nversion = \"1.0.0\"\nedition = \"2026\"\n"_zc,
          sourceInventory);
      ZC_REQUIRE(parsed.is<package::NormalizedManifest>());
      return zc::mv(parsed.get<package::NormalizedManifest>());
    }
    ZC_UNREACHABLE
  }();
  auto record = package::LocalPackageRecord::from(packageBase(), zc::mv(normalized),
                                                  sourceSnapshot(sourceText));
  ZC_REQUIRE(record != zc::none);
  zc::Vector<package::ResolverRelease> releases;
  ZC_IF_SOME(value, record) { releases.add(package::ResolverRelease::fromLocal(value)); }
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase(), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

zc::Vector<package::ResolvedPackageSourceSnapshot> resolvedSnapshots(zc::StringPtr sourceText) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(
      package::ResolvedPackageSourceSnapshot::from(packageBase(), sourceSnapshot(sourceText)));
  return snapshots;
}

/// \brief Drives the checker fact chain up to the body checker for one user module.
///
/// This deliberately stops before ownership surface admission / MIR: the goal is
/// to observe the body checker's published `CheckedFactsCandidate` for a scalar
/// equality comparison of two parameters, not to lower it.
class PrimitiveBinaryFixture final {
public:
  explicit PrimitiveBinaryFixture(zc::StringPtr sourceText, bool standardMarkerPolicies = false)
      : session(contextFactory, languageOptions, compilerOptions) {
    auto registry = targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        compilationRequest(registry), verifiedTargetSelection(registry),
        verifiedTargetSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), sourceText),
        resolvedSnapshots(sourceText));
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
              markerPolicyRegistry(), identities});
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

    auto inventoryResult =
        BodyFactRequirementInventoryBuilder::build({boundModule(), identities, semanticTypes()});
    ZC_REQUIRE(inventoryResult.is<VerifiedBodyFactRequirementInventory>());
    bodyRequirements = zc::mv(inventoryResult).get<VerifiedBodyFactRequirementInventory>();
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
                               crate.key().semanticOptions()};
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
};

using Error = checked::CheckerErrorId;
using Producer = checked::CheckerDiagnosticProducer;

zc::String sourceTextAt(zc::StringPtr source, const identity::SourceSpan& span) {
  ZC_REQUIRE(span.byteStart() < span.byteEnd());
  ZC_REQUIRE(span.byteEnd() <= source.size());
  return zc::heapString(source.slice(span.byteStart(), span.byteEnd()));
}

void expectBodyFailure(zc::StringPtr source, Error error, Producer producer,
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

const checked::TypedCallFact& soleEqualityCall(const checked::VerifiedCheckedFacts& facts) {
  zc::Maybe<const checked::TypedCallFact&> found;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    ZC_REQUIRE(found == zc::none);
    found = entry.value;
  }
  ZC_IF_SOME(value, found) { return value; }
  ZC_FAIL_REQUIRE("expected exactly one primitive equality call fact");
}

}  // namespace

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveEqualityCallFactForScalarParameters") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32, b: i32) -> bool { if (a == b) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.successType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_EXPECT(call.invocation.receiver == zc::none);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[0].parameterType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].parameterType == i32);

  bool binaryNodeIsBool = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == call.node) binaryNodeIsBool = entry.value == boolType;
  }
  ZC_EXPECT(binaryNodeIsBool);
}

ZC_TEST("PrimitiveBinaryOperation.ProjectsBinaryOperatorDispatchSite") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32, b: i32) -> bool { if (a == b) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  auto dispatch = fixture.buildDispatchFacts(facts);

  zc::Maybe<const dispatch::VerifiedDispatchFact&> primitive;
  for (const auto& fact : dispatch.facts()) {
    if (!fact.fact.target.variant().is<dispatch::PrimitiveTarget>()) continue;
    ZC_REQUIRE(primitive == zc::none);
    primitive = fact;
  }
  ZC_REQUIRE(primitive != zc::none);
  ZC_IF_SOME(value, primitive) {
    ZC_EXPECT(value.fact.target.variant().get<dispatch::PrimitiveTarget>().operation ==
              PrimitiveOperation::Eq);
    ZC_EXPECT(value.fact.arguments.size() == 2);
  }
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveOrderingCallFactForScalarParameters") {
  PrimitiveBinaryFixture fixture(
      "fn lt(a: i32, b: i32) -> bool { if (a < b) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.successType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.RejectsNonComparisonScalarBinaryOperation") {
  // An arithmetic result is not bool, so it cannot drive an `if` discriminant.
  // The arithmetic operator stays unsupported in condition position; the body
  // checker drains the free function body as ZOM4099 rather than a
  // missing-fact invariant.
  PrimitiveBinaryFixture fixture(
      "fn add(a: i32, b: i32) -> bool { if (a + b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("PrimitiveUnaryOperation.ReportsLogicalNotOnIntegerAsTypeError") {
  // `!a` on an integer operand is a type error: LogicalNot is defined for bool
  // only. The body checker reports ZOM4132 instead of draining as ZOM4099.
  PrimitiveBinaryFixture fixture("fn not(a: i32) -> bool { return !a; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::InvalidUnaryOperands());
}

ZC_TEST("ConditionalExpression.ReportsNonBoolConditionAsTypeError") {
  // A ternary whose condition is an integer reference is a type error: the
  // condition must have type bool. The body checker reports ZOM4045 instead of
  // draining as ZOM4099.
  PrimitiveBinaryFixture fixture("fn tern(a: i32) -> i32 { let x = a ? 1 : 2; return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::ConditionMustBeBool());
}

ZC_TEST("ConditionalExpression.ReportsMismatchedBranchTypesAsTypeError") {
  // A ternary whose two branches carry different types (i32 vs bool) is a type
  // error. The body checker reports ZOM4009 instead of draining as ZOM4099.
  PrimitiveBinaryFixture fixture(
      "fn tern(a: bool) -> i32 { let x = a ? 1 : true; return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("MatchExpression.ReportsNonBoolScrutineeAsTypeError") {
  // A boolean match whose scrutinee is an integer reference is a type error:
  // the scrutinee type must match the bool pattern type. The body checker
  // reports ZOM4133 instead of draining as ZOM4099.
  PrimitiveBinaryFixture fixture(
      "fn m(a: i32) -> i32 { let x = match (a) { when true => 1; when false => 2; }; "
      "return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::MatchScrutineePatternMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedScalarOperandTypes") {
  // i32 and i64 are both scalars but not the same scalar. The comparison is not
  // defined for them, which is a user error rather than a compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32, b: i64) -> bool { if (a == b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsArithmeticOperatorOnBoolOperands") {
  // Arithmetic is not defined for bool (bool combines with the logical
  // operators), so `a + b` on bool parameters is a type error, not an
  // unimplemented form or a compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn add(a: bool, b: bool) -> i32 { let y: i32 = 0; let x: bool = a + b; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::InvalidBinaryOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsOrderingComparisonOnBoolOperands") {
  // Ordering comparisons are not defined for bool (bool supports equality but
  // not ordering), so `a < b` on bool parameters reports ZOM4029.
  PrimitiveBinaryFixture fixture(
      "fn lt(a: bool, b: bool) -> bool { if (a < b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveEqualityCallFactForParameterAndLiteral") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32) -> bool { if (a == 0) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);

  // The literal operand carries a literal-backed CheckedArgumentFact whose node
  // resolves to a scalar-literal node with a matching literal fact.
  bool literalArgumentBacked = false;
  for (const auto& literal : facts.literals().entries()) {
    if (literal.value.node == call.invocation.arguments[1].sourceNode &&
        literal.value.type == i32) {
      literalArgumentBacked = true;
    }
  }
  ZC_EXPECT(literalArgumentBacked);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveEqualityCallFactForLiteralAndParameter") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32) -> bool { if (0 == a) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  bool literalArgumentBacked = false;
  for (const auto& literal : facts.literals().entries()) {
    if (literal.value.node == call.invocation.arguments[0].sourceNode &&
        literal.value.type == i32) {
      literalArgumentBacked = true;
    }
  }
  ZC_EXPECT(literalArgumentBacked);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveOrderingCallFactForParameterAndLiteral") {
  PrimitiveBinaryFixture fixture(
      "fn lt(a: i32) -> bool { if (a < 5) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedLiteralOperandType") {
  // The parameter is i32 while the literal is a float. Operands the comparison
  // is not defined for are a user error, so this reports ZOM4029 rather than a
  // compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32) -> bool { if (a == 1.0) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveComparisonCallFactForReturnPositionComparison") {
  // The checker keys on the BinaryExpr node, not its syntactic position, so a
  // `return a < b` body produces the same PrimitiveCallable fact as the
  // conditional-condition form.
  PrimitiveBinaryFixture fixture("fn lt(a: i32, b: i32) -> bool { return a < b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.successType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_EXPECT(call.invocation.receiver == zc::none);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);

  bool binaryNodeIsBool = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == call.node) binaryNodeIsBool = entry.value == boolType;
  }
  ZC_EXPECT(binaryNodeIsBool);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveArithmeticCallFactWithOperandResultType") {
  // `return a + b` for two i32 parameters produces a PrimitiveCallable{Add}
  // whose result type is the operand type (i32), NOT bool. This is the key
  // difference from a comparison, whose result is always bool.
  PrimitiveBinaryFixture fixture("fn add(a: i32, b: i32) -> i32 { return a + b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  // The result type is the operand type i32, not bool.
  ZC_EXPECT(call.invocation.successType == i32);
  ZC_EXPECT(call.invocation.resultType == i32);
  ZC_EXPECT(call.invocation.resultType != boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);

  bool binaryNodeIsOperandType = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == call.node) binaryNodeIsOperandType = entry.value == i32;
  }
  ZC_EXPECT(binaryNodeIsOperandType);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveBitwiseCallFactWithOperandResultType") {
  // A bitwise operator behaves like an arithmetic operator: the result is the
  // operand type, not bool.
  PrimitiveBinaryFixture fixture("fn band(a: i32, b: i32) -> i32 { return a & b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::BitAnd);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(call.invocation.resultType == i32);
}

ZC_TEST("PrimitiveBinaryOperation.RejectsArithmeticConditionAsNonBool") {
  // An arithmetic result is not bool, so it cannot drive an `if` discriminant;
  // the arithmetic operator stays unsupported in condition position and the body
  // is rejected as an unsupported function body construct (ZOM4099).
  PrimitiveBinaryFixture fixture(
      "fn add(a: i32, b: i32) -> bool { if (a + b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsLogicalAndCallFactForReturnPosition") {
  // Logical `&&` lowers to a PrimitiveCallable{LogicalAnd} call fact. The
  // body checker admits it as a primitive binary operation on Bool.
  PrimitiveBinaryFixture fixture("fn conj(a: bool, b: bool) -> bool { return a && b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::LogicalAnd);

  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == boolType);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveArithmeticCallFactForBinaryLocalInitializer") {
  // `let x: i32 = a + b` as a sequential local initializer produces a
  // PrimitiveCallable{Add} whose result type is the operand type i32.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: i32 = a + b; let y: i32 = x; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == i32);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsBinaryLocalInitializerReferencingEarlierLocal") {
  // The second initializer `x * b` references the earlier local x; the checker
  // resolves it and emits a second PrimitiveCallable{Mul}. Two binary local
  // initializers yield two primitive call facts.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: i32 = a + b; let y: i32 = x * b; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  bool sawAdd = false;
  bool sawMul = false;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    const auto operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation == PrimitiveOperation::Add) sawAdd = true;
    if (operation == PrimitiveOperation::Mul) sawMul = true;
  }
  ZC_EXPECT(sawAdd);
  ZC_EXPECT(sawMul);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsBoolComparisonBinaryLocalInitializer") {
  // A relational comparison initializer `let f: bool = a < b` produces a
  // PrimitiveCallable{Lt} whose result type is bool.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> bool { let g: bool = a < b; let h: bool = g; return h; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.ChecksLiteralOperandsInReturnType") {
  PrimitiveBinaryFixture fixture("fn f() -> u8 { return 40 + 2; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);
  const auto u8 = fixture.primitive(type::semantic::PrimitiveKind::U8);
  ZC_EXPECT(call.invocation.resultType == u8);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_REQUIRE(facts.literals().size() == 2);
  for (const auto& argument : call.invocation.arguments) { ZC_EXPECT(argument.sourceType == u8); }
  ZC_EXPECT(facts.literals().entryFor(call.node) == zc::none);
}

ZC_TEST("PrimitiveUnaryOperation.EmitsNegationOfLiteralAsOperation") {
  PrimitiveBinaryFixture fixture("fn f() -> i32 { return -40; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Neg);
  ZC_EXPECT(facts.literals().size() == 1);
  ZC_EXPECT(facts.literals().entryFor(call.node) == zc::none);
}

ZC_TEST("PrimitiveBinaryOperation.ChecksLiteralPairsInAnnotatedInitializers") {
  PrimitiveBinaryFixture fixture("fn f() -> i32 { let y: i32 = 40 + 2; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);
}

ZC_TEST("ArrayIndex.ChecksBranchWriteAndFollowingReadAsPlaces") {
  PrimitiveBinaryFixture fixture(
      "fn f(flag: bool) -> i32 { mut a: [i32; 3] = [1, 2, 3]; "
      "if (flag) { a[0] = 41; } return a[0]; }\n"_zc,
      /*standardMarkerPolicies=*/true);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.indexes().size() == 2);
  size_t writes = 0;
  size_t reads = 0;
  for (const auto& entry : facts.indexes().entries()) {
    const auto& index = entry.value;
    const auto& place = ZC_REQUIRE_NONNULL(facts.places().entryFor(index.node)).value;
    const auto& call = ZC_REQUIRE_NONNULL(facts.calls().entryFor(index.node)).value;
    const auto& selected = call.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    ZC_EXPECT(place.root.variant().is<checked::OwnerLocalPlaceRoot>());
    ZC_REQUIRE(place.projections.size() == 1);
    ZC_EXPECT(place.projections[0].variant().is<checked::IndexProjection>());
    ZC_EXPECT(facts.literals().entryFor(index.node) == zc::none);
    ZC_EXPECT(call.invocation.resultType == index.accessResultType);
    ZC_EXPECT(place.type == index.elementType);
    if (index.accessMode == checked::IndexAccessMode::MutablePlace) {
      ++writes;
      ZC_EXPECT(place.mutablePlace);
      ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation ==
                PrimitiveOperation::IndexMut);
      auto result = fixture.semanticTypes().get(index.accessResultType);
      ZC_REQUIRE(result.is<type::SemanticTypeLookup>());
      const auto& data = result.get<type::SemanticTypeLookup>().data();
      ZC_REQUIRE(data.is<type::semantic::ReferenceTypeData>());
      const auto& reference = data.get<type::semantic::ReferenceTypeData>();
      ZC_EXPECT(reference.mutability == type::semantic::Mutability::Mutable);
      ZC_EXPECT(reference.referent == index.elementType);
    } else {
      ++reads;
      ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Index);
      ZC_EXPECT(index.accessResultType == index.elementType);
    }
  }
  ZC_EXPECT(writes == 1);
  ZC_EXPECT(reads == 1);
}

ZC_TEST("ArrayLiteral.ReportsAnElementTypeErrorBeforeCheckingLoweringSupport") {
  PrimitiveBinaryFixture fixture(
      "fn f(value: bool) -> i32 { let values: [i32; 2] = [1, value]; return 0; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& diagnostics = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].diagnostic == checked::CheckerErrorId::ArrayElementTypeMismatch());
}

ZC_TEST("BodyChecking.UnsupportedOptionalMemberProducesASourceDiagnostic") {
  PrimitiveBinaryFixture fixture(
      "fn f(value: i32) { let member = value?.field; let fallback = value ?? 0; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& diagnostics = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedOperandTypesInsideAMethodBody") {
  // The same refusal inside a method body. A diagnostic needs an owner to build
  // its recovery root, and the owner lookup once admitted only
  // DefinitionKind::Function, so every owner-scoped checker diagnostic silently
  // fell through to the invariant rail inside a method, constructor, or
  // destructor.
  PrimitiveBinaryFixture fixture(
      "class C {\n"
      "    fn m(a: i32, b: i64) -> i32 { if (a != b) { return 1; } else { return 0; } }\n"
      "}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedArithmeticOperandTypes") {
  // The arithmetic sibling of ReportsMismatchedScalarOperandTypes: i32 and i64
  // are both scalars but not the same scalar, so `+` is not defined for them.
  // This is a user error and reports ZOM4028, not a compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i64) -> i32 { let x: i32 = a + b; let y: i32 = a; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::InvalidBinaryOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsTypeMismatchedIdentifierLocalInitializer") {
  // `let x: bool = a` declares a bool local from an i32 parameter. The
  // annotation is authoritative, so the mismatch must be reported. This was
  // previously accepted silently: ownerLocalReferenceType reports a local's type
  // as its initializer's type, so the bool local bound an i32 with no
  // diagnostic at all.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> i32 { let x: bool = a; return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsTypeMismatchedBinaryLocalInitializer") {
  // `let x: bool = a + b` declares a bool local but the arithmetic result is i32.
  // The annotation is authoritative, so this is a user error and reports ZOM4009,
  // the same as the bare-identifier form `let x: bool = a`.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: bool = a + b; let y: i32 = b; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsTypeMismatchedComparisonLocalInitializer") {
  // The other direction: `let x: i32 = a < b` declares an i32 local but a
  // comparison produces bool.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: i32 = a < b; let y: i32 = b; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsLogicalAndCallFactForBoolLocalInitializer") {
  // `let x: bool = a && b` produces a PrimitiveCallable{LogicalAnd} call fact
  // whose result type is the operand type Bool.
  PrimitiveBinaryFixture fixture(
      "fn f(a: bool, b: bool) -> bool { let x: bool = a && b; let y: bool = x; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::LogicalAnd);

  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == boolType);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsTwoArithmeticCallFactsForNestedOperand") {
  // `let z: i32 = a + b * c` nests a `b * c` binary as the right operand of the
  // outer `+`. Both the outer Add and the inner Mul produce PrimitiveCallable
  // facts of operand type i32, so the body carries two primitive call facts.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32, c: i32) -> i32 { let z: i32 = a + b * c; let w: i32 = z; return w; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  bool sawAdd = false;
  bool sawMul = false;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    const auto operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation == PrimitiveOperation::Add) sawAdd = true;
    if (operation == PrimitiveOperation::Mul) sawMul = true;
    ZC_EXPECT(entry.value.invocation.calleeType == i32);
    ZC_EXPECT(entry.value.invocation.resultType == i32);
  }
  ZC_EXPECT(sawAdd);
  ZC_EXPECT(sawMul);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsLogicalAndWithNestedLogicalOrCallFacts") {
  // `(a || b) && c` nests a `a || b` binary as the left operand of the outer
  // `&&`. Both the outer LogicalAnd and the inner LogicalOr produce
  // PrimitiveCallable facts, so the body carries two primitive call facts.
  PrimitiveBinaryFixture fixture(
      "fn f(a: bool, b: bool, c: bool) -> bool { let z: bool = (a || b) && c; let w: bool = z; "
      "return w; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  bool sawLogicalAnd = false;
  bool sawLogicalOr = false;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    const auto operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation == PrimitiveOperation::LogicalAnd) sawLogicalAnd = true;
    if (operation == PrimitiveOperation::LogicalOr) sawLogicalOr = true;
    ZC_EXPECT(entry.value.invocation.calleeType == boolType);
    ZC_EXPECT(entry.value.invocation.resultType == boolType);
  }
  ZC_EXPECT(sawLogicalAnd);
  ZC_EXPECT(sawLogicalOr);
}

ZC_TEST("PrimitiveBinaryOperation.RejectsTypeMismatchedNestedOperandInitializer") {
  // `let z: bool = a + b * c` declares a bool local but the nested arithmetic
  // result is i32. The inner binary's node-type fact is produced later in
  // schema preorder than the outer binary site, so the declared-vs-result
  // comparison derives the nested result type structurally and reports ZOM4009,
  // the same user error as the flat `let x: bool = a + b` form.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32, c: i32) -> i32 { let z: bool = a + b * c; let w: i32 = c; return w; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("LocalWrite.EmitsParameterReferenceWriteValueFact") {
  // `x = a` where `a` is an i32 parameter: the body checker admits the write and
  // types the write target and the parameter-reference RHS as i32, exactly as
  // the scalar-literal write does but with an identifier value. The RHS resolves
  // to the callable parameter, so it lowers downstream to a place-use.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> i32 { mut x: i32 = 0; x = a; return x; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);

  // Locate the assignment node `x = a` and its RHS identifier `a` in the tree.
  const auto& tree = fixture.tree();
  ast::NodeId assignmentNode;
  ast::NodeId writeValueNode;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return;
    assignmentNode = node;
    writeValueNode = ast::NodeId(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  });
  ZC_REQUIRE(tree.contains(assignmentNode));
  ZC_REQUIRE(tree.contains(writeValueNode));
  ZC_EXPECT(tree.node(writeValueNode).kind == ast::SyntaxKind::IdentExpr);

  // Both the assignment node and the parameter-reference RHS are typed i32.
  bool assignmentIsI32 = false;
  bool writeValueIsI32 = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == assignmentNode) assignmentIsI32 = entry.value == i32;
    if (entry.key == writeValueNode) writeValueIsI32 = entry.value == i32;
  }
  ZC_EXPECT(assignmentIsI32);
  ZC_EXPECT(writeValueIsI32);

  // The RHS is a plain scalar reference, not a literal: no literal fact is
  // produced for it.
  for (const auto& entry : facts.literals().entries()) { ZC_EXPECT(entry.key != writeValueNode); }
}

ZC_TEST("LocalWrite.EmitsBinaryWriteValueCallFact") {
  // `x = a + b` where `a` and `b` are i32 parameters: the body checker admits the
  // write and produces a primitive-binary call fact for the RHS binary node,
  // keyed on the assignment's value node, of operand and result type i32. The
  // RHS is not a literal, so no literal fact is produced for the binary node.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { mut x: i32 = 0; x = a + b; return x; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);

  // Locate the assignment node `x = a + b` and its RHS binary node in the tree.
  const auto& tree = fixture.tree();
  ast::NodeId assignmentNode;
  ast::NodeId writeValueNode;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return;
    assignmentNode = node;
    writeValueNode = ast::NodeId(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  });
  ZC_REQUIRE(tree.contains(assignmentNode));
  ZC_REQUIRE(tree.contains(writeValueNode));
  ZC_EXPECT(tree.node(writeValueNode).kind == ast::SyntaxKind::BinaryExpr);

  // The RHS binary node carries a primitive Add call fact of operand type i32.
  bool sawAddWrite = false;
  for (const auto& entry : facts.calls().entries()) {
    if (entry.key != writeValueNode) continue;
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    sawAddWrite = selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add;
    ZC_EXPECT(entry.value.invocation.calleeType == i32);
    ZC_EXPECT(entry.value.invocation.resultType == i32);
  }
  ZC_EXPECT(sawAddWrite);

  // The RHS binary is not a literal: no literal fact is produced for its node.
  for (const auto& entry : facts.literals().entries()) { ZC_EXPECT(entry.key != writeValueNode); }
}

ZC_TEST("LocalWrite.RejectsCallValueWriteAtSurfaceAdmission") {
  // A write whose RHS is a call (`x = g()`) is not a scalar literal or an
  // identifier reference, so it is not an admitted mutable-local write shape and
  // the whole function body fails ownership surface admission. Only literal and
  // identifier write values are admitted in this slice.
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
  constexpr zc::StringPtr source =
      "fn g() -> i32 { return 0; }\n"
      "fn f() -> i32 { mut x: i32 = 0; x = g(); return x; }\n"_zc;
  auto registry = targetRegistry();
  auto input = driver::VerifiedPackageSessionInput::from(
      compilationRequest(registry), verifiedTargetSelection(registry),
      verifiedTargetSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), source), resolvedSnapshots(source));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  driver::core_library_test::installCoreSources(session);
  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());
  auto identityAuthority = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identityAuthority != zc::none);
  const auto& identities = ZC_REQUIRE_NONNULL(identityAuthority);
  const auto& userBound = driver::core_library_test::soleUserBoundModule(identities);
  auto admission = ownership::SurfaceAdmissionBuilder::admit(userBound.retain());
  ZC_EXPECT(admission.is<ownership::SurfaceSourceRejected>());
}

// A concrete value assigned to an annotated bare-principal dyn existential
// records a single DynErase coercion. The interface declares a method (so it is
// a behavior interface) but the body under test is only `erase`; the body
// checker does not require the impl method body here.
ZC_TEST("ConcreteToDynErasure.RecordsDynEraseAtAnnotatedInitializer") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let d: dyn Drawable = c;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
  auto& candidate = result.get<checked::CheckedFactsCandidate>();
  ZC_EXPECT(candidate.coercions.size() == 1);
  ZC_REQUIRE(candidate.coercions.size() == 1);
  const auto& adjustment = candidate.coercions.entries()[0].value;
  ZC_EXPECT(adjustment.site == checked::CoercionSite::AnnotatedInitializer);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0].variant().is<checked::DynEraseStep>());
  ZC_IF_SOME(step, adjustment.steps[0].variant().tryGet<checked::DynEraseStep>()) {
    ZC_EXPECT(candidate.witnessStore.contains(step.witnesses));
  }
}

// The recorded DynErase coercion survives the full checked-facts verifier and
// repository adoption with its canonical encoding, proving the fact is
// publishable rather than merely constructed.
ZC_TEST("ConcreteToDynErasure.VerifiesAndAdoptsDynEraseCoercion") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let d: dyn Drawable = c;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.coercions().size() == 1);
}

// A concrete type with no impl of the declared dyn interface is a ZOM4018
// source rejection, never an invariant.
ZC_TEST("ConcreteToDynErasure.RejectsConcreteWithoutImpl") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "struct Square {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(s: Square) -> i32 {\n    let d: dyn Drawable = s;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::CheckerTraitNotImplemented());
}

// An unrelated primitive type erased to a dyn interface is also ZOM4018.
ZC_TEST("ConcreteToDynErasure.RejectsUnrelatedConcreteType") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "fn erase(v: i32) -> i32 {\n    let d: dyn Drawable = v;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::CheckerTraitNotImplemented());
}

// Copying an already-dyn parameter into a same-shape dyn local is an identity
// move: no DynErase coercion and no rejection (previously an invariant ICE).
ZC_TEST("ConcreteToDynErasure.IdentityDynParameterCopyNeedsNoCoercion") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "fn copy(d: dyn Drawable) -> i32 {\n    let b: dyn Drawable = d;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
  ZC_EXPECT(result.get<checked::CheckedFactsCandidate>().coercions.size() == 0);
}

ZC_TEST("ConcreteToDynErasure.DirectCallResultKeepsItsExistentialIdentity") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
fn keep(value: dyn Drawable) -> dyn Drawable {
    return value;
}
fn forward(value: dyn Drawable) -> dyn Drawable {
    return keep(value);
}
fn copy(value: dyn Drawable) -> i32 {
    let first = keep(value);
    let next = first;
    let copied: dyn Drawable = next;
    return 1;
}
)zom");
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.calls().entries().size() == 2);
  ZC_EXPECT(facts.coercions().size() == 0);
}

ZC_TEST("ConcreteToDynErasure.AssociatedTypeWitnessIsSharedAcrossInitializers") {
  PrimitiveBinaryFixture fixture(R"zom(interface Iterator { type Item; }
struct Counter {}
impl Iterator for Counter { type Item = i32; }
fn erase(first: Counter, second: Counter) -> i32 {
    let one: dyn Iterator<Item = i32> = first;
    let two: dyn Iterator<Item = i32> = second;
    return 1;
}
)zom");
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.coercions().size() == 2);
  const auto& witnesses = facts.witnessStore();
  const auto records = witnesses.records();
  ZC_REQUIRE(records.size() == 1);
  ZC_REQUIRE(records[0].value.entries.size() == 1);
  const auto& entry = records[0].value.entries[0];
  ZC_REQUIRE(entry.associatedBindings.size() == 1);
  ZC_EXPECT(entry.associatedBindings[0].type ==
            fixture.primitive(type::semantic::PrimitiveKind::I32));
  auto witnessId = witnesses.idAt(0);
  ZC_REQUIRE(witnessId != zc::none);
  for (const auto& adjustment : facts.coercions().entries()) {
    ZC_EXPECT(adjustment.value.site == checked::CoercionSite::AnnotatedInitializer);
    ZC_REQUIRE(adjustment.value.steps.size() == 1);
    const auto& step = adjustment.value.steps[0].variant();
    ZC_REQUIRE(step.is<checked::DynEraseStep>());
    ZC_EXPECT(step.get<checked::DynEraseStep>().witnesses == ZC_ASSERT_NONNULL(witnessId));
  }
}

ZC_TEST("DynMarkerBounds.ReorderedBodyAnnotationIsAnIdentityCopy") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface First {}
interface Second {}
fn copy(value: dyn Drawable + Second + First) -> i32 {
    let local: dyn Drawable + First + Second = value;
    return 1;
}
)zom");
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.coercions().size() == 0);
}

ZC_TEST("DynMarkerBounds.BodyAnnotationMismatchRendersBothMarkers") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface First {}
interface Second {}
fn copy(value: dyn Drawable + First) -> i32 {
    let local: dyn Drawable + Second = value;
    return 1;
}
)zom");
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& failures = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(fixture.render(failures[0].arguments[0]) == "dyn app::Drawable + app::Second"_zc);
  ZC_EXPECT(fixture.render(failures[0].arguments[1]) == "dyn app::Drawable + app::First"_zc);
}

ZC_TEST("DynMarkerBounds.BodyAnnotationReportsEveryInvalidBound") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface Marker {}
struct Plain {}
fn check() -> i32 {
    let local: dyn Drawable + Missing + Plain + Marker + app::Marker;
    return 1;
}
)zom");
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<BodyTypeAnnotationsRejected>());
  const auto& failures = result.get<BodyTypeAnnotationsRejected>().failures;
  ZC_REQUIRE(failures.size() == 3);
  ZC_EXPECT(failures[0].diagnostic == signature::SignatureSourceDiagnostic::TypeNameUnresolved);
  ZC_EXPECT(failures[1].diagnostic ==
            signature::SignatureSourceDiagnostic::DynMarkerNotMarkerInterface);
  ZC_EXPECT(failures[2].diagnostic ==
            signature::SignatureSourceDiagnostic::DuplicateInterfaceBound);
}

ZC_TEST("DynMarkerBounds.ConcreteValueRequiresMarkerErasureSupport") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface Marker {}
struct Circle {}
impl Drawable for Circle {}
unsafe impl Marker for Circle;
fn erase(value: Circle) -> i32 {
    let local: dyn Drawable + Marker = value;
    return 1;
}
)zom");
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& failures = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(fixture.render(failures[0].arguments[0]) == "dyn app::Drawable + app::Marker"_zc);
  ZC_EXPECT(fixture.render(failures[0].arguments[1]) == "app::Circle"_zc);
}

// Chaining through an earlier dyn-erased local records only one erasure; the
// dyn-to-dyn second copy is an identity move rather than a fabricated erasure.
ZC_TEST("ConcreteToDynErasure.ErasedLocalChainRecordsSingleErasure") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let a: dyn Drawable = c;\n"
      "    let b: dyn Drawable = a;\n    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
  ZC_EXPECT(result.get<checked::CheckedFactsCandidate>().coercions.size() == 1);
}

// Moving an erased dyn local back into a concrete local is an unsound
// downcast and must fail as an ordinary type mismatch, never be accepted.
ZC_TEST("ConcreteToDynErasure.RejectsDynToConcreteDowncast") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let a: dyn Drawable = c;\n"
      "    let b: Circle = a;\n    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

// A generic concrete type with a real impl is outside the non-generic erasure
// slice; it reports a semantics-unavailable diagnostic, not a false
// "trait not implemented" obligation.
ZC_TEST("ConcreteToDynErasure.GenericConcreteReportsUnsupportedNotMissingImpl") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Box<T> {}\n"
      "impl Drawable for Box<i32> {}\n"
      "fn erase(b: Box<i32>) -> i32 {\n    let d: dyn Drawable = b;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::GenericConcreteDynErasureUnsupported());
}

// Passing a concrete value to a dyn parameter attaches a single DynErase
// adjustment to the call's argument fact (argument-position erasure).
ZC_TEST("ConcreteToDynErasure.ArgumentPositionAttachesDynEraseAdjustment") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn render(d: dyn Drawable) -> i32 { return 1; }\n"
      "fn erase(c: Circle) -> i32 {\n    let r: i32 = render(c);\n    return r;\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value;
  ZC_REQUIRE(call.invocation.arguments.size() == 1);
  const auto& argument = call.invocation.arguments[0];
  ZC_REQUIRE(argument.adjustment != zc::none);
  const auto& adjustment = ZC_ASSERT_NONNULL(argument.adjustment);
  ZC_EXPECT(adjustment.site == checked::CoercionSite::Argument);
  ZC_EXPECT(adjustment.source == argument.sourceType);
  ZC_EXPECT(adjustment.destination == argument.parameterType);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0].variant().is<checked::DynEraseStep>());
  ZC_IF_SOME(step, adjustment.steps[0].variant().tryGet<checked::DynEraseStep>()) {
    ZC_EXPECT(facts.witnessStore().contains(step.witnesses));
  }
  // Argument erasures do not occupy the top-level coercion map.
  ZC_EXPECT(facts.coercions().size() == 0);
}

// A concrete argument with no impl of the dyn parameter interface is
// ZOM4018 at the argument site.
ZC_TEST("ConcreteToDynErasure.ArgumentPositionRejectsMissingImpl") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Square {}\n"
      "fn render(d: dyn Drawable) -> i32 { return 1; }\n"
      "fn erase(s: Square) -> i32 {\n    let r: i32 = render(s);\n    return r;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::CheckerTraitNotImplemented());
}

// A generic concrete argument with a real impl is ZOM4124, not a false 4018.
ZC_TEST("ConcreteToDynErasure.ArgumentPositionGenericReportsUnsupported") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Box<T> {}\n"
      "impl Drawable for Box<i32> {}\n"
      "fn render(d: dyn Drawable) -> i32 { return 1; }\n"
      "fn erase(b: Box<i32>) -> i32 {\n    let r: i32 = render(b);\n    return r;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::GenericConcreteDynErasureUnsupported());
}

// A shared-receiver inherent method call on an immutable owner local is
// well-formed and the body checker now produces and verifies its call facts.
// The shared borrow lowering is admitted later at HIR; the checker itself
// accepts the call.
ZC_TEST("InherentMethodCall.SharedReceiverCallProducesCheckedFacts") {
  PrimitiveBinaryFixture fixture(
      "struct Cell {\n    value: i32,\n    fn get(this) -> i32 { return 7; }\n}\n"
      "fn entry() -> i32 {\n    let cell = Cell { value: 0 };\n    return cell.get();\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  const auto& selected = call.selected.variant();
  ZC_REQUIRE(selected.is<checked::ConcreteMethodCallable>());
  ZC_EXPECT(call.receiverMode != zc::none);
  ZC_IF_SOME(mode, call.receiverMode) { ZC_EXPECT(mode == checked::ReceiverMode::Shared); }
}

// Reading a field through the implicit `this` receiver inside a shared-receiver
// inherent method body now produces a receiver-parameter place fact with one
// field projection, with no source rejection or internal invariant.
ZC_TEST("InherentMethodCall.ThisFieldReadProducesReceiverParameterPlace") {
  PrimitiveBinaryFixture fixture(
      "struct Cell {\n    value: i32,\n"
      "    fn get(this) -> i32 { return this.value; }\n}\n"
      "fn entry() -> i32 {\n    let cell = Cell { value: 0 };\n    return cell.value;\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.members().entries().size() == 2);
  ZC_REQUIRE(facts.places().entries().size() == 2);
  bool foundReceiverFieldRead = false;
  for (const auto& entry : facts.places().entries()) {
    const auto& place = entry.value;
    if (place.root.variant().is<checked::CallableParameterPlaceRoot>()) {
      ZC_EXPECT(place.projections.size() == 1);
      ZC_EXPECT(place.projections[0].variant().is<checked::FieldProjection>());
      foundReceiverFieldRead = true;
    }
  }
  ZC_EXPECT(foundReceiverFieldRead);
}

ZC_TEST("PrimitiveBinaryOperation.InfersOperandTypeForUnannotatedArithmeticLocal") {
  // An unannotated local initialized from a parameter-plus-literal binary infers
  // the operand type: `let z = a + 1` binds i32 without an annotation.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> i32 { let z = a + 1; return z; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(call.invocation.resultType == i32);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);
}

ZC_TEST("PrimitiveBinaryOperation.InfersBoolForUnannotatedComparisonLocal") {
  // An unannotated local initialized from a relational comparison infers bool:
  // `let z = a == 1` binds bool without an annotation.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> bool { let z = a == 1; return z; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.InfersThroughUnannotatedBinaryLocalChain") {
  // Each unannotated local follows its binary initializer: the second
  // initializer `z + 2` references the first inferred local z and produces a
  // second Add fact, so the chain types without any annotation.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32) -> i32 { let z = a + 1; let w = z + 2; return w; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);
    ZC_EXPECT(entry.value.invocation.resultType == i32);
  }
}

ZC_TEST("PrimitiveBinaryOperation.RejectsFunctionValueOperandForUnannotatedLocal") {
  // A function name is not a first-class value in the lowering slice, so
  // `let a = g + 1` has no typed operand to infer from. The body drains with
  // ZOM4099 (FunctionBodySemanticsUnavailable), never an invariant.
  PrimitiveBinaryFixture fixture(
      "fn g() -> i32 { return 5; }\nfn f() -> i32 { let a = g + 1; return a; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("DirectCall.Argument.EmitsCheckedArgumentFactForI32OwnerLocal") {
  // A literal-initialized i32 owner local passed as the sole direct-call
  // argument rides the by-value scalar-local carrier: the call fact records one
  // ordinary argument with no coercion, just like a parameter argument.
  PrimitiveBinaryFixture fixture(
      "fn h(x: i32) -> i32 { return x; }\n"
      "fn f() -> i32 { let a: i32 = 7; return h(a); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t directCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::DirectCallable>()) continue;
    ++directCalls;
    const auto& invocation = entry.value.invocation;
    ZC_REQUIRE(invocation.arguments.size() == 1);
    ZC_EXPECT(invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(invocation.arguments[0].parameterType == i32);
    ZC_EXPECT(invocation.arguments[0].adjustment == zc::none);
    ZC_EXPECT(invocation.successType == i32);
    ZC_EXPECT(invocation.resultType == i32);
  }
  ZC_EXPECT(directCalls == 1);
}

ZC_TEST("DirectCall.Argument.EmitsCheckedArgumentFactForInferredI32OwnerLocal") {
  // The unannotated form `let a = 7` infers i32 from its integer initializer,
  // so the scalar-local carrier admits it without a declared annotation.
  PrimitiveBinaryFixture fixture(
      "fn h(x: i32) -> i32 { return x; }\n"
      "fn f() -> i32 { let a = 7; return h(a); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t directCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::DirectCallable>()) continue;
    ++directCalls;
    ZC_REQUIRE(entry.value.invocation.arguments.size() == 1);
    ZC_EXPECT(entry.value.invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.arguments[0].parameterType == i32);
  }
  ZC_EXPECT(directCalls == 1);
}

ZC_TEST("DirectCall.Argument.ReportsUnsupportedF64OwnerLocalAtTheDirectCall") {
  PrimitiveBinaryFixture fixture(
      "fn h(x: f64) -> f64 { return x; }\n"
      "fn f() -> f64 { let a: f64 = 7.0; return h(a); }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("LeadingLocalConditional.AdmitsComparisonOverLeadingI32Local") {
  // A scalar-local binding followed by an explicit-else comparison conditional
  // is an admitted body: the comparison's left operand reads the leading local
  // and its right operand is a scalar literal, and both arms return a literal.
  PrimitiveBinaryFixture fixture(
      "fn entry() -> i32 { let a: i32 = 1; if (a < 5) { return 41; } else { return 7; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  size_t comparisons = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::PrimitiveCallable>()) continue;
    const auto& operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation != checker::PrimitiveOperation::Lt) continue;
    ++comparisons;
    ZC_REQUIRE(entry.value.invocation.arguments.size() == 2);
    ZC_EXPECT(entry.value.invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.arguments[1].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.successType == boolType);
    ZC_EXPECT(entry.value.invocation.resultType == boolType);
  }
  ZC_EXPECT(comparisons == 1);
}

ZC_TEST("LeadingLocalConditional.AdmitsComparisonOverTwoLeadingI32Locals") {
  // Two leading locals may both feed the comparison; each operand resolves to a
  // distinct owner local of the shared operand type.
  PrimitiveBinaryFixture fixture(
      "fn entry() -> i32 { let a: i32 = 1; let b: i32 = 2;"
      " if (a < b) { return 41; } else { return 7; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t comparisons = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::PrimitiveCallable>()) continue;
    if (selected.get<checked::PrimitiveCallable>().operation != checker::PrimitiveOperation::Lt) {
      continue;
    }
    ++comparisons;
    ZC_REQUIRE(entry.value.invocation.arguments.size() == 2);
    ZC_EXPECT(entry.value.invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.arguments[1].sourceType == i32);
  }
  ZC_EXPECT(comparisons == 1);
}

ZC_TEST("BodyCapabilityDrain.BorrowOfByValueParameterDrainsAsZOM4099") {
  // A plain `&a` borrow of a by-value parameter is legal source the body slice
  // cannot lower yet (only the `&*x` reborrow shape is admitted). The body
  // checker drains it as ZOM4099 rather than a missing-fact invariant.
  PrimitiveBinaryFixture fixture("fn borrow(a: i32) -> i32 { let r = &a; return 0; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("BodyCapabilityDrain.BorrowOfOwnerLocalDrainsAsZOM4099") {
  // A borrow of an owner local whose initializer is a direct call cannot be
  // resolved at the borrow's stage (the call is typed at a later stage). The
  // body checker drains it as ZOM4099 rather than a missing-fact invariant.
  PrimitiveBinaryFixture fixture(
      "fn callee(a: i32) -> i32 { return a; }\n"
      "fn borrow(a: i32) -> i32 { let x = callee(a); let r = &x; return 0; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("BodyCapabilityDrain.BinaryExpressionCallArgumentDrainsAsZOM4099") {
  // A call argument that is a binary expression (`a + 1`) is legal source the
  // direct-call slice does not admit yet (only literal/parameter/local/enum-
  // variant arguments lower). The body checker drains it as ZOM4099 rather
  // than a missing-fact invariant.
  PrimitiveBinaryFixture fixture(
      "fn callee(a: i32) -> i32 { return a; }\n"
      "fn caller(a: i32) -> i32 { return callee(a + 1); }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("BodyCallDiagnostics.DistinguishValueArityFromExplicitTypeArity") {
  const zc::StringPtr arity[] = {"1"_zc, "2"_zc};
  expectBodyFailure(
      "fn id(value: i32) -> i32 { return value; }\n"
      "fn f() -> i32 { return id(1, 2); }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "id(1, 2)"_zc, zc::arrayPtr(arity));
  expectBodyFailure(
      "fn id<T>(value: T) -> T { return value; }\n"
      "fn f() -> i32 { return id(1, 2); }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "id(1, 2)"_zc, zc::arrayPtr(arity));
  expectBodyFailure(
      "fn id<T>(value: T) -> T { return value; }\n"
      "fn f() -> i32 { return id<i32, bool>(1); }\n"_zc,
      Error::ExplicitTypeArgumentCountMismatch(), Producer::Call, "id<i32, bool>(1)"_zc,
      zc::arrayPtr(arity));
  expectBodyFailure(
      "fn id(value: i32) -> i32 { return value; }\n"
      "fn f() -> i32 { return id<i32>(1); }\n"_zc,
      Error::ExplicitTypeArgumentsRequireGenericCallee(), Producer::Call, "id<i32>(1)"_zc);
}

ZC_TEST("BodyCallDiagnostics.RetainUnsolvedAndConflictingTypeArguments") {
  const zc::StringPtr unsolved[] = {"<type-parameter#0>"_zc};
  expectBodyFailure(
      "fn make<T>() -> i32 { return 0; }\n"
      "fn f() -> i32 { return make(); }\n"_zc,
      Error::CannotInferTypeParameter(), Producer::Inference, "make()"_zc, zc::arrayPtr(unsolved));
  const zc::StringPtr conflicting[] = {"i32"_zc, "bool"_zc, "argument"_zc};
  expectBodyFailure(
      "fn same<T>(a: T, b: T) -> T { return a; }\n"
      "fn f() -> i32 { return same(1, true); }\n"_zc,
      Error::CannotUnifyTypes(), Producer::Inference, "same(1, true)"_zc,
      zc::arrayPtr(conflicting));
}

ZC_TEST("BodyCallDiagnostics.RetainMethodArityAndImmutableReceiverName") {
  const zc::StringPtr arity[] = {"1"_zc, "2"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, fn get(this, a: i32) -> i32 { return a; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 0 }; return cell.get(1, 2); }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "cell.get(1, 2)"_zc, zc::arrayPtr(arity));
  const zc::StringPtr receiver[] = {"`cell`"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, mutating fn bump(this) -> i32 { return 7; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 0 }; return cell.bump(); }\n"_zc,
      Error::CannotMutateImmutableVariable(), Producer::Mutation, "cell.bump()"_zc,
      zc::arrayPtr(receiver));
}

ZC_TEST("BodyCallArguments.PublishFieldPlaceForOwnerLocalMethodArgument") {
  PrimitiveBinaryFixture fixture(
      "struct Cell { value: i32, fn echo(this, answer: i32) -> i32 { return answer; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 7 }; return cell.echo(cell.value); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::ConcreteMethodCallable>());
  const auto& receiver = ZC_REQUIRE_NONNULL(call.receiver);
  const auto& adjustment = ZC_REQUIRE_NONNULL(call.receiverAdjustment);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0] == checked::ReceiverAdjustmentStep::BorrowShared);
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = call.arguments[0];
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(argument.sourceType == i32);
  ZC_EXPECT(argument.parameterType == i32);
  ZC_EXPECT(argument.adjustment == zc::none);
  const auto& place = ZC_REQUIRE_NONNULL(facts.places().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(place.type == i32);
  ZC_REQUIRE(place.root.variant().is<checked::OwnerLocalPlaceRoot>());
  ZC_EXPECT(fixture.tree().node(receiver.sourceNode).kind == ast::SyntaxKind::IdentExpr);
  ZC_EXPECT(receiver.sourceType == adjustment.source);
  ZC_EXPECT(receiver.parameterType == adjustment.destination);
  ZC_REQUIRE(place.projections.size() == 1);
  const auto& projection = place.projections[0].variant();
  ZC_REQUIRE(projection.is<checked::FieldProjection>());
  const auto& member = ZC_REQUIRE_NONNULL(facts.members().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(projection.get<checked::FieldProjection>().field == member.member);
  ZC_EXPECT(member.receiverType == receiver.sourceType);
}

ZC_TEST("BodyOperatorDiagnostics.PreserveTypesForInvalidOperands") {
  const zc::StringPtr dereference[] = {"i32"_zc};
  expectBodyFailure("fn f(x: i32) -> i32 { return *x; }\n"_zc, Error::CannotDereferenceType(),
                    Producer::Dereference, "*x"_zc, zc::arrayPtr(dereference));
  const zc::StringPtr cast[] = {"bool"_zc, "i32"_zc};
  expectBodyFailure("fn f() -> i32 { return true as i32; }\n"_zc, Error::CheckerInvalidCast(),
                    Producer::Cast, "true as i32"_zc, zc::arrayPtr(cast));
  const zc::StringPtr postfix[] = {"bool"_zc};
  expectBodyFailure("fn f(flag: bool) { flag++; }\n"_zc, Error::PostfixUpdateRequiresNumeric(),
                    Producer::Operator, "flag++"_zc, zc::arrayPtr(postfix));
}

ZC_TEST("BodyAggregateDiagnostics.RetainMissingUnknownAndDuplicateFields") {
  const zc::StringPtr unknown[] = {"`z`"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: 1, z: 3 }; return p.x; }\n"_zc,
      Error::UnknownStructField(), Producer::Aggregate, "P { x: 1, z: 3 }"_zc,
      zc::arrayPtr(unknown));
  const zc::StringPtr duplicate[] = {"`x`"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: 1, x: 3 }; return p.x; }\n"_zc,
      Error::DuplicateStructField(), Producer::Aggregate, "P { x: 1, x: 3 }"_zc,
      zc::arrayPtr(duplicate));
  const zc::StringPtr missing[] = {"app::P::y"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: 1 }; return p.x; }\n"_zc,
      Error::MissingStructField(), Producer::Aggregate, "P { x: 1 }"_zc, zc::arrayPtr(missing));
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: true, y: 3 }; return p.x; }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "P { x: true, y: 3 }"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyWriteDiagnostics.PreserveTargetIdentityAndTypePrecedence") {
  const zc::StringPtr local[] = {"`value`"_zc};
  expectBodyFailure("fn f() -> i32 { let value: i32 = 1; value = 2; return value; }\n"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "value = 2"_zc,
                    zc::arrayPtr(local));
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure("fn f() -> i32 { let value: i32 = 1; value = true; return value; }\n"_zc,
                    Error::TypeCheckerTypeMismatch(), Producer::Inference, "value = true"_zc,
                    zc::arrayPtr(mismatch));
  expectBodyFailure(
      "struct Cell { value: i32 }\n"
      "fn f() -> i32 { mut cell = Cell { value: 0 }; cell.value = 42; return cell.value; }\n"_zc,
      Error::CannotMutateImmutableVariable(), Producer::Mutation, "cell.value = 42"_zc,
      zc::arrayPtr(local));
  expectBodyFailure(
      "struct Cell { value: i32, fn bump(this) -> i32 { this.value = 42; return this.value; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 1 }; return cell.bump(); }\n"_zc,
      Error::CannotMutateSharedReceiver(), Producer::Mutation, "this.value = 42"_zc);
}

ZC_TEST("BodyWriteDiagnostics.PublishBothConditionalPathFailuresWithDistinctLedgers") {
  const auto source =
      "fn f(c: bool) -> i32 {\n"
      "  let v: i32;\n"
      "  if (c) { v = 41; v = 42; } else {}\n"
      "  return v;\n"
      "}\n"_zc;
  PrimitiveBinaryFixture fixture(source);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 2);
  ZC_REQUIRE(rejection.recoveryLedgers.size() == 2);
  const auto& write = rejection.failures[0];
  ZC_EXPECT(write.diagnostic == Error::CannotMutateImmutableVariable());
  ZC_EXPECT(sourceTextAt(source, write.primarySpan) == "v = 42"_zc);
  ZC_REQUIRE(write.arguments.size() == 1);
  ZC_EXPECT(fixture.render(write.arguments[0]) == "`v`"_zc);

  const auto& read = rejection.failures[1];
  ZC_EXPECT(read.diagnostic == Error::UninitializedPlaceUse());
  ZC_EXPECT(sourceTextAt(source, read.primarySpan) == "return v;"_zc);
  ZC_REQUIRE(read.notes.size() == 1);
  ZC_EXPECT(read.notes[0].diagnostic == checked::CheckerNoteId::PlaceBecameUnavailableHere());
  ZC_EXPECT(sourceTextAt(source, read.notes[0].span) == "v"_zc);
  ZC_EXPECT(read.notes[0].span.byteStart() < write.primarySpan.byteStart());
  ZC_EXPECT(write.primarySpan.byteEnd() < read.primarySpan.byteStart());
  ZC_EXPECT(read.emitterOrdinal.itemOrdinal == write.emitterOrdinal.itemOrdinal + 1);
  ZC_REQUIRE(write.recovery != zc::none);
  ZC_REQUIRE(read.recovery != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(write.recovery) != ZC_REQUIRE_NONNULL(read.recovery));
}

ZC_TEST("BodyAggregates.PublishOrderedTupleElementsAndClosedType") {
  const auto source = "fn make() -> (i32, bool) { return (7, true); }\n"_zc;
  PrimitiveBinaryFixture fixture(source);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.aggregates().entries().size() == 1);
  const auto& tuple = facts.aggregates().entries()[0].value;
  ZC_EXPECT(tuple.kind.variant().is<checked::TupleAggregate>());
  ZC_EXPECT(sourceTextAt(source, tuple.sourceSpan) == "7, true"_zc);
  const auto lookup = fixture.semanticTypes().get(tuple.resultType);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::TupleTypeData>());
  const auto& types = data.get<type::semantic::TupleTypeData>().elements;
  const identity::SemanticTypeId expected[] = {
      fixture.primitive(type::semantic::PrimitiveKind::I32),
      fixture.primitive(type::semantic::PrimitiveKind::Bool),
  };
  ZC_REQUIRE(tuple.elements.size() == 2);
  ZC_REQUIRE(types.size() == 2);
  for (size_t i = 0; i < tuple.elements.size(); ++i) {
    const auto& element = tuple.elements[i];
    ZC_EXPECT(element.index == i);
    ZC_EXPECT(element.field == zc::none);
    ZC_EXPECT(element.adjustment == zc::none);
    ZC_EXPECT(element.sourceType == expected[i]);
    ZC_EXPECT(element.destinationType == types[i]);
    const auto& literal = ZC_REQUIRE_NONNULL(facts.literals().entryFor(element.sourceNode));
    ZC_EXPECT(literal.value.type == expected[i]);
  }
}

ZC_TEST("BodyCallDiagnostics.CheckEnumPayloadArityAndTypeIndependently") {
  const zc::StringPtr arity[] = {"1"_zc, "2"_zc};
  expectBodyFailure(
      "enum Result { Ok(i32), Err }\n"
      "fn f() -> Result { let r: Result = Result::Ok(1, 2); return r; }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "Result::Ok(1, 2)"_zc,
      zc::arrayPtr(arity));
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "enum Result { Ok(i32), Err }\n"
      "fn f() -> Result { let r: Result = Result::Ok(true); return r; }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "Result::Ok(true)"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyCallDiagnostics.RetainRaisingResidualAndEnclosingContract") {
  const zc::StringPtr noRaises[] = {"str"_zc, "str"_zc};
  expectBodyFailure(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn f() -> i32 { return fetch()?!; }\n"_zc,
      Error::ErrorPropagateOutsideRaises(), Producer::ErrorOperator, "fetch()?!"_zc,
      zc::arrayPtr(noRaises));
  const zc::StringPtr mismatch[] = {"str"_zc, "bool"_zc};
  expectBodyFailure(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn f() -> i32 raises bool { return fetch()?!; }\n"_zc,
      Error::ErrorPropagateOutsideRaises(), Producer::ErrorOperator, "fetch()?!"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyCallDiagnostics.ResolveDirectLiteralAndMethodParameterTypes") {
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "fn echo(value: i32) -> i32 { return value; }\n"
      "fn entry() -> i32 { return echo(true); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "echo(true)"_zc,
      zc::arrayPtr(mismatch));
  expectBodyFailure(
      "struct Counter { value: i32, fn echo(this, n: i32) -> i32 { return n; } }\n"
      "fn entry() -> i32 { let c = Counter { value: 0 }; return c.echo(true); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "c.echo(true)"_zc,
      zc::arrayPtr(mismatch));
  const zc::StringPtr fieldMismatch[] = {"bool"_zc, "i32"_zc};
  expectBodyFailure(
      "struct Counter { value: i32, fn echo(this, flag: bool) -> bool { return flag; } }\n"
      "fn entry() -> bool { let c = Counter { value: 0 }; return c.echo(c.value); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "c.echo(c.value)"_zc,
      zc::arrayPtr(fieldMismatch));
}

ZC_TEST("BodyCallArguments.RetainEnumDiscriminantPassedToDirectCallee") {
  const auto source =
      "enum Color { Red, Green = 7 }\n"
      "fn pass(color: Color) -> Color { return color; }\n"
      "fn f() -> Color { return pass(Color::Green); }\n"_zc;
  PrimitiveBinaryFixture fixture(source);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::DirectCallable>());
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = call.arguments[0];
  ZC_EXPECT(argument.sourceType == call.resultType);
  ZC_EXPECT(argument.parameterType == call.resultType);
  ZC_EXPECT(argument.adjustment == zc::none);
  const auto& literal = ZC_REQUIRE_NONNULL(facts.literals().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(literal.type == call.resultType);
  ZC_EXPECT(sourceTextAt(source, literal.sourceSpan) == "Color::Green"_zc);
  const auto magnitude = literal.literal.integerValue();
  const auto& integer = ZC_REQUIRE_NONNULL(magnitude);
  ZC_EXPECT(integer.sign == signature::IntegerSign::NonNegative);
  const uint8_t expectedMagnitude[] = {7};
  ZC_EXPECT(integer.magnitude.asPtr() == zc::arrayPtr(expectedMagnitude));
}

ZC_TEST("BodyCallArguments.PassReceiverFieldAsScalarToDirectCallee") {
  PrimitiveBinaryFixture fixture(
      "fn echo(value: i32) -> i32 { return value; }\n"
      "struct Counter { value: i32, fn get(this) -> i32 { return echo(this.value); } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::DirectCallable>());
  ZC_EXPECT(call.receiver == zc::none);
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = call.arguments[0];
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(argument.sourceType == i32);
  ZC_EXPECT(argument.parameterType == i32);
  const auto& place = ZC_REQUIRE_NONNULL(facts.places().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(place.root.variant().is<checked::CallableParameterPlaceRoot>());
  ZC_REQUIRE(place.projections.size() == 1);
  ZC_EXPECT(place.projections[0].variant().is<checked::FieldProjection>());
}

ZC_TEST("BodyWriteDiagnostics.RejectsWriteThroughPointerToConst") {
  const zc::StringPtr pointer[] = {"`ptr`"_zc};
  expectBodyFailure("fn f(ptr: *const i32) -> i32 { unsafe { *ptr = 41; }; return 0; }\n"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "*ptr = 41"_zc,
                    zc::arrayPtr(pointer));
}

ZC_TEST("BodyAggregates.PreserveConcreteSourcesOfStructAndEnumErasure") {
  PrimitiveBinaryFixture fixture(R"zom(
interface Signal { fn read(this) -> i32; }
struct Gauge { value: i32 }
enum Mode { Idle, On = 7 }
impl Signal for Gauge { fn read(this) -> i32 { return 1; } }
impl Signal for Mode { fn read(this) -> i32 { return 2; } }
fn from_struct() -> i32 {
  let signal: dyn Signal = Gauge { value: 1 };
  return signal.read();
}
fn from_enum() -> i32 {
  let signal: dyn Signal = Mode::On;
  return signal.read();
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.coercions().size() == 2);
  ZC_REQUIRE(facts.aggregates().entries().size() == 1);
  const auto& literal = facts.aggregates().entries()[0].value;
  const auto& structAdjustment = ZC_REQUIRE_NONNULL(facts.coercions().entryFor(literal.node));
  ZC_EXPECT(structAdjustment.value.source == literal.resultType);

  zc::Maybe<identity::ImplId> structImpl;
  zc::Maybe<identity::ImplId> enumImpl;
  for (const auto& entry : facts.coercions().entries()) {
    const auto& adjustment = entry.value;
    ZC_EXPECT(adjustment.site == checked::CoercionSite::AnnotatedInitializer);
    ZC_EXPECT(adjustment.destination == structAdjustment.value.destination);
    ZC_EXPECT(adjustment.source != adjustment.destination);
    ZC_REQUIRE(adjustment.steps.size() == 1);
    const auto& step = adjustment.steps[0].variant();
    ZC_REQUIRE(step.is<checked::DynEraseStep>());
    const auto& erase = step.get<checked::DynEraseStep>();
    ZC_EXPECT(facts.witnessStore().contains(erase.witnesses));
    if (entry.key == literal.node) {
      structImpl = erase.impl;
      continue;
    }
    enumImpl = erase.impl;
    const auto& discriminant = ZC_REQUIRE_NONNULL(facts.literals().entryFor(entry.key)).value;
    ZC_EXPECT(adjustment.source == discriminant.type);
    const auto integer = discriminant.literal.integerValue();
    const uint8_t expected[] = {7};
    ZC_EXPECT(ZC_REQUIRE_NONNULL(integer).magnitude.asPtr() == zc::arrayPtr(expected));
  }
  ZC_EXPECT(ZC_REQUIRE_NONNULL(structImpl) != ZC_REQUIRE_NONNULL(enumImpl));
}

ZC_TEST("BodyCallDiagnostics.CheckBinaryMethodArgumentAgainstParameterType") {
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, fn get(this, n: i32) -> i32 { return n; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 1 }; return cell.get(cell.value > 0); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "cell.get(cell.value > 0)"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyCallDiagnostics.NameResolvedMethodsWhenCallCarriersCannotLower") {
  const zc::StringPtr method[] = {"base"_zc};
  expectBodyFailure(
      "struct Cell {\n"
      "  value: i32,\n"
      "  fn base(this, n: i32) -> i32 { return n; }\n"
      "  fn get(this) -> i32 { return this.base(7); }\n"
      "}\n"_zc,
      Error::MethodCallSemanticsUnavailable(), Producer::Call, "this.base(7)"_zc,
      zc::arrayPtr(method));
  const zc::StringPtr localMethod[] = {"get"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, fn get(this, n: i32) -> i32 { return n; } }\n"
      "fn f(n: i32) -> i32 { let cell = Cell { value: 1 }; return cell.get(n); }\n"_zc,
      Error::MethodCallSemanticsUnavailable(), Producer::Call, "cell.get(n)"_zc,
      zc::arrayPtr(localMethod));
}

ZC_TEST("BodyCallDiagnostics.PreserveResolvedGenericCarrierRejection") {
  expectBodyFailure(
      "fn id<T>(value: T) -> T { return value; }\n"
      "fn f() -> u8 { return id<u8>(42); }\n"_zc,
      Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "id<u8>(42)"_zc);
}

}  // namespace zomlang::compiler::checker::body
