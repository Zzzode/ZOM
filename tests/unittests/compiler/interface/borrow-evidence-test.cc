// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/interface/borrow-evidence.h"

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/type/core-distribution.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "zc/core/encoding.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::interface::borrow_evidence {
namespace {

namespace package = ::zomlang::compiler::package;

identity::Sha256Digest repeatedDigest(uint8_t byte) {
  uint8_t bytes[32];
  for (auto& value : bytes) value = byte;
  ZC_IF_SOME(digest, identity::Sha256Digest::fromBytes(zc::arrayPtr(bytes))) { return digest; }
  ZC_FAIL_REQUIRE("invalid borrow-evidence digest fixture");
}

bool expandedModuleLess(identity::ModuleId left, identity::ModuleId right,
                        const checker::CheckerIdentityAuthority& identities) {
  auto leftModule = identities.module(left);
  auto rightModule = identities.module(right);
  ZC_REQUIRE(leftModule != zc::none);
  ZC_REQUIRE(rightModule != zc::none);
  ZC_IF_SOME(leftValue, leftModule) {
    ZC_IF_SOME(rightValue, rightModule) {
      const auto leftBytes = leftValue.key().encode();
      const auto rightBytes = rightValue.key().encode();
      const size_t shared =
          leftBytes.size() < rightBytes.size() ? leftBytes.size() : rightBytes.size();
      for (size_t index = 0; index < shared; ++index) {
        if (leftBytes[index] != rightBytes[index]) return leftBytes[index] < rightBytes[index];
      }
      return leftBytes.size() < rightBytes.size();
    }
  }
  ZC_UNREACHABLE
}

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid borrow-evidence scalar fixture");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid borrow-evidence feature fixture");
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

identity::CanonicalRelativePath detachedPath(zc::StringPtr filename) {
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(scalar<identity::CanonicalPathSegment>("src"_zc));
  segments.add(scalar<identity::CanonicalPathSegment>(filename));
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
  ZC_FAIL_REQUIRE("invalid borrow-evidence target projection");
}

target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid borrow-evidence target profile");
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
  ZC_FAIL_REQUIRE("invalid borrow-evidence target registry");
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid borrow-evidence target selection");
}

target::VerifiedTargetSelection verifiedTargetSelection(
    const target::TargetRegistrySnapshot& registry) {
  auto result = registry.verify(targetSelection(registry));
  ZC_REQUIRE(result.is<target::VerifiedTargetSelection>());
  return zc::mv(result.get<target::VerifiedTargetSelection>());
}

package::VerifiedPackageCompilationRequest compilationRequest(
    const target::TargetRegistrySnapshot& registry, uint32_t detachedRootCount = 0) {
  ZC_REQUIRE(detachedRootCount <= 2);
  zc::Vector<package::VerifiedCompilationRoot> roots;
  roots.add(package::VerifiedCompilationRoot::from(packageKey(), identity::CrateTargetKind::Binary,
                                                   scalar<identity::TargetName>("app"_zc), 2026,
                                                   false, mainPath()));
  if (detachedRootCount >= 1) {
    roots.add(package::VerifiedCompilationRoot::from(
        packageKey(), identity::CrateTargetKind::Library,
        scalar<identity::TargetName>("detached"_zc), 2026, false, detachedPath("detached.zom"_zc)));
  }
  if (detachedRootCount == 2) {
    roots.add(
        package::VerifiedCompilationRoot::from(packageKey(), identity::CrateTargetKind::Library,
                                               scalar<identity::TargetName>("independent"_zc), 2026,
                                               false, detachedPath("independent.zom"_zc)));
  }
  auto result = package::VerifiedPackageCompilationRequest::from(
      zc::mv(roots), targetSelection(registry), targetSelection(registry),
      package::SelectedLanguageOptions{}, package::PackageLockMode::PreferLocked);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid borrow-evidence compilation request");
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

package::DigestVerifiedSourceSnapshot sourceSnapshot(uint32_t importCount,
                                                     uint32_t detachedModuleCount = 0) {
  ZC_REQUIRE(importCount <= 2);
  ZC_REQUIRE(detachedModuleCount <= 2);
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  const auto mainSource = importCount == 0   ? "let root = 0;"_zc
                          : importCount == 1 ? "import app::first::{First};\nlet root = 0;"_zc
                                             : "import app::first::{First};\n"
                                               "import app::second::{Second};\nlet root = 0;"_zc;
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(mainSource);
  if (importCount >= 1) {
    sourceDirectory->openFile(zc::Path({"src"_zc, "first.zom"_zc}), zc::WriteMode::CREATE)
        ->writeAll("module first;\nexport class First {}"_zc);
  }
  if (importCount == 2) {
    sourceDirectory->openFile(zc::Path({"src"_zc, "second.zom"_zc}), zc::WriteMode::CREATE)
        ->writeAll("module second;\nexport class Second {}"_zc);
  }
  if (detachedModuleCount >= 1) {
    sourceDirectory->openFile(zc::Path({"src"_zc, "detached.zom"_zc}), zc::WriteMode::CREATE)
        ->writeAll("module detached;\nlet detached_value = 3;"_zc);
  }
  if (detachedModuleCount == 2) {
    sourceDirectory->openFile(zc::Path({"src"_zc, "independent.zom"_zc}), zc::WriteMode::CREATE)
        ->writeAll("module independent;\nlet independent_value = 4;"_zc);
  }
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::ResolutionOutput resolution(zc::MemoryResource& resource, uint32_t importCount,
                                     uint32_t detachedModuleCount = 0) {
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
                                                  sourceSnapshot(importCount, detachedModuleCount));
  ZC_REQUIRE(record != zc::none);
  zc::Vector<package::ResolverRelease> releases;
  ZC_IF_SOME(value, record) { releases.add(package::ResolverRelease::fromLocal(value)); }
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase(), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

zc::Vector<package::ResolvedPackageSourceSnapshot> resolvedSnapshots(
    uint32_t importCount, uint32_t detachedModuleCount = 0) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      packageBase(), sourceSnapshot(importCount, detachedModuleCount)));
  return snapshots;
}

