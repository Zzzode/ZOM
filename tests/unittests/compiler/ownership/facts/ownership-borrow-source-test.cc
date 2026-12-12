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
#include "compiler/ownership/diagnostics/ownership-source-failure.h"
#include "compiler/ownership/facts/borrow-source.h"
#include "compiler/ownership/facts/inputs.h"
#include "compiler/ownership/facts/loans.h"
#include "compiler/ownership/facts/paths.h"
#include "compiler/ownership/facts/refs.h"
#include "compiler/ownership/facts/region-membership.h"
#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/source/manager.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/mir/built-mir-test-access.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::ownership {
namespace {

namespace driver = zomlang::compiler::driver;
namespace package = ::zomlang::compiler::package;

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid borrow-source fixture scalar");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid borrow-source fixture feature set");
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
  ZC_FAIL_REQUIRE("invalid borrow-source fixture target projection");
}

target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid borrow-source fixture target profile name");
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
  ZC_FAIL_REQUIRE("invalid borrow-source fixture target registry");
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid borrow-source fixture target selection");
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
  ZC_FAIL_REQUIRE("invalid borrow-source fixture compilation request");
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
class BorrowSourcePipelineFixture final {
public:
  explicit BorrowSourcePipelineFixture(zc::StringPtr sourceText)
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

/// Fixture that runs parse and bind but leaves the ownership check to the test,
/// so a test can observe a `checkSources()` rejection. The accept-only
/// `BorrowSourcePipelineFixture` cannot express this because its constructor
/// requires the check to succeed.
class BorrowSourceCheckFixture final {
public:
  explicit BorrowSourceCheckFixture(zc::StringPtr sourceText)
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
  }

  driver::CompilerSession& compilerSession() noexcept { return session; }

private:
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
};

mir::MirPlace localPlace(const mir::MirLocalDeclaration& local) {
  return mir::MirPlace(local.id, local.type, {}, local.type);
}

mir::MirPlace dereference(const mir::MirPlace& place, identity::SemanticTypeId referent) {
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::dereference(place.resultType(), referent));
  return mir::MirPlace(place.local(), place.rootType(), zc::mv(projections), referent);
}

mir::MirPlace temporary(mir::MirFunction& function, identity::SemanticTypeId type,
                        zc::Vector<mir::MirStatement>& statements) {
  auto id = mir::MirLocalId::fromOrdinal(static_cast<uint32_t>(function.locals.size() + 1));
  const auto scope = function.blocks[0].sourceScope;
  function.locals.add(mir::MirLocalDeclaration{ZC_REQUIRE_NONNULL(id), mir::MirLocalKind::Temporary,
                                               type, scope, function.sourceSpan});
  statements.add(mir::MirStatement::storageLive(ZC_REQUIRE_NONNULL(id), function.sourceSpan));
  return localPlace(function.locals.back());
}

mir::MirBlockId blockId(uint32_t ordinal) {
  auto id = mir::MirBlockId::fromOrdinal(ordinal);
  return ZC_REQUIRE_NONNULL(id);
}

