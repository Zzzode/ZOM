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

#include "compiler/driver/session/compiler-session.h"

#include "compiler/basic/compiler-opts.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/binder/diagnostics/module-graph-diagnostic-projector.h"
#include "compiler/diagnostics/incident/diagnostic-incident-projector.h"
#include "compiler/identity/encode-statistics.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/source/manager.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "zc/core/common.h"
#include "zc/core/string.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace compiler {
namespace driver {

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

class RetainedPackageSession final {
public:
  explicit RetainedPackageSession(bool experimentalCaptures = false)
      : languageOptions(zc::heap<basic::LangOptions>()),
        compilerOptions(zc::heap<basic::CompilerOptions>()),
        sessionValue(createSession(*languageOptions, *compilerOptions)) {
    languageOptions->experimentalCaptures = experimentalCaptures;
  }
  RetainedPackageSession(RetainedPackageSession&&) noexcept = default;
  RetainedPackageSession& operator=(RetainedPackageSession&&) noexcept = default;
  ZC_DISALLOW_COPY(RetainedPackageSession);

  zc::Own<CompilerSession>& operator->() { return sessionValue; }
  CompilerSession& operator*() { return *sessionValue; }

private:
  static zc::Own<CompilerSession> createSession(const basic::LangOptions& languageOptions,
                                                const basic::CompilerOptions& compilerOptions) {
    identity::SemanticContextFactory contextFactory;
    return zc::heap<CompilerSession>(contextFactory, languageOptions, compilerOptions);
  }

  zc::Own<basic::LangOptions> languageOptions;
  zc::Own<basic::CompilerOptions> compilerOptions;
  zc::Own<CompilerSession> sessionValue;
};

RetainedPackageSession packageSession(zc::StringPtr mainSource, zc::StringPtr childSource = {},
                                      bool installCore = true, bool experimentalCaptures = false) {
  RetainedPackageSession session(experimentalCaptures);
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

size_t relatedDiagnosticCount(CompilerSession& session, diagnostics::DiagID id) {
  size_t count = 0;
  for (const auto& diagnostic : finalizedDiagnostics(session).authoritative().diagnostics()) {
    for (const auto& related : diagnostic.related()) {
      if (related.code == id) { ++count; }
    }
  }
  return count;
}

size_t diagnosticSize(CompilerSession& session) {
  return finalizedDiagnostics(session).authoritative().size();
}

const checker::signature::CallableSignature& userCallableSignature(const CompilerSession& session) {
  const auto facts = session.getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() != 0);
  for (const auto& signature : facts.back().signatures()) {
    if (signature.definitionKind != identity::DefinitionKind::Function) continue;
    const auto& payload = signature.payload.variant();
    ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
    return payload.get<checker::signature::CallableSignature>();
  }
  ZC_FAIL_REQUIRE("missing user callable signature");
}

}  // namespace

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

}  // namespace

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

ZC_TEST("CompilerSessionTest.RejectsUnsupportedScopeCleanupAtTheScope") {
  constexpr auto prefix =
      "struct Cell { value: i64, deinit() {} }\n"
      "fn entry() -> i64 {\n "_zc;
  constexpr auto scope = "scope { let val = Cell { value: 1 }; }"_zc;
  const auto program = zc::str(prefix, scope, ";\n return 0;\n}\n");
  auto session = packageSession(program);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_EXPECT(session->getIrIdentityInvariantFailures().size() == 0);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);

  const auto facts = finalizedDiagnostics(*session).authoritative().diagnostics();
  ZC_REQUIRE(facts.size() == 1);
  ZC_EXPECT(facts[0].code() == diagnostics::DiagID::FunctionBodySemanticsUnavailable);
  ZC_EXPECT(facts[0].primary().range().byteStart == prefix.size());
  ZC_REQUIRE(facts[0].related().size() == 1);
  const auto& highlight = facts[0].related()[0];
  ZC_EXPECT(highlight.role == diagnostics::DiagnosticSecondaryRole::Highlight);
  const auto& range = highlight.location.range();
  ZC_EXPECT(range.byteStart == prefix.size());
  ZC_EXPECT(range.byteEnd == prefix.size() + scope.size());
  ZC_EXPECT(range.isTokenRange);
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

