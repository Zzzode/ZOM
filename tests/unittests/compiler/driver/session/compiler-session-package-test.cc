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
// See the License for the specific language governing permissions and limitations under
// the License.

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/hir/hir-module.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/ir/diagnostics/ir-capability-failure-projector.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/ownership/facts/region-membership.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/package/trusted-runtime-manifest.h"
#include "compiler/source/manager.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/mir/built-mir-test-access.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::driver {
namespace {

const diagnostics::DiagnosticPolicyResult& finalizedDiagnostics(CompilerSession& session) {
  ZC_REQUIRE(session.finalizeDiagnostics());
  return ZC_REQUIRE_NONNULL(session.getDiagnostics());
}

size_t diagnosticCount(CompilerSession& session, diagnostics::DiagID id) {
  size_t count = 0;
  for (const auto& diagnostic : finalizedDiagnostics(session).authoritative().diagnostics()) {
    if (diagnostic.code() == id) { ++count; }
  }
  return count;
}

bool allPrimaryLocationsResolve(CompilerSession& session) {
  for (const auto& diagnostic : finalizedDiagnostics(session).authoritative().diagnostics()) {
    if (session.resolve(diagnostic.primary()) == zc::none) { return false; }
  }
  return true;
}

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid package-session scalar fixture");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("empty package-session feature set was rejected");
}

identity::CanonicalPackageSource source() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  return identity::CanonicalPackageSource::localPath(
      identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(segments)));
}

identity::CanonicalPackageSource dependencySource(uint32_t parents, zc::StringPtr segment) {
  zc::Vector<identity::CanonicalPathSegment> segments;
  if (segment.size() != 0) { segments.add(scalar<identity::CanonicalPathSegment>(segment)); }
  return identity::CanonicalPackageSource::localPath(
      identity::CanonicalWorkspaceRelativePath::from(parents, zc::mv(segments)));
}

identity::PackageBaseKey packageBase(zc::StringPtr name) {
  return identity::PackageBaseKey::from(source(), scalar<identity::PackageName>(name),
                                        scalar<identity::ResolvedVersion>("1.0.0"_zc));
}

identity::PackageBaseKey dependencyBase(zc::StringPtr name, uint32_t parents,
                                        zc::StringPtr segment) {
  return identity::PackageBaseKey::from(dependencySource(parents, segment),
                                        scalar<identity::PackageName>(name),
                                        scalar<identity::ResolvedVersion>("1.0.0"_zc));
}

identity::PackageKey packageKey(zc::StringPtr name) {
  return identity::PackageKey::from(source(), scalar<identity::PackageName>(name),
                                    scalar<identity::ResolvedVersion>("1.0.0"_zc), emptyFeatures());
}

identity::CanonicalTargetSpecificationKey projection(zc::StringPtr abiProfile = "zom"_zc) {
  zc::Vector<identity::TargetFeatureName> features;
  auto sorted = identity::SortedTargetFeatureSet::from(zc::mv(features));
  ZC_REQUIRE(sorted != zc::none);
  ZC_IF_SOME(values, sorted) {
    auto result = identity::CanonicalTargetSpecificationKey::from(
        scalar<identity::TargetComponentName>("x86_64"_zc),
        scalar<identity::TargetComponentName>("zom"_zc),
        scalar<identity::TargetComponentName>("none"_zc),
        scalar<identity::TargetComponentName>("unknown"_zc),
        scalar<identity::TargetComponentName>(abiProfile), 64, identity::Endianness::Little,
        zc::mv(values));
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("package-session projection was rejected");
}

target::RegisteredTargetProfileName profileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("package-session profile name was rejected");
}

target::TargetRegistrySnapshot targetRegistry(
    zc::StringPtr abiProfile = "zom"_zc,
    target::BackendPanicStrategy panic = target::BackendPanicStrategy::Unwind) {
  zc::Vector<target::CanonicalTargetFeature> targetFeatures;
  auto targetSpec = target::CanonicalTargetSpec::from("x86_64-zom-none"_zc, "e-p:64:64"_zc,
                                                      "generic"_zc, zc::mv(targetFeatures),
                                                      abiProfile, panic, target::ObjectFormat::Elf);
  ZC_REQUIRE(targetSpec != zc::none);
  zc::Vector<identity::TargetFeatureName> semanticFeatures;
  zc::Vector<target::CanonicalTargetSpec> specifications;
  ZC_IF_SOME(value, targetSpec) { specifications.add(zc::mv(value)); }
  auto profile = target::RegisteredTargetProfileRecord::from(
      profileName(), projection(abiProfile), zc::mv(semanticFeatures), zc::mv(specifications));
  ZC_REQUIRE(profile != zc::none);
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  ZC_IF_SOME(value, profile) { profiles.add(zc::mv(value)); }
  auto registry = target::TargetRegistrySnapshot::from(profileName(), zc::mv(profiles));
  ZC_IF_SOME(value, registry) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("package-session target registry was rejected");
}

target::RegisteredTargetSelection selection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto selected = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, selected) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("package-session target selection failed");
}

target::VerifiedTargetSelection verifiedSelection(const target::TargetRegistrySnapshot& registry) {
  auto verified = registry.verify(selection(registry));
  ZC_REQUIRE(verified.is<target::VerifiedTargetSelection>());
  return zc::mv(verified.get<target::VerifiedTargetSelection>());
}

identity::CanonicalRelativePath path(zc::StringPtr first, zc::StringPtr second) {
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(scalar<identity::CanonicalPathSegment>(first));
  segments.add(scalar<identity::CanonicalPathSegment>(second));
  return identity::CanonicalRelativePath::from(zc::mv(segments));
}

package::VerifiedPackageCompilationRequest requestForKind(
    const target::TargetRegistrySnapshot& registry, zc::StringPtr packageName,
    identity::CrateTargetKind kind, zc::StringPtr targetName, bool requiresBuildScript = false) {
  zc::Vector<package::VerifiedCompilationRoot> roots;
  roots.add(package::VerifiedCompilationRoot::from(
      packageKey(packageName), kind, scalar<identity::TargetName>(targetName), 2026,
      requiresBuildScript, path("src"_zc, "main.zom"_zc)));
  auto result = package::VerifiedPackageCompilationRequest::from(
      zc::mv(roots), selection(registry), selection(registry), package::SelectedLanguageOptions{},
      package::PackageLockMode::PreferLocked);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("package-session request was rejected");
}

package::VerifiedPackageCompilationRequest requestForPackage(
    const target::TargetRegistrySnapshot& registry, zc::StringPtr packageName,
    bool requiresBuildScript = false) {
  return requestForKind(registry, packageName, identity::CrateTargetKind::Binary, packageName,
                        requiresBuildScript);
}

package::VerifiedPackageCompilationRequest request(const target::TargetRegistrySnapshot& registry,
                                                   bool requiresBuildScript = false) {
  return requestForPackage(registry, "app"_zc, requiresBuildScript);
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

package::DigestVerifiedSourceSnapshot snapshot(zc::StringPtr output = zc::StringPtr()) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  if (output.size() == 0) {
    sourceDirectory
        ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                   zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
        ->writeAll("let main = 0;"_zc);
    sourceDirectory->openFile(zc::Path({"src"_zc, "lib.zom"_zc}), zc::WriteMode::CREATE)
        ->writeAll("let library = 0;"_zc);
  } else {
    sourceDirectory
        ->openFile(zc::Path({"generated"_zc, "output_mod.zom"_zc}),
                   zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
        ->writeAll(output);
  }
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot packageSourceSnapshot(zc::StringPtr mainSource) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(mainSource);
  sourceDirectory->openFile(zc::Path({"src"_zc, "lib.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("let library = 0;"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot moduleCycleSnapshot(bool reexport) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::one;\nlet main = 0;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "one.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll(reexport ? "module one;\nexport app::two::{Item};\n"_zc
                          : "module one;\nimport app::two;\n"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "two.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module two;\nimport app::one;\n"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot moduleMultiCycleSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::one;\nimport app::two;\nlet main = 0;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "one.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module one;\nimport app::two;\nexport app::three::{Item};\n"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "two.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module two;\nimport app::one;\n"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "three.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module three;\nimport app::one;\nlet value = 1;\nexport { value };\n"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot crossModuleFieldSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(
          "import app::child::{Item, Kind};\n"
          "fn read(item: Item) -> i32 { return item.value; }\n"
          "fn kind() -> Kind { return Kind::Small; }\n"
          "fn main() -> i32 { return 0; }\n"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll(
          "module child;\n"
          "export struct Item { value: i32 }\n"
          "export enum Kind { Small, Large }\n"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot moduleTaskAnchorSnapshot(bool mutableInMain) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  const zc::StringPtr mainSource =
      mutableInMain
          ? "import app::child;\nmut counter: i32 = 1;\nfn main() -> i32 { return 0; }\n"_zc
          : "import app::child;\nfn main() -> i32 { let value = scope { let x: i32 = 1; x }; "
            "return value; }\n"_zc;
  const zc::StringPtr childSource =
      mutableInMain ? "module child;\nfn run() -> i32 { let value = scope { let x: i32 = 1; x }; "
                      "return value; }\n"_zc
                    : "module child;\nmut counter: i32 = 1;\n"_zc;
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(mainSource);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll(childSource);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot moduleSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::child;\nlet main = 0;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nlet value = 1;"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot twoModuleScalarSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::child;\nfn answer() -> i32 { return 42; }"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nfn childAnswer() -> i32 { return 7; }"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot twoModuleBindingSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(
          "import app::child::{child_value};\n"
          "let first: i32 = child_value;\n"
          "let second: i32 = first;\n"
          "let third: i32 = child_value;\n"
          "fn main() -> i32 { return second + third; }\n"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nlet child_value: i32 = 7;\nexport { child_value };\n"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot mutableLibrarySnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("let main = 0;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "lib.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("mut counter: i32 = 1;\n"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot definitionImportSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::child::{Item, Companion};\nlet main = 0;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nexport class Item {}\nexport class Companion {}"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot importedBehaviorImplementationSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::child::{Behavior};\nimpl Behavior for i32 { fn act() {} }"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nexport interface Behavior { fn act(); }"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot foreignMarkerSnapshot(zc::StringPtr mainSource) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(mainSource);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nexport interface Flag {}"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot moduleAliasSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::geometry;\nlet main = 0;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "geometry.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module geometry = app::child;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nexport class Point {}"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot coherenceFailureModuleSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(
          "import app::child::{Behavior};\nimport app::peer;\nimpl Behavior for i32 { fn act() -> i32 { return 0; } }"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nexport interface Behavior { fn act() -> i32; }"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "peer.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll(
          "module peer;\nimport app::child::{Behavior};\nimpl Behavior for i32 { fn act() -> i32 { return 0; } }"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot importedAssociatedTypeImplSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(
          "import app::child::{Behavior};\nstruct Handle { value: i32, }\nimpl Behavior for "
          "Handle { type Item = i32; }"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;\nexport interface Behavior { type Item; }"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

zc::Vector<package::ResolvedPackageSourceSnapshot> importedAssociatedTypeImplSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             importedAssociatedTypeImplSnapshot()));
  return snapshots;
}

package::DigestVerifiedSourceSnapshot atomicCheckerFailureModuleSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::child;\nlet value = typeof 123;"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("module child;"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot nestedModuleSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::area::child;\nlet main = 0;"_zc);
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "area"_zc, "child.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("module child;\nlet value = 1;"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot mismatchedModuleSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("module wrong;\nlet main = 0;"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot missingModuleSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import very::deeply::nested::module_part::path::name as mod;"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot generatedImportSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("import app::generated::output_mod;\nlet main = 0;"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::ResolutionOutput resolution(zc::MemoryResource& resource, zc::StringPtr packageName,
                                     bool requiresBuildScript = false) {
  auto verifiedSource = snapshot();
  package::ManifestParser parser;
  zc::Vector<identity::CanonicalRelativePath> files;
  if (requiresBuildScript) {
    files.add(path("tools"_zc, "build.zom"_zc));
    files.add(path("data"_zc, "input.txt"_zc));
  }
  auto inventory = package::PackageSourceInventory::from(zc::mv(files));
  ZC_REQUIRE(inventory != zc::none);
  package::NormalizedManifest normalized = [&]() {
    ZC_IF_SOME(sourceInventory, inventory) {
      zc::Vector<identity::CanonicalPathSegment> documentSegments;
      documentSegments.add(scalar<identity::CanonicalPathSegment>("Zom.toml"_zc));
      auto manifestText = zc::str(
          "[package]\nname = \"", packageName, "\"\nversion = \"1.0.0\"\nedition = \"2026\"\n",
          requiresBuildScript
              ? "\n[build]\npath = \"tools/build.zom\"\ninputs = [\"data/input.txt\"]\noutputs = [\"generated/output_mod.zom\"]\n"_zc
              : ""_zc);
      auto parsed = parser.parseWorkspaceManifest(
          identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(documentSegments)), manifestText,
          sourceInventory);
      ZC_REQUIRE(parsed.is<package::NormalizedManifest>());
      return zc::mv(parsed.get<package::NormalizedManifest>());
    }
    ZC_UNREACHABLE
  }();
  auto record = package::LocalPackageRecord::from(packageBase(packageName), zc::mv(normalized),
                                                  verifiedSource);
  ZC_REQUIRE(record != zc::none);
  zc::Vector<package::ResolverRelease> releases;
  ZC_IF_SOME(value, record) { releases.add(package::ResolverRelease::fromLocal(value)); }
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase(packageName), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

package::NormalizedManifest dependencyManifest(zc::StringPtr text) {
  package::ManifestParser parser;
  zc::Vector<identity::CanonicalRelativePath> files;
  files.add(path("src"_zc, "lib.zom"_zc));
  files.add(path("src"_zc, "main.zom"_zc));
  files.add(path("tools"_zc, "build.zom"_zc));
  files.add(path("data"_zc, "input.txt"_zc));
  auto inventory = package::PackageSourceInventory::from(zc::mv(files));
  ZC_REQUIRE(inventory != zc::none);
  ZC_IF_SOME(sourceInventory, inventory) {
    zc::Vector<identity::CanonicalPathSegment> documentSegments;
    documentSegments.add(scalar<identity::CanonicalPathSegment>("Zom.toml"_zc));
    auto parsed = parser.parseWorkspaceManifest(
        identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(documentSegments)), text,
        sourceInventory);
    ZC_REQUIRE(parsed.is<package::NormalizedManifest>());
    return zc::mv(parsed.get<package::NormalizedManifest>());
  }
  ZC_UNREACHABLE
}

package::ResolverRelease dependencyRelease(identity::PackageBaseKey&& base,
                                           zc::StringPtr manifestText) {
  auto sourceSnapshot = snapshot();
  auto record = package::LocalPackageRecord::from(zc::mv(base), dependencyManifest(manifestText),
                                                  sourceSnapshot);
  ZC_REQUIRE(record != zc::none);
  ZC_IF_SOME(value, record) { return package::ResolverRelease::fromLocal(value); }
  ZC_UNREACHABLE
}

package::ResolutionOutput namedDependencyResolution(zc::MemoryResource& resource,
                                                    zc::StringPtr dependencyName) {
  auto appManifest =
      zc::str(R"toml([package]
name = "app"
version = "1.0.0"
edition = "2026"

[lib]
path = "src/lib.zom"

[dependencies]
)toml",
              dependencyName, " = { path = \"../", dependencyName, "\", version = \"^1.0.0\" }\n");
  auto dependencyManifestText =
      zc::str("[package]\nname = \"", dependencyName,
              "\"\nversion = \"1.0.0\"\nedition = \"2026\"\n\n[lib]\npath = \"src/lib.zom\"\n");
  zc::Vector<package::ResolverRelease> releases;
  releases.add(dependencyRelease(packageBase("app"_zc), appManifest.asPtr()));
  releases.add(dependencyRelease(dependencyBase(dependencyName, 1, dependencyName),
                                 dependencyManifestText.asPtr()));
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase("app"_zc), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

package::ResolutionOutput dependencyResolution(zc::MemoryResource& resource) {
  return namedDependencyResolution(resource, "math"_zc);
}

package::ResolutionOutput developmentDependencyResolution(zc::MemoryResource& resource) {
  constexpr zc::StringPtr appManifest = R"toml([package]
name = "app"
version = "1.0.0"
edition = "2026"

[dev-dependencies]
math = { path = "../math", version = "^1.0.0" }
)toml"_zc;
  constexpr zc::StringPtr mathManifest = R"toml([package]
name = "math"
version = "1.0.0"
edition = "2026"

[lib]
path = "src/lib.zom"
)toml"_zc;
  zc::Vector<package::ResolverRelease> releases;
  releases.add(dependencyRelease(packageBase("app"_zc), appManifest));
  releases.add(dependencyRelease(dependencyBase("math"_zc, 1, "math"_zc), mathManifest));
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase("app"_zc), emptyFeatures(), false, true));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

package::ResolutionOutput buildDependencyResolution(zc::MemoryResource& resource) {
  constexpr zc::StringPtr appManifest = R"toml([package]
name = "app"
version = "1.0.0"
edition = "2026"

[build-dependencies]
tool = { path = "../tool", version = "^1.0.0" }
)toml"_zc;
  constexpr zc::StringPtr toolManifest = R"toml([package]
name = "tool"
version = "1.0.0"
edition = "2026"

[lib]
path = "src/lib.zom"
)toml"_zc;
  zc::Vector<package::ResolverRelease> releases;
  releases.add(dependencyRelease(packageBase("app"_zc), appManifest));
  releases.add(dependencyRelease(dependencyBase("tool"_zc, 1, "tool"_zc), toolManifest));
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase("app"_zc), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

package::ResolutionOutput preparatoryDependencyResolution(zc::MemoryResource& resource) {
  constexpr zc::StringPtr appManifest = R"toml([package]
name = "app"
version = "1.0.0"
edition = "2026"

[build]
path = "tools/build.zom"
inputs = ["data/input.txt"]
outputs = ["generated/output_mod.zom"]

[build-dependencies]
tool = { path = "../tool", version = "^1.0.0" }
)toml"_zc;
  constexpr zc::StringPtr toolManifest = R"toml([package]
name = "tool"
version = "1.0.0"
edition = "2026"

[lib]
path = "src/lib.zom"
)toml"_zc;
  zc::Vector<package::ResolverRelease> releases;
  releases.add(dependencyRelease(packageBase("app"_zc), appManifest));
  releases.add(dependencyRelease(dependencyBase("tool"_zc, 1, "tool"_zc), toolManifest));
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase("app"_zc), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

package::ResolutionOutput builtDependencyResolution(zc::MemoryResource& resource) {
  constexpr zc::StringPtr appManifest = R"toml([package]
name = "app"
version = "1.0.0"
edition = "2026"

[build]
path = "tools/build.zom"
inputs = ["data/input.txt"]
outputs = ["generated/output_mod.zom"]

[build-dependencies]
tool = { path = "../tool", version = "^1.0.0" }
)toml"_zc;
  constexpr zc::StringPtr toolManifest = R"toml([package]
name = "tool"
version = "1.0.0"
edition = "2026"

[lib]
path = "src/lib.zom"

[build]
path = "tools/build.zom"
inputs = ["data/input.txt"]
outputs = ["generated/output_mod.zom"]
)toml"_zc;
  zc::Vector<package::ResolverRelease> releases;
  releases.add(dependencyRelease(packageBase("app"_zc), appManifest));
  releases.add(dependencyRelease(dependencyBase("tool"_zc, 1, "tool"_zc), toolManifest));
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase("app"_zc), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

