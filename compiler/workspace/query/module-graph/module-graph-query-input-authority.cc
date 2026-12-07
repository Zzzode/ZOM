// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/package/package-compilation-request.h"
#include "compiler/query/query-database.h"
#include "compiler/type/core-distribution.h"
#include "compiler/workspace/query/binding/active-definition-authority-query.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input-internal.h"
#include "zc/core/debug.h"
#include "zc/core/string.h"

namespace zomlang::compiler::workspace::module_graph_query {

using detail::decodeCrate;
using detail::frame;
using detail::kMaximumCanonicalInputSequenceRecords;
using detail::kMaximumCanonicalInputValueBytes;
using detail::sameCrate;
using detail::sortByBytes;
using detail::unframeCanonicalInput;

zc::Maybe<identity::source_query::CanonicalCompilationOptions> canonicalCompilationOptions(
    const package::VerifiedPackageCompilationRequest& request) {
  identity::CanonicalEncoder hostEncoder;
  request.hostTarget().encode(hostEncoder);
  auto host = hostEncoder.finish();
  identity::CanonicalEncoder targetEncoder;
  request.target().encode(targetEncoder);
  auto target = targetEncoder.finish();
  return identity::source_query::CanonicalCompilationOptions::fromCanonicalSelections(
      zc::mv(host), zc::mv(target), request.languageOptions().useUnicode,
      request.languageOptions().allowDollarIdentifiers,
      request.languageOptions().supportRegexLiterals);
}

namespace {

constexpr zc::StringPtr kCompleteContextAuthorityDomain =
    "zom.input.complete-compilation-context-authority"_zc;
constexpr zc::StringPtr kCompleteContextWitnessDomain =
    "zom.input.complete-compilation-context-witness"_zc;

constexpr zc::StringPtr kFinalSnapshotWitnessDomain = "zom.query.final-snapshot-witness"_zc;
constexpr zc::StringPtr kFinalFailureGraphWitnessDomain =
    "zom.query.final-failure-closure.graph"_zc;
constexpr zc::StringPtr kFinalFailureSccWitnessDomain = "zom.query.final-failure-closure.scc"_zc;
constexpr zc::StringPtr kFinalFailureAuthorityWitnessDomain =
    "zom.query.final-failure-closure.authority"_zc;
constexpr zc::StringPtr kFinalFailureReadinessWitnessDomain =
    "zom.query.final-failure-closure.readiness"_zc;
constexpr zc::StringPtr kFinalFailureGraphAbsenceWitnessDomain =
    "zom.query.final-failure-closure.graph-absence"_zc;
constexpr zc::StringPtr kFinalFailureSccAbsenceWitnessDomain =
    "zom.query.final-failure-closure.scc-absence"_zc;
constexpr zc::StringPtr kFinalFailureAuthorityAbsenceWitnessDomain =
    "zom.query.final-failure-closure.authority-absence"_zc;
constexpr zc::StringPtr kFinalFailureReadinessAbsenceWitnessDomain =
    "zom.query.final-failure-closure.readiness-absence"_zc;
constexpr zc::StringPtr kFinalFailureGraphRuntimeWitnessDomain =
    "zom.query.final-failure-closure.graph-runtime"_zc;
constexpr zc::StringPtr kFinalFailureSccRuntimeWitnessDomain =
    "zom.query.final-failure-closure.scc-runtime"_zc;
constexpr zc::StringPtr kFinalFailureAuthorityRuntimeWitnessDomain =
    "zom.query.final-failure-closure.authority-runtime"_zc;
constexpr zc::StringPtr kFinalFailureReadinessRuntimeWitnessDomain =
    "zom.query.final-failure-closure.readiness-runtime"_zc;

constexpr uint64_t kCanonicalByteStringPrefixBytes = sizeof(uint64_t);

zc::Vector<identity::CrateKey> cloneCrates(zc::ArrayPtr<const identity::CrateKey> crates) {
  zc::Vector<identity::CrateKey> result(crates.size());
  for (const auto& crate : crates) { result.add(crate.clone()); }
  return result;
}

bool canonicalizeCrates(zc::Vector<identity::CrateKey>& crates, bool requireNonEmpty = true) {
  if ((requireNonEmpty && crates.size() == 0) ||
      crates.size() > kMaximumCanonicalInputSequenceRecords) {
    return false;
  }
  sortByBytes(crates, [](const identity::CrateKey& crate) { return crate.encode(); });
  for (size_t index = 1; index < crates.size(); ++index) {
    if (sameCrate(crates[index - 1], crates[index])) { return false; }
  }
  return true;
}

zc::Maybe<zc::Vector<identity::CrateKey>> canonicalCrateUnion(
    zc::ArrayPtr<const identity::CrateKey> left, zc::ArrayPtr<const identity::CrateKey> right) {
  auto result = cloneCrates(left);
  for (const auto& crate : right) { result.add(crate.clone()); }
  if (!canonicalizeCrates(result)) { return zc::none; }
  return zc::mv(result);
}

bool sameCrates(zc::ArrayPtr<const identity::CrateKey> left,
                zc::ArrayPtr<const identity::CrateKey> right) {
  if (left.size() != right.size()) { return false; }
  for (size_t index = 0; index < left.size(); ++index) {
    if (!sameCrate(left[index], right[index])) { return false; }
  }
  return true;
}

template <typename Entry, typename KeyEncoder>
bool canonicalizeEntries(zc::Vector<Entry>& entries, KeyEncoder&& encodeKey) {
  if (entries.size() == 0 || entries.size() > kMaximumCanonicalInputSequenceRecords) {
    return false;
  }
  sortByBytes(entries, [&](const Entry& entry) { return encodeKey(entry.key()); });
  for (size_t index = 1; index < entries.size(); ++index) {
    if (encodeKey(entries[index - 1].key()).asPtr() == encodeKey(entries[index].key()).asPtr()) {
      return false;
    }
  }
  return true;
}

zc::Vector<CompilationOptionsEntry> cloneCompilationOptions(
    zc::ArrayPtr<const CompilationOptionsEntry> entries) {
  zc::Vector<CompilationOptionsEntry> result(entries.size());
  for (const auto& entry : entries) { result.add(entry.clone()); }
  return result;
}

zc::Vector<ModuleSearchRootsEntry> cloneSearchRoots(
    zc::ArrayPtr<const ModuleSearchRootsEntry> entries) {
  zc::Vector<ModuleSearchRootsEntry> result(entries.size());
  for (const auto& entry : entries) { result.add(entry.clone()); }
  return result;
}

zc::Maybe<identity::CrateKey> decodeStableCrate(
    const incremental_binding_query::StableCrateQueryKey& key) {
  return decodeCrate(key.canonicalCrateBytes());
}

bool containsCrate(zc::ArrayPtr<const identity::CrateKey> crates,
                   const identity::CrateKey& candidate) {
  for (const auto& crate : crates) {
    if (sameCrate(crate, candidate)) { return true; }
  }
  return false;
}

bool samePackage(const identity::PackageKey& left, const identity::PackageKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

bool containsPackage(zc::ArrayPtr<const incremental_binding_query::StablePackageQueryKey> packages,
                     const identity::PackageKey& candidate) {
  const auto encoded = candidate.encode();
  for (const auto& package : packages) {
    if (package.canonicalPackageBytes() == encoded.asPtr()) { return true; }
  }
  return false;
}

zc::Maybe<identity::PackageDependencyEdgeKey> decodePackageEdge(
    const incremental_binding_query::StablePackageDependencyQueryKey& stable) {
  identity::CanonicalDecoder decoder(stable.canonicalEdgeBytes());
  auto edge = identity::PackageDependencyEdgeKey::decodeCanonical(decoder);
  if (edge == zc::none || !decoder.finished()) { return zc::none; }
  return edge;
}

zc::Maybe<identity::CrateDependencyEdgeKey> decodeCrateEdge(
    const incremental_binding_query::StableCrateDependencyQueryKey& stable) {
  identity::CanonicalDecoder decoder(stable.canonicalEdgeBytes());
  auto edge = identity::CrateDependencyEdgeKey::decodeCanonical(decoder);
  if (edge == zc::none || !decoder.finished()) { return zc::none; }
  return edge;
}

bool containsPackageEdge(
    zc::ArrayPtr<const incremental_binding_query::StablePackageDependencyQueryKey> edges,
    const identity::PackageDependencyEdgeKey& candidate) {
  const auto encoded = candidate.encode();
  for (const auto& edge : edges) {
    if (edge.canonicalEdgeBytes() == encoded.asPtr()) { return true; }
  }
  return false;
}

zc::Array<uint8_t> encodeTargetSpecification(
    const identity::CanonicalTargetSpecificationKey& target) {
  identity::CanonicalEncoder encoder;
  target.encode(encoder);
  return encoder.finish();
}

bool rootMatchesCrate(const package::VerifiedCompilationRoot& root,
                      const package::VerifiedPackageCompilationRequest& request,
                      const identity::CrateKey& crate) {
  const auto& semantic = crate.semanticOptions();
  return crate.unit().kind() == identity::CompilationUnitKind::UserPackage &&
         samePackage(crate.unit().userPackage(), root.packageKey()) &&
         crate.targetKind() == root.targetKind() && crate.targetName() == root.targetName() &&
         crate.compilation().domain() == identity::CompilationDomain::Target &&
         encodeTargetSpecification(crate.compilation().target()).asPtr() ==
             encodeTargetSpecification(request.target().semanticProjection()).asPtr() &&
         semantic.editionYear() == root.editionYear() &&
         semantic.useUnicode() == request.languageOptions().useUnicode &&
         semantic.allowDollarIdentifiers() == request.languageOptions().allowDollarIdentifiers &&
         semantic.supportRegexLiterals() == request.languageOptions().supportRegexLiterals &&
         crate.compilation().hasBuildScriptProducer() == root.requiresBuildScript();
}

bool validateProducerGraphClosure(const CompleteCompilationContextSources& sources,
                                  zc::ArrayPtr<const identity::CrateKey> completeCrates) {
  const auto packages = sources.packageGraph.resolvedPackages();
  const auto packageEdges = sources.packageGraph.resolvedPackageEdges();
  const auto selectedEdges = sources.packageGraph.selectedPackageEdges();
  if (packages.size() == 0 || sources.packageGraph.crates().size() == 0) { return false; }
  for (const auto& root : sources.packageRequest.roots()) {
    if (!containsPackage(packages, root.packageKey())) { return false; }
  }
  for (const auto& stable : packageEdges) {
    auto edge = decodePackageEdge(stable);
    if (edge == zc::none || !containsPackage(packages, ZC_ASSERT_NONNULL(edge).consumer()) ||
        !containsPackage(packages, ZC_ASSERT_NONNULL(edge).provider())) {
      return false;
    }
  }
  for (const auto& selected : selectedEdges) {
    bool present = false;
    for (const auto& resolved : packageEdges) {
      if (selected == resolved) {
        present = true;
        break;
      }
    }
    if (!present) { return false; }
  }
  for (const auto& stable : sources.packageGraph.crates()) {
    auto crate = decodeStableCrate(stable);
    if (crate == zc::none || !containsCrate(completeCrates, ZC_ASSERT_NONNULL(crate))) {
      return false;
    }
    const auto& unit = ZC_ASSERT_NONNULL(crate).unit();
    if (unit.kind() == identity::CompilationUnitKind::UserPackage) {
      if (!containsPackage(packages, unit.userPackage())) { return false; }
    } else if (unit.toolchain().component() != identity::ToolchainComponent::Core) {
      return false;
    }
  }
  for (const auto& stable : sources.packageGraph.crateEdges()) {
    auto edge = decodeCrateEdge(stable);
    if (edge == zc::none || !containsCrate(completeCrates, ZC_ASSERT_NONNULL(edge).consumer()) ||
        !containsCrate(completeCrates, ZC_ASSERT_NONNULL(edge).provider())) {
      return false;
    }
    const auto& origin = ZC_ASSERT_NONNULL(edge).origin();
    if (origin.kind() == identity::CrateDependencyOriginKind::UserPackage) {
      const auto& packageEdge = origin.userPackageEdge();
      if (!containsPackageEdge(selectedEdges, packageEdge) ||
          ZC_ASSERT_NONNULL(edge).consumer().unit().kind() !=
              identity::CompilationUnitKind::UserPackage ||
          ZC_ASSERT_NONNULL(edge).provider().unit().kind() !=
              identity::CompilationUnitKind::UserPackage ||
          !samePackage(ZC_ASSERT_NONNULL(edge).consumer().unit().userPackage(),
                       packageEdge.consumer()) ||
          !samePackage(ZC_ASSERT_NONNULL(edge).provider().unit().userPackage(),
                       packageEdge.provider())) {
        return false;
      }
    } else if (ZC_ASSERT_NONNULL(edge).provider().unit().kind() !=
                   identity::CompilationUnitKind::Toolchain ||
               ZC_ASSERT_NONNULL(edge).provider().unit().toolchain().component() !=
                   identity::ToolchainComponent::Core) {
      return false;
    }
  }
  return true;
}

bool validateCompleteContextProducerSources(
    const CompleteCompilationContextSources& sources,
    const incremental_binding_query::CompilationRootSetQueryKey& contextRoots,
    zc::ArrayPtr<const identity::CrateKey> expectedRoots,
    zc::ArrayPtr<const identity::CrateKey> completeCrates) {
  auto independentlyProjected = incremental_binding_query::CompilationRootSetQueryKey::fromVerified(
      sources.packageRequest, sources.projectedCoreCrates);
  auto independentlyRooted =
      incremental_binding_query::PackageRootSetKey::fromVerified(sources.packageRequest);
  auto expectedOptions = canonicalCompilationOptions(sources.packageRequest);
  if (independentlyProjected == zc::none || independentlyRooted == zc::none ||
      expectedOptions == zc::none || ZC_ASSERT_NONNULL(independentlyProjected) != contextRoots ||
      ZC_ASSERT_NONNULL(independentlyRooted) != sources.packageRootSet ||
      sources.userRootCrates.size() != sources.packageRequest.roots().size() ||
      sources.compilationOptions.size() != completeCrates.size() ||
      sources.moduleSearchRoots.size() != completeCrates.size() ||
      !validateProducerGraphClosure(sources, completeCrates)) {
    return false;
  }
  for (const auto& requestRoot : sources.packageRequest.roots()) {
    size_t matches = 0;
    for (const auto& crate : sources.userRootCrates) {
      if (rootMatchesCrate(requestRoot, sources.packageRequest, crate)) { ++matches; }
    }
    if (matches != 1) { return false; }
  }
  for (const auto& root : sources.userRootCrates) {
    if (!containsCrate(completeCrates, root) ||
        root.unit().kind() != identity::CompilationUnitKind::UserPackage) {
      return false;
    }
  }
  for (const auto& core : sources.projectedCoreCrates) {
    if (core.unit().kind() != identity::CompilationUnitKind::Toolchain ||
        core.unit().toolchain().component() != identity::ToolchainComponent::Core ||
        !containsCrate(expectedRoots, core) || !containsCrate(completeCrates, core)) {
      return false;
    }
  }
  for (const auto& entry : sources.compilationOptions) {
    if (!containsCrate(completeCrates, entry.key()) || !entry.value().matchesCrate(entry.key()) ||
        entry.value() != ZC_ASSERT_NONNULL(expectedOptions)) {
      return false;
    }
  }
  for (const auto& entry : sources.moduleSearchRoots) {
    if (!containsCrate(completeCrates, entry.key()) ||
        !sameCrate(entry.key(), entry.value().crate()) || entry.value().roots().size() == 0) {
      return false;
    }
    bool foundCorePolicyTemplate = false;
    for (const auto& root : entry.value().roots()) {
      if (!sameCrate(root.crate(), entry.key())) { return false; }
      if (root.kind() == binder::ModuleSearchRootKind::ToolchainCore) {
        if (entry.key().unit().kind() != identity::CompilationUnitKind::Toolchain ||
            entry.key().unit().toolchain().component() != identity::ToolchainComponent::Core ||
            root.toolchainCorePolicyTemplateRevision() != sources.corePolicyTemplate.revision()) {
          return false;
        }
        foundCorePolicyTemplate = true;
      }
    }
    const bool isCore =
        entry.key().unit().kind() == identity::CompilationUnitKind::Toolchain &&
        entry.key().unit().toolchain().component() == identity::ToolchainComponent::Core;
    if (foundCorePolicyTemplate != isCore) { return false; }
  }
  return true;
}

void encodeCrateSequence(identity::CanonicalEncoder& encoder,
                         zc::ArrayPtr<const identity::CrateKey> crates) {
  encoder.encodeSequenceSize(crates.size());
  for (const auto& crate : crates) {
    auto bytes = crate.encode();
    encoder.encodeByteString(bytes.asPtr());
  }
}

template <typename Entry, typename KeyEncoder, typename ValueEncoder>
void encodeEntrySequence(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const Entry> entries,
                         KeyEncoder&& encodeKey, ValueEncoder&& encodeValue) {
  encoder.encodeSequenceSize(entries.size());
  for (const auto& entry : entries) {
    identity::CanonicalEncoder nested;
    auto keyBytes = encodeKey(entry.key());
    auto valueBytes = encodeValue(entry.value());
    nested.encodeByteString(keyBytes.asPtr());
    nested.encodeByteString(valueBytes.asPtr());
    auto bytes = nested.finish();
    encoder.encodeByteString(bytes.asPtr());
  }
}

zc::Maybe<zc::Vector<identity::CrateKey>> decodeCrateSequence(identity::CanonicalDecoder& decoder) {
  auto count = decoder.decodeSequenceSize(kMaximumCanonicalInputSequenceRecords);
  if (count == zc::none || ZC_ASSERT_NONNULL(count) == 0 ||
      ZC_ASSERT_NONNULL(count) > decoder.remaining() / kCanonicalByteStringPrefixBytes) {
    return zc::none;
  }
  zc::Vector<identity::CrateKey> result(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto bytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (bytes == zc::none) { return zc::none; }
    auto crate = decodeCrate(ZC_ASSERT_NONNULL(bytes).asPtr());
    if (crate == zc::none) { return zc::none; }
    result.add(zc::mv(ZC_ASSERT_NONNULL(crate)));
  }
  if (!canonicalizeCrates(result)) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<zc::Vector<CompilationOptionsEntry>> decodeCompilationOptions(
    identity::CanonicalDecoder& decoder) {
  auto count = decoder.decodeSequenceSize(kMaximumCanonicalInputSequenceRecords);
  if (count == zc::none || ZC_ASSERT_NONNULL(count) == 0 ||
      ZC_ASSERT_NONNULL(count) > decoder.remaining() / kCanonicalByteStringPrefixBytes) {
    return zc::none;
  }
  zc::Vector<CompilationOptionsEntry> result(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto record = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (record == zc::none) { return zc::none; }
    identity::CanonicalDecoder nested(ZC_ASSERT_NONNULL(record).asPtr());
    auto keyBytes = nested.decodeByteString(kMaximumCanonicalInputValueBytes);
    auto valueBytes = nested.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (keyBytes == zc::none || valueBytes == zc::none || !nested.finished()) { return zc::none; }
    auto key = identity::source_query::CompilationOptionsInput::decodeKey(
        ZC_ASSERT_NONNULL(keyBytes).asPtr());
    auto value = identity::source_query::CompilationOptionsInput::decodeValue(
        ZC_ASSERT_NONNULL(valueBytes).asPtr());
    if (key == zc::none || value == zc::none) { return zc::none; }
    result.add(CompilationOptionsEntry::from(zc::mv(ZC_ASSERT_NONNULL(key)),
                                             zc::mv(ZC_ASSERT_NONNULL(value))));
  }
  if (!canonicalizeEntries(result, [](const identity::CrateKey& key) {
        return identity::source_query::CompilationOptionsInput::encodeKey(key);
      })) {
    return zc::none;
  }
  return zc::mv(result);
}

zc::Maybe<zc::Vector<ModuleSearchRootsEntry>> decodeSearchRoots(
    identity::CanonicalDecoder& decoder) {
  auto count = decoder.decodeSequenceSize(kMaximumCanonicalInputSequenceRecords);
  if (count == zc::none || ZC_ASSERT_NONNULL(count) == 0 ||
      ZC_ASSERT_NONNULL(count) > decoder.remaining() / kCanonicalByteStringPrefixBytes) {
    return zc::none;
  }
  zc::Vector<ModuleSearchRootsEntry> result(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto record = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (record == zc::none) { return zc::none; }
    identity::CanonicalDecoder nested(ZC_ASSERT_NONNULL(record).asPtr());
    auto keyBytes = nested.decodeByteString(kMaximumCanonicalInputValueBytes);
    auto valueBytes = nested.decodeByteString(kMaximumCanonicalInputValueBytes);
    if (keyBytes == zc::none || valueBytes == zc::none || !nested.finished()) { return zc::none; }
    auto key = incremental_module_resolution_query::ModuleSearchRootsInput::decodeKey(
        ZC_ASSERT_NONNULL(keyBytes).asPtr());
    auto value = incremental_module_resolution_query::ModuleSearchRootsInput::decodeValue(
        ZC_ASSERT_NONNULL(valueBytes).asPtr());
    if (key == zc::none || value == zc::none) { return zc::none; }
    result.add(ModuleSearchRootsEntry::from(zc::mv(ZC_ASSERT_NONNULL(key)),
                                            zc::mv(ZC_ASSERT_NONNULL(value))));
  }
  if (!canonicalizeEntries(result, [](const identity::CrateKey& key) {
        return incremental_module_resolution_query::ModuleSearchRootsInput::encodeKey(key);
      })) {
    return zc::none;
  }
  return zc::mv(result);
}

}  // namespace

struct CompleteCompilationContextAuthority::Impl final {
  Impl(incremental_binding_query::CompilationRootSetQueryKey&& contextRoots,
       package::CanonicalPackageCompilationRequest&& packageRequest,
       incremental_binding_query::PackageRootSetKey&& packageRootSet,
       incremental_binding_query::CanonicalPackageGraph&& packageGraph,
       zc::Vector<identity::CrateKey>&& userRootCrates,
       zc::Vector<identity::CrateKey>&& projectedCoreCrates,
       zc::Vector<identity::CrateKey>&& expectedRootCrates,
       zc::Vector<identity::CrateKey>&& completeCrates,
       zc::Vector<CompilationOptionsEntry>&& compilationOptions,
       zc::Vector<ModuleSearchRootsEntry>&& moduleSearchRoots,
       source::core::CoreStandardMarkerPolicyTemplate&& corePolicyTemplate,
       const identity::Sha256Digest& corePolicyTemplateRevision) noexcept
      : contextRoots(zc::mv(contextRoots)),
        packageRequest(zc::mv(packageRequest)),
        packageRootSet(zc::mv(packageRootSet)),
        packageGraph(zc::mv(packageGraph)),
        userRootCrates(zc::mv(userRootCrates)),
        projectedCoreCrates(zc::mv(projectedCoreCrates)),
        expectedRootCrates(zc::mv(expectedRootCrates)),
        completeCrates(zc::mv(completeCrates)),
        compilationOptions(zc::mv(compilationOptions)),
        moduleSearchRoots(zc::mv(moduleSearchRoots)),
        corePolicyTemplate(zc::mv(corePolicyTemplate)),
        corePolicyTemplateRevision(corePolicyTemplateRevision) {}

  incremental_binding_query::CompilationRootSetQueryKey contextRoots;
  package::CanonicalPackageCompilationRequest packageRequest;
  incremental_binding_query::PackageRootSetKey packageRootSet;
  incremental_binding_query::CanonicalPackageGraph packageGraph;
  zc::Vector<identity::CrateKey> userRootCrates;
  zc::Vector<identity::CrateKey> projectedCoreCrates;
  zc::Vector<identity::CrateKey> expectedRootCrates;
  zc::Vector<identity::CrateKey> completeCrates;
  zc::Vector<CompilationOptionsEntry> compilationOptions;
  zc::Vector<ModuleSearchRootsEntry> moduleSearchRoots;
  source::core::CoreStandardMarkerPolicyTemplate corePolicyTemplate;
  identity::Sha256Digest corePolicyTemplateRevision;
};

CompleteCompilationContextAuthority::CompleteCompilationContextAuthority(
    zc::Own<Impl>&& value) noexcept
    : impl(zc::mv(value)) {}
CompleteCompilationContextAuthority::~CompleteCompilationContextAuthority() noexcept(false) =
    default;
CompleteCompilationContextAuthority::CompleteCompilationContextAuthority(
    CompleteCompilationContextAuthority&&) noexcept = default;
CompleteCompilationContextAuthority& CompleteCompilationContextAuthority::operator=(
    CompleteCompilationContextAuthority&&) noexcept = default;

zc::Maybe<CompleteCompilationContextAuthority> CompleteCompilationContextAuthority::fromVerified(
    const CompleteCompilationContextSources& sources) {
  auto packageRequest =
      package::CanonicalPackageCompilationRequest::fromVerified(sources.packageRequest);
  auto contextRoots = incremental_binding_query::CompilationRootSetQueryKey::fromVerified(
      sources.packageRequest, sources.projectedCoreCrates);
  auto userRoots = cloneCrates(sources.userRootCrates);
  auto projectedCore = cloneCrates(sources.projectedCoreCrates);
  if (packageRequest == zc::none || contextRoots == zc::none || !canonicalizeCrates(userRoots) ||
      !canonicalizeCrates(projectedCore)) {
    return zc::none;
  }
  auto expectedRoots = canonicalCrateUnion(userRoots.asPtr(), projectedCore.asPtr());
  zc::Vector<identity::CrateKey> packageCrates(sources.packageGraph.crates().size());
  for (const auto& stable : sources.packageGraph.crates()) {
    auto crate = decodeStableCrate(stable);
    if (crate == zc::none) { return zc::none; }
    packageCrates.add(zc::mv(ZC_ASSERT_NONNULL(crate)));
  }
  auto completeCrates = canonicalCrateUnion(packageCrates.asPtr(), projectedCore.asPtr());
  auto options = cloneCompilationOptions(sources.compilationOptions);
  auto searchRoots = cloneSearchRoots(sources.moduleSearchRoots);
  if (expectedRoots == zc::none || completeCrates == zc::none ||
      !canonicalizeEntries(options,
                           [](const identity::CrateKey& key) {
                             return identity::source_query::CompilationOptionsInput::encodeKey(key);
                           }) ||
      !canonicalizeEntries(
          searchRoots,
          [](const identity::CrateKey& key) {
            return incremental_module_resolution_query::ModuleSearchRootsInput::encodeKey(key);
          }) ||
      !validateCompleteContextProducerSources(sources, ZC_ASSERT_NONNULL(contextRoots),
                                              ZC_ASSERT_NONNULL(expectedRoots).asPtr(),
                                              ZC_ASSERT_NONNULL(completeCrates).asPtr())) {
    return zc::none;
  }
  auto result = CompleteCompilationContextAuthority(zc::heap<Impl>(
      zc::mv(ZC_ASSERT_NONNULL(contextRoots)), zc::mv(ZC_ASSERT_NONNULL(packageRequest)),
      sources.packageRootSet.clone(), sources.packageGraph.clone(), zc::mv(userRoots),
      zc::mv(projectedCore), zc::mv(ZC_ASSERT_NONNULL(expectedRoots)),
      zc::mv(ZC_ASSERT_NONNULL(completeCrates)), zc::mv(options), zc::mv(searchRoots),
      sources.corePolicyTemplate.clone(), sources.corePolicyTemplate.revision()));
  return zc::mv(result);
}

CompleteCompilationContextAuthority CompleteCompilationContextAuthority::clone() const {
  return CompleteCompilationContextAuthority(zc::heap<Impl>(
      impl->contextRoots.clone(), impl->packageRequest.clone(), impl->packageRootSet.clone(),
      impl->packageGraph.clone(), cloneCrates(impl->userRootCrates.asPtr()),
      cloneCrates(impl->projectedCoreCrates.asPtr()), cloneCrates(impl->expectedRootCrates.asPtr()),
      cloneCrates(impl->completeCrates.asPtr()),
      cloneCompilationOptions(impl->compilationOptions.asPtr()),
      cloneSearchRoots(impl->moduleSearchRoots.asPtr()), impl->corePolicyTemplate.clone(),
      impl->corePolicyTemplateRevision));
}

const incremental_binding_query::CompilationRootSetQueryKey&
CompleteCompilationContextAuthority::contextRoots() const noexcept {
  return impl->contextRoots;
}
const package::CanonicalPackageCompilationRequest&
CompleteCompilationContextAuthority::packageRequest() const noexcept {
  return impl->packageRequest;
}
const incremental_binding_query::PackageRootSetKey&
CompleteCompilationContextAuthority::packageRootSet() const noexcept {
  return impl->packageRootSet;
}
const incremental_binding_query::CanonicalPackageGraph&
CompleteCompilationContextAuthority::packageGraph() const noexcept {
  return impl->packageGraph;
}
zc::ArrayPtr<const identity::CrateKey> CompleteCompilationContextAuthority::userRootCrates()
    const noexcept {
  return impl->userRootCrates.asPtr();
}
zc::ArrayPtr<const identity::CrateKey> CompleteCompilationContextAuthority::projectedCoreCrates()
    const noexcept {
  return impl->projectedCoreCrates.asPtr();
}
zc::ArrayPtr<const identity::CrateKey> CompleteCompilationContextAuthority::expectedRootCrates()
    const noexcept {
  return impl->expectedRootCrates.asPtr();
}
zc::ArrayPtr<const identity::CrateKey> CompleteCompilationContextAuthority::completeCrates()
    const noexcept {
  return impl->completeCrates.asPtr();
}
zc::ArrayPtr<const CompilationOptionsEntry>
CompleteCompilationContextAuthority::compilationOptions() const noexcept {
  return impl->compilationOptions.asPtr();
}
zc::ArrayPtr<const ModuleSearchRootsEntry> CompleteCompilationContextAuthority::moduleSearchRoots()
    const noexcept {
  return impl->moduleSearchRoots.asPtr();
}
const source::core::CoreStandardMarkerPolicyTemplate&
CompleteCompilationContextAuthority::corePolicyTemplate() const noexcept {
  return impl->corePolicyTemplate;
}
const identity::Sha256Digest& CompleteCompilationContextAuthority::corePolicyTemplateRevision()
    const noexcept {
  return impl->corePolicyTemplateRevision;
}

zc::Array<uint8_t> CompleteCompilationContextAuthority::encodeCanonical() const {
  identity::CanonicalEncoder encoder;
  auto contextBytes = impl->contextRoots.encodeCanonical();
  auto requestBytes = impl->packageRequest.encodeCanonical();
  auto rootSetBytes = incremental_binding_query::PackageGraphInput::encodeKey(impl->packageRootSet);
  auto graphBytes = incremental_binding_query::PackageGraphInput::encodeValue(impl->packageGraph);
  encoder.encodeByteString(contextBytes.asPtr());
  encoder.encodeByteString(requestBytes.asPtr());
  encoder.encodeByteString(rootSetBytes.asPtr());
  encoder.encodeByteString(graphBytes.asPtr());
  encodeCrateSequence(encoder, impl->userRootCrates.asPtr());
  encodeCrateSequence(encoder, impl->projectedCoreCrates.asPtr());
  encodeCrateSequence(encoder, impl->expectedRootCrates.asPtr());
  encodeCrateSequence(encoder, impl->completeCrates.asPtr());
  encodeEntrySequence(
      encoder, impl->compilationOptions.asPtr(),
      [](const identity::CrateKey& key) {
        return identity::source_query::CompilationOptionsInput::encodeKey(key);
      },
      [](const identity::source_query::CanonicalCompilationOptions& value) {
        return identity::source_query::CompilationOptionsInput::encodeValue(value);
      });
  encodeEntrySequence(
      encoder, impl->moduleSearchRoots.asPtr(),
      [](const identity::CrateKey& key) {
        return incremental_module_resolution_query::ModuleSearchRootsInput::encodeKey(key);
      },
      [](const incremental_module_resolution_query::CanonicalModuleSearchRoots& value) {
        return incremental_module_resolution_query::ModuleSearchRootsInput::encodeValue(value);
      });
  auto policyBytes = impl->corePolicyTemplate.encode();
  encoder.encodeByteString(policyBytes.asPtr());
  encoder.encodeDigest(impl->corePolicyTemplateRevision);
  return frame(kCompleteContextAuthorityDomain, encoder.finish().asPtr());
}

bool CompleteCompilationContextAuthority::operator==(
    const CompleteCompilationContextAuthority& other) const {
  return encodeCanonical().asPtr() == other.encodeCanonical().asPtr();
}

zc::Maybe<CompleteCompilationContextAuthority> CompleteCompilationContextAuthority::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  auto payload = unframeCanonicalInput(kCompleteContextAuthorityDomain, bytes);
  if (payload == zc::none) { return zc::none; }
  identity::CanonicalDecoder decoder(ZC_ASSERT_NONNULL(payload));
  auto contextBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
  auto requestBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
  auto rootSetBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
  auto graphBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
  if (contextBytes == zc::none || requestBytes == zc::none || rootSetBytes == zc::none ||
      graphBytes == zc::none) {
    return zc::none;
  }
  auto contextRoots = incremental_binding_query::CompilationRootSetQueryKey::decodeCanonical(
      ZC_ASSERT_NONNULL(contextBytes).asPtr());
  auto packageRequest = package::CanonicalPackageCompilationRequest::decodeCanonical(
      ZC_ASSERT_NONNULL(requestBytes).asPtr());
  auto packageRootSet = incremental_binding_query::PackageGraphInput::decodeKey(
      ZC_ASSERT_NONNULL(rootSetBytes).asPtr());
  auto packageGraph = incremental_binding_query::PackageGraphInput::decodeValue(
      ZC_ASSERT_NONNULL(graphBytes).asPtr());
  auto userRoots = decodeCrateSequence(decoder);
  auto projectedCore = decodeCrateSequence(decoder);
  auto expectedRoots = decodeCrateSequence(decoder);
  auto completeCrates = decodeCrateSequence(decoder);
  auto options = decodeCompilationOptions(decoder);
  auto searchRoots = decodeSearchRoots(decoder);
  auto policyBytes = decoder.decodeByteString(kMaximumCanonicalInputValueBytes);
  auto policyRevision = decoder.decodeDigest();
  if (contextRoots == zc::none || packageRequest == zc::none || packageRootSet == zc::none ||
      packageGraph == zc::none || userRoots == zc::none || projectedCore == zc::none ||
      expectedRoots == zc::none || completeCrates == zc::none || options == zc::none ||
      searchRoots == zc::none || policyBytes == zc::none || policyRevision == zc::none ||
      !decoder.finished()) {
    return zc::none;
  }
  auto policyTemplate = source::core::CoreStandardMarkerPolicyTemplate::decodeCanonical(
      ZC_ASSERT_NONNULL(policyBytes).asPtr());
  if (policyTemplate == zc::none) { return zc::none; }
  auto expectedUnion = canonicalCrateUnion(ZC_ASSERT_NONNULL(userRoots).asPtr(),
                                           ZC_ASSERT_NONNULL(projectedCore).asPtr());
  zc::Vector<identity::CrateKey> packageCrates(ZC_ASSERT_NONNULL(packageGraph).crates().size());
  for (const auto& stable : ZC_ASSERT_NONNULL(packageGraph).crates()) {
    auto crate = decodeStableCrate(stable);
    if (crate == zc::none) { return zc::none; }
    packageCrates.add(zc::mv(ZC_ASSERT_NONNULL(crate)));
  }
  auto completeUnion =
      canonicalCrateUnion(packageCrates.asPtr(), ZC_ASSERT_NONNULL(projectedCore).asPtr());
  if (expectedUnion == zc::none || completeUnion == zc::none ||
      !sameCrates(ZC_ASSERT_NONNULL(expectedUnion).asPtr(),
                  ZC_ASSERT_NONNULL(expectedRoots).asPtr()) ||
      !sameCrates(ZC_ASSERT_NONNULL(completeUnion).asPtr(),
                  ZC_ASSERT_NONNULL(completeCrates).asPtr()) ||
      ZC_ASSERT_NONNULL(options).size() != ZC_ASSERT_NONNULL(completeCrates).size() ||
      ZC_ASSERT_NONNULL(searchRoots).size() != ZC_ASSERT_NONNULL(completeCrates).size() ||
      ZC_ASSERT_NONNULL(policyTemplate).revision() != ZC_ASSERT_NONNULL(policyRevision)) {
    return zc::none;
  }
  for (const auto& core : ZC_ASSERT_NONNULL(projectedCore)) {
    if (core.unit().kind() != identity::CompilationUnitKind::Toolchain ||
        core.unit().toolchain().component() != identity::ToolchainComponent::Core) {
      return zc::none;
    }
  }
  for (const auto& entry : ZC_ASSERT_NONNULL(options)) {
    if (!containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(), entry.key()) ||
        !entry.value().matchesCrate(entry.key())) {
      return zc::none;
    }
  }
  for (const auto& entry : ZC_ASSERT_NONNULL(searchRoots)) {
    if (!containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(), entry.key()) ||
        !sameCrate(entry.key(), entry.value().crate())) {
      return zc::none;
    }
  }
  zc::Vector<incremental_binding_query::CompilationRootKey> rebuiltRoots;
  for (const auto& root : ZC_ASSERT_NONNULL(packageRequest).roots()) {
    auto value = incremental_binding_query::CompilationRootKey::userPackage(root.package());
    if (value == zc::none) { return zc::none; }
    bool present = false;
    for (const auto& existing : rebuiltRoots) {
      if (existing == ZC_ASSERT_NONNULL(value)) {
        present = true;
        break;
      }
    }
    if (!present) { rebuiltRoots.add(zc::mv(ZC_ASSERT_NONNULL(value))); }
  }
  for (const auto& core : ZC_ASSERT_NONNULL(projectedCore)) {
    auto value = incremental_binding_query::CompilationRootKey::toolchainCore(core);
    if (value == zc::none) { return zc::none; }
    rebuiltRoots.add(zc::mv(ZC_ASSERT_NONNULL(value)));
  }
  auto rebuiltContext =
      incremental_binding_query::CompilationRootSetQueryKey::from(zc::mv(rebuiltRoots));
  if (rebuiltContext == zc::none ||
      ZC_ASSERT_NONNULL(rebuiltContext) != ZC_ASSERT_NONNULL(contextRoots)) {
    return zc::none;
  }
  for (const auto& root : ZC_ASSERT_NONNULL(packageRequest).roots()) {
    bool present = false;
    const auto packageBytes = root.package().encode();
    for (const auto& key : ZC_ASSERT_NONNULL(packageRootSet).packages()) {
      if (key.canonicalPackageBytes() == packageBytes.asPtr()) {
        present = true;
        break;
      }
    }
    if (!present) { return zc::none; }
  }
  for (const auto& key : ZC_ASSERT_NONNULL(packageRootSet).packages()) {
    bool present = false;
    for (const auto& root : ZC_ASSERT_NONNULL(packageRequest).roots()) {
      if (key.canonicalPackageBytes() == root.package().encode().asPtr()) {
        present = true;
        break;
      }
    }
    if (!present) { return zc::none; }
  }
  auto result = CompleteCompilationContextAuthority(zc::heap<Impl>(
      zc::mv(ZC_ASSERT_NONNULL(contextRoots)), zc::mv(ZC_ASSERT_NONNULL(packageRequest)),
      zc::mv(ZC_ASSERT_NONNULL(packageRootSet)), zc::mv(ZC_ASSERT_NONNULL(packageGraph)),
      zc::mv(ZC_ASSERT_NONNULL(userRoots)), zc::mv(ZC_ASSERT_NONNULL(projectedCore)),
      zc::mv(ZC_ASSERT_NONNULL(expectedRoots)), zc::mv(ZC_ASSERT_NONNULL(completeCrates)),
      zc::mv(ZC_ASSERT_NONNULL(options)), zc::mv(ZC_ASSERT_NONNULL(searchRoots)),
      zc::mv(ZC_ASSERT_NONNULL(policyTemplate)), ZC_ASSERT_NONNULL(policyRevision)));
  if (result.encodeCanonical().asPtr() != bytes) { return zc::none; }
  return zc::mv(result);
}

