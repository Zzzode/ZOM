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
#include "compiler/checker/facts/checked-facts-repository.h"
#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/hir/checked-module.h"
#include "compiler/hir/hir-candidate-impl.h"
#include "compiler/hir/hir-module.h"
#include "compiler/interface/borrow-evidence.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/interface-source.h"
#include "compiler/interface/module-interface.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/built-mir.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/type/core-distribution.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "zc/core/filesystem.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::hir::test {

struct HirCandidateTestAccess final {
  static void exchangeLiteralIds(HirModuleCandidate& candidate) {
    auto& table = candidate.impl->nodes.table;
    const auto first = table.expressionsRecords[0].node;
    const auto second = table.expressionsRecords[1].node;
    table.expressionsRecords[0].node = second;
    table.expressionsRecords[1].node = first;
    auto& firstEntry = table.index[first.ordinal() - 1];
    auto& secondEntry = table.index[second.ordinal() - 1];
    const auto savedEntry = firstEntry;
    firstEntry = secondEntry;
    secondEntry = savedEntry;
    for (auto& statement : table.returnsRecords) {
      if (statement.value == first)
        statement.value = second;
      else if (statement.value == second)
        statement.value = first;
    }
  }

  static void duplicateId(HirModuleCandidate& candidate) {
    auto& table = candidate.impl->nodes.table;
    table.expressionsRecords[0].node = table.returnsRecords[0].node;
  }

  static void giveLiteralWrongPayloadIndex(HirModuleCandidate& candidate) {
    auto& table = candidate.impl->nodes.table;
    table.index[table.expressionsRecords[0].node.ordinal() - 1].payloadIndex = UINT32_MAX;
  }

  static void giveBlockWrongOwner(HirModuleCandidate& candidate) {
    auto& functions = candidate.impl->nodes.table.functionsRecords;
    functions[1].body = functions[0].body;
  }

  static void makeBlockCyclic(HirModuleCandidate& candidate) {
    auto& block = candidate.impl->nodes.table.blocksRecords[0];
    block.statements.add(block.node);
  }

