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
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/ownership/facts/inputs.h"
#include "compiler/ownership/overlay/ownership-checked-mir.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/ownership/ownership-facts-differential-oracle.h"
#include "zc/core/encoding.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::ownership {
namespace {

namespace driver = zomlang::compiler::driver;
namespace package = ::zomlang::compiler::package;

// ---------------------------------------------------------------------------
// Pipeline fixture (mirrors the OwnershipPipelineFixture pattern in
// ownership-event-overlay-test.cc; duplicated here because that fixture lives
// in an anonymous namespace).
// ---------------------------------------------------------------------------

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid ownership fixture scalar");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid ownership fixture feature set");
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
  ZC_FAIL_REQUIRE("invalid ownership fixture target projection");
}

target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid ownership fixture target profile name");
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
  ZC_FAIL_REQUIRE("invalid ownership fixture target registry");
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid ownership fixture target selection");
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
  ZC_FAIL_REQUIRE("invalid ownership fixture compilation request");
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

  interface::borrow_evidence::VerifiedBorrowEvidence cloneBorrowEvidence() const {
    const auto repository = session.getBorrowEvidenceRepository();
    ZC_REQUIRE(repository != zc::none);
    ZC_IF_SOME(value, repository) {
      const auto evidence = value.capability().lookup(builtMir().borrowEvidenceLease());
      ZC_REQUIRE(evidence.isResolved());
      return evidence.evidence().clone();
    }
    ZC_UNREACHABLE
  }

  driver::CompilerSession& compilerSession() noexcept { return session; }
  const driver::CompilerSession& compilerSession() const noexcept { return session; }

private:
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
};

const facts::VerifiedOwnershipInputs& ownershipInputs(const driver::CompilerSession& session) {
  const auto checkedMir = session.getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  return checkedMir[0].facts();
}

/// \brief Recomputes all eight facts inventories with the differential oracle
/// and compares each against production as sets.
void expectOracleMatchesInventory(const OwnershipPipelineFixture& fixture) {
  const auto& session = fixture.compilerSession();
  const auto& builtMir = fixture.builtMir();
  const auto& overlay = session.getOwnershipCheckedMirModules()[0].eventOverlay();
  auto evidence = fixture.cloneBorrowEvidence();
  const auto& inputs = ownershipInputs(session);
  const test_oracle::OwnershipFactsOracle oracle(builtMir, overlay, evidence);

  {
    auto derived = oracle.movePaths();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(test_oracle::matchesMovePaths(value.asPtr(), inputs.movePaths().functions()));
    }
  }
  {
    auto derived = oracle.flow();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(test_oracle::matchesFlow(value.asPtr(), inputs.flow().functions()));
    }
  }
  {
    auto derived = oracle.initialization();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(
          test_oracle::matchesInitialization(value.asPtr(), inputs.initialization().functions()));
    }
  }
  {
    auto derived = oracle.loans();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(test_oracle::matchesLoans(value.asPtr(), inputs.loans().loans()));
    }
  }
  {
    auto derived = oracle.references();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(test_oracle::matchesReferences(value.asPtr(), inputs.references().definitions()));
    }
  }
  {
    auto derived = oracle.regions();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(test_oracle::matchesRegions(value.asPtr(), inputs.regions().regions()));
    }
  }
  {
    auto derived = oracle.states();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(test_oracle::matchesStates(value.asPtr(), inputs.states().states()));
    }
  }
  {
    auto derived = oracle.resources();
    ZC_REQUIRE(derived != zc::none);
    ZC_IF_SOME(value, derived) {
      ZC_EXPECT(test_oracle::matchesResources(value.asPtr(), inputs.resources().functions()));
    }
  }
}

zc::Vector<facts::ResourceFunction> checkResourceGraph(const OwnershipPipelineFixture& fixture) {
  const auto& session = fixture.compilerSession();
  const auto& inputs = ownershipInputs(session);
  auto evidence = fixture.cloneBorrowEvidence();
  const auto& overlay = session.getOwnershipCheckedMirModules()[0].eventOverlay();
  const test_oracle::OwnershipFactsOracle oracle(fixture.builtMir(), overlay, evidence);
  auto flow = oracle.flow();
  ZC_REQUIRE(test_oracle::matchesFlow(ZC_REQUIRE_NONNULL(flow).asPtr(), inputs.flow().functions()));
  auto functions = oracle.resources();
  auto& result = ZC_REQUIRE_NONNULL(functions);
  ZC_REQUIRE(test_oracle::matchesResources(result.asPtr(), inputs.resources().functions()));
  return zc::mv(result);
}

}  // namespace

