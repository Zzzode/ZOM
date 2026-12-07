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

#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>

#include <cstdlib>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/ir/diagnostics/ir-diagnostic-projector.h"
#include "compiler/package/lockfile.h"
#include "compiler/package/source-record.h"
#include "compiler/package/workspace-loader.h"
#include "compiler/package/workspace-package-resolver.h"
#include "compiler/target/target-registry.h"
#include "compiler/type/core-distribution.h"
#include "tools/zomc/zomc-internal.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"

namespace zomlang::compiler::utils {

zc::Maybe<zc::Path> currentExecutablePath(const zc::Filesystem& filesystem) {
#if defined(__linux__)
  size_t capacity = 256;
  for (;;) {
    zc::Vector<char> path;
    path.resize(capacity);
    const ssize_t length = readlink("/proc/self/exe", path.begin(), path.size());
    if (length <= 0) return zc::none;
    if (static_cast<size_t>(length) < path.size()) {
      path[static_cast<size_t>(length)] = '\0';
      return filesystem.getCurrentPath().eval(zc::StringPtr(path.begin()));
    }
    if (capacity > static_cast<size_t>(-1) / 2) return zc::none;
    capacity *= 2;
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  if (_NSGetExecutablePath(nullptr, &size) != -1 || size == 0) { return zc::none; }
  zc::Vector<char> path(size);
  path.resize(size);
  if (_NSGetExecutablePath(path.begin(), &size) != 0 || size == 0) { return zc::none; }
  char* resolved = realpath(path.begin(), nullptr);
  if (resolved == nullptr) { return zc::none; }
  auto evaluated = filesystem.getCurrentPath().eval(zc::StringPtr(resolved));
  free(resolved);
  return evaluated;
#else
  (void)filesystem;
  return zc::none;
#endif
}

namespace {

struct HostTargetConfiguration final {
  zc::StringPtr architecture;
  zc::StringPtr vendor;
  zc::StringPtr operatingSystem;
  zc::StringPtr environment;
  zc::StringPtr triple;
  zc::StringPtr dataLayout;
  target::ObjectFormat objectFormat;
};

constexpr HostTargetConfiguration kLinuxX86{
    "x86_64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "x86_64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    target::ObjectFormat::Elf};
constexpr HostTargetConfiguration kLinuxArm{
    "aarch64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "aarch64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    target::ObjectFormat::Elf};
constexpr HostTargetConfiguration kDarwinX86{
    "x86_64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "x86_64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    target::ObjectFormat::MachO};
constexpr HostTargetConfiguration kDarwinArm{
    "aarch64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "aarch64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    target::ObjectFormat::MachO};

HostTargetConfiguration hostTargetConfiguration() {
#if defined(__aarch64__) || defined(__arm64__)
#if defined(__APPLE__)
  return kDarwinArm;
#elif defined(__linux__)
  return kLinuxArm;
#else
#error "The compiler host target must have a registered profile."
#endif
#elif defined(__x86_64__)
#if defined(__APPLE__)
  return kDarwinX86;
#elif defined(__linux__)
  return kLinuxX86;
#else
#error "The compiler host target must have a registered profile."
#endif
#elif defined(__i386__) && defined(__linux__)
  return {
      "i686"_zc,
      "unknown"_zc,
      "linux"_zc,
      "gnu"_zc,
      "i686-unknown-linux-gnu"_zc,
      "e-m:e-p:32:32-p270:32:32-p271:32:32-p272:64:64-i128:128-f64:32:64-f80:32-n8:16:32-S128"_zc,
      target::ObjectFormat::Elf};
#else
#error "The compiler host target must have a registered profile."
#endif
}

template <typename Scalar>
static Scalar requireScalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_UNREACHABLE;
}

static identity::CanonicalTargetSpecificationKey semanticProjection(
    const HostTargetConfiguration& config, uint32_t pointerWidth) {
  zc::Vector<identity::TargetFeatureName> features;
  auto sortedFeatures = identity::SortedTargetFeatureSet::from(zc::mv(features));
  ZC_IF_SOME(featureValues, sortedFeatures) {
    auto projection = identity::CanonicalTargetSpecificationKey::from(
        requireScalar<identity::TargetComponentName>(config.architecture),
        requireScalar<identity::TargetComponentName>(config.vendor),
        requireScalar<identity::TargetComponentName>(config.operatingSystem),
        requireScalar<identity::TargetComponentName>(config.environment),
        requireScalar<identity::TargetComponentName>("zom"_zc), pointerWidth,
        identity::Endianness::Little, zc::mv(featureValues));
    ZC_IF_SOME(value, projection) { return zc::mv(value); }
  }
  ZC_UNREACHABLE;
}

}  // namespace

target::TargetRegistrySnapshot CompilerMain::targetRegistry() {
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  // Builds one registered profile record from a target configuration. The
  // The host profile defaults to "host". Explicit profiles use target triples.
  auto addProfile = [&](const HostTargetConfiguration& config, zc::StringPtr profileName,
                        uint32_t pointerWidth) {
    zc::Vector<target::CanonicalTargetFeature> backendFeatures;
    auto specification = target::CanonicalTargetSpec::from(
        config.triple, config.dataLayout, "generic"_zc, zc::mv(backendFeatures), "zom"_zc,
        target::BackendPanicStrategy::Abort, config.objectFormat);
    auto name = target::RegisteredTargetProfileName::from(profileName);
    ZC_IF_SOME(profileNameValue, name) {
      ZC_IF_SOME(specificationValue, specification) {
        zc::Vector<identity::TargetFeatureName> semanticFeatures;
        zc::Vector<target::CanonicalTargetSpec> specifications;
        specifications.add(zc::mv(specificationValue));
        auto profile = target::RegisteredTargetProfileRecord::from(
            zc::mv(profileNameValue), semanticProjection(config, pointerWidth),
            zc::mv(semanticFeatures), zc::mv(specifications));
        ZC_IF_SOME(profileValue, profile) {
          profiles.add(zc::mv(profileValue));
          return;
        }
      }
    }
    ZC_UNREACHABLE;
  };

  const auto host = hostTargetConfiguration();
  addProfile(host, "host"_zc, static_cast<uint32_t>(sizeof(void*) * 8));
  for (const auto& config : {kLinuxX86, kLinuxArm, kDarwinX86, kDarwinArm}) {
    addProfile(config, config.triple, 64);
  }

  auto hostName = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(hostProfileName, hostName) {
    auto registry = target::TargetRegistrySnapshot::from(zc::mv(hostProfileName), zc::mv(profiles));
    ZC_IF_SOME(value, registry) { return zc::mv(value); }
  }
  ZC_UNREACHABLE;
}

target::RegisteredTargetService CompilerMain::packageTargetService(
    const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_IF_SOME(value, service) { return zc::mv(value); }
  ZC_UNREACHABLE;
}

zc::MainBuilder::Validity CompilerMain::diagnoseTargetSelectionIssue(
    target::TargetSelectionVerificationIssue issue,
    target::PackagePanicStrategy requestedPanicStrategy) {
  if (issue == target::TargetSelectionVerificationIssue::CapabilityUnavailable) {
    if (requestedPanicStrategy == target::PackagePanicStrategy::Unwind) {
      return operationalFailure("target"_zc, "panic-unwind-unsupported"_zc);
    }
    return operationalFailure("target"_zc, "capability-unavailable"_zc);
  }
  ZC_REQUIRE(commandIncidents.add(ir::IrDiagnosticProjector::project(issue)),
             "target-selection incident must fit the registered inventory");
  reportSessionIncident();
  return true;
}

zc::Maybe<zc::Vector<driver::CoreSourceInput>> CompilerMain::readCoreSources(
    const zc::Filesystem& filesystem) const {
  try {
    auto executable = currentExecutablePath(filesystem);
    if (executable == zc::none) { return zc::none; }
    // The core library is a standard ZOM package rooted at share/zom/core/.
    // Its Zom.toml manifest declares the lib target whose path locates the
    // source tree, so the compiler discovers core sources the same way it
    // would for any user project.
    const auto packageRoot = ZC_ASSERT_NONNULL(executable)
                                 .parent()
                                 .parent()
                                 .append(zc::Path({"share"_zc, "zom"_zc, "core"_zc}));
    auto packageDir = filesystem.getRoot().tryOpenSubdir(packageRoot);
    if (packageDir == zc::none) { return zc::none; }
    auto& dir = ZC_ASSERT_NONNULL(packageDir);
    auto manifestSource = dir->openFile(zc::Path("Zom.toml"_zc))->readAllText();
    auto inventory = package::PackageSourceInventory::walk(*dir);
    if (inventory == zc::none) { return zc::none; }
    zc::Vector<identity::CanonicalPathSegment> manifestSegments;
    auto manifestSegment = identity::CanonicalPathSegment::fromSource("Zom.toml"_zc);
    if (manifestSegment == zc::none) { return zc::none; }
    manifestSegments.add(zc::mv(ZC_ASSERT_NONNULL(manifestSegment)));
    auto manifestPath = identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(manifestSegments));
    package::ManifestParser parser;
    auto parsed = parser.parseWorkspaceManifest(zc::mv(manifestPath), manifestSource,
                                                ZC_ASSERT_NONNULL(inventory));
    if (parsed.is<package::ManifestFailure>()) { return zc::none; }
    const auto& manifest = parsed.get<package::NormalizedManifest>();
    if (!manifest.hasLibrary()) { return zc::none; }
    // The lib path is package-root-relative (e.g. "src/core.zom"). Its
    // parent directory is the source root for recursive collection.
    zc::Path libRelativePath(nullptr);
    for (const auto& segment : manifest.library().path().segments()) {
      libRelativePath = zc::mv(libRelativePath).append(segment.text());
    }
    auto sourceRoot = packageRoot.append(libRelativePath.parent());
    auto sourceDir = filesystem.getRoot().tryOpenSubdir(sourceRoot);
    if (sourceDir == zc::none) { return zc::none; }
    zc::Vector<driver::CoreSourceInput> sources;
    ZC_IF_SOME(root, sourceDir) { collectCoreSources(*root, ""_zc, sources); }
    if (sources.empty()) { return zc::none; }
    return zc::mv(sources);
  } catch (const zc::Exception&) { return zc::none; }
}

