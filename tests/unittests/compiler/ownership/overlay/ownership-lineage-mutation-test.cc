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
#include "compiler/interface/borrow-evidence.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/built-mir.h"
#include "compiler/ownership/facts/borrow-source.h"
#include "compiler/ownership/facts/escape.h"
#include "compiler/ownership/facts/flow.h"
#include "compiler/ownership/facts/init.h"
#include "compiler/ownership/facts/inputs.h"
#include "compiler/ownership/facts/loans.h"
#include "compiler/ownership/facts/paths.h"
#include "compiler/ownership/facts/refs.h"
#include "compiler/ownership/facts/region-membership.h"
#include "compiler/ownership/facts/region-outlives.h"
#include "compiler/ownership/facts/regions.h"
#include "compiler/ownership/facts/resources.h"
#include "compiler/ownership/facts/states.h"
#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/source/manager.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/ownership/local-borrow-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::ownership {
namespace {

namespace driver = zomlang::compiler::driver;
namespace package = ::zomlang::compiler::package;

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

  EventOverlayInput overlayInput() const {
    auto input = session.getOwnershipEventOverlayInput(builtMir().module());
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { return zc::mv(value); }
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

ir::IrOperationResult<EventOverlayCandidate> buildOverlay(const OwnershipPipelineFixture& fixture) {
  return EventOverlayBuilder::build(fixture.overlayInput());
}

ir::IrOperationResult<VerifiedOwnershipEventOverlay> verifyOverlay(
    EventOverlayCandidate&& candidate, const OwnershipPipelineFixture& fixture) {
  return EventOverlayVerifier::verify(zc::mv(candidate), fixture.overlayInput());
}

const facts::VerifiedOwnershipInputs& ownershipInputs(const driver::CompilerSession& session) {
  const auto checkedMir = session.getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  return checkedMir[0].facts();
}

/// Asserts that a rejected ownership operation published exactly one invariant
/// failure of the expected kind and produced no verified ownership output.
template <typename Result>
void expectPublishedRejection(const Result& result, ir::IrFailureKind expected) {
  ZC_EXPECT(!result.isVerified());
  ZC_REQUIRE(result.isIrInvariantRejected());
  ZC_REQUIRE(result.invariantFailures().facts().size() == 1);
  ZC_EXPECT(result.invariantFailures().facts()[0].kind() == expected);
}

void expectMissingDefinition(const auto& result) {
  ZC_REQUIRE(result.isIdentityInvariantRejected());
  const auto failures = result.identityFailures().facts();
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].kind() == identity::IdentityInvariantKind::InvalidHandle);
  ZC_EXPECT(failures[0].phase() == identity::IdentityAllocationPhase::Definition);
  ZC_EXPECT(failures[0].apiSite() == identity::IdentityApiSite::HandleLookup);
}

}  // namespace

ZC_TEST("Ownership lineage mutation rejects a tampered presentation source span") {
  OwnershipPipelineFixture fixture(
      "fn helper() -> i32 { return 0; }\n"
      "fn entry() -> i32 { return helper(); }"_zc);
  const auto& builtMir = fixture.builtMir();

  auto candidateResult = buildOverlay(fixture);
  ZC_REQUIRE(candidateResult.isVerified());
  auto candidate = zc::mv(candidateResult).takeVerified();
  ZC_REQUIRE(candidate.functions.size() == 2);
  // The two functions cover disjoint source ranges, so the callee's first
  // presentation span is a genuine foreign span for the caller.
  zc::Maybe<identity::DefId> callerOwner;
  for (const auto& function : builtMir.functions()) {
    if (function.blocks.size() == 2) callerOwner = function.owner;
  }
  ZC_REQUIRE(callerOwner != zc::none);
  zc::Maybe<ir::CompactSpan> donor;
  ZC_IF_SOME(owner, callerOwner) {
    for (const auto& function : candidate.functions) {
      if (function.owner == owner) continue;
      ZC_REQUIRE(function.sourceMap.size() != 0);
      donor = function.sourceMap[0].span;
    }
    ZC_REQUIRE(donor != zc::none);
    for (auto& function : candidate.functions) {
      if (function.owner != owner) continue;
      ZC_REQUIRE(function.sourceMap.size() != 0);
      ZC_IF_SOME(span, donor) {
        ZC_REQUIRE(function.sourceMap[0].span != span);
        function.sourceMap[0].span = span;
      }
    }
  }

  auto verifiedResult = verifyOverlay(zc::mv(candidate), fixture);
  expectPublishedRejection(verifiedResult, ir::IrFailureKind::InvalidFact);
}

