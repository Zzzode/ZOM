// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/query/module-graph/module-dependency-provenance-query.h"

#include "compiler/identity/source/source-snapshot.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::workspace::module_graph_query {
namespace {

using ExpectedFailureAlternatives =
    query::CapabilityFailureList<query::SourceRejection<diagnostics::DiagnosticFact>,
                                 query::KeyRejection<binder::BinderKeyFailure>>;
static_assert(
    zc::isSameType<ModuleDependencyProvenance::Capability, ModuleDependencyProvenanceMap>());
static_assert(
    zc::isSameType<ModuleDependencyProvenance::FailureAlternatives, ExpectedFailureAlternatives>());

template <typename T>
T require(zc::Maybe<T>&& value) {
  return zc::mv(ZC_REQUIRE_NONNULL(value));
}

identity::ModuleResolutionPolicyKey policy() {
  return require(identity::ModuleResolutionPolicyKey::from(
      identity::UnicodeNormalizationPolicy::Nfc, identity::CaseComparisonPolicy::CaseSensitive,
      identity::SymlinkHandlingPolicy::ResolveThenConfine,
      identity::ModuleContainmentPolicy::DeclaredRootsOnly,
      identity::LocalModuleLookupPolicy::RequesterAncestryAndCrateRoot,
      identity::DependencyAliasLookupPolicy::ExactFirstSegment,
      identity::PreludeLookupPolicy::ConfiguredCratePrelude,
      identity::ModuleCandidateSelectionPolicy::AllDistinctMatchesNoPrecedence));
}

identity::ModuleResolutionKey sourceRequest(const identity::ModuleKey& requester,
                                            zc::StringPtr segment) {
  zc::Vector<identity::ModulePathSegment> path;
  path.add(tests::test_identity_detail::scalar<identity::ModulePathSegment>(segment));
  zc::Maybe<zc::Vector<identity::ModulePathSegment>> presentPath(zc::mv(path));
  zc::Maybe<identity::DependencyAlias> noAlias;
  return require(
      identity::ModuleResolutionKey::from(requester.clone(), identity::ModuleDependencyKind::Import,
                                          zc::mv(presentPath), zc::mv(noAlias), policy()));
}

identity::ModuleResolutionKey preludeRequest(const identity::ModuleKey& requester) {
  zc::Maybe<zc::Vector<identity::ModulePathSegment>> noPath;
  zc::Maybe<identity::DependencyAlias> noAlias;
  return require(identity::ModuleResolutionKey::from(requester.clone(),
                                                     identity::ModuleDependencyKind::Prelude,
                                                     zc::mv(noPath), zc::mv(noAlias), policy()));
}

identity::ImmutableSourceSnapshot sourceSnapshot() {
  return require(identity::ImmutableSourceSnapshot::from(
      tests::test_identity_detail::source(),
      zc::heapArray<uint8_t>("import dependency;\n"_zc.asBytes())));
}

ModuleDependencyProvenanceSite site(const identity::ImmutableSourceSnapshot& snapshot,
                                    uint32_t ordinal, uint32_t node, uint64_t start, uint64_t end) {
  return ModuleDependencyProvenanceSite(ordinal, ast::NodeId(node),
                                        require(snapshot.span(start, end)));
}

ModuleDependencyProvenanceOrigin sourceOrigin(const identity::ImmutableSourceSnapshot& snapshot,
                                              uint32_t ordinal, uint32_t node, uint64_t start,
                                              uint64_t end) {
  zc::Vector<ModuleDependencyProvenanceSite> sites;
  sites.add(site(snapshot, ordinal, node, start, end));
  return require(ModuleDependencyProvenanceOrigin::source(zc::mv(sites)));
}

ModuleDependencyProvenanceMap mapWith(identity::ModuleResolutionKey&& request,
                                      ModuleDependencyProvenanceOrigin&& origin) {
  auto snapshot = sourceSnapshot();
  zc::Vector<ModuleDependencyProvenanceEntry> entries;
  entries.add(ModuleDependencyProvenanceEntry(zc::mv(request), zc::mv(origin)));
  return require(ModuleDependencyProvenanceMap::from(tests::test_identity_detail::module(),
                                                     snapshot.source().clone(),
                                                     snapshot.contentDigest(), zc::mv(entries)));
}

zc::Array<uint8_t> withTrailingByte(zc::ArrayPtr<const uint8_t> bytes) {
  auto result = zc::heapArray<uint8_t>(bytes.size() + 1);
  result.first(bytes.size()).copyFrom(bytes);
  result.back() = 0;
  return result;
}

}  // namespace