ZC_TEST("CompilerSessionTest.ImportedTypeNameResolvesInCallableSignature") {
  // A callable parameter type may name a type imported from another module of
  // the same package. Before the imported-signature rail this reported ZOM4120
  // (`cannot find type Kind`), because the binder records node bindings only
  // inside declaration and member bodies and the signature resolver scanned
  // local definitions only.
  auto session =
      packageSession("import app::child::{Kind};\nfn pick(k: Kind) -> i64 { return 0; }\n"_zc,
                     "module child;\nexport enum Kind { Small, Large }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

ZC_TEST("CompilerSessionTest.UnimportedTypeNameStaysUnresolvedInCallableSignature") {
  // The imported-name rail resolves only names an authorized import introduces;
  // a name with no import keeps the ordinary unresolved-name diagnostic.
  auto session = packageSession("fn pick(k: Kind) -> i64 { return 0; }\n"_zc,
                                "module child;\nexport enum Kind { Small, Large }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 1);
}

ZC_TEST("CompilerSessionTest.ExpandsSelectedGenericAliasesInSignaturesAndBodies") {
  auto session = packageSession(
      R"zom(import app::child::{Pair as PairOf};
fn inspect(defaulted: PairOf<i32>, explicit: app::child::Pair<i32, i32>,
           rooted: ::app::child::Pair<i32>, canonical: (i32, i32)) -> i32 {
    let local: app::child::Pair<i32> = defaulted;
    let rootedLocal: ::app::child::Pair<i32> = rooted;
    return 0;
}
)zom"_zc,
      "module child;\nexport alias Pair<A, B = A> = (A, B);\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 4);
  for (const auto& parameter : parameters) { ZC_EXPECT(parameter.type == parameters[3].type); }
}

ZC_TEST("CompilerSessionTest.ExpandsGenericAliasesThroughImportedModuleNames") {
  struct ModuleImport final {
    zc::StringPtr declaration;
    zc::StringPtr localName;
  };
  const ModuleImport imports[] = {{"import app::child;\n"_zc, "child"_zc},
                                  {"import app::child as lib;\n"_zc, "lib"_zc}};
  for (const auto& import : imports) {
    auto session =
        packageSession(zc::str(import.declaration, "fn inspect(defaulted: ", import.localName,
                               "::Identity, "
                               "rooted: ::app::child::Identity, canonical: i32) -> i32 {\n"
                               "    let local: ",
                               import.localName,
                               "::Identity<i32> = canonical;\n"
                               "    return local;\n}\n"),
                       "module child;\nexport alias Identity<T = i32> = T;\n"_zc);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_REQUIRE(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());

    const auto& parameters = userCallableSignature(*session).parameters;
    ZC_REQUIRE(parameters.size() == 3);
    for (const auto& parameter : parameters) { ZC_EXPECT(parameter.type == parameters[2].type); }
  }
}

ZC_TEST("CompilerSessionTest.ImportsGenericAliasTargetsAndDefaultTypeSupport") {
  auto session = packageSession(
      R"zom(import app::child::{Wrapped};
fn inspect(defaulted: Wrapped, explicit: Wrapped<i32>) -> i32 { return 0; }
)zom"_zc,
      R"zom(module child;
struct Box<T> { value: T }
struct Fallback { value: i32 }
export alias Wrapped<T = Fallback> = Box<T>;
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 2);
  const auto& store = ZC_REQUIRE_NONNULL(session->getSemanticTypeStore());
  const auto defaulted = store.get(parameters[0].type);
  const auto explicitType = store.get(parameters[1].type);
  ZC_REQUIRE(defaulted.is<type::SemanticTypeLookup>());
  ZC_REQUIRE(explicitType.is<type::SemanticTypeLookup>());
  const auto& defaultedData = defaulted.get<type::SemanticTypeLookup>().data();
  const auto& explicitData = explicitType.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(defaultedData.is<type::semantic::NominalTypeData>());
  ZC_REQUIRE(explicitData.is<type::semantic::NominalTypeData>());
  const auto& defaultedBox = defaultedData.get<type::semantic::NominalTypeData>();
  const auto& explicitBox = explicitData.get<type::semantic::NominalTypeData>();
  ZC_EXPECT(defaultedBox.definition == explicitBox.definition);
  ZC_REQUIRE(defaultedBox.arguments.size() == 1 && explicitBox.arguments.size() == 1);
  const auto defaultArgument = store.get(defaultedBox.arguments[0]);
  const auto explicitArgument = store.get(explicitBox.arguments[0]);
  ZC_REQUIRE(defaultArgument.is<type::SemanticTypeLookup>());
  ZC_REQUIRE(explicitArgument.is<type::SemanticTypeLookup>());
  ZC_EXPECT(
      defaultArgument.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>());
  ZC_EXPECT(explicitArgument.get<type::SemanticTypeLookup>()
                .data()
                .is<type::semantic::PrimitiveTypeData>());
}

ZC_TEST("CompilerSessionTest.ProjectsGenericAliasesThroughFullModuleView") {
  auto session = packageSession("module app = app::child;\n"_zc,
                                R"zom(module child;
export alias Identity<T = i32> = T;
export fn value() -> i32 { return 1; }
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& store = ZC_REQUIRE_NONNULL(session->getSemanticTypeStore());
  size_t aliases = 0;
  size_t functions = 0;
  for (const auto& view : session->getImportedSignatureViews()) {
    for (const auto& module : view.modules()) {
      if (module.origin() != checker::cross_module::SignatureViewOrigin::NamespaceImport) continue;
      for (const auto& signature : module.lookupDefinitions()) {
        if (signature.definitionKind == identity::DefinitionKind::Function) ++functions;
        const auto& payload = signature.payload.variant();
        if (!payload.is<checker::signature::TypeAliasSignature>()) continue;
        ++aliases;
        const auto& alias = payload.get<checker::signature::TypeAliasSignature>();
        ZC_REQUIRE(alias.genericParameters.size() == 1);
        const auto& parameter = alias.genericParameters[0];
        const auto defaultType = store.get(ZC_REQUIRE_NONNULL(parameter.defaultType));
        ZC_REQUIRE(defaultType.is<type::SemanticTypeLookup>());
        const auto& defaultData = defaultType.get<type::SemanticTypeLookup>().data();
        ZC_REQUIRE(defaultData.is<type::semantic::PrimitiveTypeData>());
        ZC_EXPECT(defaultData.get<type::semantic::PrimitiveTypeData>().kind ==
                  type::semantic::PrimitiveKind::I32);
        const auto target = store.get(alias.target);
        ZC_REQUIRE(target.is<type::SemanticTypeLookup>());
        const auto& targetData = target.get<type::SemanticTypeLookup>().data();
        ZC_REQUIRE(targetData.is<type::semantic::TypeParameterTypeData>());
        ZC_EXPECT(targetData.get<type::semantic::TypeParameterTypeData>().parameter ==
                  parameter.parameter);
      }
    }
  }
  ZC_EXPECT(aliases == 1);
  ZC_EXPECT(functions == 1);
}

ZC_TEST("CompilerSessionTest.RejectsUnauthorizedQualifiedTypeAliases") {
  auto session = packageSession(
      R"zom(import app::child::{Selected};
alias UnselectedAlias = app::child::Unselected<i32>;
alias PrivateAlias = ::app::child::Hidden<i32>;
alias UnknownModule = unknown::Selected<i32>;
alias SupportOnly = app::child::Fallback;
)zom"_zc,
      R"zom(module child;
export struct Fallback { value: i32 }
export alias Selected<T = Fallback> = T;
export alias Unselected<T> = T;
alias Hidden<T> = T;
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 4);
  ZC_EXPECT(diagnosticSize(*session) == 4);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsImportedGenericAliasArityMismatches") {
  auto session = packageSession(
      R"zom(import app::child as lib;
alias Missing = lib::Pair;
alias Extra = lib::Pair<i32, i32, i32>;
)zom"_zc,
      "module child;\nexport alias Pair<A, B = A> = (A, B);\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ExplicitTypeArgumentCountMismatch) == 2);
  ZC_EXPECT(diagnosticSize(*session) == 2);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsInvalidQualifiedAliasUsesInBodies") {
  auto session = packageSession(
      R"zom(import app::child as lib;
fn inspect() -> i32 {
    let privateAlias: lib::Hidden<i32> = 0;
    let extraArgument: lib::Identity<i32, i32> = 0;
    return 0;
}
)zom"_zc,
      "module child;\nexport alias Identity<T> = T;\nalias Hidden<T> = T;\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ExplicitTypeArgumentCountMismatch) == 1);
  ZC_EXPECT(diagnosticSize(*session) == 2);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.ResolvesImportedDynMarkersInCallableSignatures") {
  auto session = packageSession(
      R"zom(import app::child::{UserMarker};
import core::marker::{Send};
import core::prelude::{Copy, Linear, Sync};
interface I { fn f(this); }
fn inspect(simple: dyn I + UserMarker + Send,
           qualified: dyn I + core::marker::Send + app::child::UserMarker,
           prelude: dyn I + Copy + Linear + Sync) -> i32 {
    return 1;
}
)zom"_zc,
      "module child;\nexport interface UserMarker {}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 3);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
  ZC_EXPECT(parameters[0].type != parameters[2].type);
  const auto store = session->getSemanticTypeStore();
  ZC_REQUIRE(store != zc::none);
  const size_t expectedMarkerCounts[] = {2, 2, 3};
  for (size_t index = 0; index < parameters.size(); ++index) {
    const auto lookup = ZC_REQUIRE_NONNULL(store).get(parameters[index].type);
    ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
    ZC_EXPECT(data.get<type::semantic::ExistentialTypeData>().markers.size() ==
              expectedMarkerCounts[index]);
  }
}

ZC_TEST("CompilerSessionTest.ResolvesImplicitPreludeDynMarkersToTheirCanonicalIdentities") {
  auto session = packageSession(R"zom(interface I { fn f(this); }
fn inspect(implicit: dyn I + Copy + Linear + Send + Sync,
           qualified: dyn I + core::prelude::Sync + core::prelude::Send
                          + core::prelude::Linear + core::prelude::Copy) -> i32 {
    return 1;
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 2);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
  const auto store = session->getSemanticTypeStore();
  const auto lookup = ZC_REQUIRE_NONNULL(store).get(parameters[0].type);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  ZC_EXPECT(data.get<type::semantic::ExistentialTypeData>().markers.size() == 4);
}

ZC_TEST("CompilerSessionTest.LocalDynMarkerShadowsAnImplicitPreludeMarker") {
  auto session = packageSession(R"zom(interface I { fn f(this); }
interface Copy {}
fn inspect(bare: dyn I + Copy, local: dyn I + app::Copy,
           prelude: dyn I + core::prelude::Copy) -> i32 {
    return 1;
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 3);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
  ZC_EXPECT(parameters[0].type != parameters[2].type);
}

ZC_TEST("CompilerSessionTest.ResolvesDynMarkersThroughAnImportedModuleAlias") {
  auto session = packageSession(
      R"zom(import app::child as marks;
interface I { fn f(this); }
fn inspect(throughAlias: dyn I + marks::UserMarker,
           throughModule: dyn I + app::child::UserMarker) -> i32 {
    return 1;
}
)zom"_zc,
      "module child;\nexport interface UserMarker {}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 2);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
}

ZC_TEST("CompilerSessionTest.RejectsUnauthorizedDynMarkerNames") {
  auto session = packageSession(
      R"zom(import app::child as marks;
interface I { fn f(this); }
alias Broken = dyn I + UserMarker + app::child::Hidden + marks::Hidden + unknown::UserMarker;
)zom"_zc,
      "module child;\ninterface Hidden {}\nexport interface UserMarker : Hidden {}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 4);
  ZC_EXPECT(diagnosticSize(*session) == 4);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsAnImportedBehaviorInterfaceAsADynMarker") {
  auto session = packageSession(
      R"zom(import app::child::{Behavior};
interface I { fn f(this); }
alias Broken = dyn I + Behavior + app::child::Behavior;
)zom"_zc,
      "module child;\nexport interface Behavior { fn f(this); }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::DynMarkerNotMarkerInterface) == 2);
  ZC_EXPECT(diagnosticSize(*session) == 2);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.CheckerPreflightMaterializesSourceBackedCoreBootstrapInterfaces") {
  auto session = packageSession("let main = 0;\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

ZC_TEST("CompilerSessionTest.CheckerPreflightPublishesAnnotatedConstantFacts") {
  auto session = packageSession("const value: i32 = 1;\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

ZC_TEST("CompilerSessionTest.LiteralForInLoopPublishesMir") {
  auto session = packageSession(
      "fn entry() -> i32 {\n"
      "  mut sum = 0;\n"
      "  for (let value in [1, 2, 3]) { sum = sum + value; }\n"
      "  return sum;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  const auto modules = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(modules.size() == 1);
  ZC_EXPECT(modules[0].builtMir().functions().size() == 1);
}

ZC_TEST("CompilerSessionTest.ForInLoopOverLocalArrayPublishesMir") {
  auto session = packageSession(
      "fn entry() -> i32 {\n"
      "  mut sum = 0;\n"
      "  let values = [1, 2, 3];\n"
      "  for (let value in values) { sum = sum + value; }\n"
      "  return sum;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  const auto hirModules = session->getVerifiedHirModules();
  ZC_REQUIRE(hirModules.size() == 1);
  ZC_EXPECT(hirModules[0].forInStatements().size() == 1);
  const auto mirModules = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(mirModules.size() == 1);
  ZC_EXPECT(mirModules[0].builtMir().functions().size() == 1);
}

ZC_TEST("CompilerSessionTest.ErrorPropagateNonUnionUsesCheckerDiagnostic") {
  auto session = packageSession("fn entry(value: i32) -> i32 { return value?!; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ErrorPropagateNonUnion) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
}

ZC_TEST("CompilerSessionTest.ErrorUnwrapNonUnionUsesCheckerDiagnostic") {
  auto session = packageSession("fn entry(value: i32) -> i32 { return value!!; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ErrorUnwrapNonUnion) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
}

// A raises clause on a body whose return shape the HIR carrier does not
// implement yet is well-formed source. It must drain through the capability
// diagnostic, never the internal incident rail: each of these four shapes used
// to surface as "internal compiler error, phase: ir".
ZC_TEST("CompilerSessionTest.RaisingArithmeticReturnDrainsAsCapability") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn inc(a: i32) -> i32 raises E { return a + 1; }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RaisingComparisonReturnDrainsAsCapability") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn lt(a: i32, b: i32) -> bool raises E { return a < b; }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RaisingUnaryReturnDrainsAsCapability") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn neg(a: i32) -> i32 raises E { return -a; }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RaisingConditionalReturnDrainsAsCapability") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn pick(c: bool) -> i32 raises E { if (c) { return 1; } else { return 2; } }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.ErrorPropagateOrdinaryUnionUsesCheckerDiagnostic") {
  auto session = packageSession("fn entry(value: i32 | bool) -> i32 { return value?!; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ErrorPropagateNonUnion) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.ArrayIndexReturnUsesFunctionBodyUnavailableDiagnostic") {
  auto session = packageSession("fn entry(values: i32[]) -> i32 { return values[0]; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
}

ZC_TEST("CompilerSessionTest.RejectsWrongFixedArrayElementTypeAtTheElement") {
  auto session = packageSession(
      "fn entry() -> i32 { let values: [i32; 2] = [1, true]; return values[0]; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ArrayElementTypeMismatch) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsWrongFixedArrayLiteralLength") {
  auto session =
      packageSession("fn entry() -> i32 { let values: [i32; 2] = [1]; return values[0]; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeCheckerTypeMismatch) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsZeroDivisorInConstantArithmetic") {
  const zc::StringPtr sources[] = {"fn entry() -> i32 { return 1 / 0; }\n"_zc,
                                   "fn entry() -> i32 { return 1 % 0; }\n"_zc};
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ConstantArithmeticFailure) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForInitializedParameterReturn") {
  auto session = packageSession("fn identity(value: i32) -> i32 { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesGenericFunctionSignature") {
  auto session = packageSession("fn identity<T>(value: i32) -> i32 { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto facts = session->getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() == 1);
  ZC_EXPECT(facts[0].signatures().size() == 1);
  const auto& payload = facts[0].signatures()[0].payload.variant();
  ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
  ZC_EXPECT(payload.get<checker::signature::CallableSignature>().genericParameters.size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesZeroCaptureClosureSignature") {
  // RFC 0058 Part B0-2: the checker must accept an admitted zero-capture
  // closure at the signature stage for both the `fn` function-expression and
  // paren-arrow lambda spellings. HIR/MIR/LIR lowering of the closure body is
  // a later slice, so checkSources still rejects at the IR stage; the contract
  // here is that no Checker-domain Signature-stage incident is produced, i.e.
  // the closure is no longer drained at signature checking (the pre-B0-2
  // behavior was a Checker/Signature CanonicalCodecMismatch incident).
  const auto expectSignatureStageAccepts = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    session->checkSources();
    for (const auto& incident : session->getIncidents().descriptors()) {
      const bool checkerSignatureFailure =
          incident.domain() == basic::CompilerIncidentDomain::Checker &&
          incident.phase().tag() ==
              static_cast<uint32_t>(checker::signature::CheckerInvariantStage::Signature);
      ZC_EXPECT(!checkerSignatureFailure);
    }
  };
  expectSignatureStageAccepts(
      "fn entry() -> i32 { let f = fn() -> i32 { return 42; }; return f(); }\n"_zc);
  expectSignatureStageAccepts("fn entry() -> i32 { let f = () -> i32 => 42; return f(); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.LowersZeroCaptureClosureAliasCallToHirAndMir") {
  // RFC 0058 Part B0-3: both admitted spellings lower as one parameterless
  // scalar-literal-return HIR function owned by the closure DefId, and the
  // enclosing function's alias call stays a direct Source edge to it.
  // checkSources must succeed end to end (HIR, MIR) with exactly two functions
  // in both stages and no incident. The block-body function expression anchors
  // a real block and return; the expression-body lambda anchors only the value
  // expression with synthetic block and return nodes.
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.blocks().size() == 2);
    ZC_EXPECT(hir.returns().size() == 2);
    ZC_EXPECT(hir.expressions().size() == 1);
    ZC_EXPECT(hir.calls().size() == 1);
    ZC_EXPECT(hir.locals().size() == 0);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  expectLowered("fn entry() -> i32 { let f = fn() -> i32 { return 42; }; return f(); }\n"_zc);
  expectLowered("fn entry() -> i32 { let f = () -> i32 => 42; return f(); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ZeroArgumentCopiedClosureValueCallLowersToHirAndMir") {
  // RFC 0057 slice 2: a zero-capture, zero-parameter scalar-literal closure
  // reached through a whole-local copy chain lowers through the
  // closure-address indirect-call value path with an empty argument vector.
  // Both spellings publish HIR and MIR with zero diagnostics and zero
  // incidents; the indirect call carries no arguments.
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.closureAddresses().size() == 1);
    ZC_EXPECT(hir.indirectCalls().size() == 1);
    ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 0);
    ZC_EXPECT(hir.indirectCalls()[0].callee == hir.closureAddresses()[0].closure);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  expectLowered(
      "fn entry() -> i32 { let f = fn() -> i32 { return 42; }; "
      "let g = f; return g(); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = () -> i32 => 42; "
      "let g = f; return g(); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterParameterReferenceClosureValueCallLowersToHirAndMir") {
  // RFC 0059: a non-capturing three-parameter closure whose sole body value is
  // its third parameter, reached through a whole-local copy chain, lowers over
  // the closure-address indirect-call value path with a three-element argument
  // vector and one parameter reference. Both the expression-body paren-arrow
  // lambda and the block-body function-expression publish HIR and MIR with zero
  // diagnostics and zero incidents; the indirect call carries three arguments
  // and names the closure-address origin.
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.closureAddresses().size() == 1);
    ZC_EXPECT(hir.indirectCalls().size() == 1);
    ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 3);
    ZC_EXPECT(hir.indirectCalls()[0].callee == hir.closureAddresses()[0].closure);
    ZC_EXPECT(hir.parameterReferences().size() == 1);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => c; "
      "let g = f; return g(1, 2, 3); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return c; }; "
      "let g = f; return g(1, 2, 3); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterFlatBodyArmClosuresLowerToHirAndMir") {
  // RFC 0059: a non-capturing three-parameter closure whose sole body value is
  // one primitive unary over a declared parameter, one parameter-plus-literal
  // binary, or one two-identifier binary (the third parameter unused) lowers
  // end to end through a whole-local copy chain. Each indirect value call
  // carries three arguments and names the closure-address origin; the closure
  // publishes three parameters. HIR and MIR publish with zero diagnostics and
  // zero incidents in both spellings.
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.closureAddresses().size() == 1);
    ZC_EXPECT(hir.indirectCalls().size() == 1);
    ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 3);
    ZC_EXPECT(hir.indirectCalls()[0].callee == hir.closureAddresses()[0].closure);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Expression-body lambda spelling for each flat arm.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => -b; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => b + 1; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + b; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
  // Block-body function-expression spelling of the two-identifier arm.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a + b; }; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterNestedBodyArmClosuresLowerToHirAndMir") {
  // RFC 0059 milestone 3: a non-capturing three-parameter expression-body
  // lambda whose one-level nested arithmetic body combines all three declared
  // parameters, in both orientations, with repeated operands, and under a
  // non-associative subtraction. The inner binary lowers to a body temporary
  // and the outer binary combines it with the third parameter, so HIR
  // publishes two primitive binary operations and three parameter references
  // while the indirect value call carries three arguments. HIR and MIR publish
  // with zero diagnostics and zero incidents.
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.closureAddresses().size() == 1);
    ZC_EXPECT(hir.indirectCalls().size() == 1);
    ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 3);
    ZC_EXPECT(hir.indirectCalls()[0].callee == hir.closureAddresses()[0].closure);
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
    ZC_EXPECT(hir.parameterReferences().size() == 3);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Inner binary on the left: (a + b) + c.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + b + c; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Mirrored orientation: a + (b + c).
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + (b + c); "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Repeated inner operand reads one parameter local twice.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + a + c; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Left-associative subtraction must not be reassociated.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a - b - c; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterNestedBlockSpellingsLowerToHirAndMir") {
  // RFC 0059 D160: the one-level nested three-parameter arithmetic body now
  // lowers in both block spellings (block-body function expression and
  // block-body paren-arrow lambda) through a closure-local single-return block
  // probe, without widening the shared functionReturnShape classifier. The
  // inner binary lowers to a body temporary and the outer binary combines it
  // with the third parameter, so HIR publishes two primitive binary
  // operations and three parameter references while the indirect value call
  // carries three arguments. HIR and MIR publish with zero diagnostics and
  // zero incidents, including the mirrored orientation and subtraction order.
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.closureAddresses().size() == 1);
    ZC_EXPECT(hir.indirectCalls().size() == 1);
    ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 3);
    ZC_EXPECT(hir.indirectCalls()[0].callee == hir.closureAddresses()[0].closure);
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
    ZC_EXPECT(hir.parameterReferences().size() == 3);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Block-body function-expression spelling, inner on the left.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a + b + c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body function-expression spelling, mirrored orientation.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a + (b + c); }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body function-expression spelling, subtraction order.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a - b - c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body paren-arrow lambda spelling.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { return a + b + c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body paren-arrow lambda spelling, subtraction order.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { return a - b - c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterNestedBlockSpellingsKeepCapabilityDrain") {
  // RFC 0059 D160 admits only the one-level nested binary return through the
  // block spellings. The still-unsupported block boundaries keep one ZOM4099
  // capability diagnostic, publish no HIR module, and produce no incident: a
  // flat two-identifier block-body lambda return (no nested operand), a
  // depth-two block body with binary operands on both outer sides, and a
  // four-parameter block body over the parameter cap.
  const auto expectDrain = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              1);
    ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  };
  // Flat block-body lambda binary is not the nested family.
  expectDrain(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { return a + b; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Depth-two block function-expression fails the shared leaf-gate XOR test
  // because both outer operands are themselves binary.
  expectDrain(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return (a + b) + (a + 1); "
      "}; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Four-parameter block body exceeds the scalar parameter cap.
  expectDrain(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32, d: i32) -> i32 { return a + b + c + "
      "d; }; "
      "let g = f; return g(10, 20, 30, 40); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ParameterizedBlockBodyLambdaClosureKeepsCapabilityDrain") {
  // RFC 0057 slice 1b admits a parameterized expression-body paren-arrow
  // lambda whose sole expression is a parameter reference, but a block-body
  // paren-arrow lambda stays outside the admitted closure rail. It keeps the
  // per-definition capability drain (ZOM4099) and produces no incident.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (x: i32) -> i32 => { return x; }; "
      "return f(1); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.FlagOffCapturingClosureKeepsCapabilityDrain") {
  // RFC 0058 Part B1 default-off: without --experimental-captures a closure
  // reading an outer scalar keeps the ZOM4099 capability drain and produces no
  // incident, byte-identical to RFC 0057 slice 1.
  auto session = packageSession(
      "fn entry() -> i32 { let x: i32 = 42; let f = fn() -> i32 { return x; }; "
      "return f(); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.FlagOnSingleScalarCaptureLowersToHirAndMir") {
  // RFC 0058 Part B1 with --experimental-captures: one initialized Copy i32
  // local captured by a block-body zero-parameter function-expression closure
  // lowers end to end. The closure is a one-parameter function returning its
  // synthetic environment parameter; the caller has one literal-initialized
  // local and passes it as the call's single implicit argument.
  auto session = packageSession(
      "fn entry() -> i32 { let x: i32 = 42; let f = fn() -> i32 { return x; }; "
      "return f(); }\n"_zc,
      zc::StringPtr{}, true, true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  // Only the caller allocates a local (the captured x); the closure alias stays
  // slotless and the closure body uses its synthetic parameter.
  ZC_EXPECT(hir.locals().size() == 1);
  ZC_EXPECT(hir.calls().size() == 1);
  ZC_EXPECT(hir.calls()[0].arguments.size() == 1);
  // The closure carries exactly one synthetic parameter; entry carries none.
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.FlagOnRejectedCaptureShapesKeepCapabilityDrain") {
  // RFC 0058 Part B1/B2 negatives even with the gate on: a captured parameter,
  // an explicit by-value `use []` clause, three captured locals, a binary
  // operand that is not captured (a literal leaf), and a two-capture source
  // whose binary return mixes a third local all keep ZOM4099 with zero
  // incidents.
  const auto drains = [](zc::StringPtr source) {
    auto session = packageSession(source, zc::StringPtr{}, true, true);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              1);
    ZC_EXPECT(session->getIncidents().empty());
  };
  drains("fn entry(n: i32) -> i32 { let f = fn() -> i32 { return n; }; return f(); }\n"_zc);
  drains(
      "fn entry() -> i32 { let x: i32 = 42; "
      "let f = fn() use [x] -> i32 { return x; }; return f(); }\n"_zc);
  drains(
      "fn entry() -> i32 { let a: i32 = 1; let b: i32 = 2; let c: i32 = 3; "
      "let f = fn() -> i32 { return a + b + c; }; return f(); }\n"_zc);
  // An arithmetic leaf that is not a captured identifier (a scalar literal):
  // the two-capture body classifier admits only two captured identifier
  // leaves, so the closure keeps the capability drain.
  drains(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a + 1; }; return f(); }\n"_zc);
  // The scope declares two candidate locals while the binary body names only
  // one of them: the checker publishes exactly the one body-derived capture
  // and the HIR caller shape requires every leading local to be captured, so
  // the dead-local caller keeps the capability drain. Widening the caller to
  // carry an uncaptured leading local is outside the B2 slice.
  drains(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; let c: i32 = 3; "
      "let f = fn() -> i32 { return a + c; }; return f(); }\n"_zc);
  // Same boundary for the bare-return body with a second uncaptured local in
  // scope: one body-derived capture, two leading locals, ZOM4099 with zero
  // incidents.
  drains(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a; }; return f(); }\n"_zc);
  // Flag off: the admitted two-capture source keeps the byte-identical
  // ZOM4099 drain with zero incidents.
  {
    auto session = packageSession(
        "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
        "let f = fn() -> i32 { return a + b; }; return f(); }\n"_zc,
        zc::StringPtr{}, true, false);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              1);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.FlagOnTwoScalarCaptureLowersToHirAndMir") {
  // RFC 0058 Part B2 with --experimental-captures: two initialized Copy i32
  // locals captured by a block-body zero-parameter function-expression
  // closure lower end to end. The closure is a two-parameter function whose
  // body returns one integer arithmetic binary over its synthetic environment
  // parameters; the caller has two literal-initialized locals and passes them
  // as the call's two implicit arguments in owner-local declaration order.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a + b; }; return f(); }\n"_zc,
      zc::StringPtr{}, true, true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  // The two captured locals; the closure alias stays slotless.
  ZC_EXPECT(hir.locals().size() == 2);
  ZC_EXPECT(hir.calls().size() == 1);
  // The single call carries the two implicit by-value arguments.
  ZC_EXPECT(hir.calls()[0].arguments.size() == 2);
  ZC_EXPECT(hir.calls()[0].arguments[0].local == hir::HirLocalId::fromOrdinal(1));
  ZC_EXPECT(hir.calls()[0].arguments[1].local == hir::HirLocalId::fromOrdinal(2));
  // The closure carries exactly two synthetic parameters; entry carries
  // none.
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.SingleParameterNonCapturingClosureLowersToHirAndMir") {
  // RFC 0057 slice 1b: a non-capturing block-body function-expression closure
  // with one ordinary integer value parameter lowers end to end. The closure
  // is a one-parameter function whose sole statement returns that parameter;
  // the caller's direct call carries the literal argument. The closure
  // parameter rides the owner-local CallableParameter rail.
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(n: i32) -> i32 { return n; }; "
      "return f(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  // Exactly one HIR function carries a parameter: the closure, with one.
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 1);
  // The single call carries the explicit literal argument.
  ZC_EXPECT(hir.calls().size() == 1);
  ZC_EXPECT(hir.calls()[0].arguments.size() == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterNonCapturingClosureLowersToHirAndMir") {
  // RFC 0057 slice 1b: a non-capturing block-body function-expression closure
  // with two ordinary integer value parameters lowers end to end. The closure
  // is a two-parameter function whose sole statement returns its first
  // parameter; the caller's direct call carries the two literal arguments.
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { return a; }; "
      "return f(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  // Exactly one HIR function carries a parameter: the closure, with two.
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  // The single call carries the two explicit literal arguments.
  ZC_EXPECT(hir.calls().size() == 1);
  ZC_EXPECT(hir.calls()[0].arguments.size() == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OverThreeParameterClosureKeepsCapabilityDrain") {
  // RFC 0059 boundary: the scalar call ladder admits at most three ordinary
  // closure parameters for the bare parameter-reference arm. A four-parameter
  // closure type-checks (zero ZOM4009) but keeps the HIR capability drain at
  // the parameter-count gate, with zero published HIR modules and zero
  // incidents. Separately, a one-parameter block-body paren-arrow lambda keeps
  // the drain because only the expression-body paren-arrow spelling is admitted
  // for that body form; that spelling restriction is independent of arity.
  const auto drains = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeCheckerTypeMismatch) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              1);
    ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  };
  drains(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32, d: i32) -> i32 => d; "
      "return f(1, 2, 3, 4); }\n"_zc);
  drains(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => { return n; }; "
      "return f(42); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ExpressionBodyLambdaParameterLowersToHirAndMir") {
  // RFC 0057 slice 1b: an expression-body paren-arrow lambda with one ordinary
  // integer value parameter whose sole expression names that parameter lowers
  // end to end to the one-parameter parameter-reference-return HIR function;
  // the lambda anchors no source block or return.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => n; "
      "return f(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_EXPECT(hir.calls().size() == 1);
  ZC_EXPECT(hir.calls()[0].arguments.size() == 1);
  // A one-parameter binary that names the sole parameter twice (`x + x`) is
  // now admitted as a repeated-operand closure; see the dedicated
  // OneParameterRepeatedOperandClosureLowersToHirAndMir test for its HIR/MIR
  // shape and native lowering.
}

ZC_TEST("CompilerSessionTest.TwoParameterExpressionBodyCopiedLambdaLowersToHirAndMir") {
  // RFC 0057 slice 1b value carrier: a two-parameter expression-body
  // paren-arrow lambda whose sole expression names its first parameter,
  // reached through a whole-local copy chain, lowers through the
  // closure-address/indirect-call value path with two literal arguments.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a; "
      "let g = f; return g(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.calls().size() == 0);
  ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 2);
  ZC_EXPECT(hir.indirectCalls()[0].callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.CopiedClosureValueCallLowersToHirAndMir") {
  // RFC 0057 slice 1b value carrier: calling a closure value reached through a
  // whole-local copy chain (`let g = f; g(42)`) resolves to the closure
  // definition in the body checker and lowers through the HIR closure-address/
  // indirect-call value path into the MIR code-pointer carrier. The body
  // publishes HIR and MIR with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(n: i32) -> i32 { return n; }; "
      "let g = f; return g(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  // The value path pools one closure address and one indirect call.
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.calls().size() == 0);
  // The indirect call carries the explicit literal argument and targets the
  // closure named by the closure-address record.
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 1);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  // The entry owns two pointer-chain locals and the closure owns one parameter.
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterCopiedClosureValueCallLowersToHirAndMir") {
  // RFC 0057 slice 1b value carrier: a two-argument closure value reached
  // through a whole-local copy chain (`let g = f; g(40, 2)`) lowers through
  // the HIR closure-address/indirect-call value path and the MIR
  // code-pointer carrier. The body publishes HIR and MIR with zero
  // diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { return a; }; "
      "let g = f; return g(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.calls().size() == 0);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterArithmeticExpressionBodyClosureLowersToHirAndMir") {
  // RFC 0057 slice 2: a non-capturing two-parameter expression-body lambda
  // whose body is one arithmetic operation over both declared parameters
  // (`(a, b) -> i32 => a + b`), reached through a whole-local copy chain
  // (`let g = f; g(40, 2)`). The closure function carries the two published
  // parameters and its body is one primitive binary; the indirect call passes
  // the two source literal arguments. HIR and MIR publish with zero
  // diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a + b; "
      "let g = f; return g(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].value != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterNestedBinaryExpressionClosureLowersToHirAndMir") {
  // RFC 0057 slice 2 nested (expression body): a non-capturing two-parameter
  // expression-body lambda whose body is an outer arithmetic binary with a
  // one-level nested binary over both parameters as one operand and a literal
  // as the other (`(a, b) -> i32 => (a + b) + 1`), reached through a
  // whole-local copy chain. The inner binary lowers to a body temporary and the
  // outer binary combines that temporary with the literal, so HIR publishes
  // two primitive binary operations while MIR keeps the two parameters, a
  // temporary, and the result local. HIR and MIR publish with zero diagnostics.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => (a + b) + 1; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterNestedBinaryInnerOnRightClosureLowersToHirAndMir") {
  // RFC 0057 slice 2 nested mirror: the one-level nested binary over both
  // parameters is the outer RIGHT operand with the integer literal on the left
  // (`(a, b) -> i32 => 1 + (a + b)`), reached through a whole-local copy chain.
  // The HIR stride swaps the F+2/F+3 literal and nested-binary positions while
  // the inner parameter references stay at F+6/F+7; the MIR and LIR layers are
  // operand-order independent, so this publishes with zero diagnostics and zero
  // incidents just like the inner-on-left form.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => 1 + (a + b); "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterSequentialLocalBlockClosureLowersToHirAndMir") {
  // RFC 0057 slice 2 sequential-local target: a non-capturing two-parameter
  // block-body function-expression closure whose leading let binding computes
  // one arithmetic binary over both declared parameters and whose trailing
  // return combines that local with an integer literal
  // (`fn(a, b) { let t = a + b; return t + 1; }`), reached through a
  // whole-local copy chain. The closure emits a SequentialLocalReturn shape
  // (one PrimitiveBinary binding plus a local-plus-literal return binary) and
  // publishes HIR and MIR with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { "
      "let t = a + b; return t + 1; }; let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.ThreeParameterSequentialLocalBlockClosuresLowerToHirAndMir") {
  // RFC 0059 D176: a non-capturing three-parameter sequential-local closure with
  // one let binding over two parameters and a trailing return over that local
  // and either the third parameter or an integer literal, in both the
  // block-body function-expression and block-body paren-arrow lambda spellings.
  // Each lowers through a whole-local copy chain and publishes HIR and MIR with
  // zero diagnostics and zero incidents, including the subtraction ordering and
  // the reversed operand orientation.
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.closureAddresses().size() == 1);
    ZC_EXPECT(hir.indirectCalls().size() == 1);
    ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 3);
    ZC_EXPECT(hir.indirectCalls()[0].callee == hir.closureAddresses()[0].closure);
    // One binding binary and one trailing return binary, plus the local binding.
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Block-body function-expression, parameter and literal returns.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; return t + c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; return t + 1; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a - b; return t - c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; return c + t; }; let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body paren-arrow lambda spelling.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; return t + c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; return t + 1; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a - b; return t - c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; return c + t; }; let g = f; return g(10, 20, 30); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterSequentialLocalBlockLambdaThreeStatementKeepsDrain") {
  // RFC 0059 D191 boundary: the generalized sequential rail admits primitive
  // binary bindings, but the second binding here is a plain identifier copy
  // (`let u = t;`) whose initializer is not a BinaryExpr, so the probe does not
  // match. The closure keeps one ZOM4099, publishes no HIR module, and produces
  // no incident.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; let u = t; return u + c; }; let g = f; return g(10, 20, 30); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.GeneralSequentialLocalBlockClosuresLowerToHirAndMir") {
  // RFC 0059 D191: the sequential-local block rail generalizes from one leading
  // binding to a sequence of primitive-binary let bindings whose identifier
  // operands resolve to declared parameters or earlier locals, followed by a
  // binary return over one local and a literal or parameter. Three- and
  // four-statement bodies lower in both block spellings, including a local
  // dependency chain and a binding whose operand order is not the canonical
  // parameter order, all through a whole-local copy chain with zero diagnostics
  // and zero incidents.
  const auto expectLowered = [](zc::StringPtr source, size_t bindingCount) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.closureAddresses().size() == 1);
    ZC_EXPECT(hir.indirectCalls().size() == 1);
    ZC_EXPECT(hir.indirectCalls()[0].arguments.size() == 3);
    // One primitive binary per binding plus the trailing return binary.
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == bindingCount + 1);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Three statements, two bindings, local chain in the function-expression
  // spelling (`t` feeds `u`).
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; let u = t + c; return u + 1; }; let g = f; "
      "return g(10, 20, 30); }\n"_zc,
      2);
  // Three statements in the block-body lambda spelling.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; let u = t + c; return u + 1; }; let g = f; "
      "return g(10, 20, 30); }\n"_zc,
      2);
  // Four statements, three bindings, with an earlier local reused twice and a
  // non-canonical operand order in the first binding.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = b + a; let u = c + t; let v = u + a; return v + 1; }; let g = f; "
      "return g(10, 20, 30); }\n"_zc,
      3);
}

