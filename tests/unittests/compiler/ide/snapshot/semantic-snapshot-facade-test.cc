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

// RFC 0023 "IDE Semantic Snapshots": prove resolveSemanticSnapshot consumes the
// live ParseSourceQuery over a committed query snapshot and projects it to the
// sanitized three-arm SemanticSnapshot. A clean source publishes; a malformed
// source is source-rejected; a source with no committed inputs is unavailable
// (a runtime rejection), never a thrown or swallowed error. The fixture drives
// the production query database exactly as the incremental-binding adapter test
// does, so the parse query runs against its real tracked inputs.

#include "compiler/ide/snapshot/semantic-snapshot-facade.h"

#include "compiler/basic/thread-pool.h"
#include "compiler/ide/document/document-version.h"
#include "compiler/ide/snapshot/semantic-snapshot-key.h"
#include "compiler/ide/snapshot/semantic-snapshot.h"
#include "compiler/ide/snapshot/snapshot-outline.h"
#include "compiler/ide/snapshot/snapshot-token.h"
#include "compiler/parser/query/effective-source-query.h"
#include "compiler/parser/query/parse-source-query.h"
#include "compiler/query/query-database.h"
#include "compiler/query/source-query-input.h"
#include "compiler/target/target-registry.h"
#include "compiler/workspace/query/binding/incremental-binding-query-adapter.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input.h"
#include "query-descriptor-inventory.generated.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::ide {
namespace {

using namespace identity::source_query;
namespace package = ::zomlang::compiler::package;
using workspace::incremental_binding_query::registerIncrementalBindingQueryAdapter;

basic::ThreadPool& facadeTestScheduler() {
  static basic::ThreadPool scheduler(4);
  return scheduler;
}

class FacadeTestSemanticContextResources final : public query::SemanticContextCapabilityResources {
};

query::QueryDatabase facadeTestDatabase() {
  auto resources = zc::heap<FacadeTestSemanticContextResources>();
  auto arena = zc::arc<query::SemanticContextCapabilityArena>(zc::mv(resources));
  return query::QueryDatabase(facadeTestScheduler(), query::productionQueryDescriptorInventory(),
                              zc::mv(arena));
}

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto value = Scalar::fromCanonical(text);
  ZC_IF_SOME(admitted, value) { return zc::mv(admitted); }
  ZC_FAIL_REQUIRE("invalid facade fixture scalar");
}

identity::ResolvedVersion version() { return scalar<identity::ResolvedVersion>("0.0.0"_zc); }

identity::SortedFeatureSet features() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::SortedTargetFeatureSet targetFeatures() {
  zc::Vector<identity::TargetFeatureName> values;
  auto result = identity::SortedTargetFeatureSet::from(zc::mv(values));
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::PackageKey packageKey() {
  zc::Vector<identity::CanonicalPathSegment> path;
  return identity::PackageKey::from(
      identity::CanonicalPackageSource::localPath(
          identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(path))),
      scalar<identity::PackageName>("ide_facade"_zc), version(), features());
}

identity::CanonicalTargetSpecificationKey target() {
  auto result = identity::CanonicalTargetSpecificationKey::from(
      scalar<identity::TargetComponentName>("x86_64"_zc),
      scalar<identity::TargetComponentName>("zom"_zc),
      scalar<identity::TargetComponentName>("none"_zc),
      scalar<identity::TargetComponentName>("unknown"_zc),
      scalar<identity::TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
      targetFeatures());
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

target::RegisteredTargetProfileName profileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

target::TargetRegistrySnapshot targetRegistry() {
  zc::Vector<target::CanonicalTargetFeature> backendFeatures;
  auto targetSpec = target::CanonicalTargetSpec::from(
      "x86_64-zom-none"_zc, "e-p:64:64"_zc, "generic"_zc, zc::mv(backendFeatures), "zom"_zc,
      target::BackendPanicStrategy::Unwind, target::ObjectFormat::Elf);
  ZC_REQUIRE(targetSpec != zc::none);
  zc::Vector<identity::TargetFeatureName> semanticFeatures;
  zc::Vector<target::CanonicalTargetSpec> specifications;
  ZC_IF_SOME(value, targetSpec) { specifications.add(zc::mv(value)); }
  auto profile = target::RegisteredTargetProfileRecord::from(
      profileName(), target(), zc::mv(semanticFeatures), zc::mv(specifications));
  ZC_REQUIRE(profile != zc::none);
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  ZC_IF_SOME(value, profile) { profiles.add(zc::mv(value)); }
  auto registry = target::TargetRegistrySnapshot::from(profileName(), zc::mv(profiles));
  return zc::mv(ZC_REQUIRE_NONNULL(registry));
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto selected = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    return zc::mv(ZC_REQUIRE_NONNULL(selected));
  }
  ZC_UNREACHABLE
}