class BorrowEvidenceFixture final {
public:
  explicit BorrowEvidenceFixture(uint32_t importCount = 2)
      : session(contextFactory, languageOptions, compilerOptions) {
    auto registry = targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        compilationRequest(registry), verifiedTargetSelection(registry),
        verifiedTargetSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), importCount),
        resolvedSnapshots(importCount));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    driver::core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_REQUIRE(!session.hasDiagnosticErrors());

    checkerIdentityAuthority = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(checkerIdentityAuthority != zc::none);
    const auto& authority = ZC_REQUIRE_NONNULL(checkerIdentityAuthority);
    const auto boundModules = authority.modules();
    ZC_REQUIRE(boundModules.size() == importCount + 4);
    const auto& materializedGraph = authority.graphLease().capability();
    const auto& graphWitness = materializedGraph.witness();
    ZC_REQUIRE(!graphWitness.scc().hasCycle(graphWitness.graph()));
    zc::Vector<size_t> checkerFactModuleIndices;
    for (const auto& component : graphWitness.scc().components()) {
      ZC_REQUIRE(component.modules().size() == 1);
      ZC_REQUIRE(!component.cyclic());
      zc::Maybe<size_t> moduleIndex;
      for (size_t index = 0; index < materializedGraph.modules().size(); ++index) {
        if (materializedGraph.modules()[index].key().encode().asPtr() !=
            component.modules()[0].encode().asPtr()) {
          continue;
        }
        ZC_REQUIRE(moduleIndex == zc::none);
        moduleIndex = index;
      }
      ZC_REQUIRE(moduleIndex != zc::none);
      ZC_REQUIRE(ZC_ASSERT_NONNULL(moduleIndex) < boundModules.size());
      checkerFactModuleIndices.add(ZC_ASSERT_NONNULL(moduleIndex));
    }
    ZC_REQUIRE(checkerFactModuleIndices.size() == boundModules.size());
    if (authority.semanticContext().isValid()) {
      const auto& fingerprint = authority.fingerprint();
      {
        ZC_IF_SOME(constSemanticTypes, session.getSemanticTypeStore()) {
          // Checker construction is intentionally transactional in CompilerSession. This fixture
          // executes the same public verified-builder sequence before body checking, so the test
          // can isolate borrow-evidence verification from later HIR failures.
          auto& semanticTypes = const_cast<type::SemanticTypeStore&>(constSemanticTypes);
          zc::Vector<ownership::AdmittedBoundModule> admittedModules(boundModules.size());
          zc::Vector<checker::signature::MarkerShapeModuleInput> markerInputs(boundModules.size());
          for (const auto& bound : boundModules) {
            auto admission = ownership::SurfaceAdmissionBuilder::admit(bound.retain());
            ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
            admittedModules.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
            markerInputs.add(checker::signature::MarkerShapeModuleInput{admittedModules.back()});
          }
          auto shapeResult = checker::signature::MarkerShapeInventoryBuilder::build(
              session.getSemanticContextBrand(), fingerprint, boundModules[0].module(),
              markerInputs.asPtr(), authority);
          ZC_REQUIRE(shapeResult.is<checker::signature::VerifiedMarkerShapeInventory>());
          markerShapes =
              zc::mv(shapeResult).get<checker::signature::VerifiedMarkerShapeInventory>();

          auto standardMarkers = driver::core_library_test::standardMarkerAuthority(
              authority, session.getSemanticContextBrand(), fingerprint.clone());
          ZC_REQUIRE(standardMarkers != zc::none);
          const auto& markers = ZC_ASSERT_NONNULL(standardMarkers);
          auto policyConfiguration = checker::signature::MarkerPolicyConfiguration::explicitOnly();
          zc::Vector<identity::ModuleId> authorizedPreludeModules;
          auto builtin = checker::core::buildMarkerPolicyConfiguration(
              ZC_REQUIRE_NONNULL(source::core::initialCoreMarkerPolicyTemplate()), markers);
          ZC_REQUIRE(builtin != zc::none);
          policyConfiguration = zc::mv(ZC_ASSERT_NONNULL(builtin));
          for (const auto role :
               {source::core::CoreSemanticRole::Copy, source::core::CoreSemanticRole::Linear,
                source::core::CoreSemanticRole::Send, source::core::CoreSemanticRole::Sync}) {
            const auto definition = authority.definition(markers.definition(role));
            const auto owner = authority.module(ZC_REQUIRE_NONNULL(definition).record().module());
            const auto module = ZC_REQUIRE_NONNULL(owner).handle();
            bool known = false;
            for (const auto authorized : authorizedPreludeModules) {
              known |= authorized == module;
            }
            if (!known) authorizedPreludeModules.add(module);
          }
          for (const auto& bound : boundModules) {
            ZC_IF_SOME(prelude, bound.preludeSurface()) {
              bool duplicate = false;
              for (const auto module : authorizedPreludeModules) {
                if (module == prelude.module) {
                  duplicate = true;
                  break;
                }
              }
              if (!duplicate) { authorizedPreludeModules.add(prelude.module); }
            }
          }
          ZC_IF_SOME(shapes, markerShapes) {
            auto policyResult = checker::signature::MarkerPolicyRegistryBuilder::build(
                boundModules[0].module(), policyConfiguration, shapes,
                authorizedPreludeModules.asPtr(), authority);
            ZC_REQUIRE(policyResult.is<checker::signature::VerifiedMarkerPolicyRegistry>());
            markerPolicies =
                zc::mv(policyResult).get<checker::signature::VerifiedMarkerPolicyRegistry>();
          }

          ZC_IF_SOME(shapes, markerShapes) {
            ZC_IF_SOME(policies, markerPolicies) {
              for (const auto boundIndex : checkerFactModuleIndices) {
                const auto& bound = boundModules[boundIndex];
                auto signatureResult = checker::signature::SignatureFactsBuilder::build(
                    checker::signature::SignatureFactsBuildInput{
                        admittedModules[boundIndex], semanticTypes, shapes, policies, authority,
                        nullptr, nullptr, markers.definition(source::core::CoreSemanticRole::Copy),
                        markers.definition(source::core::CoreSemanticRole::Linear)});
                ZC_REQUIRE(signatureResult.is<checker::signature::VerifiedSignatureFacts>());
                signatureFacts.add(
                    zc::mv(signatureResult).get<checker::signature::VerifiedSignatureFacts>());
                signatureFactModules.add(bound.module());

                zc::Vector<VerifiedInterfaceSource> interfaceSources(moduleInterfaces.size());
                for (const auto& interface : moduleInterfaces) {
                  interfaceSources.add(VerifiedInterfaceSource{interface});
                }
                auto imported = ImportedSignatureViewProjector::build(admittedModules[boundIndex],
                                                                      interfaceSources.asPtr(),
                                                                      semanticTypes, authority);
                ZC_REQUIRE(imported != zc::none);
                ZC_IF_SOME(view, imported) { importedViews.add(zc::mv(view)); }

                const auto& signatures = signatureFacts.back();
                const auto& importedView = importedViews.back();
                auto borrowResult = checker::borrow::BorrowInterfaceBuilder::build(
                    checker::borrow::BorrowInterfaceBuildInput{
                        session.getSemanticContextBrand(), fingerprint, bound.module(),
                        signatures.revision(), importedView.revision(), signatures.signatures(),
                        zc::ArrayPtr<const checker::signature::SemanticSignature>(), authority,
                        semanticTypes});
                ZC_REQUIRE(borrowResult.is<checker::borrow::VerifiedBorrowInterfaceSurface>());
                auto interfaceResult = ModuleInterfaceVerifier::build(ModuleInterfaceBuildInput{
                    admittedModules[boundIndex], signatures, importedView, policies,
                    zc::mv(borrowResult).get<checker::borrow::VerifiedBorrowInterfaceSurface>(),
                    semanticTypes, authority});
                ZC_REQUIRE(interfaceResult.is<VerifiedModuleInterface>());
                moduleInterfaces.add(zc::mv(interfaceResult).get<VerifiedModuleInterface>());
              }
            }
          }
        }
      }
    }
    ZC_REQUIRE(signatureFacts.size() == importCount + 4);
    ZC_REQUIRE(signatureFactModules.size() == signatureFacts.size());
    ZC_REQUIRE(importedViews.size() == importCount + 4);
    ZC_REQUIRE(moduleInterfaces.size() == importCount + 4);
    for (const auto& interface : moduleInterfaces) {
      availableInterfaceSources.add(VerifiedInterfaceSource{interface});
    }
    zc::Maybe<size_t> userRequester;
    for (size_t index = 0; index < signatureFactModules.size(); ++index) {
      auto module = authority.boundModule(signatureFactModules[index]);
      ZC_REQUIRE(module != zc::none);
      if (!driver::core_library_test::isUserPackageModule(authority, ZC_REQUIRE_NONNULL(module)) ||
          importedViews[index].modules().size() != importCount + 1) {
        continue;
      }
      ZC_REQUIRE(userRequester == zc::none);
      userRequester = index;
    }
    requester = ZC_REQUIRE_NONNULL(userRequester);
    ZC_REQUIRE(importedViews[requester].modules().size() == importCount + 1);
  }

  BorrowEvidenceBuildInput input() const {
    return BorrowEvidenceBuildInput{signatureFacts[requester], importedViews[requester],
                                    moduleInterfaces[requester], availableInterfaceSources.asPtr(),
                                    identities()};
  }

  const checker::CheckerIdentityAuthority& identities() const {
    return ZC_REQUIRE_NONNULL(checkerIdentityAuthority);
  }

  BorrowEvidenceCandidate candidate() const {
    auto result = BorrowEvidenceBuilder::build(input());
    ZC_REQUIRE(result.is<BorrowEvidenceCandidate>());
    return zc::mv(result.get<BorrowEvidenceCandidate>());
  }

  VerifiedBorrowEvidence evidence() const {
    auto result = BorrowEvidenceVerifier::verify(candidate(), input());
    ZC_REQUIRE(result.is<VerifiedBorrowEvidence>());
    return zc::mv(result.get<VerifiedBorrowEvidence>());
  }

  ModuleInterfaceBuildResult rebuildModuleInterface(
      const checker::CheckerIdentityAuthority& authority) const {
    ZC_IF_SOME(bound, identities().boundModule(signatureFactModules[requester])) {
      ZC_IF_SOME(policies, markerPolicies) {
        ZC_IF_SOME(semanticTypes, session.getSemanticTypeStore()) {
          auto admission = ownership::SurfaceAdmissionBuilder::admit(bound.retain());
          ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
          auto admitted = zc::mv(admission).get<ownership::AdmittedBoundModule>();
          return ModuleInterfaceVerifier::build(ModuleInterfaceBuildInput{
              admitted, signatureFacts[requester], importedViews[requester], policies,
              moduleInterfaces[requester].borrowSurface().clone(), semanticTypes, authority});
        }
      }
    }
    ZC_UNREACHABLE
  }

  ModuleInterfaceBuildResult rebuildWithForeignBorrowSurface() const {
    for (size_t index = 0; index < moduleInterfaces.size(); ++index) {
      if (index == requester) continue;
      ZC_IF_SOME(bound, identities().boundModule(signatureFactModules[requester])) {
        ZC_IF_SOME(policies, markerPolicies) {
          ZC_IF_SOME(semanticTypes, session.getSemanticTypeStore()) {
            auto admission = ownership::SurfaceAdmissionBuilder::admit(bound.retain());
            ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
            auto admitted = zc::mv(admission).get<ownership::AdmittedBoundModule>();
            return ModuleInterfaceVerifier::build(ModuleInterfaceBuildInput{
                admitted, signatureFacts[requester], importedViews[requester], policies,
                moduleInterfaces[index].borrowSurface().clone(), semanticTypes, identities()});
          }
        }
      }
    }
    ZC_UNREACHABLE
  }

  size_t publishedBindingCount() const {
    return moduleInterfaces[requester].visibleBindings().size() +
           moduleInterfaces[requester].exportedBindings().size();
  }

  bool retainsRequesterBoundModule() const {
    auto retained = moduleInterfaces[requester].retainBoundModule();
    return retained.module() == signatureFactModules[requester];
  }

  bool hasPublishedMarkerPolicyRevision() const {
    return moduleInterfaces[requester].markerPolicyRegistryRevision().digest().bytes().size() == 32;
  }

  bool swapsPublishedInterfaces() {
    ZC_REQUIRE(moduleInterfaces.size() >= 2);
    auto first = zc::mv(moduleInterfaces[0]);
    moduleInterfaces[0] = zc::mv(moduleInterfaces[1]);
    moduleInterfaces[1] = zc::mv(first);
    return moduleInterfaces[0].module() != moduleInterfaces[1].module();
  }

