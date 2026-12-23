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

#include "compiler/basic/crypto/sha256.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/interface/borrow-evidence.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/built-mir.h"
#include "compiler/ownership/facts/capture.h"
#include "compiler/ownership/facts/inputs.h"
#include "compiler/ownership/facts/paths.h"
#include "compiler/ownership/overlay/drop-elaborated-mir.h"
#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::ownership {
namespace {

namespace driver = zomlang::compiler::driver;
namespace package = ::zomlang::compiler::package;
namespace facts = zomlang::compiler::ownership::facts;

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid capture fixture scalar");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid capture fixture feature set");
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
  ZC_FAIL_REQUIRE("invalid capture fixture target projection");
}

target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid capture fixture target profile name");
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
  ZC_FAIL_REQUIRE("invalid capture fixture target registry");
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid capture fixture target selection");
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
  ZC_FAIL_REQUIRE("invalid capture fixture compilation request");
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

class CapturePipelineFixture final {
public:
  explicit CapturePipelineFixture(zc::StringPtr sourceText, bool accepted = true)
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
    ZC_REQUIRE(session.checkSources() == accepted);
    ZC_REQUIRE(session.hasDiagnosticErrors() != accepted);
    ZC_REQUIRE(session.getIncidents().empty());
    ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == (accepted ? 1u : 0u));
  }

  const mir::VerifiedBuiltMir& builtMir() const {
    return session.getOwnershipCheckedMirModules()[0].builtMir();
  }

  const facts::VerifiedOwnershipInputs& inputs() const {
    return session.getOwnershipCheckedMirModules()[0].facts();
  }

  const VerifiedOwnershipEventOverlay& overlay() const {
    return session.getOwnershipCheckedMirModules()[0].eventOverlay();
  }

  zc::ArrayPtr<const DropDischargeRecord> discharges() const {
    return session.getVerifiedExecutableMirModules()[0].discharges();
  }

  size_t countDiagnostic(diagnostics::DiagID code) {
    ZC_REQUIRE(session.finalizeDiagnostics());
    size_t found = 0;
    for (const auto& diagnostic :
         ZC_REQUIRE_NONNULL(session.getDiagnostics()).authoritative().diagnostics()) {
      if (diagnostic.code() == code) ++found;
    }
    return found;
  }

private:
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
};

ZC_TEST("Ownership capture derivation produces no captures for a scalar function") {
  CapturePipelineFixture fixture("fn entry() -> i32 { return 0; }"_zc);
  const auto& inputs = fixture.inputs();

  ZC_EXPECT(inputs.captures().captures().size() == 0);
}

ZC_TEST("Ownership capture derivation produces no captures for a reborrow function") {
  CapturePipelineFixture fixture("fn reborrow(value: &i32) -> &i32 { return &*value; }"_zc);
  const auto& inputs = fixture.inputs();

  // The reborrow fixture carries references and escapes but no closures, so
  // the capture inventory stays empty alongside the non-empty escape inventory.
  ZC_EXPECT(inputs.escapes().escapes().size() == 1);
  ZC_EXPECT(inputs.captures().captures().size() == 0);
}

ZC_TEST("Ownership verifies by-value, shared, and mutable environment slots") {
  CapturePipelineFixture fixture(
      "fn read(value: &i32) -> i32 { return *value; }\n"
      "fn calculate(offset: i32) -> i32 {\n"
      "  let addend: i32 = 5;\n"
      "  mut counter: i32 = 7;\n"
      "  let update = fn(step: i32) -> i32 {\n"
      "    counter += step;\n"
      "    return counter + read(&addend) + offset;\n"
      "  };\n"
      "  let first = update(3);\n"
      "  let second = update(4);\n"
      "  return first + second + counter;\n"
      "}"_zc);
  const auto& inputs = fixture.inputs();
  const auto captures = inputs.captures().captures();
  ZC_REQUIRE(captures.size() == 3);
  size_t copied = 0;
  size_t shared = 0;
  size_t exclusive = 0;
  for (uint32_t index = 0; index < captures.size(); ++index) {
    const auto& capture = captures[index];
    ZC_EXPECT(capture.definition == captures[0].definition);
    ZC_EXPECT(capture.construction == captures[0].construction);
    ZC_EXPECT(capture.operand.operandOrdinal == index);
    if (capture.mode == checker::checked::CaptureMode::Copy) {
      ++copied;
      ZC_EXPECT(capture.capturedRegion == zc::none);
    } else {
      ZC_REQUIRE(capture.capturedRegion != zc::none);
      ZC_EXPECT(ZC_ASSERT_NONNULL(capture.capturedRegion).isLoan());
      shared += capture.mode == checker::checked::CaptureMode::SharedReference;
      exclusive += capture.mode == checker::checked::CaptureMode::MutableReference;
    }
  }
  ZC_EXPECT(copied == 1);
  ZC_EXPECT(shared == 1);
  ZC_EXPECT(exclusive == 1);
  const auto escapes = inputs.escapes().escapes();
  ZC_REQUIRE(escapes.size() == 2);
  for (const auto& escape : escapes) {
    ZC_EXPECT(escape.kind.isClosureCapture());
    ZC_EXPECT(escape.proof.isContained());
  }
}