zc::Vector<package::ResolvedPackageSourceSnapshot> dependencySnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc), snapshot()));
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      dependencyBase("math"_zc, 1, "math"_zc), snapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> buildDependencySnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc), snapshot()));
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      dependencyBase("tool"_zc, 1, "tool"_zc), snapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> resolvedSnapshots(zc::StringPtr packageName) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase(packageName), snapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> resolvedSourceSnapshots(
    zc::StringPtr packageName, zc::StringPtr mainSource) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase(packageName),
                                                             packageSourceSnapshot(mainSource)));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> moduleSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(
      package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc), moduleSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> moduleTaskAnchorSnapshots(bool mutableInMain) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      packageBase("app"_zc), moduleTaskAnchorSnapshot(mutableInMain)));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> moduleCycleSnapshots(bool reexport) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             moduleCycleSnapshot(reexport)));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> moduleMultiCycleSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             moduleMultiCycleSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> crossModuleFieldSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             crossModuleFieldSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> twoModuleScalarSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             twoModuleScalarSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> twoModuleBindingSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             twoModuleBindingSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> dynamicDependencySnapshots(
    zc::StringPtr dependencyName) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             mutableLibrarySnapshot()));
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      dependencyBase(dependencyName, 1, dependencyName), mutableLibrarySnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> dynamicDependencySnapshots() {
  return dynamicDependencySnapshots("math"_zc);
}

package::DigestVerifiedSourceSnapshot readOnlyDependencyAppSnapshot(zc::StringPtr dependencyName) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  auto applicationSource = zc::str("import ", dependencyName,
                                   "::{answer};\n"
                                   "fn read() -> i32 { return answer; }\n"
                                   "fn main() -> i32 { let r = &answer; return *r; }\n");
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(applicationSource.asPtr());
  sourceDirectory->openFile(zc::Path({"src"_zc, "lib.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("let library: i32 = 0;\nexport { library };\n"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::DigestVerifiedSourceSnapshot readOnlyDependencyProviderSnapshot() {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll("let main: i32 = 0;\nexport { main };\n"_zc);
  sourceDirectory->openFile(zc::Path({"src"_zc, "lib.zom"_zc}), zc::WriteMode::CREATE)
      ->writeAll("let answer: i32 = 7;\nexport { answer };\n"_zc);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

zc::Vector<package::ResolvedPackageSourceSnapshot> readOnlyDependencySnapshots(
    zc::StringPtr dependencyName) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      packageBase("app"_zc), readOnlyDependencyAppSnapshot(dependencyName)));
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      dependencyBase(dependencyName, 1, dependencyName), readOnlyDependencyProviderSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> importedBehaviorImplementationSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      packageBase("app"_zc), importedBehaviorImplementationSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> foreignMarkerSnapshots(
    zc::StringPtr mainSource) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             foreignMarkerSnapshot(mainSource)));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> moduleAliasSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(
      package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc), moduleAliasSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> coherenceFailureModuleSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             coherenceFailureModuleSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> atomicCheckerFailureModuleSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             atomicCheckerFailureModuleSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> nestedModuleSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(
      package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc), nestedModuleSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> mismatchedModuleSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             mismatchedModuleSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> missingModuleSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(
      package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc), missingModuleSnapshot()));
  return snapshots;
}

zc::Vector<package::ResolvedPackageSourceSnapshot> generatedImportSnapshots() {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             generatedImportSnapshot()));
  return snapshots;
}

VerifiedPackageSessionInput packageInput(zc::MemoryResource& resource,
                                         const target::TargetRegistrySnapshot& registry,
                                         bool requiresBuildScript = false) {
  auto input = VerifiedPackageSessionInput::from(
      request(registry, requiresBuildScript), verifiedSelection(registry),
      verifiedSelection(registry), resolution(resource, "app"_zc, requiresBuildScript),
      resolvedSnapshots("app"_zc));
  ZC_IF_SOME(value, input) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("valid atomic package-session input was rejected");
}

identity::Sha256Digest digest(zc::StringPtr text) {
  auto result = identity::sha256(text.asBytes());
  ZC_REQUIRE(result != zc::none);
  ZC_IF_SOME(value, result) { return value; }
  ZC_UNREACHABLE;
}

zc::Array<uint8_t> bytes(zc::StringPtr text) {
  zc::Vector<uint8_t> result(text.size());
  result.addAll(text.asBytes());
  return result.releaseAsArray();
}

package::TrustedBuildRuntimeKey trustedRuntime() {
  zc::Vector<zc::Array<uint8_t>> objects;
  objects.add(bytes("runtime-object"_zc));
  zc::Vector<package::TrustedRuntimeSymbolRecord> declaredSymbols;
  zc::Vector<package::TrustedRuntimeRelocationRecord> declaredRelocations;
  zc::Vector<package::TrustedRuntimeOperationRecord> declaredOperations;
  zc::Vector<package::TrustedRuntimeSymbolId> requiredOperations;
  uint32_t sectionCount[] = {1};
  auto declared = package::TrustedRuntimeManifestSet::verify(
      zc::arrayPtr(sectionCount), zc::mv(declaredSymbols), zc::mv(declaredRelocations),
      zc::mv(declaredOperations), requiredOperations);
  ZC_REQUIRE(declared.is<package::TrustedRuntimeManifestSet>());
  zc::Vector<package::TrustedRuntimeSymbolRecord> observedSymbols;
  zc::Vector<package::TrustedRuntimeRelocationRecord> observedRelocations;
  zc::Vector<package::TrustedRuntimeOperationRecord> observedOperations;
  zc::Vector<package::TrustedRuntimeSymbolId> observedRequiredOperations;
  auto observed = package::TrustedRuntimeManifestSet::verify(
      zc::arrayPtr(sectionCount), zc::mv(observedSymbols), zc::mv(observedRelocations),
      zc::mv(observedOperations), observedRequiredOperations);
  ZC_REQUIRE(observed.is<package::TrustedRuntimeManifestSet>());
  zc::Vector<identity::Sha256Digest> objectDigests;
  objectDigests.add(digest("runtime-object"_zc));
  auto evidence = package::TrustedRuntimeVerificationEvidence::verify(
      zc::mv(objectDigests), zc::mv(declared.get<package::TrustedRuntimeManifestSet>()),
      observed.get<package::TrustedRuntimeManifestSet>());
  ZC_REQUIRE(evidence.is<package::TrustedRuntimeVerificationEvidence>());
  auto result = package::TrustedBuildRuntimeKey::verifyEvidence(
      "zom"_zc, "zom"_zc, zc::mv(objects),
      zc::mv(evidence.get<package::TrustedRuntimeVerificationEvidence>()));
  ZC_REQUIRE(result.is<package::TrustedBuildRuntimeKey>());
  return zc::mv(result.get<package::TrustedBuildRuntimeKey>());
}

package::BuildScriptLimitKey buildScriptLimits() {
  auto result = package::BuildScriptLimitKey::verify(package::BuildScriptLimitKey::defaults());
  ZC_REQUIRE(result.is<package::BuildScriptLimitKey>());
  return zc::mv(result.get<package::BuildScriptLimitKey>());
}

package::BuildScriptExecutionKey executionKey(const package::BuildScriptPlanNode& node,
                                              const package::VerifiedPreparatoryCrateGraph& graph) {
  auto registry = targetRegistry();
  zc::Vector<identity::CrateKey> crates(graph.crates().size());
  for (const auto& value : graph.crates()) { crates.add(value.clone()); }
  zc::Vector<identity::CrateDependencyEdgeKey> edges(graph.edges().size());
  for (const auto& value : graph.edges()) { edges.add(value.clone()); }
  zc::Vector<identity::BuildScriptDigestEntry> inputs(node.contract().inputs().size());
  for (const auto& value : node.contract().inputs()) {
    inputs.add(identity::BuildScriptDigestEntry::from(value.clone(), digest("input"_zc)));
  }
  zc::Vector<identity::BuildScriptEnvironmentEntry> environment;
  auto result = package::BuildScriptExecutionKey::from(
      node.key().preparatory().clone(), graph.fingerprint().clone(),
      package::BuildScriptExecutableKey::from(selection(registry), digest("image"_zc)),
      trustedRuntime(), node.contract().clone(), graph.root().clone(), zc::mv(crates),
      zc::mv(edges), zc::mv(inputs), zc::mv(environment), buildScriptLimits());
  ZC_REQUIRE(result != zc::none);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_UNREACHABLE;
}

class RecordingPlanExecutor final : public package::BuildScriptPlanExecutor {
public:
  explicit RecordingPlanExecutor(zc::StringPtr generatedSource = "generated"_zc)
      : generatedSource(generatedSource) {}

  package::BuildScriptExecutionResult execute(
      const package::BuildScriptPlanNode& node,
      const package::VerifiedPreparatoryCrateGraph& crateGraph,
      zc::ArrayPtr<const package::VerifiedBuildScriptResult> completedResults) override {
    observedCrateCounts.add(crateGraph.crates().size());
    observedCompletedCounts.add(completedResults.size());
    auto key = executionKey(node, crateGraph);
    auto generatedSnapshot = snapshot(generatedSource);
    zc::Vector<identity::BuildScriptDigestEntry> sourceDigests(key.inputDigests().size());
    for (const auto& value : key.inputDigests()) { sourceDigests.add(value.clone()); }
    zc::Vector<identity::BuildScriptEnvironmentEntry> declaredEnvironment(
        key.declaredEnvironment().size());
    for (const auto& value : key.declaredEnvironment()) { declaredEnvironment.add(value.clone()); }
    zc::Vector<identity::BuildScriptDigestEntry> generatedSources;
    generatedSources.add(identity::BuildScriptDigestEntry::from(
        generatedSnapshot.record().files()[0].path().clone(),
        generatedSnapshot.record().files()[0].contentDigest()));
    zc::Vector<identity::BuildScriptEnvironmentEntry> exportedEnvironment;
    auto output = identity::BuildScriptOutputRecord::from(
        node.key().preparatory().producerKey(), zc::mv(sourceDigests), zc::mv(declaredEnvironment),
        zc::mv(generatedSources), zc::mv(exportedEnvironment));
    ZC_REQUIRE(output != zc::none);
    zc::Vector<package::BuildScriptEnvironmentValue> responseEnvironment;
    ZC_IF_SOME(value, output) {
      auto publication = package::VerifiedBuildScriptResult::publishDeterministicExecution(
          key,
          package::VerifiedBuildScriptRun::from(
              zc::mv(generatedSnapshot),
              package::BuildScriptResponse::success(zc::mv(responseEnvironment))),
          zc::mv(value));
      if (publication.is<package::BuildResultIntegrityViolation>()) {
        return package::BuildScriptIssue::BuildResultIntegrityViolation;
      }
      return zc::mv(publication.get<package::VerifiedBuildScriptResult>());
    }
    ZC_UNREACHABLE;
  }

  zc::Vector<size_t> observedCompletedCounts;
  zc::Vector<size_t> observedCrateCounts;

private:
  zc::StringPtr generatedSource;
};

void installCore(CompilerSession& session) { core_library_test::installCoreSources(session); }

/// \brief Run full checking over one imported-marker source and assert the
/// coherence diagnostic counts. The child module always exports one marker.
void expectForeignMarkerCheck(zc::StringPtr mainSource, size_t orphanCount, size_t conflictCount) {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      foreignMarkerSnapshots(mainSource));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  const bool checked = session.checkSources();
  ZC_EXPECT(checked == (orphanCount == 0 && conflictCount == 0));
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::OrphanImpl) == orphanCount);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::ConflictingImpl) == conflictCount);
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  if (orphanCount != 0 || conflictCount != 0) {
    ZC_EXPECT(session.getFrozenCoherenceView() == zc::none);
  }
}

bool isToolchainCore(const identity::CrateKey& crate) {
  return crate.unit().kind() == identity::CompilationUnitKind::Toolchain &&
         crate.unit().toolchain().component() == identity::ToolchainComponent::Core;
}

size_t userParsedModuleCount(const CompilerSession& session) {
  auto parsedModules = session.materializeParsedModules();
  if (parsedModules == zc::none) { ZC_FAIL_REQUIRE("missing sealed parser results"); }
  size_t count = 0;
  for (const auto& parsed : ZC_ASSERT_NONNULL(parsedModules)) {
    if (!isToolchainCore(parsed.parsedModule().source().crate())) { ++count; }
  }
  return count;
}

size_t coreParsedModuleCount(const CompilerSession& session) {
  auto parsedModules = session.materializeParsedModules();
  if (parsedModules == zc::none) { ZC_FAIL_REQUIRE("missing sealed parser results"); }
  return ZC_ASSERT_NONNULL(parsedModules).size() - userParsedModuleCount(session);
}

const workspace::module_graph_query::MaterializedModuleEntry& materializedModule(
    const workspace::module_graph_query::MaterializedModuleGraph& graph,
    identity::ModuleId handle) {
  for (const auto& module : graph.modules()) {
    if (module.handle() == handle) { return module; }
  }
  ZC_FAIL_REQUIRE("missing materialized module handle");
}

size_t userGraphModuleCount(const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  size_t count = 0;
  for (const auto& module : graph.modules()) {
    if (!isToolchainCore(module.key().crate())) { ++count; }
  }
  return count;
}

size_t coreGraphModuleCount(const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  return graph.modules().size() - userGraphModuleCount(graph);
}

size_t userGraphCrateCount(const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  size_t count = 0;
  for (const auto& crate : graph.crates()) {
    if (!isToolchainCore(crate.key())) { ++count; }
  }
  return count;
}

size_t coreGraphCrateCount(const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  return graph.crates().size() - userGraphCrateCount(graph);
}

size_t userGraphSourceCount(const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  size_t count = 0;
  for (const auto& source : graph.sources()) {
    if (!isToolchainCore(source.key().crate())) { ++count; }
  }
  return count;
}

size_t coreGraphSourceCount(const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  return graph.sources().size() - userGraphSourceCount(graph);
}

size_t userGraphEdgeCount(const workspace::module_graph_query::MaterializedModuleGraph& graph,
                          zc::Maybe<identity::ModuleDependencyKind> kind = zc::none) {
  size_t count = 0;
  for (const auto& edge : graph.requestEdges()) {
    if (isToolchainCore(materializedModule(graph, edge.requester()).key().crate())) { continue; }
    ZC_IF_SOME(expected, kind) {
      if (edge.request().dependencyKind() != expected) { continue; }
    }
    ++count;
  }
  return count;
}

size_t coreGraphEdgeCount(const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  size_t count = 0;
  for (const auto& edge : graph.requestEdges()) {
    if (isToolchainCore(materializedModule(graph, edge.requester()).key().crate())) { ++count; }
  }
  return count;
}

size_t userBoundModuleCount(const checker::CheckerIdentityAuthority& authority) {
  size_t count = 0;
  for (const auto& bound : authority.modules()) {
    auto crate = authority.crate(bound.crate());
    ZC_REQUIRE(crate != zc::none);
    if (!isToolchainCore(ZC_REQUIRE_NONNULL(crate).key())) { ++count; }
  }
  return count;
}

size_t coreBoundModuleCount(const checker::CheckerIdentityAuthority& authority) {
  return authority.modules().size() - userBoundModuleCount(authority);
}

const checker::CheckerBoundModuleView& soleUserBoundModule(
    const checker::CheckerIdentityAuthority& authority) {
  zc::Maybe<const checker::CheckerBoundModuleView&> selected;
  for (const auto& bound : authority.modules()) {
    auto crate = authority.crate(bound.crate());
    ZC_REQUIRE(crate != zc::none);
    if (isToolchainCore(ZC_REQUIRE_NONNULL(crate).key())) { continue; }
    ZC_REQUIRE(selected == zc::none);
    selected = bound;
  }
  ZC_IF_SOME(bound, selected) { return bound; }
  ZC_FAIL_REQUIRE("expected exactly one user-package bound module");
}

const checker::CheckerBoundModuleView& checkerBoundModule(
    const checker::CheckerIdentityAuthority& authority, identity::ModuleId module) {
  auto view = authority.boundModule(module);
  ZC_REQUIRE(view != zc::none);
  return ZC_REQUIRE_NONNULL(view);
}

bool isUserBoundModule(const checker::CheckerIdentityAuthority& authority,
                       identity::ModuleId module) {
  const auto& bound = checkerBoundModule(authority, module);
  auto crate = authority.crate(bound.crate());
  ZC_REQUIRE(crate != zc::none);
  return !isToolchainCore(ZC_REQUIRE_NONNULL(crate).key());
}

checker::CheckerIdentityAuthority checkerIdentityAuthority(const CompilerSession& session) {
  auto authority = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(authority));
}

zc::Vector<size_t> dependencyOrderedBoundModuleIndices(
    const checker::CheckerIdentityAuthority& authority) {
  const auto boundModules = authority.modules();
  const auto& materializedGraph = authority.graphLease().capability();
  zc::Vector<size_t> indices(boundModules.size());
  for (const auto& component : materializedGraph.witness().scc().components()) {
    ZC_REQUIRE(component.modules().size() == 1);
    zc::Maybe<size_t> selected;
    for (size_t index = 0; index < materializedGraph.modules().size(); ++index) {
      if (materializedGraph.modules()[index].key().encode().asPtr() !=
          component.modules()[0].encode().asPtr()) {
        continue;
      }
      ZC_REQUIRE(selected == zc::none);
      selected = index;
    }
    ZC_REQUIRE(selected != zc::none);
    ZC_REQUIRE(ZC_REQUIRE_NONNULL(selected) < boundModules.size());
    indices.add(ZC_REQUIRE_NONNULL(selected));
  }
  ZC_REQUIRE(indices.size() == boundModules.size());
  return indices;
}

zc::Own<CompilerSession> preparedSession(const basic::LangOptions& languageOptions,
                                         const basic::CompilerOptions& compilerOptions,
                                         bool requiresBuildScript = false) {
  identity::SemanticContextFactory contextFactory;
  auto session = zc::heap<CompilerSession>(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  ZC_REQUIRE(session->installVerifiedPackageInput(
      packageInput(session->getPackageResolutionMemoryResource(), registry, requiresBuildScript)));
  installCore(*session);
  return session;
}

}  // namespace

ZC_TEST("Verified package input rejects a request root outside the resolved graph") {
  zc::MemoryResource resource;
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(resource, "other"_zc), resolvedSnapshots("other"_zc));
  ZC_EXPECT(input == zc::none);
}

ZC_TEST("Verified package input rejects target selections from another registry revision") {
  zc::MemoryResource resource;
  auto registry = targetRegistry();
  auto otherRegistry = targetRegistry("zom-alternate"_zc);
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(otherRegistry),
      resolution(resource, "app"_zc), resolvedSnapshots("app"_zc));
  ZC_EXPECT(input == zc::none);
}

ZC_TEST("Verified package input rejects snapshots outside the resolved graph") {
  zc::MemoryResource resource;
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(resource, "app"_zc), resolvedSnapshots("other"_zc));
  ZC_EXPECT(input == zc::none);
}

ZC_TEST("CompilerSession installs one atomic package input exactly once") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();

  ZC_EXPECT(session.installVerifiedPackageInput(
      packageInput(session.getPackageResolutionMemoryResource(), registry)));
  ZC_EXPECT(!session.installVerifiedPackageInput(
      packageInput(session.getPackageResolutionMemoryResource(), registry)));
}

ZC_TEST("CompilerSession rejects a moved-from atomic package input") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto original = packageInput(session.getPackageResolutionMemoryResource(), registry);
  auto retained = zc::mv(original);

  ZC_EXPECT(!session.installVerifiedPackageInput(zc::mv(original)));
  ZC_EXPECT(session.installVerifiedPackageInput(zc::mv(retained)));
}