private:
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
  zc::Maybe<checker::CheckerIdentityAuthority> checkerIdentityAuthority;
  zc::Maybe<checker::signature::VerifiedMarkerShapeInventory> markerShapes;
  zc::Maybe<checker::signature::VerifiedMarkerPolicyRegistry> markerPolicies;
  zc::Vector<checker::signature::VerifiedSignatureFacts> signatureFacts;
  zc::Vector<identity::ModuleId> signatureFactModules;
  zc::Vector<checker::cross_module::ImportedSignatureView> importedViews;
  zc::Vector<VerifiedModuleInterface> moduleInterfaces;
  zc::Vector<VerifiedInterfaceSource> availableInterfaceSources;
  size_t requester = 0;
};

class RepositoryEvidenceFixture final {
public:
  RepositoryEvidenceFixture() : session(contextFactory, languageOptions, compilerOptions) {
    auto registry = targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        compilationRequest(registry, 2), verifiedTargetSelection(registry),
        verifiedTargetSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), 0, 2), resolvedSnapshots(0, 2));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    driver::core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 3);
    for (const auto& root : roots) { ZC_REQUIRE(session.addVerifiedPackageRoot(root) != zc::none); }
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_REQUIRE(session.checkSources());
    ZC_REQUIRE(!session.hasDiagnosticErrors());
    ZC_REQUIRE(session.getVerifiedSignatureFacts().size() == 3);
    ZC_REQUIRE(session.getImportedSignatureViews().size() == 3);
    ZC_REQUIRE(session.getVerifiedModuleInterfaces().size() == 3);
    for (const auto& interface : session.getVerifiedModuleInterfaces()) {
      availableInterfaceSources.add(VerifiedInterfaceSource{interface});
    }
    checkerIdentityAuthority = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(checkerIdentityAuthority != zc::none);
  }

  BorrowEvidenceBuildInput input(size_t index = 0) const {
    ZC_REQUIRE(index < session.getVerifiedSignatureFacts().size());
    return BorrowEvidenceBuildInput{session.getVerifiedSignatureFacts()[index],
                                    session.getImportedSignatureViews()[index],
                                    session.getVerifiedModuleInterfaces()[index],
                                    availableInterfaceSources.asPtr(), identities()};
  }

  const checker::CheckerIdentityAuthority& identities() const {
    return ZC_REQUIRE_NONNULL(checkerIdentityAuthority);
  }

  VerifiedBorrowEvidence evidence(size_t index = 0) const {
    ZC_REQUIRE(index < session.getVerifiedHirModules().size());
    auto repository = session.getBorrowEvidenceRepository();
    ZC_REQUIRE(repository != zc::none);
    ZC_IF_SOME(value, repository) {
      const auto capability = value.capability();
      auto result = capability.lookup(session.getVerifiedHirModules()[index].borrowEvidenceLease());
      ZC_REQUIRE(result.isResolved());
      return result.evidence().clone();
    }
    ZC_UNREACHABLE
  }

  identity::RegistryBrand substitutionBrand() const {
    return checkedFacts().substitutionStore().issuer();
  }

  identity::RegistryBrand witnessBrand() const { return checkedFacts().witnessStore().issuer(); }

  identity::SemanticContextBrand context() const noexcept {
    return session.getSemanticContextBrand();
  }

  size_t evidenceCount() const noexcept { return session.getVerifiedSignatureFacts().size(); }