ZC_TEST("Ownership fact builders reject foreign lineage before publishing facts") {
  constexpr auto source = "fn entry(value: &i32) -> &i32 { return &*value; }"_zc;
  OwnershipPipelineFixture local(source);
  OwnershipPipelineFixture foreign(source);
  const auto& built = local.builtMir();
  const auto& inputs = ownershipInputs(local.compilerSession());
  const auto& foreignInputs = ownershipInputs(foreign.compilerSession());
  const auto& overlay = local.compilerSession().getOwnershipCheckedMirModules()[0].eventOverlay();
  const auto& foreignOverlay =
      foreign.compilerSession().getOwnershipCheckedMirModules()[0].eventOverlay();
  ZC_REQUIRE(built.semanticContext() != foreign.builtMir().semanticContext());
  auto memberships =
      facts::RegionMembershipBuilder::build(inputs.flow(), inputs.loans(), built, overlay);
  ZC_REQUIRE(memberships.isVerified());

  constexpr auto mismatch = ir::IrFailureKind::InputRevisionMismatch;
  expectPublishedRejection(facts::CaptureBuilder::build(foreignInputs.movePaths(), built, overlay),
                           mismatch);
  expectPublishedRejection(facts::FlowBuilder::build(built, foreignOverlay), mismatch);
  expectPublishedRejection(facts::ReferenceDefinitionBuilder::build(
                               inputs.movePaths(), foreignInputs.loans(), built, overlay),
                           mismatch);
  expectPublishedRejection(
      facts::RegionMembershipBuilder::build(foreignInputs.flow(), inputs.loans(), built, overlay),
      mismatch);
  expectPublishedRejection(facts::RegionOutlivesBuilder::build(memberships.verifiedValue(),
                                                               foreign.builtMir(), foreignOverlay),
                           mismatch);
  expectPublishedRejection(
      facts::ReborrowRegionBuilder::build(inputs.flow(), inputs.loans(), foreignInputs.references(),
                                          built, overlay),
      mismatch);
  expectPublishedRejection(facts::ReborrowStateBuilder::build(
                               inputs.references(), foreignInputs.regions(), built, overlay),
                           mismatch);
  expectPublishedRejection(
      facts::EscapeBuilder::build(inputs.flow(), inputs.loans(), inputs.references(),
                                  inputs.resources(), foreignInputs.captures(),
                                  memberships.verifiedValue(), built, overlay),
      mismatch);

  auto borrow = facts::BorrowSourceVerifier::verify(
      built, overlay, inputs.movePaths(), inputs.loans(), foreignInputs.references(), inputs.flow(),
      ZC_REQUIRE_NONNULL(local.compilerSession().getSemanticTypeStore()));
  ZC_REQUIRE(borrow.isIrInvariantRejected());
  auto failures = zc::mv(borrow).takeInvariantFailures();
  ZC_REQUIRE(failures.facts().size() == 1);
  const auto& failure = failures.facts()[0];
  ZC_EXPECT(failure.kind() == mismatch);
  ZC_EXPECT(failure.phase() == ir::IrFailurePhase::ProofValidation);
  auto owner = failure.owner().definitionId();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(owner) == built.functions()[0].owner);
}