identity::CanonicalRelativePath compilationRootPath() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(scalar<identity::CanonicalPathSegment>("src"_zc));
  segments.add(scalar<identity::CanonicalPathSegment>("main.zom"_zc));
  return identity::CanonicalRelativePath::from(zc::mv(segments));
}

package::VerifiedPackageCompilationRequest compilationRequest(
    const target::TargetRegistrySnapshot& registry, package::SelectedLanguageOptions language) {
  zc::Vector<package::VerifiedCompilationRoot> roots;
  roots.add(package::VerifiedCompilationRoot::from(packageKey(), identity::CrateTargetKind::Binary,
                                                   scalar<identity::TargetName>("ide_facade"_zc),
                                                   2026, false, compilationRootPath()));
  auto request = package::VerifiedPackageCompilationRequest::from(
      zc::mv(roots), targetSelection(registry), targetSelection(registry), language,
      package::PackageLockMode::PreferLocked);
  return zc::mv(ZC_REQUIRE_NONNULL(request));
}

identity::CompilationConfigKey compilation() {
  zc::Maybe<identity::BuildScriptProducerKey> noBuildScript;
  auto result = identity::CompilationConfigKey::from(
      identity::CompilationDomain::Target, target(),
      identity::SemanticCompilerOptionsKey::from(2026, true, false, false), zc::mv(noBuildScript));
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::CrateKey crateKey() {
  auto result =
      identity::CrateKey::from(identity::CompilationUnitIdentity::userPackage(packageKey()),
                               identity::CrateTargetKind::Library,
                               scalar<identity::TargetName>("ide_facade"_zc), compilation());
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::SourceFileKey source(zc::StringPtr name) {
  zc::Vector<identity::CanonicalPathSegment> path;
  path.add(scalar<identity::CanonicalPathSegment>(name));
  return identity::SourceFileKey::from(
      crateKey(), identity::SourceOriginKey::localFile(
                      identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(path))));
}

StableSourceQueryKey sourceQueryKey(zc::StringPtr name) {
  auto result = StableSourceQueryKey::fromVerified(source(name));
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

CanonicalSourceSnapshot sourceSnapshotValue(zc::StringPtr name, zc::Array<uint8_t>&& bytes) {
  auto snapshot = identity::ImmutableSourceSnapshot::from(source(name), zc::mv(bytes));
  auto result = CanonicalSourceSnapshot::fromVerified(ZC_REQUIRE_NONNULL(snapshot));
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

CanonicalCompilationOptions compilationOptionsValue(const target::TargetRegistrySnapshot& registry,
                                                    package::SelectedLanguageOptions language) {
  auto request = compilationRequest(registry, language);
  auto result = workspace::module_graph_query::canonicalCompilationOptions(request);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

query::InputTransaction transaction(query::QueryDatabase& database) {
  auto result = database.beginInputTransaction(database.snapshot().revision());
  ZC_REQUIRE(result.isOpened());
  return zc::mv(result).takeTransaction();
}

ZC_TEST("resolveSemanticSnapshot publishes a clean source with the document version") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-clean.zom"_zc);
  auto sourceValue =
      sourceSnapshotValue("facade-clean.zom"_zc, zc::heapArray("let value = 42;"_zcb));
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(11));
  auto snapshot = resolveSemanticSnapshot(database, key);

  ZC_EXPECT(snapshot.isPublished());
  ZC_EXPECT(snapshot.documentVersion() == DocumentVersion::initial(11));
  ZC_EXPECT(snapshot.sourceByteLength() == sourceValue.bytes().size());
  ZC_EXPECT(snapshot.sourceKeyBytes() == sourceKey.canonicalSourceBytes());
  // A clean parse publishes only warning-or-lower diagnostics.
  for (const auto& diagnostic : snapshot.diagnostics()) {
    ZC_EXPECT(diagnostic.severity() < diagnostics::DiagSeverity::kError);
  }
}

ZC_TEST("resolveSemanticSnapshot projects the clean-parse token stream by category and range") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-tokens.zom"_zc);
  auto sourceBytes = zc::heapArray("let value = 42;"_zcb);
  const uint64_t sourceLength = sourceBytes.size();
  auto sourceValue = sourceSnapshotValue("facade-tokens.zom"_zc, zc::mv(sourceBytes));
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(3));
  auto snapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(snapshot.isPublished());

  const auto tokens = snapshot.tokens();
  // `let value = 42;` lexes to five significant tokens; the end-of-file sentinel
  // is dropped by the projection, so it never appears here.
  ZC_REQUIRE(tokens.size() == 5);
  ZC_EXPECT(tokens[0].category == SnapshotTokenCategory::Keyword);        // let
  ZC_EXPECT(tokens[1].category == SnapshotTokenCategory::Identifier);     // value
  ZC_EXPECT(tokens[2].category == SnapshotTokenCategory::Operator);       // =
  ZC_EXPECT(tokens[3].category == SnapshotTokenCategory::NumberLiteral);  // 42
  ZC_EXPECT(tokens[4].category == SnapshotTokenCategory::Punctuation);    // ;

  // Ranges are half-open, non-decreasing, and bounded by the source length; no
  // token is the zero-width end-of-file sentinel.
  uint64_t previousStart = 0;
  for (const auto& token : tokens) {
    ZC_EXPECT(token.byteStart <= token.byteEnd);
    ZC_EXPECT(token.byteEnd <= sourceLength);
    ZC_EXPECT(token.byteStart >= previousStart);
    ZC_EXPECT(token.byteStart < token.byteEnd);  // every projected token spans real bytes
    previousStart = token.byteStart;
  }
  // The first token covers `let` at the start of the buffer.
  ZC_EXPECT(tokens[0].byteStart == 0);
  ZC_EXPECT(tokens[0].byteEnd == 3);
}