// Keep the checked types, owner, and source tables from a real session.
// Rebuild and verify the MIR and overlay after adding borrow event sequences
// that source lowering cannot emit yet.
class BorrowEventFixture final {
public:
  explicit BorrowEventFixture(const mir::MirPipelineFixture& seed, auto edit) {
    auto handoff = seed.sessionRef().getOwnershipEventOverlayInput(seed.builtMir().module());
    auto& source = ZC_REQUIRE_NONNULL(handoff);
    const mir::BuiltMirInput input{source.hir, source.body, {}};
    auto built = mir::BuiltMirBuilder::build(input);
    ZC_REQUIRE(built.isVerified());
    auto candidate = zc::mv(built).takeVerified();
    auto& functions = mir::BuiltMirTestAccess::functions(candidate);
    ZC_REQUIRE(functions.size() == 2);
    auto& entry = functions[0].locals.size() == 3 ? functions[0] : functions[1];
    const auto& observe = &entry == &functions[0] ? functions[1] : functions[0];
    ZC_REQUIRE(entry.locals.size() == 3 && entry.blocks.size() == 1);
    ZC_REQUIRE(observe.locals.size() == 1);
    owner = entry.owner;
    edit(entry, observe.owner);

    zc::Vector<zc::Array<uint8_t>> records;
    for (const auto& function : functions) {
      auto encoded = seed.builtMir().encodeFunctionRecord(function, source.body.semanticTypes);
      records.add(zc::mv(ZC_REQUIRE_NONNULL(encoded)));
    }
    auto module = source.body.identities.module(source.hir.module());
    auto expanded = ZC_REQUIRE_NONNULL(module).key().encode();
    auto revision = mir::MirRevisionCodec::computeBuilt(
        source.hir.contextFingerprint(), expanded.asPtr(), source.hir.checkedFactsRevision(),
        source.hir.dispatchFactsRevision(), source.hir.borrowEvidenceRevision(), records.asPtr());
    mir::BuiltMirTestAccess::setRevision(candidate, ZC_REQUIRE_NONNULL(revision));
    auto verified = mir::BuiltMirVerifier::verify(zc::mv(candidate), input);
    ZC_REQUIRE(verified.isVerified());
    builtValue.emplace(zc::mv(verified).takeVerified());

    EventOverlayInput overlayInput{source.admitted, source.checked, source.hir, builtMir(),
                                   zc::mv(source.body)};
    auto projected = EventOverlayBuilder::build(overlayInput);
    ZC_REQUIRE(projected.isVerified());
    auto checked = EventOverlayVerifier::verify(zc::mv(projected).takeVerified(), overlayInput);
    ZC_REQUIRE(checked.isVerified());
    overlayValue.emplace(zc::mv(checked).takeVerified());
  }

  const mir::VerifiedBuiltMir& builtMir() const { return ZC_REQUIRE_NONNULL(builtValue); }
  const VerifiedOwnershipEventOverlay& overlay() const { return ZC_REQUIRE_NONNULL(overlayValue); }
  identity::DefId entryOwner() const { return owner; }

private:
  identity::DefId owner;
  zc::Maybe<mir::VerifiedBuiltMir> builtValue;
  zc::Maybe<VerifiedOwnershipEventOverlay> overlayValue;
};

class BorrowEventFacts final {
public:
  explicit BorrowEventFacts(const BorrowEventFixture& fixture)
      : movePaths(facts::MovePathBuilder::build(fixture.builtMir(), fixture.overlay())),
        loans(
            facts::LoanBuilder::build(verified(movePaths), fixture.builtMir(), fixture.overlay())),
        references(facts::ReferenceDefinitionBuilder::build(verified(movePaths), verified(loans),
                                                            fixture.builtMir(), fixture.overlay())),
        flow(facts::FlowBuilder::build(fixture.builtMir(), fixture.overlay())) {}

  facts::BorrowSourceVerificationResult verify(const BorrowEventFixture& fixture) const {
    return facts::BorrowSourceVerifier::verify(fixture.builtMir(), fixture.overlay(),
                                               verified(movePaths), verified(loans),
                                               verified(references), verified(flow));
  }

  const facts::VerifiedLoanFacts& loanFacts() const { return verified(loans); }

private:
  template <typename T>
  static const T& verified(const ir::IrOperationResult<T>& result) {
    ZC_REQUIRE(result.isVerified());
    return result.verifiedValue();
  }

  ir::IrOperationResult<facts::VerifiedMovePaths> movePaths;
  ir::IrOperationResult<facts::VerifiedLoanFacts> loans;
  ir::IrOperationResult<facts::VerifiedReferenceDefinitions> references;
  ir::IrOperationResult<facts::VerifiedFlow> flow;
};

constexpr auto borrowEventSource =
    "fn observe(value: &i64) -> i64 { return 7; }\n"
    "fn entry(value: i64, shared: &i64, exclusive: &mut i64) -> i64 { return 0; }"_zc;