void CompilerMain::collectCoreSources(const zc::ReadableDirectory& directory, zc::StringPtr prefix,
                                      zc::Vector<driver::CoreSourceInput>& sources) const {
  for (const auto& entry : directory.listEntries()) {
    auto path = prefix.size() == 0 ? zc::str(entry.name) : zc::str(prefix, "/"_zc, entry.name);
    if (entry.type == zc::FsNode::Type::DIRECTORY) {
      auto subdir = directory.tryOpenSubdir(zc::Path::parse(entry.name));
      ZC_IF_SOME(child, subdir) { collectCoreSources(*child, path, sources); }
      continue;
    }
    if (entry.type != zc::FsNode::Type::FILE) { continue; }
    if (!path.endsWith(".zom"_zc)) { continue; }
    auto file = directory.openFile(zc::Path::parse(entry.name));
    auto bytes = file->readAllBytes();
    auto modulePath = zc::heapString(path.slice(0, path.size() - 4));
    auto dottedModulePath = modulePath.replace("/"_zc, "."_zc);
    sources.add(driver::CoreSourceInput{zc::mv(dottedModulePath), zc::mv(path), zc::mv(bytes)});
  }
}

zc::Maybe<package::InstalledPackageInputs> CompilerMain::resolvePackageInput(
    const zc::Filesystem& filesystem, zc::PathPtr workspaceRoot,
    const package::NormalizedPackageCompilationRequest& normalizedRequest,
    package::VerifiedPackageCompilationRequest&& request,
    target::VerifiedTargetSelection&& verifiedHostTarget,
    target::VerifiedTargetSelection&& verifiedTarget,
    const package::NormalizedWorkspace& workspace) {
  auto& resolverMemory = session->getPackageResolutionMemoryResource();
  auto snapshotParent =
      filesystem.getRoot().tryOpenSubdir(workspaceRoot.parent(), zc::WriteMode::MODIFY);
  if (snapshotParent == zc::none) {
    reportOperationalFailure("package-materialization"_zc, "fresh-directory-create-failed"_zc);
    return zc::none;
  }
  zc::Own<const zc::Directory> snapshotParentDirectory;
  ZC_IF_SOME(directory, snapshotParent) { snapshotParentDirectory = zc::mv(directory); }
  package::ReplacementFreshSourceDirectoryFactory factory(*snapshotParentDirectory);

  auto resolved = package::resolveWorkspacePackageInput(
      filesystem, workspaceRoot, resolverMemory, normalizedRequest, zc::mv(request),
      zc::mv(verifiedHostTarget), zc::mv(verifiedTarget), workspace, factory);
  ZC_SWITCH_ONEOF(resolved) {
    ZC_CASE_ONEOF(inputs, package::InstalledPackageInputs) { return zc::mv(inputs); }
    ZC_CASE_ONEOF(failure, package::ResolveFailure) {
      emitResolveFailure(failure);
      return zc::none;
    }
    ZC_CASE_ONEOF(failure, package::VerifyFailure) {
      reportOperationalFailure("package-verification"_zc, package::verifyFailureDisplay(failure));
      return zc::none;
    }
  }
  ZC_UNREACHABLE;
}