  static void giveReturnMissingOperand(HirModuleCandidate& candidate) {
    auto& table = candidate.impl->nodes.table;
    table.returnsRecords[0].value =
        ZC_ASSERT_NONNULL(HirNodeId::fromOrdinal(static_cast<uint32_t>(table.size() + 1)));
  }
};

}  // namespace zomlang::compiler::hir::test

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
class GenericNominalFixture final {
public:
  /// \brief Builds the checker fact chain for one module.
  ///
  /// Without `extraCore` the sole user package module is targeted, matching
  /// the single-module fixture the existing suites use. With one extra core
  /// source the fixture installs it alongside the standard core distribution
  /// and retargets the body checker at that Toolchain/Core module, which is
  /// the only component allowed to declare and call task intrinsics.
  explicit GenericNominalFixture(zc::StringPtr sourceText,
                                 zc::Maybe<driver::CoreSourceInput> extraCore = zc::none)
      : session(contextFactory, languageOptions, compilerOptions) {
    zc::Maybe<zc::String> targetCoreSegment;
    if (extraCore != zc::none) {
      auto moduleSegments = ZC_ASSERT_NONNULL(extraCore).modulePath.split('.');
      ZC_REQUIRE(moduleSegments.size() != 0);
      targetCoreSegment = zc::mv(moduleSegments[moduleSegments.size() - 1]);
    }
    auto registry = targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        compilationRequest(registry), verifiedTargetSelection(registry),
        verifiedTargetSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), sourceText),
        resolvedSnapshots(sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    if (extraCore == zc::none) {
      driver::core_library_test::installCoreSources(session);
    } else {
      auto coreInputs = driver::core_library_test::coreSourceInputs();
      coreInputs.add(zc::mv(ZC_ASSERT_NONNULL(extraCore)));
      ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));
    }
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
    if (targetCoreSegment == zc::none) {
      userModule = driver::core_library_test::soleUserBoundModule(identities).module();
    } else {
      // Select the extra Toolchain/Core module by the last segment of its
      // canonical ModuleKey, additionally confirming the owning crate is the
      // compiler-provided core component rather than a user package.
      zc::Maybe<identity::ModuleId> coreTarget;
      for (const auto& candidate : identities.modules()) {
        auto moduleEntry = identities.module(candidate.module());
        if (moduleEntry == zc::none) continue;
        const auto& moduleKey = ZC_ASSERT_NONNULL(moduleEntry).key();
        const auto modulePath = moduleKey.path();
        if (modulePath.size() == 0 || modulePath[modulePath.size() - 1].text() !=
                                          zc::StringPtr(ZC_ASSERT_NONNULL(targetCoreSegment))) {
          continue;
        }
        auto crateEntry = identities.crate(candidate.crate());
        if (crateEntry == zc::none) continue;
        const auto& crateKey = ZC_ASSERT_NONNULL(crateEntry).key();
        if (crateKey.unit().kind() != identity::CompilationUnitKind::Toolchain ||
            crateKey.unit().toolchain().component() != identity::ToolchainComponent::Core) {
          continue;
        }
        ZC_REQUIRE(coreTarget == zc::none);
        coreTarget = candidate.module();
      }
      ZC_REQUIRE(coreTarget != zc::none);
      userModule = ZC_ASSERT_NONNULL(coreTarget);
    }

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

    const auto& standardMarkers = ZC_REQUIRE_NONNULL(markerAuthority);
    auto configuration = signature::MarkerPolicyConfiguration::explicitOnly();
    zc::Vector<identity::ModuleId> authorizedPreludeModules;
    auto builtin = checker::core::buildMarkerPolicyConfiguration(
        ZC_REQUIRE_NONNULL(source::core::initialCoreMarkerPolicyTemplate()), standardMarkers);
    ZC_REQUIRE(builtin != zc::none);
    configuration = zc::mv(ZC_ASSERT_NONNULL(builtin));
    for (const auto role :
         {source::core::CoreSemanticRole::Copy, source::core::CoreSemanticRole::Linear,
          source::core::CoreSemanticRole::Send, source::core::CoreSemanticRole::Sync}) {
      const auto definition = identities.definition(standardMarkers.definition(role));
      const auto owner = identities.module(ZC_REQUIRE_NONNULL(definition).record().module());
      const auto module = ZC_REQUIRE_NONNULL(owner).handle();
      bool known = false;
      for (const auto authorized : authorizedPreludeModules) { known |= authorized == module; }
      if (!known) authorizedPreludeModules.add(module);
    }
    auto policyResult = signature::MarkerPolicyRegistryBuilder::build(
        userModule, configuration, markerShapeInventory(), authorizedPreludeModules.asPtr(),
        identities);
    ZC_REQUIRE(policyResult.is<signature::VerifiedMarkerPolicyRegistry>());
    markerPolicies = zc::mv(policyResult).get<signature::VerifiedMarkerPolicyRegistry>();

    const auto copyMarker = standardMarkers.definition(source::core::CoreSemanticRole::Copy);
    const auto linearMarker = standardMarkers.definition(source::core::CoreSemanticRole::Linear);
    zc::Vector<signature::VerifiedSignatureFacts> moduleSignatures;
    zc::Vector<cross_module::ImportedSignatureView> moduleImportedViews;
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

      zc::Vector<interface::VerifiedInterfaceSource> interfaceSources(moduleInterfaces.size());
      for (const auto& interface : moduleInterfaces) {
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
      moduleInterfaces.add(zc::mv(interfaceResult).get<interface::VerifiedModuleInterface>());
      if (candidate.module() == userModule) {
        ZC_REQUIRE(userModuleIndex == zc::none);
        userModuleIndex = moduleInterfaces.size() - 1;
      }
    }
    ZC_REQUIRE(moduleInterfaces.size() == identities.modules().size());
    ZC_REQUIRE(userModuleIndex != zc::none);
    targetModuleIndex = ZC_ASSERT_NONNULL(userModuleIndex);
    auto coherenceResult = interface::CoherenceBuilder::build(interface::CoherenceBuildInput{
        session.getSemanticContextBrand(), contextFingerprint(), markerPolicyRegistry(),
        moduleInterfaces.asPtr(), identities});
    ZC_REQUIRE(coherenceResult.is<coherence::CoherenceFrozen>());
    coherenceFacts = zc::mv(coherenceResult).get<coherence::CoherenceFrozen>();
    ZC_IF_SOME(index, userModuleIndex) {
      signatureFacts = zc::mv(moduleSignatures[index]);
      importedSignatures = zc::mv(moduleImportedViews[index]);
    }

    auto inventoryResult = BodyFactRequirementInventoryBuilder::build(
        {boundModule(), identities, semanticTypes(), &verifiedSignatureFacts()});
    ZC_REQUIRE(inventoryResult.is<VerifiedBodyFactRequirementInventory>());
    bodyRequirements = zc::mv(inventoryResult).get<VerifiedBodyFactRequirementInventory>();
  }

  BodyCheckingResult runBodyChecker() {
    BodyChecker checker;
    return checker.check(bodyInput(), factStoreBrands());
  }

  /// \brief Runs the body checker and verifies a source rejection through the
  /// same SourceRejectionVerifier the production session runs, registering the
  /// rejection's own failures as the primary-failure set. A wrong producer,
  /// emitter ordinal, note span, or recovery ledger fails here instead of
  /// reaching a compiler invariant in production.
  checked::CheckedFactsSourceRejected runVerifiedSourceRejection() {
    auto result = runBodyChecker();
    ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
    auto rejection = zc::mv(result).get<checked::CheckedFactsSourceRejected>();
    auto input = verificationInput();
    input.registeredPrimaryFailures = rejection.failures.asPtr();
    auto verified = checked::CheckedFactsSourceRejectionVerifier::verify(zc::mv(rejection), input);
    ZC_REQUIRE(verified.is<checked::CheckedFactsSourceRejected>());
    return zc::mv(verified).get<checked::CheckedFactsSourceRejected>();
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

  /// \brief Drives the production HIR construction chain for the targeted
  /// module's verified body facts.
  ///
  /// The production session lowers only user-package modules, so a
  /// Toolchain/Core module that calls a body-less intrinsic never reaches
  /// HirBuilder through a session. This direct drive is the only path that
  /// exercises the RFC 0066 R7 intrinsic-callee guard with real verified
  /// checked facts; the checked module is required to verify, and the returned
  /// candidate carries the HIR builder's capability decision.
  ir::IrOperationResult<hir::HirModuleCandidate> buildHirCandidate(
      const dispatch::VerifiedDispatchFacts& dispatchFacts) {
    auto admission = ownership::SurfaceAdmissionBuilder::admit(boundModule().retain());
    ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
    auto admitted = zc::mv(admission).get<ownership::AdmittedBoundModule>();
    auto repositoryBrand = factStoreBrands().issue();
    ZC_REQUIRE(repositoryBrand != zc::none);
    borrowRepositoryStore = interface::borrow_evidence::BorrowEvidenceRepository::create(
        session.getSemanticContextBrand(), ZC_ASSERT_NONNULL(repositoryBrand),
        static_cast<uint32_t>(ZC_ASSERT_NONNULL(identityAuthority).modules().size()));
    ZC_REQUIRE(borrowRepositoryStore != zc::none);
    zc::Vector<interface::VerifiedInterfaceSource> availableInterfaces(moduleInterfaces.size());
    for (const auto& interface : moduleInterfaces) {
      availableInterfaces.add(interface::VerifiedInterfaceSource{interface});
    }
    auto checkedModule = hir::CheckedModuleBuilder::build(hir::CheckedModuleBuildInput{
        admitted, verifiedSignatureFacts(), moduleInterfaces[ZC_ASSERT_NONNULL(targetModuleIndex)],
        importedSignatureView(), availableInterfaces.asPtr(), *lease, *repository, dispatchFacts,
        ZC_ASSERT_NONNULL(borrowRepositoryStore), ZC_ASSERT_NONNULL(identityAuthority),
        semanticTypes()});
    ZC_REQUIRE(checkedModule.isVerified());
    return hir::HirBuilder::build(zc::mv(checkedModule).takeVerified(), semanticTypes());
  }

  /// \brief Drives the full production HIR chain through verification and
  /// returns the verified module. RFC 0066 G4 task nodes survive construction
  /// and the independent HIR verifier, so tests assert against the immutable
  /// task pools rather than a construction-time capability rejection.
  ir::IrOperationResult<hir::VerifiedHirModule> buildVerifiedHir(
      const dispatch::VerifiedDispatchFacts& dispatchFacts) {
    auto candidate = buildHirCandidate(dispatchFacts);
    ZC_REQUIRE(candidate.isVerified());
    return hir::HirVerifier::verify(zc::mv(candidate).takeVerified());
  }

  /// \brief Drives the production Built MIR builder against a verified HIR
  /// module. Task-bearing modules lower to TaskSpawn/TaskJoin terminators;
  /// unsupported task shapes still drain as capability rejections.
  ir::IrOperationResult<mir::BuiltMirCandidate> buildMirCandidate(
      const hir::VerifiedHirModule& hirModule) {
    auto body = bodyInput();
    mir::BuiltMirInput input{hirModule, body, {}};
    return mir::BuiltMirBuilder::build(input);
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
  // Every module interface built for the identity context, in module order.
  // Retained so a direct HIR drive can present the same interface sources the
  // production session hands to CheckedModuleBuilder.
  zc::Vector<interface::VerifiedModuleInterface> moduleInterfaces;
  zc::Maybe<size_t> targetModuleIndex;
  zc::Own<checked::CheckedFactsRepository> repository;
  zc::Own<checked::CheckedEvidenceLease> lease;
  // Kept alive for the whole HIR candidate + verification drive: the
  // VerifiedCheckedModule only holds a non-owning capability into this
  // repository, so it must outlive both HirBuilder and HirVerifier.
  zc::Maybe<interface::borrow_evidence::BorrowEvidenceRepository> borrowRepositoryStore;
  zc::Vector<identity::DefId> verificationImportedDefinitions;
  zc::Vector<identity::ImplId> coherentImpls;
  zc::Own<identity::SemanticCompilerOptionsKey> verificationSemanticOptions;
};

}  // namespace