ZC_TEST("CompilerSession executes and freezes one exact build-plan result map") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  auto withoutBuildScript = preparedSession(languageOptions, compilerOptions);
  ZC_REQUIRE(withoutBuildScript->getFinalizedCompilationRoots().size() == 1);
  const auto withoutBuildOutputKey =
      withoutBuildScript->getFinalizedCompilationRoots()[0].crateKey().encode();
  auto session = preparedSession(languageOptions, compilerOptions, true);
  ZC_REQUIRE(session->getFinalizedCompilationRoots().size() == 1);
  const auto beforeExecutionKey = session->getFinalizedCompilationRoots()[0].crateKey().encode();
  RecordingPlanExecutor executor;
  ZC_EXPECT(session->executeBuildScripts(executor) == zc::none);
  ZC_REQUIRE(session->getFinalizedCompilationRoots().size() == 1);
  ZC_EXPECT(session->getFinalizedCompilationRoots()[0].crateKey().encode().size() != 0);
  ZC_EXPECT(session->getFinalizedCompilationRoots()[0].crateKey().encode().asPtr() ==
            beforeExecutionKey.asPtr());
  ZC_EXPECT(session->getFinalizedCompilationRoots()[0].crateKey().encode().asPtr() !=
            withoutBuildOutputKey.asPtr());
  ZC_REQUIRE(session->getBuildScriptPlan() != zc::none);
  ZC_REQUIRE(session->getBuildScriptResults() != zc::none);
  ZC_IF_SOME(results, session->getBuildScriptResults()) {
    ZC_EXPECT(results.results().size() == 1);
    ZC_EXPECT(results.planKeys().size() == 1);
  }
  ZC_REQUIRE(executor.observedCompletedCounts.size() == 1);
  ZC_EXPECT(executor.observedCompletedCounts[0] == 0);
  ZC_REQUIRE(executor.observedCrateCounts.size() == 1);
  ZC_EXPECT(executor.observedCrateCounts[0] == 1);
  ZC_REQUIRE(session->getVerifiedPreparatoryCrateGraphs().size() == 1);
  ZC_EXPECT(session->getVerifiedPreparatoryCrateGraphs()[0].root().targetKind() ==
            identity::CrateTargetKind::BuildScript);
  ZC_EXPECT(session->executeBuildScripts(executor) ==
            package::BuildScriptIssue::BuildResultIntegrityViolation);
}

ZC_TEST("CompilerSession crate identity is independent of build-script output contents") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  auto first = preparedSession(languageOptions, compilerOptions, true);
  auto second = preparedSession(languageOptions, compilerOptions, true);
  ZC_REQUIRE(first->getFinalizedCompilationRoots().size() == 1);
  ZC_REQUIRE(second->getFinalizedCompilationRoots().size() == 1);
  const auto firstBefore = first->getFinalizedCompilationRoots()[0].crateKey().encode();
  const auto secondBefore = second->getFinalizedCompilationRoots()[0].crateKey().encode();
  ZC_EXPECT(firstBefore.asPtr() == secondBefore.asPtr());

  RecordingPlanExecutor firstExecutor("generated-one"_zc);
  RecordingPlanExecutor secondExecutor("generated-two"_zc);
  ZC_REQUIRE(first->executeBuildScripts(firstExecutor) == zc::none);
  ZC_REQUIRE(second->executeBuildScripts(secondExecutor) == zc::none);
  ZC_EXPECT(first->getFinalizedCompilationRoots()[0].crateKey().encode().asPtr() ==
            firstBefore.asPtr());
  ZC_EXPECT(second->getFinalizedCompilationRoots()[0].crateKey().encode().asPtr() ==
            secondBefore.asPtr());
  ZC_EXPECT(first->getFinalizedCompilationRoots()[0].crateKey().encode().asPtr() ==
            second->getFinalizedCompilationRoots()[0].crateKey().encode().asPtr());

  ZC_REQUIRE(first->getBuildScriptResults() != zc::none);
  ZC_REQUIRE(second->getBuildScriptResults() != zc::none);
  ZC_IF_SOME(firstResults, first->getBuildScriptResults()) {
    ZC_IF_SOME(secondResults, second->getBuildScriptResults()) {
      ZC_REQUIRE(firstResults.results().size() == 1);
      ZC_REQUIRE(secondResults.results().size() == 1);
      ZC_EXPECT(firstResults.results()[0].output().artifactFingerprint().digest() !=
                secondResults.results()[0].output().artifactFingerprint().digest());
    }
  }
}

ZC_TEST("CompilerSession expands one isolated preparatory host dependency closure") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry, true), verifiedSelection(registry), verifiedSelection(registry),
      preparatoryDependencyResolution(session.getPackageResolutionMemoryResource()),
      buildDependencySnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  RecordingPlanExecutor executor;
  ZC_REQUIRE(session.executeBuildScripts(executor) == zc::none);
  ZC_REQUIRE(executor.observedCrateCounts.size() == 1);
  ZC_EXPECT(executor.observedCrateCounts[0] == 2);
  ZC_REQUIRE(session.getVerifiedPreparatoryCrateGraphs().size() == 1);
  const auto& graph = session.getVerifiedPreparatoryCrateGraphs()[0];
  ZC_EXPECT(graph.packages().size() == 2);
  ZC_EXPECT(graph.packageEdges().size() == 1);
  ZC_EXPECT(graph.crates().size() == 2);
  ZC_EXPECT(graph.edges().size() == 1);
  ZC_EXPECT(graph.edges()[0].origin().kind() == identity::CrateDependencyOriginKind::UserPackage);
  ZC_EXPECT(graph.edges()[0].origin().userPackageEdge().domain() ==
            identity::DependencyDomain::Build);
  ZC_EXPECT(graph.edges()[0].consumer().targetKind() == identity::CrateTargetKind::BuildScript);
  ZC_EXPECT(graph.edges()[0].provider().targetKind() == identity::CrateTargetKind::Library);
  ZC_EXPECT(graph.edges()[0].provider().unit().userPackage().name() == "tool"_zc);
  ZC_REQUIRE(session.getVerifiedCrateGraph() != zc::none);
  ZC_IF_SOME(finalGraph, session.getVerifiedCrateGraph()) {
    ZC_EXPECT(finalGraph.crates().size() == 1);
    ZC_EXPECT(finalGraph.packageEdges().size() == 0);
    ZC_EXPECT(finalGraph.edges().size() == 0);
  }
}

ZC_TEST("CompilerSession carries completed provider build identity into a host closure") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry, true), verifiedSelection(registry), verifiedSelection(registry),
      builtDependencyResolution(session.getPackageResolutionMemoryResource()),
      buildDependencySnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  RecordingPlanExecutor executor;
  ZC_REQUIRE(session.executeBuildScripts(executor) == zc::none);
  ZC_REQUIRE(executor.observedCompletedCounts.size() == 2);
  ZC_EXPECT(executor.observedCompletedCounts[0] == 0);
  ZC_EXPECT(executor.observedCompletedCounts[1] == 1);
  ZC_REQUIRE(executor.observedCrateCounts.size() == 2);
  ZC_EXPECT(executor.observedCrateCounts[0] == 1);
  ZC_EXPECT(executor.observedCrateCounts[1] == 2);
  ZC_REQUIRE(session.getVerifiedPreparatoryCrateGraphs().size() == 2);
  bool foundAppClosure = false;
  for (const auto& graph : session.getVerifiedPreparatoryCrateGraphs()) {
    if (graph.root().unit().userPackage().name() == "app"_zc) {
      foundAppClosure = true;
      ZC_EXPECT(graph.crates().size() == 2);
      ZC_EXPECT(graph.edges().size() == 1);
      ZC_EXPECT(graph.edges()[0].provider().unit().userPackage().name() == "tool"_zc);
    }
  }
  ZC_EXPECT(foundAppClosure);
}

ZC_TEST("CompilerSession fixes crate identity before required build outputs exist") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  auto session = preparedSession(languageOptions, compilerOptions, true);

  ZC_EXPECT(session->getFinalizedCompilationRoots().size() == 1);
  ZC_EXPECT(!session->parseSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

ZC_TEST("CompilerSession does not execute an unselected build-only dependency") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      buildDependencyResolution(session.getPackageResolutionMemoryResource()),
      buildDependencySnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);
  RecordingPlanExecutor executor;
  ZC_EXPECT(session.executeBuildScripts(executor) == zc::none);
  ZC_EXPECT(executor.observedCompletedCounts.size() == 0);
  ZC_REQUIRE(session.getBuildScriptResults() != zc::none);
  ZC_IF_SOME(results, session.getBuildScriptResults()) {
    ZC_EXPECT(results.planKeys().size() == 0);
    ZC_EXPECT(results.results().size() == 0);
  }
}

ZC_TEST("CompilerSession freezes canonical crate and source identities before parsing") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  auto session = preparedSession(languageOptions, compilerOptions);

  ZC_REQUIRE(session->getPackageCompilationRequest() != zc::none);
  auto finalizedRoots = session->getFinalizedCompilationRoots();
  ZC_REQUIRE(finalizedRoots.size() == 1);
  auto admittedBuffer = session->addVerifiedPackageRoot(finalizedRoots[0]);
  ZC_REQUIRE(admittedBuffer != zc::none);
  ZC_IF_SOME(buffer, admittedBuffer) {
    ZC_EXPECT(session->getSourceManager().getEntireTextForBuffer(buffer) == "let main = 0;"_zcb);
  }
  ZC_EXPECT(session->parseSources());
  ZC_REQUIRE(userParsedModuleCount(*session) == 1);
  ZC_REQUIRE(coreParsedModuleCount(*session) == 3);
  auto parsedModules = session->materializeParsedModules();
  ZC_REQUIRE(parsedModules != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(parsedModules)[0].parsedModule().receipt().digest().bytes().size() ==
            32);
  auto graphLease = session->materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  ZC_EXPECT(userGraphModuleCount(graph) == 1);
  ZC_EXPECT(coreGraphModuleCount(graph) == 3);
  ZC_EXPECT(coreGraphEdgeCount(graph) == 1);
  ZC_EXPECT(graph.revision().value() != 0);

  ZC_EXPECT(userGraphCrateCount(graph) == 1);
  ZC_EXPECT(coreGraphCrateCount(graph) == 1);
  ZC_EXPECT(userGraphSourceCount(graph) == 1);
  ZC_EXPECT(coreGraphSourceCount(graph) == 3);
}

ZC_TEST("CompilerSession admits contextual callable names into the frozen binding inventory") {
  constexpr zc::StringPtr sourceText = R"zom(interface LargeIface {
    type Item;
    type Iter;
    type Error : Error;
    fn size() -> u64;
    fn get(i: u64) -> Item;
    fn set(i: u64, v: Item) -> unit;
    fn contains(v: Item) -> bool;
    fn find(pred: (Item) -> bool) -> i64;
    fn map<U>(f: (Item) -> U) -> [U];
    fn filter(pred: (Item) -> bool) -> [Item];
    fn reduce<A>(acc: A, f: (A, Item) -> A) -> A;
    get isEmpty() -> bool;
    get length() -> u64;
    set length(v: u64) -> unit;
}
)zom"_zc;

  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, sourceText));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_REQUIRE(session.bindSources());
  auto authority = checkerIdentityAuthority(session);
  size_t userDefinitions = 0;
  size_t coreDefinitions = 0;
  size_t genericParameters = 0;
  size_t callableParameters = 0;
  for (const auto& bound : authority.modules()) {
    auto crate = authority.crate(bound.crate());
    ZC_REQUIRE(crate != zc::none);
    const auto& inventory = bound.definitions();
    if (isToolchainCore(ZC_REQUIRE_NONNULL(crate).key())) {
      coreDefinitions += inventory.definitions().size();
      continue;
    }
    userDefinitions += inventory.definitions().size();
    genericParameters += inventory.genericParameters().size();
    callableParameters += inventory.callableParameters().size();
  }
  ZC_EXPECT(userDefinitions == 15);
  // The core marker module declares Copy, Linear, Send, and Sync.
  ZC_EXPECT(coreDefinitions == 4);
  ZC_EXPECT(genericParameters == 2);
  ZC_EXPECT(callableParameters == 10);
}

ZC_TEST("CompilerSession discovers imported module sources before source identity freeze") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), moduleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_EXPECT(userParsedModuleCount(session) == 2);
  ZC_EXPECT(coreParsedModuleCount(session) == 3);
  auto graphLease = session.materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  ZC_EXPECT(userGraphModuleCount(graph) == 2);
  ZC_EXPECT(coreGraphModuleCount(graph) == 3);
  ZC_EXPECT(userGraphSourceCount(graph) == 2);
  ZC_EXPECT(coreGraphSourceCount(graph) == 3);
  ZC_EXPECT(userGraphEdgeCount(graph) == 3);
  ZC_EXPECT(userGraphEdgeCount(graph, identity::ModuleDependencyKind::Import) == 1);
  ZC_EXPECT(coreGraphEdgeCount(graph) == 1);
}

ZC_TEST("CompilerSession rejects module dependency cycles before binding") {
  for (const bool reexport : {false, true}) {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        moduleCycleSnapshots(reexport));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_EXPECT(!session.parseSources());
    const auto expected =
        reexport ? diagnostics::DiagID::CircularReexport : diagnostics::DiagID::CircularImport;
    ZC_EXPECT(diagnosticCount(session, expected) == 1);
  }
}

ZC_TEST("CompilerSession selects the canonical closing edge across multiple module cycles") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      moduleMultiCycleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::CircularReexport) == 1);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::CircularImport) == 0);
}

ZC_TEST("CompilerSession checks field access on an imported nominal type") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      crossModuleFieldSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession materializes imported behavior implementations before checking") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      importedBehaviorImplementationSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  auto authority = checkerIdentityAuthority(session);
  ZC_EXPECT(userBoundModuleCount(authority) == 2);
}

ZC_TEST("CompilerSession checks an imported interface associated-type implementation") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      importedAssociatedTypeImplSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  // The interface and its associated type are declared in the imported child
  // module; signature construction must resolve the InterfaceDecl through the
  // owner module's retained bound view instead of demanding it locally.
  ZC_EXPECT(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession projects module aliases through retained dependency surfaces") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), moduleAliasSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  auto authority = checkerIdentityAuthority(session);
  ZC_EXPECT(userBoundModuleCount(authority) == 3);
}

ZC_TEST("CompilerSession rejects a foreign marker impl on a primitive") {
  expectForeignMarkerCheck("import app::child::{Flag};\nunsafe impl Flag for i32;"_zc, 1, 0);
  expectForeignMarkerCheck("import app::child::{Flag};\nimpl !Flag for i32;"_zc, 1, 0);
}

ZC_TEST("CompilerSession rejects a foreign marker impl on an alias to a primitive") {
  expectForeignMarkerCheck(
      "import app::child::{Flag};\nalias MyInteger = i32;\nunsafe impl Flag for MyInteger;"_zc, 1,
      0);
}

ZC_TEST("CompilerSession rejects a foreign marker impl on a tuple containing a local type") {
  expectForeignMarkerCheck(
      "import app::child::{Flag};\nstruct Here {}\nunsafe impl Flag for (Here, i32);"_zc, 1, 0);
}

ZC_TEST("CompilerSession accepts a foreign marker impl on a local nominal subject") {
  expectForeignMarkerCheck(
      "import app::child::{Flag};\nstruct Here {}\nunsafe impl Flag for Here;"_zc, 0, 0);
  expectForeignMarkerCheck("import app::child::{Flag};\nstruct Here {}\nimpl !Flag for Here;"_zc, 0,
                           0);
}

ZC_TEST("CompilerSession rejects duplicate marker facts with a prior-impl note") {
  // The marker and subject are local, so the source rail owns the conflict.
  expectForeignMarkerCheck("interface Flag {}\nunsafe impl Flag for i32;\nimpl !Flag for i32;"_zc,
                           0, 1);
  expectForeignMarkerCheck("interface Flag {}\nimpl !Flag for i32;\nunsafe impl Flag for i32;"_zc,
                           0, 1);
}

/// \brief Run full checking over one bounded-generic source and assert the one
/// expected diagnostic (or a successful check with one published instance).
void expectGenericBoundCheck(zc::StringPtr source, diagnostics::DiagID diagnostic, bool accepted) {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, source));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  const bool checked = session.checkSources();
  ZC_EXPECT(checked == accepted);
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  if (accepted) {
    ZC_EXPECT(session.hasDiagnosticErrors() == false);
  } else {
    ZC_EXPECT(diagnosticCount(session, diagnostic) == 1);
  }
}

constexpr zc::StringPtr kInterfaceBoundPrelude = R"zom(interface Tag { fn id(this) -> i32; }
impl Tag for i32 { fn id(this) -> i32 { return 9; } }
fn keep<T: Tag>(x: T) -> T { return x; }
)zom"_zc;

constexpr zc::StringPtr kMarkerBoundPrelude = R"zom(interface Flag {}
unsafe impl Flag for i32;
fn keep<T: Flag>(x: T) -> T { return x; }
)zom"_zc;

ZC_TEST("CompilerSession solves an inferred interface bound and publishes an instance") {
  const auto source = zc::str(kInterfaceBoundPrelude, "fn root() -> i32 { return keep(42); }"_zc);
  expectGenericBoundCheck(source, diagnostics::DiagID::CheckerTraitNotImplemented, true);
  // A second run inspects the published instance count directly.
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots(
          "app"_zc, zc::str(kInterfaceBoundPrelude, "fn root() -> i32 { return keep(42); }"_zc)));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);
  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  size_t instances = 0;
  for (const auto& set : session.getVerifiedMonoInstanceSets()) {
    instances += set.instances().size();
  }
  ZC_EXPECT(instances == 1);
  auto repository = session.getCheckedFactsRepository();
  ZC_REQUIRE(repository != zc::none);
  size_t nonEmptyWitnessRecords = 0;
  for (const auto& lease : session.getCheckedEvidenceLeases()) {
    auto facts = ZC_ASSERT_NONNULL(repository).lookup(lease);
    if (facts == zc::none) { continue; }
    for (const auto& record : ZC_ASSERT_NONNULL(facts).witnessStore().records()) {
      if (!record.value.entries.empty()) { ++nonEmptyWitnessRecords; }
    }
  }
  ZC_EXPECT(nonEmptyWitnessRecords == 1);
}

ZC_TEST("CompilerSession solves a where-clause interface bound") {
  const auto source = R"zom(interface Tag { fn id(this) -> i32; }
impl Tag for i32 { fn id(this) -> i32 { return 9; } }
fn keep<T>(x: T) -> T where T: Tag { return x; }
fn root() -> i32 { return keep(42); }
)zom"_zc;
  expectGenericBoundCheck(source, diagnostics::DiagID::CheckerTraitNotImplemented, true);
}

ZC_TEST("CompilerSession solves an explicit interface bound") {
  expectGenericBoundCheck(
      zc::str(kInterfaceBoundPrelude, "fn root() -> i32 { return keep<i32>(42); }"_zc),
      diagnostics::DiagID::CheckerTraitNotImplemented, true);
}

ZC_TEST("CompilerSession solves a marker bound with explicit positive evidence") {
  expectGenericBoundCheck(zc::str(kMarkerBoundPrelude, "fn root() -> i32 { return keep(42); }"_zc),
                          diagnostics::DiagID::CheckerTraitNotImplemented, true);
}

ZC_TEST("CompilerSession keeps empty and bounded witnesses distinct in one module") {
  const auto source = R"zom(fn identity<T>(x: T) -> T { return x; }
interface Tag { fn id(this) -> i32; }
impl Tag for i32 { fn id(this) -> i32 { return 9; } }
fn keep<T: Tag>(x: T) -> T { return x; }
fn root() -> i32 {
  let first: i32 = identity(1);
  if (first == 0) {
    return 0;
  }
  return keep(2);
}
)zom"_zc;
  expectGenericBoundCheck(source, diagnostics::DiagID::CheckerTraitNotImplemented, true);
}

ZC_TEST("CompilerSession keeps witness rows in generic parameter declaration order") {
  const auto source = R"zom(interface Tag { fn id(this) -> i32; }
impl Tag for i32 { fn id(this) -> i32 { return 9; } }
fn keep2<A: Tag, B: Tag>(a: A, b: B) -> A { return a; }
fn root() -> i32 { return keep2(42, 7); }
)zom"_zc;
  expectGenericBoundCheck(source, diagnostics::DiagID::CheckerTraitNotImplemented, true);
}