bool CompleteCompilationContextAuthorityInputVerifier::verify(
    const CompleteCompilationContextAuthority& candidate,
    const CompleteCompilationContextSources& sources) {
  auto independentlyRooted = incremental_binding_query::CompilationRootSetQueryKey::fromVerified(
      sources.packageRequest, sources.projectedCoreCrates);
  auto independentlyPackageRooted =
      incremental_binding_query::PackageRootSetKey::fromVerified(sources.packageRequest);
  auto expectedOptions = canonicalCompilationOptions(sources.packageRequest);
  auto userRoots = cloneCrates(sources.userRootCrates);
  auto projectedCore = cloneCrates(sources.projectedCoreCrates);
  if (independentlyRooted == zc::none || independentlyPackageRooted == zc::none ||
      expectedOptions == zc::none || !canonicalizeCrates(userRoots) ||
      !canonicalizeCrates(projectedCore) ||
      !package::CanonicalPackageCompilationRequestProjectionVerifier::verify(
          candidate.packageRequest(), sources.packageRequest) ||
      candidate.contextRoots() != ZC_ASSERT_NONNULL(independentlyRooted) ||
      ZC_ASSERT_NONNULL(independentlyPackageRooted) != sources.packageRootSet ||
      candidate.packageRootSet() != ZC_ASSERT_NONNULL(independentlyPackageRooted) ||
      candidate.packageGraph() != sources.packageGraph) {
    return false;
  }
  auto expectedRoots = canonicalCrateUnion(userRoots.asPtr(), projectedCore.asPtr());
  zc::Vector<identity::CrateKey> packageCrates(sources.packageGraph.crates().size());
  for (const auto& stable : sources.packageGraph.crates()) {
    auto crate = decodeStableCrate(stable);
    if (crate == zc::none) { return false; }
    packageCrates.add(zc::mv(ZC_ASSERT_NONNULL(crate)));
  }
  auto completeCrates = canonicalCrateUnion(packageCrates.asPtr(), projectedCore.asPtr());
  auto options = cloneCompilationOptions(sources.compilationOptions);
  auto searchRoots = cloneSearchRoots(sources.moduleSearchRoots);
  if (expectedRoots == zc::none || completeCrates == zc::none ||
      sources.userRootCrates.size() != sources.packageRequest.roots().size() ||
      sources.compilationOptions.size() != ZC_ASSERT_NONNULL(completeCrates).size() ||
      sources.moduleSearchRoots.size() != ZC_ASSERT_NONNULL(completeCrates).size() ||
      !canonicalizeEntries(options,
                           [](const identity::CrateKey& key) {
                             return identity::source_query::CompilationOptionsInput::encodeKey(key);
                           }) ||
      !canonicalizeEntries(
          searchRoots,
          [](const identity::CrateKey& key) {
            return incremental_module_resolution_query::ModuleSearchRootsInput::encodeKey(key);
          }) ||
      !sameCrates(candidate.userRootCrates(), userRoots.asPtr()) ||
      !sameCrates(candidate.projectedCoreCrates(), projectedCore.asPtr()) ||
      !sameCrates(candidate.expectedRootCrates(), ZC_ASSERT_NONNULL(expectedRoots).asPtr()) ||
      !sameCrates(candidate.completeCrates(), ZC_ASSERT_NONNULL(completeCrates).asPtr()) ||
      candidate.compilationOptions().size() != options.size() ||
      candidate.moduleSearchRoots().size() != searchRoots.size() ||
      candidate.corePolicyTemplate().encode().asPtr() !=
          sources.corePolicyTemplate.encode().asPtr() ||
      candidate.corePolicyTemplateRevision() != sources.corePolicyTemplate.revision()) {
    return false;
  }
  const auto resolvedPackages = sources.packageGraph.resolvedPackages();
  const auto resolvedEdges = sources.packageGraph.resolvedPackageEdges();
  const auto selectedEdges = sources.packageGraph.selectedPackageEdges();
  if (resolvedPackages.size() == 0 || sources.packageGraph.crates().size() == 0) { return false; }
  for (const auto& requestRoot : sources.packageRequest.roots()) {
    if (!containsPackage(resolvedPackages, requestRoot.packageKey())) { return false; }
    size_t matches = 0;
    for (const auto& crate : userRoots) {
      const auto& semantic = crate.semanticOptions();
      const bool sameTarget =
          encodeTargetSpecification(crate.compilation().target()).asPtr() ==
          encodeTargetSpecification(sources.packageRequest.target().semanticProjection()).asPtr();
      if (crate.unit().kind() == identity::CompilationUnitKind::UserPackage &&
          samePackage(crate.unit().userPackage(), requestRoot.packageKey()) &&
          crate.targetKind() == requestRoot.targetKind() &&
          crate.targetName() == requestRoot.targetName() &&
          crate.compilation().domain() == identity::CompilationDomain::Target && sameTarget &&
          semantic.editionYear() == requestRoot.editionYear() &&
          semantic.useUnicode() == sources.packageRequest.languageOptions().useUnicode &&
          semantic.allowDollarIdentifiers() ==
              sources.packageRequest.languageOptions().allowDollarIdentifiers &&
          semantic.supportRegexLiterals() ==
              sources.packageRequest.languageOptions().supportRegexLiterals &&
          crate.compilation().hasBuildScriptProducer() == requestRoot.requiresBuildScript()) {
        ++matches;
      }
    }
    if (matches != 1) { return false; }
  }
  for (const auto& stable : resolvedEdges) {
    auto edge = decodePackageEdge(stable);
    if (edge == zc::none ||
        !containsPackage(resolvedPackages, ZC_ASSERT_NONNULL(edge).consumer()) ||
        !containsPackage(resolvedPackages, ZC_ASSERT_NONNULL(edge).provider())) {
      return false;
    }
  }
  for (const auto& selected : selectedEdges) {
    bool found = false;
    for (const auto& resolved : resolvedEdges) {
      if (selected.canonicalEdgeBytes() == resolved.canonicalEdgeBytes()) {
        found = true;
        break;
      }
    }
    if (!found) { return false; }
  }
  for (const auto& stable : sources.packageGraph.crates()) {
    auto crate = decodeStableCrate(stable);
    if (crate == zc::none ||
        !containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(), ZC_ASSERT_NONNULL(crate))) {
      return false;
    }
    const auto& unit = ZC_ASSERT_NONNULL(crate).unit();
    if (unit.kind() == identity::CompilationUnitKind::UserPackage) {
      if (!containsPackage(resolvedPackages, unit.userPackage())) { return false; }
    } else if (unit.toolchain().component() != identity::ToolchainComponent::Core) {
      return false;
    }
  }
  for (const auto& stable : sources.packageGraph.crateEdges()) {
    auto edge = decodeCrateEdge(stable);
    if (edge == zc::none ||
        !containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(),
                       ZC_ASSERT_NONNULL(edge).consumer()) ||
        !containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(),
                       ZC_ASSERT_NONNULL(edge).provider())) {
      return false;
    }
    const auto& origin = ZC_ASSERT_NONNULL(edge).origin();
    if (origin.kind() == identity::CrateDependencyOriginKind::UserPackage) {
      const auto& packageEdge = origin.userPackageEdge();
      if (!containsPackageEdge(selectedEdges, packageEdge) ||
          ZC_ASSERT_NONNULL(edge).consumer().unit().kind() !=
              identity::CompilationUnitKind::UserPackage ||
          ZC_ASSERT_NONNULL(edge).provider().unit().kind() !=
              identity::CompilationUnitKind::UserPackage ||
          !samePackage(ZC_ASSERT_NONNULL(edge).consumer().unit().userPackage(),
                       packageEdge.consumer()) ||
          !samePackage(ZC_ASSERT_NONNULL(edge).provider().unit().userPackage(),
                       packageEdge.provider())) {
        return false;
      }
    } else if (ZC_ASSERT_NONNULL(edge).provider().unit().kind() !=
                   identity::CompilationUnitKind::Toolchain ||
               ZC_ASSERT_NONNULL(edge).provider().unit().toolchain().component() !=
                   identity::ToolchainComponent::Core) {
      return false;
    }
  }
  for (const auto& root : userRoots) {
    if (!containsCrate(packageCrates.asPtr(), root) ||
        root.unit().kind() != identity::CompilationUnitKind::UserPackage) {
      return false;
    }
  }
  for (const auto& core : projectedCore) {
    if (core.unit().kind() != identity::CompilationUnitKind::Toolchain ||
        core.unit().toolchain().component() != identity::ToolchainComponent::Core ||
        !containsCrate(ZC_ASSERT_NONNULL(expectedRoots).asPtr(), core) ||
        !containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(), core)) {
      return false;
    }
  }
  for (size_t index = 0; index < options.size(); ++index) {
    if (!containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(), options[index].key()) ||
        !options[index].value().matchesCrate(options[index].key()) ||
        options[index].value() != ZC_ASSERT_NONNULL(expectedOptions) ||
        identity::source_query::CompilationOptionsInput::encodeKey(
            candidate.compilationOptions()[index].key())
                .asPtr() !=
            identity::source_query::CompilationOptionsInput::encodeKey(options[index].key())
                .asPtr() ||
        identity::source_query::CompilationOptionsInput::encodeValue(
            candidate.compilationOptions()[index].value())
                .asPtr() !=
            identity::source_query::CompilationOptionsInput::encodeValue(options[index].value())
                .asPtr()) {
      return false;
    }
  }
  for (size_t index = 0; index < searchRoots.size(); ++index) {
    if (!containsCrate(ZC_ASSERT_NONNULL(completeCrates).asPtr(), searchRoots[index].key()) ||
        !sameCrate(searchRoots[index].key(), searchRoots[index].value().crate()) ||
        searchRoots[index].value().roots().size() == 0) {
      return false;
    }
    bool foundCorePolicyTemplate = false;
    for (const auto& root : searchRoots[index].value().roots()) {
      if (!sameCrate(root.crate(), searchRoots[index].key())) { return false; }
      if (root.kind() == binder::ModuleSearchRootKind::ToolchainCore) {
        if (searchRoots[index].key().unit().kind() != identity::CompilationUnitKind::Toolchain ||
            searchRoots[index].key().unit().toolchain().component() !=
                identity::ToolchainComponent::Core ||
            root.toolchainCorePolicyTemplateRevision() != sources.corePolicyTemplate.revision()) {
          return false;
        }
        foundCorePolicyTemplate = true;
      }
    }
    const bool isCore =
        searchRoots[index].key().unit().kind() == identity::CompilationUnitKind::Toolchain &&
        searchRoots[index].key().unit().toolchain().component() ==
            identity::ToolchainComponent::Core;
    if (foundCorePolicyTemplate != isCore ||
        incremental_module_resolution_query::ModuleSearchRootsInput::encodeKey(
            candidate.moduleSearchRoots()[index].key())
                .asPtr() != incremental_module_resolution_query::ModuleSearchRootsInput::encodeKey(
                                searchRoots[index].key())
                                .asPtr() ||
        incremental_module_resolution_query::ModuleSearchRootsInput::encodeValue(
            candidate.moduleSearchRoots()[index].value())
                .asPtr() !=
            incremental_module_resolution_query::ModuleSearchRootsInput::encodeValue(
                searchRoots[index].value())
                .asPtr()) {
      return false;
    }
  }
  return true;
}

