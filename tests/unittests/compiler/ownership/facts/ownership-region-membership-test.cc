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
#include "compiler/ownership/facts/flow.h"
#include "compiler/ownership/facts/inputs.h"
#include "compiler/ownership/facts/loans.h"
#include "compiler/ownership/facts/paths.h"
#include "compiler/ownership/facts/region-membership.h"
#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/ownership/local-borrow-fixture.h"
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
  ZC_FAIL_REQUIRE("invalid region-membership fixture scalar");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid region-membership fixture feature set");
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
  ZC_FAIL_REQUIRE("invalid region-membership fixture target projection");
}

target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid region-membership fixture target profile name");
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
  ZC_FAIL_REQUIRE("invalid region-membership fixture target registry");
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid region-membership fixture target selection");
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
  ZC_FAIL_REQUIRE("invalid region-membership fixture compilation request");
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

/// Fixture that runs the full session pipeline and requires success.
class OwnershipPipelineFixture final {
public:
  explicit OwnershipPipelineFixture(zc::StringPtr sourceText)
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
    ZC_REQUIRE(session.checkSources());
    ZC_REQUIRE(!session.hasDiagnosticErrors());
    ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  }

  const mir::VerifiedBuiltMir& builtMir() const {
    return session.getOwnershipCheckedMirModules()[0].builtMir();
  }

  const VerifiedOwnershipEventOverlay& overlay() const {
    return session.getOwnershipCheckedMirModules()[0].eventOverlay();
  }

  const facts::VerifiedOwnershipInputs& inputs() const {
    return session.getOwnershipCheckedMirModules()[0].facts();
  }

private:
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
};

/// Asserts that a rejected ownership operation published exactly one invariant
/// failure of the expected kind and produced no verified ownership output.
/// Builds a region-membership candidate from the fixture's verified inputs.
ir::IrOperationResult<facts::VerifiedRegionMemberships> buildRegionMemberships(
    const OwnershipPipelineFixture& fixture) {
  return facts::RegionMembershipBuilder::build(fixture.inputs().flow(), fixture.inputs().loans(),
                                               fixture.builtMir(), fixture.overlay());
}

/// Builds and independently verifies region memberships from the fixture.
ir::IrOperationResult<facts::VerifiedRegionMemberships> buildAndVerifyRegionMemberships(
    const OwnershipPipelineFixture& fixture) {
  auto candidateResult = buildRegionMemberships(fixture);
  ZC_REQUIRE(candidateResult.isVerified());
  return zc::mv(candidateResult);
}

/// Returns true when the region is live at the given ownership point.
bool isRegionLiveAt(zc::ArrayPtr<const facts::RegionMembership> memberships,
                    const facts::RegionKey& region, const facts::Point& point) {
  for (const auto& membership : memberships) {
    if (membership.region == region && membership.point == point) return true;
  }
  return false;
}

/// Finds the sole function's entry CFG point in the verified flow.
const facts::Point& flowEntryPoint(const facts::VerifiedFlow& flow) {
  ZC_REQUIRE(flow.functions().size() == 1);
  for (const auto& point : flow.functions()[0].points) {
    if (point.kind() == facts::PointKind::Cfg &&
        point.cfgValue().point.kind() == MirPointKind::Entry) {
      return point;
    }
  }
  ZC_FAIL_REQUIRE("flow function has no entry CFG point");
}

/// Counts how many flow points carry the given region.
size_t countRegionLivePoints(zc::ArrayPtr<const facts::RegionMembership> memberships,
                             const facts::RegionKey& region) {
  size_t count = 0;
  for (const auto& membership : memberships) {
    if (membership.region == region) ++count;
  }
  return count;
}

}  // namespace

ZC_TEST("Region membership produces empty inventory for a scalar function") {
  OwnershipPipelineFixture fixture("fn entry() -> i32 { return 0; }"_zc);
  auto verified = buildAndVerifyRegionMemberships(fixture);
  ZC_REQUIRE(verified.isVerified());
  ZC_EXPECT(verified.verifiedValue().memberships().size() == 0);
}

// A parameter reborrow introduces one Input region seeded at the function entry
// CFG point. Input regions are never killed, so the region is live at every
// reachable flow point.

