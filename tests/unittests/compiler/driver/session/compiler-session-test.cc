// Copyright (c) 2025 Zode.Z. All rights reserved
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

#include "compiler/basic/compiler-opts.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/binder/diagnostics/module-graph-diagnostic-projector.h"
#include "compiler/diagnostics/incident/diagnostic-incident-projector.h"
#include "compiler/identity/encode-statistics.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/source/manager.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/driver/session/compiler-session-fixture.h"
#include "zc/core/common.h"
#include "zc/core/string.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::driver::session_test {

namespace {

class UnexpectedBuildScriptPlanExecutor final : public package::BuildScriptPlanExecutor {
public:
  package::BuildScriptExecutionResult execute(
      const package::BuildScriptPlanNode&, const package::VerifiedPreparatoryCrateGraph&,
      zc::ArrayPtr<const package::VerifiedBuildScriptResult>) override {
    return package::BuildScriptIssue::ExecutionFailed;
  }
};

zc::Own<CompilerSession> makeSession(const basic::LangOptions& langOpts,
                                     const basic::CompilerOptions& compilerOpts) {
  identity::SemanticContextFactory contextFactory;
  return zc::heap<CompilerSession>(contextFactory, langOpts, compilerOpts);
}

template <typename Scalar>
Scalar sessionScalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::SortedFeatureSet sessionFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::CanonicalPackageSource sessionPackageSource() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  return identity::CanonicalPackageSource::localPath(
      identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(segments)));
}

identity::PackageBaseKey sessionPackageBase() {
  return identity::PackageBaseKey::from(sessionPackageSource(),
                                        sessionScalar<identity::PackageName>("app"_zc),
                                        sessionScalar<identity::ResolvedVersion>("1.0.0"_zc));
}

identity::PackageKey sessionPackageKey() {
  return identity::PackageKey::from(
      sessionPackageSource(), sessionScalar<identity::PackageName>("app"_zc),
      sessionScalar<identity::ResolvedVersion>("1.0.0"_zc), sessionFeatures());
}

identity::CanonicalTargetSpecificationKey sessionTargetProjection() {
  zc::Vector<identity::TargetFeatureName> features;
  auto sorted = identity::SortedTargetFeatureSet::from(zc::mv(features));
  ZC_REQUIRE(sorted != zc::none);
  auto result = identity::CanonicalTargetSpecificationKey::from(
      sessionScalar<identity::TargetComponentName>("x86_64"_zc),
      sessionScalar<identity::TargetComponentName>("zom"_zc),
      sessionScalar<identity::TargetComponentName>("none"_zc),
      sessionScalar<identity::TargetComponentName>("unknown"_zc),
      sessionScalar<identity::TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
      zc::mv(ZC_REQUIRE_NONNULL(sorted)));
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

target::RegisteredTargetProfileName sessionProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

target::TargetRegistrySnapshot sessionTargetRegistry() {
  zc::Vector<target::CanonicalTargetFeature> targetFeatures;
  auto specification = target::CanonicalTargetSpec::from(
      "x86_64-zom-none"_zc, "e-p:64:64"_zc, "generic"_zc, zc::mv(targetFeatures), "zom"_zc,
      target::BackendPanicStrategy::Unwind, target::ObjectFormat::Elf);
  ZC_REQUIRE(specification != zc::none);
  zc::Vector<identity::TargetFeatureName> semanticFeatures;
  zc::Vector<target::CanonicalTargetSpec> specifications;
  specifications.add(zc::mv(ZC_REQUIRE_NONNULL(specification)));
  auto profile =
      target::RegisteredTargetProfileRecord::from(sessionProfileName(), sessionTargetProjection(),
                                                  zc::mv(semanticFeatures), zc::mv(specifications));
  ZC_REQUIRE(profile != zc::none);
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  profiles.add(zc::mv(ZC_REQUIRE_NONNULL(profile)));
  auto registry = target::TargetRegistrySnapshot::from(sessionProfileName(), zc::mv(profiles));
  return zc::mv(ZC_REQUIRE_NONNULL(registry));
}

target::RegisteredTargetSelection sessionSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  auto selected =
      ZC_REQUIRE_NONNULL(service).select(zc::none, target::PackagePanicStrategy::Unwind);
  return zc::mv(ZC_REQUIRE_NONNULL(selected));
}

target::VerifiedTargetSelection sessionVerifiedSelection(
    const target::TargetRegistrySnapshot& registry) {
  auto verified = registry.verify(sessionSelection(registry));
  ZC_REQUIRE(verified.is<target::VerifiedTargetSelection>());
  return zc::mv(verified.get<target::VerifiedTargetSelection>());
}

identity::CanonicalRelativePath sessionRootPath() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(sessionScalar<identity::CanonicalPathSegment>("src"_zc));
  segments.add(sessionScalar<identity::CanonicalPathSegment>("main.zom"_zc));
  return identity::CanonicalRelativePath::from(zc::mv(segments));
}

package::VerifiedPackageCompilationRequest sessionRequest(
    const target::TargetRegistrySnapshot& registry) {
  zc::Vector<package::VerifiedCompilationRoot> roots;
  roots.add(package::VerifiedCompilationRoot::from(
      sessionPackageKey(), identity::CrateTargetKind::Binary,
      sessionScalar<identity::TargetName>("app"_zc), 2026, false, sessionRootPath()));
  auto request = package::VerifiedPackageCompilationRequest::from(
      zc::mv(roots), sessionSelection(registry), sessionSelection(registry),
      package::SelectedLanguageOptions{}, package::PackageLockMode::PreferLocked);
  return zc::mv(ZC_REQUIRE_NONNULL(request));
}