void expectLoanCause(const auto& failure, const MirEventKey& primary, const MirEventKey& issue,
                     mir::MirLocalId local) {
  ZC_EXPECT(failure.primary == primary);
  ZC_EXPECT(failure.owner == primary.location.owner);
  ZC_EXPECT(failure.place.place.local() == local);
  ZC_REQUIRE(failure.causes.size() == 1);
  ZC_EXPECT(failure.causes[0].event == issue);
  ZC_EXPECT(failure.causes[0].loan.issue == issue);
  ZC_EXPECT(failure.causes[0].source.place.local() == local);
}

bool isLive(const facts::VerifiedRegionMemberships& memberships, const facts::RegionKey& region,
            const facts::Point& point) {
  for (const auto& membership : memberships.memberships()) {
    if (membership.region == region && membership.point == point) return true;
  }
  return false;
}

}  // namespace

// The borrow-source verifier accepts a parameter reborrow because the parameter
// outlives the function return.

ZC_TEST("Borrow source verifier accepts a parameter reborrow") {
  BorrowSourcePipelineFixture fixture("fn entry(p: &i32) -> &i32 { return &*p; }"_zc);
  auto result = facts::BorrowSourceVerifier::verify(
      fixture.builtMir(), fixture.overlay(), fixture.inputs().movePaths(), fixture.inputs().loans(),
      fixture.inputs().references(), fixture.inputs().flow());
  ZC_EXPECT(result.isVerified());
}

ZC_TEST("Borrow source verifier accepts a mutable parameter reborrow") {
  BorrowSourcePipelineFixture fixture("fn entry(p: &mut i32) -> &mut i32 { return &mut *p; }"_zc);
  auto result = facts::BorrowSourceVerifier::verify(
      fixture.builtMir(), fixture.overlay(), fixture.inputs().movePaths(), fixture.inputs().loans(),
      fixture.inputs().references(), fixture.inputs().flow());
  ZC_EXPECT(result.isVerified());
}

// A returned reference whose origin is a function-local binding cannot escape:
// the local storage dies before the caller can use it. The borrow-source
// verifier is wired into the check pipeline, so `checkSources()` itself rejects
// the module and records a ZOM4061 borrow-does-not-live-long-enough error.

ZC_TEST("Check pipeline rejects a returned local borrow") {
  BorrowSourceCheckFixture fixture("fn entry() -> &i32 { let value: i32 = 0; return &value; }"_zc);
  ZC_EXPECT(!fixture.compilerSession().checkSources());
  ZC_EXPECT(fixture.compilerSession().hasDiagnosticErrors());
}

ZC_TEST("Check pipeline rejects a returned mutable local borrow") {
  BorrowSourceCheckFixture fixture(
      "fn entry() -> &mut i32 { mut value: i32 = 0; return &mut value; }"_zc);
  ZC_EXPECT(!fixture.compilerSession().checkSources());
  ZC_EXPECT(fixture.compilerSession().hasDiagnosticErrors());
}

ZC_TEST("Check pipeline rejects mutation while a reference loaded through a borrow is live") {
  BorrowSourceCheckFixture fixture(R"zom(
fn read_nested(initial: i32) -> i32 {
  mut value = initial;
  let first = &value;
  let outer = &first;
  let copied = *outer;
  value = 7;
  return *copied;
}
)zom"_zc);
  auto& session = fixture.compilerSession();
  ZC_EXPECT(!session.checkSources());
  ZC_REQUIRE(session.finalizeDiagnostics());
  const auto& emitted = ZC_REQUIRE_NONNULL(session.getDiagnostics()).authoritative();
  size_t conflicts = 0;
  for (const auto& diagnostic : emitted.diagnostics()) {
    if (diagnostic.code() == diagnostics::DiagID::MutableBorrowConflicts) ++conflicts;
  }
  ZC_EXPECT(conflicts == 1);
}