private:
  const checker::checked::VerifiedCheckedFacts& checkedFacts() const {
    auto repository = session.getCheckedFactsRepository();
    ZC_REQUIRE(repository != zc::none);
    const auto leases = session.getCheckedEvidenceLeases();
    ZC_REQUIRE(leases.size() == 3);
    ZC_IF_SOME(value, repository) {
      auto facts = value.lookup(leases[0]);
      ZC_IF_SOME(result, facts) { return result; }
    }
    ZC_FAIL_REQUIRE("missing checked facts for borrow-evidence repository fixture");
  }

  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
  zc::Maybe<checker::CheckerIdentityAuthority> checkerIdentityAuthority;
  zc::Vector<VerifiedInterfaceSource> availableInterfaceSources;
};

const BorrowEvidenceInvariantFact& rejected(const BorrowEvidenceVerificationResult& result) {
  ZC_REQUIRE(result.is<BorrowEvidenceInvariantRejected>());
  const auto& rejection = result.get<BorrowEvidenceInvariantRejected>();
  ZC_REQUIRE(rejection.failures.size() != 0);
  return rejection.failures[0];
}

}  // namespace

ZC_TEST("BorrowEvidenceRevision reproduces the normative 173-byte empty oracle") {
  const uint8_t module[] = {0xa1};
  const zc::ArrayPtr<const LocalBorrowSummaryRevisionFrame> noSummaries;
  const zc::ArrayPtr<const ImportedBorrowRevisionFrame> noImports;
  auto encoded = BorrowEvidenceCanonicalCodec::encodeFramed(
      repeatedDigest(0x00), module, repeatedDigest(0x22), noSummaries, repeatedDigest(0x33),
      repeatedDigest(0x44), noImports);
  ZC_REQUIRE(encoded != zc::none);
  ZC_IF_SOME(bytes, encoded) { ZC_EXPECT(bytes.size() == 173); }
  auto revision = BorrowEvidenceRevision::computeFramed(
      repeatedDigest(0x00), module, repeatedDigest(0x22), noSummaries, repeatedDigest(0x33),
      repeatedDigest(0x44), noImports);
  ZC_REQUIRE(revision != zc::none);
  ZC_IF_SOME(value, revision) {
    ZC_EXPECT(zc::encodeHex(value.digest().bytes()) ==
              "82563cc1e964ee20cc8b2db144bce5b5a21a1728471cbc592ab0fca8f337aea6"_zc);
  }
}