class SessionFreshDirectory final : public package::FreshSourceDirectory {
public:
  SessionFreshDirectory() : rootValue(zc::newInMemoryDirectory(zc::nullClock())) {}
  ~SessionFreshDirectory() noexcept override = default;
  const zc::Directory& root() const override { return *rootValue; }
  zc::Maybe<package::MaterializationIssue> finish() override { return zc::none; }

private:
  zc::Own<zc::Directory> rootValue;
};

class SessionFreshDirectoryFactory final : public package::FreshSourceDirectoryFactory {
public:
  package::FreshSourceDirectoryResult create() override {
    zc::Own<package::FreshSourceDirectory> result = zc::heap<SessionFreshDirectory>();
    return zc::mv(result);
  }
};

package::DigestVerifiedSourceSnapshot sessionSnapshot(zc::StringPtr mainSource,
                                                      zc::StringPtr childSource = {}) {
  auto directory = zc::newInMemoryDirectory(zc::nullClock());
  directory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(mainSource);
  if (childSource.size() != 0) {
    directory->openFile(zc::Path({"src"_zc, "child.zom"_zc}), zc::WriteMode::CREATE)
        ->writeAll(childSource);
  }
  SessionFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*directory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::ResolutionOutput sessionResolution(zc::MemoryResource& resource) {
  auto verifiedSource = sessionSnapshot("let main = 0;"_zc);
  package::ManifestParser parser;
  zc::Vector<identity::CanonicalRelativePath> files;
  auto inventory = package::PackageSourceInventory::from(zc::mv(files));
  ZC_REQUIRE(inventory != zc::none);
  zc::Vector<identity::CanonicalPathSegment> manifestSegments;
  manifestSegments.add(sessionScalar<identity::CanonicalPathSegment>("Zom.toml"_zc));
  auto manifest = parser.parseWorkspaceManifest(
      identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(manifestSegments)),
      "[package]\nname = \"app\"\nversion = \"1.0.0\"\nedition = \"2026\"\n"_zc,
      ZC_REQUIRE_NONNULL(inventory));
  ZC_REQUIRE(manifest.is<package::NormalizedManifest>());
  auto record = package::LocalPackageRecord::from(
      sessionPackageBase(), zc::mv(manifest.get<package::NormalizedManifest>()), verifiedSource);
  ZC_REQUIRE(record != zc::none);
  zc::Vector<package::ResolverRelease> releases;
  releases.add(package::ResolverRelease::fromLocal(ZC_REQUIRE_NONNULL(record)));
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(sessionPackageBase(), sessionFeatures(), false, false));
  auto resolution = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(resolution.is<package::ResolutionOutput>());
  return zc::mv(resolution.get<package::ResolutionOutput>());
}

}  // namespace