ZC_TEST("Region membership seeds input region at every point for a parameter reborrow") {
  OwnershipPipelineFixture fixture("fn reborrow(value: &i32) -> &i32 { return &*value; }"_zc);
  const auto& inputs = fixture.inputs();
  auto verified = buildAndVerifyRegionMemberships(fixture);
  ZC_REQUIRE(verified.isVerified());
  const auto& memberships = verified.verifiedValue().memberships();
  ZC_EXPECT(memberships.size() != 0);

  const auto owner = fixture.builtMir().functions()[0].owner;
  const auto inputRegion =
      facts::RegionKey::inputRegion(owner, facts::BorrowInputKey::parameter(0));
  const auto& entry = flowEntryPoint(inputs.flow());
  ZC_EXPECT(isRegionLiveAt(memberships, inputRegion, entry));

  // The Input region is never killed, so it must be live at every flow point.
  const auto flowPointCount = inputs.flow().functions()[0].points.size();
  ZC_EXPECT(countRegionLivePoints(memberships, inputRegion) == flowPointCount);

  // Every membership must name either the Input region or the reborrow Loan
  // region; no other region kinds are admissible for this shape.
  for (const auto& membership : memberships) {
    ZC_EXPECT(membership.region.isInput() || membership.region.isLoan());
  }
}

// A local borrow's region begins at the loan activation point.

ZC_TEST("Region membership activates loan region at borrow for a local borrow") {
  test::LocalBorrowFixture fixture;
  const auto& builtMir = fixture.builtMir();
  const auto& overlay = fixture.overlay();

  // Rebuild the flow and loan inventories from the verified test body.
  auto movePaths = facts::MovePathBuilder::build(builtMir, overlay);
  ZC_REQUIRE(movePaths.isVerified());

  auto flow = facts::FlowBuilder::build(builtMir, overlay);
  ZC_REQUIRE(flow.isVerified());

  auto loans = facts::LoanBuilder::build(movePaths.verifiedValue(), builtMir, overlay);
  ZC_REQUIRE(loans.isVerified());

  auto verified = facts::RegionMembershipBuilder::build(flow.verifiedValue(), loans.verifiedValue(),
                                                        builtMir, overlay);
  ZC_REQUIRE(verified.isVerified());
  const auto& memberships = verified.verifiedValue().memberships();
  ZC_EXPECT(memberships.size() != 0);

  // No reference parameters means no Input region.
  for (const auto& membership : memberships) { ZC_EXPECT(!membership.region.isInput()); }

  // The sole loan's region must be live from its activation point.
  ZC_REQUIRE(loans.verifiedValue().loans().size() == 1);
  const auto& loan = loans.verifiedValue().loans()[0];
  const auto loanRegion = facts::RegionKey::loanRegion(LoanKey{loan.issue});
  const auto& entry = flowEntryPoint(flow.verifiedValue());
  ZC_EXPECT(!isRegionLiveAt(memberships, loanRegion, entry));
  ZC_EXPECT(isRegionLiveAt(memberships, loanRegion, loan.activeFrom));
}