ZC_TEST("BorrowEvidenceCanonicalCodec orders summaries by expanded callable key") {
  const uint8_t module[] = {0xa1};
  const uint8_t shorterKey[] = {0x02};
  const uint8_t longerKey[] = {0x01, 0xff};
  const uint8_t recordForShorter[] = {0x00};
  const uint8_t recordForLonger[] = {0xff};
  const zc::ArrayPtr<const ImportedBorrowRevisionFrame> noImports;

  const LocalBorrowSummaryRevisionFrame keyOrdered[] = {
      {longerKey, recordForLonger},
      {shorterKey, recordForShorter},
  };
  auto accepted = BorrowEvidenceCanonicalCodec::encodeFramed(
      repeatedDigest(0x00), module, repeatedDigest(0x22), keyOrdered, repeatedDigest(0x33),
      repeatedDigest(0x44), noImports);
  ZC_EXPECT(accepted != zc::none);
  ZC_IF_SOME(bytes, accepted) { ZC_EXPECT(bytes.size() == 191); }

  const LocalBorrowSummaryRevisionFrame recordOrdered[] = {
      {shorterKey, recordForShorter},
      {longerKey, recordForLonger},
  };
  auto rejected = BorrowEvidenceCanonicalCodec::encodeFramed(
      repeatedDigest(0x00), module, repeatedDigest(0x22), recordOrdered, repeatedDigest(0x33),
      repeatedDigest(0x44), noImports);
  ZC_EXPECT(rejected == zc::none);
}