ZC_TEST("Empty MIR fact builders report an invalid definition handle for foreign facts") {
  OwnershipPipelineFixture empty("struct Cell { value: i32, }"_zc);
  OwnershipPipelineFixture foreign("fn entry() -> i32 { return 0; }"_zc);
  const auto& checked = empty.compilerSession().getOwnershipCheckedMirModules()[0];
  ZC_REQUIRE(checked.builtMir().functions().size() == 0);
  const auto& inputs = checked.facts();
  const auto& foreignInputs = ownershipInputs(foreign.compilerSession());
  const auto& built = checked.builtMir();
  const auto& overlay = checked.eventOverlay();
  const auto& captures = inputs.captures();
  ZC_EXPECT(captures.captures().size() == 0);
  ZC_EXPECT(captures.semanticContext() == checked.semanticContext());
  ZC_EXPECT(captures.contextFingerprint().digest() == checked.contextFingerprint().digest());
  ZC_EXPECT(captures.module() == checked.module());
  ZC_EXPECT(captures.builtRevision().digest() == checked.builtRevision().digest());
  ZC_EXPECT(captures.overlayRevision() == checked.eventOverlay().revision());
  ZC_EXPECT(captures.borrowEvidenceRevision().digest() ==
            checked.borrowEvidenceRevision().digest());

  auto memberships =
      facts::RegionMembershipBuilder::build(inputs.flow(), inputs.loans(), built, overlay);
  ZC_REQUIRE(memberships.isVerified());
  ZC_EXPECT(memberships.verifiedValue().memberships().size() == 0);
  expectMissingDefinition(facts::CaptureBuilder::build(foreignInputs.movePaths(), built, overlay));
  expectMissingDefinition(
      facts::RegionMembershipBuilder::build(foreignInputs.flow(), inputs.loans(), built, overlay));
  expectMissingDefinition(facts::ReborrowStateBuilder::build(
      inputs.references(), foreignInputs.regions(), built, overlay));
  expectMissingDefinition(facts::EscapeBuilder::build(
      inputs.flow(), inputs.loans(), inputs.references(), inputs.resources(),
      foreignInputs.captures(), memberships.verifiedValue(), built, overlay));
}

ZC_TEST("Ownership escape derivation produces one return escape for a parameter reborrow") {
  OwnershipPipelineFixture fixture("fn reborrow(value: &i32) -> &i32 { return &*value; }"_zc);
  const auto& session = fixture.compilerSession();
  const auto& inputs = ownershipInputs(session);

  const auto escapes = inputs.escapes().escapes();
  ZC_REQUIRE(escapes.size() == 1);
  const auto& fact = escapes[0];
  ZC_EXPECT(fact.kind.isReturn());
  ZC_EXPECT(fact.rawCarriers.size() == 0);
  ZC_REQUIRE(fact.proof.isDirectInput());
  ZC_EXPECT(fact.proof.directInputValue().input.isParameter());
  ZC_EXPECT(fact.proof.directInputValue().input.parameterValue().index == 0);
  ZC_REQUIRE(fact.origins.size() == 1);
  ZC_EXPECT(fact.origins[0].route.isDirect());
  ZC_EXPECT(fact.origins[0].origin.root.region.isInput());
  ZC_EXPECT(fact.origins[0].origin.root.region.inputValue().input.isParameter());
  ZC_EXPECT(fact.origins[0].origin.root.region.inputValue().input.parameterValue().index == 0);
  ZC_EXPECT(fact.origins[0].origin.active.isInput());
}

ZC_TEST("Ownership escape derivation produces no escapes for a scalar function") {
  OwnershipPipelineFixture fixture("fn entry() -> i32 { return 0; }"_zc);
  const auto& session = fixture.compilerSession();
  const auto& inputs = ownershipInputs(session);

  ZC_EXPECT(inputs.escapes().escapes().size() == 0);
}

// A returned local borrow roots at the loan region, not at an input region. The
// escape proof names the reference's complete live point set so the loan region
// can be checked for containment at every required point. The borrow-source
// check itself is covered by the source pipeline tests. This fixture exercises
// fact derivation for the verified MIR body before source admission.