ZC_TEST("Check pipeline accepts mutation after reading a reference loaded through a borrow") {
  BorrowSourcePipelineFixture fixture(R"zom(
fn read_nested(initial: i32) -> i32 {
  mut value = initial;
  let first = &value;
  let outer = &first;
  let copied = *outer;
  let result = *copied;
  value = 7;
  return result;
}
)zom"_zc);
  ZC_EXPECT(fixture.inputs().loans().loans().size() == 2);
}

ZC_TEST("Borrow source distinguishes shared borrows from exclusive conflicts") {
  using enum mir::MirBorrowKind;
  struct Case {
    mir::MirBorrowKind first;
    mir::MirBorrowKind second;
  };
  const Case cases[] = {{Shared, Shared}, {Shared, Mutable}, {Mutable, Shared}, {Mutable, Mutable}};
  mir::MirPipelineFixture seed(borrowEventSource);
  for (const auto& item : cases) {
    const BorrowEventFixture fixture(seed, [&](mir::MirFunction& function, identity::DefId) {
      const auto sharedType = function.locals[1].type;
      const auto exclusive = localPlace(function.locals[2]);
      const auto borrowed = dereference(exclusive, function.resultType);
      const auto span = function.sourceSpan;
      auto& block = function.blocks[0];
      auto first = temporary(function, item.first == Shared ? sharedType : exclusive.rootType(),
                             block.statements);
      auto second = temporary(function, item.second == Shared ? sharedType : exclusive.rootType(),
                              block.statements);
      block.statements.add(
          mir::MirStatement::borrowCreation(first.clone(), item.first, borrowed.clone(), span));
      block.statements.add(
          mir::MirStatement::borrowCreation(zc::mv(second), item.second, borrowed.clone(), span));
      auto read = temporary(function, function.resultType, block.statements);
      block.statements.add(mir::MirStatement::assign(
          read.clone(),
          mir::MirRvalue::use(mir::MirOperand::copy(dereference(first, function.resultType))),
          mir::MirInitializationKind::Initialize, span));
      block.terminator = mir::MirTerminator::returnValue(mir::MirOperand::copy(zc::mv(read)), span);
    });
    const BorrowEventFacts facts(fixture);
    const auto loans = facts.loanFacts().loans();
    ZC_REQUIRE(loans.size() == 2);
    auto result = facts.verify(fixture);
    if (item.first == Shared && item.second == Shared) {
      ZC_EXPECT(result.isVerified());
      auto flow = facts::FlowBuilder::build(fixture.builtMir(), fixture.overlay());
      ZC_REQUIRE(flow.isVerified());
      auto memberships = facts::RegionMembershipBuilder::build(
          flow.verifiedValue(), facts.loanFacts(), fixture.builtMir(), fixture.overlay());
      ZC_REQUIRE(memberships.isVerified());
      const auto exit = facts::Point::cfg(MirPoint::exit(blockId(1), MirExitKind::Return));
      const auto used = facts::RegionKey::loanRegion(LoanKey{loans[0].issue});
      const auto unused = facts::RegionKey::loanRegion(LoanKey{loans[1].issue});
      ZC_EXPECT(!isLive(memberships.verifiedValue(), used, exit));
      ZC_EXPECT(isLive(memberships.verifiedValue(), unused, loans[1].activeFrom));
      for (const auto& membership : memberships.verifiedValue().memberships()) {
        if (membership.region == unused) { ZC_EXPECT(membership.point == loans[1].activeFrom); }
      }
      continue;
    }
    ZC_REQUIRE(result.isSourceRejected());
    auto failures = zc::mv(result).takeSourceFailures();
    ZC_REQUIRE(failures.facts().size() == 1);
    const auto& failure = failures.facts()[0];
    const auto local = loans[0].source.place.local();
    if (item.second == Mutable) {
      ZC_REQUIRE(failure.is<MutableBorrowConflictFailure>());
      expectLoanCause(failure.get<MutableBorrowConflictFailure>(), loans[1].issue, loans[0].issue,
                      local);
    } else {
      ZC_REQUIRE(failure.is<SharedBorrowConflictFailure>());
      expectLoanCause(failure.get<SharedBorrowConflictFailure>(), loans[1].issue, loans[0].issue,
                      local);
    }
  }
}