RetainedPackageSession packageSession(zc::StringPtr mainSource, zc::StringPtr childSource,
                                      bool installCore) {
  RetainedPackageSession session;
  auto registry = sessionTargetRegistry();
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(package::ResolvedPackageSourceSnapshot::from(
      sessionPackageBase(), sessionSnapshot(mainSource, childSource)));
  auto input = VerifiedPackageSessionInput::from(
      sessionRequest(registry), sessionVerifiedSelection(registry),
      sessionVerifiedSelection(registry),
      sessionResolution(session->getPackageResolutionMemoryResource()), zc::mv(snapshots));
  ZC_REQUIRE(input != zc::none);
  ZC_REQUIRE(session->installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
  if (installCore) { core_library_test::installCoreSources(*session); }
  const auto roots = session->getFinalizedCompilationRoots();
  ZC_REQUIRE(roots.size() == 1);
  ZC_REQUIRE(session->addVerifiedPackageRoot(roots[0]) != zc::none);
  return session;
}

const diagnostics::DiagnosticPolicyResult& finalizedDiagnostics(CompilerSession& session) {
  ZC_REQUIRE(session.finalizeDiagnostics());
  return ZC_REQUIRE_NONNULL(session.getDiagnostics());
}

size_t diagnosticCount(CompilerSession& session, diagnostics::DiagID id) {
  size_t count = 0;
  for (const auto& candidate : finalizedDiagnostics(session).authoritative().diagnostics()) {
    if (candidate.code() == id) { ++count; }
  }
  return count;
}

size_t diagnosticSize(CompilerSession& session) {
  return finalizedDiagnostics(session).authoritative().size();
}

namespace {

using diagnostics::DiagnosticIncidentKind;
using diagnostics::DiagnosticIncidentPhase;
using diagnostics::DiagnosticIncidentProducer;

void expectDiagnosticIncident(const CompilerSession& session, DiagnosticIncidentPhase phase,
                              DiagnosticIncidentKind kind, DiagnosticIncidentProducer producer,
                              uint64_t count = 1) {
  const auto expected = diagnostics::DiagnosticIncidentProjector::project(phase, kind, producer);
  for (const auto& incident : session.getIncidents().descriptors()) {
    if (incident == expected.repeated(count)) return;
  }
  ZC_FAIL_EXPECT("expected diagnostic incident");
}

package::PackageDiagnosticDocument retainedManifest() {
  const auto source = "a\xFFz"_zc.asBytes();
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(sessionScalar<identity::CanonicalPathSegment>("Zom.toml"_zc));
  auto key = package::InputDocumentKey::from(
      package::InputDocumentKind::Manifest,
      package::DiagnosticDocumentPath::workspace(
          identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(segments))),
      ZC_REQUIRE_NONNULL(identity::sha256(source)));
  return ZC_REQUIRE_NONNULL(
      package::PackageDiagnosticDocument::from(zc::mv(ZC_REQUIRE_NONNULL(key)), source));
}

package::PackageDiagnosticProjectionResult manifestProjection(
    const package::PackageDiagnosticDocument& document, package::ManifestIssue issue,
    uint64_t start = 1, uint64_t end = 2) {
  auto span = package::ManifestSpan::from(document.key().clone(),
                                          document.sourceView().originalSize(), start, end);
  auto provenance = package::DiagnosticProvenance::from(
      package::DiagnosticAnchor::manifest(zc::mv(ZC_REQUIRE_NONNULL(span))), {});
  auto failure = package::ManifestFailure::invalid(zc::mv(ZC_REQUIRE_NONNULL(provenance)), issue);
  return package::projectManifestFailure(zc::arrayPtr(&document, 1), failure);
}

ZC_TEST("CompilerSessionTest.RetainsPackageAuthorityAndRemapsEscapedPresentation") {
  auto session = RetainedPackageSession();
  const auto document = retainedManifest();
  const auto documents = zc::arrayPtr(&document, 1);
  ZC_REQUIRE(session->addPackageDiagnostics(
      manifestProjection(document, package::ManifestIssue::InvalidUtf8), documents));
  ZC_REQUIRE(session->addPackageDiagnostics(
      manifestProjection(document, package::ManifestIssue::InvalidPath, 2, 3), documents));
  ZC_EXPECT(session->hasDiagnosticErrors());
  const auto& published = finalizedDiagnostics(*session);
  ZC_EXPECT(session->hasDiagnosticErrors());
  const auto facts = published.authoritative().diagnostics();
  ZC_REQUIRE(facts.size() == 2);
  auto otherSession = RetainedPackageSession();
  for (const auto& fact : facts) {
    ZC_EXPECT(fact.code() == diagnostics::DiagID::PackageManifestInvalid);
    ZC_REQUIRE(fact.arguments().size() == 1);
    const auto argument = fact.arguments()[0].asPtr();
    const auto expected = argument == "invalid-utf8"
                              ? diagnostics::DiagnosticSourceRange{1, 5, true}
                              : diagnostics::DiagnosticSourceRange{5, 6, true};
    ZC_EXPECT(argument == "invalid-utf8" || argument == "invalid-path");
    ZC_REQUIRE(fact.related().size() == 1);
    const auto& highlight = fact.related()[0];
    ZC_EXPECT(highlight.role == diagnostics::DiagnosticSecondaryRole::Highlight);
    const auto presented = session->resolve(highlight.location);
    const auto& location = ZC_REQUIRE_NONNULL(presented);
    ZC_EXPECT(location.displayName == document.displayName());
    ZC_EXPECT(location.source == "a\\xFFz"_zc.asBytes());
    ZC_EXPECT(location.range == expected);
    ZC_EXPECT(otherSession->resolve(highlight.location) == zc::none);
  }

  ZC_EXPECT(!session->addPackageDiagnostics(
      manifestProjection(document, package::ManifestIssue::TomlSyntax), documents));
  expectDiagnosticIncident(*session, DiagnosticIncidentPhase::Publication,
                           DiagnosticIncidentKind::ProjectionRejected,
                           DiagnosticIncidentProducer::Package);
  ZC_EXPECT(finalizedDiagnostics(*session).authoritative().size() == 2);
}

ZC_TEST("CompilerSessionTest.RejectsMissingOrAmbiguousPackageDocumentAuthorities") {
  auto session = RetainedPackageSession();
  const auto document = retainedManifest();
  using package::ManifestIssue;
  using package::PackageDiagnosticFactProjection;
  ZC_EXPECT(!session->addPackageDiagnostics(
      package::PackageDiagnosticProjectionFailure::InvalidFact, {}));
  expectDiagnosticIncident(*session, DiagnosticIncidentPhase::Projection,
                           DiagnosticIncidentKind::ProjectionRejected,
                           DiagnosticIncidentProducer::Package);
  ZC_EXPECT(!session->addPackageDiagnostics(
      manifestProjection(document, ManifestIssue::InvalidUtf8), {}));
  expectDiagnosticIncident(*session, DiagnosticIncidentPhase::Projection,
                           DiagnosticIncidentKind::MissingAuthority,
                           DiagnosticIncidentProducer::Package);
  const package::PackageDiagnosticDocument duplicates[] = {document.clone(), document.clone()};
  ZC_EXPECT(!session->addPackageDiagnostics(
      manifestProjection(document, ManifestIssue::InvalidUtf8), zc::arrayPtr(duplicates)));
  auto projection = manifestProjection(document, ManifestIssue::InvalidUtf8);
  ZC_REQUIRE(projection.is<PackageDiagnosticFactProjection>());
  auto& authorities = projection.get<PackageDiagnosticFactProjection>().documents;
  ZC_REQUIRE(authorities.size() == 1);
  ++authorities[0].byteLength;
  ZC_EXPECT(!session->addPackageDiagnostics(zc::mv(projection), zc::arrayPtr(&document, 1)));
  expectDiagnosticIncident(*session, DiagnosticIncidentPhase::Projection,
                           DiagnosticIncidentKind::InvalidProvenance,
                           DiagnosticIncidentProducer::Package, 2);

  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_REQUIRE(session->addPackageDiagnostics(
      manifestProjection(document, ManifestIssue::InvalidUtf8), zc::arrayPtr(&document, 1)));
  ZC_EXPECT(finalizedDiagnostics(*session).authoritative().size() == 1);
}

ZC_TEST("CompilerSessionTest.DoesNotPublishAnIncompletePackageDiagnosticBatch") {
  auto session = packageSession("let value = 0;\n"_zc);
  const auto document = retainedManifest();
  const auto documents = zc::arrayPtr(&document, 1);
  auto projected = manifestProjection(document, package::ManifestIssue::InvalidUtf8);
  ZC_REQUIRE(projected.is<package::PackageDiagnosticFactProjection>());
  projected.get<package::PackageDiagnosticFactProjection>().provenance.clear();
  ZC_EXPECT(!session->addPackageDiagnostics(zc::mv(projected), documents));
  ZC_EXPECT(!session->addPackageDiagnostics(
      manifestProjection(document, package::ManifestIssue::InvalidUtf8), documents));
  expectDiagnosticIncident(*session, DiagnosticIncidentPhase::Collection,
                           DiagnosticIncidentKind::InvalidProvenance,
                           DiagnosticIncidentProducer::Package, 2);
  ZC_EXPECT(!session->parseSources());
  ZC_EXPECT(!session->hasVerifiedParsedSyntax());
  ZC_EXPECT(!session->finalizeDiagnostics());
  ZC_EXPECT(!session->finalizeDiagnostics());
  ZC_EXPECT(session->getDiagnostics() == zc::none);
  expectDiagnosticIncident(*session, DiagnosticIncidentPhase::Collection,
                           DiagnosticIncidentKind::InvalidProvenance,
                           DiagnosticIncidentProducer::Driver);
}

ZC_TEST("CompilerSessionTest.RejectsPublicationAfterSealingTheDiagnosticBatch") {
  auto bindSession = packageSession("missing_value;\n"_zc);
  ZC_REQUIRE(bindSession->parseSources());
  ZC_REQUIRE(bindSession->finalizeDiagnostics());
  ZC_EXPECT(!bindSession->bindSources());
  expectDiagnosticIncident(*bindSession, DiagnosticIncidentPhase::Publication,
                           DiagnosticIncidentKind::ProjectionRejected,
                           DiagnosticIncidentProducer::Binder);
  ZC_EXPECT(finalizedDiagnostics(*bindSession).authoritative().size() == 0);
}

ZC_TEST("CompilerSessionTest.RequiresPackageStateBeforeInstallingCoreSources") {
  auto session = RetainedPackageSession();
  ZC_EXPECT(!session->installCoreSources(core_library_test::coreSourceInputs()));
  const auto incidents = session->getIncidents().descriptors();
  ZC_REQUIRE(incidents.size() == 1);
  ZC_EXPECT(incidents[0] == core::CoreDiagnosticProjector::project(
                                core::CoreSessionInvariantKind::InvalidInstallationState));
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipEventOverlayInput(identity::ModuleId{}) == zc::none);
}