ZC_TEST("CompilerSession solves mixed interface and marker bounds in declaration order") {
  const auto source = R"zom(interface Tag { fn id(this) -> i32; }
impl Tag for i32 { fn id(this) -> i32 { return 9; } }
interface Flag {}
unsafe impl Flag for i32;
fn keep<T: Tag + Flag>(x: T) -> T { return x; }
fn root() -> i32 { return keep(42); }
)zom"_zc;
  expectGenericBoundCheck(source, diagnostics::DiagID::CheckerTraitNotImplemented, true);
}

ZC_TEST("CompilerSession reports ZOM4018 for an unsatisfied interface bound") {
  expectGenericBoundCheck(R"zom(interface Tag { fn id(this) -> i32; }
fn keep<T: Tag>(x: T) -> T { return x; }
fn root() -> i32 { return keep(42); }
)zom"_zc,
                          diagnostics::DiagID::CheckerTraitNotImplemented, false);
}

ZC_TEST("CompilerSession reports ZOM4018 for an explicit negative marker bound") {
  expectGenericBoundCheck(R"zom(interface Flag {}
impl !Flag for i32;
fn keep<T: Flag>(x: T) -> T { return x; }
fn root() -> i32 { return keep(42); }
)zom"_zc,
                          diagnostics::DiagID::CheckerTraitNotImplemented, false);
  expectGenericBoundCheck(R"zom(interface Flag {}
fn keep<T: Flag>(x: T) -> T { return x; }
fn root() -> i32 { return keep(42); }
)zom"_zc,
                          diagnostics::DiagID::CheckerTraitNotImplemented, false);
}

ZC_TEST("CompilerSession keeps value-argument diagnostics ahead of bound failures") {
  expectGenericBoundCheck(
      zc::str(kInterfaceBoundPrelude, "fn root() -> i32 { return keep<i32>(true); }"_zc),
      diagnostics::DiagID::TypeCheckerTypeMismatch, false);
  expectGenericBoundCheck(
      zc::str(kInterfaceBoundPrelude, "fn root() -> i32 { return keep(42, 7); }"_zc),
      diagnostics::DiagID::CallArgumentCountMismatch, false);
  // An out-of-range literal keeps ZOM4077 ahead of the bound result.
  expectGenericBoundCheck(
      zc::str(kInterfaceBoundPrelude, "fn root() -> i32 { return keep<u8>(300); }"_zc),
      diagnostics::DiagID::BodyLiteralOutOfRange, false);
}

ZC_TEST("CompilerSession drains unsupported bound shapes as ZOM4099") {
  // A generic impl is not a supported bound witness for this slice.
  expectGenericBoundCheck(R"zom(interface Tag { fn id(this) -> i32; }
impl<T> Tag for T { fn id(this) -> i32 { return 0; } }
fn keep<T: Tag>(x: T) -> T { return x; }
fn root() -> i32 { return keep(42); }
)zom"_zc,
                          diagnostics::DiagID::FunctionBodySemanticsUnavailable, false);
  // A builtin marker proof has no explicit impl evidence to publish.
  expectGenericBoundCheck(R"zom(import core::marker::{Copy};
fn keep<T: Copy>(x: T) -> T { return x; }
fn root() -> i32 { return keep(42); }
)zom"_zc,
                          diagnostics::DiagID::FunctionBodySemanticsUnavailable, false);
}

ZC_TEST("CompilerSession projects cross-module coherence failures") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      coherenceFailureModuleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::OrphanImpl) == 2);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::ConflictingImpl) == 1);
  ZC_EXPECT(session.getFrozenCoherenceView() == zc::none);
  ZC_EXPECT(session.getCheckedEvidenceLeases().size() == 0);
}

// RFC 0066 D281: the intrinsic role registry is session scoped, so one role
// occupied by declarations in two different core modules is a conflict. A
// per-module table cannot see this; only the registry shared across phase-2
// builds rejects the second occupant with ZOM4139 on the source rail.
ZC_TEST("CompilerSession rejects one intrinsic role occupied in two core modules") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSnapshots("app"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }

  // Keep the standard core, marker, and prelude modules, then add two core
  // modules that each declare the same task_spawn role. The declarations match
  // the role's closed contract (a one-i64-argument nominal handle), so they
  // pass the G3 signature matcher and reach role occupation; the second
  // occupant is then rejected as a conflict.
  auto coreInputs = core_library_test::coreSourceInputs();
  coreInputs.add(CoreSourceInput{
      zc::heapString("core.taska"_zc), zc::heapString("core/taska.zom"_zc),
      zc::heapArray<zc::byte>(zc::StringPtr("module taska;\n\nclass TaskA<T> { handle: i64, }\n\n"
                                            "#[zom::intrinsic(role = task_spawn)]\n"
                                            "fn __zom_task_spawn_a(entry: fn(i64) -> i64, "
                                            "argument: i64) -> TaskA<i64>;\n")
                                  .asBytes())});
  coreInputs.add(CoreSourceInput{
      zc::heapString("core.taskb"_zc), zc::heapString("core/taskb.zom"_zc),
      zc::heapArray<zc::byte>(zc::StringPtr("module taskb;\n\nclass TaskB<T> { handle: i64, }\n\n"
                                            "#[zom::intrinsic(role = task_spawn)]\n"
                                            "fn __zom_task_spawn_b(entry: fn(i64) -> i64, "
                                            "argument: i64) -> TaskB<i64>;\n")
                                  .asBytes())});
  ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleConflict) == 1);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicDeclarationOutsideCore) == 0);
}

// RFC 0066 G3: the task_join role contract is exactly `(handle: i64) -> i64`.
// A declaration whose sole parameter is another integer width fails the
// structural matcher with ZOM4138 on the signature source rail, never an
// invariant, and is not published.
ZC_TEST("CompilerSession rejects a task_join intrinsic whose width is not i64") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, ""_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }

  auto coreInputs = core_library_test::coreSourceInputs();
  coreInputs.add(CoreSourceInput{
      zc::heapString("core.taskbadjoin"_zc), zc::heapString("core/taskbadjoin.zom"_zc),
      zc::heapArray<zc::byte>(
          zc::StringPtr("module taskbadjoin;\n\n#[zom::intrinsic(role = task_join)]\n"
                        "fn __zom_bad_join(handle: i32) -> i64;\n")
              .asBytes())});
  ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleSignatureMismatch) == 1);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicDeclarationOutsideCore) == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleConflict) == 0);
}

// RFC 0066 G3: the task_spawn role returns a one-i64-argument nominal handle.
// Returning the bare i64 primitive instead fails the handle-shape arm of the
// contract matcher with ZOM4138.
ZC_TEST("CompilerSession rejects a task_spawn intrinsic without a nominal handle") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, ""_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }

  auto coreInputs = core_library_test::coreSourceInputs();
  coreInputs.add(CoreSourceInput{
      zc::heapString("core.taskbadspawn"_zc), zc::heapString("core/taskbadspawn.zom"_zc),
      zc::heapArray<zc::byte>(
          zc::StringPtr("module taskbadspawn;\n\n#[zom::intrinsic(role = task_spawn)]\n"
                        "fn __zom_bad_spawn(entry: fn(i64) -> i64, argument: i64) -> i64;\n")
              .asBytes())});
  ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleSignatureMismatch) == 1);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleConflict) == 0);
}

// Positive control: a task_join declaration matching the exact
// `(i64) -> i64` contract passes the matcher and the whole check pipeline
// without a signature diagnostic.
ZC_TEST("CompilerSession accepts a task_join intrinsic matching its role contract") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, ""_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }

  auto coreInputs = core_library_test::coreSourceInputs();
  coreInputs.add(
      CoreSourceInput{zc::heapString("core.taskok"_zc), zc::heapString("core/taskok.zom"_zc),
                      zc::heapArray<zc::byte>(
                          zc::StringPtr("module taskok;\n\n#[zom::intrinsic(role = task_join)]\n"
                                        "fn __zom_ok_join(handle: i64) -> i64;\n")
                              .asBytes())});
  ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleSignatureMismatch) == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleConflict) == 0);
}

// Positive control for the task_spawn accept arm: the entry parameter is a
// non-raising `fn(i64) -> i64`, the second parameter is i64, and the result is
// a one-i64-argument nominal handle. All three contract shapes match, so the
// declaration passes the matcher and checks without a signature diagnostic.
ZC_TEST("CompilerSession accepts a task_spawn intrinsic matching its role contract") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, ""_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }

  auto coreInputs = core_library_test::coreSourceInputs();
  coreInputs.add(CoreSourceInput{
      zc::heapString("core.taskokspawn"_zc), zc::heapString("core/taskokspawn.zom"_zc),
      zc::heapArray<zc::byte>(
          zc::StringPtr("module taskokspawn;\n\nclass Task<T> { handle: i64, }\n\n"
                        "#[zom::intrinsic(role = task_spawn)]\n"
                        "fn __zom_ok_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;\n")
              .asBytes())});
  ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleSignatureMismatch) == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleConflict) == 0);
}

void installCoreTaskModule(CompilerSession& session) {
  auto coreInputs = core_library_test::coreSourceInputs();
  coreInputs.add(CoreSourceInput{zc::heapString("core.task"_zc), zc::heapString("core/task.zom"_zc),
                                 zc::heapArray<zc::byte>(zc::StringPtr(R"zom(module task;
import marker::{Copy};

export class Task<T> {
  private handle: i64,
  public fn join(#[zom::param::move] this) -> i64 { return __zom_task_join(this.handle); }
}

impl !Copy for Task<i64>;

#[zom::intrinsic(role = task_spawn)]
fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;
#[zom::intrinsic(role = task_join)]
fn __zom_task_join(handle: i64) -> i64;
)zom"_zc)
                                                             .asBytes())});
  ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));
}

ZC_TEST("CompilerSession rejects mutable module bindings in task-capable crates") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  const zc::StringPtr sourceText = R"zom(import core::task::{Task};

mut counter: i32 = 1;

fn compute(value: i64) -> i64 { return value + 1; }

fn main() -> i32 {
  let work = spawn compute(21);
  let result = work.join();
  return 0;
}
)zom"_zc;
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, sourceText));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCoreTaskModule(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 1);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleSignatureMismatch) == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::IntrinsicRoleConflict) == 0);
  const auto spawnOffset = ZC_REQUIRE_NONNULL(sourceText.find("spawn"_zc));
  for (const auto& diagnostic : finalizedDiagnostics(session).authoritative().diagnostics()) {
    if (diagnostic.code() != diagnostics::DiagID::MutableGlobalAcrossTasks) continue;
    auto location = session.resolve(diagnostic.primary());
    const auto& resolved = ZC_REQUIRE_NONNULL(location);
    ZC_EXPECT(resolved.source == sourceText.asBytes());
    ZC_EXPECT(resolved.range.byteStart == spawnOffset);
  }
}

ZC_TEST("CompilerSession rejects non-Sync immutable module access in spawn task-capable crates") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
import core::task::{Task};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn compute(value: i64) -> i64 { return value + 1; }
fn main() -> i32 {
  let work = spawn compute(21);
  let result = work.join();
  let copy = cell;
  return 0;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
import core::task::{Task};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn compute(value: i64) -> i64 { return value + 1; }
fn main() -> i32 {
  let work = spawn compute(21);
  let result = work.join();
  let reference = &cell;
  return 0;
}
)zom"_zc,
  };
  for (const auto sourceText : sources) {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        resolvedSourceSnapshots("app"_zc, sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCoreTaskModule(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::CrossTaskShareNotSync) == 1);
    ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
  }
}

ZC_TEST("CompilerSession anchors cross-module mutable-task conflicts by module order") {
  for (const bool mutableInMain : {false, true}) {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        moduleTaskAnchorSnapshots(mutableInMain));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 1);
    const zc::StringPtr mainSource =
        mutableInMain
            ? "import app::child;\nmut counter: i32 = 1;\nfn main() -> i32 { return 0; }\n"_zc
            : "import app::child;\nfn main() -> i32 { let value = scope { let x: i32 = 1; x }; "
              "return value; }\n"_zc;
    const auto expectedOffset =
        ZC_REQUIRE_NONNULL(mainSource.find(mutableInMain ? "counter"_zc : "scope"_zc));
    for (const auto& diagnostic : finalizedDiagnostics(session).authoritative().diagnostics()) {
      if (diagnostic.code() != diagnostics::DiagID::MutableGlobalAcrossTasks) continue;
      auto location = session.resolve(diagnostic.primary());
      const auto& resolved = ZC_REQUIRE_NONNULL(location);
      ZC_EXPECT(resolved.source == mainSource.asBytes());
      ZC_EXPECT(resolved.range.byteStart == expectedOffset);
    }
  }
}

ZC_TEST("CompilerSession discovers generated modules from frozen build-script outputs") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry, true), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc, true),
      generatedImportSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  RecordingPlanExecutor executor("module output_mod;\nlet generated_value = 1;"_zc);
  ZC_REQUIRE(session.executeBuildScripts(executor) == zc::none);
  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_EXPECT(userParsedModuleCount(session) == 2);
  ZC_EXPECT(coreParsedModuleCount(session) == 3);
  auto graphLease = session.materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  ZC_EXPECT(userGraphModuleCount(graph) == 2);
  ZC_EXPECT(coreGraphModuleCount(graph) == 3);
  ZC_EXPECT(userGraphSourceCount(graph) == 2);
  ZC_EXPECT(coreGraphSourceCount(graph) == 3);
  ZC_EXPECT(userGraphEdgeCount(graph) == 3);
  ZC_EXPECT(userGraphEdgeCount(graph, identity::ModuleDependencyKind::Import) == 1);
  ZC_EXPECT(coreGraphEdgeCount(graph) == 1);
}

ZC_TEST("CompilerSession binds dependency modules before their requesters") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), moduleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  auto graphLease = session.materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  zc::Maybe<const workspace::module_graph_query::MaterializedModuleDependencyEdge&>
      explicitDependency;
  for (const auto& edge : graph.requestEdges()) {
    if (edge.request().dependencyKind() != identity::ModuleDependencyKind::Import) { continue; }
    ZC_REQUIRE(explicitDependency == zc::none);
    explicitDependency = edge;
  }
  ZC_REQUIRE(explicitDependency != zc::none);
  ZC_REQUIRE(session.bindSources());
  auto authority = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto& retainedAuthority = ZC_REQUIRE_NONNULL(authority);
  const auto bindings = retainedAuthority.modules();
  ZC_REQUIRE(bindings.size() == 5);
  for (const auto& binding : bindings) {
    ZC_EXPECT(binding.bindingSurface().sourceModule() == binding.module());
  }

  auto dependency = retainedAuthority.module(ZC_REQUIRE_NONNULL(explicitDependency).dependency());
  auto requester = retainedAuthority.module(ZC_REQUIRE_NONNULL(explicitDependency).requester());
  ZC_REQUIRE(dependency != zc::none);
  ZC_REQUIRE(requester != zc::none);

  const auto& materializedGraph = retainedAuthority.graphLease().capability();
  const auto& components = materializedGraph.witness().scc().components();
  zc::Maybe<size_t> dependencyComponentIndex;
  zc::Maybe<size_t> requesterComponentIndex;
  for (size_t componentIndex = 0; componentIndex < components.size(); ++componentIndex) {
    for (const auto& module : components[componentIndex].modules()) {
      if (module.encode().asPtr() == ZC_REQUIRE_NONNULL(dependency).key().encode().asPtr()) {
        ZC_REQUIRE(dependencyComponentIndex == zc::none);
        dependencyComponentIndex = componentIndex;
      }
      if (module.encode().asPtr() == ZC_REQUIRE_NONNULL(requester).key().encode().asPtr()) {
        ZC_REQUIRE(requesterComponentIndex == zc::none);
        requesterComponentIndex = componentIndex;
      }
    }
  }
  ZC_REQUIRE(dependencyComponentIndex != zc::none);
  ZC_REQUIRE(requesterComponentIndex != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dependencyComponentIndex) <
            ZC_REQUIRE_NONNULL(requesterComponentIndex));
}

ZC_TEST("CompilerSession projects explicit imported module targets") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), moduleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());

  bool foundExplicitModuleTarget = false;
  for (const auto& view : session.getImportedSignatureViews()) {
    for (const auto& imported : view.modules()) {
      if (imported.origin() != checker::cross_module::SignatureViewOrigin::ExplicitImport) {
        continue;
      }
      ZC_REQUIRE(imported.moduleTargets().size() == 1);
      foundExplicitModuleTarget = true;
    }
  }
  ZC_EXPECT(foundExplicitModuleTarget);
}

ZC_TEST("CompilerSession projects explicit imported definition signatures") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(packageBase("app"_zc),
                                                             definitionImportSnapshot()));
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), zc::mv(snapshots));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());

  bool foundExplicitDefinition = false;
  for (const auto& view : session.getImportedSignatureViews()) {
    for (const auto& imported : view.modules()) {
      if (imported.origin() != checker::cross_module::SignatureViewOrigin::ExplicitImport ||
          imported.authorizedRoots().size() == 0) {
        continue;
      }
      ZC_EXPECT(imported.lookupDefinitions().size() == 2);
      foundExplicitDefinition = true;
    }
  }
  ZC_EXPECT(foundExplicitDefinition);
}

ZC_TEST("CompilerSession stages the complete source snapshot root with module topology") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), moduleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  auto identities = checkerIdentityAuthority(session);
  const auto& graph = identities.graphLease().capability();
  ZC_REQUIRE(graph.sources().size() == 5);
  ZC_EXPECT(userGraphSourceCount(graph) == 2);
  ZC_EXPECT(coreGraphSourceCount(graph) == 3);
  ZC_EXPECT(identities.modules().size() == graph.modules().size());
  ZC_EXPECT(!session.hasDiagnosticErrors());
}

ZC_TEST("CompilerSession publishes the complete canonical Checker rail for an empty module") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, ""_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  auto identities = checkerIdentityAuthority(session);
  const auto boundModules = identities.modules();
  ZC_REQUIRE(identities.modules().size() == boundModules.size());
  const auto& graphModules = identities.graphLease().capability().modules();
  ZC_REQUIRE(identities.modules().size() == graphModules.size());
  for (size_t index = 0; index < graphModules.size(); ++index) {
    ZC_EXPECT(identities.modules()[index].module() == graphModules[index].handle());
  }
  for (const auto& boundModule : boundModules) {
    ZC_EXPECT(identities.boundModule(boundModule.module()) != zc::none);
  }
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(session.getVerifiedSignatureFacts().size() == 1);
  ZC_EXPECT(session.getImportedSignatureViews().size() == 1);
  ZC_EXPECT(session.getVerifiedModuleInterfaces().size() == 1);
  ZC_EXPECT(session.getFrozenCoherenceView() != zc::none);
  ZC_EXPECT(session.getCheckedFactsRepository() != zc::none);
  ZC_EXPECT(session.getCheckedEvidenceLeases().size() == 1);
  ZC_REQUIRE(session.getVerifiedDispatchFacts().size() == 1);
  ZC_EXPECT(session.getVerifiedDispatchFacts()[0].facts().size() == 0);
  ZC_REQUIRE(session.getBorrowEvidenceRepository() != zc::none);
  ZC_REQUIRE(session.getVerifiedHirModules().size() == 1);
  const auto& hirModule = session.getVerifiedHirModules()[0];
  ZC_EXPECT(isUserBoundModule(identities, hirModule.module()));
  ZC_EXPECT(hirModule.declarations().size() == 0);
  ZC_EXPECT(hirModule.borrowEvidenceLease().key().revision.digest() ==
            hirModule.borrowEvidenceRevision().digest());
  ZC_IF_SOME(repository, session.getBorrowEvidenceRepository()) {
    const auto capability = repository.capability();
    const auto evidence = capability.lookup(hirModule.borrowEvidenceLease());
    ZC_REQUIRE(evidence.isResolved());
    ZC_EXPECT(evidence.evidence().revision().digest() ==
              hirModule.borrowEvidenceRevision().digest());
  }
  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  const auto& builtMir = session.getOwnershipCheckedMirModules()[0].builtMir();
  ZC_EXPECT(isUserBoundModule(identities, builtMir.module()));
  ZC_EXPECT(builtMir.module() == hirModule.module());
  ZC_EXPECT(builtMir.functions().size() == 0);
  ZC_EXPECT(builtMir.borrowEvidenceRevision().digest() ==
            hirModule.borrowEvidenceRevision().digest());
  ZC_IF_SOME(repository, session.getBorrowEvidenceRepository()) {
    const auto capability = repository.capability();
    const auto evidence = capability.lookup(builtMir.borrowEvidenceLease());
    ZC_REQUIRE(evidence.isResolved());
    ZC_EXPECT(evidence.evidence().revision().digest() ==
              builtMir.borrowEvidenceRevision().digest());
  }
  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
}