ZC_TEST("resolveSemanticSnapshot exposes no tokens on the unavailable arm") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  // No inputs committed for this key, so the demand is a runtime rejection.
  auto sourceKey = sourceQueryKey("facade-tokens-missing.zom"_zc);
  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(1));
  auto snapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(snapshot.isUnavailable());
  ZC_EXPECT(snapshot.tokens().size() == 0);
  ZC_EXPECT(snapshot.outline().size() == 0);
}

ZC_TEST(
    "resolveSemanticSnapshot projects the top-level declaration outline by category and range") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-outline.zom"_zc);
  auto sourceBytes = zc::heapArray(
      "fn add(a: i32, b: i32) -> i32 { return a + b; }\nclass Point {}\nalias Id = i64;\n"_zcb);
  const uint64_t sourceLength = sourceBytes.size();
  auto sourceValue = sourceSnapshotValue("facade-outline.zom"_zc, zc::mv(sourceBytes));
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(4));
  auto snapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(snapshot.isPublished());

  const auto outline = snapshot.outline();
  // Three top-level declarations in source order: a function, a class, and a type
  // alias. Non-symbol nodes and nested declarations are not emitted.
  ZC_REQUIRE(outline.size() == 3);
  ZC_EXPECT(outline[0].category == SnapshotOutlineCategory::Function);
  ZC_EXPECT(outline[1].category == SnapshotOutlineCategory::Class);
  ZC_EXPECT(outline[2].category == SnapshotOutlineCategory::TypeAlias);

  // Entries are in source order with half-open in-bounds ranges spanning real
  // bytes; no name or kind is exposed, only the category and range.
  uint64_t previousStart = 0;
  for (const auto& entry : outline) {
    ZC_EXPECT(entry.byteStart < entry.byteEnd);
    ZC_EXPECT(entry.byteEnd <= sourceLength);
    ZC_EXPECT(entry.byteStart >= previousStart);
    previousStart = entry.byteStart;
  }
  // The first declaration starts at the top of the buffer.
  ZC_EXPECT(outline[0].byteStart == 0);
}