ZC_TEST("CompilerSessionTest.OverlayLookupRequiresMatchingRetainedModuleLineage") {
  auto session = packageSession("fn entry() -> i32 { return 7; }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  const auto checked = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checked.size() == 1);
  const auto requested = session->getOwnershipEventOverlayInput(checked[0].module());
  const auto& overlay = ZC_REQUIRE_NONNULL(requested);
  ZC_EXPECT(&overlay.built == &checked[0].builtMir());
  ZC_EXPECT(&overlay.hir == &session->getVerifiedHirModules()[0]);
  ZC_EXPECT(overlay.hir.module() == checked[0].module());
  ZC_EXPECT(session->getOwnershipEventOverlayInput(identity::ModuleId{}) == zc::none);
  ZC_EXPECT(session->getIrIdentityInvariantFailures().size() == 0);
  ZC_EXPECT(session->getIrCapabilityFailureGroups().size() == 0);
}

ZC_TEST("CompilerSessionTest.PublishesNativeDropAtLexicalScopeExit") {
  auto session = packageSession(
      "struct Cell { value: i64, deinit() {} }\n"
      "fn entry() -> i64 {\n"
      "  scope { let val = Cell { value: 1 }; };\n"
      "  return 0;\n"
      "}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_EXPECT(session->getIrIdentityInvariantFailures().size() == 0);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
  ZC_EXPECT(diagnosticSize(*session) == 0);

  const auto checked = session->getOwnershipCheckedMirModules();
  const auto executable = session->getVerifiedExecutableMirModules();
  ZC_REQUIRE(checked.size() == 1);
  ZC_REQUIRE(executable.size() == 1);
  ZC_EXPECT(executable[0].module() == checked[0].module());
  const auto drops = executable[0].discharges();
  ZC_REQUIRE(drops.size() == 1);
  const auto& drop = drops[0];
  ZC_EXPECT(drop.nativeDrop);
  ZC_EXPECT(drop.kind == ownership::DropDischargeKind::LogicalDrop);
  ZC_EXPECT(drop.mode == ownership::facts::DropPlanMode::Closed);
  ZC_REQUIRE(drop.components.size() == 1);
  const auto& action = ZC_REQUIRE_NONNULL(drop.components[0].action);
  ZC_REQUIRE(action.is<ownership::LogicalDropDeclaredAction>());
  const auto destructor = action.get<ownership::LogicalDropDeclaredAction>().deinitializer;
  ZC_REQUIRE(drop.event.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  const auto point = drop.event.location.point.beforeStatementValue();
  bool foundDestructor = false;
  bool foundCleanup = false;
  for (const auto& function : checked[0].builtMir().functions()) {
    if (function.owner == destructor) {
      foundDestructor = function.sourceDefinitionKind == identity::DefinitionKind::Destructor;
    }
    if (function.owner != drop.event.location.owner) continue;
    for (const auto& block : function.blocks) {
      if (block.id != point.block) continue;
      ZC_REQUIRE(point.ordinal + 1 < block.statements.size());
      const auto& cleanup = block.statements[point.ordinal];
      const auto& dead = block.statements[point.ordinal + 1];
      ZC_REQUIRE(cleanup.kind() == mir::MirStatementKind::Deinitialize);
      ZC_REQUIRE(dead.kind() == mir::MirStatementKind::StorageDead);
      ZC_EXPECT(cleanup.deinitializeValue().destination.local() == drop.place.place.local());
      ZC_EXPECT(dead.storageLocal() == drop.place.place.local());
      foundCleanup = true;
    }
  }
  ZC_EXPECT(foundDestructor);
  ZC_EXPECT(foundCleanup);
}

// Drops of a live local are owned by drop elaboration at function exits. The
// `?!` residual return is a distinct exit block from the ordinary return, and
// both must discharge an initialized guard.
mir::MirLocalId requireGuardLocal(const mir::MirFunction& function) {
  for (const auto& local : function.locals) {
    if (local.kind == mir::MirLocalKind::UserLocal) return local.id;
  }
  ZC_FAIL_REQUIRE("missing guard user local");
}

zc::Maybe<mir::MirBlockId> residualExitBlock(const mir::MirFunction& function) {
  zc::Maybe<mir::MirBlockId> residual;
  for (const auto& block : function.blocks) {
    if (block.terminator.kind() != mir::MirTerminatorKind::Return) continue;
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& rvalue = statement.assignmentValue().value;
      if (rvalue.kind() == mir::MirRvalueKind::ErrorUnion && rvalue.errorUnionValue().tag != 0) {
        residual = block.id;
      }
    }
  }
  return residual;
}

bool hasUnsafeExit(const mir::MirFunction& function, mir::MirBlockId block) {
  for (const auto& candidate : function.blocks) {
    if (candidate.id != block) continue;
    for (const auto& statement : candidate.statements) {
      if (statement.kind() == mir::MirStatementKind::UnsafeScopeBoundary &&
          statement.unsafeScopeBoundaryValue().kind == mir::MirUnsafeScopeBoundaryKind::Exit) {
        return true;
      }
    }
  }
  return false;
}

ZC_TEST("CompilerSessionTest.RaisingPropagateCleansGuardBeforeEarlyReturn") {
  auto session = packageSession(
      "struct Guard { value: i64, deinit() {} }\n"
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises str {\n"
      "  let guard = Guard { value: 1 };\n"
      "  return fetch()?!;\n"
      "}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_EXPECT(session->getIrIdentityInvariantFailures().size() == 0);

  const auto checked = session->getOwnershipCheckedMirModules();
  const auto executable = session->getVerifiedExecutableMirModules();
  ZC_REQUIRE(checked.size() == 1);
  ZC_REQUIRE(executable.size() == 1);
  auto identities = session->materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  const mir::MirFunction* entry = nullptr;
  for (const auto& function : checked[0].builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
      if (definition.record().name() == "entry"_zc) entry = &function;
    }
  }
  ZC_REQUIRE(entry != nullptr);
  const auto guard = requireGuardLocal(*entry);

  // The `?!` splits the return expression into a success join and an early
  // residual exit.
  const auto earlyReturn = residualExitBlock(*entry);
  ZC_REQUIRE(earlyReturn != zc::none);

  // Drop elaboration owns function-exit cleanup: the live guard is discharged
  // at the ordinary return and at the residual early return.
  const auto drops = executable[0].discharges();
  ZC_REQUIRE(drops.size() == 2);
  size_t earlyExitDrops = 0;
  for (const auto& drop : drops) {
    const auto& point = drop.event.location.point;
    ZC_REQUIRE(point.kind() == ownership::MirPointKind::Exit);
    ZC_EXPECT(point.exitValue().kind == ownership::MirExitKind::Return);
    ZC_EXPECT(drop.place.place.local() == guard);
    if (point.exitValue().block == ZC_ASSERT_NONNULL(earlyReturn)) ++earlyExitDrops;
  }
  ZC_EXPECT(earlyExitDrops == 1);
}

ZC_TEST("CompilerSessionTest.RaisingPropagateExitsUnsafeAndCleansGuardOnEarlyReturn") {
  auto session = packageSession(
      "struct Guard { value: i64, deinit() {} }\n"
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises str {\n"
      "  let guard = Guard { value: 1 };\n"
      "  unsafe { fetch()?! };\n"
      "  return 0;\n"
      "}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_EXPECT(session->getIrIdentityInvariantFailures().size() == 0);

  const auto checked = session->getOwnershipCheckedMirModules();
  const auto executable = session->getVerifiedExecutableMirModules();
  ZC_REQUIRE(checked.size() == 1);
  ZC_REQUIRE(executable.size() == 1);
  auto identities = session->materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  const mir::MirFunction* entry = nullptr;
  for (const auto& function : checked[0].builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
      if (definition.record().name() == "entry"_zc) entry = &function;
    }
  }
  ZC_REQUIRE(entry != nullptr);
  const auto guard = requireGuardLocal(*entry);

  // A residual return from inside `unsafe` exits the unsafe scope and leaves
  // the function from its own block; the live guard is cleaned there.
  const auto earlyReturn = residualExitBlock(*entry);
  ZC_REQUIRE(earlyReturn != zc::none);
  ZC_EXPECT(hasUnsafeExit(*entry, ZC_ASSERT_NONNULL(earlyReturn)));

  const auto drops = executable[0].discharges();
  ZC_REQUIRE(drops.size() == 2);
  size_t earlyExitDrops = 0;
  for (const auto& drop : drops) {
    const auto& point = drop.event.location.point;
    ZC_REQUIRE(point.kind() == ownership::MirPointKind::Exit);
    ZC_EXPECT(point.exitValue().kind == ownership::MirExitKind::Return);
    ZC_EXPECT(drop.place.place.local() == guard);
    if (point.exitValue().block == ZC_ASSERT_NONNULL(earlyReturn)) ++earlyExitDrops;
  }
  ZC_EXPECT(earlyExitDrops == 1);
}

ZC_TEST("CompilerSessionTest.ForcedUnwrapExitsUnsafeAndOnlyDropsOnReturn") {
  auto session = packageSession(
      "struct Guard { value: i64, deinit() {} }\n"
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 {\n"
      "  let guard = Guard { value: 1 };\n"
      "  unsafe { fetch()!! };\n"
      "  return 0;\n"
      "}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(session->getIncidents().empty());
  const auto checked = session->getOwnershipCheckedMirModules();
  const auto executable = session->getVerifiedExecutableMirModules();
  ZC_REQUIRE(checked.size() == 1);
  ZC_REQUIRE(executable.size() == 1);
  const auto drops = executable[0].discharges();
  ZC_REQUIRE(drops.size() == 1);
  const auto& point = drops[0].event.location.point;
  ZC_REQUIRE(point.kind() == ownership::MirPointKind::Exit);
  ZC_EXPECT(point.exitValue().kind == ownership::MirExitKind::Return);
  size_t sites = 0;
  for (const auto& function : checked[0].builtMir().functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::Unreachable) continue;
      ZC_EXPECT(block.terminator.unreachableValue().kind ==
                mir::MirUnreachableKind::ForcedUnwrapPanic);
      ZC_EXPECT(hasUnsafeExit(function, block.id));
      ZC_EXPECT(drops[0].place.place.local() == requireGuardLocal(function));
      ZC_EXPECT(point.exitValue().block != block.id);
      ++sites;
    }
  }
  ZC_EXPECT(sites == 1);
}

ZC_TEST("CompilerSessionTest.MonomorphizationRejectsBooleanArithmeticWithoutPartialPublication") {
  constexpr auto prefix =
      "fn add<T>(a: T, b: T) -> T { return a + b; }\n"
      "fn entry() -> bool { return "_zc;
  const auto program = zc::str(prefix, "add<bool>(true, false); }\n");
  auto session = packageSession(program);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_EXPECT(session->getIrIdentityInvariantFailures().size() == 0);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
  ZC_EXPECT(session->getVerifiedExecutableMirModules().size() == 0);
  ZC_EXPECT(session->getVerifiedMonoInstanceSets().size() == 0);

  const auto facts = finalizedDiagnostics(*session).authoritative().diagnostics();
  ZC_REQUIRE(facts.size() == 1);
  const auto& fact = facts[0];
  ZC_EXPECT(fact.code() == diagnostics::DiagID::FunctionBodySemanticsUnavailable);
  ZC_EXPECT(fact.primary().range().byteStart == prefix.size());
  const auto where = session->resolve(fact.primary());
  ZC_EXPECT(ZC_REQUIRE_NONNULL(where).source == program.asBytes());
  auto other = RetainedPackageSession();
  ZC_EXPECT((*other).resolve(fact.primary()) == zc::none);
}

ZC_TEST("CompilerSessionTest.BasicInitialization") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  auto session = makeSession(langOpts, compilerOpts);
  ZC_EXPECT(session.get() != nullptr);
}

ZC_TEST("CompilerSessionTest.RejectsBuildPlanBeforePackageHandoff") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  auto session = makeSession(langOpts, compilerOpts);
  UnexpectedBuildScriptPlanExecutor executor;
  ZC_EXPECT(session->executeBuildScripts(executor) ==
            package::BuildScriptIssue::BuildResultIntegrityViolation);
  ZC_EXPECT(session->getBuildScriptPlan() == zc::none);
  ZC_EXPECT(session->getBuildScriptResults() == zc::none);
}

ZC_TEST("CompilerSessionTest.OwnsDistinctSemanticContextsAndTypeStores") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  identity::SemanticContextFactory contextFactory;
  auto first = zc::heap<CompilerSession>(contextFactory, langOpts, compilerOpts);
  auto second = zc::heap<CompilerSession>(contextFactory, langOpts, compilerOpts);
  ZC_EXPECT(first->getSemanticContextBrand().isValid());
  ZC_EXPECT(second->getSemanticContextBrand().isValid());
  ZC_EXPECT(first->getSemanticContextBrand() != second->getSemanticContextBrand());
  auto firstTypeStore = first->getSemanticTypeStore();
  auto secondTypeStore = second->getSemanticTypeStore();
  ZC_EXPECT(firstTypeStore != zc::none);
  ZC_EXPECT(secondTypeStore != zc::none);
  ZC_IF_SOME(firstStore, firstTypeStore) {
    ZC_IF_SOME(secondStore, secondTypeStore) {
      ZC_EXPECT(&firstStore != &secondStore);
      ZC_EXPECT(firstStore.context() == first->getSemanticContextBrand());
      ZC_EXPECT(secondStore.context() == second->getSemanticContextBrand());
    }
  }
}

ZC_TEST("CompilerSessionTest.BrandExhaustionUsesInternalIncident") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  identity::SemanticContextFactory contextFactory(identity::SemanticContextIssueBudget{0, 1});
  auto session = zc::heap<CompilerSession>(contextFactory, langOpts, compilerOpts);
  ZC_EXPECT(!session->getSemanticContextBrand().isValid());
  ZC_EXPECT(session->getSemanticTypeStore() == zc::none);
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto incidents = session->getIncidents().descriptors();
  ZC_REQUIRE(incidents.size() == 1);
  ZC_EXPECT(incidents[0].domain() == basic::CompilerIncidentDomain::Identity);
  ZC_EXPECT(incidents[0].kind().tag() ==
            static_cast<uint32_t>(identity::IdentityInvariantKind::BrandExhausted));
  ZC_EXPECT(!session->parseSources());
}

