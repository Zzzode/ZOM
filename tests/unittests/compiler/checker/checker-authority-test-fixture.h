// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::tests::checker_fixture {
namespace package = ::zomlang::compiler::package;

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid checker-authority fixture scalar");
}

inline identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid checker-authority fixture feature set");
}

inline identity::CanonicalPackageSource packageSource() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  return identity::CanonicalPackageSource::localPath(
      identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(segments)));
}

inline identity::PackageBaseKey packageBase() {
  return identity::PackageBaseKey::from(packageSource(), scalar<identity::PackageName>("app"_zc),
                                        scalar<identity::ResolvedVersion>("1.0.0"_zc));
}

inline identity::PackageKey packageKey() {
  return identity::PackageKey::from(packageSource(), scalar<identity::PackageName>("app"_zc),
                                    scalar<identity::ResolvedVersion>("1.0.0"_zc), emptyFeatures());
}

inline identity::CanonicalRelativePath mainPath() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(scalar<identity::CanonicalPathSegment>("src"_zc));
  segments.add(scalar<identity::CanonicalPathSegment>("main.zom"_zc));
  return identity::CanonicalRelativePath::from(zc::mv(segments));
}

inline identity::CanonicalTargetSpecificationKey targetProjection() {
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
  ZC_FAIL_REQUIRE("invalid checker-authority fixture target projection");
}

inline target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid checker-authority fixture target profile name");
}

inline target::TargetRegistrySnapshot targetRegistry() {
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
  ZC_FAIL_REQUIRE("invalid checker-authority fixture target registry");
}

inline target::RegisteredTargetSelection targetSelection(
    const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid checker-authority fixture target selection");
}

inline target::VerifiedTargetSelection verifiedTargetSelection(
    const target::TargetRegistrySnapshot& registry) {
  auto result = registry.verify(targetSelection(registry));
  ZC_REQUIRE(result.is<target::VerifiedTargetSelection>());
  return zc::mv(result.get<target::VerifiedTargetSelection>());
}

inline package::VerifiedPackageCompilationRequest compilationRequest(
    const target::TargetRegistrySnapshot& registry) {
  zc::Vector<package::VerifiedCompilationRoot> roots;
  roots.add(package::VerifiedCompilationRoot::from(packageKey(), identity::CrateTargetKind::Binary,
                                                   scalar<identity::TargetName>("app"_zc), 2026,
                                                   false, mainPath()));
  auto result = package::VerifiedPackageCompilationRequest::from(
      zc::mv(roots), targetSelection(registry), targetSelection(registry),
      package::SelectedLanguageOptions{}, package::PackageLockMode::PreferLocked);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid checker-authority fixture compilation request");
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

inline package::DigestVerifiedSourceSnapshot sourceSnapshot(zc::StringPtr sourceText,
                                                            zc::StringPtr childText = {}) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(sourceText);
  if (childText.size() != 0) {
    sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
        ->writeAll(childText);
  }
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

inline package::ResolutionOutput resolution(zc::MemoryResource& resource,
                                            zc::StringPtr sourceText) {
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

inline zc::Vector<package::ResolvedPackageSourceSnapshot> resolvedSnapshots(
    zc::StringPtr sourceText, zc::StringPtr childText = {}) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      packageBase(), sourceSnapshot(sourceText, childText)));
  return snapshots;
}

class CheckerAuthoritySession final {
public:
  explicit CheckerAuthoritySession(zc::StringPtr sourceText)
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

    authority = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(authority != zc::none);
    for (const auto& candidate : identityAuthority().modules()) {
      auto crate = identityAuthority().crate(candidate.crate());
      ZC_REQUIRE(crate != zc::none);
      if (ZC_REQUIRE_NONNULL(crate).key().unit().kind() !=
          identity::CompilationUnitKind::UserPackage) {
        continue;
      }
      ZC_REQUIRE(userModule == identity::ModuleId());
      userModule = candidate.module();
      auto source = identityAuthority().sourceFile(candidate.sourceFile());
      ZC_REQUIRE(source != zc::none);
      ZC_IF_SOME(value, source) {
        sourceKey = zc::heap<identity::SourceFileKey>(value.key().clone());
      }
      for (const auto& definition : candidate.definitions().definitions()) {
        if (definition.record.name() == "RecoveryOwner"_zc) {
          ZC_REQUIRE(ownerDefinition == identity::DefId());
          ownerDefinition = definition.definition;
        }
      }
    }
    ZC_REQUIRE(userModule != identity::ModuleId());
    ZC_REQUIRE(sourceKey.get() != nullptr);
    ZC_REQUIRE(ownerDefinition != identity::DefId());
  }

  const checker::CheckerIdentityAuthority& identityAuthority() const {
    ZC_IF_SOME(value, authority) { return value; }
    ZC_UNREACHABLE
  }

  const identity::RegistryBrandIssuer& brands() const {
    auto issuer = session.getFactStoreBrandIssuer();
    ZC_REQUIRE(issuer != zc::none);
    ZC_IF_SOME(value, issuer) { return value; }
    ZC_UNREACHABLE
  }

  identity::SemanticContextBrand semanticContext() const noexcept {
    return session.getSemanticContextBrand();
  }

  identity::DefId owner() const noexcept { return ownerDefinition; }

  identity::ModuleId module() const noexcept { return userModule; }

  const checker::CheckerBoundModuleView& boundModule() const {
    auto bound = identityAuthority().boundModule(module());
    ZC_REQUIRE(bound != zc::none);
    ZC_IF_SOME(value, bound) { return value; }
    ZC_UNREACHABLE
  }

  const identity::SourceFileKey& source() const {
    ZC_REQUIRE(sourceKey.get() != nullptr);
    return *sourceKey;
  }

  identity::SourceSpan span(uint64_t start, uint64_t end) const {
    auto snapshot = identity::ImmutableSourceSnapshot::from(source().clone(),
                                                            zc::heapArray<uint8_t>(8, uint8_t{0}));
    ZC_REQUIRE(snapshot != zc::none);
    ZC_IF_SOME(value, snapshot) {
      auto result = value.span(start, end);
      ZC_IF_SOME(admitted, result) { return zc::mv(admitted); }
    }
    ZC_FAIL_REQUIRE("invalid checker-authority fixture source span");
  }

  type::SemanticTypeStore& semanticTypes() const {
    auto store = session.getSemanticTypeStore();
    ZC_REQUIRE(store != zc::none);
    ZC_IF_SOME(value, store) { return const_cast<type::SemanticTypeStore&>(value); }
    ZC_UNREACHABLE
  }

private:
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
  zc::Maybe<checker::CheckerIdentityAuthority> authority;
  zc::Own<identity::SourceFileKey> sourceKey;
  identity::ModuleId userModule;
  identity::DefId ownerDefinition;
};

}  // namespace zomlang::compiler::tests::checker_fixture
