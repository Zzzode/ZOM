// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/graph/module-graph-cycle-witness.h"

#include "compiler/binder/diagnostics/module-graph-source-diagnostic-projector.h"
#include "compiler/identity/source/source-snapshot.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::binder {
namespace {

using tests::test_identity_detail::coreCrate;
using tests::test_identity_detail::crate;
using tests::test_identity_detail::scalar;

identity::ModuleKey module(const identity::CrateKey& owner, zc::StringPtr first,
                           zc::StringPtr second = nullptr) {
  zc::Vector<identity::ModulePathSegment> path;
  path.add(scalar<identity::ModulePathSegment>(first));
  if (second != nullptr) path.add(scalar<identity::ModulePathSegment>(second));
  auto result = identity::ModuleKey::from(owner.clone(), zc::mv(path));
  ZC_REQUIRE(result != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

identity::ModuleResolutionPolicyKey policy() {
  auto value = identity::ModuleResolutionPolicyKey::from(
      identity::UnicodeNormalizationPolicy::Nfc, identity::CaseComparisonPolicy::CaseSensitive,
      identity::SymlinkHandlingPolicy::ResolveThenConfine,
      identity::ModuleContainmentPolicy::DeclaredRootsOnly,
      identity::LocalModuleLookupPolicy::RequesterAncestryAndCrateRoot,
      identity::DependencyAliasLookupPolicy::ExactFirstSegment,
      identity::PreludeLookupPolicy::ConfiguredCratePrelude,
      identity::ModuleCandidateSelectionPolicy::AllDistinctMatchesNoPrecedence);
  ZC_REQUIRE(value != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(value));
}

identity::ModuleResolutionKey request(const identity::ModuleKey& requester,
                                      identity::ModuleDependencyKind kind) {
  if (kind == identity::ModuleDependencyKind::Prelude) {
    zc::Maybe<zc::Vector<identity::ModulePathSegment>> noPath;
    zc::Maybe<identity::DependencyAlias> noAlias;
    auto value = identity::ModuleResolutionKey::from(requester.clone(), kind, zc::mv(noPath),
                                                     zc::mv(noAlias), policy());
    ZC_REQUIRE(value != zc::none);
    return zc::mv(ZC_REQUIRE_NONNULL(value));
  }
  zc::Vector<identity::ModulePathSegment> path;
  path.add(scalar<identity::ModulePathSegment>("dep"_zc));
  zc::Maybe<zc::Vector<identity::ModulePathSegment>> normalizedPath(zc::mv(path));
  zc::Maybe<identity::DependencyAlias> alias(scalar<identity::DependencyAlias>("dep"_zc));
  auto value = identity::ModuleResolutionKey::from(requester.clone(), kind, zc::mv(normalizedPath),
                                                   zc::mv(alias), policy());
  ZC_REQUIRE(value != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(value));
}

ModuleGraphCycleEdge requireEdge(identity::ModuleResolutionKey&& req,
                                 identity::ModuleKey&& dependency) {
  auto edge = ModuleGraphCycleEdge::from(zc::mv(req), zc::mv(dependency));
  ZC_REQUIRE(edge != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(edge));
}

}  // namespace

ZC_TEST("ModuleGraphCycleWitness encodes canonical cycles and detects foreign reexports") {
  const auto owner = crate();
  const auto a = module(owner, "a"_zc);
  const auto b = module(owner, "b"_zc);
  zc::Vector<ModuleGraphCycleEdge> edges;
  edges.add(requireEdge(request(a, identity::ModuleDependencyKind::Import), b.clone()));
  edges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
  auto witness = ModuleGraphCycleWitness::from(zc::mv(edges));
  ZC_REQUIRE(witness != zc::none);
  const auto& value = ZC_REQUIRE_NONNULL(witness);
  ZC_REQUIRE(value.edges().size() == 2);
  ZC_EXPECT(!value.usesForeignReexport());
  ZC_EXPECT(value.closingEdge().request().requester().encode().asPtr() == b.encode().asPtr());
  ZC_EXPECT(value.closingEdge().dependency().encode().asPtr() == a.encode().asPtr());
  const auto encoded = value.encodeCanonical();
  auto decoded = ModuleGraphCycleWitness::decodeCanonical(encoded.asPtr());
  ZC_REQUIRE(decoded != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(decoded).encodeCanonical().asPtr() == encoded.asPtr());
  ZC_EXPECT(value.clone().encodeCanonical().asPtr() == encoded.asPtr());

  zc::Vector<ModuleGraphCycleEdge> foreignEdges;
  foreignEdges.add(
      requireEdge(request(a, identity::ModuleDependencyKind::ForeignReexport), b.clone()));
  foreignEdges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
  auto foreign = ModuleGraphCycleWitness::from(zc::mv(foreignEdges));
  ZC_REQUIRE(foreign != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(foreign).usesForeignReexport());
}

ZC_TEST("ModuleGraphCycleWitness rejects malformed cycles and bounded wire corruption") {
  const auto owner = crate();
  const auto a = module(owner, "a"_zc);
  const auto b = module(owner, "b"_zc);
  const auto c = module(owner, "c"_zc);
  const auto foreign = module(coreCrate(), "foreign"_zc);
  ZC_EXPECT(ModuleGraphCycleEdge::from(request(a, identity::ModuleDependencyKind::Import),
                                       foreign.clone()) == zc::none);
  ZC_EXPECT(ModuleGraphCycleWitness::from(zc::Vector<ModuleGraphCycleEdge>()) == zc::none);
  {
    zc::Vector<ModuleGraphCycleEdge> edges;
    edges.add(requireEdge(request(a, identity::ModuleDependencyKind::Import), b.clone()));
    ZC_EXPECT(ModuleGraphCycleWitness::from(zc::mv(edges)) == zc::none);
  }
  {
    zc::Vector<ModuleGraphCycleEdge> edges;
    edges.add(requireEdge(request(a, identity::ModuleDependencyKind::Prelude), b.clone()));
    edges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
    ZC_EXPECT(ModuleGraphCycleWitness::from(zc::mv(edges)) == zc::none);
  }
  {
    zc::Vector<ModuleGraphCycleEdge> edges;
    edges.add(requireEdge(request(a, identity::ModuleDependencyKind::Import), b.clone()));
    edges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), c.clone()));
    ZC_EXPECT(ModuleGraphCycleWitness::from(zc::mv(edges)) == zc::none);
  }
  {
    zc::Vector<ModuleGraphCycleEdge> edges;
    edges.add(requireEdge(request(a, identity::ModuleDependencyKind::Import), b.clone()));
    edges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
    edges.add(requireEdge(request(a, identity::ModuleDependencyKind::Import), b.clone()));
    edges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
    ZC_EXPECT(ModuleGraphCycleWitness::from(zc::mv(edges)) == zc::none);
  }
  zc::Vector<ModuleGraphCycleEdge> validEdges;
  validEdges.add(requireEdge(request(a, identity::ModuleDependencyKind::Import), b.clone()));
  validEdges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
  auto valid = ModuleGraphCycleWitness::from(zc::mv(validEdges));
  ZC_REQUIRE(valid != zc::none);
  const auto encoded = ZC_ASSERT_NONNULL(valid).encodeCanonical();
  ZC_EXPECT(ModuleGraphCycleWitness::decodeCanonical(
                encoded.asPtr().slice(0, encoded.size() - 1)) == zc::none);
  ZC_EXPECT(ModuleGraphCycleWitness::decodeCanonical(zc::ArrayPtr<const uint8_t>()) == zc::none);
  auto wrongDomain = zc::heapArray(encoded.asPtr());
  wrongDomain[0] ^= 0x01;
  ZC_EXPECT(ModuleGraphCycleWitness::decodeCanonical(wrongDomain.asPtr()) == zc::none);
  zc::Vector<uint8_t> trailing(encoded.size() + 1);
  trailing.addAll(encoded.asPtr());
  trailing.add(0x00);
  ZC_EXPECT(ModuleGraphCycleWitness::decodeCanonical(trailing.asPtr()) == zc::none);
}