ZC_TEST("Borrow source rejects moving a value while a later call reads its loan") {
  enum class MoveSite { Assignment, Switch, TaskJoin };
  constexpr MoveSite sites[] = {MoveSite::Assignment, MoveSite::Switch, MoveSite::TaskJoin};
  mir::MirPipelineFixture seed(borrowEventSource);
  for (const auto site : sites) {
    MirPoint primaryPoint = MirPoint::entry();
    auto callBlock = blockId(2);
    mir::MirLocalId borrowedLocal;
    const BorrowEventFixture fixture(seed, [&](mir::MirFunction& function, identity::DefId callee) {
      const auto span = function.sourceSpan;
      const auto scalar = function.resultType;
      const auto borrowed = localPlace(function.locals[0]);
      borrowedLocal = borrowed.local();
      const auto shared = function.locals[1].type;
      auto& entry = function.blocks[0];
      const auto scope = entry.sourceScope;
      auto reference = temporary(function, shared, entry.statements);
      auto output = temporary(function, scalar, entry.statements);
      entry.statements.add(mir::MirStatement::borrowCreation(
          reference.clone(), mir::MirBorrowKind::Shared, borrowed.clone(), span));
      primaryPoint = MirPoint::beforeTerminator(entry.id);
      auto operand = mir::MirOperand::move(borrowed.clone());
      switch (site) {
        case MoveSite::Assignment:
          primaryPoint =
              MirPoint::beforeStatement(entry.id, static_cast<uint32_t>(entry.statements.size()));
          entry.statements.add(
              mir::MirStatement::assign(output.clone(), mir::MirRvalue::use(zc::mv(operand)),
                                        mir::MirInitializationKind::Initialize, span));
          entry.terminator = mir::MirTerminator::gotoTarget(callBlock, span);
          break;
        case MoveSite::Switch: {
          callBlock = blockId(3);
          zc::Vector<mir::MirSwitchIntArm> arms;
          auto zero =
              checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                  checker::signature::IntegerSign::NonNegative, zc::Array<uint8_t>{}});
          arms.add(mir::MirSwitchIntArm{zc::mv(zero), blockId(2)});
          entry.terminator =
              mir::MirTerminator::switchInt(zc::mv(operand), zc::mv(arms), callBlock, span);
          function.blocks.add(mir::MirBasicBlock{
              blockId(2), scope, {}, mir::MirTerminator::gotoTarget(callBlock, span)});
          break;
        }
        case MoveSite::TaskJoin:
          entry.terminator =
              mir::MirTerminator::taskJoin(zc::mv(operand), output.clone(), callBlock, span);
          break;
      }

      zc::Vector<mir::MirOperand> arguments;
      arguments.add(mir::MirOperand::copy(zc::mv(reference)));
      const auto exit = blockId(callBlock.ordinal() + 1);
      function.blocks.add(mir::MirBasicBlock{
          callBlock,
          scope,
          {},
          mir::MirTerminator::call(mir::MirCallableIdentity::source(callee), zc::mv(arguments),
                                   mir::MirCallEffect::noActivation(), output.clone(), exit,
                                   zc::none, span)});
      function.blocks.add(mir::MirBasicBlock{
          exit,
          scope,
          {},
          mir::MirTerminator::returnValue(mir::MirOperand::move(zc::mv(output)), span)});
    });
    const BorrowEventFacts facts(fixture);
    const auto loans = facts.loanFacts().loans();
    ZC_REQUIRE(loans.size() == 1);
    auto result = facts.verify(fixture);
    ZC_REQUIRE(result.isSourceRejected());
    auto failures = zc::mv(result).takeSourceFailures();
    ZC_REQUIRE(failures.facts().size() == 1);
    const auto primary = MirEventKey{MirLocation{fixture.entryOwner(), primaryPoint}, 0};
    const auto& failure = failures.facts()[0];
    ZC_REQUIRE(failure.is<MoveOutOfBorrowFailure>());
    expectLoanCause(failure.get<MoveOutOfBorrowFailure>(), primary, loans[0].issue, borrowedLocal);

    auto flow = facts::FlowBuilder::build(fixture.builtMir(), fixture.overlay());
    ZC_REQUIRE(flow.isVerified());
    auto memberships = facts::RegionMembershipBuilder::build(
        flow.verifiedValue(), facts.loanFacts(), fixture.builtMir(), fixture.overlay());
    ZC_REQUIRE(memberships.isVerified());
    const auto lastUse =
        MirEventKey{MirLocation{fixture.entryOwner(), MirPoint::beforeTerminator(callBlock)}, 0};
    const auto region = facts::RegionKey::loanRegion(LoanKey{loans[0].issue});
    ZC_EXPECT(isLive(memberships.verifiedValue(), region, facts::Point::beforeEvent(lastUse)));
    ZC_EXPECT(!isLive(memberships.verifiedValue(), region, facts::Point::afterEvent(lastUse)));
  }
}