ZC_TEST("CompilerSessionTest.FinalizesEmptyDiagnosticBatch") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  auto session = makeSession(langOpts, compilerOpts);

  ZC_EXPECT(session->getDiagnostics() == zc::none);
  ZC_REQUIRE(session->finalizeDiagnostics());
  ZC_REQUIRE(session->getDiagnostics() != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(session->getDiagnostics()).authoritative().size() == 0);
}

ZC_TEST("CompilerSessionTest.HasVerifiedParsedSyntaxInitiallyFalse") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  auto session = makeSession(langOpts, compilerOpts);

  ZC_EXPECT(!session->hasVerifiedParsedSyntax());
  ZC_EXPECT(session->materializeParsedModules() == zc::none);
}

ZC_TEST("CompilerSessionTest.GetCheckerInvariantFailuresEmpty") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  auto session = makeSession(langOpts, compilerOpts);

  ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSessionTest.GetSourceManager") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  auto session = makeSession(langOpts, compilerOpts);

  const auto& sourceManager = session->getSourceManager();
  ZC_EXPECT(&sourceManager != nullptr);
}

ZC_TEST("CompilerSessionTest.ParseSourcesEmpty") {
  auto langOpts = basic::LangOptions();
  auto compilerOpts = basic::CompilerOptions();
  auto session = makeSession(langOpts, compilerOpts);

  bool result = session->parseSources();
  ZC_EXPECT(result);
}