// Reports each source-less workspace-resolution failure on the operational rail.
void CompilerMain::emitResolveFailure(const package::ResolveFailure& failure) {
  ZC_SWITCH_ONEOF(failure) {
    ZC_CASE_ONEOF(materialization, package::SourceMaterializationFailed) {
      reportOperationalFailure("package-materialization"_zc,
                               package::materializationIssueDisplay(materialization.issue));
    }
    ZC_CASE_ONEOF(_, package::SnapshotParentUnavailable) {
      reportOperationalFailure("package-materialization"_zc, "fresh-directory-create-failed"_zc);
    }
    ZC_CASE_ONEOF(_, package::PackageNameOrVersionInvalid) {
      reportOperationalFailure("package-resolution"_zc, "package-name-or-version-invalid"_zc);
    }
    ZC_CASE_ONEOF(_, package::LocalRecordRejected) {
      reportOperationalFailure("package-resolution"_zc, "local-record-rejected"_zc);
    }
    ZC_CASE_ONEOF(_, package::LockReadFailed) {
      reportOperationalFailure("package-resolution"_zc, "lock-read-failed"_zc);
    }
    ZC_CASE_ONEOF(_, package::LockTrustDomainMismatch) {
      reportOperationalFailure("package-resolution"_zc, "lock-trust-domain-mismatch"_zc);
    }
    ZC_CASE_ONEOF(_, package::LockedResolveFailed) {
      reportOperationalFailure("package-resolution"_zc, "locked-resolve-failed"_zc);
    }
    ZC_CASE_ONEOF(_, package::LockWriteFailed) {
      reportOperationalFailure("package-resolution"_zc, "lock-write-failed"_zc);
    }
    ZC_CASE_ONEOF(_, package::ResolveFailed) {
      reportOperationalFailure("package-resolution"_zc, "resolve-failed"_zc);
    }
  }
}

}  // namespace zomlang::compiler::utils