ZC_TEST("CompilerSessionTest.GeneralSequentialBlockOuterLocalOperandKeepsDrain") {
  // RFC 0059 D191 boundary: a binding operand may name an earlier same-block
  // local or a declared closure parameter, never a local of the enclosing
  // function. An outer-local identifier passes the binder but fails the
  // owner-local parameter resolution, so the closure keeps one ZOM4099,
  // publishes no HIR module, and produces no incident.
  auto session = packageSession(
      "fn entry() -> i32 { let outer = 5; let f = fn (a: i32, b: i32) -> i32 { "
      "let t = outer + a; return t + 1; }; let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.ThreeStatementSequentialBlockClosureKeepsCapabilityDrain") {
  // RFC 0059 D191 boundary: the generalized rail admits primitive-binary
  // bindings, but the second binding here is a plain identifier copy
  // (`let u = t;`) and therefore fails the binary-initializer probe. The block
  // keeps the per-definition ZOM4099 capability drain (no HIR module, zero
  // incidents).
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { "
      "let t = a + b; let u = t; return u + 1; }; let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.TwoParameterRepeatedOperandClosureLowersToHirAndMir") {
  // RFC 0057 slice 2 repeated-operand arithmetic: a non-capturing two-parameter
  // closure whose binary names the same declared parameter on both sides
  // (`(a, b) -> i32 => a + a`), reached through a whole-local copy chain. The
  // two HIR parameter references carry the same content-addressed key; MIR
  // lowers both to a place-use of the one parameter local, so the arithmetic
  // rvalue simply reads that local twice. HIR and MIR publish with zero
  // diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a + a; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 2);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == hir.parameterReferences()[1].parameter);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterRepeatedOperandComparisonClosureLowersToHirAndMir") {
  // RFC 0057 slice 2 repeated-operand relational: a non-capturing two-parameter
  // closure whose comparison names the same parameter on both sides
  // (`(a, b) -> bool => a < a`). The two HIR parameter references share one key
  // and the comparison reads that parameter twice, evaluating to false. HIR and
  // MIR publish with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> bool { let f = (a: i32, b: i32) -> bool => a < a; "
      "let g = f; return g(20, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 2);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == hir.parameterReferences()[1].parameter);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterRepeatedOperandClosureLowersToHirAndMir") {
  // RFC 0057 slice 2 one-parameter repeated-operand: a non-capturing
  // one-parameter closure whose binary names its sole declared parameter twice
  // (`(n) -> i32 => n + n`), reached through a whole-local copy chain. Both HIR
  // parameter references carry the single published key and MIR reads that one
  // parameter local twice. HIR and MIR publish with zero diagnostics and zero
  // incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => n + n; "
      "let g = f; return g(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 2);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == hir.parameterReferences()[1].parameter);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterComparisonClosureLowersToHirAndMir") {
  // RFC 0057 slice 2: a non-capturing two-parameter closure whose body is one
  // relational comparison over both declared i32 parameters, yielding bool
  // (`(a, b) -> bool => a < b`), reached through a whole-local copy chain
  // (`let g = f; g(1, 2)`). The closure carries the two i32 parameters while
  // its result type is bool; the indirect call passes two literal arguments.
  // HIR and MIR publish with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> bool { let f = (a: i32, b: i32) -> bool => a < b; "
      "let g = f; return g(1, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& comparison = hir.primitiveBinaryOperations()[0];
  ZC_EXPECT(comparison.operandType != comparison.type);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].value != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.CapturedCopiedClosureValueCallLowersToHirAndMir") {
  // RFC 0057 slice 2 captured-value edge (flagged): a one-capture closure
  // value reached through a whole-local copy chain (`let g = f; g()`) lowers
  // through the HIR closure-address/indirect-call value path, passing the
  // captured scalar caller local as the closure's synthetic by-value
  // environment argument. The body publishes HIR and MIR with zero
  // diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let x: i32 = 42; let f = fn() -> i32 { return x; }; "
      "let g = f; return g(); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  // The value path pools one closure address and one indirect call.
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.calls().size() == 0);
  // The source call is argument-free; the indirect call carries the one
  // captured local as its environment argument and targets the closure named
  // by the closure-address record.
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 1);
  ZC_EXPECT(indirectCall.arguments[0].local != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  // The entry owns the captured local and the two pointer-chain slots; the
  // closure owns the one synthetic environment parameter.
  ZC_EXPECT(hir.locals().size() == 3);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.CapturedCopiedClosureValueCallWithoutFlagKeepsDrain") {
  // The captured copied-value edge is a flagged experiment: without
  // --experimental-captures the closure reads an outer local, so the body
  // checker drains it with the capability diagnostic and no HIR publishes.
  auto session = packageSession(
      "fn entry() -> i32 { let x: i32 = 42; let f = fn() -> i32 { return x; }; "
      "let g = f; return g(); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.TwoCapturedCopiedClosureValueCallLowersToHirAndMir") {
  // RFC 0057 slice 2 captured-value edge: two Copy scalar captures read by a
  // closure whose body is one primitive arithmetic operation, reached through
  // a whole-local copy chain. The indirect call carries both captured locals
  // as implicit environment arguments and the closure function has two
  // synthetic parameters plus a primitive binary value.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = fn() -> i32 { return a + b; }; let g = f; return g(); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.MixedCapturedParameterCopiedClosureValueCallLowersToHirAndMir") {
  // RFC 0057 slice 2 mixed form (flagged): a closure with one declared Copy
  // scalar parameter that also captures one Copy scalar by value, whose body
  // is one primitive arithmetic operation over the parameter and the captured
  // slot, reached through a whole-local copy chain (`let g = f; g(2)`). The
  // indirect call passes the declared source literal first (its parameter key
  // keeps the published ordinary position zero) followed by the captured local
  // as the synthetic by-value environment argument; the closure function
  // carries the declared parameter followed by the environment parameter. The
  // body publishes HIR and MIR with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 40; "
      "let f = fn(n: i32) -> i32 { return n + a; }; "
      "let g = f; return g(2); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  // Declared-first ABI: the source literal argument keeps ordinary position
  // zero, the captured local environment argument follows.
  ZC_EXPECT(indirectCall.arguments[0].local == zc::none);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].local != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].value == zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.MixedCapturedParameterDirectClosureCallLowersToHirAndMir") {
  // RFC 0057 slice 2 mixed form reached directly on the origin closure binding
  // (`return f(2)`) with no whole-local copy chain. The origin itself holds the
  // closure address, so the caller captured-value rail resolves the closure
  // signature from the origin and emits the same declared-first two-argument
  // indirect call: the source literal keeps ordinary position zero and the
  // captured local follows as the synthetic by-value environment argument. The
  // closure function still carries the declared parameter then the environment
  // parameter. HIR and MIR publish with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 40; "
      "let f = fn(n: i32) -> i32 { return n + a; }; "
      "return f(2); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  // Declared-first ABI with no copy chain: literal argument first, captured
  // local environment argument second.
  ZC_EXPECT(indirectCall.arguments[0].local == zc::none);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].local != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].value == zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.CapturedLocalPlusLiteralArithmeticClosureLowersToHirAndMir") {
  // RFC 0057 slice 2 capture-plus-literal form (flagged): a zero-parameter
  // closure that captures one Copy scalar by value and returns one arithmetic
  // operation over the captured slot and an integer literal
  // (`return a + 1;`), reached through a whole-local copy chain (`let g = f;
  // g()`). The caller passes no declared argument and the captured local is
  // the sole synthetic by-value environment argument; the closure function
  // carries one environment parameter and its body binary combines that
  // parameter with a constant literal operand. The body publishes HIR and MIR
  // with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 41; "
      "let f = fn() -> i32 { return a + 1; }; "
      "let g = f; return g(); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  // No declared source argument; the single captured local is the by-value
  // environment argument.
  ZC_EXPECT(indirectCall.arguments.size() == 1);
  ZC_EXPECT(indirectCall.arguments[0].local != zc::none);
  ZC_EXPECT(indirectCall.arguments[0].value == zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  // The entry has no parameters and the closure carries its one environment
  // parameter.
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.CapturedExpressionBodyLambdaLowersToHirAndMir") {
  // RFC 0057 slice 2 expr-body form (flagged): a zero-parameter paren-arrow
  // lambda with no block or return that captures one Copy scalar by value and
  // yields the captured slot directly (`() -> i32 => a`), reached through a
  // whole-local copy chain (`let g = f; g()`). The caller passes no declared
  // argument and the captured local is the sole synthetic by-value
  // environment argument; the closure function carries one environment
  // parameter and returns it with no body binary. HIR and MIR publish with
  // zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 42; "
      "let f = () -> i32 => a; let g = f; return g(); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  // An identity expr body has no primitive binary operation.
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 0);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 1);
  ZC_EXPECT(indirectCall.arguments[0].local != zc::none);
  ZC_EXPECT(indirectCall.arguments[0].value == zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  // The entry has no parameters and the lambda carries its one environment
  // parameter.
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoCapturedExpressionBodyLambdaLowersToHirAndMir") {
  // RFC 0057 slice 2 expr-body two-capture arithmetic form (flagged): a
  // zero-parameter paren-arrow lambda with no block or return that combines
  // two Copy scalar captures by value in one arithmetic expression body
  // (`() -> i32 => a + b`), reached through a whole-local copy chain
  // (`let g = f; g()`). The caller passes no declared argument and the two
  // captured locals are the by-value environment arguments; the closure
  // function carries two environment parameters and its body is one
  // primitive binary. HIR and MIR publish with zero diagnostics and zero
  // incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 40; let b: i32 = 2; "
      "let f = () -> i32 => a + b; let g = f; return g(); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.arguments[0].local != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].local != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  // The entry has no parameters and the lambda carries two environment
  // parameters.
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.MixedCapturedParameterExpressionBodyLambdaLowersToHirAndMir") {
  // RFC 0057 slice 2 expr-body mixed form (flagged): a one-parameter
  // paren-arrow lambda with no block or return whose sole expression combines
  // its declared by-value i32 parameter with one Copy capture
  // (`(n) -> i32 => n + a`), reached through a whole-local copy chain
  // (`let g = f; g(2)`). Declared-first ABI: the one source literal argument
  // (parameter key, ordinary zero) precedes the captured-local by-value
  // environment argument (ordinary one); the closure function carries both.
  // HIR and MIR publish with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 40; "
      "let f = (n: i32) -> i32 => n + a; let g = f; return g(2); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  // Declared literal argument first, captured local environment second.
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.arguments[0].local == zc::none);
  ZC_EXPECT(indirectCall.arguments[1].local != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].value == zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  // One declared parameter plus one environment parameter on the closure.
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.CapturedLiteralArithmeticExpressionBodyLambdaLowersToHirAndMir") {
  // RFC 0057 slice 2 expr-body capture-plus-literal form (flagged): a
  // zero-parameter paren-arrow lambda with no block or return combining one
  // Copy capture with an integer literal in one arithmetic expression body
  // (`() -> i32 => a + 1`), reached through a whole-local copy chain
  // (`let g = f; g()`). The call passes only the single captured local as the
  // by-value environment argument; the literal folds to a constant inside the
  // closure body. HIR and MIR publish with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let a: i32 = 41; "
      "let f = () -> i32 => a + 1; let g = f; return g(); }\n"_zc,
      {}, true, /*experimentalCaptures=*/true);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 1);
  ZC_EXPECT(indirectCall.arguments[0].local != zc::none);
  ZC_EXPECT(indirectCall.arguments[0].value == zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  // One environment parameter on the lambda.
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterLiteralArithmeticClosureLowersToHirAndMir") {
  // RFC 0057 slice 2: a non-capturing one-parameter closure whose body is one
  // integer arithmetic operation over its declared parameter and an integer
  // literal (`(n) -> i32 => n + 1`), reached through a whole-local copy chain
  // (`let g = f; g(41)`). The closure function carries one published parameter;
  // its body is one parameter-reference arm plus one constant arm; the call
  // passes one source literal argument. HIR and MIR publish with zero
  // diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => n + 1; "
      "let g = f; return g(41); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 1);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterUnusedSecondLiteralArithmeticClosureLowersToHirAndMir") {
  // A non-capturing two-parameter closure whose body is one integer arithmetic
  // binary over the parameter at ordinary position zero and an integer literal
  // (`(a, b) -> i32 => a + 1`), reached through a whole-local copy chain
  // (`let g = f; g(20, 21)`). The second declared parameter is unused, so the
  // closure function still publishes two parameters but only one
  // parameter-reference arm plus one constant arm, and the indirect call
  // passes two source literal arguments. HIR and MIR publish with zero
  // diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a + 1; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_EXPECT(hir.parameterReferences().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].value != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterSecondPositionLiteralArithmeticClosureLowersToHirAndMir") {
  // A non-capturing two-parameter closure whose parameter-plus-literal body
  // names the parameter at ordinary position one (`(a, b) -> i32 => b + 1`),
  // with the first declared parameter unused, reached through a whole-local
  // copy chain (`let g = f; g(20, 21)`). The single parameter reference must
  // reconcile to the second published parameter key, not the first; the
  // indirect call still passes two source literal arguments. HIR and MIR
  // publish with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => b + 1; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 1);
  const hir::HirFunctionDeclaration* closureFunction = nullptr;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 2) { closureFunction = &function; }
  }
  ZC_REQUIRE(closureFunction != nullptr);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == closureFunction->parameters[1].key);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterUnaryClosureLowersToHirAndMir") {
  // RFC 0057 slice 2: a non-capturing one-parameter closure whose body is one
  // unary operation over its declared parameter (`(n) -> i32 => -n`), reached
  // through a whole-local copy chain (`let g = f; g(5)`). The unary spelling
  // desugars to a flat parameter-plus-synthetic-constant binary (0 - n), so the
  // closure function still carries one published parameter and one primitive
  // binary with one parameter-reference arm and one constant arm. HIR and MIR
  // publish with zero diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => -n; "
      "let g = f; return g(5); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 1);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterUnusedSecondUnaryClosureLowersToHirAndMir") {
  // A non-capturing two-parameter closure whose body is one integer unary
  // operation over the position-zero parameter (`(a, b) -> i32 => -a`), with
  // the second declared parameter unused, reached through a whole-local copy
  // chain (`let g = f; g(20, 21)`). The unary desugars to a
  // parameter-plus-synthetic-constant binary, so the closure publishes two
  // parameters but only one parameter-reference arm, and the indirect call
  // passes two source literal arguments. HIR and MIR publish with zero
  // diagnostics and zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => -a; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_EXPECT(hir.parameterReferences().size() == 1);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.arguments[0].value != zc::none);
  ZC_EXPECT(indirectCall.arguments[1].value != zc::none);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterSecondPositionUnaryClosureLowersToHirAndMir") {
  // A non-capturing two-parameter closure whose unary body names the parameter
  // at ordinary position one (`(a, b) -> i32 => -b`), with the first declared
  // parameter unused, reached through a whole-local copy chain
  // (`let g = f; g(20, 21)`). The single parameter reference must reconcile to
  // the second published parameter key, and the indirect call still passes two
  // source literal arguments. HIR and MIR publish with zero diagnostics and
  // zero incidents.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => -b; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.closureAddresses().size() == 1);
  ZC_EXPECT(hir.indirectCalls().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 1);
  const hir::HirFunctionDeclaration* closureFunction = nullptr;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 2) { closureFunction = &function; }
  }
  ZC_REQUIRE(closureFunction != nullptr);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == closureFunction->parameters[1].key);
  const auto& indirectCall = hir.indirectCalls()[0];
  ZC_EXPECT(indirectCall.arguments.size() == 2);
  ZC_EXPECT(indirectCall.callee == hir.closureAddresses()[0].closure);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterBitNotUnaryClosureLowersToHirAndMir") {
  // RFC 0057 slice 2: a non-capturing one-parameter closure whose body is one
  // bitwise-not unary over its declared parameter (`(n) -> i32 => ~n`), reached
  // through a whole-local copy chain. The unary desugars to n ^ -1, exercising
  // the BitXor arithmetic operator distinct from the Add/Sub of the other
  // integer unary spellings. HIR and MIR publish with zero diagnostics.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => ~n; "
      "let g = f; return g(0); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations()[0].isUnaryDesugar);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterLogicalNotClosureKeepsCapabilityDrain") {
  // RFC 0057 slice 2 boundary: logical-not is the sole boolean unary operator
  // and bool-typed closures stay on the separate bool carrier wall, so
  // `(b) -> bool => !b` keeps the ZOM4099 capability drain with no HIR module
  // and zero incidents rather than entering the integer unary slice.
  auto session = packageSession(
      "fn entry() -> bool { let f = (b: bool) -> bool => !b; "
      "let g = f; return g(true); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.ReferenceParameterClosureKeepsCheckerCapabilityDrain") {
  // RFC 0057 slice 1b boundary: a reference-typed closure parameter needs the
  // reference-call ABI of a later slice. The closure publishes no signature,
  // so the body checker drains it at the closure literal as an ordinary
  // capability rejection (no HIR failure group, zero incidents).
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(n: &i32) -> i32 { return *n; }; "
      "return f(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.NonIntegerScalarClosureParameterKeepsCheckerCapabilityDrain") {
  // RFC 0057 slice 1b boundary: the slice rides the integer scalar call
  // ladder, so a float closure parameter has no carrier yet. The closure
  // publishes no signature and the body checker drains it at the closure
  // literal with zero type errors, zero HIR modules, and zero incidents.
  auto session = packageSession(
      "fn entry() -> f32 { let f = fn(n: f32) -> f32 { return n; }; "
      "return f(1.0); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeCheckerTypeMismatch) == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
  ZC_EXPECT(session->getVerifiedHirModules().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.PublishesGenericDirectBorrowSignature") {
  auto session = packageSession("fn borrow<T>(value: &T) -> &T { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto facts = session->getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() == 1);
  ZC_REQUIRE(facts[0].signatures().size() == 1);
  const auto& payload = facts[0].signatures()[0].payload.variant();
  ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
  ZC_EXPECT(payload.get<checker::signature::CallableSignature>().genericParameters.size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesGenericMutableBorrowSignature") {
  auto session = packageSession("fn borrow<T>(value: &mut T) -> &mut T { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto facts = session->getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() == 1);
  ZC_REQUIRE(facts[0].signatures().size() == 1);
  const auto& payload = facts[0].signatures()[0].payload.variant();
  ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
  const auto& callable = payload.get<checker::signature::CallableSignature>();
  ZC_REQUIRE(callable.parameters.size() == 1);
  ZC_EXPECT(callable.parameters[0].mode == checker::signature::ParameterMode::MutableReference);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesSharedParameterReborrow") {
  auto session = packageSession("fn reborrow(value: &i32) -> &i32 { return &*value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_REQUIRE(hir.parameterReborrows().size() == 1);
  const auto& mir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(mir.functions().size() == 1);
  const auto& function = mir.functions()[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 2);
  ZC_REQUIRE(function.blocks[0].statements[1].kind() == mir::MirStatementKind::BorrowCreation);
  const auto& borrow = function.blocks[0].statements[1].borrowCreationValue();
  ZC_EXPECT(borrow.kind == mir::MirBorrowKind::Shared);
  ZC_REQUIRE(borrow.source.projections().size() == 1);
  ZC_EXPECT(borrow.source.projections()[0].kind() == mir::MirProjectionKind::Dereference);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  const auto& inputs = checkedMir[0].facts();
  const auto& movePaths = inputs.movePaths();
  const auto& initialization = inputs.initialization();
  const auto& loans = inputs.loans();
  const auto& references = inputs.references();
  const auto& regions = inputs.regions();
  const auto& states = inputs.states();
  ZC_EXPECT(inputs.builtRevision().digest() == mir.revision().digest());
  ZC_EXPECT(inputs.overlayRevision() == checkedMir[0].eventOverlay().revision());
  ZC_EXPECT(inputs.borrowEvidenceRevision().digest() == mir.borrowEvidenceRevision().digest());
  ZC_REQUIRE(loans.loans().size() == 1);
  const auto& loan = loans.loans()[0];
  ZC_EXPECT(loan.owner == function.owner);
  ZC_EXPECT(loan.issue.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.issue.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.issue.operandOrdinal == 1);
  ZC_EXPECT(loan.commit.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.commit.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.commit.operandOrdinal == 2);
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Shared);
  ZC_EXPECT(loan.activeFrom.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(loan.activeFrom.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(loan.source.place.local() == borrow.source.local());
  ZC_EXPECT(loan.destination.place.local() == borrow.destination.local());
  ZC_REQUIRE(references.definitions().size() == 1);
  const auto& reference = references.definitions()[0];
  ZC_EXPECT(reference.owner == function.owner);
  ZC_EXPECT(reference.introduction.operandOrdinal == 2);
  ZC_EXPECT(reference.loan.operandOrdinal == 1);
  ZC_EXPECT(reference.origin.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(reference.origin.entry.operandOrdinal == 0);
  ZC_EXPECT(reference.origin.activation.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.origin.activation.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == borrow.source.local());
  ZC_REQUIRE(reference.origin.referent.place.projections().size() == 1);
  ZC_EXPECT(reference.origin.referent.place.projections()[0].kind() ==
            mir::MirProjectionKind::Dereference);
  ZC_EXPECT(reference.returned.location.point.kind() == ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.returned.operandOrdinal == 0);
  ZC_EXPECT(reference.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(reference.livePoints.afterCommit.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterCommit.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::AfterStatement);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.livePoints.beforeReturn.kind() == ownership::facts::PointKind::BeforeEvent);
  ZC_EXPECT(reference.livePoints.beforeReturn.beforeEventValue().event.operandOrdinal == 0);
  ZC_EXPECT(reference.livePoints.afterReturn.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterReturn.afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(regions.regions().size() == 1);
  const auto& region = regions.regions()[0];
  ZC_EXPECT(region.owner == function.owner);
  ZC_EXPECT(region.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(region.entry.operandOrdinal == 0);
  ZC_EXPECT(region.loan.operandOrdinal == 1);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_REQUIRE(region.members.size() == 6);
  ZC_EXPECT(region.members[0].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[0].afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(region.members[5].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[5].afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(states.states().size() == 5);
  const auto& referenceState = states.states()[0];
  ZC_EXPECT(referenceState.owner == function.owner);
  ZC_EXPECT(referenceState.loan.operandOrdinal == 1);
  ZC_EXPECT(referenceState.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter ==
            0);
  ZC_EXPECT(referenceState.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(referenceState.point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(referenceState.point.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(states.states()[4].point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(states.states()[4].point.afterEventValue().event.operandOrdinal == 0);

  ZC_REQUIRE(movePaths.functions().size() == 1);
  bool foundDerefPath = false;
  for (const auto& path : movePaths.functions()[0].facts) {
    if (path.key.place.local() != borrow.source.local() ||
        path.key.place.projections().size() != 1 ||
        path.key.place.projections()[0].kind() != mir::MirProjectionKind::Dereference) {
      continue;
    }
    ZC_REQUIRE(path.parent != zc::none);
    ZC_IF_SOME(parent, path.parent) {
      ZC_EXPECT(parent.place.local() == borrow.source.local());
      ZC_EXPECT(parent.place.projections().size() == 0);
    }
    foundDerefPath = true;
  }
  ZC_EXPECT(foundDerefPath);

  ZC_REQUIRE(initialization.functions().size() == 1);
  bool foundInitializedBorrowTemporary = false;
  for (const auto& fact : initialization.functions()[0].facts) {
    if (fact.point.kind() != ownership::MirPointKind::AfterStatement ||
        fact.point.afterStatementValue().ordinal != 1 ||
        fact.key.place.local() != borrow.destination.local() ||
        fact.key.place.projections().size() != 0) {
      continue;
    }
    ZC_EXPECT(fact.state == ownership::facts::InitializationState::initialized());
    foundInitializedBorrowTemporary = true;
  }
  ZC_EXPECT(foundInitializedBorrowTemporary);
}

ZC_TEST("CompilerSessionTest.PublishesMutableParameterReborrow") {
  auto session =
      packageSession("fn reborrow(value: &mut i32) -> &mut i32 { return &mut *value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& reborrows = session->getVerifiedHirModules()[0].parameterReborrows();
  ZC_REQUIRE(reborrows.size() == 1);
  ZC_EXPECT(reborrows[0].mutability == type::semantic::Mutability::Mutable);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& functions = session->getOwnershipCheckedMirModules()[0].builtMir().functions();
  ZC_REQUIRE(functions.size() == 1);
  const auto& function = functions[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 2);
  ZC_REQUIRE(function.blocks[0].statements[1].kind() == mir::MirStatementKind::BorrowCreation);
  const auto& borrow = function.blocks[0].statements[1].borrowCreationValue();
  ZC_EXPECT(borrow.kind == mir::MirBorrowKind::Mutable);
  ZC_REQUIRE(borrow.source.projections().size() == 1);
  ZC_EXPECT(borrow.source.projections()[0].kind() == mir::MirProjectionKind::Dereference);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  const auto& inputs = checkedMir[0].facts();
  const auto& movePaths = inputs.movePaths();
  const auto& initialization = inputs.initialization();
  const auto& loans = inputs.loans();
  const auto& references = inputs.references();
  const auto& regions = inputs.regions();
  const auto& states = inputs.states();
  ZC_REQUIRE(checkedMir[0].eventOverlay().functions().size() == 1);
  ZC_EXPECT(checkedMir[0].eventOverlay().functions()[0].owner == function.owner);
  ZC_EXPECT(loans.builtRevision().digest() ==
            session->getOwnershipCheckedMirModules()[0].builtMir().revision().digest());
  ZC_EXPECT(loans.overlayRevision() == checkedMir[0].eventOverlay().revision());
  ZC_EXPECT(
      loans.borrowEvidenceRevision().digest() ==
      session->getOwnershipCheckedMirModules()[0].builtMir().borrowEvidenceRevision().digest());
  ZC_REQUIRE(loans.loans().size() == 1);
  const auto& loan = loans.loans()[0];
  ZC_EXPECT(loan.owner == function.owner);
  ZC_EXPECT(loan.issue.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.issue.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.issue.operandOrdinal == 1);
  ZC_EXPECT(loan.commit.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.commit.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.commit.operandOrdinal == 2);
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Mutable);
  ZC_EXPECT(loan.activeFrom.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(loan.activeFrom.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(loan.source.place.local() == borrow.source.local());
  ZC_EXPECT(loan.destination.place.local() == borrow.destination.local());
  ZC_REQUIRE(references.definitions().size() == 1);
  const auto& reference = references.definitions()[0];
  ZC_EXPECT(reference.owner == function.owner);
  ZC_EXPECT(reference.introduction.operandOrdinal == 2);
  ZC_EXPECT(reference.loan.operandOrdinal == 1);
  ZC_EXPECT(reference.origin.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(reference.origin.entry.operandOrdinal == 0);
  ZC_EXPECT(reference.origin.activation.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.origin.activation.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == borrow.source.local());
  ZC_REQUIRE(reference.origin.referent.place.projections().size() == 1);
  ZC_EXPECT(reference.origin.referent.place.projections()[0].kind() ==
            mir::MirProjectionKind::Dereference);
  ZC_EXPECT(reference.returned.location.point.kind() == ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.returned.operandOrdinal == 0);
  ZC_EXPECT(reference.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(reference.livePoints.afterCommit.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterCommit.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::AfterStatement);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.livePoints.beforeReturn.kind() == ownership::facts::PointKind::BeforeEvent);
  ZC_EXPECT(reference.livePoints.beforeReturn.beforeEventValue().event.operandOrdinal == 0);
  ZC_EXPECT(reference.livePoints.afterReturn.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterReturn.afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(regions.regions().size() == 1);
  const auto& region = regions.regions()[0];
  ZC_EXPECT(region.owner == function.owner);
  ZC_EXPECT(region.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(region.entry.operandOrdinal == 0);
  ZC_EXPECT(region.loan.operandOrdinal == 1);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_REQUIRE(region.members.size() == 6);
  ZC_EXPECT(region.members[0].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[0].afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(region.members[5].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[5].afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(states.states().size() == 5);
  const auto& referenceState = states.states()[0];
  ZC_EXPECT(referenceState.owner == function.owner);
  ZC_EXPECT(referenceState.loan.operandOrdinal == 1);
  ZC_EXPECT(referenceState.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter ==
            0);
  ZC_EXPECT(referenceState.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(referenceState.point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(referenceState.point.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(states.states()[4].point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(states.states()[4].point.afterEventValue().event.operandOrdinal == 0);

  bool foundBorrowRead = false;
  bool foundBorrowIssue = false;
  bool foundBorrowCommit = false;
  for (const auto& slot : checkedMir[0].eventOverlay().functions()[0].slots) {
    if (slot.key.location.point.kind() != ownership::MirPointKind::BeforeStatement ||
        slot.key.location.point.beforeStatementValue().ordinal != 1) {
      continue;
    }
    if (slot.key.operandOrdinal == 0) {
      ZC_EXPECT(slot.stage == ownership::EventStage::Source);
      ZC_REQUIRE(slot.roles.size() == 1);
      ZC_EXPECT(slot.roles[0] == ownership::EventRole::OperandRead);
      foundBorrowRead = true;
    } else if (slot.key.operandOrdinal == 1) {
      ZC_EXPECT(slot.stage == ownership::EventStage::Effect);
      ZC_REQUIRE(slot.roles.size() == 2);
      ZC_EXPECT(slot.roles[0] == ownership::EventRole::Operation);
      ZC_EXPECT(slot.roles[1] == ownership::EventRole::BorrowIssue);
      foundBorrowIssue = true;
    } else if (slot.key.operandOrdinal == 2) {
      ZC_EXPECT(slot.stage == ownership::EventStage::Commit);
      ZC_REQUIRE(slot.roles.size() == 1);
      ZC_EXPECT(slot.roles[0] == ownership::EventRole::DestinationWrite);
      foundBorrowCommit = true;
    }
  }
  ZC_EXPECT(foundBorrowRead);
  ZC_EXPECT(foundBorrowIssue);
  ZC_EXPECT(foundBorrowCommit);

  ZC_REQUIRE(movePaths.functions().size() == 1);
  bool foundDerefPath = false;
  for (const auto& path : movePaths.functions()[0].facts) {
    if (path.key.place.local() != borrow.source.local() ||
        path.key.place.projections().size() != 1 ||
        path.key.place.projections()[0].kind() != mir::MirProjectionKind::Dereference) {
      continue;
    }
    ZC_REQUIRE(path.parent != zc::none);
    ZC_IF_SOME(parent, path.parent) {
      ZC_EXPECT(parent.place.local() == borrow.source.local());
      ZC_EXPECT(parent.place.projections().size() == 0);
    }
    foundDerefPath = true;
  }
  ZC_EXPECT(foundDerefPath);

  ZC_REQUIRE(initialization.functions().size() == 1);
  bool foundInitializedBorrowTemporary = false;
  for (const auto& fact : initialization.functions()[0].facts) {
    if (fact.point.kind() != ownership::MirPointKind::AfterStatement ||
        fact.point.afterStatementValue().ordinal != 1 ||
        fact.key.place.local() != borrow.destination.local() ||
        fact.key.place.projections().size() != 0) {
      continue;
    }
    ZC_EXPECT(fact.state == ownership::facts::InitializationState::initialized());
    foundInitializedBorrowTemporary = true;
  }
  ZC_EXPECT(foundInitializedBorrowTemporary);
}

ZC_TEST("CompilerSessionTest.PublishesGenericMutableParameterReborrow") {
  auto session =
      packageSession("fn reborrow<T>(value: &mut T) -> &mut T { return &mut *value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& functions = session->getOwnershipCheckedMirModules()[0].builtMir().functions();
  ZC_REQUIRE(functions.size() == 1);
  ZC_REQUIRE(functions[0].blocks.size() == 1);
  ZC_REQUIRE(functions[0].blocks[0].statements.size() == 2);
  const auto& borrow = functions[0].blocks[0].statements[1].borrowCreationValue();
  ZC_EXPECT(borrow.kind == mir::MirBorrowKind::Mutable);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& inputs = session->getOwnershipCheckedMirModules()[0].facts();
  ZC_REQUIRE(inputs.loans().loans().size() == 1);
  ZC_REQUIRE(inputs.references().definitions().size() == 1);
  const auto& reference = inputs.references().definitions()[0];
  ZC_EXPECT(reference.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(reference.returned.location.point.kind() == ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.returned.operandOrdinal == 0);
  ZC_REQUIRE(inputs.regions().regions().size() == 1);
  ZC_REQUIRE(inputs.states().states().size() == 5);
}

ZC_TEST("CompilerSessionTest.PublishesUncalledGenericParameterTemplateWithoutInstances") {
  // RFC 0056 stage 2/3: an unbounded generic function with no call site is a
  // valid parametric Source template. The old borrow-surface rejection
  // (ZOM4061) no longer applies; checkSources publishes the template and an
  // empty monomorphized instance set because no Instance edge is reachable.
  auto session = packageSession("fn identity<T>(value: T) -> T { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto monoSets = session->getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == 0);
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForParameterInitializedLocalReturn") {
  auto session =
      packageSession("fn identity(value: i32) -> i32 { let copy: i32 = value; return copy; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.RejectsInvalidLocalTypeWithOrWithoutInitializer") {
  for (const auto source : {
           "fn entry(value: i32) -> i32 { let x: [i32; value] = value; return value; }\n"_zc,
           "fn entry(value: i32) -> i32 { let x: [i32; value]; return value; }\n"_zc,
       }) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ConstantExpressionNotAllowed) == 1);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.RejectsGenericLocalInitializerMismatch") {
  auto session =
      packageSession("fn entry<T>(value: T) -> T { let local: T = true; return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeCheckerTypeMismatch) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsWrongLocalTypeArgumentCount") {
  auto session = packageSession(
      "struct Box<T> { value: T, }\n"
      "fn entry(value: i32) -> i32 { let x: Box<i32, i32>; return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ExplicitTypeArgumentCountMismatch) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.TypesLastMethodFieldReceiver") {
  auto session =
      packageSession("struct Cell { value: i32, fn get(this) -> i32 { return this.value; } }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.PublishesOwnershipInputsForLocalAliasReborrow") {
  auto session = packageSession(
      "fn reborrow(value: &i32) -> &i32 { let local = value; return &*local; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());

  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_REQUIRE(hir.parameterReborrows().size() == 1);
  ZC_EXPECT(hir.parameterReborrows()[0].sourceAlias != zc::none);

  const auto& mir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(mir.functions().size() == 1);
  const auto& function = mir.functions()[0];
  ZC_REQUIRE(function.locals.size() == 3);
  ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
  ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::UserLocal);
  ZC_EXPECT(function.locals[2].kind == mir::MirLocalKind::Temporary);
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 4);
  ZC_EXPECT(function.blocks[0].statements[1].kind() == mir::MirStatementKind::Assign);
  ZC_EXPECT(function.blocks[0].statements[3].kind() == mir::MirStatementKind::BorrowCreation);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  ZC_EXPECT(checkedMir[0].facts().loans().loans().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().references().definitions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().regions().regions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().states().states().size() == 5);
  const auto& loan = checkedMir[0].facts().loans().loans()[0];
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Shared);
  ZC_EXPECT(loan.source.place.local() == function.locals[1].id);
  ZC_EXPECT(loan.destination.place.local() == function.locals[2].id);
  const auto& reference = checkedMir[0].facts().references().definitions()[0];
  ZC_EXPECT(reference.loan == loan.issue);
  ZC_EXPECT(reference.introduction == loan.commit);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == function.locals[1].id);
  ZC_EXPECT(reference.destination.place.local() == function.locals[2].id);
  const auto& region = checkedMir[0].facts().regions().regions()[0];
  ZC_EXPECT(region.loan == loan.issue);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  const auto& state = checkedMir[0].facts().states().states()[0];
  ZC_EXPECT(state.loan == loan.issue);
  ZC_EXPECT(state.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(state.destination.place.local() == function.locals[2].id);
}

ZC_TEST("CompilerSessionTest.PublishesOwnershipInputsForMutableLocalAliasReborrow") {
  auto session = packageSession(
      "fn reborrow(value: &mut i32) -> &mut i32 { let local = value; return &mut *local; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());

  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_REQUIRE(hir.parameterReborrows().size() == 1);
  ZC_EXPECT(hir.parameterReborrows()[0].sourceAlias != zc::none);
  ZC_EXPECT(hir.parameterReborrows()[0].mutability == type::semantic::Mutability::Mutable);

  const auto& mir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(mir.functions().size() == 1);
  const auto& function = mir.functions()[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 4);
  ZC_REQUIRE(function.blocks[0].statements[3].kind() == mir::MirStatementKind::BorrowCreation);
  ZC_EXPECT(function.blocks[0].statements[3].borrowCreationValue().kind ==
            mir::MirBorrowKind::Mutable);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  ZC_EXPECT(checkedMir[0].facts().loans().loans().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().references().definitions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().regions().regions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().states().states().size() == 5);
  const auto& loan = checkedMir[0].facts().loans().loans()[0];
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Mutable);
  ZC_EXPECT(loan.source.place.local() == function.locals[1].id);
  ZC_EXPECT(loan.destination.place.local() == function.locals[2].id);
  const auto& reference = checkedMir[0].facts().references().definitions()[0];
  ZC_EXPECT(reference.loan == loan.issue);
  ZC_EXPECT(reference.introduction == loan.commit);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == function.locals[1].id);
  ZC_EXPECT(reference.destination.place.local() == function.locals[2].id);
  const auto& region = checkedMir[0].facts().regions().regions()[0];
  ZC_EXPECT(region.loan == loan.issue);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  const auto& state = checkedMir[0].facts().states().states()[0];
  ZC_EXPECT(state.loan == loan.issue);
  ZC_EXPECT(state.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(state.destination.place.local() == function.locals[2].id);
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForInitializedAggregateFieldReturn") {
  auto session = packageSession(
      "struct Cell { value: i32, }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForAggregateFieldOverwrite") {
  auto session = packageSession(
      "struct Cell { mut value: i32, }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; cell.value = 1; return cell.value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& builtMir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(builtMir.functions().size() == 1);
  const auto& function = builtMir.functions()[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  const auto& block = function.blocks[0];
  ZC_REQUIRE(block.statements.size() == 3);
  ZC_REQUIRE(block.statements[2].kind() == mir::MirStatementKind::Assign);
  const auto& overwrite = block.statements[2].assignmentValue();
  ZC_EXPECT(overwrite.initialization == mir::MirInitializationKind::Overwrite);
  ZC_REQUIRE(overwrite.destination.projections().size() == 1);
  ZC_EXPECT(overwrite.destination.projections()[0].kind() == mir::MirProjectionKind::Field);
  ZC_REQUIRE(block.terminator.returnValue().value != zc::none);
  ZC_IF_SOME(value, block.terminator.returnValue().value) {
    ZC_REQUIRE(value.place().projections().size() == 1);
    ZC_EXPECT(value.place().projections()[0].kind() == mir::MirProjectionKind::Field);
    ZC_EXPECT(value.place().projections()[0].fieldValue().field ==
              overwrite.destination.projections()[0].fieldValue().field);
  }
}

ZC_TEST("CompilerSessionTest.RejectsUninitializedLocalUseWithoutPublishingOwnershipInputs") {
  auto session = packageSession("fn entry() -> i32 { let value: i32; return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  const auto failures = session->getIrCapabilityFailureGroups();
  ZC_EXPECT(failures.size() == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UninitializedPlaceUse) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::PlaceBecameUnavailableHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
}

ZC_TEST("CompilerSessionTest.RejectsUseAfterMoveWithoutPublishingOwnershipInputs") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Cell { value: i32, }\n"
      "impl !Copy for Cell;\n"
      "fn entry() -> Cell { let first = Cell { value: 0 }; let second = first; return first; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(session->getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UseAfterMove) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::ValueMovedHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
}

ZC_TEST("CompilerSessionTest.AcceptsCopyAfterLocalTransfer") {
  auto session =
      packageSession("fn entry() -> i32 { let first = 0; let second = first; return first; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

// RFC 0060 Slice 2 capability baseline. A generic nominal class declaration
// that is never instantiated in a body parses, binds, and checks cleanly: the
// marker/type machinery accepts generic declarations; the wall found during
// Slice 2a exploration is specifically body materialization of an instance.
ZC_TEST("CompilerSessionTest.Rfc0060GenericClassDeclarationChecksCleanly") {
  auto session = packageSession(
      "class Task<T> { handle: i64, }\n"
      "fn entry() -> i64 { return 1; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

// A non-generic nominal instantiated in a body checks cleanly, confirming the
// generic-instance drain below is specific to instantiating a generic type and
// not a general nominal/lowering limitation.
ZC_TEST("CompilerSessionTest.Rfc0060NonGenericNominalInstantiationChecksCleanly") {
  auto session = packageSession(
      "struct Cell { value: i32, }\n"
      "fn entry() -> i32 {\n"
      "  let x: Cell = Cell { value: 7 };\n"
      "  return x.value;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

// The established non-generic negative-Copy path makes a concrete nominal
// non-Copy: moving it then using the origin is rejected with UseAfterMove.
// This is the marker behavior RFC 0060 wants for Task<i64>, proven on the
// non-generic surface that currently lowers.
ZC_TEST("CompilerSessionTest.Rfc0060NonGenericNegativeCopyRejectsUseAfterMove") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Cell { value: i32, }\n"
      "impl !Copy for Cell;\n"
      "fn entry() -> Cell { let first = Cell { value: 0 }; let second = first; return first; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UseAfterMove) == 1);
}

// RFC 0060 Slice 2 prerequisite, enabled: a generic nominal instance
// materialized in a function body now flows through the checker into HIR and
// the full pipeline. The substituted field type drives every fact, so the
// i64 field of `Task<i64>` is checked and lowered without a widening
// coercion. This is the capability a corelib `Task<i64>` handle needs.
ZC_TEST("CompilerSessionTest.Rfc0060GenericNominalInstantiationFlowsThroughPipeline") {
  auto session = packageSession(
      "class Task<T> { handle: i64, }\n"
      "fn entry() -> i64 {\n"
      "  let x: Task<i64> = Task<i64> { handle: 7 };\n"
      "  return x.handle;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

// A generic struct instantiation exercises the ownership overlay's
// substituted stored-field enumeration for the first time. Moving the
// instantiation then re-using the origin must be rejected with UseAfterMove,
// proving the generic branch participates in move analysis rather than
// soft-failing to a leaf. The shape mirrors the established non-generic
// negative-Copy precedent (whole-value move, no field projection).
ZC_TEST("CompilerSessionTest.Rfc0060GenericStructMoveReuseRejectsUseAfterMove") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Box<T> { value: T, }\n"
      "impl !Copy for Box<i64>;\n"
      "fn entry() -> Box<i64> {\n"
      "  let first: Box<i64> = Box<i64> { value: 0 };\n"
      "  let second = first;\n"
      "  return first;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UseAfterMove) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::ValueMovedHere) == 1);
}

// The same generic struct with one move and a return of the destination (no
// re-use) checks cleanly and reaches ownership-checked MIR, pinning the
// overlay's clean-drop path on a generic instantiation rather than only its
// failure path.
ZC_TEST("CompilerSessionTest.Rfc0060GenericStructSingleMoveChecksCleanly") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Box<T> { value: T, }\n"
      "impl !Copy for Box<i64>;\n"
      "fn entry() -> Box<i64> {\n"
      "  let first: Box<i64> = Box<i64> { value: 0 };\n"
      "  let second = first;\n"
      "  return second;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.AcceptsThreeSequentialScalarLocals") {
  auto session = packageSession(
      "fn entry(a: i32) -> i32 { let x: i32 = a; let y: i32 = x; let z: i32 = 5; return z; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.AcceptsFourSequentialLocalsReturningParameter") {
  auto session = packageSession(
      "fn entry(a: i32, b: i32) -> i32 { let w: i32 = a; let x: i32 = w; let y: i32 = b; "
      "let z: i32 = 7; return a; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.AcceptsBinaryInitializerInSequentialLocalBody") {
  // A primitive arithmetic binary operation is now admitted as a local
  // initializer (slice 2 of G2), including an operand that references an earlier
  // local (`x * b`). The full body lowers end-to-end.
  auto session = packageSession(
      "fn entry(a: i32, b: i32) -> i32 { let x: i32 = a + b; let y: i32 = x * b; return y; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.LogicalInitializerAdmitsPrimitiveBinaryOperation") {
  // A logical short-circuit `&&` in a let-binding initializer is admitted as a
  // primitive binary operation. The checker produces a PrimitiveCallable fact
  // and the full IR pipeline succeeds without diagnostics or incidents.
  auto session = packageSession(
      "fn entry(a: bool, b: bool) -> bool { let x: bool = a && b; let y: bool = x; return y; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::BinaryOperatorSemanticsUnavailable) ==
            0);
  ZC_EXPECT(session->getIncidents().descriptors().size() == 0);
}

ZC_TEST(
    "CompilerSessionTest.RejectsUninitializedAggregateFieldUseWithoutPublishingOwnershipInputs") {
  auto session = packageSession(
      "struct Cell { value: i32, }\n"
      "fn entry() -> i32 { let cell: Cell; return cell.value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UninitializedPlaceUse) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::PlaceBecameUnavailableHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
}

ZC_TEST(
    "CompilerSessionTest."
    "RejectsUninitializedAggregateSiblingFieldWithoutPublishingOwnershipInputs") {
  auto session = packageSession(
      "struct Pair { mut left: i32, mut right: bool, }\n"
      "fn entry() -> bool { mut pair: Pair; pair.left = 0; return pair.right; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UninitializedPlaceUse) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::PlaceBecameUnavailableHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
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

}  // namespace driver
}  // namespace compiler
}  // namespace zomlang