ZC_TEST("BorrowEvidenceCanonicalCodec rejects an empty imported module key") {
  const uint8_t module[] = {0xa1};
  const zc::ArrayPtr<const LocalBorrowSummaryRevisionFrame> noSummaries;
  const ImportedBorrowRevisionFrame emptyKeyImport[] = {
      {zc::ArrayPtr<const uint8_t>(), repeatedDigest(0x33), repeatedDigest(0x44)},
  };
  auto rejected = BorrowEvidenceCanonicalCodec::encodeFramed(
      repeatedDigest(0x00), module, repeatedDigest(0x22), noSummaries, repeatedDigest(0x33),
      repeatedDigest(0x44), emptyKeyImport);
  ZC_EXPECT(rejected == zc::none);
}

ZC_TEST("BorrowEvidenceVerifier accepts exact local and imported inventories") {
  for (uint32_t importCount = 0; importCount <= 2; ++importCount) {
    BorrowEvidenceFixture fixture(importCount);
    auto candidate = fixture.candidate();
    ZC_EXPECT(candidate.localSummaries.size() == 0);
    ZC_EXPECT(candidate.importedSurfaces.size() == importCount + 1);
    auto result = BorrowEvidenceVerifier::verify(zc::mv(candidate), fixture.input());
    ZC_REQUIRE(result.is<VerifiedBorrowEvidence>());
    const auto& evidence = result.get<VerifiedBorrowEvidence>();
    ZC_EXPECT(evidence.localSummaries().size() == 0);
    ZC_EXPECT(evidence.importedSurfaces().size() == importCount + 1);
  }
}

ZC_TEST("BorrowEvidenceBuilder rejects a foreign retained identity authority") {
  BorrowEvidenceFixture fixture;
  BorrowEvidenceFixture foreignFixture;
  const auto input = fixture.input();
  auto result = BorrowEvidenceBuilder::build(BorrowEvidenceBuildInput{
      input.localSignatureFacts, input.importedSignatures, input.ownInterface,
      input.availableInterfaces, foreignFixture.identities()});
  ZC_REQUIRE(result.is<BorrowEvidenceInvariantRejected>());
  const auto& rejection = result.get<BorrowEvidenceInvariantRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].kind == ir::IrFailureKind::InputRevisionMismatch);

  auto interfaceResult = fixture.rebuildModuleInterface(foreignFixture.identities());
  ZC_REQUIRE(interfaceResult.is<ModuleInterfaceInvariantRejected>());
  const auto& interfaceRejection = interfaceResult.get<ModuleInterfaceInvariantRejected>();
  ZC_REQUIRE(interfaceRejection.failures.size() == 1);
  ZC_EXPECT(interfaceRejection.failures[0].kind == ModuleInterfaceInvariantKind::InputMismatch);
  ZC_EXPECT(interfaceRejection.failures[0].stage == ModuleInterfaceInvariantStage::Input);

  auto surfaceResult = fixture.rebuildWithForeignBorrowSurface();
  ZC_REQUIRE(surfaceResult.is<ModuleInterfaceInvariantRejected>());
  const auto& surfaceRejection = surfaceResult.get<ModuleInterfaceInvariantRejected>();
  ZC_REQUIRE(surfaceRejection.failures.size() == 1);
  ZC_EXPECT(surfaceRejection.failures[0].kind == ModuleInterfaceInvariantKind::InputMismatch);
  ZC_EXPECT(surfaceRejection.failures[0].stage == ModuleInterfaceInvariantStage::Input);
  ZC_EXPECT(fixture.publishedBindingCount() != 0);
  ZC_EXPECT(fixture.retainsRequesterBoundModule());
  ZC_EXPECT(fixture.hasPublishedMarkerPolicyRevision());
  ZC_EXPECT(fixture.swapsPublishedInterfaces());
}

