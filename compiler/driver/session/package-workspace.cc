// Copyright (c) 2024-2025 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#include "compiler/ast/generated/node-traverse.h"
#include "compiler/ast/tree.h"
#include "compiler/basic/compiler-opts.h"
#include "compiler/basic/incident/compiler-incident.h"
#include "compiler/basic/string-pool.h"
#include "compiler/basic/thread-pool.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/binder/diagnostics/binding-source-diagnostic-projector.h"
#include "compiler/binder/diagnostics/module-graph-diagnostic-projector.h"
#include "compiler/binder/diagnostics/module-graph-source-diagnostic-projector.h"
#include "compiler/binder/graph/module-dependency-requests.h"
#include "compiler/binder/graph/module-graph-source-failure.h"
#include "compiler/binder/graph/parsed-module-graph-input.h"
#include "compiler/binder/identity/local-identity.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/diagnostics/consumer/diagnostic-policy.h"
#include "compiler/diagnostics/core/diagnostic-ids.h"
#include "compiler/diagnostics/fact/diagnostic-materializer.h"
#include "compiler/diagnostics/fact/semantic-diagnostic-fact.h"
#include "compiler/diagnostics/incident/diagnostic-incident-projector.h"
#include "compiler/driver/core/diagnostic-projector.h"
#include "compiler/driver/session/session-impl.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/canonical/identity-interner-set.h"
#include "compiler/identity/diagnostics/identity-diagnostic-projector.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface-diagnostic-projector.h"
#include "compiler/package/package-diagnostic.h"
#include "compiler/package/package-input-installer.h"
#include "compiler/package/verified-package-inputs.h"
#include "compiler/source/manager.h"
#include "compiler/workspace/graph/module-discovery.h"
#include "compiler/workspace/query/binding/incremental-binding-query-adapter.h"
#include "compiler/workspace/query/binding/incremental-package-graph-query-input.h"
#include "compiler/workspace/query/module-graph/incremental-module-resolution-query.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input.h"
#include "compiler/workspace/query/module-graph/module-graph-query.h"
#include "zc/core/encoding.h"
#include "zc/core/filesystem.h"
#include "zc/core/map.h"

namespace zomlang::compiler::driver {

namespace {
namespace source_query = identity::source_query;

zc::Vector<identity::ModulePathSegment> cloneModulePath(
    zc::ArrayPtr<const identity::ModulePathSegment> path) {
  zc::Vector<identity::ModulePathSegment> result(path.size());
  for (const auto& segment : path) { result.add(segment.clone()); }
  return result;
}

zc::Array<uint8_t> encodeStructuralModulePath(
    const identity::CrateKey& crate, zc::ArrayPtr<const identity::ModulePathSegment> path) {
  identity::CanonicalEncoder encoder;
  crate.encode(encoder);
  encoder.encodeSequenceSize(path.size());
  for (const auto& segment : path) { segment.encode(encoder); }
  return encoder.finish();
}

identity::CanonicalRelativePath parentDirectory(const identity::CanonicalRelativePath& path) {
  zc::Vector<identity::CanonicalPathSegment> segments;
  if (path.segments().size() != 0) {
    segments.reserve(path.segments().size() - 1);
    for (size_t index = 0; index + 1 < path.segments().size(); ++index) {
      segments.add(path.segments()[index].clone());
    }
  }
  return identity::CanonicalRelativePath::from(zc::mv(segments));
}

bool packageMatchesBase(const identity::PackageKey& package, const identity::PackageBaseKey& base) {
  return package.source() == base.source() && package.name() == base.name() &&
         package.version() == base.version();
}

zc::String packageSourceIdentifier(const identity::PackageKey& package,
                                   const identity::CanonicalRelativePath& path) {
  zc::String result = zc::str(package.name(), "/");
  for (size_t index = 0; index < path.segments().size(); ++index) {
    if (index != 0) { result = zc::str(result, "/"); }
    result = zc::str(result, path.segments()[index].text());
  }
  return result;
}

zc::String generatedSourceIdentifier(const identity::PackageKey& package,
                                     const identity::CanonicalRelativePath& path) {
  zc::String result = zc::str(package.name(), "/<generated>");
  for (const auto& segment : path.segments()) { result = zc::str(result, "/", segment.text()); }
  return result;
}

zc::Maybe<identity::SourceOriginKey> sourceOriginFor(const identity::PackageKey& package,
                                                     const identity::CanonicalRelativePath& path) {
  const auto& packageSource = package.source();
  switch (packageSource.kind()) {
    case identity::PackageSourceKind::LocalPath: {
      zc::Vector<identity::CanonicalPathSegment> segments;
      for (const auto& segment : packageSource.localPath().segments()) {
        segments.add(segment.clone());
      }
      for (const auto& segment : path.segments()) { segments.add(segment.clone()); }
      return identity::SourceOriginKey::localFile(identity::CanonicalWorkspaceRelativePath::from(
          packageSource.localPath().leadingParents(), zc::mv(segments)));
    }
    case identity::PackageSourceKind::Registry:
      return identity::SourceOriginKey::registryFile(package.clone(), path.clone());
    case identity::PackageSourceKind::Vcs:
      return identity::SourceOriginKey::vcsFile(package.clone(), path.clone());
  }
  ZC_UNREACHABLE
}

}  // namespace

struct VerifiedPackageSessionInput::Impl final {
  explicit Impl(package::InstalledPackageInputs&& inputs) noexcept : inputs(zc::mv(inputs)) {}