ZC_TEST("CompilerSessionTest.PublishesOrdinaryPackageModuleGraph") {
  auto session = packageSession("let main = 0;\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  auto graphLease = session->materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  ZC_EXPECT(graph.modules().size() == 4);
  ZC_EXPECT(graph.requestEdges().size() == 2);
}

ZC_TEST("CompilerSessionTest.PublishesCanonicalParseRejectionAtomically") {
  auto session = packageSession("let main = ;\n"_zc);

  ZC_EXPECT(!session->parseSources());
  ZC_EXPECT(!session->hasVerifiedParsedSyntax());
  ZC_EXPECT(diagnosticSize(*session) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ExpressionExpected) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.PublishesRetainedMissingLookupDiagnosticDuringBinding") {
  auto session = packageSession("missing_value;\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_EXPECT(!session->bindSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UndefinedIdentifier) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsPackageParsingWithoutCoreSources") {
  auto session = packageSession("let main = 0;\n"_zc, {}, false);

  ZC_EXPECT(!session->parseSources());
  ZC_EXPECT(!session->hasVerifiedParsedSyntax());
  ZC_EXPECT(session->materializeModuleGraph() == zc::none);
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto incidents = session->getIncidents().descriptors();
  ZC_REQUIRE(incidents.size() == 1);
  ZC_EXPECT(incidents[0].domain() == basic::CompilerIncidentDomain::Driver);
  ZC_EXPECT(incidents[0].kind().tag() ==
            static_cast<uint32_t>(binder::ModuleGraphIncidentKind::MissingRequiredState));
}

ZC_TEST("CompilerSessionTest.PublishesSourceBackedCoreModulesInCompleteSemanticGraph") {
  auto session = packageSession("let main = 0;\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  auto parsedModules = session->materializeParsedModules();
  ZC_REQUIRE(parsedModules != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(parsedModules).size() == 4);
  size_t userModules = 0;
  size_t toolchainModules = 0;
  for (const auto& parsed : ZC_ASSERT_NONNULL(parsedModules)) {
    switch (parsed.parsedModule().source().crate().unit().kind()) {
      case identity::CompilationUnitKind::UserPackage:
        ++userModules;
        break;
      case identity::CompilationUnitKind::Toolchain:
        ++toolchainModules;
        break;
    }
  }
  ZC_EXPECT(userModules == 1);
  ZC_EXPECT(toolchainModules == 3);

  auto graphLease = session->materializeModuleGraph();
  ZC_REQUIRE(graphLease != zc::none);
  const auto& graph = ZC_REQUIRE_NONNULL(graphLease).capability();
  ZC_EXPECT(graph.modules().size() == 4);
  ZC_EXPECT(graph.requestEdges().size() == 2);
  auto authority = session->materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto& materialized = ZC_REQUIRE_NONNULL(authority).graphLease().capability();
  ZC_EXPECT(materialized.units().size() == 2);
  ZC_EXPECT(materialized.crates().size() == 2);
  ZC_EXPECT(materialized.sources().size() == 4);
  ZC_EXPECT(materialized.modules().size() == 4);
}

// Regression guard for canonical identity encoding: compiling a module must not
// re-encode the same canonical key once per declaration. The measured count for
// this fixture is asserted with 2x headroom; a per-declaration re-encoding
// regression crosses it long before it becomes a visible latency problem.
ZC_TEST("CompilerSessionTest.CanonicalEncodeMissesStayBoundedPerDeclaration") {
  zc::String fixture;
  for (uint32_t index = 0; index < 12; ++index) {
    fixture = zc::str(fixture, "interface Guard", index, " {}\n");
  }
  fixture = zc::str(fixture, "fn entry() -> i64 { return 0; }\n");
  identity::resetCanonicalEncodeMissCount();
  auto session = packageSession(fixture);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  const uint64_t misses = identity::canonicalEncodeMissCount();
  // Measured 2026-11-25 on the debug counter for this thirteen-declaration
  // fixture: 19,935 encode misses, about 1,533 per declaration. The bound keeps
  // 2x headroom; a per-declaration re-encoding regression crosses it.
  constexpr uint64_t kMeasuredMisses = 19935;
  constexpr uint64_t kMissBound = 2 * kMeasuredMisses;
  ZC_EXPECT(misses <= kMissBound);
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForInitializedParameterReturn") {
  auto session = packageSession("fn identity(value: i32) -> i32 { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

static void expectClosureEnvironment(zc::StringPtr source, size_t captures, size_t arguments) {
  auto session = packageSession(source);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_REQUIRE(hir.functions().size() == 2);
  ZC_REQUIRE(hir.closureEnvironments().size() == 1);
  ZC_REQUIRE(hir.closureCalls().size() == 1);
  const auto& environment = hir.closureEnvironments()[0];
  const auto& call = hir.closureCalls()[0];
  ZC_EXPECT(environment.captures.size() == captures);
  ZC_EXPECT(environment.closure == call.closure);
  ZC_EXPECT(call.environmentType == environment.type);
  ZC_EXPECT(call.arguments.size() == arguments);
  for (const auto& function : hir.functions()) {
    if (function.definition != environment.closure) continue;
    ZC_REQUIRE(function.parameters.size() == arguments + 1);
    ZC_EXPECT(function.parameters[0].type == call.environmentPointerType);
  }

  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& built = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(built.functions().size() == 2);
  size_t constructions = 0;
  size_t calls = 0;
  for (const auto& function : built.functions()) {
    for (const auto& block : function.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& value = statement.assignmentValue().value;
        if (value.kind() != mir::MirRvalueKind::ClosureEnvironment) continue;
        ++constructions;
        ZC_EXPECT(value.closureEnvironmentValue().closure == environment.closure);
        ZC_EXPECT(value.closureEnvironmentValue().elements.size() == captures);
      }
      if (block.terminator.kind() != mir::MirTerminatorKind::Call) continue;
      const auto& invoke = block.terminator.callValue();
      if (!invoke.callee.isSourceFor(environment.closure)) continue;
      ++calls;
      ZC_REQUIRE(invoke.arguments.size() == arguments + 1);
      ZC_EXPECT(invoke.arguments[0].place().resultType() == call.environmentPointerType);
    }
  }
  ZC_EXPECT(constructions == 1);
  ZC_EXPECT(calls == 1);
}

ZC_TEST("CompilerSessionTest.SingleScalarCaptureLowersToHirAndMir") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let x: i32 = 42; let f = fn() -> i32 { return x; }; "
      "return f(); }\n"_zc,
      1, 0);
}

ZC_TEST("CompilerSessionTest.CapturesOuterParametersAndSelectedLocals") {
  expectClosureEnvironment(
      "fn entry(n: i32) -> i32 { let f = fn() -> i32 { return n; }; return f(); }\n"_zc, 1, 0);
  expectClosureEnvironment(
      "fn entry() -> i32 { let x: i32 = 42; "
      "let f = fn() use [x] -> i32 { return x; }; return f(); }\n"_zc,
      1, 0);
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 1; let b: i32 = 2; let c: i32 = 3; "
      "let f = fn() -> i32 { return a + b + c; }; return f(); }\n"_zc,
      3, 0);
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a + 1; }; return f(); }\n"_zc,
      1, 0);
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; let c: i32 = 3; "
      "let f = fn() -> i32 { return a + c; }; return f(); }\n"_zc,
      2, 0);
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a; }; return f(); }\n"_zc,
      1, 0);
}