ZC_TEST("BorrowEvidenceVerifier rejects missing or duplicate inventory members") {
  BorrowEvidenceFixture fixture;

  auto missing = fixture.candidate();
  missing.importedSurfaces.removeLast();
  auto missingResult = BorrowEvidenceVerifier::verify(zc::mv(missing), fixture.input());
  ZC_EXPECT(rejected(missingResult).kind == ir::IrFailureKind::MissingRequiredFact);
  ZC_EXPECT(missingResult.get<BorrowEvidenceInvariantRejected>().failures.size() == 1);

  auto missingBoth = fixture.candidate();
  missingBoth.importedSurfaces.removeLast();
  missingBoth.importedSurfaces.removeLast();
  auto missingBothResult = BorrowEvidenceVerifier::verify(zc::mv(missingBoth), fixture.input());
  ZC_EXPECT(rejected(missingBothResult).kind == ir::IrFailureKind::MissingRequiredFact);
  ZC_EXPECT(missingBothResult.get<BorrowEvidenceInvariantRejected>().failures.size() == 2);

  BorrowEvidenceFixture foreignFixture;
  auto foreign = foreignFixture.candidate();
  auto replaced = fixture.candidate();
  replaced.importedSurfaces[0].module = foreign.module;
  replaced.importedSurfaces[1].module = foreign.importedSurfaces[0].module;
  auto replacedResult = BorrowEvidenceVerifier::verify(zc::mv(replaced), fixture.input());
  ZC_EXPECT(rejected(replacedResult).kind == ir::IrFailureKind::MissingRequiredFact);
  ZC_EXPECT(replacedResult.get<BorrowEvidenceInvariantRejected>().failures.size() == 2);

  auto additionalBoth = fixture.candidate();
  additionalBoth.importedSurfaces.add(ImportedBorrowSurfaceCandidate{
      foreign.module, additionalBoth.importedSurfaces[0].surface.clone()});
  additionalBoth.importedSurfaces.add(ImportedBorrowSurfaceCandidate{
      foreign.importedSurfaces[0].module, additionalBoth.importedSurfaces[1].surface.clone()});
  auto additionalBothResult =
      BorrowEvidenceVerifier::verify(zc::mv(additionalBoth), fixture.input());
  ZC_EXPECT(rejected(additionalBothResult).kind == ir::IrFailureKind::AdditionalFact);
  ZC_EXPECT(additionalBothResult.get<BorrowEvidenceInvariantRejected>().failures.size() == 2);

  auto duplicate = fixture.candidate();
  duplicate.importedSurfaces.add(ImportedBorrowSurfaceCandidate{
      duplicate.importedSurfaces[0].module, duplicate.importedSurfaces[0].surface.clone()});
  auto duplicateResult = BorrowEvidenceVerifier::verify(zc::mv(duplicate), fixture.input());
  ZC_EXPECT(rejected(duplicateResult).kind == ir::IrFailureKind::AdditionalFact);

  auto duplicateBoth = fixture.candidate();
  duplicateBoth.importedSurfaces.add(ImportedBorrowSurfaceCandidate{
      duplicateBoth.importedSurfaces[0].module, duplicateBoth.importedSurfaces[0].surface.clone()});
  duplicateBoth.importedSurfaces.add(ImportedBorrowSurfaceCandidate{
      duplicateBoth.importedSurfaces[1].module, duplicateBoth.importedSurfaces[1].surface.clone()});
  auto duplicateBothResult = BorrowEvidenceVerifier::verify(zc::mv(duplicateBoth), fixture.input());
  ZC_EXPECT(rejected(duplicateBothResult).kind == ir::IrFailureKind::AdditionalFact);
  ZC_EXPECT(duplicateBothResult.get<BorrowEvidenceInvariantRejected>().failures.size() == 2);
}

ZC_TEST("BorrowEvidenceVerifier rejects stale revisions and mismatched embedded surfaces") {
  BorrowEvidenceFixture fixture;

  auto stale = fixture.candidate();
  stale.ownInterfaceRevision = stale.importedSurfaces[0].surface.interfaceRevision();
  auto staleResult = BorrowEvidenceVerifier::verify(zc::mv(stale), fixture.input());
  ZC_EXPECT(rejected(staleResult).kind == ir::IrFailureKind::InputRevisionMismatch);

  auto mismatchedKey = fixture.candidate();
  mismatchedKey.importedSurfaces[0].surface = ImportedBorrowSurface(
      mismatchedKey.module, mismatchedKey.importedSurfaces[0].surface.interfaceRevision(),
      mismatchedKey.importedSurfaces[0].surface.surface().clone());
  auto mismatchedKeyResult = BorrowEvidenceVerifier::verify(zc::mv(mismatchedKey), fixture.input());
  ZC_EXPECT(rejected(mismatchedKeyResult).kind == ir::IrFailureKind::InvalidFact);

  auto mismatchedSurface = fixture.candidate();
  const auto& ownInterface = fixture.input().ownInterface;
  mismatchedSurface.importedSurfaces[0].surface =
      ImportedBorrowSurface(mismatchedSurface.importedSurfaces[0].module,
                            mismatchedSurface.importedSurfaces[0].surface.interfaceRevision(),
                            ownInterface.borrowSurface().clone());
  auto mismatchedSurfaceResult =
      BorrowEvidenceVerifier::verify(zc::mv(mismatchedSurface), fixture.input());
  ZC_EXPECT(rejected(mismatchedSurfaceResult).kind == ir::IrFailureKind::InvalidFact);
}