ZC_TEST("Checker identity authority retains materialized modules after session teardown") {
  zc::Maybe<checker::CheckerIdentityAuthority> retainedAuthority;
  {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        resolvedSourceSnapshots("app"_zc, ""_zc));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_REQUIRE(session.checkSources());
    retainedAuthority = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(retainedAuthority != zc::none);
  }

  const auto& authority = ZC_REQUIRE_NONNULL(retainedAuthority);
  const auto& graph = authority.graphLease().capability();
  ZC_REQUIRE(authority.modules().size() == graph.modules().size());
  for (size_t index = 0; index < authority.modules().size(); ++index) {
    const auto& boundModule = authority.modules()[index];
    ZC_EXPECT(boundModule.module() == graph.modules()[index].handle());
    ZC_EXPECT(boundModule.tree().contains(boundModule.tree().root()));
  }
}

ZC_TEST("Module interfaces retain materialized module leases after session teardown") {
  zc::Maybe<checker::CheckerBoundModuleView> retainedBoundModule;
  {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        resolvedSourceSnapshots("app"_zc, ""_zc));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_REQUIRE(session.checkSources());
    const auto interfaces = session.getVerifiedModuleInterfaces();
    ZC_REQUIRE(interfaces.size() == 1);
    retainedBoundModule = interfaces[0].retainBoundModule();
  }

  const auto& boundModule = ZC_REQUIRE_NONNULL(retainedBoundModule);
  ZC_EXPECT(boundModule.semanticContext().isValid());
  ZC_EXPECT(boundModule.tree().contains(boundModule.tree().root()));
  ZC_EXPECT(boundModule.parsedModule().tree().contains(boundModule.tree().root()));
}

ZC_TEST("CompilerSession retains prelude marker signature lineage after local shadowing") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "interface Copy {}\ninterface Linear {}\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());
  {
    auto identities = checkerIdentityAuthority(session);
    const auto& bound = soleUserBoundModule(identities);
    const auto& boundView = checkerBoundModule(identities, bound.module());
    ZC_REQUIRE(boundView.preludeSurface() != zc::none);
    const auto& fingerprint = identities.fingerprint();
    const auto boundModuleIndices = dependencyOrderedBoundModuleIndices(identities);
    ZC_IF_SOME(constSemanticTypes, session.getSemanticTypeStore()) {
      auto& semanticTypes = const_cast<type::SemanticTypeStore&>(constSemanticTypes);
      zc::Vector<ownership::AdmittedBoundModule> admittedMarkerModules(boundModuleIndices.size());
      zc::Vector<checker::signature::MarkerShapeModuleInput> markerInputs(
          boundModuleIndices.size());
      for (const auto candidateIndex : boundModuleIndices) {
        const auto& candidate = identities.modules()[candidateIndex];
        auto admission = ownership::SurfaceAdmissionBuilder::admit(
            checkerBoundModule(identities, candidate.module()).retain());
        ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
        admittedMarkerModules.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
        markerInputs.add(checker::signature::MarkerShapeModuleInput{admittedMarkerModules.back()});
      }
      auto shapeResult = checker::signature::MarkerShapeInventoryBuilder::build(
          session.getSemanticContextBrand(), fingerprint, bound.module(), markerInputs.asPtr(),
          identities);
      ZC_REQUIRE(shapeResult.is<checker::signature::VerifiedMarkerShapeInventory>());
      auto shapes = zc::mv(shapeResult).get<checker::signature::VerifiedMarkerShapeInventory>();

      zc::Vector<identity::ModuleId> authorizedPreludeModules;
      ZC_IF_SOME(surface, bound.preludeSurface()) { authorizedPreludeModules.add(surface.module); }
      auto policyResult = checker::signature::MarkerPolicyRegistryBuilder::build(
          bound.module(), checker::signature::MarkerPolicyConfiguration::explicitOnly(), shapes,
          authorizedPreludeModules.asPtr(), identities);
      ZC_REQUIRE(policyResult.is<checker::signature::VerifiedMarkerPolicyRegistry>());
      auto policies = zc::mv(policyResult).get<checker::signature::VerifiedMarkerPolicyRegistry>();

      zc::Vector<checker::signature::VerifiedSignatureFacts> signatures;
      zc::Vector<checker::cross_module::ImportedSignatureView> importedViews;
      zc::Vector<interface::VerifiedModuleInterface> interfaces;
      zc::Maybe<size_t> userModuleIndex;
      for (const auto candidateIndex : boundModuleIndices) {
        const auto& candidate = identities.modules()[candidateIndex];
        auto admission = ownership::SurfaceAdmissionBuilder::admit(
            checkerBoundModule(identities, candidate.module()).retain());
        ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
        auto admitted = zc::mv(admission).get<ownership::AdmittedBoundModule>();
        auto signatureResult = checker::signature::SignatureFactsBuilder::build(
            checker::signature::SignatureFactsBuildInput{admitted, semanticTypes, shapes, policies,
                                                         identities});
        ZC_REQUIRE(signatureResult.is<checker::signature::VerifiedSignatureFacts>());
        signatures.add(zc::mv(signatureResult).get<checker::signature::VerifiedSignatureFacts>());

        zc::Vector<interface::VerifiedInterfaceSource> interfaceSources(interfaces.size());
        for (const auto& interface : interfaces) {
          interfaceSources.add(interface::VerifiedInterfaceSource{interface});
        }
        auto importedResult = interface::ImportedSignatureViewProjector::build(
            admitted, interfaceSources.asPtr(), semanticTypes, identities);
        ZC_REQUIRE(importedResult != zc::none);
        ZC_IF_SOME(view, importedResult) { importedViews.add(zc::mv(view)); }

        const auto& moduleSignatures = signatures.back();
        const auto& imported = importedViews.back();
        auto borrowResult = checker::borrow::BorrowInterfaceBuilder::build(
            checker::borrow::BorrowInterfaceBuildInput{
                session.getSemanticContextBrand(), fingerprint, candidate.module(),
                moduleSignatures.revision(), imported.revision(), moduleSignatures.signatures(),
                zc::ArrayPtr<const checker::signature::SemanticSignature>(), identities,
                semanticTypes});
        ZC_REQUIRE(borrowResult.is<checker::borrow::VerifiedBorrowInterfaceSurface>());
        auto interfaceResult =
            interface::ModuleInterfaceVerifier::build(interface::ModuleInterfaceBuildInput{
                admitted, moduleSignatures, imported, policies,
                zc::mv(borrowResult).get<checker::borrow::VerifiedBorrowInterfaceSurface>(),
                semanticTypes, identities});
        ZC_REQUIRE(interfaceResult.is<interface::VerifiedModuleInterface>());
        interfaces.add(zc::mv(interfaceResult).get<interface::VerifiedModuleInterface>());
        if (candidate.module() == bound.module()) {
          ZC_REQUIRE(userModuleIndex == zc::none);
          userModuleIndex = importedViews.size() - 1;
        }
      }

      ZC_REQUIRE(userModuleIndex != zc::none);
      ZC_IF_SOME(index, userModuleIndex) {
        const auto& view = importedViews[index];
        ZC_EXPECT(view.requester() == bound.module());
        ZC_REQUIRE(view.modules().size() == 1);
        const auto& prelude = view.modules()[0];
        ZC_IF_SOME(surface, boundView.preludeSurface()) {
          ZC_EXPECT(prelude.sourceModule() == surface.module);
          const auto& surfaceRevision = prelude.bindingSurfaceRevision().variant();
          ZC_EXPECT(surfaceRevision.value.digest() == surface.surface.revision().digest());
        }
        ZC_EXPECT(prelude.origin() == checker::cross_module::SignatureViewOrigin::Prelude);
        ZC_EXPECT(prelude.authorizedRoots().size() == 4);
        ZC_EXPECT(prelude.lookupDefinitions().size() == 4);
        for (const auto& definition : prelude.lookupDefinitions()) {
          const auto& payload = definition.payload.variant();
          ZC_REQUIRE(payload.is<checker::signature::InterfaceSignature>());
          ZC_EXPECT(payload.get<checker::signature::InterfaceSignature>().markerOnly);
          const auto record = identities.definition(definition.definition);
          ZC_EXPECT(ZC_REQUIRE_NONNULL(record).record().module().crate().unit().kind() ==
                    identity::CompilationUnitKind::Toolchain);
        }
        ZC_EXPECT(prelude.supportDefinitions().size() == 0);
        ZC_EXPECT(prelude.moduleTargets().size() == 0);
      }
    }
  }
}

ZC_TEST("CompilerSession projects core prelude re-exports through the prelude surface") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots(
          "app"_zc, "import core::prelude::{Copy, Linear};\n\nconst value: i32 = 1;\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());

  auto identities = checkerIdentityAuthority(session);
  const auto& bound = soleUserBoundModule(identities);
  const auto& boundView = checkerBoundModule(identities, bound.module());
  const auto views = session.getImportedSignatureViews();
  ZC_REQUIRE(views.size() == 1);
  ZC_REQUIRE(views[0].modules().size() == 1);
  const auto& prelude = views[0].modules()[0];
  ZC_REQUIRE(boundView.preludeSurface() != zc::none);
  ZC_IF_SOME(surface, boundView.preludeSurface()) {
    ZC_EXPECT(prelude.sourceModule() == surface.module);
    const auto& preludeRevision = prelude.bindingSurfaceRevision().variant().value;
    ZC_REQUIRE(prelude.authorizedRoots().size() == 6);
    ZC_REQUIRE(prelude.lookupDefinitions().size() == 4);
    for (const auto& root : prelude.authorizedRoots()) {
      ZC_EXPECT(root.sourceModule != prelude.sourceModule());
      const auto& rootSurfaceRevision = root.bindingSurfaceRevision.variant();
      ZC_EXPECT(rootSurfaceRevision.value.digest() == preludeRevision.digest());
    }
  }
}

ZC_TEST("MarkerProofEngine resolves explicit builtin and structural evidence") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots(
          "app"_zc,
          "interface Structural {}\ninterface Explicit {}\ninterface Negative {}\n"
          "unsafe impl Explicit for i32;\nimpl !Negative for bool;\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);
  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());
  auto identities = checkerIdentityAuthority(session);
  {
    ZC_REQUIRE(userBoundModuleCount(identities) == 1);
    ZC_REQUIRE(coreBoundModuleCount(identities) == 3);
    const auto& boundModule = soleUserBoundModule(identities);
    ZC_REQUIRE(session.checkSources());
    auto standardMarkers = core_library_test::standardMarkerAuthority(session);
    ZC_REQUIRE(standardMarkers != zc::none);
    auto checkerBound = identities.boundModule(boundModule.module());
    ZC_REQUIRE(checkerBound != zc::none);
    const auto& boundView = ZC_REQUIRE_NONNULL(checkerBound);
    const auto& fingerprint = identities.fingerprint();
    const auto boundModuleIndices = dependencyOrderedBoundModuleIndices(identities);
    ZC_IF_SOME(constSemanticTypes, session.getSemanticTypeStore()) {
      auto& semanticTypes = const_cast<type::SemanticTypeStore&>(constSemanticTypes);
      zc::Vector<ownership::AdmittedBoundModule> admittedShapeModules(boundModuleIndices.size());
      zc::Vector<checker::signature::MarkerShapeModuleInput> shapeInputs(boundModuleIndices.size());
      for (const auto candidateIndex : boundModuleIndices) {
        const auto& candidate = identities.modules()[candidateIndex];
        auto admission = ownership::SurfaceAdmissionBuilder::admit(
            checkerBoundModule(identities, candidate.module()).retain());
        ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
        admittedShapeModules.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
        shapeInputs.add(checker::signature::MarkerShapeModuleInput{admittedShapeModules.back()});
      }
      auto shapeResult = checker::signature::MarkerShapeInventoryBuilder::build(
          session.getSemanticContextBrand(), fingerprint, boundModule.module(), shapeInputs.asPtr(),
          identities);
      ZC_REQUIRE(shapeResult.is<checker::signature::VerifiedMarkerShapeInventory>());
      auto shapes = zc::mv(shapeResult).get<checker::signature::VerifiedMarkerShapeInventory>();

      identity::DefId structuralMarker;
      zc::Maybe<identity::DefinitionKey> structuralMarkerKey;
      for (const auto& signatureDefinition : boundModule.definitions().definitions()) {
        if (signatureDefinition.record.name() == "Structural"_zc) {
          ZC_REQUIRE(!structuralMarker.isValid());
          auto authorityDefinition = identities.definition(signatureDefinition.key);
          ZC_REQUIRE(authorityDefinition != zc::none);
          ZC_IF_SOME(entry, authorityDefinition) { structuralMarker = entry.handle(); }
          structuralMarkerKey = signatureDefinition.key.clone();
        }
      }
      ZC_REQUIRE(structuralMarker.isValid());
      ZC_REQUIRE(structuralMarkerKey != zc::none);
      zc::Vector<checker::signature::MarkerPolicyConfigurationEntry> policyEntries;
      ZC_IF_SOME(key, structuralMarkerKey) {
        zc::Vector<checker::signature::MarkerStructuralSubject> structuralSubjects;
        structuralSubjects.add(checker::signature::MarkerStructuralSubject::Tuple);
        structuralSubjects.add(checker::signature::MarkerStructuralSubject::Object);
        structuralSubjects.add(checker::signature::MarkerStructuralSubject::FixedArray);
        zc::Vector<checker::signature::PrimitiveKind> builtinPrimitives;
        builtinPrimitives.add(checker::signature::PrimitiveKind::I32);
        zc::Vector<checker::signature::MarkerPolicyReferenceConfiguration> referenceRequirements;
        referenceRequirements.add(checker::signature::MarkerPolicyReferenceConfiguration{
            checker::signature::Mutability::Const, key.clone()});
        policyEntries.add(checker::signature::MarkerPolicyConfigurationEntry{
            key.clone(), zc::mv(structuralSubjects), zc::mv(builtinPrimitives),
            zc::mv(referenceRequirements), zc::Vector<type::semantic::Mutability>()});
      }
      auto configuration =
          checker::signature::MarkerPolicyConfiguration::from(zc::mv(policyEntries));
      ZC_REQUIRE(configuration != zc::none);
      zc::Vector<identity::ModuleId> authorizedPreludeModules;
      authorizedPreludeModules.add(boundModule.module());
      zc::Maybe<checker::signature::VerifiedMarkerPolicyRegistry> policies;
      ZC_IF_SOME(value, configuration) {
        auto policyResult = checker::signature::MarkerPolicyRegistryBuilder::build(
            boundModule.module(), value, shapes, authorizedPreludeModules.asPtr(), identities);
        ZC_REQUIRE(policyResult.is<checker::signature::VerifiedMarkerPolicyRegistry>());
        policies = zc::mv(policyResult).get<checker::signature::VerifiedMarkerPolicyRegistry>();
      }
      ZC_IF_SOME(policy, policies) {
        zc::Vector<checker::signature::VerifiedSignatureFacts> signatureFacts;
        zc::Vector<checker::cross_module::ImportedSignatureView> importedViews;
        zc::Vector<interface::VerifiedModuleInterface> interfaces;
        zc::Maybe<size_t> userModuleIndex;
        for (const auto candidateIndex : boundModuleIndices) {
          const auto& candidate = identities.modules()[candidateIndex];
          auto admission = ownership::SurfaceAdmissionBuilder::admit(
              checkerBoundModule(identities, candidate.module()).retain());
          ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
          auto admitted = zc::mv(admission).get<ownership::AdmittedBoundModule>();
          auto signatureResult = checker::signature::SignatureFactsBuilder::build(
              checker::signature::SignatureFactsBuildInput{admitted, semanticTypes, shapes, policy,
                                                           identities});
          ZC_REQUIRE(signatureResult.is<checker::signature::VerifiedSignatureFacts>());
          signatureFacts.add(
              zc::mv(signatureResult).get<checker::signature::VerifiedSignatureFacts>());

          zc::Vector<interface::VerifiedInterfaceSource> interfaceSources(interfaces.size());
          for (const auto& interface : interfaces) {
            interfaceSources.add(interface::VerifiedInterfaceSource{interface});
          }
          auto importedResult = interface::ImportedSignatureViewProjector::build(
              admitted, interfaceSources.asPtr(), semanticTypes, identities);
          ZC_REQUIRE(importedResult != zc::none);
          ZC_IF_SOME(imported, importedResult) { importedViews.add(zc::mv(imported)); }
          const auto& signatures = signatureFacts.back();
          const auto& imported = importedViews.back();
          auto borrowResult = checker::borrow::BorrowInterfaceBuilder::build(
              checker::borrow::BorrowInterfaceBuildInput{
                  session.getSemanticContextBrand(), fingerprint, candidate.module(),
                  signatures.revision(), imported.revision(), signatures.signatures(),
                  zc::ArrayPtr<const checker::signature::SemanticSignature>(), identities,
                  semanticTypes});
          ZC_REQUIRE(borrowResult.is<checker::borrow::VerifiedBorrowInterfaceSurface>());
          auto interfaceResult =
              interface::ModuleInterfaceVerifier::build(interface::ModuleInterfaceBuildInput{
                  admitted, signatures, imported, policy,
                  zc::mv(borrowResult).get<checker::borrow::VerifiedBorrowInterfaceSurface>(),
                  semanticTypes, identities});
          ZC_REQUIRE(interfaceResult.is<interface::VerifiedModuleInterface>());
          interfaces.add(zc::mv(interfaceResult).get<interface::VerifiedModuleInterface>());
          if (candidate.module() == boundModule.module()) {
            ZC_REQUIRE(userModuleIndex == zc::none);
            userModuleIndex = interfaces.size() - 1;
          }
        }
        ZC_REQUIRE(interfaces.size() == identities.modules().size());
        ZC_REQUIRE(signatureFacts.size() == interfaces.size());
        ZC_REQUIRE(importedViews.size() == interfaces.size());
        ZC_REQUIRE(userModuleIndex != zc::none);
        auto coherenceResult = interface::CoherenceBuilder::build(
            interface::CoherenceBuildInput{session.getSemanticContextBrand(), fingerprint, policy,
                                           interfaces.asPtr(), identities});
        ZC_REQUIRE(coherenceResult.is<checker::coherence::CoherenceFrozen>());
        auto coherence = zc::mv(coherenceResult).get<checker::coherence::CoherenceFrozen>();

        ZC_IF_SOME(index, userModuleIndex) {
          const auto& signatures = signatureFacts[index];
          const auto& imported = importedViews[index];

          auto admittedI32 = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
              type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
          ZC_REQUIRE(admittedI32.is<type::semantic::CanonicalTypeData>());
          auto internedI32 =
              semanticTypes.intern(zc::mv(admittedI32).get<type::semantic::CanonicalTypeData>());
          ZC_REQUIRE(internedI32.is<type::SemanticTypeInterned>());
          const auto i32 = internedI32.get<type::SemanticTypeInterned>().id;
          zc::Vector<identity::SemanticTypeId> tupleElements;
          tupleElements.add(i32);
          tupleElements.add(i32);
          auto admittedTuple = semanticTypes.canonicalizeClosed(
              type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(tupleElements)}));
          ZC_REQUIRE(admittedTuple.is<type::semantic::CanonicalTypeData>());
          auto internedTuple =
              semanticTypes.intern(zc::mv(admittedTuple).get<type::semantic::CanonicalTypeData>());
          ZC_REQUIRE(internedTuple.is<type::SemanticTypeInterned>());
          const auto tuple = internedTuple.get<type::SemanticTypeInterned>().id;
          zc::Vector<type::semantic::ObjectFieldData> objectFields;
          objectFields.add(type::semantic::ObjectFieldData{
              scalar<identity::SemanticIdentifier>("field"_zc), i32,
              type::semantic::Mutability::Const, type::semantic::FieldPresence::Required});
          auto admittedObject = semanticTypes.canonicalizeClosed(
              type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(objectFields)}));
          ZC_REQUIRE(admittedObject.is<type::semantic::CanonicalTypeData>());
          auto internedObject =
              semanticTypes.intern(zc::mv(admittedObject).get<type::semantic::CanonicalTypeData>());
          ZC_REQUIRE(internedObject.is<type::SemanticTypeInterned>());
          const auto object = internedObject.get<type::SemanticTypeInterned>().id;
          auto admittedArray = semanticTypes.canonicalizeClosed(
              type::semantic::TypeData(type::semantic::FixedArrayTypeData{i32, 4}));
          ZC_REQUIRE(admittedArray.is<type::semantic::CanonicalTypeData>());
          auto internedArray =
              semanticTypes.intern(zc::mv(admittedArray).get<type::semantic::CanonicalTypeData>());
          ZC_REQUIRE(internedArray.is<type::SemanticTypeInterned>());
          const auto array = internedArray.get<type::SemanticTypeInterned>().id;
          auto admittedReference = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
              type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, i32}));
          ZC_REQUIRE(admittedReference.is<type::semantic::CanonicalTypeData>());
          auto internedReference = semanticTypes.intern(
              zc::mv(admittedReference).get<type::semantic::CanonicalTypeData>());
          ZC_REQUIRE(internedReference.is<type::SemanticTypeInterned>());
          const auto reference = internedReference.get<type::SemanticTypeInterned>().id;
          auto admittedMutableReference = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
              type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, i32}));
          ZC_REQUIRE(admittedMutableReference.is<type::semantic::CanonicalTypeData>());
          auto internedMutableReference = semanticTypes.intern(
              zc::mv(admittedMutableReference).get<type::semantic::CanonicalTypeData>());
          ZC_REQUIRE(internedMutableReference.is<type::SemanticTypeInterned>());
          const auto mutableReference =
              internedMutableReference.get<type::SemanticTypeInterned>().id;

          auto inventoryResult = checker::body::BodyFactRequirementInventoryBuilder::build(
              {boundView, identities, semanticTypes});
          ZC_REQUIRE(inventoryResult.is<checker::body::VerifiedBodyFactRequirementInventory>());
          auto inventory =
              zc::mv(inventoryResult).get<checker::body::VerifiedBodyFactRequirementInventory>();
          auto crate = identities.crate(boundModule.crate());
          ZC_REQUIRE(crate != zc::none);
          ZC_IF_SOME(value, crate) {
            checker::body::BodyCheckingInput bodyInput{boundView.retain(),
                                                       identities,
                                                       policy,
                                                       ZC_REQUIRE_NONNULL(standardMarkers),
                                                       signatures,
                                                       imported,
                                                       coherence.view,
                                                       semanticTypes,
                                                       inventory,
                                                       value.key().semanticOptions()};
            auto proofInput = checker::marker::MarkerProofInput::from(bodyInput);
            ZC_REQUIRE(proofInput != zc::none);
            ZC_IF_SOME(value, proofInput) {
              checker::marker::MarkerProofEngine engine(zc::mv(value));
              auto builtin = engine.prove(structuralMarker, i32);
              ZC_REQUIRE(builtin.is<checker::marker::MarkerProofPositive>());
              ZC_EXPECT(builtin.get<checker::marker::MarkerProofPositive>()
                            .proof.evidence.variant()
                            .is<checker::signature::BuiltinMarkerEvidence>());

              auto structural = engine.prove(structuralMarker, tuple);
              ZC_REQUIRE(structural.is<checker::marker::MarkerProofPositive>());
              const auto& structuralEvidence =
                  structural.get<checker::marker::MarkerProofPositive>()
                      .proof.evidence.variant()
                      .get<checker::signature::StructuralMarkerEvidence>();
              ZC_EXPECT(structuralEvidence.components.size() == 2);

              auto objectProof = engine.prove(structuralMarker, object);
              ZC_REQUIRE(objectProof.is<checker::marker::MarkerProofPositive>());
              ZC_EXPECT(objectProof.get<checker::marker::MarkerProofPositive>()
                            .proof.evidence.variant()
                            .get<checker::signature::StructuralMarkerEvidence>()
                            .components.size() == 1);

              auto arrayProof = engine.prove(structuralMarker, array);
              ZC_REQUIRE(arrayProof.is<checker::marker::MarkerProofPositive>());
              ZC_EXPECT(arrayProof.get<checker::marker::MarkerProofPositive>()
                            .proof.evidence.variant()
                            .get<checker::signature::StructuralMarkerEvidence>()
                            .components.size() == 1);

              auto referenceProof = engine.prove(structuralMarker, reference);
              ZC_REQUIRE(referenceProof.is<checker::marker::MarkerProofPositive>());
              const auto& referenceEvidence =
                  referenceProof.get<checker::marker::MarkerProofPositive>()
                      .proof.evidence.variant()
                      .get<checker::signature::StructuralMarkerEvidence>();
              ZC_REQUIRE(referenceEvidence.components.size() == 1);
              ZC_EXPECT(referenceEvidence.components[0].supportingFact.marker == structuralMarker);
              ZC_EXPECT(referenceEvidence.components[0].supportingFact.subject == i32);

              auto unsupportedReference = engine.prove(structuralMarker, mutableReference);
              ZC_EXPECT(unsupportedReference.is<checker::marker::MarkerProofUnsatisfied>());

              for (const auto& fact : signatures.markerFacts()) {
                auto explicitResult = engine.prove(fact.key.marker, fact.key.subject);
                if (fact.polarity == checker::signature::Polarity::Positive) {
                  ZC_EXPECT(explicitResult.is<checker::marker::MarkerProofPositive>());
                } else {
                  ZC_EXPECT(explicitResult.is<checker::marker::MarkerProofNegative>());
                }
              }
            }
          }
        }
      }
    }
  }
}