ZC_TEST("CompilerSessionTest.TwoScalarCapturesLowerToHirAndMir") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a + b; }; return f(); }\n"_zc,
      2, 0);
}

ZC_TEST("CompilerSessionTest.CapturedClosureAliasUsesOneEnvironment") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let x: i32 = 42; let f = fn() -> i32 { return x; }; "
      "let g = f; return g(); }\n"_zc,
      1, 0);
}

ZC_TEST("CompilerSessionTest.TwoCaptureClosureAliasUsesOneEnvironment") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a + b; }; let g = f; return g(); }\n"_zc,
      2, 0);
}

ZC_TEST("CompilerSessionTest.ParameterizedCapturedClosureAliasCall") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; "
      "let f = fn(n: i32) -> i32 { return n + a; }; "
      "let g = f; return g(2); }\n"_zc,
      1, 1);
}

ZC_TEST("CompilerSessionTest.ParameterizedCapturedClosureDirectCall") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; "
      "let f = fn(n: i32) -> i32 { return n + a; }; "
      "return f(2); }\n"_zc,
      1, 1);
}

ZC_TEST("CompilerSessionTest.CapturedLocalPlusLiteralClosure") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 41; "
      "let f = fn() -> i32 { return a + 1; }; "
      "let g = f; return g(); }\n"_zc,
      1, 0);
}