ZC_TEST("Ownership escape derivation produces a contained return escape for a local borrow") {
  test::LocalBorrowFixture fixture;
  const auto& builtMir = fixture.builtMir();
  const auto& overlay = fixture.overlay();

  auto movePaths = facts::MovePathBuilder::build(builtMir, overlay);
  ZC_REQUIRE(movePaths.isVerified());

  auto flow = facts::FlowBuilder::build(builtMir, overlay);
  ZC_REQUIRE(flow.isVerified());

  auto loans = facts::LoanBuilder::build(movePaths.verifiedValue(), builtMir, overlay);
  ZC_REQUIRE(loans.isVerified());

  auto references = facts::ReferenceDefinitionBuilder::build(
      movePaths.verifiedValue(), loans.verifiedValue(), builtMir, overlay);
  ZC_REQUIRE(references.isVerified());

  auto resources = facts::ResourceBuilder::build(movePaths.verifiedValue(), builtMir, overlay);
  ZC_REQUIRE(resources.isVerified());

  auto captures = facts::CaptureBuilder::build(movePaths.verifiedValue(), builtMir, overlay);
  ZC_REQUIRE(captures.isVerified());

  auto memberships = facts::RegionMembershipBuilder::build(
      flow.verifiedValue(), loans.verifiedValue(), builtMir, overlay);
  ZC_REQUIRE(memberships.isVerified());

  auto escapesResult = facts::EscapeBuilder::build(
      flow.verifiedValue(), loans.verifiedValue(), references.verifiedValue(),
      resources.verifiedValue(), captures.verifiedValue(), memberships.verifiedValue(), builtMir,
      overlay);
  ZC_REQUIRE(escapesResult.isVerified());

  const auto escapes = escapesResult.verifiedValue().escapes();
  ZC_REQUIRE(escapes.size() == 1);
  const auto& fact = escapes[0];
  ZC_EXPECT(fact.kind.isReturn());
  ZC_EXPECT(fact.rawCarriers.size() == 0);
  ZC_REQUIRE(fact.proof.isContained());
  ZC_EXPECT(fact.proof.containedValue().requiredPoints.size() == 5);
  ZC_REQUIRE(fact.origins.size() == 1);
  ZC_EXPECT(fact.origins[0].route.isDirect());
  ZC_EXPECT(fact.origins[0].origin.root.region.isLoan());
  ZC_EXPECT(fact.origins[0].origin.active.isLoan());

  auto rejected = facts::BorrowSourceVerifier::verify(
      builtMir, overlay, movePaths.verifiedValue(), loans.verifiedValue(),
      references.verifiedValue(), flow.verifiedValue(), fixture.types());
  ZC_REQUIRE(rejected.isSourceRejected());
  auto failures = zc::mv(rejected).takeSourceFailures();
  ZC_REQUIRE(failures.facts().size() == 1);
  ZC_REQUIRE(failures.facts()[0].is<BorrowDoesNotLiveLongEnoughFailure>());
  const auto& failure = failures.facts()[0].get<BorrowDoesNotLiveLongEnoughFailure>();
  ZC_EXPECT(failure.owner == builtMir.functions()[0].owner);
  ZC_REQUIRE(failure.causes.size() == 1);
  const auto issuedLoans = loans.verifiedValue().loans();
  ZC_REQUIRE(issuedLoans.size() == 1);
  ZC_EXPECT(failure.causes[0].event == issuedLoans[0].issue);
}

// The admitted subset produces only Return escapes: the capture inventory is
// empty (closures are not admitted) and the overlay carries no Escape-role
// slot off the return path (reference stores are not admitted), so the
// extended Store and ClosureCapture derivations emit no rows.

ZC_TEST("Ownership escape derivation emits only return escapes for the admitted subset") {
  OwnershipPipelineFixture fixture("fn reborrow(value: &i32) -> &i32 { return &*value; }"_zc);
  const auto& session = fixture.compilerSession();
  const auto& inputs = ownershipInputs(session);

  ZC_REQUIRE(inputs.captures().captures().size() == 0);
  const auto escapes = inputs.escapes().escapes();
  ZC_REQUIRE(escapes.size() == 1);
  ZC_EXPECT(escapes[0].kind.isReturn());
  ZC_EXPECT(!escapes[0].kind.isStore());
  ZC_EXPECT(!escapes[0].kind.isClosureCapture());
}

}  // namespace zomlang::compiler::ownership