ZC_TEST("CompilerSession publishes scalar initializer definition and pattern facts") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "let value = 0;"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());
  const auto leases = session.getCheckedEvidenceLeases();
  ZC_REQUIRE(leases.size() == 1);
  ZC_REQUIRE(session.getVerifiedDispatchFacts().size() == 1);
  ZC_EXPECT(session.getVerifiedDispatchFacts()[0].facts().size() == 0);
  ZC_REQUIRE(session.getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session.getVerifiedHirModules()[0].declarations().size() == 1);
  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  const auto& builtMir = session.getOwnershipCheckedMirModules()[0].builtMir();
  ZC_EXPECT(builtMir.functions().size() == 0);
  ZC_REQUIRE(builtMir.globals().size() == 1);
  const auto& global = builtMir.globals()[0];
  ZC_EXPECT(global.definition == session.getVerifiedHirModules()[0].declarations()[0].definition);
  ZC_EXPECT(global.definitionKind == identity::DefinitionKind::Static);
  ZC_EXPECT(global.mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(global.sourceOrdinal == 0);
  ZC_EXPECT(global.linkage == mir::MirGlobalLinkage::Internal);
  ZC_EXPECT(global.visibility == mir::MirGlobalVisibility::Module);
  auto repository = session.getCheckedFactsRepository();
  ZC_REQUIRE(repository != zc::none);
  ZC_IF_SOME(value, repository) {
    auto facts = value.lookup(leases[0]);
    ZC_REQUIRE(facts != zc::none);
    ZC_IF_SOME(checked, facts) {
      ZC_EXPECT(checked.nodeTypes().size() == 1);
      ZC_EXPECT(checked.definitionTypes().size() == 1);
      ZC_EXPECT(checked.literals().size() == 1);
      ZC_EXPECT(checked.patterns().size() == 1);
      ZC_EXPECT(checked.constants().size() == 1);
    }
  }
}

ZC_TEST("CompilerSession rejects goto and switch-int terminators in scalar initializer MIR") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "fn entry() -> i32 { let value = 0; return value; }"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());
  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  auto overlayInput =
      session.getOwnershipEventOverlayInput(session.getVerifiedHirModules()[0].module());
  ZC_REQUIRE(overlayInput != zc::none);
  ZC_IF_SOME(input, overlayInput) {
    const mir::BuiltMirInput mirInput{session.getVerifiedHirModules()[0], input.body, {}};

    auto gotoCandidate = mir::BuiltMirBuilder::build(mirInput);
    ZC_REQUIRE(gotoCandidate.isVerified());
    auto corruptedGoto = zc::mv(gotoCandidate).takeVerified();
    auto& gotoBlock = mir::BuiltMirTestAccess::functions(corruptedGoto)[0].blocks[0];
    gotoBlock.terminator = mir::MirTerminator::gotoTarget(
        ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(2)), gotoBlock.terminator.sourceSpan());
    auto gotoRejected = mir::BuiltMirVerifier::verify(zc::mv(corruptedGoto), mirInput);
    ZC_REQUIRE(gotoRejected.isIrInvariantRejected());
    ZC_REQUIRE(gotoRejected.invariantFailures().facts().size() == 1);
    ZC_EXPECT(gotoRejected.invariantFailures().facts()[0].kind() == ir::IrFailureKind::InvalidFact);

    auto switchCandidate = mir::BuiltMirBuilder::build(mirInput);
    ZC_REQUIRE(switchCandidate.isVerified());
    auto corruptedSwitch = zc::mv(switchCandidate).takeVerified();
    auto& switchFunction = mir::BuiltMirTestAccess::functions(corruptedSwitch)[0];
    auto& switchBlock = switchFunction.blocks[0];
    auto discriminant = mir::MirOperand::constant(
        switchFunction.resultType, checker::checked::CanonicalConstValue::boolean(true));
    zc::Vector<mir::MirSwitchIntArm> arms;
    arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true),
                                  ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(2))});
    switchBlock.terminator = mir::MirTerminator::switchInt(
        zc::mv(discriminant), zc::mv(arms), switchBlock.id, switchBlock.terminator.sourceSpan());
    auto switchRejected = mir::BuiltMirVerifier::verify(zc::mv(corruptedSwitch), mirInput);
    ZC_REQUIRE(switchRejected.isIrInvariantRejected());
    ZC_REQUIRE(switchRejected.invariantFailures().facts().size() == 1);
    ZC_EXPECT(switchRejected.invariantFailures().facts()[0].kind() ==
              ir::IrFailureKind::InvalidFact);
  }
}

ZC_TEST("CompilerSession publishes a checked scalar-return function through HIR and Built MIR") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "fn answer() -> i32 { return 42; }"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());
  ZC_REQUIRE(session.getVerifiedSignatureFacts().size() == 1);
  const auto signatures = session.getVerifiedSignatureFacts()[0].signatures();
  ZC_REQUIRE(signatures.size() == 1);
  ZC_REQUIRE(signatures[0].payload.variant().is<checker::signature::CallableSignature>());
  const auto& callable =
      signatures[0].payload.variant().get<checker::signature::CallableSignature>();
  ZC_EXPECT(callable.parameters.size() == 0);
  ZC_EXPECT(callable.raises == zc::none);

  ZC_REQUIRE(session.getVerifiedHirModules().size() == 1);
  const auto& hirModule = session.getVerifiedHirModules()[0];
  ZC_EXPECT(hirModule.declarations().size() == 0);
  ZC_REQUIRE(hirModule.functions().size() == 1);
  ZC_REQUIRE(hirModule.blocks().size() == 1);
  ZC_REQUIRE(hirModule.returns().size() == 1);
  ZC_REQUIRE(hirModule.expressions().size() == 1);
  ZC_EXPECT(hirModule.functions()[0].resultType == callable.success);
  ZC_EXPECT(hirModule.functions()[0].body == hirModule.blocks()[0].node);
  ZC_EXPECT(hirModule.blocks()[0].statements[0] == hirModule.returns()[0].node);
  ZC_EXPECT(hirModule.returns()[0].value == hirModule.expressions()[0].node);

  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  const auto& builtMir = session.getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(builtMir.functions().size() == 1);
  const auto& function = builtMir.functions()[0];
  ZC_EXPECT(function.owner == hirModule.functions()[0].definition);
  ZC_EXPECT(function.kind == mir::MirFunctionKind::Function);
  ZC_EXPECT(function.resultType == callable.success);
  ZC_EXPECT(function.locals.size() == 0);
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_EXPECT(function.blocks[0].statements.size() == 0);
  ZC_EXPECT(function.blocks[0].terminator.kind() == mir::MirTerminatorKind::Return);
  ZC_REQUIRE(function.blocks[0].terminator.returnValue().value != zc::none);
  ZC_IF_SOME(value, function.blocks[0].terminator.returnValue().value) {
    ZC_EXPECT(value.kind() == mir::MirOperandKind::Constant);
    ZC_EXPECT(value.constantValue().type == callable.success);
  }
  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession lowers a sequential local copy through HIR and Built MIR") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots(
          "app"_zc, "fn answer() -> i32 { let first = 1; let second = first; return second; }"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());

  ZC_REQUIRE(session.getVerifiedHirModules().size() == 1);
  const auto& hirModule = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(hirModule.functions().size() == 1);
  ZC_REQUIRE(hirModule.blocks().size() == 1);
  ZC_REQUIRE(hirModule.locals().size() == 2);
  ZC_REQUIRE(hirModule.localReferences().size() == 2);
  ZC_REQUIRE(hirModule.expressions().size() == 1);
  const auto& block = hirModule.blocks()[0];
  ZC_REQUIRE(block.statements.size() == 3);
  ZC_EXPECT(block.statements[0] == hirModule.locals()[0].node);
  ZC_EXPECT(block.statements[1] == hirModule.locals()[1].node);
  ZC_EXPECT(hirModule.locals()[0].local.ordinal() == 1);
  ZC_EXPECT(hirModule.locals()[1].local.ordinal() == 2);
  ZC_EXPECT(hirModule.localReferences()[0].local == hirModule.locals()[0].local);
  ZC_EXPECT(hirModule.localReferences()[1].local == hirModule.locals()[1].local);

  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  const auto& builtMir = session.getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(builtMir.functions().size() == 1);
  const auto& function = builtMir.functions()[0];
  ZC_REQUIRE(function.locals.size() == 2);
  ZC_EXPECT(function.locals[0].id.ordinal() == 1);
  ZC_EXPECT(function.locals[1].id.ordinal() == 2);
  ZC_REQUIRE(function.blocks.size() == 1);
  const auto& mirBlock = function.blocks[0];
  ZC_REQUIRE(mirBlock.statements.size() == 4);
  ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
  ZC_EXPECT(mirBlock.statements[1].kind() == mir::MirStatementKind::Assign);
  ZC_EXPECT(mirBlock.statements[2].kind() == mir::MirStatementKind::StorageLive);
  ZC_EXPECT(mirBlock.statements[3].kind() == mir::MirStatementKind::Assign);
  ZC_EXPECT(mirBlock.statements[3].assignmentValue().value.kind() == mir::MirRvalueKind::Use);
  ZC_EXPECT(mirBlock.statements[3].assignmentValue().value.useValue().operand.kind() ==
            mir::MirOperandKind::Copy);
  ZC_EXPECT(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
  const auto ownershipInputs = session.getOwnershipCheckedMirModules();
  ZC_REQUIRE(ownershipInputs.size() == 1);
  ZC_EXPECT(ownershipInputs[0].facts().module() == hirModule.module());
  ZC_EXPECT(ownershipInputs[0].facts().builtRevision().digest() == builtMir.revision().digest());
  ZC_EXPECT(ownershipInputs[0].facts().resources().functions().size() == 1);
  ZC_EXPECT(ownershipInputs[0].facts().resources().functions()[0].facts.size() == 0);
  ZC_EXPECT(ownershipInputs[0].facts().resources().functions()[0].transfers.size() == 0);
  auto overlayInput = session.getOwnershipEventOverlayInput(hirModule.module());
  ZC_REQUIRE(overlayInput != zc::none);
  ZC_IF_SOME(input, overlayInput) {
    const mir::BuiltMirInput mirInput{hirModule, input.body, {}};
    auto candidate = mir::BuiltMirBuilder::build(mirInput);
    ZC_REQUIRE(candidate.isVerified());
    auto corrupted = zc::mv(candidate).takeVerified();
    auto& functions = mir::BuiltMirTestAccess::functions(corrupted);
    ZC_REQUIRE(functions.size() == 1);
    ZC_REQUIRE(functions[0].blocks.size() == 1);
    auto& statements = functions[0].blocks[0].statements;
    ZC_REQUIRE(statements.size() == 4);
    statements[2] = mir::MirStatement::storageLive(
        ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(3)), statements[2].sourceSpan());
    auto rejected = mir::BuiltMirVerifier::verify(zc::mv(corrupted), mirInput);
    ZC_REQUIRE(rejected.isIrInvariantRejected());
    ZC_REQUIRE(rejected.invariantFailures().facts().size() == 1);
    ZC_EXPECT(rejected.invariantFailures().facts()[0].kind() == ir::IrFailureKind::InvalidFact);
  }
  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession lowers a two-module package through HIR and Built MIR") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      twoModuleScalarSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());

  // Two ordinary app modules (main + child) each carry one scalar-return
  // function, so the session lowers two HIR modules and two Built MIR modules.
  ZC_REQUIRE(session.getVerifiedHirModules().size() == 2);
  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 2);

  // Each Built MIR module holds exactly one scalar-return function whose block
  // ends in a Return of a Constant of the function's success type. Match each
  // MIR function to its HIR function by owner so the assertion is independent of
  // module ordering.
  size_t scalarReturnFunctions = 0;
  const auto hirModules = session.getVerifiedHirModules();
  const auto mirModules = session.getOwnershipCheckedMirModules();
  for (size_t index = 0; index < mirModules.size(); ++index) {
    const auto& hirModule = hirModules[index];
    ZC_REQUIRE(hirModule.functions().size() == 1);
    const auto& builtMir = mirModules[index].builtMir();
    ZC_REQUIRE(builtMir.functions().size() == 1);
    const auto& function = builtMir.functions()[0];
    ZC_EXPECT(function.owner == hirModule.functions()[0].definition);
    ZC_EXPECT(function.kind == mir::MirFunctionKind::Function);
    ZC_EXPECT(function.resultType == hirModule.functions()[0].resultType);
    ZC_EXPECT(function.locals.size() == 0);
    ZC_REQUIRE(function.blocks.size() == 1);
    ZC_EXPECT(function.blocks[0].statements.size() == 0);
    ZC_EXPECT(function.blocks[0].terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(function.blocks[0].terminator.returnValue().value != zc::none);
    ZC_IF_SOME(value, function.blocks[0].terminator.returnValue().value) {
      ZC_EXPECT(value.kind() == mir::MirOperandKind::Constant);
      ZC_EXPECT(value.constantValue().type == function.resultType);
    }
    ++scalarReturnFunctions;
  }
  ZC_EXPECT(scalarReturnFunctions == 2);
  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession publishes initialization plans with imported immutable bindings") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      twoModuleBindingSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());

  const auto plans = session.getInitializationPlans();
  ZC_REQUIRE(plans.size() == 1);
  ZC_EXPECT(plans[0].moduleOrder().size() == 2);
  bool hasImportEdge = false;
  size_t bindingDependencyEdges = 0;
  for (const auto& edge : plans[0].edges()) {
    if (edge.kind == identity::InitializationPlanEdgeKind::Import) { hasImportEdge = true; }
    if (edge.kind == identity::InitializationPlanEdgeKind::BindingDependency) {
      ++bindingDependencyEdges;
    }
  }
  ZC_EXPECT(hasImportEdge);
  ZC_EXPECT(bindingDependencyEdges == 1);
  ZC_EXPECT(plans[0].bindings().size() == 4);
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession rejects cross-crate dynamic initialization before publishing plans") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      dependencyResolution(session.getPackageResolutionMemoryResource()),
      dynamicDependencySnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 2);
  for (const auto& root : roots) { ZC_REQUIRE(session.addVerifiedPackageRoot(root) != zc::none); }
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::CrossCrateInitializationUnsupported) ==
            1);
  ZC_EXPECT(session.getInitializationPlans().size() == 0);
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession rejects cross-crate dynamic initialization for ordered providers") {
  for (const auto& dependencyName : {"aaa"_zc, "zzz"_zc}) {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        namedDependencyResolution(session.getPackageResolutionMemoryResource(), dependencyName),
        dynamicDependencySnapshots(dependencyName));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    ZC_REQUIRE(session.getVerifiedCrateGraph() != zc::none);
    ZC_IF_SOME(graph, session.getVerifiedCrateGraph()) {
      ZC_REQUIRE(graph.roots().size() == 2);
      ZC_REQUIRE(graph.requestedRoots().size() == 1);
      ZC_EXPECT(graph.requestedRoots()[0].crateKey().targetKind() ==
                identity::CrateTargetKind::Binary);
    }
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 2);
    const auto requestedRoots = session.getRequestedCompilationRoots();
    ZC_REQUIRE(requestedRoots.size() == 1);
    ZC_EXPECT(requestedRoots[0].crateKey().targetKind() == identity::CrateTargetKind::Binary);
    for (const auto& root : roots) { ZC_REQUIRE(session.addVerifiedPackageRoot(root) != zc::none); }
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::CrossCrateInitializationUnsupported) ==
              1);
    ZC_EXPECT(session.getInitializationPlans().size() == 0);
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  }
}