ZC_TEST("Facts oracle matches production for a scalar local return") {
  OwnershipPipelineFixture fixture("fn entry() -> i32 { let value = 0; return value; }"_zc);
  expectOracleMatchesInventory(fixture);
}

ZC_TEST("Facts oracle matches production for an aggregate local return") {
  OwnershipPipelineFixture fixture(
      "import core::marker::{Copy};\n"
      "struct Cell { value: i32, }\n"
      "impl !Copy for Cell;\n"
      "fn entry() -> Cell { let cell = Cell { value: 0 }; return cell; }"_zc);
  expectOracleMatchesInventory(fixture);
}

ZC_TEST("Resource oracle distinguishes declared actions across owned aggregate projections") {
  OwnershipPipelineFixture fixture(
      "struct Parcel { digit: i32, deinit() {} }\n"
      "struct Group { pair: (Parcel, Parcel), array: [Parcel; 3] }\n"
      "fn entry(group: Group) {}"_zc);
  auto oracle = checkResourceGraph(fixture);
  ZC_REQUIRE(oracle.size() == 1);
  auto& plans = oracle[0].dropPlans;
  ZC_REQUIRE(plans.size() == 5);
  for (const auto& plan : plans) {
    ZC_EXPECT(plan.mode == facts::DropPlanMode::Open);
    ZC_REQUIRE(plan.components.size() == 1);
    ZC_EXPECT(plan.components[0].action != zc::none);
  }
  const auto& actual = ownershipInputs(fixture.compilerSession()).resources();
  plans[0].mode = facts::DropPlanMode::Closed;
  ZC_EXPECT(!test_oracle::matchesResources(oracle.asPtr(), actual.functions()));
  plans[0].mode = facts::DropPlanMode::Open;
  plans[1].components[0].action = zc::none;
  ZC_EXPECT(!test_oracle::matchesResources(oracle.asPtr(), actual.functions()));
}

ZC_TEST("Facts oracle matches production for a parameter reborrow return") {
  OwnershipPipelineFixture fixture("fn entry(p: &i32) -> &i32 { return &*p; }"_zc);
  expectOracleMatchesInventory(fixture);
}

ZC_TEST("Facts oracle matches production for a mutable parameter reborrow return") {
  OwnershipPipelineFixture fixture("fn entry(p: &mut i32) -> &mut i32 { return &mut *p; }"_zc);
  expectOracleMatchesInventory(fixture);
}

ZC_TEST("Linear oracle detects missing backedges, consumptions and SCC members") {
  OwnershipPipelineFixture fixture(R"zom(
import core::marker::{Copy, Linear};
struct Cell { value: i32 }
impl !Copy for Cell;
unsafe impl Linear for Cell;
fn cycle(input: Cell, count: i32) -> Cell {
  mut value = input;
  mut temporary: Cell;
  mut remaining = count;
  while (remaining > 0) {
    temporary = value;
    value = temporary;
    remaining -= 1;
  }
  return value;
}
)zom"_zc);
  auto oracle = checkResourceGraph(fixture);
  const auto actual = ownershipInputs(fixture.compilerSession()).resources().functions();
  ZC_REQUIRE(oracle.size() == 1);
  auto& graph = oracle[0];
  ZC_REQUIRE(graph.linearObligations.size() == 1);
  auto& obligation = graph.linearObligations[0];
  ZC_EXPECT(obligation.key.introduction.location.point.kind() == MirPointKind::Entry);
  ZC_EXPECT(obligation.transfers.size() == 3);
  ZC_REQUIRE(obligation.consumptions.size() == 1);
  ZC_EXPECT(obligation.consumptions[0].kind == facts::LinearConsumptionKind::Return);
  ZC_EXPECT(graph.linearCarriers.size() == 4);
  ZC_EXPECT(graph.linearSccs.size() == 3);
  size_t merges = 0;
  for (auto& carrier : graph.linearCarriers) {
    if (carrier.incoming.size() != 2) continue;
    ++merges;
    auto missing = carrier.incoming.back().clone();
    carrier.incoming.removeLast();
    ZC_EXPECT(!test_oracle::matchesResources(oracle.asPtr(), actual));
    carrier.incoming.add(zc::mv(missing));
  }
  ZC_EXPECT(merges == 1);
  size_t cycles = 0;
  for (auto& component : graph.linearSccs) {
    if (component.carriers.size() != 2) continue;
    ++cycles;
    auto missing = component.carriers.back().clone();
    component.carriers.removeLast();
    ZC_EXPECT(!test_oracle::matchesResources(oracle.asPtr(), actual));
    component.carriers.add(zc::mv(missing));
  }
  ZC_EXPECT(cycles == 1);
  ZC_EXPECT(test_oracle::matchesResources(oracle.asPtr(), actual));
  obligation.consumptions.removeLast();
  ZC_EXPECT(!test_oracle::matchesResources(oracle.asPtr(), actual));
}