ZC_TEST("ModuleGraphCycleDiagnosticProjector projects import and reexport cycles") {
  const auto owner = crate();
  const auto a = module(owner, "a"_zc);
  const auto b = module(owner, "b"_zc);
  auto snapshot = identity::ImmutableSourceSnapshot::from(tests::test_identity_detail::source(),
                                                          zc::heapArray("abcd"_zcb));
  ZC_REQUIRE(snapshot != zc::none);
  auto span0 = ZC_REQUIRE_NONNULL(snapshot).span(0, 2);
  auto span1 = ZC_REQUIRE_NONNULL(snapshot).span(2, 4);
  ZC_REQUIRE(span0 != zc::none);
  ZC_REQUIRE(span1 != zc::none);
  zc::Vector<ModuleGraphCycleEdge> importEdges;
  importEdges.add(requireEdge(request(a, identity::ModuleDependencyKind::Import), b.clone()));
  importEdges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
  auto importWitness = ModuleGraphCycleWitness::from(zc::mv(importEdges));
  ZC_REQUIRE(importWitness != zc::none);
  const auto& importWitnessValue = ZC_ASSERT_NONNULL(importWitness);
  zc::Vector<ModuleGraphCycleSite> importSites;
  for (size_t index = 0; index < importWitnessValue.edges().size(); ++index) {
    const auto& edge = importWitnessValue.edges()[index];
    auto span = index == 0 ? zc::mv(ZC_ASSERT_NONNULL(span0)) : zc::mv(ZC_ASSERT_NONNULL(span1));
    importSites.add(ModuleGraphCycleSite(edge.request().requester().clone(), edge.request().clone(),
                                         zc::mv(span), index));
  }
  auto projected =
      projectModuleGraphCycleFailure(ZC_ASSERT_NONNULL(importWitness), importSites.asPtr());
  ZC_REQUIRE(projected.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& importBatch = projected.get<diagnostics::SemanticDiagnosticFactBatch>();
  ZC_REQUIRE(importBatch.facts.size() == 1);
  ZC_EXPECT(importBatch.facts[0].code() == diagnostics::DiagID::CircularImport);
  ZC_EXPECT(importBatch.provenance.size() >= 2);

  auto reexportSnapshot = identity::ImmutableSourceSnapshot::from(
      tests::test_identity_detail::source(), zc::heapArray("abcd"_zcb));
  ZC_REQUIRE(reexportSnapshot != zc::none);
  auto reexportSpan0 = ZC_REQUIRE_NONNULL(reexportSnapshot).span(0, 2);
  auto reexportSpan1 = ZC_REQUIRE_NONNULL(reexportSnapshot).span(2, 4);
  ZC_REQUIRE(reexportSpan0 != zc::none);
  ZC_REQUIRE(reexportSpan1 != zc::none);
  zc::Vector<ModuleGraphCycleEdge> reexportEdges;
  reexportEdges.add(
      requireEdge(request(a, identity::ModuleDependencyKind::ForeignReexport), b.clone()));
  reexportEdges.add(requireEdge(request(b, identity::ModuleDependencyKind::Import), a.clone()));
  auto reexportWitness = ModuleGraphCycleWitness::from(zc::mv(reexportEdges));
  ZC_REQUIRE(reexportWitness != zc::none);
  const auto& reexportWitnessValue = ZC_ASSERT_NONNULL(reexportWitness);
  zc::Vector<ModuleGraphCycleSite> reexportSites;
  for (size_t index = 0; index < reexportWitnessValue.edges().size(); ++index) {
    const auto& edge = reexportWitnessValue.edges()[index];
    auto span = index == 0 ? zc::mv(ZC_ASSERT_NONNULL(reexportSpan0))
                           : zc::mv(ZC_ASSERT_NONNULL(reexportSpan1));
    reexportSites.add(ModuleGraphCycleSite(edge.request().requester().clone(),
                                           edge.request().clone(), zc::mv(span), index));
  }
  auto reexportProjected =
      projectModuleGraphCycleFailure(ZC_ASSERT_NONNULL(reexportWitness), reexportSites.asPtr());
  ZC_REQUIRE(reexportProjected.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& reexportBatch = reexportProjected.get<diagnostics::SemanticDiagnosticFactBatch>();
  ZC_REQUIRE(reexportBatch.facts.size() == 1);
  ZC_EXPECT(reexportBatch.facts[0].code() == diagnostics::DiagID::CircularReexport);

  auto invalidProjection = projectModuleGraphCycleFailure(ZC_ASSERT_NONNULL(importWitness),
                                                          reexportSites.asPtr().slice(0, 1));
  ZC_EXPECT(invalidProjection.is<diagnostics::SemanticDiagnosticBatchProjectionFailure>());
  ZC_EXPECT(invalidProjection.get<diagnostics::SemanticDiagnosticBatchProjectionFailure>() ==
            diagnostics::SemanticDiagnosticBatchProjectionFailure::InvalidFactProjection);
}

}  // namespace zomlang::compiler::binder