ZC_TEST("Region membership excludes both bypass edges in a seven-block nested branch") {
  OwnershipPipelineFixture fixture(R"zom(
fn choose(outer: bool, inner: bool, tail: bool, value: i32) -> i32 {
    let loan: &i32 = &value;
    if (outer) {
        if (inner) { return *loan; }
        if (tail) { return 2; }
        return 3;
    }
    return 4;
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  ZC_REQUIRE(function.blocks.size() == 7);
  const auto& outer = function.blocks[0];
  ZC_REQUIRE(outer.terminator.kind() == mir::MirTerminatorKind::SwitchInt);
  const auto& outerSwitch = outer.terminator.switchIntValue();
  ZC_REQUIRE(outerSwitch.arms.size() == 1);
  zc::Maybe<const mir::MirBasicBlock&> innerBlock;
  for (const auto& block : function.blocks) {
    if (block.id == outerSwitch.arms[0].target) innerBlock = block;
  }
  const auto& inner = ZC_REQUIRE_NONNULL(innerBlock);
  ZC_REQUIRE(inner.terminator.kind() == mir::MirTerminatorKind::SwitchInt);
  const auto& innerSwitch = inner.terminator.switchIntValue();
  ZC_REQUIRE(innerSwitch.arms.size() == 1);

  const auto outerUseEdge =
      facts::Point::cfg(MirPoint::edge(outer.id, 0, outerSwitch.arms[0].target));
  const auto outerBypassEdge =
      facts::Point::cfg(MirPoint::edge(outer.id, 1, outerSwitch.defaultTarget));
  const auto innerUseEdge =
      facts::Point::cfg(MirPoint::edge(inner.id, 0, innerSwitch.arms[0].target));
  const auto innerBypassEdge =
      facts::Point::cfg(MirPoint::edge(inner.id, 1, innerSwitch.defaultTarget));
  const auto& flow = fixture.inputs().flow().functions()[0];
  ZC_REQUIRE(flow.points.contains(outerUseEdge));
  ZC_REQUIRE(flow.points.contains(outerBypassEdge));
  ZC_REQUIRE(flow.points.contains(innerUseEdge));
  ZC_REQUIRE(flow.points.contains(innerBypassEdge));

  const auto loans = fixture.inputs().loans().loans();
  ZC_REQUIRE(loans.size() == 1);
  const auto region = facts::RegionKey::loanRegion(LoanKey{loans[0].issue});
  const auto verified = buildAndVerifyRegionMemberships(fixture);
  const auto memberships = verified.verifiedValue().memberships();
  ZC_EXPECT(isRegionLiveAt(memberships, region, loans[0].activeFrom));
  ZC_EXPECT(isRegionLiveAt(memberships, region, outerUseEdge));
  ZC_EXPECT(isRegionLiveAt(memberships, region, innerUseEdge));
  ZC_EXPECT(!isRegionLiveAt(memberships, region, outerBypassEdge));
  ZC_EXPECT(!isRegionLiveAt(memberships, region, innerBypassEdge));
}

ZC_TEST("Region membership limits an unused loan to activation") {
  OwnershipPipelineFixture fixture(
      "fn unused(value: i32) -> i32 { let loan: &i32 = &value; return 0; }"_zc);
  const auto loans = fixture.inputs().loans().loans();
  ZC_REQUIRE(loans.size() == 1);
  const auto region = facts::RegionKey::loanRegion(LoanKey{loans[0].issue});
  const auto verified = buildAndVerifyRegionMemberships(fixture);
  const auto memberships = verified.verifiedValue().memberships();
  ZC_EXPECT(isRegionLiveAt(memberships, region, loans[0].activeFrom));
  ZC_EXPECT(countRegionLivePoints(memberships, region) == 1);
}

ZC_TEST("Region membership preserves outlives through a reborrow used on both branches") {
  OwnershipPipelineFixture fixture(R"zom(
fn choose(value: &i32, branch: bool) -> i32 {
    let parent: &i32 = &*value;
    let child: &i32 = &*parent;
    if (branch) { return *child; }
    return *child;
}
)zom"_zc);
  const auto loans = fixture.inputs().loans().loans();
  ZC_REQUIRE(loans.size() == 2);
  const size_t parentIndex =
      loans[1].source.place.local() == loans[0].destination.place.local() ? 0 : 1;
  const auto& parent = loans[parentIndex];
  const auto& child = loans[1 - parentIndex];
  ZC_REQUIRE(child.source.place.local() == parent.destination.place.local());
  const auto inputRegion =
      facts::RegionKey::inputRegion(parent.owner, facts::BorrowInputKey::parameter(0));
  const auto parentRegion = facts::RegionKey::loanRegion(LoanKey{parent.issue});
  const auto childRegion = facts::RegionKey::loanRegion(LoanKey{child.issue});
  const auto verified = buildAndVerifyRegionMemberships(fixture);
  const auto memberships = verified.verifiedValue().memberships();
  ZC_EXPECT(isRegionLiveAt(memberships, parentRegion, child.activeFrom));
  ZC_EXPECT(countRegionLivePoints(memberships, childRegion) > 1);
  for (const auto& member : memberships) {
    if (member.region == childRegion) {
      ZC_EXPECT(isRegionLiveAt(memberships, parentRegion, member.point));
    }
  }

  const auto outlives = fixture.inputs().outlives().outlives();
  const auto relates = [&](const facts::RegionKey& from, const facts::RegionKey& to) {
    for (const auto& relation : outlives) {
      if (relation.from == from && relation.to == to) return true;
    }
    return false;
  };
  ZC_EXPECT(relates(inputRegion, parentRegion));
  ZC_EXPECT(relates(parentRegion, childRegion));
  ZC_EXPECT(relates(inputRegion, childRegion));
  ZC_EXPECT(!relates(childRegion, parentRegion));
}

ZC_TEST("Region membership ends the original loan after a mutable reference overwrite") {
  OwnershipPipelineFixture fixture(R"zom(
fn reassign() -> i32 {
    mut first: i32 = 1;
    mut second: i32 = 2;
    mut loan: &mut i32 = &mut first;
    *loan = 3;
    loan = &mut second;
    first = 4;
    return *loan;
}
)zom"_zc);
  const auto loans = fixture.inputs().loans().loans();
  ZC_REQUIRE(loans.size() == 2);
  const auto& function = fixture.builtMir().functions()[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  const auto& block = function.blocks[0];
  const auto& firstLoan = loans[0];
  const auto& secondLoan = loans[1];
  ZC_REQUIRE(firstLoan.issue.location.point.beforeStatementValue().ordinal <
             secondLoan.issue.location.point.beforeStatementValue().ordinal);
  const auto originalRegion = facts::RegionKey::loanRegion(LoanKey{firstLoan.issue});
  const auto replacementRegion = facts::RegionKey::loanRegion(LoanKey{secondLoan.issue});
  const auto verified = buildAndVerifyRegionMemberships(fixture);
  const auto memberships = verified.verifiedValue().memberships();
  ZC_EXPECT(isRegionLiveAt(memberships, originalRegion, firstLoan.activeFrom));
  ZC_EXPECT(countRegionLivePoints(memberships, originalRegion) > 1);
  bool foundOverwrite = false;
  for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
    const auto& statement = block.statements[ordinal];
    if (statement.kind() != mir::MirStatementKind::Assign) continue;
    const auto& assignment = statement.assignmentValue();
    if (assignment.initialization != mir::MirInitializationKind::Overwrite ||
        assignment.destination.local() != firstLoan.destination.place.local() ||
        assignment.destination.projections().size() != 0) {
      continue;
    }
    foundOverwrite = true;
    const auto afterOverwrite = facts::Point::cfg(MirPoint::afterStatement(block.id, ordinal));
    ZC_EXPECT(!isRegionLiveAt(memberships, originalRegion, afterOverwrite));
    ZC_EXPECT(isRegionLiveAt(memberships, replacementRegion, afterOverwrite));
  }
  ZC_EXPECT(foundOverwrite);
}

ZC_TEST("Region membership follows each reaching carrier through a join") {
  OwnershipPipelineFixture fixture(R"zom(
fn choose(reassign: bool) -> i32 {
    mut first: i32 = 1;
    let second: i32 = 2;
    mut loan: &i32 = &first;
    if (reassign) {
        loan = &second;
        first = 3;
    }
    return *loan;
}
)zom"_zc);
  const auto& outer = fixture.builtMir().functions()[0].blocks[0];
  ZC_REQUIRE(outer.terminator.kind() == mir::MirTerminatorKind::SwitchInt);
  const auto& branch = outer.terminator.switchIntValue();
  ZC_REQUIRE(branch.arms.size() == 1);
  const auto reassignmentEdge =
      facts::Point::cfg(MirPoint::edge(outer.id, 0, branch.arms[0].target));
  const auto originalEdge = facts::Point::cfg(MirPoint::edge(outer.id, 1, branch.defaultTarget));
  const auto loans = fixture.inputs().loans().loans();
  ZC_REQUIRE(loans.size() == 2);
  const auto& original = loans[0].issue.location.point.beforeStatementValue();
  ZC_REQUIRE(original.block == outer.id);
  const auto region = facts::RegionKey::loanRegion(LoanKey{loans[0].issue});
  const auto verified = buildAndVerifyRegionMemberships(fixture);
  const auto memberships = verified.verifiedValue().memberships();
  ZC_EXPECT(isRegionLiveAt(memberships, region, originalEdge));
  ZC_EXPECT(!isRegionLiveAt(memberships, region, reassignmentEdge));
}

// Every region-membership candidate carries lineage fields that bind it to the
// Built MIR, event overlay, and borrow-evidence composition. Tampering any one
// field must make the independent verifier reject the candidate with an input
// revision mismatch.

// The verifier independently reconstructs the expected membership inventory. A
// candidate that carries a membership the reconstruction does not derive (a
// spurious row on an otherwise empty scalar function) must be rejected.

// The verifier independently reconstructs the expected membership inventory. A
// candidate that drops every membership the reconstruction derives (an empty
// candidate on a reborrow function) must be rejected.

}  // namespace zomlang::compiler::ownership