ZC_TEST("Linear oracle preserves both diamond predecessors at the shared transfer") {
  OwnershipPipelineFixture fixture(R"zom(
import core::marker::{Copy, Linear};
struct Cell { value: i32 }
impl !Copy for Cell;
unsafe impl Linear for Cell;
fn choose(input: Cell, take: bool) -> Cell {
  mut value = input;
  mut temporary: Cell;
  if (take) {
    temporary = value;
    value = temporary;
  } else {
    temporary = value;
    value = temporary;
  }
  let output = value;
  return output;
}
)zom"_zc);
  auto oracle = checkResourceGraph(fixture);
  ZC_REQUIRE(oracle.size() == 1);
  const auto& graph = oracle[0];
  ZC_REQUIRE(graph.linearObligations.size() == 1);
  ZC_EXPECT(graph.linearObligations[0].transfers.size() == 6);
  ZC_EXPECT(graph.linearCarriers.size() == 7);
  ZC_EXPECT(graph.linearSccs.size() == 7);
  size_t merges = 0;
  for (const auto& carrier : graph.linearCarriers) {
    if (carrier.incoming.size() != 2) continue;
    ++merges;
    const auto& first = carrier.incoming[0];
    const auto& second = carrier.incoming[1];
    ZC_EXPECT(first.predecessor.creation != second.predecessor.creation);
    ZC_EXPECT(first.transfer.event == second.transfer.event);
  }
  ZC_EXPECT(merges == 1);
}

ZC_TEST("Linear oracle distinguishes parameter and normal-edge generations in a loop") {
  OwnershipPipelineFixture fixture(R"zom(
import core::marker::{Copy, Linear};
struct Cell { value: i32 }
impl !Copy for Cell;
unsafe impl Linear for Cell;
fn keep(item: Cell) -> Cell { return item; }
fn refresh(input: Cell, count: i32) -> Cell {
  mut value = input;
  mut remaining = count;
  while (remaining > 0) {
    value = keep(value);
    remaining -= 1;
  }
  return value;
}
)zom"_zc);
  auto oracle = checkResourceGraph(fixture);
  size_t generations = 0;
  for (const auto& graph : oracle) {
    if (graph.linearObligations.size() != 2) continue;
    ZC_EXPECT(graph.linearCarriers.size() == 4);
    for (const auto& obligation : graph.linearObligations) {
      ZC_EXPECT(obligation.transfers.size() == 1);
      ZC_REQUIRE(obligation.consumptions.size() == 2);
      ZC_EXPECT(obligation.consumptions[0].kind != obligation.consumptions[1].kind);
      ++generations;
    }
  }
  ZC_EXPECT(generations == 2);
}

ZC_TEST("Linear oracle tracks aggregate moves and separate uses of sibling fields") {
  OwnershipPipelineFixture fixture(R"zom(
import core::marker::{Copy, Linear};
struct Cell { value: i32 }
impl !Copy for Cell;
unsafe impl Linear for Cell;
struct Pair { first: Cell, second: Cell }
fn wrap(a: Cell, b: Cell) -> Pair {
  let pair = Pair { first: a, second: b };
  let moved = pair;
  return moved;
}
fn sink(item: Cell) -> i32 { return sink(item); }
fn unwrap(pair: Pair) -> Cell {
  let second = pair.second;
  sink(second);
  return pair.first;
}
)zom"_zc);
  auto oracle = checkResourceGraph(fixture);
  size_t fields = 0;
  size_t wrapped = 0;
  for (const auto& graph : oracle) {
    if (graph.linearObligations.size() != 2) continue;
    for (const auto& obligation : graph.linearObligations) {
      ZC_REQUIRE(obligation.consumptions.size() == 1);
      if (obligation.key.place.place.projections().size() == 1) {
        ++fields;
      } else {
        ZC_EXPECT(obligation.transfers.size() == 2);
        ZC_EXPECT(obligation.consumptions[0].place.place.projections().size() == 1);
        ++wrapped;
      }
    }
  }
  ZC_EXPECT(fields == 2);
  ZC_EXPECT(wrapped == 2);
}