ZC_TEST("resolveSemanticSnapshot projects an empty outline for a source with no declarations") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-outline-empty.zom"_zc);
  // A single top-level expression statement is not a declaration, so the outline
  // is empty even though the parse publishes.
  auto sourceValue =
      sourceSnapshotValue("facade-outline-empty.zom"_zc, zc::heapArray("1 + 2;\n"_zcb));
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(5));
  auto snapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(snapshot.isPublished());
  ZC_EXPECT(snapshot.outline().size() == 0);
}

ZC_TEST("resolveSemanticSnapshot parses the editor overlay bytes when an overlay is selected") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-overlay.zom"_zc);
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});

  // Commit the workspace source; no selection yet -> migration-phase workspace
  // default. The parse reflects the workspace bytes.
  auto workspace = sourceSnapshotValue("facade-overlay.zom"_zc, zc::heapArray("let a = 1;"_zcb));
  const uint64_t workspaceLength = workspace.bytes().size();
  {
    auto write = transaction(database);
    ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, workspace).isApplied());
    ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
    ZC_REQUIRE(write.commit().isCommitted());
  }
  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(7));
  auto workspaceSnapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(workspaceSnapshot.isPublished());
  ZC_EXPECT(workspaceSnapshot.sourceByteLength() == workspaceLength);

  // Commit an editor overlay with different, longer bytes plus an OpenOverlay
  // selection pinning the overlay digest. The parse now reflects the OVERLAY.
  auto overlay =
      sourceSnapshotValue("facade-overlay.zom"_zc, zc::heapArray("let overlay = 4242;"_zcb));
  const uint64_t overlayLength = overlay.bytes().size();
  auto selection = identity::source_query::IdeSourceSelection::openOverlay(overlay.contentDigest());
  {
    auto write = transaction(database);
    ZC_REQUIRE(write.set<EditorDocumentInput>(sourceKey, overlay).isApplied());
    ZC_REQUIRE(write.set<IdeSourceSelectionInput>(sourceKey, selection).isApplied());
    ZC_REQUIRE(write.commit().isCommitted());
  }
  auto overlaySnapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(overlaySnapshot.isPublished());
  ZC_EXPECT(overlaySnapshot.sourceByteLength() == overlayLength);
  ZC_EXPECT(overlaySnapshot.sourceByteLength() != workspaceLength);
}

ZC_TEST("resolveSemanticSnapshot is unavailable when the selection is Unavailable") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-selection-unavailable.zom"_zc);
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});
  auto workspace =
      sourceSnapshotValue("facade-selection-unavailable.zom"_zc, zc::heapArray("let a = 1;"_zcb));
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, workspace).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  // An explicit Unavailable selection: the effective source is missing even
  // though the workspace bytes are committed.
  ZC_REQUIRE(
      write.set<IdeSourceSelectionInput>(sourceKey, IdeSourceSelection::unavailable()).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(8));
  auto snapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(snapshot.isUnavailable());
}

ZC_TEST("resolveSemanticSnapshot rejects an overlay whose bytes disagree with the pinned digest") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-overlay-mismatch.zom"_zc);
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});
  auto overlay =
      sourceSnapshotValue("facade-overlay-mismatch.zom"_zc, zc::heapArray("let a = 1;"_zcb));
  // A different set of bytes whose digest the selection pins, disagreeing with
  // the committed overlay bytes.
  auto other =
      sourceSnapshotValue("facade-overlay-mismatch.zom"_zc, zc::heapArray("let bbbb = 2;"_zcb));
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, overlay).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.set<EditorDocumentInput>(sourceKey, overlay).isApplied());
  ZC_REQUIRE(write
                 .set<IdeSourceSelectionInput>(
                     sourceKey, IdeSourceSelection::openOverlay(other.contentDigest()))
                 .isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(9));
  auto snapshot = resolveSemanticSnapshot(database, key);
  ZC_REQUIRE(snapshot.isUnavailable());
}