ZC_TEST("ModuleDependencyProvenanceQueryTest.DescriptorAndKeyContractAreExact") {
  ZC_EXPECT(ModuleDependencyProvenance::descriptor.admission ==
            query::CapabilityAdmission::FinalSealedSnapshot);
  ZC_EXPECT(ModuleDependencyProvenance::descriptor.retention == query::RetentionClass::Retained);
  auto key = tests::test_identity_detail::module();
  auto encoded = ModuleDependencyProvenance::encodeKey(key);
  auto decoded = ModuleDependencyProvenance::decodeKey(encoded.asPtr());
  ZC_REQUIRE(decoded != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(decoded).encode().asPtr() == encoded.asPtr());
  ZC_EXPECT(ModuleDependencyProvenance::decodeKey(withTrailingByte(encoded.asPtr()).asPtr()) ==
            zc::none);
}

ZC_TEST("ModuleDependencyProvenanceQueryTest.SourceOriginRequiresStrictNonemptySites") {
  zc::Vector<ModuleDependencyProvenanceSite> empty;
  ZC_EXPECT(ModuleDependencyProvenanceOrigin::source(zc::mv(empty)) == zc::none);

  auto snapshot = sourceSnapshot();
  zc::Vector<ModuleDependencyProvenanceSite> duplicate;
  duplicate.add(site(snapshot, 3, 1, 0, 1));
  duplicate.add(site(snapshot, 3, 2, 1, 2));
  ZC_EXPECT(ModuleDependencyProvenanceOrigin::source(zc::mv(duplicate)) == zc::none);

  zc::Vector<ModuleDependencyProvenanceSite> reordered;
  reordered.add(site(snapshot, 4, 2, 1, 2));
  reordered.add(site(snapshot, 3, 1, 0, 1));
  ZC_EXPECT(ModuleDependencyProvenanceOrigin::source(zc::mv(reordered)) == zc::none);
}

ZC_TEST("ModuleDependencyProvenanceQueryTest.RequestOriginAlternativesCannotDrift") {
  auto module = tests::test_identity_detail::module();
  auto snapshot = sourceSnapshot();

  zc::Vector<ModuleDependencyProvenanceEntry> sourceAsPrelude;
  sourceAsPrelude.add(ModuleDependencyProvenanceEntry(sourceRequest(module, "dependency"_zc),
                                                      ModuleDependencyProvenanceOrigin::prelude()));
  ZC_EXPECT(ModuleDependencyProvenanceMap::from(module.clone(), snapshot.source().clone(),
                                                snapshot.contentDigest(),
                                                zc::mv(sourceAsPrelude)) == zc::none);

  zc::Vector<ModuleDependencyProvenanceEntry> preludeAsSource;
  preludeAsSource.add(
      ModuleDependencyProvenanceEntry(preludeRequest(module), sourceOrigin(snapshot, 1, 1, 0, 1)));
  ZC_EXPECT(ModuleDependencyProvenanceMap::from(module.clone(), snapshot.source().clone(),
                                                snapshot.contentDigest(),
                                                zc::mv(preludeAsSource)) == zc::none);
}

ZC_TEST("ModuleDependencyProvenanceQueryTest.StructuralEqualityDetectsCandidateMutations") {
  auto module = tests::test_identity_detail::module();
  auto firstSnapshot = sourceSnapshot();
  auto first =
      mapWith(sourceRequest(module, "dependency"_zc), sourceOrigin(firstSnapshot, 1, 1, 0, 6));

  auto cloned = first.clone();
  ZC_EXPECT(first.sameAs(cloned));

  auto secondSnapshot = sourceSnapshot();
  auto changedNode =
      mapWith(sourceRequest(module, "dependency"_zc), sourceOrigin(secondSnapshot, 1, 2, 0, 6));
  ZC_EXPECT(!first.sameAs(changedNode));

  auto thirdSnapshot = sourceSnapshot();
  auto changedSpan =
      mapWith(sourceRequest(module, "dependency"_zc), sourceOrigin(thirdSnapshot, 1, 1, 1, 6));
  ZC_EXPECT(!first.sameAs(changedSpan));

  auto fourthSnapshot = sourceSnapshot();
  auto changedRequest = mapWith(sourceRequest(module, "other_dependency"_zc),
                                sourceOrigin(fourthSnapshot, 1, 1, 0, 6));
  ZC_EXPECT(!first.sameAs(changedRequest));
}

}  // namespace zomlang::compiler::workspace::module_graph_query