ZC_TEST("Ownership drops the unmoved component of a partial closure environment") {
  CapturePipelineFixture fixture(
      "import core::marker::{Copy};\n"
      "struct Parcel { mut value: i32, deinit() { this.value = 0; } }\n"
      "impl !Copy for Parcel;\n"
      "fn consume(parcel: Parcel) -> i32 { return parcel.value; }\n"
      "fn entry() -> i32 {\n"
      "  let first = Parcel { value: 20 };\n"
      "  let second = Parcel { value: 22 };\n"
      "  let deliver = fn(useFirst: bool) -> i32 {\n"
      "    if (useFirst) { return consume(first) + 22; }\n"
      "    return consume(second) + 20;\n"
      "  };\n"
      "  return deliver(true);\n"
      "}"_zc);
  const auto captures = fixture.inputs().captures().captures();
  ZC_REQUIRE(captures.size() == 2);
  for (const auto& capture : captures) {
    ZC_EXPECT(capture.mode == checker::checked::CaptureMode::Move);
    ZC_EXPECT(capture.capturedRegion == zc::none);
  }
  zc::Vector<uint32_t> droppedSlots;
  for (const auto& discharge : fixture.discharges()) {
    if (discharge.event.location.owner != captures[0].definition) continue;
    ZC_EXPECT(discharge.nativeDrop);
    ZC_REQUIRE(discharge.components.size() == 1);
    const auto& component = discharge.components[0];
    ZC_REQUIRE(component.action != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(component.action).is<LogicalDropDeclaredAction>());
    ZC_EXPECT(discharge.mode == facts::DropPlanMode::Closed);
    const auto projections = component.place.place.projections();
    ZC_REQUIRE(projections.size() == 1);
    ZC_REQUIRE(projections[0].kind() == mir::MirProjectionKind::PositionalField);
    const auto slot = projections[0].positionalFieldValue().index;
    ZC_EXPECT(!droppedSlots.contains(slot));
    droppedSlots.add(slot);
  }
  ZC_EXPECT(droppedSlots.size() == 2);
}

ZC_TEST("Conditional capture consumption retains an open drop at the join") {
  CapturePipelineFixture fixture(
      "import core::marker::{Copy};\n"
      "struct Parcel { mut value: i32, deinit() { this.value = 0; } }\n"
      "impl !Copy for Parcel;\n"
      "fn consume(parcel: Parcel) -> i32 { return parcel.value; }\n"
      "fn entry() -> i32 {\n"
      "  let parcel = Parcel { value: 42 };\n"
      "  let deliver = fn(enabled: bool) -> i32 {\n"
      "    mut result: i32 = 42;\n"
      "    if (enabled) { result = consume(parcel); }\n"
      "    return result;\n"
      "  };\n"
      "  return deliver(true);\n"
      "}"_zc);
  const auto captures = fixture.inputs().captures().captures();
  ZC_REQUIRE(captures.size() == 1);
  size_t closureDrops = 0;
  size_t parameterDrops = 0;
  for (const auto& discharge : fixture.discharges()) {
    if (!discharge.nativeDrop) continue;
    if (discharge.event.location.owner == captures[0].definition) {
      ZC_EXPECT(discharge.mode == facts::DropPlanMode::Open);
      ++closureDrops;
    } else if (discharge.components[0].subject.introduction.location.point.kind() ==
               MirPointKind::Entry) {
      ZC_EXPECT(discharge.mode == facts::DropPlanMode::Closed);
      ++parameterDrops;
    }
  }
  ZC_EXPECT(closureDrops == 1);
  ZC_EXPECT(parameterDrops == 1);
}

ZC_TEST("Ownership captures an error union binding by move") {
  CapturePipelineFixture fixture(
      "import core::marker::{Copy};\n"
      "struct Parcel { mut value: i32, deinit() { this.value = 0; } }\n"
      "impl !Copy for Parcel;\n"
      "fn produce(flag: bool) -> Parcel raises i32 {\n"
      "  let parcel = Parcel { value: 1 };\n"
      "  if (flag) { return parcel; }\n"
      "  return 1;\n"
      "}\n"
      "fn entry(flag: bool) -> i32 {\n"
      "  let held = produce(flag);\n"
      "  let deliver = fn() -> i32 { let copy = held; return 0; };\n"
      "  return deliver();\n"
      "}"_zc);
  const auto captures = fixture.inputs().captures().captures();
  ZC_REQUIRE(captures.size() == 1);
  ZC_EXPECT(captures[0].mode == checker::checked::CaptureMode::Move);
  ZC_EXPECT(captures[0].capturedRegion == zc::none);
}

ZC_TEST("Ownership captures an object binding by move") {
  CapturePipelineFixture fixture(
      "import core::marker::{Copy};\n"
      "struct Parcel { mut value: i32, deinit() { this.value = 0; } }\n"
      "impl !Copy for Parcel;\n"
      "fn entry(input: { a: Parcel, b: Parcel }) -> { a: Parcel, b: Parcel } {\n"
      "  let deliver = () -> { a: Parcel, b: Parcel } => input;\n"
      "  return deliver();\n"
      "}"_zc);
  const auto captures = fixture.inputs().captures().captures();
  ZC_REQUIRE(captures.size() == 1);
  ZC_EXPECT(captures[0].mode == checker::checked::CaptureMode::Move);
  ZC_EXPECT(captures[0].capturedRegion == zc::none);
}

ZC_TEST("A live mutable capture rejects reads of its outer binding") {
  CapturePipelineFixture fixture(
      "fn entry() -> i32 {\n"
      "  mut value: i32 = 7;\n"
      "  let change = fn(step: i32) -> i32 { value += step; return value; };\n"
      "  let old: i32 = value;\n"
      "  return change(5) + old;\n"
      "}"_zc,
      false);
  ZC_EXPECT(fixture.countDiagnostic(diagnostics::DiagID::SharedBorrowConflicts) == 1);
}

}  // namespace
}  // namespace zomlang::compiler::ownership