zc::Maybe<identity::Sha256Digest> computeCompleteCompilationContextWitness(
    const CompleteCompilationContextAuthority& authority) {
  auto bytes = authority.encodeCanonical();
  auto framed = frame(kCompleteContextWitnessDomain, bytes.asPtr());
  return identity::sha256(framed.asPtr());
}

namespace {

zc::Maybe<identity::Sha256Digest> computeFinalSnapshotSuccessWitness(
    const query::QuerySnapshot& snapshot,
    const incremental_binding_query::CompilationRootSetQueryKey& contextRoots) {
  auto structureWitness = snapshot.probeInput<ModuleStructureTransactionWitnessInput>(contextRoots);
  auto identityWitness =
      snapshot.probeInput<ContextualIdentityAuthorityTransactionWitnessInput>(contextRoots);
  auto authority = snapshot.probeInput<CompleteCompilationContextAuthorityInput>(contextRoots);
  auto graph = snapshot.get<ModuleGraph>(contextRoots);
  auto scc = snapshot.get<ModuleGraphScc>(contextRoots);
  auto authorityMap =
      snapshot.probeInput<incremental_binding_query::ActiveDefinitionAuthorityReadyInput>(
          contextRoots);
  auto readiness =
      snapshot.probeInput<incremental_binding_query::CompleteRootIdentityReadinessInput>(
          contextRoots);
  if (structureWitness.isRuntimeFailure() || identityWitness.isRuntimeFailure() ||
      authority.isRuntimeFailure() || graph.isRuntimeFailure() || scc.isRuntimeFailure() ||
      authorityMap.isRuntimeFailure() || readiness.isRuntimeFailure() ||
      structureWitness.kind() != query::QueryValueKind::Value ||
      identityWitness.kind() != query::QueryValueKind::Value ||
      authority.kind() != query::QueryValueKind::Value ||
      graph.kind() != query::QueryValueKind::Value || scc.kind() != query::QueryValueKind::Value ||
      authorityMap.kind() != query::QueryValueKind::Value ||
      readiness.kind() != query::QueryValueKind::Value ||
      authority.value().contextRoots() != contextRoots ||
      readiness.value().contextRoots() != contextRoots || graph.value().modules().size() == 0 ||
      scc.value().hasCycle(graph.value())) {
    return zc::none;
  }

  identity::CanonicalEncoder payload;
  auto authorityBytes = authority.value().encodeCanonical();
  auto graphBytes = graph.value().encodeCanonical();
  auto sccBytes = scc.value().encodeCanonical();
  auto authorityMapBytes =
      incremental_binding_query::ActiveDefinitionAuthorityReadyInput::encodeValue(
          authorityMap.value());
  auto readinessBytes = readiness.value().encodeCanonical();
  payload.encodeByteString(structureWitness.value().bytes());
  payload.encodeByteString(identityWitness.value().bytes());
  payload.encodeByteString(authorityBytes.asPtr());
  payload.encodeByteString(graphBytes.asPtr());
  payload.encodeByteString(sccBytes.asPtr());
  payload.encodeByteString(authorityMapBytes.asPtr());
  payload.encodeByteString(readinessBytes.asPtr());

  auto framed = frame(kFinalSnapshotWitnessDomain, payload.finish().asPtr());
  return identity::sha256(framed.asPtr());
}

zc::Maybe<identity::Sha256Digest> computeFinalSnapshotFailureWitness(
    const query::QuerySnapshot& snapshot,
    const incremental_binding_query::CompilationRootSetQueryKey& contextRoots) {
  auto structureWitness = snapshot.probeInput<ModuleStructureTransactionWitnessInput>(contextRoots);
  auto identityWitness =
      snapshot.probeInput<ContextualIdentityAuthorityTransactionWitnessInput>(contextRoots);
  auto authority = snapshot.probeInput<CompleteCompilationContextAuthorityInput>(contextRoots);
  const bool identityWitnessMissing =
      identityWitness.isRuntimeFailure() &&
      identityWitness.runtimeFailure() == query::QueryRuntimeFailure::MissingInput;
  if (structureWitness.isRuntimeFailure() ||
      (!identityWitnessMissing && identityWitness.isRuntimeFailure()) ||
      authority.isRuntimeFailure() || structureWitness.kind() != query::QueryValueKind::Value ||
      (!identityWitnessMissing && identityWitness.kind() != query::QueryValueKind::Value &&
       identityWitness.kind() != query::QueryValueKind::Absence) ||
      authority.kind() != query::QueryValueKind::Value ||
      authority.value().contextRoots() != contextRoots) {
    return zc::none;
  }

  auto rootsBytes = contextRoots.encodeCanonical();
  auto authorityBytes = authority.value().encodeCanonical();
  const auto basePayload = [&]() {
    identity::CanonicalEncoder payload;
    payload.encodeByteString(rootsBytes.asPtr());
    payload.encodeByteString(structureWitness.value().bytes());
    if (!identityWitnessMissing && identityWitness.kind() == query::QueryValueKind::Value) {
      payload.encodeByteString("value"_zcc.asBytes());
      payload.encodeByteString(identityWitness.value().bytes());
    } else {
      payload.encodeByteString("absence"_zcc.asBytes());
    }
    payload.encodeByteString(authorityBytes.asPtr());
    return payload;
  };

  const auto encodeRuntimeFailure = [](query::QueryRuntimeFailure failure) {
    auto bytes = zc::heapArray<uint8_t>(1);
    bytes[0] = static_cast<uint8_t>(failure);
    return bytes;
  };

  auto graph = snapshot.get<ModuleGraph>(contextRoots);
  if (graph.isRuntimeFailure()) {
    auto payload = basePayload();
    auto failure = encodeRuntimeFailure(graph.runtimeFailure());
    payload.encodeByteString(failure.asPtr());
    auto framed = frame(kFinalFailureGraphRuntimeWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (graph.kind() == query::QueryValueKind::SemanticFailure) {
    auto payload = basePayload();
    payload.encodeByteString(graph.semanticFailureBytes());
    auto framed = frame(kFinalFailureGraphWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (graph.kind() != query::QueryValueKind::Value) {
    auto payload = basePayload();
    auto framed = frame(kFinalFailureGraphAbsenceWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }

  auto graphBytes = graph.value().encodeCanonical();
  auto scc = snapshot.get<ModuleGraphScc>(contextRoots);
  if (scc.isRuntimeFailure()) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    auto failure = encodeRuntimeFailure(scc.runtimeFailure());
    payload.encodeByteString(failure.asPtr());
    auto framed = frame(kFinalFailureSccRuntimeWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (scc.kind() == query::QueryValueKind::SemanticFailure) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(scc.semanticFailureBytes());
    auto framed = frame(kFinalFailureSccWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (scc.kind() != query::QueryValueKind::Value) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    auto framed = frame(kFinalFailureSccAbsenceWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }

  auto sccBytes = scc.value().encodeCanonical();
  if (scc.value().hasCycle(graph.value())) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(sccBytes.asPtr());
    auto framed = frame(kFinalFailureSccWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }

  auto authorityMap =
      snapshot.probeInput<incremental_binding_query::ActiveDefinitionAuthorityReadyInput>(
          contextRoots);
  if (authorityMap.isRuntimeFailure()) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(sccBytes.asPtr());
    auto failure = encodeRuntimeFailure(authorityMap.runtimeFailure());
    payload.encodeByteString(failure.asPtr());
    auto framed = frame(kFinalFailureAuthorityRuntimeWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (authorityMap.kind() == query::QueryValueKind::SemanticFailure) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(sccBytes.asPtr());
    payload.encodeByteString(authorityMap.semanticFailureBytes());
    auto framed = frame(kFinalFailureAuthorityWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (authorityMap.kind() != query::QueryValueKind::Value) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(sccBytes.asPtr());
    auto framed = frame(kFinalFailureAuthorityAbsenceWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }

  auto authorityMapBytes =
      incremental_binding_query::ActiveDefinitionAuthorityReadyInput::encodeValue(
          authorityMap.value());
  auto readiness =
      snapshot.probeInput<incremental_binding_query::CompleteRootIdentityReadinessInput>(
          contextRoots);
  if (readiness.isRuntimeFailure()) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(sccBytes.asPtr());
    payload.encodeByteString(authorityMapBytes.asPtr());
    auto failure = encodeRuntimeFailure(readiness.runtimeFailure());
    payload.encodeByteString(failure.asPtr());
    auto framed = frame(kFinalFailureReadinessRuntimeWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (readiness.kind() == query::QueryValueKind::SemanticFailure) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(sccBytes.asPtr());
    payload.encodeByteString(authorityMapBytes.asPtr());
    payload.encodeByteString(readiness.semanticFailureBytes());
    auto framed = frame(kFinalFailureReadinessWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (readiness.kind() != query::QueryValueKind::Value) {
    auto payload = basePayload();
    payload.encodeByteString(graphBytes.asPtr());
    payload.encodeByteString(sccBytes.asPtr());
    payload.encodeByteString(authorityMapBytes.asPtr());
    auto framed = frame(kFinalFailureReadinessAbsenceWitnessDomain, payload.finish().asPtr());
    return identity::sha256(framed.asPtr());
  }
  if (readiness.value().contextRoots() != contextRoots) { return zc::none; }
  return zc::none;
}

}  // namespace

zc::Maybe<identity::Sha256Digest> computeFinalSnapshotWitness(
    const query::QuerySnapshot& snapshot,
    const incremental_binding_query::CompilationRootSetQueryKey& contextRoots) {
  auto success = computeFinalSnapshotSuccessWitness(snapshot, contextRoots);
  if (success != zc::none) { return success; }
  return computeFinalSnapshotFailureWitness(snapshot, contextRoots);
}

zc::Array<uint8_t> CompleteCompilationContextAuthorityInput::encodeKey(const Key& key) {
  return key.encodeCanonical();
}
zc::Maybe<CompleteCompilationContextAuthorityInput::Key>
CompleteCompilationContextAuthorityInput::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return Key::decodeCanonical(bytes);
}
zc::Array<uint8_t> CompleteCompilationContextAuthorityInput::encodeValue(const Value& value) {
  return value.encodeCanonical();
}
zc::Maybe<CompleteCompilationContextAuthorityInput::Value>
CompleteCompilationContextAuthorityInput::decodeValue(zc::ArrayPtr<const uint8_t> bytes) {
  return Value::decodeCanonical(bytes);
}
query::FinalAuthorityCheck CompleteCompilationContextAuthorityInput::verifyFinalAuthority(
    const query::QuerySnapshot& snapshot, const Key& key, const Value& value,
    const identity::Sha256Digest& witness) {
  if (key != value.contextRoots()) { return query::FinalAuthorityCheck::Rejected; }
  auto stored = snapshot.probeInput<CompleteCompilationContextAuthorityInput>(key);
  if (stored.isRuntimeFailure() || stored.kind() != query::QueryValueKind::Value ||
      stored.value() != value) {
    return query::FinalAuthorityCheck::Rejected;
  }
  auto success = computeFinalSnapshotSuccessWitness(snapshot, key);
  if (success != zc::none && ZC_ASSERT_NONNULL(success) == witness) {
    return query::FinalAuthorityCheck::VerifiedSuccess;
  }
  auto failure = computeFinalSnapshotFailureWitness(snapshot, key);
  if (failure != zc::none && ZC_ASSERT_NONNULL(failure) == witness) {
    return query::FinalAuthorityCheck::VerifiedFailure;
  }
  return query::FinalAuthorityCheck::Rejected;
}

}  // namespace zomlang::compiler::workspace::module_graph_query