ZC_TEST("Region membership keeps a parent loan live through the last reborrow") {
  mir::MirPipelineFixture seed(borrowEventSource);
  uint32_t firstRead = 0;
  const BorrowEventFixture fixture(seed, [&](mir::MirFunction& function, identity::DefId) {
    const auto span = function.sourceSpan;
    const auto borrowed = localPlace(function.locals[0]);
    const auto shared = function.locals[1].type;
    auto& block = function.blocks[0];
    auto first = temporary(function, shared, block.statements);
    auto second = temporary(function, shared, block.statements);
    auto read = temporary(function, function.resultType, block.statements);
    block.statements.add(mir::MirStatement::borrowCreation(
        first.clone(), mir::MirBorrowKind::Shared, borrowed.clone(), span));
    firstRead = static_cast<uint32_t>(block.statements.size());
    block.statements.add(mir::MirStatement::assign(
        read.clone(),
        mir::MirRvalue::use(mir::MirOperand::copy(dereference(first, function.resultType))),
        mir::MirInitializationKind::Initialize, span));
    block.statements.add(mir::MirStatement::borrowCreation(
        zc::mv(second), mir::MirBorrowKind::Shared, dereference(first, function.resultType), span));
    block.terminator = mir::MirTerminator::returnValue(mir::MirOperand::copy(zc::mv(read)), span);
  });
  const BorrowEventFacts facts(fixture);
  const auto loans = facts.loanFacts().loans();
  ZC_REQUIRE(loans.size() == 2);
  ZC_EXPECT(facts.verify(fixture).isVerified());
  auto flow = facts::FlowBuilder::build(fixture.builtMir(), fixture.overlay());
  ZC_REQUIRE(flow.isVerified());
  auto memberships = facts::RegionMembershipBuilder::build(flow.verifiedValue(), facts.loanFacts(),
                                                           fixture.builtMir(), fixture.overlay());
  ZC_REQUIRE(memberships.isVerified());
  const auto parent = facts::RegionKey::loanRegion(LoanKey{loans[0].issue});
  const auto child = facts::RegionKey::loanRegion(LoanKey{loans[1].issue});
  const auto read = MirEventKey{
      MirLocation{fixture.entryOwner(), MirPoint::beforeStatement(blockId(1), firstRead)}, 0};
  const auto exit = facts::Point::cfg(MirPoint::exit(blockId(1), MirExitKind::Return));
  ZC_EXPECT(isLive(memberships.verifiedValue(), parent, facts::Point::afterEvent(read)));
  ZC_EXPECT(isLive(memberships.verifiedValue(), parent, facts::Point::beforeEvent(loans[1].issue)));
  ZC_EXPECT(isLive(memberships.verifiedValue(), parent, loans[1].activeFrom));
  ZC_EXPECT(isLive(memberships.verifiedValue(), child, loans[1].activeFrom));
  ZC_EXPECT(!isLive(memberships.verifiedValue(), parent, exit));
  ZC_EXPECT(!isLive(memberships.verifiedValue(), child, exit));
}

}  // namespace zomlang::compiler::ownership