ZC_TEST("CompilerSession publishes initialization plans for read-only cross-crate providers") {
  for (const auto& dependencyName : {"aaa"_zc, "zzz"_zc}) {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        namedDependencyResolution(session.getPackageResolutionMemoryResource(), dependencyName),
        readOnlyDependencySnapshots(dependencyName));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    ZC_REQUIRE(session.getVerifiedCrateGraph() != zc::none);
    ZC_IF_SOME(graph, session.getVerifiedCrateGraph()) {
      ZC_REQUIRE(graph.roots().size() == 2);
      ZC_REQUIRE(graph.requestedRoots().size() == 1);
    }
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 2);
    for (const auto& root : roots) { ZC_REQUIRE(session.addVerifiedPackageRoot(root) != zc::none); }
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_REQUIRE(session.checkSources());
    ZC_EXPECT(!session.hasDiagnosticErrors());
    const auto plans = session.getInitializationPlans();
    ZC_REQUIRE(plans.size() >= 1);
    for (const auto& plan : plans) { ZC_EXPECT(plan.moduleOrder().size() >= 1); }
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);

    auto identities = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(identities != zc::none);
    const auto types = session.getSemanticTypeStore();
    ZC_REQUIRE(types != zc::none);
    const auto verifiedTarget = session.getVerifiedTarget();
    ZC_REQUIRE(verifiedTarget != zc::none);
    const auto requestedRoots = session.getRequestedCompilationRoots();
    ZC_REQUIRE(requestedRoots.size() == 1);
    const auto requestedCrate = requestedRoots[0].crateKey().encode();
    const ownership::CheckedMir* applicationMir = nullptr;
    for (const auto& mirModule : session.getOwnershipCheckedMirModules()) {
      auto entry = ZC_REQUIRE_NONNULL(identities).module(mirModule.module());
      ZC_REQUIRE(entry != zc::none);
      if (ZC_ASSERT_NONNULL(entry).key().crate().encode().asPtr() == requestedCrate.asPtr()) {
        applicationMir = &mirModule;
      }
    }
    ZC_REQUIRE(applicationMir != nullptr);
    lir::LoweringMetadata metadata{session.getVerifiedSignatureFacts(),
                                   ZC_REQUIRE_NONNULL(identities),
                                   session.getFrozenCoherenceView(),
                                   session.getImportedSignatureViews(),
                                   {},
                                   {}};
    auto loweringTarget = target::CanonicalTargetSpec::from(
        "x86_64-unknown-linux-gnu"_zc, "e-p:64:64"_zc, "generic"_zc, {}, "gnu"_zc,
        target::BackendPanicStrategy::Abort, target::ObjectFormat::Elf);
    ZC_REQUIRE(loweringTarget != zc::none);
    auto lowered = lir::MirToLirLowering::lowerModule(
        applicationMir->builtMir().functions(), ZC_ASSERT_NONNULL(types),
        ZC_REQUIRE_NONNULL(loweringTarget), {}, metadata, applicationMir->builtMir().globals());
    if (lowered.is<lir::UnsupportedFeature>()) {
      ZC_FAIL_REQUIRE(lowered.get<lir::UnsupportedFeature>().reason.cStr());
    }
    if (lowered.is<lir::InvalidMir>()) {
      ZC_FAIL_REQUIRE(lowered.get<lir::InvalidMir>().reason.cStr());
    }
    const auto& lirModule = lowered.get<lir::Module>();
    ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
    ZC_REQUIRE(lirModule.externalGlobals().size() == 1);
    ZC_EXPECT(lirModule.externalGlobals()[0].symbol().startsWith("zom.global."_zc));
  }
}

ZC_TEST("CompilerSession lowers a conditional return through HIR") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots(
          "app"_zc,
          "fn answer(cond: bool) -> i32 { if (cond) { return 1; } else { return 2; } }"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());

  ZC_REQUIRE(session.getVerifiedHirModules().size() == 1);
  const auto& hirModule = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(hirModule.functions().size() == 1);
  ZC_REQUIRE(hirModule.blocks().size() == 3);
  ZC_REQUIRE(hirModule.returns().size() == 2);
  ZC_REQUIRE(hirModule.ifStatements().size() == 1);
  ZC_REQUIRE(hirModule.parameterReferences().size() == 1);
  ZC_REQUIRE(hirModule.expressions().size() == 2);
  const auto& function = hirModule.functions()[0];
  const auto& block = ZC_REQUIRE_NONNULL(hirModule.blocks(function.body));
  const auto& conditional = hirModule.ifStatements()[0];
  const auto& conditionRef = hirModule.parameterReferences()[0];
  ZC_REQUIRE(block.statements.size() == 1);
  ZC_EXPECT(block.statements[0] == conditional.node);
  ZC_EXPECT(conditional.condition == conditionRef.node);
  ZC_EXPECT(conditionRef.category == hir::HirValueCategory::Place);

  const auto checkHirArm = [&](hir::HirNodeId blockId) {
    const auto& arm = ZC_REQUIRE_NONNULL(hirModule.blocks(blockId));
    ZC_REQUIRE(arm.statements.size() == 1);
    const auto& ret = ZC_REQUIRE_NONNULL(hirModule.returns(arm.statements[0]));
    ZC_EXPECT(ret.resultType == function.resultType);
    const auto& literal = ZC_REQUIRE_NONNULL(hirModule.expressions(ret.value));
    ZC_EXPECT(literal.category == hir::HirValueCategory::Value);
  };
  checkHirArm(conditional.thenBlock);
  checkHirArm(conditional.elseBlock);

  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  const auto& builtMir = session.getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(builtMir.functions().size() == 1);
  const auto& mirFunction = builtMir.functions()[0];
  ZC_REQUIRE(mirFunction.blocks.size() == 3);
  ZC_REQUIRE(!mirFunction.locals.empty());
  ZC_EXPECT(mirFunction.locals[0].kind == mir::MirLocalKind::Parameter);

  const auto& entry = mirFunction.blocks[0];
  ZC_REQUIRE(entry.terminator.kind() == mir::MirTerminatorKind::SwitchInt);
  const auto& branch = entry.terminator.switchIntValue();
  ZC_REQUIRE(branch.discriminant.kind() == mir::MirOperandKind::Copy);
  ZC_EXPECT(branch.discriminant.place().local() == mirFunction.locals[0].id);
  ZC_REQUIRE(branch.arms.size() == 1);
  ZC_EXPECT(branch.arms[0].value.booleanValue() == true);
  const auto& thenBlock = mirFunction.blocks[branch.arms[0].target.ordinal() - 1];
  const auto& elseBlock = mirFunction.blocks[branch.defaultTarget.ordinal() - 1];

  const auto checkArm = [&](const mir::MirBasicBlock& arm, uint8_t expected) {
    ZC_REQUIRE(arm.terminator.kind() == mir::MirTerminatorKind::Return);
    const auto& operand = ZC_REQUIRE_NONNULL(arm.terminator.returnValue().value);
    ZC_REQUIRE(operand.kind() == mir::MirOperandKind::Constant);
    const auto& constant = operand.constantValue();
    ZC_EXPECT(constant.type == mirFunction.resultType);
    const auto& integer = ZC_REQUIRE_NONNULL(constant.value.integerValue());
    ZC_EXPECT(integer.sign == checker::signature::IntegerSign::NonNegative);
    const auto magnitude = integer.magnitude.asPtr();
    ZC_REQUIRE(magnitude.size() == 1);
    ZC_EXPECT(magnitude[0] == expected);
  };
  checkArm(thenBlock, 1);
  checkArm(elseBlock, 2);

  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession rejects a scalar return whose type differs from the signature") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "fn answer() -> bool { return 42; }"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::TypeCheckerTypeMismatch) == 1);
  ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 0);
}

ZC_TEST("IR capability projection separates source diagnostics from operational failures") {
  using namespace ir;
  constexpr auto program = "fn answer() -> i32 { return 42; }"_zc;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  const auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, program));
  ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
  installCore(session);
  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  const auto identities = checkerIdentityAuthority(session);
  const auto& bound = core_library_test::soleUserBoundModule(identities);
  const auto definitions = bound.definitions().definitions();
  ZC_REQUIRE(definitions.size() == 1);
  ZC_REQUIRE(definitions[0].record.name() == "answer"_zc);
  class SourceOwnerResolver final : public IrFailureIdentityResolver {
  public:
    explicit SourceOwnerResolver(const checker::CheckerIdentityAuthority& identities)
        : identities(identities) {}
    ExpandedIrIdentityResult expand(identity::ModuleId value) const override {
      const auto entry = identities.module(value);
      auto bytes = ExpandedIrIdentity::from(ZC_REQUIRE_NONNULL(entry).key().encode());
      return ExpandedIrIdentityValue{zc::mv(ZC_REQUIRE_NONNULL(bytes))};
    }
    ExpandedIrIdentityResult expand(identity::DefId value) const override {
      const auto entry = identities.definition(value);
      auto bytes = ExpandedIrIdentity::from(ZC_REQUIRE_NONNULL(entry).key().encode());
      return ExpandedIrIdentityValue{zc::mv(ZC_REQUIRE_NONNULL(bytes))};
    }
    ExpandedIrIdentityResult expand(InstanceId) const override {
      ZC_FAIL_REQUIRE("HIR construction failure tried to resolve an instance");
    }

  private:
    const checker::CheckerIdentityAuthority& identities;
  } resolver(identities);
  auto fallback = IrFailureFallbackContext::from(IrFailurePhase::HirConstruction,
                                                 IrFailureOwner::module(bound.module()));
  const auto failure = [&](IrFailureOwner&& owner, zc::Maybe<identity::SourceSpan>&& span,
                           uint32_t ordinal) {
    auto descriptor = IrFailureDescriptor::decoded(
        IrRejectedBranch::CapabilityRejected, IrFailurePhase::HirConstruction,
        IrFailureKind::UnsupportedExpressionStatement, zc::mv(owner), zc::none,
        IrFailureDetail::none(), zc::mv(span), zc::Vector<uint32_t>(), ordinal);
    auto result =
        IrFailureFactory::admit(zc::mv(descriptor), ZC_REQUIRE_NONNULL(fallback), resolver);
    ZC_REQUIRE(result.is<AcceptedIrFailureDescriptor>());
    return zc::mv(result.get<AcceptedIrFailureDescriptor>().fact);
  };
  const auto project = [&](zc::Vector<IrFailureFact>&& facts) {
    auto sorted = SortedCapabilityFailureFacts::from(zc::mv(facts));
    return projectIrCapabilityFailures(ZC_REQUIRE_NONNULL(sorted), identities);
  };

  const auto& source = bound.parsedModule().source();
  const auto snapshot =
      identity::ImmutableSourceSnapshot::from(source.clone(), zc::heapArray(program.asBytes()));
  // Abort-only targets reject the requested unwind strategy. With a validated
  // source span, the target capability failure projects to ZOM6009.
  const auto abortOnly = targetRegistry("zom"_zc, target::BackendPanicStrategy::Abort);
  const auto unwindRejection = abortOnly.verify(selection(abortOnly));
  ZC_REQUIRE(unwindRejection.is<target::TargetSelectionVerificationIssue>());
  ZC_REQUIRE(unwindRejection.get<target::TargetSelectionVerificationIssue>() ==
             target::TargetSelectionVerificationIssue::CapabilityUnavailable);
  auto targetOwner = IrFailureOwner::session(identities.fingerprint().clone());
  auto targetFallback =
      IrFailureFallbackContext::from(IrFailurePhase::TargetSelection, targetOwner.clone());
  auto targetFailure = IrFailureDescriptor::decoded(
      IrRejectedBranch::CapabilityRejected, IrFailurePhase::TargetSelection,
      IrFailureKind::UnsupportedTargetCapability, zc::mv(targetOwner), zc::none,
      IrFailureDetail::none(), ZC_REQUIRE_NONNULL(snapshot).span(28, 30), {}, 1);
  auto admitted =
      IrFailureFactory::admit(zc::mv(targetFailure), ZC_REQUIRE_NONNULL(targetFallback), resolver);
  ZC_REQUIRE(admitted.is<AcceptedIrFailureDescriptor>());
  zc::Vector<IrFailureFact> capability;
  capability.add(zc::mv(admitted.get<AcceptedIrFailureDescriptor>().fact));
  auto projected = project(zc::mv(capability));
  ZC_REQUIRE(projected.is<IrCapabilityFailureProjection>());
  const auto& diagnosticsForTarget =
      projected.get<IrCapabilityFailureProjection>().sourceDiagnostics.facts;
  ZC_REQUIRE(diagnosticsForTarget.size() == 1);
  ZC_EXPECT(diagnosticsForTarget[0].code() == diagnostics::DiagID::TargetCapabilityUnavailable);
  ZC_EXPECT(static_cast<uint32_t>(diagnosticsForTarget[0].code()) == 6009);

  const auto moduleOwner = IrFailureOwner::module(bound.module());
  const auto definitionOwner = IrFailureOwner::definition(definitions[0].definition);
  zc::Vector<IrFailureFact> facts;
  facts.add(failure(moduleOwner.clone(), ZC_REQUIRE_NONNULL(snapshot).span(28, 30), 2));
  facts.add(failure(moduleOwner.clone(), ZC_REQUIRE_NONNULL(snapshot).span(28, 30), 1));
  facts.add(failure(moduleOwner.clone(), zc::none, 3));
  facts.add(failure(definitionOwner.clone(), ZC_REQUIRE_NONNULL(snapshot).span(28, 30), 4));
  facts.add(failure(definitionOwner.clone(), ZC_REQUIRE_NONNULL(snapshot).span(28, 30), 5));
  const auto result = project(zc::mv(facts));
  ZC_REQUIRE(result.is<IrCapabilityFailureProjection>());
  const auto& projection = result.get<IrCapabilityFailureProjection>();
  const auto& sourceFacts = projection.sourceDiagnostics.facts;
  ZC_REQUIRE(sourceFacts.size() == 2);
  ZC_EXPECT(sourceFacts[0].occurrence() != sourceFacts[1].occurrence());
  const auto& provenance = projection.sourceDiagnostics.provenance;
  ZC_REQUIRE(provenance.size() == 4);
  const diagnostics::DiagnosticSourceRange expected{28, 30, true};
  for (size_t index = 0; index < sourceFacts.size(); ++index) {
    const auto& diagnostic = sourceFacts[index];
    ZC_EXPECT(diagnostic.code() == diagnostics::DiagID::ExpressionStatementSemanticsUnavailable);
    ZC_REQUIRE(diagnostic.secondary().size() == 1);
    ZC_EXPECT(diagnostic.secondary()[0].role() == diagnostics::DiagnosticSecondaryRole::Highlight);
    ZC_EXPECT(provenance[2 * index].key == diagnostic.primary());
    ZC_EXPECT(provenance[2 * index].range == expected);
    ZC_EXPECT(provenance[2 * index + 1].key == diagnostic.secondary()[0].provenance());
    ZC_EXPECT(provenance[2 * index + 1].range == expected);
  }
  ZC_REQUIRE(projection.operationalFailures.size() == 1);
  ZC_EXPECT(projection.operationalFailures[0].diagnosticSpan() == zc::none);
  ZC_EXPECT(projection.operationalFailures[0].occurrenceCount() == 1);
  ZC_EXPECT(projection.operationalFailures[0].facts()[0].traversalOrdinal() == 3);

  const auto longer = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray(zc::str(program, "  ").asBytes()));
  zc::Vector<IrFailureFact> stale;
  stale.add(failure(moduleOwner.clone(),
                    ZC_REQUIRE_NONNULL(longer).span(program.size(), program.size() + 2), 6));
  const auto rejected = project(zc::mv(stale));
  using ProjectionFailure = diagnostics::SemanticDiagnosticBatchProjectionFailure;
  ZC_REQUIRE(rejected.is<ProjectionFailure>());
  ZC_EXPECT(rejected.get<ProjectionFailure>() == ProjectionFailure::InvalidFactProjection);

  zc::Vector<identity::CanonicalPathSegment> path;
  path.add(scalar<identity::CanonicalPathSegment>("unregistered.zom"_zc));
  auto unknownSource = identity::SourceFileKey::from(
      source.crate().clone(), identity::SourceOriginKey::localFile(
                                  identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(path))));
  const auto unknown = identity::ImmutableSourceSnapshot::from(zc::mv(unknownSource),
                                                               zc::heapArray(program.asBytes()));
  zc::Vector<IrFailureFact> unknownLocation;
  unknownLocation.add(failure(moduleOwner.clone(), ZC_REQUIRE_NONNULL(unknown).span(28, 30), 7));
  const auto unresolved = project(zc::mv(unknownLocation));
  ZC_REQUIRE(unresolved.is<ProjectionFailure>());
  ZC_EXPECT(unresolved.get<ProjectionFailure>() == ProjectionFailure::InvalidModuleIdentity);
}