ZC_TEST("BorrowEvidenceRepository rejects duplicate foreign and swapped leases") {
  RepositoryEvidenceFixture fixture;
  ZC_REQUIRE(fixture.evidenceCount() == 3);
  size_t smallest = 0;
  size_t largest = 0;
  for (size_t index = 1; index < fixture.evidenceCount(); ++index) {
    const auto module = fixture.input(index).localSignatureFacts.module();
    if (expandedModuleLess(module, fixture.input(smallest).localSignatureFacts.module(),
                           fixture.identities())) {
      smallest = index;
    }
    if (expandedModuleLess(fixture.input(largest).localSignatureFacts.module(), module,
                           fixture.identities())) {
      largest = index;
    }
  }
  ZC_REQUIRE(smallest != largest);
  size_t remaining = 0;
  while (remaining == smallest || remaining == largest) ++remaining;
  ZC_REQUIRE(remaining < fixture.evidenceCount());

  auto firstRepository =
      BorrowEvidenceRepository::create(fixture.context(), fixture.substitutionBrand(), 2);
  auto secondRepository =
      BorrowEvidenceRepository::create(fixture.context(), fixture.witnessBrand(), 2);
  ZC_REQUIRE(firstRepository != zc::none);
  ZC_REQUIRE(secondRepository != zc::none);

  ZC_IF_SOME(first, firstRepository) {
    auto adopted = first.adopt(fixture.evidence(largest), fixture.identities());
    ZC_REQUIRE(adopted.is<VerifiedBorrowEvidenceLease>());
    const auto& lease = adopted.get<VerifiedBorrowEvidenceLease>();
    const auto firstCapability = first.capability();
    auto retainedLookup = firstCapability.lookup(lease);
    ZC_REQUIRE(retainedLookup.isResolved());
    const auto& retained = retainedLookup.evidence();
    const auto retainedModule = retained.module();
    const auto retainedRevision = retained.revision();

    auto insertedBefore = first.adopt(fixture.evidence(smallest), fixture.identities());
    ZC_REQUIRE(insertedBefore.is<VerifiedBorrowEvidenceLease>());
    ZC_EXPECT(retained.module() == retainedModule);
    ZC_EXPECT(retained.revision().digest() == retainedRevision.digest());
    ZC_EXPECT(firstCapability.lookup(lease).isResolved());

    auto reissued = first.lease(lease.key().module, lease.key().revision);
    ZC_REQUIRE(reissued != zc::none);
    ZC_IF_SOME(value, reissued) { ZC_EXPECT(firstCapability.lookup(value).isResolved()); }
    ZC_IF_SOME(second, secondRepository) {
      const auto secondCapability = second.capability();
      auto swapped = secondCapability.lookup(lease);
      ZC_EXPECT(!swapped.isResolved());
      ZC_EXPECT(swapped.rejectionKind() == ir::IrFailureKind::InvalidFact);

      ZC_EXPECT(!secondCapability.lookup(lease).isResolved());
    }

    auto duplicate = first.adopt(fixture.evidence(largest), fixture.identities());
    ZC_REQUIRE(duplicate.is<BorrowEvidenceRepositoryRejected>());
    ZC_EXPECT(duplicate.get<BorrowEvidenceRepositoryRejected>().kind ==
              ir::IrFailureKind::AdditionalFact);

    auto overCapacity = first.adopt(fixture.evidence(remaining), fixture.identities());
    ZC_REQUIRE(overCapacity.is<BorrowEvidenceRepositoryRejected>());
    ZC_EXPECT(overCapacity.get<BorrowEvidenceRepositoryRejected>().kind ==
              ir::IrFailureKind::AdditionalFact);

    RepositoryEvidenceFixture foreignFixture;
    auto foreignRepository = BorrowEvidenceRepository::create(
        foreignFixture.context(), foreignFixture.substitutionBrand(), 1);
    ZC_REQUIRE(foreignRepository != zc::none);
    ZC_IF_SOME(foreign, foreignRepository) {
      const auto foreignCapability = foreign.capability();
      auto rejectedLease = foreignCapability.lookup(lease);
      ZC_EXPECT(!rejectedLease.isResolved());
      ZC_EXPECT(rejectedLease.rejectionKind() == ir::IrFailureKind::InvalidFact);
    }
  }
}

ZC_TEST("BorrowEvidenceRepository invalidates retained capabilities before teardown") {
  RepositoryEvidenceFixture fixture;
  zc::Maybe<BorrowEvidenceRepositoryCapability> retainedCapability;
  zc::Maybe<VerifiedBorrowEvidenceLease> retainedLease;

  {
    auto repository =
        BorrowEvidenceRepository::create(fixture.context(), fixture.substitutionBrand(), 1);
    ZC_REQUIRE(repository != zc::none);
    ZC_IF_SOME(value, repository) {
      auto adopted = value.adopt(fixture.evidence(), fixture.identities());
      ZC_REQUIRE(adopted.is<VerifiedBorrowEvidenceLease>());
      retainedLease = zc::mv(adopted).get<VerifiedBorrowEvidenceLease>();
      retainedCapability = value.capability();
      ZC_IF_SOME(lease, retainedLease) {
        ZC_REQUIRE(ZC_REQUIRE_NONNULL(retainedCapability).lookup(lease).isResolved());
      }
    }
  }

  ZC_REQUIRE(retainedCapability != zc::none);
  ZC_REQUIRE(retainedLease != zc::none);
  ZC_IF_SOME(capability, retainedCapability) {
    ZC_IF_SOME(lease, retainedLease) {
      const auto result = capability.lookup(lease);
      ZC_EXPECT(!result.isResolved());
      ZC_EXPECT(result.rejectionKind() == ir::IrFailureKind::InputRevisionMismatch);
    }
  }
}

ZC_TEST("BorrowEvidenceRepository capabilities survive repository relocation") {
  RepositoryEvidenceFixture fixture;
  auto repository =
      BorrowEvidenceRepository::create(fixture.context(), fixture.substitutionBrand(), 1);
  ZC_REQUIRE(repository != zc::none);
  ZC_IF_SOME(value, repository) {
    auto adopted = value.adopt(fixture.evidence(), fixture.identities());
    ZC_REQUIRE(adopted.is<VerifiedBorrowEvidenceLease>());
    auto capability = value.capability();
    const auto& lease = adopted.get<VerifiedBorrowEvidenceLease>();
    ZC_REQUIRE(capability.lookup(lease).isResolved());

    auto relocated = zc::mv(value);
    ZC_EXPECT(capability.lookup(lease).isResolved());

    const auto freshCapability = relocated.capability();
    ZC_EXPECT(freshCapability.lookup(lease).isResolved());
  }
}

}  // namespace zomlang::compiler::interface::borrow_evidence