  package::InstalledPackageInputs inputs;
};

VerifiedPackageSessionInput::VerifiedPackageSessionInput(package::InstalledPackageInputs&& inputs)
    : impl(zc::heap<Impl>(zc::mv(inputs))) {}

VerifiedPackageSessionInput::~VerifiedPackageSessionInput() noexcept(false) = default;
VerifiedPackageSessionInput::VerifiedPackageSessionInput(VerifiedPackageSessionInput&&) noexcept =
    default;
VerifiedPackageSessionInput& VerifiedPackageSessionInput::operator=(
    VerifiedPackageSessionInput&&) noexcept = default;

zc::Maybe<VerifiedPackageSessionInput> VerifiedPackageSessionInput::from(
    package::VerifiedPackageCompilationRequest&& request,
    target::VerifiedTargetSelection&& hostTarget, target::VerifiedTargetSelection&& target,
    package::ResolutionOutput&& graph,
    zc::Vector<package::ResolvedPackageSourceSnapshot>&& snapshots) {
  auto result = package::verifyAndBuildPackageInputs(
      zc::mv(request), zc::mv(hostTarget), zc::mv(target), zc::mv(graph), zc::mv(snapshots));
  if (result.is<package::VerifyFailure>()) { return zc::none; }
  return VerifiedPackageSessionInput(zc::mv(result.get<package::InstalledPackageInputs>()));
}

CompilerSession::Impl::PackageWorkspace::PackageWorkspace()
    : stringPool(zc::heap<basic::StringPool>()),
      sourceManager(zc::heap<source::SourceManager>(*stringPool)) {}

bool CompilerSession::Impl::PackageWorkspace::stageParseSourceInputs(
    query::QueryDatabase& queryDatabase) {
  namespace incremental = workspace::incremental_binding_query;

  if (packageRequest == zc::none || packageGraph == zc::none || crateGraph == zc::none ||
      pendingSourceIdentities.size() == 0) {
    return false;
  }
  zc::Maybe<source_query::CanonicalCompilationOptions> compilationOptions;
  zc::Maybe<incremental::PackageRootSetKey> packageRoots;
  zc::Maybe<incremental::CanonicalPackageGraph> packageGraphInput;
  ZC_IF_SOME(request, packageRequest) {
    compilationOptions = workspace::module_graph_query::canonicalCompilationOptions(request);
    packageRoots = incremental::PackageRootSetKey::fromVerified(request);
  }
  ZC_IF_SOME(resolution, packageGraph) {
    ZC_IF_SOME(graph, crateGraph) {
      packageGraphInput = incremental::CanonicalPackageGraph::fromVerified(resolution, graph);
    }
  }
  if (compilationOptions == zc::none || packageRoots == zc::none || packageGraphInput == zc::none) {
    return false;
  }

  struct StagedSource final {
    StagedSource(source_query::StableSourceQueryKey&& key,
                 source_query::CanonicalSourceSnapshot&& snapshot) noexcept
        : key(zc::mv(key)), snapshot(zc::mv(snapshot)) {}
    StagedSource(StagedSource&&) noexcept = default;
    StagedSource& operator=(StagedSource&&) noexcept = default;
    ZC_DISALLOW_COPY(StagedSource);
    source_query::StableSourceQueryKey key;
    source_query::CanonicalSourceSnapshot snapshot;
  };

  struct StagedUserSources final {
    StagedUserSources(incremental::StableCrateQueryKey&& crate,
                      zc::Vector<source_query::StableSourceQueryKey>&& sources) noexcept
        : crate(zc::mv(crate)), sources(zc::mv(sources)) {}
    StagedUserSources(StagedUserSources&&) noexcept = default;
    StagedUserSources& operator=(StagedUserSources&&) noexcept = default;
    ZC_DISALLOW_COPY(StagedUserSources);
    incremental::StableCrateQueryKey crate;
    zc::Vector<source_query::StableSourceQueryKey> sources;
  };

  zc::TreeMap<zc::String, StagedSource> canonicalSources;
  zc::TreeMap<zc::String, identity::CrateKey> compilationCrates;
  zc::TreeMap<zc::String, StagedUserSources> userSources;
  zc::TreeMap<zc::String, StagedUserSources> coreSources;
  for (const auto& entry : pendingSourceIdentities) {
    auto key = source_query::StableSourceQueryKey::fromVerified(entry.value);
    auto snapshot = identity::ImmutableSourceSnapshot::from(
        entry.value.clone(), zc::heapArray(sourceManager->getEntireTextForBuffer(entry.key)));
    if (key == zc::none || snapshot == zc::none) { return false; }
    auto canonicalSnapshot =
        source_query::CanonicalSourceSnapshot::fromVerified(ZC_ASSERT_NONNULL(snapshot));
    if (canonicalSnapshot == zc::none) { return false; }
    auto stableSource = ZC_ASSERT_NONNULL(key).clone();
    auto sortKey = zc::encodeHex(ZC_ASSERT_NONNULL(key).canonicalSourceBytes());
    if (canonicalSources.find(sortKey) != zc::none) { return false; }
    canonicalSources.insert(
        zc::mv(sortKey),
        StagedSource(zc::mv(ZC_ASSERT_NONNULL(key)), zc::mv(ZC_ASSERT_NONNULL(canonicalSnapshot))));
    auto crateBytes = entry.value.crate().encode();
    auto crateSortKey = zc::encodeHex(crateBytes.asPtr());
    if (compilationCrates.find(crateSortKey) == zc::none) {
      compilationCrates.insert(zc::mv(crateSortKey), entry.value.crate().clone());
    }
    if (entry.value.crate().unit().kind() == identity::CompilationUnitKind::UserPackage) {
      auto userCrateSortKey = zc::encodeHex(crateBytes.asPtr());
      auto user = userSources.find(userCrateSortKey);
      if (user == zc::none) {
        auto stableCrate = incremental::StableCrateQueryKey::fromVerified(entry.value.crate());
        if (stableCrate == zc::none) { return false; }
        zc::Vector<source_query::StableSourceQueryKey> sources;
        sources.add(stableSource.clone());
        userSources.insert(
            zc::mv(userCrateSortKey),
            StagedUserSources(zc::mv(ZC_ASSERT_NONNULL(stableCrate)), zc::mv(sources)));
      } else {
        ZC_IF_SOME(value, user) { value.sources.add(stableSource.clone()); }
      }
    } else if (entry.value.crate().unit().kind() == identity::CompilationUnitKind::Toolchain) {
      auto coreCrateSortKey = zc::encodeHex(crateBytes.asPtr());
      auto core = coreSources.find(coreCrateSortKey);
      if (core == zc::none) {
        auto stableCrate = incremental::StableCrateQueryKey::fromVerified(entry.value.crate());
        if (stableCrate == zc::none) { return false; }
        zc::Vector<source_query::StableSourceQueryKey> sources;
        sources.add(stableSource.clone());
        coreSources.insert(
            zc::mv(coreCrateSortKey),
            StagedUserSources(zc::mv(ZC_ASSERT_NONNULL(stableCrate)), zc::mv(sources)));
      } else {
        ZC_IF_SOME(value, core) { value.sources.add(stableSource.clone()); }
      }
    }
  }

  auto opened = queryDatabase.beginInputTransaction(queryDatabase.snapshot().revision());
  if (!opened.isOpened()) { return false; }
  {
    auto transaction = zc::mv(opened).takeTransaction();
    for (const auto& prior : stagedSourceSnapshots) {
      auto key = zc::encodeHex(prior.canonicalSourceBytes());
      if (canonicalSources.find(key) == zc::none &&
          !transaction.erase<source_query::SourceSnapshotInput>(prior).isApplied()) {
        return false;
      }
    }
    for (const auto& prior : stagedCompilationOptions) {
      auto key = zc::encodeHex(prior.encode().asPtr());
      if (compilationCrates.find(key) == zc::none &&
          !transaction.erase<source_query::CompilationOptionsInput>(prior).isApplied()) {
        return false;
      }
    }
    for (const auto& prior : stagedUserSourceCrates) {
      auto key = zc::encodeHex(prior.canonicalCrateBytes());
      if (userSources.find(key) == zc::none &&
          !transaction.erase<incremental::UserPackageActiveSourcesInput>(prior).isApplied()) {
        return false;
      }
    }
    for (const auto& prior : stagedCoreSourceCrates) {
      auto key = zc::encodeHex(prior.canonicalCrateBytes());
      if (coreSources.find(key) == zc::none &&
          !transaction.erase<incremental::ToolchainCoreActiveSourcesInput>(prior).isApplied()) {
        return false;
      }
    }
    ZC_IF_SOME(prior, stagedPackageRoots) {
      if (prior != ZC_ASSERT_NONNULL(packageRoots) &&
          !transaction.erase<incremental::PackageGraphInput>(prior).isApplied()) {
        return false;
      }
    }
    for (const auto& entry : compilationCrates) {
      if (!transaction
               .set<source_query::CompilationOptionsInput>(entry.value,
                                                           ZC_ASSERT_NONNULL(compilationOptions))
               .isApplied()) {
        return false;
      }
    }
    for (const auto& entry : canonicalSources) {
      if (!transaction.set<source_query::SourceSnapshotInput>(entry.value.key, entry.value.snapshot)
               .isApplied()) {
        return false;
      }
    }
    ZC_IF_SOME(rootKey, packageRoots) {
      ZC_IF_SOME(graphValue, packageGraphInput) {
        if (!transaction.set<incremental::PackageGraphInput>(rootKey, graphValue).isApplied()) {
          return false;
        }
      }
    }
    for (auto& entry : userSources) {
      auto sources = incremental::CanonicalSourceSet::from(zc::mv(entry.value.sources));
      if (sources == zc::none || !transaction
                                      .set<incremental::UserPackageActiveSourcesInput>(
                                          entry.value.crate, ZC_ASSERT_NONNULL(sources))
                                      .isApplied()) {
        return false;
      }
    }
    for (auto& entry : coreSources) {
      auto sources = incremental::CanonicalSourceSet::from(zc::mv(entry.value.sources));
      if (sources == zc::none || !transaction
                                      .set<incremental::ToolchainCoreActiveSourcesInput>(
                                          entry.value.crate, ZC_ASSERT_NONNULL(sources))
                                      .isApplied()) {
        return false;
      }
    }
    if (!transaction.commit().isCommitted()) { return false; }
  }
  stagedSourceSnapshots.clear();
  stagedSourceSnapshots.reserve(canonicalSources.size());
  for (const auto& entry : canonicalSources) { stagedSourceSnapshots.add(entry.value.key.clone()); }
  stagedCompilationOptions.clear();
  stagedCompilationOptions.reserve(compilationCrates.size());
  for (const auto& entry : compilationCrates) { stagedCompilationOptions.add(entry.value.clone()); }
  stagedUserSourceCrates.clear();
  stagedUserSourceCrates.reserve(userSources.size());
  for (const auto& entry : userSources) { stagedUserSourceCrates.add(entry.value.crate.clone()); }
  stagedCoreSourceCrates.clear();
  stagedCoreSourceCrates.reserve(coreSources.size());
  for (const auto& entry : coreSources) { stagedCoreSourceCrates.add(entry.value.crate.clone()); }
  ZC_IF_SOME(rootKey, packageRoots) { stagedPackageRoots = rootKey.clone(); }
  return true;
}

zc::Maybe<source::BufferId> CompilerSession::Impl::PackageWorkspace::registerVerifiedSource(
    const identity::CrateKey& crate, const identity::CanonicalRelativePath& sourcePath,
    zc::ArrayPtr<const identity::ModulePathSegment> modulePath, bool& added) {
  added = false;
  if (modulePath.size() == 0 || packageRequest == zc::none) { return zc::none; }

  zc::Maybe<const package::ResolvedPackageSourceSnapshot&> selectedSnapshot;
  if (crate.unit().kind() != identity::CompilationUnitKind::UserPackage) { return zc::none; }
  const auto& package = crate.unit().userPackage();
  for (const auto& candidate : packageSnapshots) {
    if (!packageMatchesBase(package, candidate.package())) { continue; }
    if (selectedSnapshot != zc::none) { return zc::none; }
    selectedSnapshot = candidate;
  }
  if (selectedSnapshot == zc::none) { return zc::none; }

  auto origin = sourceOriginFor(package, sourcePath);
  if (origin == zc::none) { return zc::none; }
  ZC_IF_SOME(originValue, origin) {
    auto sourceKey = identity::SourceFileKey::from(crate.clone(), zc::mv(originValue));
    ZC_IF_SOME(snapshot, selectedSnapshot) {
      auto bytes = snapshot.snapshot().readVerifiedFile(sourcePath);
      if (!bytes.is<zc::Array<zc::byte>>()) { return zc::none; }
      return registerSource(zc::mv(sourceKey), modulePath, zc::mv(bytes.get<zc::Array<zc::byte>>()),
                            packageSourceIdentifier(package, sourcePath), added);
    }
  }
  return zc::none;
}

zc::Maybe<source::BufferId> CompilerSession::Impl::PackageWorkspace::registerGeneratedSource(
    const identity::CrateKey& crate, const package::VerifiedBuildScriptResult& result,
    identity::BuildScriptProducerKey producer, const identity::CanonicalRelativePath& sourcePath,
    zc::ArrayPtr<const identity::ModulePathSegment> modulePath, bool& added) {
  added = false;
  if (modulePath.size() == 0 || result.output().producerKey().digest() != producer.digest()) {
    return zc::none;
  }
  if (crate.unit().kind() != identity::CompilationUnitKind::UserPackage) { return zc::none; }
  const auto& package = crate.unit().userPackage();
  size_t matches = 0;
  for (const auto& file : result.run().outputs().files()) {
    if (file.path() != sourcePath) { continue; }
    ++matches;
  }
  if (matches != 1) { return zc::none; }
  auto bytes = result.run().outputSnapshot().readVerifiedFile(sourcePath);
  if (!bytes.is<zc::Array<zc::byte>>()) { return zc::none; }
  auto sourceKey = identity::SourceFileKey::from(
      crate.clone(), identity::SourceOriginKey::generatedFile(producer, sourcePath.clone()));
  return registerSource(zc::mv(sourceKey), modulePath, zc::mv(bytes.get<zc::Array<zc::byte>>()),
                        generatedSourceIdentifier(package, sourcePath), added);
}

zc::Maybe<source::BufferId> CompilerSession::Impl::PackageWorkspace::registerSource(
    identity::SourceFileKey&& sourceKey, zc::ArrayPtr<const identity::ModulePathSegment> modulePath,
    zc::Array<zc::byte>&& bytes, zc::String&& identifier, bool& added) {
  for (const auto& existing : pendingSourceIdentities) {
    if (existing.value != sourceKey) { continue; }
    auto existingPath = pendingModulePaths.find(existing.key);
    if (existingPath == zc::none) { return zc::none; }
    ZC_IF_SOME(pathValue, existingPath) {
      if (pathValue.asPtr() != modulePath) { return zc::none; }
    }
    return existing.key;
  }

  const auto buffer = sourceManager->addNewSourceBuffer(zc::mv(bytes), identifier);
  pendingSourceIdentities.upsert(buffer, zc::mv(sourceKey));
  pendingModulePaths.upsert(buffer, cloneModulePath(modulePath));
  added = true;
  return buffer;
}

bool CompilerSession::Impl::PackageWorkspace::installInstalledInputs(
    package::InstalledPackageInputs&& inputs) {
  if (packageRequest != zc::none || verifiedHostTarget != zc::none || verifiedTarget != zc::none ||
      packageGraph != zc::none || buildScriptPlan != zc::none || packageSnapshots.size() != 0 ||
      sourceManager->getManagedBufferIds().size() != 0) {
    return false;
  }
  packageRequest = zc::mv(inputs.request);
  verifiedHostTarget = zc::mv(inputs.hostTarget);
  verifiedTarget = zc::mv(inputs.target);
  packageGraph = zc::mv(inputs.graph);
  buildScriptPlan = zc::mv(inputs.buildScriptPlan);
  crateGraph = zc::mv(inputs.crateGraph);
  packageSnapshots = zc::mv(inputs.snapshots);
  return true;
}

zc::Maybe<const package::FinalizedCompilationRoot&>
CompilerSession::Impl::PackageWorkspace::compilationRoot(const identity::CrateKey& crate) const {
  if (crateGraph == zc::none) { return zc::none; }
  zc::Maybe<const package::FinalizedCompilationRoot&> selected;
  ZC_IF_SOME(graph, crateGraph) {
    for (const auto& root : graph.roots()) {
      if (root.crateKey() != crate) { continue; }
      if (selected != zc::none) { return zc::none; }
      selected = root;
    }
  }
  return selected;
}

zc::Maybe<const package::ResolvedPackageSourceSnapshot&>
CompilerSession::Impl::PackageWorkspace::packageSnapshot(
    const identity::PackageKey& package) const {
  zc::Maybe<const package::ResolvedPackageSourceSnapshot&> selected;
  for (const auto& candidate : packageSnapshots) {
    if (!packageMatchesBase(package, candidate.package())) { continue; }
    if (selected != zc::none) { return zc::none; }
    selected = candidate;
  }
  return selected;
}

bool CompilerSession::Impl::PackageWorkspace::discoverModuleSourceCandidate(
    const identity::CrateKey& crate, zc::ArrayPtr<const identity::ModulePathSegment> selectedPath,
    bool& addedAny) {
  if (selectedPath.size() == 0) { return false; }
  for (const auto& source : pendingSourceIdentities) {
    if (source.value.crate() != crate) { continue; }
    auto path = pendingModulePaths.find(source.key);
    if (path != zc::none && ZC_ASSERT_NONNULL(path).asPtr() == selectedPath) { return true; }
  }
  if (crate.unit().kind() == identity::CompilationUnitKind::Toolchain &&
      crate.unit().toolchain().component() == identity::ToolchainComponent::Core) {
    return true;
  }
  if (crate.unit().kind() != identity::CompilationUnitKind::UserPackage) { return false; }
  const auto& package = crate.unit().userPackage();
  auto root = compilationRoot(crate);
  auto snapshot = packageSnapshot(package);
  if (root == zc::none || snapshot == zc::none) { return false; }
  ZC_IF_SOME(rootValue, root) {
    if (selectedPath[0].text() != rootValue.crateKey().targetName()) { return true; }
    if (selectedPath.size() == 1) { return true; }
    ZC_IF_SOME(snapshotValue, snapshot) {
      const auto searchRoot = parentDirectory(rootValue.sourcePath());
      const auto moduleSuffix = selectedPath.slice(1, selectedPath.size());
      auto discovered = workspace::discoverModuleSource(snapshotValue.snapshot().record(),
                                                        searchRoot, moduleSuffix);
      if (discovered.is<workspace::InvalidModuleSourceRequest>()) { return false; }
      const auto registerPath = [&](const identity::CanonicalRelativePath& path) {
        bool added = false;
        auto registered = registerVerifiedSource(crate, path, selectedPath, added);
        if (registered == zc::none) { return false; }
        addedAny = addedAny || added;
        return true;
      };
      if (discovered.is<workspace::ResolvedModuleSource>()) {
        if (!registerPath(discovered.get<workspace::ResolvedModuleSource>().path())) {
          return false;
        }
      }
      if (discovered.is<workspace::AmbiguousModuleSource>()) {
        for (const auto& path : discovered.get<workspace::AmbiguousModuleSource>().paths()) {
          if (!registerPath(path)) { return false; }
        }
      }

      ZC_IF_SOME(results, buildScriptResults) {
        zc::Vector<identity::CanonicalPathSegment> noSegments;
        const auto generatedRoot = identity::CanonicalRelativePath::from(zc::mv(noSegments));
        for (size_t index = 0; index < results.results().size(); ++index) {
          const auto& planKey = results.planKeys()[index];
          const auto& result = results.results()[index];
          if (package != planKey.package()) { continue; }
          auto generated =
              workspace::discoverModuleSource(result.run().outputs(), generatedRoot, moduleSuffix);
          if (generated.is<workspace::InvalidModuleSourceRequest>()) { return false; }
          const auto registerGenerated = [&](const identity::CanonicalRelativePath& path) {
            bool added = false;
            auto registered = registerGeneratedSource(crate, result, planKey.producerKey(), path,
                                                      selectedPath, added);
            if (registered == zc::none) { return false; }
            addedAny = addedAny || added;
            return true;
          };
          if (generated.is<workspace::ResolvedModuleSource>() &&
              !registerGenerated(generated.get<workspace::ResolvedModuleSource>().path())) {
            return false;
          }
          if (generated.is<workspace::AmbiguousModuleSource>()) {
            for (const auto& path : generated.get<workspace::AmbiguousModuleSource>().paths()) {
              if (!registerGenerated(path)) { return false; }
            }
          }
        }
      }
      return true;
    }
  }
  return false;
}

bool CompilerSession::Impl::PackageWorkspace::discoverDependencies(
    const source::BufferId& requesterBuffer,
    zc::ArrayPtr<const workspace::StructuralModuleDependencyRequest> requests, bool& addedAny) {
  if (crateGraph == zc::none) { return false; }
  auto requesterSource = pendingSourceIdentities.find(requesterBuffer);
  auto requesterPath = pendingModulePaths.find(requesterBuffer);
  if (requesterSource == zc::none || requesterPath == zc::none) { return false; }

  struct DiscoveryTarget final {
    DiscoveryTarget(identity::CrateKey&& crate,
                    zc::Vector<identity::ModulePathSegment>&& path) noexcept
        : crate(zc::mv(crate)), path(zc::mv(path)) {}
    DiscoveryTarget(DiscoveryTarget&&) noexcept = default;
    DiscoveryTarget& operator=(DiscoveryTarget&&) noexcept = default;
    ZC_DISALLOW_COPY(DiscoveryTarget);
    identity::CrateKey crate;
    zc::Vector<identity::ModulePathSegment> path;
  };

  ZC_IF_SOME(sourceValue, requesterSource) {
    ZC_IF_SOME(pathValue, requesterPath) {
      auto requesterCrate = sourceValue.crate().clone();
      auto requesterModulePath = cloneModulePath(pathValue.asPtr());
      for (const auto& request : requests) {
        if (request.normalizedPath().size() == 0) { return false; }
        zc::TreeMap<zc::String, DiscoveryTarget> targets;
        const auto addTarget = [&](identity::CrateKey&& crate,
                                   zc::Vector<identity::ModulePathSegment>&& path) {
          if (path.size() == 0) { return false; }
          auto key = zc::encodeHex(encodeStructuralModulePath(crate, path.asPtr()).asPtr());
          if (targets.find(key) == zc::none) {
            targets.insert(zc::mv(key), DiscoveryTarget(zc::mv(crate), zc::mv(path)));
          }
          return true;
        };

        for (size_t prefixSize = requesterModulePath.size(); prefixSize != 0; --prefixSize) {
          zc::Vector<identity::ModulePathSegment> candidate(prefixSize +
                                                            request.normalizedPath().size());
          for (size_t index = 0; index < prefixSize; ++index) {
            candidate.add(requesterModulePath[index].clone());
          }
          for (const auto& segment : request.normalizedPath()) { candidate.add(segment.clone()); }
          if (!addTarget(requesterCrate.clone(), zc::mv(candidate))) { return false; }
        }
        if (!addTarget(requesterCrate.clone(), cloneModulePath(request.normalizedPath()))) {
          return false;
        }

        ZC_IF_SOME(graph, crateGraph) {
          for (const auto& edge : graph.edges()) {
            if (edge.consumer() != requesterCrate ||
                edge.origin().kind() != identity::CrateDependencyOriginKind::UserPackage ||
                request.normalizedPath()[0].text() != edge.origin().userPackageEdge().alias()) {
              continue;
            }
            zc::Vector<identity::ModulePathSegment> providerPath;
            auto rootSegment =
                identity::ModulePathSegment::fromCanonical(edge.provider().targetName());
            if (rootSegment == zc::none) { return false; }
            ZC_IF_SOME(value, rootSegment) { providerPath.add(zc::mv(value)); }
            for (size_t index = 1; index < request.normalizedPath().size(); ++index) {
              providerPath.add(request.normalizedPath()[index].clone());
            }
            if (!addTarget(edge.provider().clone(), zc::mv(providerPath))) { return false; }
          }
        }

        for (const auto& entry : targets) {
          if (!discoverModuleSourceCandidate(entry.value.crate, entry.value.path.asPtr(),
                                             addedAny)) {
            return false;
          }
        }
      }
    }
  }
  return true;
}

bool CompilerSession::Impl::internPackageAndCrateIdentities() {
  if (workspace.packageRequest == zc::none) { return true; }
  if (workspace.crateGraph == zc::none) {
    return rejectModuleGraph(binder::ModuleGraphIncidentPhase::InputStaging,
                             binder::ModuleGraphIncidentKind::MissingRequiredState,
                             binder::ModuleGraphIncidentProducer::Session);
  }

  zc::TreeMap<zc::String, identity::CompilationUnitIdentity> compilationUnits;
  zc::TreeMap<zc::String, identity::CrateKey> crates;
  const auto addCrate = [&](const identity::CrateKey& crate) {
    auto unitKey = zc::encodeHex(crate.unit().encode().asPtr());
    if (compilationUnits.find(unitKey) == zc::none) {
      compilationUnits.insert(zc::mv(unitKey), crate.unit().clone());
    }
    auto crateKey = zc::encodeHex(crate.encode().asPtr());
    if (crates.find(crateKey) != zc::none) { return false; }
    crates.insert(zc::mv(crateKey), crate.clone());
    return true;
  };
  ZC_IF_SOME(graph, workspace.crateGraph) {
    for (const auto& crate : graph.crates()) {
      if (!addCrate(crate)) { return false; }
    }
  }
  for (const auto& crate : workspace.projectedCoreCrates) {
    if (!addCrate(crate)) { return false; }
  }
  for (const auto& entry : compilationUnits) {
    if (!identityInterners()
             .internCompilationUnit(contextBrand, entry.value)
             .is<identity::CompilationUnitId>()) {
      return false;
    }
  }
  for (const auto& entry : crates) {
    if (!identityInterners().internCrate(contextBrand, entry.value).is<identity::CrateId>()) {
      return false;
    }
  }
  return true;
}

bool CompilerSession::Impl::internSourceIdentities() {
  if (workspace.packageRequest == zc::none) { return true; }
  if (workspace.pendingSourceIdentities.size() == 0 ||
      workspace.pendingSourceIdentities.size() !=
          workspace.sourceManager->getManagedBufferIds().size()) {
    return false;
  }

  zc::TreeMap<zc::String, source::BufferId> canonicalSources;
  for (const auto& entry : workspace.pendingSourceIdentities) {
    auto sortKey = zc::encodeHex(entry.value.encode().asPtr());
    if (canonicalSources.find(sortKey) != zc::none) { return false; }
    canonicalSources.insert(zc::mv(sortKey), entry.key);
  }
  for (const auto& entry : canonicalSources) {
    auto sourceKey = workspace.pendingSourceIdentities.find(entry.value);
    if (sourceKey == zc::none) { return false; }
    ZC_IF_SOME(value, sourceKey) {
      if (!identityInterners().internSourceFile(contextBrand, value).is<identity::SourceFileId>()) {
        return false;
      }
    }
  }
  return true;
}

zc::Maybe<identity::ModuleId> CompilerSession::Impl::moduleIdentity(const source::BufferId& buffer,
                                                                    ast::NodeId node) const {
  for (const auto& binding : workspace.moduleKeys) {
    if (binding.buffer == buffer && binding.node == node) {
      auto entry = identityInterners().module(binding.key);
      ZC_IF_SOME(value, entry) { return value.handle(); }
    }
  }
  return zc::none;
}

bool CompilerSession::Impl::internModuleIdentities() {
  if (workspace.packageRequest == zc::none) { return true; }

  struct PendingModule final {
    source::BufferId buffer;
    ast::NodeId node;
    identity::ModuleKey key;

    PendingModule(source::BufferId buffer, ast::NodeId node, identity::ModuleKey&& key)
        : buffer(zc::mv(buffer)), node(node), key(zc::mv(key)) {}
    PendingModule(PendingModule&&) noexcept = default;
    PendingModule& operator=(PendingModule&&) noexcept = default;
    ZC_DISALLOW_COPY(PendingModule);
  };

  zc::Vector<PendingModule> pending;
  for (const auto& parsedRecord : frontend.parsedModules) {
    const auto& buffer = parsedRecord.buffer();
    const auto& tree = parsedRecord.parsedModule().tree();
    auto inventoryValue = binder::DefinitionInventory::collect(tree);
    auto sourceKey = workspace.pendingSourceIdentities.find(buffer);
    auto selectedPath = workspace.pendingModulePaths.find(buffer);
    if (sourceKey == zc::none || selectedPath == zc::none || inventoryValue.modules().size() > 1) {
      return false;
    }
    ZC_IF_SOME(sourceValue, sourceKey) {
      if (identityInterners().sourceFile(sourceValue) == zc::none) { return false; }
      ZC_IF_SOME(pathValue, selectedPath) {
        if (pathValue.size() == 0) { return false; }
        zc::Vector<identity::ModulePathSegment> keyPath(pathValue.size());
        for (const auto& segment : pathValue) { keyPath.add(segment.clone()); }
        auto key = identity::ModuleKey::from(sourceValue.crate().clone(), zc::mv(keyPath));
        if (key == zc::none) { return false; }
        ast::NodeId moduleNode;
        if (inventoryValue.modules().size() == 1) {
          const auto& module = inventoryValue.modules()[0];
          auto declaredName =
              identity::ModulePathSegment::fromSource(tree.ident(module.declaredName));
          if (module.parentModuleNode || declaredName == zc::none) { return false; }
          bool nameMatches = false;
          bool declaresToolchainModuleRoot = false;
          ZC_IF_SOME(value, declaredName) {
            nameMatches = value == pathValue.back();
            zc::Vector<identity::ModulePathSegment> declaredPath;
            declaredPath.add(value.clone());
            declaresToolchainModuleRoot = diagnostics::ModuleRootArgument::fromCanonicalPath(
                                              zc::mv(declaredPath)) != zc::none;
          }
          if (!nameMatches && !declaresToolchainModuleRoot) {
            if (!collectSemanticDiagnostics(
                    binder::projectModuleDeclarationNameMismatch(parsedRecord.parsedModule(),
                                                                 ZC_ASSERT_NONNULL(key)),
                    diagnostics::DiagnosticIncidentProducer::Binder)) {
              return false;
            }
            return false;
          }
          moduleNode = module.node;
        }
        ZC_IF_SOME(value, key) {
          auto retained = value.clone();
          if (!identityInterners().internModule(contextBrand, value).is<identity::ModuleId>()) {
            return false;
          }
          pending.add(PendingModule(buffer, moduleNode, zc::mv(retained)));
        }
      }
    }
  }
  for (const auto& module : pending) {
    if (identityInterners().module(module.key) == zc::none) { return false; }
    workspace.moduleKeys.add(
        PackageWorkspace::ModuleKeyBinding{module.buffer, module.node, module.key.clone()});
  }
  return true;
}

bool CompilerSession::Impl::stageVerifiedModuleGraphInputs(
    const binder::StructuralModuleResolver& resolver,
    zc::ArrayPtr<const binder::ModuleDependencyRequest> requests,
    zc::ArrayPtr<const binder::ParsedModuleGraphInput> parsedModuleInputs) {
  namespace graph_query = workspace::module_graph_query;
  namespace resolution_query = workspace::incremental_module_resolution_query;

  if (workspace.packageRequest == zc::none || workspace.packageGraph == zc::none ||
      workspace.crateGraph == zc::none || workspace.corePolicyTemplate == zc::none ||
      resolver.catalog().size() == 0) {
    return false;
  }

  struct CatalogAccumulator final {
    CatalogAccumulator(identity::CrateKey&& crate,
                       zc::Vector<graph_query::SelectedModuleRecord>&& entries) noexcept
        : crate(zc::mv(crate)), entries(zc::mv(entries)) {}
    CatalogAccumulator(CatalogAccumulator&&) noexcept = default;
    CatalogAccumulator& operator=(CatalogAccumulator&&) noexcept = default;
    ZC_DISALLOW_COPY(CatalogAccumulator);

    identity::CrateKey crate;
    zc::Vector<graph_query::SelectedModuleRecord> entries;
  };

  zc::TreeMap<zc::String, CatalogAccumulator> catalogAccumulators;
  for (const auto& entry : resolver.catalog()) {
    const auto crateBytes = entry.key.crate().encode();
    auto crateSlot = zc::encodeHex(crateBytes.asPtr());
    auto accumulator = catalogAccumulators.find(crateSlot);
    if (accumulator == zc::none) {
      zc::Vector<graph_query::SelectedModuleRecord> entries;
      entries.add(graph_query::SelectedModuleRecord(entry.key.clone(), entry.source.clone()));
      catalogAccumulators.insert(zc::mv(crateSlot),
                                 CatalogAccumulator(entry.key.crate().clone(), zc::mv(entries)));
    } else {
      ZC_IF_SOME(value, accumulator) {
        value.entries.add(
            graph_query::SelectedModuleRecord(entry.key.clone(), entry.source.clone()));
      }
    }
  }

  zc::Vector<graph_query::SelectedModuleCatalog> catalogs(catalogAccumulators.size());
  for (auto& entry : catalogAccumulators) {
    auto catalog = graph_query::SelectedModuleCatalog::from(zc::mv(entry.value.crate),
                                                            zc::mv(entry.value.entries));
    if (catalog == zc::none) { return false; }
    catalogs.add(zc::mv(ZC_ASSERT_NONNULL(catalog)));
  }

  const auto sourceDigest =
      [&](const identity::SourceFileKey& source) -> zc::Maybe<const identity::Sha256Digest&> {
    zc::Maybe<const identity::Sha256Digest&> found;
    for (const auto& parsed : frontend.parsedModules) {
      if (parsed.parsedModule().source() != source) { continue; }
      if (found != zc::none) { return zc::none; }
      found = parsed.parsedModule().contentDigest();
    }
    return found;
  };

  zc::Vector<graph_query::DetachedModuleDependencySiteSet> dependencySites(
      resolver.catalog().size());
  for (const auto& entry : resolver.catalog()) {
    auto digest = sourceDigest(entry.source);
    if (digest == zc::none) { return false; }
    zc::Vector<graph_query::DetachedModuleDependencySite> sites;
    for (const auto& request : requests) {
      if (request.key().requester() != entry.key || request.isPrelude()) { continue; }
      graph_query::DetachedModuleDependencySiteKind kind;
      switch (request.kind()) {
        case identity::ModuleDependencyKind::Import:
          kind = graph_query::DetachedModuleDependencySiteKind::Import;
          break;
        case identity::ModuleDependencyKind::ForeignReexport:
          kind = graph_query::DetachedModuleDependencySiteKind::ForeignReexport;
          break;
        case identity::ModuleDependencyKind::ModuleAlias:
          kind = graph_query::DetachedModuleDependencySiteKind::ModuleAlias;
          break;
        case identity::ModuleDependencyKind::Prelude:
          return false;
      }
      for (const auto& syntax : request.syntaxSites()) {
        auto site = graph_query::DetachedModuleDependencySite::from(
            kind, cloneModulePath(request.normalizedPath()), syntax.schemaPreorderOrdinal);
        if (site == zc::none) { return false; }
        sites.add(zc::mv(ZC_ASSERT_NONNULL(site)));
      }
    }
    auto siteSet = graph_query::DetachedModuleDependencySiteSet::from(
        entry.key.clone(), entry.source.clone(), ZC_ASSERT_NONNULL(digest), zc::mv(sites));
    if (siteSet == zc::none) { return false; }
    dependencySites.add(zc::mv(ZC_ASSERT_NONNULL(siteSet)));
  }

  zc::Vector<identity::RequesterModuleAncestry> ancestries(
      resolver.requesterAncestryInputs().size());
  for (const auto& ancestry : resolver.requesterAncestryInputs()) {
    ancestries.add(ancestry.clone());
  }

  zc::Vector<resolution_query::CanonicalModuleSearchRoots> searchRoots(catalogs.size());
  for (const auto& catalog : catalogs) {
    auto roots = resolution_query::CanonicalModuleSearchRoots::fromVerified(
        catalog.crate(), resolver.searchRootInputs());
    if (roots == zc::none) { return false; }
    searchRoots.add(zc::mv(ZC_ASSERT_NONNULL(roots)));
  }

  zc::TreeMap<zc::String, resolution_query::CanonicalModuleCatalogBucket> bucketMap;
  const auto addBucket = [&](const identity::CrateKey& crate,
                             zc::ArrayPtr<const identity::ModulePathSegment> path) {
    auto bucket = resolver.catalogPathBucketInput(crate, path);
    if (bucket == zc::none) { return false; }
    const auto encoded = ZC_ASSERT_NONNULL(bucket).key().encode();
    auto key = zc::encodeHex(encoded.asPtr());
    if (bucketMap.find(key) == zc::none) {
      bucketMap.insert(zc::mv(key), resolution_query::CanonicalModuleCatalogBucket::fromVerified(
                                        ZC_ASSERT_NONNULL(bucket)));
    }
    return true;
  };
  for (const auto& catalog : catalogs) {
    for (const auto& selected : catalog.entries()) {
      if (!addBucket(selected.module().crate(), selected.module().path())) { return false; }
    }
  }
  for (const auto& request : requests) {
    if (request.isPrelude() || request.normalizedPath().size() == 0) { return false; }
    zc::Maybe<const identity::RequesterModuleAncestry&> selectedAncestry;
    for (const auto& ancestry : resolver.requesterAncestryInputs()) {
      if (ancestry.requester() != request.key().requester()) { continue; }
      if (selectedAncestry != zc::none) { return false; }
      selectedAncestry = ancestry;
    }
    if (selectedAncestry == zc::none) { return false; }
    ZC_IF_SOME(ancestry, selectedAncestry) {
      for (const auto& ancestor : ancestry.ancestry()) {
        auto path = cloneModulePath(ancestor.path());
        for (const auto& segment : request.normalizedPath()) { path.add(segment.clone()); }
        if (!addBucket(request.key().requester().crate(), path.asPtr())) { return false; }
      }
    }
    if (!addBucket(request.key().requester().crate(), request.normalizedPath())) { return false; }
    ZC_IF_SOME(aliasText, request.key().dependencyAlias()) {
      zc::Maybe<const binder::ModuleDependencyAliasRoot&> aliasRoot;
      for (const auto& candidate : resolver.dependencyAliasRootInputs()) {
        if (candidate.requester != request.key().requester().crate() ||
            candidate.alias.text() != aliasText) {
          continue;
        }
        if (aliasRoot != zc::none) { return false; }
        aliasRoot = candidate;
      }
      if (aliasRoot == zc::none) { return false; }
      ZC_IF_SOME(root, aliasRoot) {
        auto path = cloneModulePath(root.target.path());
        for (size_t index = 1; index < request.normalizedPath().size(); ++index) {
          path.add(request.normalizedPath()[index].clone());
        }
        if (!addBucket(root.target.crate(), path.asPtr())) { return false; }
      }
    }
  }

  zc::TreeMap<zc::String, graph_query::ConfiguredDependencyAlias> aliasMap;
  for (const auto& request : requests) {
    if (request.isPrelude() || request.normalizedPath().size() == 0) { return false; }
    auto alias = identity::DependencyAlias::fromCanonical(request.normalizedPath().front().text());
    if (alias == zc::none) { return false; }
    auto key = resolution_query::DependencyAliasRootQueryKey::from(
        request.key().requester().crate().clone(), ZC_ASSERT_NONNULL(alias).clone());
    if (key == zc::none) { return false; }
    auto target = resolution_query::ExplicitModuleTarget::absent();
    for (const auto& candidate : resolver.dependencyAliasRootInputs()) {
      if (candidate.requester == request.key().requester().crate() &&
          candidate.alias.text() == ZC_ASSERT_NONNULL(alias).text()) {
        if (target.target() != zc::none) { return false; }
        target = resolution_query::ExplicitModuleTarget::present(candidate.target.clone());
      }
    }
    const auto encoded = ZC_ASSERT_NONNULL(key).encode();
    auto sortKey = zc::encodeHex(encoded.asPtr());
    auto prior = aliasMap.find(sortKey);
    if (prior == zc::none) {
      aliasMap.insert(zc::mv(sortKey), graph_query::ConfiguredDependencyAlias{
                                           zc::mv(ZC_ASSERT_NONNULL(key)), zc::mv(target)});
    } else {
      ZC_IF_SOME(value, prior) {
        const auto before = value.target.target();
        const auto after = target.target();
        if ((before == zc::none) != (after == zc::none)) { return false; }
        ZC_IF_SOME(existing, before) {
          if (existing != ZC_ASSERT_NONNULL(after)) { return false; }
        }
      }
    }
  }
  zc::Vector<graph_query::ConfiguredDependencyAlias> aliases(aliasMap.size());
  for (auto& entry : aliasMap) { aliases.add(zc::mv(entry.value)); }

  zc::Vector<graph_query::ConfiguredCratePrelude> preludes(catalogs.size());
  for (const auto& catalog : catalogs) {
    auto target = resolution_query::ExplicitModuleTarget::absent();
    if (catalog.crate().unit().kind() != identity::CompilationUnitKind::Toolchain) {
      auto projected = identity::projectToolchainCoreCrate(catalog.crate());
      if (projected == zc::none) { return false; }
      zc::Maybe<identity::ModuleKey> selectedPrelude;
      for (const auto& candidateCatalog : catalogs) {
        if (candidateCatalog.crate() != ZC_ASSERT_NONNULL(projected)) { continue; }
        for (const auto& selected : candidateCatalog.entries()) {
          if (selected.module().path().size() != 2 ||
              selected.module().path()[0].text() != "core"_zc ||
              selected.module().path()[1].text() != "prelude"_zc) {
            continue;
          }
          if (selectedPrelude != zc::none) { return false; }
          selectedPrelude = selected.module().clone();
        }
      }
      if (selectedPrelude == zc::none) { return false; }
      if (!addBucket(ZC_ASSERT_NONNULL(selectedPrelude).crate(),
                     ZC_ASSERT_NONNULL(selectedPrelude).path())) {
        return false;
      }
      target = resolution_query::ExplicitModuleTarget::present(
          zc::mv(ZC_ASSERT_NONNULL(selectedPrelude)));
    }
    preludes.add(graph_query::ConfiguredCratePrelude{catalog.crate().clone(), zc::mv(target)});
  }

  zc::Vector<resolution_query::CanonicalModuleCatalogBucket> buckets(bucketMap.size());
  for (auto& entry : bucketMap) { buckets.add(zc::mv(entry.value)); }

  zc::Maybe<workspace::incremental_binding_query::CompilationRootSetQueryKey> contextRoots;
  ZC_IF_SOME(request, workspace.packageRequest) {
    contextRoots = workspace::incremental_binding_query::CompilationRootSetQueryKey::fromVerified(
        request, workspace.projectedCoreCrates.asPtr());
  }
  if (contextRoots == zc::none) { return false; }

  // Construct the CompleteCompilationContextAuthority from the staged inputs.
  // This replaces the deleted bootstrap transaction that previously set this input.
  zc::Maybe<source_query::CanonicalCompilationOptions> canonicalOptions;
  zc::Maybe<workspace::incremental_binding_query::PackageRootSetKey> packageRootSet;
  zc::Maybe<workspace::incremental_binding_query::CanonicalPackageGraph> canonicalPackageGraph;
  ZC_IF_SOME(request, workspace.packageRequest) {
    canonicalOptions = workspace::module_graph_query::canonicalCompilationOptions(request);
    packageRootSet = workspace::incremental_binding_query::PackageRootSetKey::fromVerified(request);
  }
  ZC_IF_SOME(resolution, workspace.packageGraph) {
    ZC_IF_SOME(graph, workspace.crateGraph) {
      canonicalPackageGraph =
          workspace::incremental_binding_query::CanonicalPackageGraph::fromVerified(resolution,
                                                                                    graph);
    }
  }
  if (canonicalOptions == zc::none || packageRootSet == zc::none ||
      canonicalPackageGraph == zc::none) {
    return false;
  }

  zc::Vector<identity::CrateKey> userRootCrates;
  ZC_IF_SOME(request, workspace.packageRequest) {
    ZC_IF_SOME(graph, workspace.crateGraph) {
      for (const auto& root : graph.roots()) {
        size_t matchingRequests = 0;
        for (const auto& requested : request.roots()) {
          if (root.packageKey() == requested.packageKey() &&
              root.crateKey().targetKind() == requested.targetKind() &&
              root.crateKey().targetName() == requested.targetName()) {
            ++matchingRequests;
          }
        }
        if (matchingRequests > 1) { return false; }
        if (matchingRequests == 1) { userRootCrates.add(root.crateKey().clone()); }
      }
    }
  }

  zc::Vector<graph_query::CompilationOptionsEntry> optionEntries;
  ZC_IF_SOME(graph, workspace.crateGraph) {
    for (const auto& crate : graph.crates()) {
      optionEntries.add(graph_query::CompilationOptionsEntry::from(
          crate.clone(), ZC_ASSERT_NONNULL(canonicalOptions).clone()));
    }
  }
  for (const auto& core : workspace.projectedCoreCrates) {
    optionEntries.add(graph_query::CompilationOptionsEntry::from(
        core.clone(), ZC_ASSERT_NONNULL(canonicalOptions).clone()));
  }

  zc::Vector<graph_query::ModuleSearchRootsEntry> searchRootEntries;
  for (const auto& roots : searchRoots) {
    searchRootEntries.add(
        graph_query::ModuleSearchRootsEntry::from(roots.crate().clone(), roots.clone()));
  }

  const graph_query::CompleteCompilationContextSources contextSources{
      ZC_ASSERT_NONNULL(workspace.packageRequest),
      ZC_ASSERT_NONNULL(packageRootSet),
      ZC_ASSERT_NONNULL(canonicalPackageGraph),
      userRootCrates.asPtr(),
      workspace.projectedCoreCrates.asPtr(),
      optionEntries.asPtr(),
      searchRootEntries.asPtr(),
      ZC_ASSERT_NONNULL(workspace.corePolicyTemplate)};
  auto contextAuthority =
      graph_query::CompleteCompilationContextAuthority::fromVerified(contextSources);
  if (contextAuthority == zc::none) { return false; }

  const graph_query::ModuleGraphInputTransactionAuthority authority{
      ZC_ASSERT_NONNULL(workspace.packageRequest), ZC_ASSERT_NONNULL(workspace.corePolicyTemplate),
      resolver, parsedModuleInputs};
  const auto expectedPreviousRevision = queryDatabase.snapshot().revision();
  const auto priorLedger = graph_query::VerifiedModuleGraphInputLedger::empty();
  zc::Vector<identity::CrateKey> projectedCoreCratesCopy(workspace.projectedCoreCrates.size());
  for (const auto& crate : workspace.projectedCoreCrates) {
    projectedCoreCratesCopy.add(crate.clone());
  }
  auto prepared = graph_query::VerifiedModuleGraphInputTransaction::prepare(
      authority, expectedPreviousRevision, ZC_ASSERT_NONNULL(contextRoots).clone(),
      zc::mv(projectedCoreCratesCopy), zc::mv(catalogs), zc::mv(dependencySites),
      zc::mv(ancestries), zc::mv(buckets), zc::mv(searchRoots), zc::mv(aliases), zc::mv(preludes),
      priorLedger);
  if (prepared == zc::none) { return false; }
  auto commit = ZC_ASSERT_NONNULL(prepared).commit(queryDatabase);
  if (!commit.isCommitted()) { return false; }
  workspace.stagedCompilationRoots = zc::mv(ZC_ASSERT_NONNULL(contextRoots));

  // Stage the CompleteCompilationContextAuthorityInput required by final snapshot admission.
  {
    auto opened = queryDatabase.beginInputTransaction(queryDatabase.snapshot().revision());
    if (!opened.isOpened()) { return false; }
    auto transaction = zc::mv(opened).takeTransaction();
    auto mutation = transaction.set<graph_query::CompleteCompilationContextAuthorityInput>(
        ZC_ASSERT_NONNULL(workspace.stagedCompilationRoots), ZC_ASSERT_NONNULL(contextAuthority));
    if (!mutation.isApplied()) { return false; }
    if (!transaction.commit().isCommitted()) { return false; }
  }

  const auto authorityStagingSnapshot = queryDatabase.snapshot();
  auto graph = authorityStagingSnapshot.get<graph_query::ModuleGraph>(
      ZC_ASSERT_NONNULL(workspace.stagedCompilationRoots));
  auto scc = authorityStagingSnapshot.get<graph_query::ModuleGraphScc>(
      ZC_ASSERT_NONNULL(workspace.stagedCompilationRoots));
  if (!graph.isRuntimeFailure() && graph.kind() == query::QueryValueKind::SemanticFailure) {
    auto dependencyFailure =
        graph_query::ModuleDependencyFailureRecord::decodeCanonical(graph.semanticFailureBytes());
    if (dependencyFailure == zc::none) { return false; }
    for (const auto& request : requests) {
      if (request.key() != ZC_ASSERT_NONNULL(dependencyFailure).request()) { continue; }
      for (const auto& parsed : frontend.parsedModules) {
        const auto syntax = binder::DefinitionInventory::collect(parsed.parsedModule().tree());
        if (syntax.modules().size() > 1) { return false; }
        const auto moduleNode =
            syntax.modules().size() == 1 ? syntax.modules()[0].node : ast::NodeId();
        auto module = moduleIdentity(parsed.buffer(), moduleNode);
        if (module == zc::none || ZC_ASSERT_NONNULL(module) != request.requester()) { continue; }
        if (!collectSemanticDiagnostics(
                binder::projectModuleDependencyResolutionFailure(
                    parsed.parsedModule(), request,
                    ZC_ASSERT_NONNULL(dependencyFailure).kind() ==
                        graph_query::ModuleDependencyFailureKind::Ambiguous),
                diagnostics::DiagnosticIncidentProducer::Binder)) {
          return false;
        }
        return false;
      }
    }
    return false;
  }
  if (graph.isRuntimeFailure() || scc.isRuntimeFailure() ||
      graph.kind() != query::QueryValueKind::Value || scc.kind() != query::QueryValueKind::Value ||
      scc.value().hasCycle(graph.value())) {
    return false;
  }
  return true;
}

bool CompilerSession::Impl::stageMaterializedModuleGraphInputs() {
  if (workspace.packageRequest == zc::none) { return true; }
  if (workspace.crateGraph == zc::none) { return false; }
  const auto rejectInvariant = [&](binder::ModuleGraphIncidentKind kind =
                                       binder::ModuleGraphIncidentKind::InvalidDependencyGraph) {
    return rejectModuleGraph(binder::ModuleGraphIncidentPhase::InputStaging, kind,
                             binder::ModuleGraphIncidentProducer::Session);
  };
  if (workspace.moduleKeys.size() == 0) {
    return rejectInvariant(binder::ModuleGraphIncidentKind::MissingRequiredState);
  }

  zc::TreeMap<zc::String, size_t> canonicalBindings;
  zc::TreeMap<zc::String, size_t> canonicalCrates;
  for (size_t index = 0; index < workspace.moduleKeys.size(); ++index) {
    const auto& binding = workspace.moduleKeys[index];
    if (identityInterners().module(binding.key) == zc::none) {
      return rejectInvariant(binder::ModuleGraphIncidentKind::VerificationFailed);
    }
    auto moduleSortKey = zc::encodeHex(binding.key.encode().asPtr());
    if (canonicalBindings.find(moduleSortKey) != zc::none) {
      return rejectInvariant(binder::ModuleGraphIncidentKind::DuplicateCanonicalIdentity);
    }
    canonicalBindings.insert(zc::mv(moduleSortKey), index);

    auto crateSortKey = zc::encodeHex(binding.key.crate().encode().asPtr());
    if (canonicalCrates.find(crateSortKey) == zc::none) {
      canonicalCrates.insert(zc::mv(crateSortKey), index);
    }
  }
  if (canonicalBindings.size() != workspace.moduleKeys.size() || canonicalCrates.size() == 0) {
    return rejectInvariant(binder::ModuleGraphIncidentKind::InvalidDependencyGraph);
  }

  zc::Vector<binder::ModuleSearchRoot> searchRoots(canonicalCrates.size());
  for (const auto& entry : canonicalCrates) {
    const auto& binding = workspace.moduleKeys[entry.value];
    const auto& crate = binding.key.crate();
    if (crate.unit().kind() == identity::CompilationUnitKind::Toolchain) {
      if (workspace.corePolicyTemplate == zc::none) {
        return rejectInvariant(binder::ModuleGraphIncidentKind::MissingRequiredState);
      }
      ZC_IF_SOME(policyTemplate, workspace.corePolicyTemplate) {
        auto root =
            binder::ModuleSearchRoot::toolchainCore(crate.clone(), policyTemplate.revision());
        if (root == zc::none) {
          return rejectInvariant(binder::ModuleGraphIncidentKind::VerificationFailed);
        }
        searchRoots.add(zc::mv(ZC_ASSERT_NONNULL(root)));
      }
      continue;
    }
    const auto& package = crate.unit().userPackage();
    auto root = workspace.compilationRoot(crate);
    if (root == zc::none) {
      return rejectInvariant(binder::ModuleGraphIncidentKind::MissingRequiredState);
    }
    ZC_IF_SOME(rootValue, root) {
      const auto packageRelativeRoot = parentDirectory(rootValue.sourcePath());
      switch (package.source().kind()) {
        case identity::PackageSourceKind::LocalPath: {
          zc::Vector<identity::CanonicalPathSegment> workspaceSegments;
          for (const auto& segment : package.source().localPath().segments()) {
            workspaceSegments.add(segment.clone());
          }
          for (const auto& segment : packageRelativeRoot.segments()) {
            workspaceSegments.add(segment.clone());
          }
          searchRoots.add(binder::ModuleSearchRoot::workspace(
              crate.clone(),
              identity::CanonicalWorkspaceRelativePath::from(
                  package.source().localPath().leadingParents(), zc::mv(workspaceSegments))));
          break;
        }
        case identity::PackageSourceKind::Registry:
        case identity::PackageSourceKind::Vcs:
          searchRoots.add(binder::ModuleSearchRoot::package(crate.clone(), package.clone(),
                                                            packageRelativeRoot.clone()));
          break;
      }
      ZC_IF_SOME(results, workspace.buildScriptResults) {
        for (size_t index = 0; index < results.results().size(); ++index) {
          const auto& planKey = results.planKeys()[index];
          const auto& result = results.results()[index];
          if (package != planKey.package()) { continue; }
          zc::Vector<identity::CanonicalPathSegment> noSegments;
          searchRoots.add(binder::ModuleSearchRoot::generated(
              crate.clone(), result.output().producerKey(),
              identity::CanonicalRelativePath::from(zc::mv(noSegments))));
        }
      }
    }
  }

  zc::Vector<binder::ModuleGraphModule> modules(canonicalBindings.size());
  zc::Vector<binder::ParsedModuleGraphInput> parsedInputs(canonicalBindings.size());
  zc::Vector<binder::StructuralModuleCatalogEntry> catalog(canonicalBindings.size());
  zc::Vector<binder::RequesterModuleAncestryCandidate> requesterAncestry(canonicalBindings.size());
  for (const auto& entry : canonicalBindings) {
    const auto& binding = workspace.moduleKeys[entry.value];
    zc::Maybe<size_t> parsedRecordIndex;
    for (size_t index = 0; index < frontend.parsedModules.size(); ++index) {
      if (frontend.parsedModules[index].buffer() != binding.buffer) { continue; }
      if (parsedRecordIndex != zc::none) {
        return rejectInvariant(binder::ModuleGraphIncidentKind::DuplicateCanonicalIdentity);
      }
      parsedRecordIndex = index;
    }
    if (parsedRecordIndex == zc::none) {
      return rejectInvariant(binder::ModuleGraphIncidentKind::MissingRequiredState);
    }
    size_t selectedParsedRecordIndex = 0;
    ZC_IF_SOME(value, parsedRecordIndex) { selectedParsedRecordIndex = value; }
    const auto& parsedRecord = frontend.parsedModules[selectedParsedRecordIndex];

    auto module = identityInterners().module(binding.key);
    if (module == zc::none) {
      return rejectInvariant(binder::ModuleGraphIncidentKind::VerificationFailed);
    }
    ZC_IF_SOME(moduleValue, module) {
      const auto moduleId = moduleValue.handle();
      modules.add(binder::ModuleGraphModule(binding.key.clone(), moduleId));
      parsedInputs.add(binder::ParsedModuleGraphInput{moduleId, parsedRecord.parsedModule()});
      catalog.add(binder::StructuralModuleCatalogEntry(
          binding.key.clone(), moduleId,
          frontend.parsedModules[selectedParsedRecordIndex].parsedModule().source().clone()));

      zc::Vector<identity::ModuleKey> ancestry;
      ancestry.add(binding.key.clone());
      zc::Vector<identity::ModulePathSegment> currentPath = cloneModulePath(binding.key.path());
      while (currentPath.size() > 1) {
        currentPath.removeLast();
        zc::Maybe<identity::ModuleKey> parent;
        for (const auto& candidate : canonicalBindings) {
          const auto& candidateValue = workspace.moduleKeys[candidate.value].key;
          if (candidateValue.crate() != binding.key.crate() ||
              candidateValue.path() != currentPath.asPtr()) {
            continue;
          }
          if (parent != zc::none) {
            return rejectInvariant(binder::ModuleGraphIncidentKind::DuplicateCanonicalIdentity);
          }
          parent = candidateValue.clone();
        }
        if (parent == zc::none) {
          parent = identity::ModuleKey::from(binding.key.crate().clone(),
                                             cloneModulePath(currentPath.asPtr()));
        }
        if (parent == zc::none) {
          return rejectInvariant(binder::ModuleGraphIncidentKind::VerificationFailed);
        }
        ZC_IF_SOME(parentValue, parent) { ancestry.add(zc::mv(parentValue)); }
      }
      requesterAncestry.add(
          binder::RequesterModuleAncestryCandidate(binding.key.clone(), zc::mv(ancestry)));
    }
  }
  bool sourceRejected = false;
  for (size_t index = 0; index < modules.size(); ++index) {
    auto failure = binder::ModuleGraphSourceFailureBuilder::buildToolchainModuleRootReserved(
        modules[index], parsedInputs[index]);
    ZC_IF_SOME(value, failure) {
      if (!collectSemanticDiagnostics(
              binder::projectModuleGraphSourceFailure(parsedInputs[index].parsedModule, value),
              diagnostics::DiagnosticIncidentProducer::Binder)) {
        return rejectInvariant(binder::ModuleGraphIncidentKind::MaterializationFailed);
      }
      sourceRejected = true;
    }
  }
  zc::Vector<binder::ModuleSourceSnapshotRevision> sourceSnapshots(parsedInputs.size());
  for (const auto& parsed : parsedInputs) {
    sourceSnapshots.add(binder::ModuleSourceSnapshotRevision(parsed.parsedModule.source().clone(),
                                                             parsed.parsedModule.contentDigest()));
  }
  zc::Vector<binder::GeneratedModuleSourceRevision> generatedSourceRevisions;
  ZC_IF_SOME(results, workspace.buildScriptResults) {
    generatedSourceRevisions.reserve(results.results().size());
    for (const auto& result : results.results()) {
      generatedSourceRevisions.add(binder::GeneratedModuleSourceRevision(
          result.output().producerKey(), result.run().outputs().digest()));
    }
  }
  zc::Vector<binder::ModuleDependencyAliasRoot> dependencyAliasRoots;
  ZC_IF_SOME(resolvedCrates, workspace.crateGraph) {
    for (const auto& edge : resolvedCrates.edges()) {
      zc::Maybe<identity::ModuleKey> providerRoot;
      for (const auto& binding : workspace.moduleKeys) {
        const auto& candidateValue = binding.key;
        if (candidateValue.crate() != edge.provider() || candidateValue.path().size() != 1 ||
            candidateValue.path()[0].text() != edge.provider().targetName()) {
          continue;
        }
        if (providerRoot != zc::none) {
          return rejectInvariant(binder::ModuleGraphIncidentKind::DuplicateCanonicalIdentity);
        }
        providerRoot = candidateValue.clone();
      }
      if (edge.origin().kind() != identity::CrateDependencyOriginKind::UserPackage) { continue; }
      auto alias =
          identity::DependencyAlias::fromCanonical(edge.origin().userPackageEdge().alias());
      if (alias == zc::none) {
        return rejectInvariant(binder::ModuleGraphIncidentKind::VerificationFailed);
      }
      if (providerRoot == zc::none) {
        return rejectInvariant(binder::ModuleGraphIncidentKind::MissingRequiredState);
      }
      ZC_IF_SOME(rootValue, providerRoot) {
        ZC_IF_SOME(aliasValue, alias) {
          dependencyAliasRoots.add(binder::ModuleDependencyAliasRoot(
              edge.consumer().clone(), zc::mv(aliasValue), zc::mv(rootValue)));
        }
      }
    }
    for (const auto& consumer : resolvedCrates.crates()) {
      if (consumer.unit().kind() != identity::CompilationUnitKind::UserPackage) { continue; }
      auto projected = identity::projectToolchainCoreCrate(consumer);
      auto coreAlias = identity::DependencyAlias::fromCanonical("core"_zc);
      if (projected == zc::none || coreAlias == zc::none) {
        return rejectInvariant(binder::ModuleGraphIncidentKind::VerificationFailed);
      }
      zc::Maybe<identity::ModuleKey> projectedRoot;
      for (const auto& binding : workspace.moduleKeys) {
        const auto& candidateValue = binding.key;
        if (candidateValue.crate() != ZC_ASSERT_NONNULL(projected) ||
            candidateValue.path().size() != 1 || candidateValue.path()[0].text() != "core"_zc) {
          continue;
        }
        if (projectedRoot != zc::none) {
          return rejectInvariant(binder::ModuleGraphIncidentKind::DuplicateCanonicalIdentity);
        }
        projectedRoot = candidateValue.clone();
      }
      if (projectedRoot == zc::none) {
        return rejectInvariant(binder::ModuleGraphIncidentKind::MissingRequiredState);
      }
      dependencyAliasRoots.add(
          binder::ModuleDependencyAliasRoot(consumer.clone(), zc::mv(ZC_ASSERT_NONNULL(coreAlias)),
                                            zc::mv(ZC_ASSERT_NONNULL(projectedRoot))));
    }
  }
  auto resolverResult = binder::StructuralModuleResolver::freeze(
      contextBrand,
      binder::ModuleResolutionEnvironmentRecord(
          zc::mv(searchRoots), zc::mv(sourceSnapshots), zc::mv(generatedSourceRevisions),
          zc::mv(dependencyAliasRoots), zc::mv(requesterAncestry)),
      zc::mv(catalog));
  if (!resolverResult.is<binder::StructuralModuleResolver>()) {
    const auto& failure = resolverResult.get<binder::ModuleResolutionInvariantFact>();
    ZC_REQUIRE(incidents.add(binder::ModuleGraphDiagnosticProjector::project(
                   failure, binder::ModuleGraphIncidentProducer::StructuralResolver)),
               "module graph incident set capacity must cover the registered inventory");
    return false;
  }
  auto resolver = zc::mv(resolverResult.get<binder::StructuralModuleResolver>());
  zc::Vector<binder::ModuleDependencyRequest> requests;
  for (const auto& parsed : parsedInputs) {
    auto derived = binder::ModuleDependencyRequestDeriver::derive(parsed.module,
                                                                  parsed.parsedModule, resolver);
    if (!derived.is<zc::Vector<binder::ModuleDependencyRequest>>()) {
      const auto& failure = derived.get<binder::ModuleResolutionInvariantFact>();
      ZC_REQUIRE(incidents.add(binder::ModuleGraphDiagnosticProjector::project(
                     failure, binder::ModuleGraphIncidentProducer::DependencyDeriver)),
                 "module graph incident set capacity must cover the registered inventory");
      return false;
    }
    auto derivedRequests = zc::mv(derived.get<zc::Vector<binder::ModuleDependencyRequest>>());
    for (auto& request : derivedRequests) { requests.add(zc::mv(request)); }
  }
  if (!stageVerifiedModuleGraphInputs(resolver, requests.asPtr(), parsedInputs.asPtr())) {
    if (diagnosticCollector.hasErrors()) { return false; }
    return rejectInvariant(binder::ModuleGraphIncidentKind::QueryContractViolation);
  }
  if (sourceRejected) { return false; }
  return true;
}

zc::Maybe<source::BufferId> CompilerSession::addVerifiedPackageRoot(
    const package::FinalizedCompilationRoot& root) {
  if (impl->workspace.packageRequest == zc::none || impl->workspace.crateGraph == zc::none) {
    return zc::none;
  }
  bool admittedRoot = false;
  ZC_IF_SOME(graph, impl->workspace.crateGraph) {
    for (const auto& candidate : graph.roots()) {
      if (candidate.packageKey() != root.packageKey() || candidate.crateKey() != root.crateKey() ||
          candidate.sourcePath() != root.sourcePath()) {
        continue;
      }
      if (admittedRoot) { return zc::none; }
      admittedRoot = true;
    }
  }
  if (!admittedRoot) { return zc::none; }

  auto rootModule = identity::ModulePathSegment::fromCanonical(root.crateKey().targetName());
  if (rootModule == zc::none) { return zc::none; }
  zc::Vector<identity::ModulePathSegment> selectedPath;
  ZC_IF_SOME(segment, rootModule) { selectedPath.add(zc::mv(segment)); }
  bool added = false;
  auto registered = impl->workspace.registerVerifiedSource(root.crateKey(), root.sourcePath(),
                                                           selectedPath.asPtr(), added);
  if (!added) { return zc::none; }
  return registered;
}

zc::MemoryResource& CompilerSession::getPackageResolutionMemoryResource() noexcept {
  return impl->workspace.packageResolutionMemory;
}

bool CompilerSession::installVerifiedPackageInput(VerifiedPackageSessionInput&& input) {
  if (input.impl.get() == nullptr) { return false; }
  return impl->workspace.installInstalledInputs(zc::mv(input.impl->inputs));
}

bool CompilerSession::installVerifiedPackageInput(package::InstalledPackageInputs&& inputs) {
  return impl->workspace.installInstalledInputs(zc::mv(inputs));
}

bool CompilerSession::installCoreSources(zc::Vector<CoreSourceInput>&& coreSources) {
  const auto reject = [&](core::CoreSessionInvariantKind kind) {
    return impl->recordCoreIncident(kind);
  };
  if (impl->workspace.packageRequest == zc::none || impl->workspace.crateGraph == zc::none ||
      impl->workspace.coreSourceInputs.size() != 0) {
    return reject(core::CoreSessionInvariantKind::InvalidInstallationState);
  }
  auto policyTemplate = source::core::initialCoreMarkerPolicyTemplate();
  if (policyTemplate == zc::none) {
    return reject(core::CoreSessionInvariantKind::InvalidInstallationState);
  }

  zc::Vector<identity::CrateKey> projectedCoreCrates;
  ZC_IF_SOME(graph, impl->workspace.crateGraph) {
    for (const auto& consumer : graph.crates()) {
      auto projected = identity::projectToolchainCoreCrate(consumer);
      if (projected == zc::none) {
        return reject(core::CoreSessionInvariantKind::CoreCrateProjectionRejected);
      }
      bool retained = false;
      for (const auto& candidate : projectedCoreCrates) {
        if (candidate == ZC_ASSERT_NONNULL(projected)) {
          retained = true;
          break;
        }
      }
      if (!retained) { projectedCoreCrates.add(zc::mv(ZC_ASSERT_NONNULL(projected))); }
    }
  }
  if (projectedCoreCrates.empty()) {
    return reject(core::CoreSessionInvariantKind::CoreCrateProjectionRejected);
  }

  const auto& coreCrate = projectedCoreCrates[0];
  const auto toolchain = coreCrate.unit().toolchain();
  for (const auto& input : coreSources) {
    auto pathSegments = input.filePath.split('/');
    zc::Vector<identity::CanonicalPathSegment> canonicalSegments;
    for (auto& segment : pathSegments) {
      auto canonical = identity::CanonicalPathSegment::fromCanonical(segment.asPtr());
      if (canonical == zc::none) {
        return reject(core::CoreSessionInvariantKind::CoreSourceRegistrationRejected);
      }
      canonicalSegments.add(zc::mv(ZC_ASSERT_NONNULL(canonical)));
    }
    auto canonicalPath = identity::CanonicalRelativePath::from(zc::mv(canonicalSegments));
    auto origin = identity::SourceOriginKey::coreFile(toolchain, canonicalPath.clone());
    auto sourceKey = identity::SourceFileKey::from(coreCrate.clone(), zc::mv(origin));

    auto moduleSegments = input.modulePath.split('.');
    zc::Vector<identity::ModulePathSegment> modulePath;
    for (auto& segment : moduleSegments) {
      auto moduleSegment = identity::ModulePathSegment::fromCanonical(segment.asPtr());
      if (moduleSegment == zc::none) {
        return reject(core::CoreSessionInvariantKind::CoreSourceRegistrationRejected);
      }
      modulePath.add(zc::mv(ZC_ASSERT_NONNULL(moduleSegment)));
    }

    bool added = false;
    auto identifier = zc::str("<toolchain-core>/", input.filePath);
    auto registered = impl->workspace.registerSource(zc::mv(sourceKey), modulePath.asPtr(),
                                                     zc::heapArray<zc::byte>(input.bytes),
                                                     zc::mv(identifier), added);
    if (registered == zc::none || !added) {
      return reject(core::CoreSessionInvariantKind::CoreSourceRegistrationRejected);
    }
  }

  impl->workspace.coreSourceInputs = zc::mv(coreSources);
  impl->workspace.projectedCoreCrates = zc::mv(projectedCoreCrates);
  impl->workspace.corePolicyTemplate = zc::mv(policyTemplate);
  return true;
}

zc::Maybe<const package::VerifiedPackageCompilationRequest&>
CompilerSession::getPackageCompilationRequest() const noexcept {
  ZC_IF_SOME(request, impl->workspace.packageRequest) { return request; }
  return zc::none;
}

zc::ArrayPtr<const package::FinalizedCompilationRoot>
CompilerSession::getFinalizedCompilationRoots() const noexcept {
  ZC_IF_SOME(graph, impl->workspace.crateGraph) { return graph.roots(); }
  return zc::ArrayPtr<const package::FinalizedCompilationRoot>();
}

zc::Maybe<const package::VerifiedCrateGraph&> CompilerSession::getVerifiedCrateGraph()
    const noexcept {
  ZC_IF_SOME(graph, impl->workspace.crateGraph) { return graph; }
  return zc::none;
}

zc::ArrayPtr<const package::VerifiedPreparatoryCrateGraph>
CompilerSession::getVerifiedPreparatoryCrateGraphs() const noexcept {
  return impl->workspace.preparatoryCrateGraphs;
}

zc::Maybe<const target::VerifiedTargetSelection&> CompilerSession::getVerifiedHostTarget()
    const noexcept {
  ZC_IF_SOME(target, impl->workspace.verifiedHostTarget) { return target; }
  return zc::none;
}

zc::Maybe<const target::VerifiedTargetSelection&> CompilerSession::getVerifiedTarget()
    const noexcept {
  ZC_IF_SOME(target, impl->workspace.verifiedTarget) { return target; }
  return zc::none;
}

zc::Maybe<const package::ResolutionOutput&> CompilerSession::getResolvedPackageGraph()
    const noexcept {
  ZC_IF_SOME(graph, impl->workspace.packageGraph) { return graph; }
  return zc::none;
}

zc::ArrayPtr<const package::ResolvedPackageSourceSnapshot>
CompilerSession::getResolvedPackageSnapshots() const noexcept {
  return impl->workspace.packageSnapshots;
}

zc::Maybe<package::MaterializationIssue> CompilerSession::finishResolvedPackageSnapshots() {
  zc::Maybe<package::MaterializationIssue> firstIssue;
  for (auto& snapshot : impl->workspace.packageSnapshots) {
    ZC_IF_SOME(issue, snapshot.finish()) {
      if (firstIssue == zc::none) { firstIssue = issue; }
    }
  }
  impl->workspace.packageSnapshots.clear();
  return firstIssue;
}

zc::Maybe<package::BuildScriptIssue> CompilerSession::executeBuildScripts(
    package::BuildScriptPlanExecutor& executor) {
  if (impl->workspace.packageRequest == zc::none ||
      impl->workspace.verifiedHostTarget == zc::none ||
      impl->workspace.verifiedTarget == zc::none || impl->workspace.packageGraph == zc::none ||
      impl->workspace.packageSnapshots.size() == 0 || impl->workspace.buildScriptPlan == zc::none ||
      impl->workspace.crateGraph == zc::none || impl->workspace.buildScriptResults != zc::none) {
    return package::BuildScriptIssue::BuildResultIntegrityViolation;
  }

  ZC_IF_SOME(plan, impl->workspace.buildScriptPlan) {
    zc::Vector<package::VerifiedBuildScriptResult> completed(plan.nodes().size());
    zc::Vector<package::VerifiedPreparatoryCrateGraph> preparatoryGraphs(plan.nodes().size());
    for (const auto& node : plan.nodes()) {
      bool packageFound = false;
      ZC_IF_SOME(graph, impl->workspace.packageGraph) {
        for (const auto& selected : graph.packages()) {
          if (selected.key() == node.key().preparatory().package()) {
            packageFound = true;
            break;
          }
        }
      }
      if (!packageFound ||
          node.key().preparatory().targetName() != node.contract().target().name()) {
        return package::BuildScriptIssue::BuildResultIntegrityViolation;
      }
    }
    for (const auto nodeIndex : plan.executionOrder()) {
      const auto& node = plan.nodes()[nodeIndex];
      ZC_IF_SOME(request, impl->workspace.packageRequest) {
        ZC_IF_SOME(resolution, impl->workspace.packageGraph) {
          auto graph = package::VerifiedPreparatoryCrateGraph::build(request, node, resolution,
                                                                     plan, completed);
          if (!graph.is<package::VerifiedPreparatoryCrateGraph>()) {
            return package::BuildScriptIssue::BuildResultIntegrityViolation;
          }
          auto executed = executor.execute(
              node, graph.get<package::VerifiedPreparatoryCrateGraph>(), completed);
          if (executed.is<package::BuildScriptIssue>()) {
            return executed.get<package::BuildScriptIssue>();
          }
          auto result = zc::mv(executed.get<package::VerifiedBuildScriptResult>());
          if (result.output().producerKey().digest() !=
              node.key().preparatory().producerKey().digest()) {
            return package::BuildScriptIssue::BuildResultIntegrityViolation;
          }
          preparatoryGraphs.add(zc::mv(graph.get<package::VerifiedPreparatoryCrateGraph>()));
          completed.add(zc::mv(result));
        }
      }
    }

    zc::Vector<identity::PreparatoryBuildScriptKey> planKeys(plan.nodes().size());
    for (const auto& node : plan.nodes()) { planKeys.add(node.key().preparatory().clone()); }
    auto results = package::VerifiedBuildScriptResultSet::from(zc::mv(planKeys), zc::mv(completed));
    if (results.is<package::BuildResultIntegrityViolation>()) {
      return package::BuildScriptIssue::BuildResultIntegrityViolation;
    }
    auto& value = results.get<package::VerifiedBuildScriptResultSet>();
    impl->workspace.preparatoryCrateGraphs = zc::mv(preparatoryGraphs);
    impl->workspace.buildScriptResults = zc::mv(value);
    return zc::none;
  }
  return package::BuildScriptIssue::BuildResultIntegrityViolation;
}

zc::Maybe<const package::VerifiedBuildScriptPlan&> CompilerSession::getBuildScriptPlan()
    const noexcept {
  ZC_IF_SOME(plan, impl->workspace.buildScriptPlan) { return plan; }
  return zc::none;
}

zc::Maybe<const package::VerifiedBuildScriptResultSet&> CompilerSession::getBuildScriptResults()
    const noexcept {
  ZC_IF_SOME(results, impl->workspace.buildScriptResults) { return results; }
  return zc::none;
}

}  // namespace zomlang::compiler::driver