ZC_TEST("CompilerSession rejects unadmitted frontend syntax before Checker publication") {
  const auto rejects = [](zc::StringPtr sourceText, diagnostics::DiagID expectedDiagnostic,
                          size_t expectedDiagnosticCount) {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        resolvedSourceSnapshots("app"_zc, sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
    const auto& batch = finalizedDiagnostics(session).authoritative();
    ZC_REQUIRE(batch.size() == expectedDiagnosticCount);
    for (const auto& diagnostic : batch.diagnostics()) {
      ZC_EXPECT(diagnostic.code() == expectedDiagnostic);
    }
    ZC_EXPECT(allPrimaryLocationsResolve(session));
    ZC_EXPECT(session.getVerifiedSignatureFacts().size() == 0);
    ZC_EXPECT(session.getImportedSignatureViews().size() == 0);
    ZC_EXPECT(session.getVerifiedModuleInterfaces().size() == 0);
    ZC_EXPECT(session.getFrozenCoherenceView() == zc::none);
    ZC_EXPECT(session.getCheckedFactsRepository() == zc::none);
    ZC_EXPECT(session.getCheckedEvidenceLeases().size() == 0);
    ZC_EXPECT(session.getVerifiedDispatchFacts().size() == 0);
    ZC_EXPECT(session.getBorrowEvidenceRepository() == zc::none);
    ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
    ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 0);
    ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
    ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
  };

  rejects("fn entry() { spawn {}; }"_zc, diagnostics::DiagID::ConcurrencySemanticsUnavailable, 1);
  rejects("fn entry() { suspend; }"_zc, diagnostics::DiagID::ConcurrencySemanticsUnavailable, 1);
  rejects("fn entry() { suspend; spawn {}; }"_zc,
          diagnostics::DiagID::ConcurrencySemanticsUnavailable, 2);
  rejects("fn entry() {} entry();"_zc, diagnostics::DiagID::ExpressionStatementSemanticsUnavailable,
          1);
  rejects("fn entry() -> i32 { let value = 1; }"_zc, diagnostics::DiagID::TypeCheckerTypeMismatch,
          1);
  rejects("fn entry() { label: { break label; } }"_zc,
          diagnostics::DiagID::ControlFlowSemanticsUnavailable, 2);
}

ZC_TEST("CompilerSession publishes canonical constant facts for scalar const initializers") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "const value = 42;"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_REQUIRE(!session.hasDiagnosticErrors());
  const auto leases = session.getCheckedEvidenceLeases();
  ZC_REQUIRE(leases.size() == 1);
  ZC_REQUIRE(session.getVerifiedDispatchFacts().size() == 1);
  ZC_EXPECT(session.getVerifiedDispatchFacts()[0].facts().size() == 0);
  ZC_REQUIRE(session.getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session.getVerifiedHirModules()[0].declarations().size() == 1);
  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
  auto repository = session.getCheckedFactsRepository();
  ZC_REQUIRE(repository != zc::none);
  ZC_IF_SOME(value, repository) {
    auto facts = value.lookup(leases[0]);
    ZC_REQUIRE(facts != zc::none);
    ZC_IF_SOME(checked, facts) {
      ZC_EXPECT(checked.nodeTypes().size() == 1);
      ZC_EXPECT(checked.definitionTypes().size() == 1);
      ZC_EXPECT(checked.literals().size() == 1);
      ZC_EXPECT(checked.patterns().size() == 1);
      ZC_EXPECT(checked.constants().size() == 1);
    }
  }
}

ZC_TEST("CompilerSession verifies recovered literal failures without publishing Checker facts") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "let value = 18446744073709551616;"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(session.getVerifiedSignatureFacts().size() == 0);
  ZC_EXPECT(session.getImportedSignatureViews().size() == 0);
  ZC_EXPECT(session.getVerifiedModuleInterfaces().size() == 0);
  ZC_EXPECT(session.getFrozenCoherenceView() == zc::none);
  ZC_EXPECT(session.getCheckedFactsRepository() == zc::none);
  ZC_EXPECT(session.getCheckedEvidenceLeases().size() == 0);
  ZC_EXPECT(session.getVerifiedDispatchFacts().size() == 0);
  ZC_EXPECT(session.getBorrowEvidenceRepository() == zc::none);
  ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 0);
  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession routes short and qualified safe marker candidates to ZOM4091") {
  for (const auto sourceText : {
           "interface Marker {}\nimpl Marker for i32;\n"_zc,
           "interface Marker {}\nimpl app::Marker for i32;\n"_zc,
       }) {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        resolvedSourceSnapshots("app"_zc, sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::PositiveMarkerImplRequiresUnsafe) == 1);
  }
}

ZC_TEST("CompilerSession gives behavior body diagnostics precedence over marker safety") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc,
                              "interface Behavior { fn act(); }\nimpl Behavior for i32;\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::BehaviorInterfaceRequiresImplBody) == 1);
}

ZC_TEST("CompilerSession lowers a function with mixed-type scalar locals") {
  // Each leading local keeps its own binding's type; a function may bind locals
  // of a different scalar carrier than its result -- an integer literal local,
  // a parameter-copied local of a different integer width, and a bool local
  // holding a comparison result -- and return a different local. The sequential
  // lowering must not force every local to the function result type.
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc,
                              "fn pick(a: i32, b: i64, c: i32) -> i32 {\n"
                              "  let y: i32 = a;\n"
                              "  let wide: i64 = b;\n"
                              "  let flag: bool = a == c;\n"
                              "  let truth: bool = true;\n"
                              "  return y;\n"
                              "}\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(session.checkSources());
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(!session.hasDiagnosticErrors());
}

ZC_TEST("CompilerSession publishes no partial Checker rail when a later module is rejected") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      atomicCheckerFailureModuleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_EXPECT(!session.checkSources());
  // `let value = typeof 123;` is a module-scope initializer the checker has no
  // constant-evaluation producer for yet, so it is refused with the ZOM4104
  // source diagnostic rather than reported as a compiler invariant. The
  // rejection still blocks every downstream rail asserted below.
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::ModuleInitializerSemanticsUnavailable) ==
            1);
  ZC_EXPECT(session.getVerifiedSignatureFacts().size() == 0);
  ZC_EXPECT(session.getImportedSignatureViews().size() == 0);
  ZC_EXPECT(session.getVerifiedModuleInterfaces().size() == 0);
  ZC_EXPECT(session.getFrozenCoherenceView() == zc::none);
  ZC_EXPECT(session.getCheckedFactsRepository() == zc::none);
  ZC_EXPECT(session.getCheckedEvidenceLeases().size() == 0);
  ZC_EXPECT(session.getVerifiedDispatchFacts().size() == 0);
  ZC_EXPECT(session.getBorrowEvidenceRepository() == zc::none);
  ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session.getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession retains structural ancestry without intermediate module sources") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), nestedModuleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_EXPECT(userParsedModuleCount(session) == 2);
  ZC_EXPECT(coreParsedModuleCount(session) == 3);
  auto graphLease = session.materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  ZC_EXPECT(userGraphModuleCount(graph) == 2);
  ZC_EXPECT(coreGraphModuleCount(graph) == 3);
  ZC_EXPECT(userGraphEdgeCount(graph, identity::ModuleDependencyKind::Import) == 1);
  ZC_EXPECT(userGraphEdgeCount(graph, identity::ModuleDependencyKind::Prelude) == 2);
  ZC_EXPECT(coreGraphEdgeCount(graph) == 1);
}

ZC_TEST("CompilerSession presents a rejected parse at its original byte offset") {
  const auto sourceText = "// rejected\r\nlet value = \\;\r\n"_zc;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, sourceText));
  ZC_REQUIRE(input != zc::none);
  ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(session.getIncidents().empty());
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::InvalidCharacter) == 1);
  const auto expectedByte = ZC_REQUIRE_NONNULL(sourceText.findFirst('\\'));
  for (const auto& diagnostic : finalizedDiagnostics(session).authoritative().diagnostics()) {
    if (diagnostic.code() != diagnostics::DiagID::InvalidCharacter) { continue; }
    auto location = session.resolve(diagnostic.primary());
    const auto& resolved = ZC_REQUIRE_NONNULL(location);
    ZC_EXPECT(resolved.source == sourceText.asBytes());
    ZC_EXPECT(resolved.range.byteStart == expectedByte);
    ZC_EXPECT(resolved.range.byteEnd == expectedByte);
    ZC_REQUIRE(diagnostic.related().size() == 1);
    ZC_EXPECT(diagnostic.related()[0].role == diagnostics::DiagnosticSecondaryRole::Highlight);
    auto highlight = session.resolve(diagnostic.related()[0].location);
    const auto& highlighted = ZC_REQUIRE_NONNULL(highlight);
    ZC_EXPECT(highlighted.range.byteStart == expectedByte);
    ZC_EXPECT(highlighted.range.byteEnd == expectedByte + 1);
  }
}

ZC_TEST("CompilerSession rejects a source declaration that differs from its selected module") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      mismatchedModuleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(session.hasVerifiedParsedSyntax());
  ZC_EXPECT(session.materializeParsedModules() == zc::none);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::ModuleDeclarationNameMismatch) == 1);
  ZC_EXPECT(allPrimaryLocationsResolve(session));
}

ZC_TEST("CompilerSession retains verified syntax when a structural module is missing") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc), missingModuleSnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(session.hasVerifiedParsedSyntax());
  ZC_EXPECT(session.materializeParsedModules() == zc::none);
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::ImportModuleNotFound) == 1);
}

ZC_TEST("CompilerSession expands final dependency crates and publishes semantic fingerprint") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      dependencyResolution(session.getPackageResolutionMemoryResource()), dependencySnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  ZC_REQUIRE(session.getVerifiedCrateGraph() != zc::none);
  ZC_IF_SOME(graph, session.getVerifiedCrateGraph()) {
    ZC_REQUIRE(graph.roots().size() == 2);
    ZC_REQUIRE(graph.requestedRoots().size() == 1);
    ZC_EXPECT(graph.requestedRoots()[0].crateKey().targetKind() ==
              identity::CrateTargetKind::Binary);
    ZC_REQUIRE(graph.crates().size() == 2);
    ZC_REQUIRE(graph.edges().size() == 1);
    bool foundProviderRoot = false;
    for (size_t index = 0; index < graph.roots().size(); ++index) {
      ZC_EXPECT(graph.roots()[index].crateKey().encode().asPtr() ==
                graph.crates()[index].encode().asPtr());
      if (graph.roots()[index].packageKey().name() != "math"_zc) { continue; }
      foundProviderRoot = true;
      ZC_EXPECT(graph.roots()[index].crateKey().targetKind() == identity::CrateTargetKind::Library);
      ZC_EXPECT(graph.roots()[index].crateKey().targetName() == "math"_zc);
      ZC_REQUIRE(graph.roots()[index].sourcePath().segments().size() == 2);
      ZC_EXPECT(graph.roots()[index].sourcePath().segments()[0].text() == "src"_zc);
      ZC_EXPECT(graph.roots()[index].sourcePath().segments()[1].text() == "lib.zom"_zc);
    }
    ZC_EXPECT(foundProviderRoot);
    ZC_EXPECT(graph.edges()[0].consumer().targetKind() == identity::CrateTargetKind::Binary);
    ZC_EXPECT(graph.edges()[0].provider().targetKind() == identity::CrateTargetKind::Library);
    ZC_EXPECT(graph.edges()[0].provider().unit().userPackage().name() == "math"_zc);
  }

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 2);
  for (const auto& root : roots) {
    auto admitted = session.addVerifiedPackageRoot(root);
    ZC_REQUIRE(admitted != zc::none);
    if (root.packageKey().name() == "math"_zc) {
      ZC_IF_SOME(buffer, admitted) {
        ZC_EXPECT(session.getSourceManager().getEntireTextForBuffer(buffer) ==
                  "let library = 0;"_zcb);
      }
    }
  }
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(userParsedModuleCount(session) == 2);
  ZC_REQUIRE(coreParsedModuleCount(session) == 3);
  auto checkerAuthority = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(checkerAuthority != zc::none);
  const auto& actualFingerprint = ZC_REQUIRE_NONNULL(checkerAuthority).fingerprint();
  auto graphLease = session.materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  ZC_EXPECT(userGraphModuleCount(graph) == 2);
  ZC_EXPECT(coreGraphModuleCount(graph) == 3);
  ZC_EXPECT(actualFingerprint.digest() != identity::Sha256Digest());
}

ZC_TEST("CompilerSession applies development dependencies only to development target kinds") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  auto registry = targetRegistry();
  {
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        developmentDependencyResolution(session.getPackageResolutionMemoryResource()),
        dependencySnapshots());
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);
    ZC_REQUIRE(session.getVerifiedCrateGraph() != zc::none);
    ZC_IF_SOME(graph, session.getVerifiedCrateGraph()) {
      ZC_EXPECT(graph.crates().size() == 1);
      ZC_EXPECT(graph.edges().size() == 0);
    }
  }
  {
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto input = VerifiedPackageSessionInput::from(
        requestForKind(registry, "app"_zc, identity::CrateTargetKind::Test, "integration"_zc),
        verifiedSelection(registry), verifiedSelection(registry),
        developmentDependencyResolution(session.getPackageResolutionMemoryResource()),
        dependencySnapshots());
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);
    ZC_REQUIRE(session.getVerifiedCrateGraph() != zc::none);
    ZC_IF_SOME(graph, session.getVerifiedCrateGraph()) {
      ZC_EXPECT(graph.crates().size() == 2);
      ZC_REQUIRE(graph.edges().size() == 1);
      ZC_EXPECT(graph.edges()[0].origin().kind() ==
                identity::CrateDependencyOriginKind::UserPackage);
      ZC_EXPECT(graph.edges()[0].origin().userPackageEdge().domain() ==
                identity::DependencyDomain::Development);
      ZC_EXPECT(graph.edges()[0].consumer().targetKind() == identity::CrateTargetKind::Test);
      ZC_EXPECT(graph.edges()[0].provider().targetKind() == identity::CrateTargetKind::Library);
    }
  }
}

ZC_TEST("CompilerSession excludes build-only dependencies from the final semantic context") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      buildDependencyResolution(session.getPackageResolutionMemoryResource()),
      buildDependencySnapshots());
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  ZC_REQUIRE(session.getVerifiedCrateGraph() != zc::none);
  ZC_IF_SOME(graph, session.getVerifiedCrateGraph()) {
    ZC_EXPECT(graph.crates().size() == 1);
    ZC_EXPECT(graph.packageEdges().size() == 0);
    ZC_EXPECT(graph.edges().size() == 0);
  }

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
}

ZC_TEST("CompilerSession rejects duplicate stable definitions before registry mutation") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "fn value() {}\nfn value() {}\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::RedeclareFunction) == 1);
}

ZC_TEST("CompilerSession rejects duplicate generic binders before registry mutation") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "fn run<T, T>();\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::DuplicateIdentifier) == 1);
}

ZC_TEST("CompilerSession reports non-literal stable array lengths as source failures") {
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, "fn run(size: i32) -> [i32; size] {}\n"_zc));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::ConstantExpressionNotAllowed) == 1);
}

// A parameter reborrow compiles through the full pipeline and publishes escape
// facts in the session output. The escape fact names the direct borrow input
// and carries a Direct route origin rooted at the input region. Region
// memberships are derived from the session-published verified inputs and
// confirm the input region is live at the function entry point.

ZC_TEST("CompilerSession publishes escape facts and region memberships for a parameter reborrow") {
  constexpr zc::StringPtr sourceText = "fn reborrow(value: &i32) -> &i32 { return &*value; }"_zc;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, sourceText));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());

  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  const auto& checkedMir = session.getOwnershipCheckedMirModules()[0];
  const auto& facts = checkedMir.facts();

  // Escape facts are published in the session output.
  const auto escapes = facts.escapes().escapes();
  ZC_REQUIRE(escapes.size() == 1);
  ZC_EXPECT(escapes[0].kind.isReturn());
  ZC_REQUIRE(escapes[0].proof.isDirectInput());
  ZC_EXPECT(escapes[0].proof.directInputValue().input.isParameter());
  ZC_EXPECT(escapes[0].proof.directInputValue().input.parameterValue().index == 0);
  ZC_REQUIRE(escapes[0].origins.size() == 1);
  ZC_EXPECT(escapes[0].origins[0].route.isDirect());
  ZC_EXPECT(escapes[0].origins[0].origin.root.region.isInput());

  // Region memberships are derived from session-published verified inputs.
  auto membershipsVerified = ownership::facts::RegionMembershipBuilder::build(
      facts.flow(), facts.loans(), checkedMir.builtMir(), checkedMir.eventOverlay());
  ZC_REQUIRE(membershipsVerified.isVerified());
  const auto memberships = membershipsVerified.verifiedValue().memberships();
  ZC_EXPECT(memberships.size() != 0);

  // The input region for parameter 0 must be live at the function entry point.
  const auto owner = checkedMir.builtMir().functions()[0].owner;
  const auto inputRegion = ownership::facts::RegionKey::inputRegion(
      owner, ownership::facts::BorrowInputKey::parameter(0));
  bool inputLiveAtEntry = false;
  for (const auto& membership : memberships) {
    if (membership.region == inputRegion &&
        membership.point.kind() == ownership::facts::PointKind::Cfg &&
        membership.point.cfgValue().point.kind() == ownership::MirPointKind::Entry) {
      inputLiveAtEntry = true;
      break;
    }
  }
  ZC_EXPECT(inputLiveAtEntry);

  // The session-published outlives inventory must record that the input region
  // outlives the reborrow loan: the input is live from entry and never killed,
  // so every point carrying the loan also carries the input.
  const auto outlives = facts.outlives().outlives();
  ZC_EXPECT(outlives.size() != 0);
  bool inputOutlivesLoan = false;
  for (const auto& fact : outlives) {
    if (fact.from == inputRegion && fact.to.isLoan()) {
      inputOutlivesLoan = true;
      break;
    }
  }
  ZC_EXPECT(inputOutlivesLoan);
}

ZC_TEST("CompilerSession phase entries are idempotent after successful checking") {
  constexpr zc::StringPtr sourceText = "let value = 0;"_zc;

  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  CompilerSession session(contextFactory, languageOptions, compilerOptions);
  auto registry = targetRegistry();
  auto input = VerifiedPackageSessionInput::from(
      request(registry), verifiedSelection(registry), verifiedSelection(registry),
      resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
      resolvedSourceSnapshots("app"_zc, sourceText));
  ZC_REQUIRE(input != zc::none);
  ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
  installCore(session);

  const auto roots = session.getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());

  const auto hirCount = session.getVerifiedHirModules().size();
  const auto ownershipCount = session.getOwnershipCheckedMirModules().size();
  const auto monoCount = session.getVerifiedMonoInstanceSets().size();
  ZC_REQUIRE(hirCount == 1);
  ZC_REQUIRE(ownershipCount == 1);
  ZC_REQUIRE(monoCount == 1);

  // Re-entering completed phases keeps every publication unchanged. check and
  // bind are safe reentries; parse is one-shot and reports false on a second
  // call rather than re-running the parse transaction.
  ZC_EXPECT(session.checkSources());
  ZC_EXPECT(session.bindSources());
  ZC_EXPECT(!session.parseSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getVerifiedHirModules().size() == hirCount);
  ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == ownershipCount);
  ZC_EXPECT(session.getVerifiedMonoInstanceSets().size() == monoCount);
  ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSession rejects phases invoked out of order and publishes nothing") {
  constexpr zc::StringPtr sourceText = "let value = 0;"_zc;

  // Session A: binding before parsing records an internal incident and fails
  // closed; every later phase and every downstream artifact stays absent.
  {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        resolvedSourceSnapshots("app"_zc, sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);

    ZC_EXPECT(!session.bindSources());
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
    ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 0);
    ZC_EXPECT(session.getVerifiedMonoInstanceSets().size() == 0);
    ZC_EXPECT(session.getCheckedFactsRepository() == zc::none);
    // The rejection is an internal fail-closed incident, not a user diagnostic.
    ZC_EXPECT(!session.hasDiagnosticErrors());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
  }

  // Session B: on a session that has never parsed, checking fails closed with
  // no semantic store and every publication absent; binding then fails the
  // same way. A later phase entry must never fabricate upstream artifacts.
  {
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    identity::SemanticContextFactory contextFactory;
    CompilerSession session(contextFactory, languageOptions, compilerOptions);
    auto registry = targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        request(registry), verifiedSelection(registry), verifiedSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), "app"_zc),
        resolvedSourceSnapshots("app"_zc, sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    installCore(session);

    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);

    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
    ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 0);
    ZC_EXPECT(session.getVerifiedMonoInstanceSets().size() == 0);
    ZC_EXPECT(session.getCheckedFactsRepository() == zc::none);
    ZC_EXPECT(!session.hasDiagnosticErrors());
  }
}

}  // namespace zomlang::compiler::driver