ZC_TEST("resolveSemanticSnapshot reports unavailable-cancelled for a pre-cancelled token") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-cancelled.zom"_zc);
  auto sourceValue =
      sourceSnapshotValue("facade-cancelled.zom"_zc, zc::heapArray("let value = 42;"_zcb));
  auto registry = targetRegistry();
  auto options = compilationOptionsValue(registry, package::SelectedLanguageOptions{});
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(11));

  // The same committed clean source publishes without a token; with an
  // already-cancelled token the demand is Cancelled and the facade projects it to
  // Unavailable(Cancelled) rather than a computed snapshot.
  ZC_EXPECT(resolveSemanticSnapshot(database, key).isPublished());

  query::CancellationSource cancellation;
  cancellation.cancel();
  auto cancelled = resolveSemanticSnapshot(database, key, cancellation.token());
  ZC_REQUIRE(cancelled.isUnavailable());
  ZC_EXPECT(cancelled.unavailableReason() == SnapshotUnavailableReason::Cancelled);
}

ZC_TEST("resolveSemanticSnapshot resolves ranges for a malformed source rejection") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-malformed.zom"_zc);
  auto bytes = zc::heapArray("let value = ;"_zcb);
  const uint64_t sourceLength = bytes.size();
  auto sourceValue = sourceSnapshotValue("facade-malformed.zom"_zc, zc::mv(bytes));
  auto registry = targetRegistry();
  auto options =
      compilationOptionsValue(registry, package::SelectedLanguageOptions{false, true, false});
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(-7));
  auto snapshot = resolveSemanticSnapshot(database, key);

  ZC_REQUIRE(snapshot.isSourceRejected());
  ZC_EXPECT(snapshot.documentVersion() == DocumentVersion::initial(-7));
  ZC_REQUIRE(snapshot.diagnostics().size() != 0);
  // Every diagnostic is reconstructed with a bounded range inside the source. A
  // parse-error range may be zero-width (a caret at the error point), so
  // byteStart == byteEnd is valid.
  for (const auto& diagnostic : snapshot.diagnostics()) {
    ZC_EXPECT(diagnostic.severity() >= diagnostics::DiagSeverity::kError);
    ZC_EXPECT(diagnostic.primary().range().byteStart <= diagnostic.primary().range().byteEnd);
    ZC_EXPECT(diagnostic.primary().range().byteEnd <= sourceLength);
  }
}

ZC_TEST("resolveSemanticSnapshot resolves rejected overlay ranges against the overlay bytes") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-malformed-overlay.zom"_zc);
  auto registry = targetRegistry();
  auto options =
      compilationOptionsValue(registry, package::SelectedLanguageOptions{false, true, false});
  auto workspace = sourceSnapshotValue("facade-malformed-overlay.zom"_zc,
                                       zc::heapArray("let workspace = 1;"_zcb));
  auto overlay =
      sourceSnapshotValue("facade-malformed-overlay.zom"_zc, zc::heapArray("let overlay = ;"_zcb));
  const uint64_t overlayLength = overlay.bytes().size();
  auto selection = IdeSourceSelection::openOverlay(overlay.contentDigest());
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, workspace).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.set<EditorDocumentInput>(sourceKey, overlay).isApplied());
  ZC_REQUIRE(write.set<IdeSourceSelectionInput>(sourceKey, selection).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(13));
  auto querySnapshot = database.snapshot();
  auto rejection = querySnapshot.getCapability<parser::ParseSourceQuery>(sourceKey);
  ZC_REQUIRE(rejection.isSourceRejected());
  const auto& retained = rejection.diagnostics();
  ZC_EXPECT(retained.provenance().sourceByteLength() == overlayLength);
  ZC_EXPECT(retained.contentDigest() == overlay.contentDigest());

  auto replay = querySnapshot.getCapability<parser::ParseSourceQuery>(sourceKey);
  ZC_REQUIRE(replay.isSourceRejected());
  ZC_EXPECT(&replay.diagnostics() == &retained);

  const auto countSourceReads = [&]() {
    size_t reads = 0;
    using Binding = query::QueryDescriptorInventoryBinding<parser::EffectiveSourceSnapshot>;
    for (const auto& event : querySnapshot.events()) {
      if (event.key().kind() == query::QueryKindId(Binding::ordinal)) { ++reads; }
    }
    return reads;
  };
  const size_t sourceReads = countSourceReads();
  ZC_REQUIRE(sourceReads > 0);
  auto snapshot = resolveSemanticSnapshot(querySnapshot, key);
  ZC_EXPECT(countSourceReads() == sourceReads);

  ZC_REQUIRE(snapshot.isSourceRejected());
  ZC_REQUIRE(snapshot.diagnostics().size() != 0);
  for (const auto& diagnostic : snapshot.diagnostics()) {
    ZC_EXPECT(diagnostic.primary().range().byteStart <= diagnostic.primary().range().byteEnd);
    ZC_EXPECT(diagnostic.primary().range().byteEnd <= overlayLength);
  }
}