namespace {

const checked::CheckedAggregateFact& soleAggregate(const checked::VerifiedCheckedFacts& facts) {
  ZC_REQUIRE(facts.aggregates().entries().size() == 1);
  return facts.aggregates().entries()[0].value;
}

const type::semantic::NominalTypeData& nominalData(type::SemanticTypeStore& semanticTypes,
                                                   identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::NominalTypeData>());
  return data.get<type::semantic::NominalTypeData>();
}

}  // namespace

// Generic nominal instantiation in a body: the aggregate fact carries the
// one-argument nominal result type and the field's substituted i64 type.
ZC_TEST("GenericNominalInstantiation.EmitsAggregateFactWithSubstitutedFieldType") {
  GenericNominalFixture fixture(
      "class Task<T> { handle: i64, }\n"
      "fn entry() -> i64 {\n"
      "  let x: Task<i64> = Task<i64> { handle: 7 };\n"
      "  return x.handle;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i64 = fixture.primitive(type::semantic::PrimitiveKind::I64);
  const auto& aggregate = soleAggregate(facts);
  ZC_REQUIRE(aggregate.kind.variant().is<checked::NominalAggregate>());
  const auto& nominal = nominalData(fixture.semanticTypes(), aggregate.resultType);
  ZC_EXPECT(nominal.arguments.size() == 1);
  ZC_EXPECT(nominal.arguments[0] == i64);
  ZC_REQUIRE(aggregate.elements.size() == 1);
  ZC_EXPECT(aggregate.elements[0].destinationType == i64);
}

// The integer literal inside an aggregate field adopts the field's expected
// type, so an i64 field yields an i64 literal fact with no widening coercion.
// This pins the checker-side i64 barrier independently of genericity.
ZC_TEST("GenericNominalInstantiation.NonGenericI64FieldEmitsI64LiteralFact") {
  GenericNominalFixture fixture(
      "struct Box64 { handle: i64, }\n"
      "fn entry() -> i64 {\n"
      "  let x: Box64 = Box64 { handle: 7 };\n"
      "  return x.handle;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i64 = fixture.primitive(type::semantic::PrimitiveKind::I64);
  const auto& aggregate = soleAggregate(facts);
  ZC_REQUIRE(aggregate.elements.size() == 1);
  ZC_EXPECT(aggregate.elements[0].destinationType == i64);
  ZC_EXPECT(aggregate.elements[0].adjustment == zc::none);
  bool i64LiteralBacked = false;
  for (const auto& literal : facts.literals().entries()) {
    if (literal.value.node == aggregate.elements[0].sourceNode && literal.value.type == i64) {
      i64LiteralBacked = true;
    }
  }
  ZC_EXPECT(i64LiteralBacked);
}

// Multi-parameter generics prove the positional parameter-to-argument zip and
// per-field substitution rather than a single-parameter special case.
ZC_TEST("GenericNominalInstantiation.TwoParameterGenericPreservesPositionalArguments") {
  GenericNominalFixture fixture(
      "struct Pair<A, B> { first: A, second: B, }\n"
      "fn entry() -> i32 {\n"
      "  let p: Pair<i64, i32> = Pair<i64, i32> { first: 7, second: 9 };\n"
      "  return p.second;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i64 = fixture.primitive(type::semantic::PrimitiveKind::I64);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto& aggregate = soleAggregate(facts);
  const auto& nominal = nominalData(fixture.semanticTypes(), aggregate.resultType);
  ZC_REQUIRE(nominal.arguments.size() == 2);
  ZC_EXPECT(nominal.arguments[0] == i64);
  ZC_EXPECT(nominal.arguments[1] == i32);
  ZC_REQUIRE(aggregate.elements.size() == 2);
  ZC_EXPECT(aggregate.elements[0].destinationType == i64);
  ZC_EXPECT(aggregate.elements[1].destinationType == i32);
}

namespace {

// Finds the single concrete-method call fact in a verified fact set, or fails.
const checked::TypedCallFact& soleConcreteMethodCall(const checked::VerifiedCheckedFacts& facts) {
  zc::Maybe<const checked::TypedCallFact&> found;
  for (const auto& entry : facts.calls().entries()) {
    if (!entry.value.invocation.selected.variant().is<checked::ConcreteMethodCallable>()) {
      continue;
    }
    ZC_REQUIRE(found == zc::none);
    found = entry.value;
  }
  ZC_IF_SOME(value, found) { return value; }
  ZC_FAIL_REQUIRE("expected exactly one concrete method call fact");
}

}  // namespace

// RFC 0066 G2: a Move-self call on a ground generic nominal is admitted at the
// body-checker layer. The call fact carries a Move receiver whose single
// adjustment step is MoveValue (0x07), the first producer of that step, and
// the result type is the ground i64 argument substituted for the owner's T.
// This initializer-position call on an uninitialized local has no HIR Move
// carrier yet, so it still drains at HIR while the return-position carrier
// stays limited to an aggregate-initialized owner local.
ZC_TEST("GenericNominalInstantiation.MoveSelfCallEmitsMoveReceiverAndMoveValueStep") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry() {\n"
      "  let task: Task<i64>;\n"
      "  let result: i64 = task.join();\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto& call = soleConcreteMethodCall(facts);
  const auto& invocation = call.invocation;
  ZC_REQUIRE(invocation.receiverMode != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(invocation.receiverMode) == checked::ReceiverMode::Move);
  ZC_REQUIRE(invocation.receiverAdjustment != zc::none);
  const auto& adjustment = ZC_ASSERT_NONNULL(invocation.receiverAdjustment);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0] == checked::ReceiverAdjustmentStep::MoveValue);
  // The receiver parameter is consumed by value: its destination is the ground
  // nominal, not a reference wrapping it.
  const auto i64 = fixture.primitive(type::semantic::PrimitiveKind::I64);
  const auto& destination =
      fixture.semanticTypes().get(adjustment.destination).get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(destination.is<type::semantic::NominalTypeData>());
  const auto& nominal = destination.get<type::semantic::NominalTypeData>();
  ZC_REQUIRE(nominal.arguments.size() == 1);
  ZC_EXPECT(nominal.arguments[0] == i64);
  // The substituted success type is the ground i64 argument.
  ZC_EXPECT(invocation.successType == i64);
  ZC_EXPECT(invocation.resultType == i64);
}

// RFC 0066 G2 negative path: a Shared receiver on a generic nominal never
// enters the Move admission. The body checker does not publish a checked fact
// candidate for the call; it source-rejects so the call keeps its existing
// capability drain (ZOM4125/ZOM2105) rather than being mistaken for the
// admitted Move-self shape. This pins the retained drain independently of the
// HIR-level rejection.
ZC_TEST("GenericNominalInstantiation.SharedReceiverGenericCallIsSourceRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn peek(this) -> i64;\n"
      "}\n"
      "fn entry() {\n"
      "  let task: Task<i64>;\n"
      "  let result: i64 = task.peek();\n"
      "}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_EXPECT(result.is<checked::CheckedFactsSourceRejected>());
  ZC_EXPECT(!result.is<checked::CheckedFactsCandidate>());
}

namespace {

// Asserts that a verified join-once rejection carries its single ZOM4095
// failure and returns it for note-level assertions.
const checked::CheckerFailureRef& soleJoinOnceFailure(
    const checked::CheckedFactsSourceRejected& rejection) {
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_REQUIRE(rejection.failures[0].diagnostic ==
             checked::CheckerErrorId::ConcurrencySemanticsUnavailable());
  ZC_REQUIRE(rejection.failures[0].notes.size() == 1);
  return rejection.failures[0];
}

// Runs the join-once body checker and its production rejection verifier.
checked::CheckedFactsSourceRejected runJoinOnceRejection(GenericNominalFixture& fixture) {
  auto rejection = fixture.runVerifiedSourceRejection();
  ZC_REQUIRE(rejection.failures[0].diagnostic ==
             checked::CheckerErrorId::ConcurrencySemanticsUnavailable());
  return rejection;
}

}  // namespace

// RFC 0066 G2b positive path: exactly one straight-line join that dominates
// the single return is provable, so the obligation pre-pass does not reject
// and the body checker publishes a checked-fact candidate.
ZC_TEST("JoinOnceObligation.SingleStraightLineJoinIsAdmitted") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry() -> i64 {\n"
      "  let task: Task<i64>;\n"
      "  let answer: i64 = task.join();\n"
      "  return answer;\n"
      "}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_EXPECT(result.is<checked::CheckedFactsCandidate>());
  ZC_EXPECT(!result.is<checked::CheckedFactsSourceRejected>());
}

// Negative: a second join on the same handle consumes it twice.
ZC_TEST("JoinOnceObligation.RepeatedJoinIsRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry() -> i64 {\n"
      "  let task: Task<i64>;\n"
      "  let first: i64 = task.join();\n"
      "  let second: i64 = task.join();\n"
      "  return first;\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskJoinRepeatedNote());
}

// Negative: a join on only one conditional branch is not guaranteed.
ZC_TEST("JoinOnceObligation.ConditionalJoinIsRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry(flag: bool) -> i64 {\n"
      "  let task: Task<i64>;\n"
      "  if (flag) {\n"
      "    let answer: i64 = task.join();\n"
      "    return answer;\n"
      "  }\n"
      "  return 0;\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskJoinConditionalNote());
}

// Negative: a handle entering through a callable parameter cannot have its
// join count tracked inside the function.
ZC_TEST("JoinOnceObligation.ParameterHandleIsRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry(task: Task<i64>) -> i64 {\n"
      "  let answer: i64 = task.join();\n"
      "  return answer;\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskJoinParameterNote());
}

// Negative: returning the handle before its join escapes the block walk.
ZC_TEST("JoinOnceObligation.ReturnedHandleIsRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry() -> Task<i64> {\n"
      "  let task: Task<i64>;\n"
      "  return task;\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskJoinReturnedNote());
}

// Negative: storing the handle into an aggregate field escapes the walk.
ZC_TEST("JoinOnceObligation.FieldStoredHandleIsRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "struct Holder { handle: Task<i64> }\n"
      "fn entry() {\n"
      "  let task: Task<i64>;\n"
      "  let wrapped: Holder = Holder { handle: task };\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskJoinStoredInFieldNote());
}

// Negative: a join after an early return does not dominate every exit.
ZC_TEST("JoinOnceObligation.NonDominatedJoinIsRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry(flag: bool) -> i64 {\n"
      "  let task: Task<i64>;\n"
      "  if (flag) {\n"
      "    return 0;\n"
      "  }\n"
      "  let answer: i64 = task.join();\n"
      "  return answer;\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskJoinNotDominatedNote());
}

// RFC 0060: a handle that reaches scope end with no join at all silently leaks
// the task mapping (the runtime only reclaims it in join). The join-once
// pre-pass rejects it as ZOM4095 with the unjoined note before body facts are
// produced, rather than letting it fall through to the HIR capability drain.
ZC_TEST("JoinOnceObligation.UnjoinedHandleIsRejected") {
  GenericNominalFixture fixture(
      "class RecoveryOwner {}\n"
      "struct Task<T> {\n"
      "  public fn join(#[zom::param::move] this) -> i64;\n"
      "}\n"
      "fn entry() -> i64 {\n"
      "  let task: Task<i64>;\n"
      "  return 0;\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskJoinUnjoinedNote());
}

// RFC 0060: a discarded keyword spawn has no handle binding, so its task can
// never be joined. The join-once pre-pass rejects the expression-statement
// spawn structurally, before the spawn whitelist or fact production runs.
ZC_TEST("JoinOnceObligation.AnonymousSpawnIsRejected") {
  GenericNominalFixture fixture(
      "fn compute(x: i64) -> i64 {\n"
      "  return x;\n"
      "}\n"
      "fn entry() -> i64 {\n"
      "  spawn compute(21);\n"
      "  return 0;\n"
      "}\n"_zc);
  auto rejection = runJoinOnceRejection(fixture);
  const auto& failure = soleJoinOnceFailure(rejection);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskSpawnAnonymousNote());
}

// RFC 0066 G3c: same-module spawn/join calls inside the trusted core module
// drive the production BodyChecker producer, not a codec-only wire. A full
// session cannot observe these facts because HIR rejects the body-less
// intrinsic callee before the staged repository is published, so the fixture
// drives the BodyChecker directly and targets the core module. The verifier
// rejects Spawn/Join facts without a matching requirement, so green facts
// prove the producer and the inventory agree end to end.
ZC_TEST("TaskIntrinsicFacts.CoreModuleSpawnAndJoinCallsEmitVerifiedFacts") {
  const zc::StringPtr kTaskCoreSource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn compute(x: i64) -> i64 { return x * 2; }\n"
      "fn run(handle: i64) -> i64 {\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, 21);\n"
      "  let answer: i64 = __zom_task_join(handle);\n"
      "  return answer;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kTaskCoreSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.taskSpawns().entries().size() == 1);
  ZC_REQUIRE(facts.taskJoins().entries().size() == 1);
  const auto& spawn = facts.taskSpawns().entries()[0].value;
  const auto& join = facts.taskJoins().entries()[0].value;
  ZC_EXPECT(fixture.tree().node(spawn.node).kind == ast::SyntaxKind::CallExpression);
  ZC_EXPECT(fixture.tree().node(join.node).kind == ast::SyntaxKind::CallExpression);
  // The embedded argument/handle nodes are sub-expressions of the call node,
  // never the call node itself.
  ZC_EXPECT(spawn.node != spawn.argumentNode);
  ZC_EXPECT(join.node != join.handleNode);
  ZC_EXPECT(spawn.entryCallee.isValid());
}

ZC_TEST("HirStructure rejects invalid candidate graph references") {
  const auto source =
      "module structure;\n"
      "fn one() -> i64 { return 1; }\n"
      "fn two() -> i64 { return 2; }\n"_zc;
  driver::CoreSourceInput core{zc::heapString("core.structure"_zc),
                               zc::heapString("core/structure.zom"_zc),
                               zc::heapArray<zc::byte>(source.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(core));
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto dispatchFacts = fixture.buildDispatchFacts(facts);
  using Access = hir::test::HirCandidateTestAccess;
  {
    auto candidate = fixture.buildHirCandidate(dispatchFacts);
    ZC_REQUIRE(candidate.isVerified());
    auto value = zc::mv(candidate).takeVerified();
    Access::exchangeLiteralIds(value);
    ZC_EXPECT(hir::HirVerifier::verify(zc::mv(value)).isVerified());
  }
  auto verifyRejection = [&](const auto& mutate) {
    auto candidate = fixture.buildHirCandidate(dispatchFacts);
    ZC_REQUIRE(candidate.isVerified());
    auto value = zc::mv(candidate).takeVerified();
    mutate(value);
    const auto result = hir::HirVerifier::verify(zc::mv(value));
    ZC_EXPECT(result.isIrInvariantRejected());
  };
  verifyRejection(Access::duplicateId);
  verifyRejection(Access::giveLiteralWrongPayloadIndex);
  verifyRejection(Access::giveBlockWrongOwner);
  verifyRejection(Access::makeBlockCyclic);
  verifyRejection(Access::giveReturnMissingOperand);
}

// The production session lowers only user-package modules, while intrinsic
// declarations are restricted to the Toolchain/Core component, so a module
// that calls a body-less intrinsic never reaches HirBuilder through a session.
// Drive the production HIR chain directly on the verified core module. RFC
// 0066 G4 replaces the G3d construction-time rejection with a verified task
// HIR node: the module now constructs AND verifies, publishing the spawn
// record in the dedicated task pool rather than an ordinary direct-call pool.
ZC_TEST("TaskIntrinsicFacts.HirVerifierAdmitsSpawnIntrinsicCallAsTaskNode") {
  const zc::StringPtr kSpawnCoreSource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute(x: i64) -> i64 { return x * 2; }\n"
      "fn run() -> i64 {\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, 21);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kSpawnCoreSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskSpawns().entries().size() == 1);
  ZC_REQUIRE(facts.taskJoins().entries().size() == 0);
  const auto& spawnFact = facts.taskSpawns().entries()[0].value;
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  const auto& hirModule = hirResult.verifiedValue();
  ZC_REQUIRE(hirModule.taskSpawns().size() == 1);
  ZC_REQUIRE(hirModule.taskJoins().size() == 0);
  // The spawn must not have been pooled as an ordinary direct call.
  ZC_EXPECT(hirModule.calls().size() == 0);
  const auto& spawnHir = hirModule.taskSpawns()[0];
  ZC_EXPECT(spawnHir.node.isValid());
  ZC_EXPECT(spawnHir.argument.isValid());
  ZC_EXPECT(spawnHir.entryCallee == spawnFact.entryCallee);
  ZC_EXPECT(spawnHir.resultType == spawnFact.handleType);
  // The entry function carries no HIR node; the i64 argument is one literal.
  bool argumentIsLiteral = false;
  for (const auto& literal : hirModule.expressions()) {
    if (literal.node == spawnHir.argument) { argumentIsLiteral = true; }
  }
  ZC_EXPECT(argumentIsLiteral);
  // The handle local's initializer is exactly the spawn node.
  bool localInitializedBySpawn = false;
  for (const auto& local : hirModule.locals()) {
    if (local.initializer == spawnHir.node) { localInitializedBySpawn = true; }
  }
  ZC_EXPECT(localInitializedBySpawn);
}

// RFC 0066 G4: the join intrinsic call now constructs and verifies as a task
// HIR node, consuming its i64 handle through a parameter-reference node and
// yielding the scalar result in the dedicated join pool.
ZC_TEST("TaskIntrinsicFacts.HirVerifierAdmitsJoinIntrinsicCallAsTaskNode") {
  const zc::StringPtr kJoinCoreSource =
      "module task;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn run(handle: i64) -> i64 {\n"
      "  let answer: i64 = __zom_task_join(handle);\n"
      "  return answer;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kJoinCoreSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskJoins().entries().size() == 1);
  ZC_REQUIRE(facts.taskSpawns().entries().size() == 0);
  const auto& joinFact = facts.taskJoins().entries()[0].value;
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  const auto& hirModule = hirResult.verifiedValue();
  ZC_REQUIRE(hirModule.taskJoins().size() == 1);
  ZC_REQUIRE(hirModule.taskSpawns().size() == 0);
  ZC_EXPECT(hirModule.calls().size() == 0);
  const auto& joinHir = hirModule.taskJoins()[0];
  ZC_EXPECT(joinHir.node.isValid());
  ZC_EXPECT(joinHir.handle.isValid());
  ZC_EXPECT(joinHir.resultType == joinFact.resultType);
  // The handle is materialized as its own parameter-reference node.
  bool handleIsParameterReference = false;
  for (const auto& reference : hirModule.parameterReferences()) {
    if (reference.node == joinHir.handle) {
      handleIsParameterReference = true;
      ZC_EXPECT(reference.type == joinFact.resultType);
      ZC_EXPECT(reference.category == hir::HirValueCategory::Place);
    }
  }
  ZC_EXPECT(handleIsParameterReference);
  // The answer local is initialized by the join node and returned by reference.
  zc::Maybe<hir::HirLocalId> answerLocal;
  bool localInitializedByJoin = false;
  for (const auto& local : hirModule.locals()) {
    if (local.initializer == joinHir.node) {
      localInitializedByJoin = true;
      answerLocal = local.local;
    }
  }
  ZC_EXPECT(localInitializedByJoin);
  bool returnReadsTheLocal = false;
  ZC_REQUIRE(answerLocal != zc::none);
  for (const auto& reference : hirModule.localReferences()) {
    if (reference.local == ZC_ASSERT_NONNULL(answerLocal)) { returnReadsTheLocal = true; }
  }
  ZC_EXPECT(returnReadsTheLocal);
}

// Shared assertion for the RFC 0066 G3c spawn whitelist rejections: exactly
// one ZOM4095 head failure carrying the single ZOM4147 whitelist note, verified
// through the production source-rejection verifier rather than asserted on a
// raw rejection.
static void expectSingleSpawnWhitelistRejection(GenericNominalFixture& fixture) {
  auto rejection = fixture.runVerifiedSourceRejection();
  ZC_REQUIRE(rejection.failures.size() == 1);
  const auto& failure = rejection.failures[0];
  ZC_EXPECT(failure.diagnostic == checked::CheckerErrorId::ConcurrencySemanticsUnavailable());
  ZC_REQUIRE(failure.notes.size() == 1);
  ZC_EXPECT(failure.notes[0].diagnostic == checked::CheckerNoteId::TaskSpawnWhitelistNote());
}

// RFC 0066 G3c: a spawned entry whose body contains an unsafe block violates
// the temporary no-unsafe whitelist condition. The call is otherwise
// well-formed, so the rejection is the ZOM4095 concurrency head with the
// ZOM4147 whitelist note, emitted before any body fact is produced.
ZC_TEST("TaskIntrinsicFacts.SpawnEntryWithUnsafeBlockIsWhitelistRejected") {
  const zc::StringPtr kUnsafeEntrySource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute(x: i64) -> i64 {\n"
      "  return unsafe { 1 };\n"
      "}\n"
      "fn run() -> i64 {\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, 21);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kUnsafeEntrySource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  expectSingleSpawnWhitelistRejection(fixture);
}

// RFC 0066 G3c: a spawned entry closure that references an enclosing local
// captures it, violating the non-capturing whitelist condition. The head
// diagnostic stays the single ZOM4095 concurrency rejection with ZOM4147.
ZC_TEST("TaskIntrinsicFacts.SpawnCapturingClosureEntryIsWhitelistRejected") {
  const zc::StringPtr kCapturingEntrySource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn run() -> i64 {\n"
      "  let base: i64 = 7;\n"
      "  let task: Task<i64> = __zom_task_spawn(fn(x: i64) -> i64 { return x + base; }, 21);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kCapturingEntrySource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  expectSingleSpawnWhitelistRejection(fixture);
}

// RFC 0066 G3c: the admitted entry is a plain fn(i64) -> i64. A generic entry
// (open type parameters) does not satisfy that contract even when its ground
// instantiation would, so the whitelist rejects it with ZOM4095 and the ZOM4147
// note rather than admitting a shape the lowering cannot consume.
ZC_TEST("TaskIntrinsicFacts.SpawnGenericEntryIsWhitelistRejected") {
  const zc::StringPtr kGenericEntrySource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute<T>(x: i64) -> i64 {\n"
      "  return x;\n"
      "}\n"
      "fn run() -> i64 {\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, 21);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kGenericEntrySource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  expectSingleSpawnWhitelistRejection(fixture);
}

// another expression has no single-local initializer position, so the body
// production rail rejects it as ZOM4099 through the verified source-rejection
// rail; no task fact is ever published for it, which is what keeps the HIR
// task initializer contract closed in production.
ZC_TEST("TaskIntrinsicFacts.NestedJoinIsRejectedAtBodyAdmission") {
  const zc::StringPtr kNestedJoinSource =
      "module task;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn run(handle: i64) -> i64 {\n"
      "  let answer: i64 = __zom_task_join(handle) + 1;\n"
      "  return answer;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kNestedJoinSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  auto rejection = fixture.runVerifiedSourceRejection();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

// RFC 0060 R2 W4b: a parameter or owner-local i64 spawn argument now lowers end
// to end, but a non-identifier argument (a binary expression) is legal source
// the body slice cannot lower yet, so the checker drains it as a ZOM4099
// function-body capability rejection rather than an internal invariant. No
// task fact is published, which keeps the HIR task initializer contract closed.
ZC_TEST("TaskIntrinsicFacts.NonIdentifierSpawnArgumentDrainsAsCapabilityRejection") {
  const zc::StringPtr kProbeSource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute(x: i64) -> i64 { return x * 2; }\n"
      "fn run() -> i64 {\n"
      "  let seed: i64 = 21;\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, seed + 1);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kProbeSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  auto rejection = fixture.runVerifiedSourceRejection();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

// RFC 0066 G4: only an ordinary module-level function may be the task
// initializer owner. A method carrying a receiver is admitted checker source
// outside the lowering contract and must drain as ZOM4099, not an invariant.
ZC_TEST("TaskIntrinsicFacts.MethodOwnerJoinDrainsAsCapabilityRejection") {
  const zc::StringPtr kMethodOwnerSource =
      "module task;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "class Worker {\n"
      "  fn run(this, handle: i64) -> i64 {\n"
      "    let answer: i64 = __zom_task_join(handle);\n"
      "    return answer;\n"
      "  }\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kMethodOwnerSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskJoins().entries().size() == 1);
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto candidate = fixture.buildHirCandidate(dispatchFacts);
  ZC_EXPECT(candidate.isCapabilityRejected());
  ZC_EXPECT(!candidate.isIrInvariantRejected());
  ZC_EXPECT(!candidate.isIdentityInvariantRejected());
  if (candidate.isCapabilityRejected()) {
    for (const auto& failure : candidate.capabilityFailures().facts()) {
      ZC_EXPECT(failure.phase() == ir::IrFailurePhase::HirConstruction);
      ZC_EXPECT(failure.kind() == ir::IrFailureKind::UnsupportedSourceConstruct);
    }
  }
}

// RFC 0066 G4: a bare return-position task call still verifies at the checker
// and classifies as an ordinary direct-call shape in the generic probe. The
// residual task-fact guard is the only rail that stops it pooling as an
// ordinary direct call, so it must drain the owner as ZOM4099.
ZC_TEST("TaskIntrinsicFacts.ReturnPositionJoinDrainsAsCapabilityRejection") {
  const zc::StringPtr kReturnPositionSource =
      "module task;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn run(handle: i64) -> i64 {\n"
      "  return __zom_task_join(handle);\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kReturnPositionSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskJoins().entries().size() == 1);
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto candidate = fixture.buildHirCandidate(dispatchFacts);
  ZC_EXPECT(candidate.isCapabilityRejected());
  ZC_EXPECT(!candidate.isIrInvariantRejected());
  ZC_EXPECT(!candidate.isIdentityInvariantRejected());
  if (candidate.isCapabilityRejected()) {
    for (const auto& failure : candidate.capabilityFailures().facts()) {
      ZC_EXPECT(failure.phase() == ir::IrFailurePhase::HirConstruction);
      ZC_EXPECT(failure.kind() == ir::IrFailureKind::UnsupportedSourceConstruct);
    }
  }
}

// RFC 0066 G4: this direct join intrinsic requires a parameter handle. A local
// handle is diagnosed at the call before task join facts are published.
ZC_TEST("TaskIntrinsicFacts.LocalHandleJoinIsRejectedAtBodyAdmission") {
  const zc::StringPtr kLocalHandleSource =
      "module task;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn run(handle: i64) -> i64 {\n"
      "  let localHandle: i64 = handle;\n"
      "  let answer: i64 = __zom_task_join(localHandle);\n"
      "  return answer;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kLocalHandleSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  auto rejection = fixture.runVerifiedSourceRejection();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
  ZC_EXPECT(rejection.failures[0].producer == checked::CheckerDiagnosticProducer::Inference);
}

// RFC 0066 G4: one function owns two spawn facts. The builder lowers at most
// one task initializer per function, so the second fact must drain the whole
// owner through the residual guard; the module never publishes a half-split
// candidate with one task pooled and one unaccounted.
ZC_TEST("TaskIntrinsicFacts.TwoSpawnFactsInOneFunctionDrainAsCapabilityRejection") {
  const zc::StringPtr kTwoSpawnSource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute(x: i64) -> i64 { return x * 2; }\n"
      "fn run() -> i64 {\n"
      "  let first: Task<i64> = __zom_task_spawn(compute, 1);\n"
      "  let second: Task<i64> = __zom_task_spawn(compute, 2);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kTwoSpawnSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskSpawns().entries().size() == 2);
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto candidate = fixture.buildHirCandidate(dispatchFacts);
  ZC_EXPECT(candidate.isCapabilityRejected());
  ZC_EXPECT(!candidate.isIrInvariantRejected());
  ZC_EXPECT(!candidate.isIdentityInvariantRejected());
  if (candidate.isCapabilityRejected()) {
    for (const auto& failure : candidate.capabilityFailures().facts()) {
      ZC_EXPECT(failure.phase() == ir::IrFailurePhase::HirConstruction);
      ZC_EXPECT(failure.kind() == ir::IrFailureKind::UnsupportedSourceConstruct);
    }
  }
}

// RFC 0066 G4: the seven-node task stride must not corrupt source-preorder id
// continuity for the following function. A task initializer body followed by
// an ordinary scalar-literal body both verify in one module, and the scalar
// body keeps its own literal record.
ZC_TEST("TaskIntrinsicFacts.TaskStridePreservesFollowingFunctionOrdinals") {
  const zc::StringPtr kTwoFunctionSource =
      "module task;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn first(handle: i64) -> i64 {\n"
      "  let answer: i64 = __zom_task_join(handle);\n"
      "  return answer;\n"
      "}\n"
      "fn second() -> i64 {\n"
      "  return 42;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kTwoFunctionSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskJoins().entries().size() == 1);
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  const auto& hirModule = hirResult.verifiedValue();
  ZC_REQUIRE(hirModule.taskJoins().size() == 1);
  ZC_REQUIRE(hirModule.functions().size() == 2);
  bool secondLiteralPooled = false;
  for (const auto& literal : hirModule.expressions()) {
    if (literal.node.isValid()) secondLiteralPooled = true;
  }
  ZC_EXPECT(secondLiteralPooled);
}

ZC_TEST("TaskIntrinsicFacts.TaskJoinWithModuleDeclarationVerifies") {
  const zc::StringPtr kDeclaredSource =
      "module task;\n"
      "\n"
      "let base: i64 = 7;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn run(handle: i64) -> i64 {\n"
      "  let answer: i64 = __zom_task_join(handle);\n"
      "  return answer;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kDeclaredSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskJoins().entries().size() == 1);
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  const auto& hirModule = hirResult.verifiedValue();
  ZC_REQUIRE(hirModule.taskJoins().size() == 1);
  ZC_REQUIRE(hirModule.functions().size() == 1);
  ZC_EXPECT(hirModule.declarations().size() == 1);
  const auto& joinHir = hirModule.taskJoins()[0];
  ZC_REQUIRE(hirModule.locals().size() == 1);
  ZC_EXPECT(hirModule.locals()[0].initializer == joinHir.node);
  ZC_EXPECT(hirModule.declarations()[0].initializer != joinHir.node);
}

// RFC 0066 G4-2: the join HIR node lowers through the recursive MIR builder
// into a two-block function whose entry terminator is TaskJoin with a Move
// handle operand and a destination initialized on the normal edge; the
// continuation block returns the joined scalar.
ZC_TEST("TaskIntrinsicFacts.TaskJoinLowersToMirTaskJoinTerminator") {
  const zc::StringPtr kJoinCoreSource =
      "module task;\n"
      "\n"
      "#[zom::intrinsic(role = task_join)]\n"
      "fn __zom_task_join(handle: i64) -> i64;\n"
      "\n"
      "fn run(handle: i64) -> i64 {\n"
      "  let answer: i64 = __zom_task_join(handle);\n"
      "  return answer;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kJoinCoreSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskJoins().entries().size() == 1);
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  auto mirResult = fixture.buildMirCandidate(hirResult.verifiedValue());
  ZC_REQUIRE(mirResult.isVerified());
  const auto& candidate = mirResult.verifiedValue();
  // Only the run function is emitted; the body-less intrinsic has no MIR body.
  ZC_REQUIRE(candidate.functions().size() == 1);
  const auto& function = candidate.functions()[0];
  ZC_REQUIRE(function.blocks.size() == 2);
  ZC_EXPECT(function.blocks[0].terminator.kind() == mir::MirTerminatorKind::TaskJoin);
  const auto& join = function.blocks[0].terminator.taskJoinValue();
  ZC_EXPECT(join.handle.kind() == mir::MirOperandKind::Move);
  ZC_EXPECT(join.normalTarget == function.blocks[1].id);
  ZC_EXPECT(function.blocks[1].terminator.kind() == mir::MirTerminatorKind::Return);
}

// RFC 0066 G4-2: the spawn HIR node lowers to a TaskSpawn terminator naming the
// admitted entry function and carrying the i64 argument as a constant operand;
// the handle destination is the Task<i64> user local.
ZC_TEST("TaskIntrinsicFacts.TaskSpawnLowersToMirTaskSpawnTerminator") {
  const zc::StringPtr kSpawnCoreSource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute(x: i64) -> i64 { return x * 2; }\n"
      "fn run() -> i64 {\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, 21);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kSpawnCoreSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskSpawns().entries().size() == 1);
  const auto& spawnFact = facts.taskSpawns().entries()[0].value;
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  auto mirResult = fixture.buildMirCandidate(hirResult.verifiedValue());
  ZC_REQUIRE(mirResult.isVerified());
  const auto& candidate = mirResult.verifiedValue();
  // Locate the run function as the unique function carrying a TaskSpawn
  // terminator; the entry thunk compute is an ordinary sibling and body-less
  // intrinsics emit nothing.
  zc::Maybe<const mir::MirFunction&> runFunction;
  for (const auto& function : candidate.functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
        ZC_REQUIRE(runFunction == zc::none);
        runFunction = function;
      }
    }
  }
  ZC_REQUIRE(runFunction != zc::none);
  const auto& blocks = ZC_ASSERT_NONNULL(runFunction).blocks;
  ZC_REQUIRE(blocks.size() == 2);
  ZC_EXPECT(blocks[0].terminator.kind() == mir::MirTerminatorKind::TaskSpawn);
  const auto& spawn = blocks[0].terminator.taskSpawnValue();
  ZC_EXPECT(spawn.argument.kind() == mir::MirOperandKind::Constant);
  ZC_EXPECT(spawn.normalTarget == blocks[1].id);
  ZC_EXPECT(spawn.entry.isSourceFor(spawnFact.entryCallee));
  ZC_EXPECT(spawn.destination.resultType() == spawnFact.handleType);
}

// RFC 0060 R2 W4: a spawn whose i64 argument is a user local rather than a
// literal must lower through the same task rail. The role contract only
// requires an i64 argument, so the argument is materialized as a local
// reference in HIR and an unprojected Copy operand in MIR, never rejected as
// an internal invariant.
ZC_TEST("TaskIntrinsicFacts.TaskSpawnWithParameterArgumentLowersToPlaceOperand") {
  const zc::StringPtr kSpawnCoreSource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute(x: i64) -> i64 { return x * 2; }\n"
      "fn run(seed: i64) -> i64 {\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, seed);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kSpawnCoreSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskSpawns().entries().size() == 1);
  const auto& spawnFact = facts.taskSpawns().entries()[0].value;
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  const auto& hirModule = hirResult.verifiedValue();
  ZC_REQUIRE(hirModule.taskSpawns().size() == 1);
  const auto& spawnHir = hirModule.taskSpawns()[0];
  // The non-literal i64 argument is materialized as a parameter reference, not a
  // scalar literal expression.
  bool argumentIsParameterReference = false;
  for (const auto& reference : hirModule.parameterReferences()) {
    if (reference.node == spawnHir.argument) { argumentIsParameterReference = true; }
  }
  ZC_EXPECT(argumentIsParameterReference);
  bool argumentIsLiteral = false;
  for (const auto& literal : hirModule.expressions()) {
    if (literal.node == spawnHir.argument) { argumentIsLiteral = true; }
  }
  ZC_EXPECT(!argumentIsLiteral);
  auto mirResult = fixture.buildMirCandidate(hirResult.verifiedValue());
  ZC_REQUIRE(mirResult.isVerified());
  const auto& candidate = mirResult.verifiedValue();
  const mir::MirFunction* runFunction = nullptr;
  for (const auto& function : candidate.functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) { runFunction = &function; }
    }
  }
  ZC_REQUIRE(runFunction != nullptr);
  const auto& spawn = runFunction->blocks[0].terminator.taskSpawnValue();
  // The non-literal i64 argument lowers to an unprojected place operand (Copy
  // when a Copy marker proof exists, Move otherwise), never a constant. The LIR
  // task-spawn slice admits both place kinds.
  ZC_EXPECT(spawn.argument.kind() == mir::MirOperandKind::Copy ||
            spawn.argument.kind() == mir::MirOperandKind::Move);
  ZC_EXPECT(spawn.argument.kind() != mir::MirOperandKind::Constant);
  ZC_EXPECT(spawn.argument.place().projections().size() == 0);
  ZC_EXPECT(spawn.entry.isSourceFor(spawnFact.entryCallee));
}

// RFC 0060 R2 W4b: a spawn whose i64 argument is an owner local (the shape the
// parameter-free module entry must use) lowers through the same task rail. The
// seed is an extra leading local and the argument is a local reference in HIR
// and an unprojected Copy/Move place operand in MIR.
ZC_TEST("TaskIntrinsicFacts.TaskSpawnWithOwnerLocalArgumentLowersToPlaceOperand") {
  const zc::StringPtr kSpawnCoreSource =
      "module task;\n"
      "\n"
      "class Task<T> { handle: i64, }\n"
      "\n"
      "#[zom::intrinsic(role = task_spawn)]\n"
      "fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n"
      "\n"
      "fn compute(x: i64) -> i64 { return x * 2; }\n"
      "fn run() -> i64 {\n"
      "  let seed: i64 = 21;\n"
      "  let task: Task<i64> = __zom_task_spawn(compute, seed);\n"
      "  return 0;\n"
      "}\n"_zc;
  driver::CoreSourceInput taskCore{zc::heapString("core.task"_zc),
                                   zc::heapString("core/task.zom"_zc),
                                   zc::heapArray<zc::byte>(kSpawnCoreSource.asBytes())};
  GenericNominalFixture fixture(""_zc, zc::mv(taskCore));
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.taskSpawns().entries().size() == 1);
  const auto& spawnFact = facts.taskSpawns().entries()[0].value;
  auto dispatchFacts = fixture.buildDispatchFacts(facts);
  auto hirResult = fixture.buildVerifiedHir(dispatchFacts);
  ZC_REQUIRE(hirResult.isVerified());
  const auto& hirModule = hirResult.verifiedValue();
  ZC_REQUIRE(hirModule.taskSpawns().size() == 1);
  const auto& spawnHir = hirModule.taskSpawns()[0];
  bool argumentIsLocalReference = false;
  for (const auto& reference : hirModule.localReferences()) {
    if (reference.node == spawnHir.argument) { argumentIsLocalReference = true; }
  }
  ZC_EXPECT(argumentIsLocalReference);
  auto mirResult = fixture.buildMirCandidate(hirResult.verifiedValue());
  ZC_REQUIRE(mirResult.isVerified());
  const auto& candidate = mirResult.verifiedValue();
  const mir::MirFunction* runFunction = nullptr;
  for (const auto& function : candidate.functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) { runFunction = &function; }
    }
  }
  ZC_REQUIRE(runFunction != nullptr);
  const auto& spawn = runFunction->blocks[0].terminator.taskSpawnValue();
  ZC_EXPECT(spawn.argument.kind() == mir::MirOperandKind::Copy ||
            spawn.argument.kind() == mir::MirOperandKind::Move);
  ZC_EXPECT(spawn.argument.kind() != mir::MirOperandKind::Constant);
  ZC_EXPECT(spawn.argument.place().projections().size() == 0);
  ZC_EXPECT(spawn.entry.isSourceFor(spawnFact.entryCallee));
}

}  // namespace zomlang::compiler::checker::body