ZC_TEST("Linear oracle evaluates both sibling sources before an in-place swap commits") {
  OwnershipPipelineFixture fixture(R"zom(
import core::marker::{Copy, Linear};
struct Cell { value: i32 }
impl !Copy for Cell;
unsafe impl Linear for Cell;
struct Pair { first: Cell, second: Cell }
fn swap(input: Pair) -> Pair {
  mut pair = input;
  pair = Pair { first: pair.second, second: pair.first };
  return pair;
}
)zom"_zc);
  auto oracle = checkResourceGraph(fixture);
  ZC_REQUIRE(oracle.size() == 1);
  const auto& graph = oracle[0];
  ZC_REQUIRE(graph.linearObligations.size() == 2);
  ZC_EXPECT(graph.linearCarriers.size() == 6);
  ZC_EXPECT(graph.linearSccs.size() == 6);
  const auto actual = ownershipInputs(fixture.compilerSession()).resources().functions();
  ZC_REQUIRE(actual.size() == 1);
  ZC_REQUIRE(actual[0].linearObligations.size() == 2);
  for (const auto& obligation : graph.linearObligations) {
    ZC_REQUIRE(obligation.transfers.size() == 2);
    const auto& move = obligation.transfers[1];
    ZC_EXPECT(test_oracle::sameMovePathKey(obligation.transfers[0].to, move.from));
    ZC_EXPECT(move.from.place.local() == move.to.place.local());
    ZC_EXPECT(!test_oracle::sameMovePathKey(move.from, move.to));
    ZC_REQUIRE(obligation.consumptions.size() == 1);
    ZC_EXPECT(test_oracle::sameMovePathKey(obligation.consumptions[0].place, move.to));
    size_t matches = 0;
    for (const auto& produced : actual[0].linearObligations) {
      if (test_oracle::sameObligation(obligation, produced)) ++matches;
    }
    ZC_EXPECT(matches == 1);
  }
  const auto& first = graph.linearObligations[0].transfers[1];
  const auto& second = graph.linearObligations[1].transfers[1];
  ZC_EXPECT(first.event.location == second.event.location);
  ZC_EXPECT(first.event.operandOrdinal != second.event.operandOrdinal);
  ZC_EXPECT(test_oracle::sameMovePathKey(first.from, second.to));
  ZC_EXPECT(test_oracle::sameMovePathKey(first.to, second.from));
}

ZC_TEST("Linear oracle requires independent consumption of the source and its copy") {
  OwnershipPipelineFixture fixture(R"zom(
import core::marker::{Linear};
struct Cell { value: i32 }
unsafe impl Linear for Cell;
fn sink(item: Cell) -> i32 { return sink(item); }
fn duplicate(input: Cell) -> Cell {
  let twin = input;
  sink(twin);
  return input;
}
)zom"_zc);
  auto oracle = checkResourceGraph(fixture);
  size_t copies = 0;
  for (const auto& graph : oracle) {
    if (graph.linearObligations.size() != 2) continue;
    ZC_EXPECT(graph.linearCarriers.size() == 2);
    for (const auto& obligation : graph.linearObligations) {
      ZC_EXPECT(obligation.transfers.empty());
      ZC_REQUIRE(obligation.consumptions.size() == 1);
      const auto kind = obligation.consumptions[0].kind;
      if (obligation.key.introduction.location.point.kind() == MirPointKind::BeforeStatement) {
        ZC_EXPECT(kind == facts::LinearConsumptionKind::ConsumingCall);
        ++copies;
      } else {
        ZC_EXPECT(kind == facts::LinearConsumptionKind::Return);
      }
    }
  }
  ZC_EXPECT(copies == 1);
}

}  // namespace zomlang::compiler::ownership