ZC_TEST("resolveSemanticSnapshot preserves related information from the resolved batch") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-related.zom"_zc);
  auto sourceValue = sourceSnapshotValue("facade-related.zom"_zc, zc::heapArray("#"_zcb));
  auto registry = targetRegistry();
  auto options =
      compilationOptionsValue(registry, package::SelectedLanguageOptions{false, true, false});
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.set<CompilationOptionsInput>(crateKey(), options).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(12));
  auto snapshot = resolveSemanticSnapshot(database, key);

  ZC_REQUIRE(snapshot.isSourceRejected());
  ZC_REQUIRE(snapshot.diagnostics().size() != 0);
  bool found = false;
  for (const auto& diagnostic : snapshot.diagnostics()) {
    if (diagnostic.code() != diagnostics::DiagID::DanglingHash) { continue; }
    found = true;
    ZC_REQUIRE(diagnostic.related().size() == 1);
    const auto& related = diagnostic.related()[0];
    ZC_EXPECT(related.role() == SnapshotDiagnosticRelatedRole::Note);
    ZC_EXPECT(related.code() == diagnostics::DiagID::DanglingHashHelp);
    ZC_EXPECT(related.location().resourceKind() == SnapshotDiagnosticResourceKind::Source);
    ZC_EXPECT(related.location().resourceIdentityBytes() == sourceKey.canonicalSourceBytes());
    ZC_EXPECT(related.location().range().byteStart == 0);
    ZC_EXPECT(related.location().range().byteEnd == 0);
    ZC_EXPECT(related.arguments().size() == 0);
  }
  ZC_EXPECT(found);
}

ZC_TEST("resolveSemanticSnapshot fails closed when rejection provenance cannot be reconstructed") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  auto sourceKey = sourceQueryKey("facade-malformed-norange.zom"_zc);
  auto sourceValue =
      sourceSnapshotValue("facade-malformed-norange.zom"_zc, zc::heapArray("let value = ;"_zcb));
  // Commit only the source input. Without compilation options the parse cannot
  // run, so the facade must not publish diagnostics with unresolved ranges.
  auto write = transaction(database);
  ZC_REQUIRE(write.set<SourceSnapshotInput>(sourceKey, sourceValue).isApplied());
  ZC_REQUIRE(write.commit().isCommitted());

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(2));
  auto snapshot = resolveSemanticSnapshot(database, key);

  ZC_EXPECT(snapshot.isUnavailable());
  ZC_EXPECT(snapshot.diagnostics().size() == 0);
}

ZC_TEST("resolveSemanticSnapshot reports unavailable when the source inputs are not committed") {
  auto database = facadeTestDatabase();
  ZC_REQUIRE(registerIncrementalBindingQueryAdapter(database));
  // No SourceSnapshotInput / CompilationOptionsInput committed for this key.
  auto sourceKey = sourceQueryKey("facade-missing.zom"_zc);

  auto key = SemanticSnapshotKey::bind(sourceKey.clone(), DocumentVersion::initial(1));
  auto snapshot = resolveSemanticSnapshot(database, key);

  ZC_REQUIRE(snapshot.isUnavailable());
  ZC_EXPECT(snapshot.diagnostics().size() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::ide
