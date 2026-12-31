// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/graph/module-initialization-capability.h"

#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::workspace {
namespace {

using tests::test_identity_detail::coreCrate;
using tests::test_identity_detail::crate;
using tests::test_identity_detail::scalar;

bool sameKey(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return leftBytes.asPtr() == rightBytes.asPtr();
}

bool sameCrate(const identity::CrateKey& left, const identity::CrateKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return leftBytes.asPtr() == rightBytes.asPtr();
}

identity::CrateKey secondCrate() {
  zc::Maybe<identity::BuildScriptProducerKey> noOutput;
  auto compilation = identity::CompilationConfigKey::from(
      identity::CompilationDomain::Target, tests::test_identity_detail::target(),
      identity::SemanticCompilerOptionsKey::from(2026, true, false, true), zc::mv(noOutput));
  ZC_IF_SOME(value, compilation) {
    auto result = identity::CrateKey::from(
        tests::test_identity_detail::userUnit(), identity::CrateTargetKind::Binary,
        scalar<identity::TargetName>("second"_zc), zc::mv(value));
    ZC_IF_SOME(admitted, result) { return zc::mv(admitted); }
  }
  ZC_FAIL_REQUIRE("invalid semantic identity test second crate");
}

identity::ModuleKey module(const identity::CrateKey& owner, zc::StringPtr name) {
  zc::Vector<identity::ModulePathSegment> path;
  path.add(scalar<identity::ModulePathSegment>(name));
  auto result = identity::ModuleKey::from(owner.clone(), zc::mv(path));
  ZC_REQUIRE(result != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(result));
}

}  // namespace

ZC_TEST("CrossCrateInitializationCapability selects the canonical offending module") {
  const auto root = crate();
  const auto dependency = coreCrate();
  const auto rootModule = module(root, "root"_zc);
  const auto dependencyBeta = module(dependency, "beta"_zc);
  const auto dependencyAlpha = module(dependency, "alpha"_zc);
  zc::Vector<ModuleInitializationActionSummary> summaries;
  summaries.add(ModuleInitializationActionSummary{rootModule.clone(), true});
  summaries.add(ModuleInitializationActionSummary{dependencyAlpha.clone(), true});
  summaries.add(ModuleInitializationActionSummary{dependencyBeta.clone(), false});
  summaries.add(ModuleInitializationActionSummary{dependencyBeta.clone(), true});
  zc::Vector<identity::CrateKey> requestedRoots;
  requestedRoots.add(root.clone());
  auto capability = classifyCrossCrateInitialization(requestedRoots.asPtr(), summaries.asPtr());
  ZC_EXPECT(capability.unsupported);
  ZC_REQUIRE(capability.offendingModule != zc::none);
  const auto alphaBytes = dependencyAlpha.encode();
  const auto betaBytes = dependencyBeta.encode();
  const bool betaFirst = [&]() {
    const size_t shared =
        alphaBytes.size() < betaBytes.size() ? alphaBytes.size() : betaBytes.size();
    for (size_t index = 0; index < shared; ++index) {
      if (betaBytes[index] != alphaBytes[index]) return betaBytes[index] < alphaBytes[index];
    }
    return betaBytes.size() < alphaBytes.size();
  }();
  ZC_REQUIRE(betaFirst);
  ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), dependencyBeta));

  ZC_REQUIRE(capability.offendingCrate != zc::none);
  ZC_EXPECT(sameCrate(ZC_ASSERT_NONNULL(capability.offendingCrate), dependency));

  zc::Vector<ModuleInitializationActionSummary> rootOnly;
  rootOnly.add(ModuleInitializationActionSummary{rootModule.clone(), true});
  const auto supported = classifyCrossCrateInitialization(requestedRoots.asPtr(), rootOnly.asPtr());
  ZC_EXPECT(!supported.unsupported);
  ZC_EXPECT(supported.offendingModule == zc::none);
  ZC_EXPECT(supported.offendingCrate == zc::none);

  const auto secondRoot = secondCrate();
  ZC_REQUIRE(!sameCrate(root, secondRoot));
  zc::Vector<identity::CrateKey> multipleRoots;
  multipleRoots.add(root.clone());
  multipleRoots.add(secondRoot.clone());
  const auto secondRootModule = module(secondRoot, "root"_zc);
  zc::Vector<ModuleInitializationActionSummary> multipleRootSummaries;
  multipleRootSummaries.add(ModuleInitializationActionSummary{rootModule.clone(), true});
  multipleRootSummaries.add(ModuleInitializationActionSummary{secondRootModule.clone(), true});
  multipleRootSummaries.add(ModuleInitializationActionSummary{dependencyAlpha.clone(), true});
  const auto multipleSupported =
      classifyCrossCrateInitialization(multipleRoots.asPtr(), multipleRootSummaries.asPtr());
  ZC_EXPECT(multipleSupported.unsupported);
  ZC_EXPECT(multipleSupported.offendingModule != zc::none);
  ZC_EXPECT(multipleSupported.offendingCrate != zc::none);
  ZC_EXPECT(sameCrate(ZC_ASSERT_NONNULL(multipleSupported.offendingCrate), dependency));
}

ZC_TEST("MutableGlobalCapability rejects mutable bindings in task-capable crates") {
  const auto root = crate();
  const auto dependency = coreCrate();
  const auto dependencySecond = secondCrate();
  const auto rootMutable = module(root, "mutable"_zc);
  const auto rootTask = module(root, "task"_zc);
  const auto dependencyMutable = module(dependency, "mutable"_zc);
  const auto dependencyTask = module(dependency, "task"_zc);
  const auto otherTask = module(dependencySecond, "task"_zc);
  {
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(ModuleInitializationActionSummary{rootMutable.clone(), false, true, false});
    summaries.add(ModuleInitializationActionSummary{rootTask.clone(), false, false, true});
    summaries.add(ModuleInitializationActionSummary{dependencyTask.clone(), false, false, true});
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), rootMutable));
  }
  {
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(ModuleInitializationActionSummary{dependencyMutable.clone(), false, true, false});
    summaries.add(ModuleInitializationActionSummary{dependencyTask.clone(), false, false, true});
    summaries.add(ModuleInitializationActionSummary{otherTask.clone(), false, false, true});
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), dependencyMutable));
  }
  {
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(ModuleInitializationActionSummary{dependencyMutable.clone(), false, true, false});
    summaries.add(ModuleInitializationActionSummary{otherTask.clone(), false, false, true});
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(!capability.unsupported);
  }
  {
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(ModuleInitializationActionSummary{rootTask.clone(), false, false, true});
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(!capability.unsupported);
  }
}

}  // namespace zomlang::compiler::workspace