ZC_TEST("CompilerSessionTest.CapturedExpressionBodyLambda") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 42; "
      "let f = () -> i32 => a; let g = f; return g(); }\n"_zc,
      1, 0);
}

ZC_TEST("CompilerSessionTest.TwoCaptureExpressionBodyLambda") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = () -> i32 => a + b; let g = f; return g(); }\n"_zc,
      2, 0);
}

ZC_TEST("CompilerSessionTest.ParameterizedCapturedExpressionBodyLambda") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 40; "
      "let f = (n: i32) -> i32 => n + a; let g = f; return g(2); }\n"_zc,
      1, 1);
}

ZC_TEST("CompilerSessionTest.CapturedLiteralArithmeticExpressionBodyLambda") {
  expectClosureEnvironment(
      "fn entry() -> i32 { let a: i32 = 41; "
      "let f = () -> i32 => a + 1; let g = f; return g(); }\n"_zc,
      1, 0);
}

ZC_TEST("CompilerSessionTest.RejectsReservedCoreRootWithoutPublishingModuleGraph") {
  auto session = packageSession("module core;\n"_zc);

  ZC_EXPECT(!session->parseSources());
  ZC_EXPECT(session->hasVerifiedParsedSyntax());
  ZC_EXPECT(session->materializeModuleGraph() == zc::none);
  ZC_EXPECT(diagnosticSize(*session) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ToolchainModuleRootReserved) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleDeclarationNameMismatch) == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.SuppressesReservedRootCycleAndRetainsIndependentFailure") {
  auto session = packageSession(
      "module core;\n"
      "import app::child::{member};\n"_zc,
      "module child;\n"
      "export app::{member};\n"
      "import missing::{member};\n"_zc);

  ZC_EXPECT(!session->parseSources());
  ZC_EXPECT(session->hasVerifiedParsedSyntax());
  ZC_EXPECT(session->materializeModuleGraph() == zc::none);
  ZC_EXPECT(diagnosticSize(*session) == 2);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ToolchainModuleRootReserved) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ImportModuleNotFound) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleDeclarationNameMismatch) == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

}  // namespace
}  // namespace zomlang::compiler::driver::session_test
