// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/graph/module-initialization-capability.h"

#include "compiler/identity/source/source-snapshot.h"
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

identity::SourceSpan sourceSpan(uint64_t start, uint64_t end) {
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      tests::test_identity_detail::source(),
      zc::heapArray("capability-source-0123456789abcdefghijklmnopqrstuvwxyz-0123456789"_zcb));
  ZC_REQUIRE(snapshot != zc::none);
  ZC_IF_SOME(value, snapshot) {
    auto span = value.span(start, end);
    ZC_REQUIRE(span != zc::none);
    return zc::mv(ZC_REQUIRE_NONNULL(span));
  }
  ZC_UNREACHABLE
}

zc::Array<uint8_t> orderingKey(uint8_t byte) {
  uint8_t bytes[1] = {byte};
  return zc::heapArray(zc::ArrayPtr<uint8_t>(bytes, 1));
}

ModuleCapabilityAnchor anchor(uint64_t start, uint64_t end, bool taskConstruct, uint8_t tieBreak) {
  return ModuleCapabilityAnchor{sourceSpan(start, end), identity::DefId(), taskConstruct,
                                orderingKey(tieBreak)};
}

ModuleInitializationActionSummary dynamicSummary(const identity::ModuleKey& owner) {
  return ModuleInitializationActionSummary{owner.clone(), true,    false, false, 0,
                                           zc::none,      zc::none};
}

ModuleInitializationActionSummary summary(
    const identity::ModuleKey& owner, bool hasMutable, bool hasTask, uint32_t order,
    zc::Maybe<ModuleCapabilityAnchor> mutableAnchor = zc::none,
    zc::Maybe<ModuleCapabilityAnchor> taskAnchor = zc::none) {
  return ModuleInitializationActionSummary{
      owner.clone(), false, hasMutable, hasTask, order, zc::mv(mutableAnchor), zc::mv(taskAnchor)};
}

}  // namespace

ZC_TEST("CrossCrateInitializationCapability selects the canonical offending module") {
  const auto root = crate();
  const auto dependency = coreCrate();
  const auto rootModule = module(root, "root"_zc);
  const auto dependencyBeta = module(dependency, "beta"_zc);
  const auto dependencyAlpha = module(dependency, "alpha"_zc);
  zc::Vector<ModuleInitializationActionSummary> summaries;
  summaries.add(dynamicSummary(rootModule));
  summaries.add(dynamicSummary(dependencyAlpha));
  summaries.add(dynamicSummary(dependencyBeta));
  summaries.add(summary(dependencyBeta, true, false, 0));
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
  rootOnly.add(dynamicSummary(rootModule));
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
  multipleRootSummaries.add(dynamicSummary(rootModule));
  multipleRootSummaries.add(dynamicSummary(secondRootModule));
  multipleRootSummaries.add(dynamicSummary(dependencyAlpha));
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
    // Same module: the later byteStart task construct is the offending anchor.
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(
        summary(rootMutable, true, true, 0, anchor(10, 12, false, 1), anchor(20, 24, true, 2)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), rootMutable));
    ZC_EXPECT(capability.offendingTaskConstruct);
    ZC_REQUIRE(capability.offendingSpan != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(capability.offendingSpan).byteStart() == 20);
  }
  {
    // Same module: a mutable binding after the task construct is the anchor.
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(
        summary(rootMutable, true, true, 0, anchor(30, 34, false, 2), anchor(10, 14, true, 1)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), rootMutable));
    ZC_EXPECT(!capability.offendingTaskConstruct);
    ZC_REQUIRE(capability.offendingSpan != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(capability.offendingSpan).byteStart() == 30);
  }
  {
    // Cross-module: deterministic module order beats raw byteStart.
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(rootMutable, true, false, 0, anchor(10, 12, false, 1)));
    summaries.add(summary(rootTask, false, true, 1, zc::none, anchor(5, 9, true, 2)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), rootTask));
    ZC_EXPECT(capability.offendingTaskConstruct);
    ZC_REQUIRE(capability.offendingSpan != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(capability.offendingSpan).byteStart() == 5);
  }
  {
    // Cross-module: the later module's mutable binding is the anchor.
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(rootTask, false, true, 0, zc::none, anchor(5, 9, true, 1)));
    summaries.add(summary(rootMutable, true, false, 1, anchor(10, 12, false, 2)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), rootMutable));
    ZC_EXPECT(!capability.offendingTaskConstruct);
    ZC_REQUIRE(capability.offendingSpan != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(capability.offendingSpan).byteStart() == 10);
  }
  {
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(dependencyMutable, true, false, 0, anchor(1, 2, false, 1)));
    summaries.add(summary(dependencyTask, false, true, 1, zc::none, anchor(3, 4, true, 2)));
    summaries.add(summary(otherTask, false, true, 0, zc::none, anchor(1, 2, true, 1)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), dependencyTask));
    ZC_EXPECT(capability.offendingTaskConstruct);
  }
  {
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(dependencyMutable, true, false, 0, anchor(1, 2, false, 1)));
    summaries.add(summary(otherTask, false, true, 0, zc::none, anchor(1, 2, true, 1)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(!capability.unsupported);
  }
  {
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(rootTask, false, true, 0, zc::none, anchor(1, 2, true, 1)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(!capability.unsupported);
  }
}

ZC_TEST("ModuleInitializationCapability covers tie breaks clones and anchorless fallbacks") {
  const auto root = crate();
  const auto second = secondCrate();
  const auto shortModule = module(root, "a"_zc);
  const auto longModule = module(root, "longer"_zc);
  const auto secondModule = module(second, "a"_zc);

  const auto first = anchor(10, 12, false, 1);
  const auto cloned = first.clone();
  ZC_EXPECT(cloned.span.byteStart() == 10);
  ZC_EXPECT(cloned.span.byteEnd() == 12);
  ZC_EXPECT(cloned.definition == first.definition);
  ZC_EXPECT(cloned.taskConstruct == first.taskConstruct);
  ZC_EXPECT(cloned.orderingKey.asPtr() == first.orderingKey.asPtr());

  {
    // Same module order across different module keys exercises key length and
    // bytewise comparison; the later mutable anchor wins the tie.
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(longModule, true, false, 0, anchor(10, 12, false, 1)));
    summaries.add(summary(shortModule, true, false, 0, anchor(10, 12, false, 2)));
    summaries.add(summary(shortModule, false, true, 0, zc::none, anchor(20, 22, true, 3)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), shortModule));

    zc::Vector<ModuleInitializationActionSummary> reversed;
    reversed.add(summary(shortModule, true, false, 0, anchor(10, 12, false, 1)));
    reversed.add(summary(longModule, true, false, 0, anchor(10, 12, false, 2)));
    reversed.add(summary(shortModule, false, true, 0, zc::none, anchor(20, 22, true, 3)));
    auto reversedCapability = classifyMutableGlobalCapabilities(reversed.asPtr());
    ZC_EXPECT(reversedCapability.unsupported);
  }
  {
    // Same span and ordering key tie-break on byteEnd and task kind.
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(shortModule, true, false, 0, anchor(10, 12, false, 1)));
    summaries.add(summary(shortModule, false, true, 0, zc::none, anchor(10, 14, true, 1)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_EXPECT(capability.offendingTaskConstruct);
    ZC_REQUIRE(capability.offendingSpan != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(capability.offendingSpan).byteEnd() == 14);

    zc::Vector<ModuleInitializationActionSummary> reverseEnd;
    reverseEnd.add(summary(shortModule, true, false, 0, anchor(10, 14, false, 1)));
    reverseEnd.add(summary(shortModule, false, true, 0, zc::none, anchor(10, 12, true, 1)));
    auto reverseCapability = classifyMutableGlobalCapabilities(reverseEnd.asPtr());
    ZC_EXPECT(reverseCapability.unsupported);
    ZC_EXPECT(!reverseCapability.offendingTaskConstruct);
  }
  {
    // Anchored and anchorless candidates exercise the null-anchor ordering and
    // the anchorless selected fallback.
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(shortModule, true, false, 0, anchor(10, 12, false, 1)));
    summaries.add(summary(shortModule, false, true, 0, zc::none, zc::none));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_EXPECT(!capability.offendingTaskConstruct);
    ZC_REQUIRE(capability.offendingSpan != zc::none);

    zc::Vector<ModuleInitializationActionSummary> reverseAnchor;
    reverseAnchor.add(summary(shortModule, true, false, 0, zc::none, zc::none));
    reverseAnchor.add(summary(shortModule, false, true, 0, zc::none, anchor(10, 12, true, 1)));
    auto reverseCapability = classifyMutableGlobalCapabilities(reverseAnchor.asPtr());
    ZC_EXPECT(reverseCapability.unsupported);
    ZC_EXPECT(reverseCapability.offendingTaskConstruct);
    ZC_REQUIRE(reverseCapability.offendingSpan != zc::none);

    zc::Vector<ModuleInitializationActionSummary> bothAnchorless;
    bothAnchorless.add(summary(shortModule, true, false, 0));
    bothAnchorless.add(summary(shortModule, false, true, 0));
    auto anchorlessCapability = classifyMutableGlobalCapabilities(bothAnchorless.asPtr());
    ZC_EXPECT(anchorlessCapability.unsupported);
    ZC_EXPECT(anchorlessCapability.offendingSpan == zc::none);
    ZC_EXPECT(anchorlessCapability.offendingDefinition == zc::none);
  }
  {
    // Two offending crates: the canonical smaller module key replaces the first
    // selection, including an anchorless replacement.
    const auto rootBytes = longModule.encode();
    const auto secondBytes = secondModule.encode();
    const auto rootFirst = rootBytes.asPtr() < secondBytes.asPtr();
    const auto& earlier = rootFirst ? secondModule : longModule;
    const auto& later = rootFirst ? longModule : secondModule;
    zc::Vector<ModuleInitializationActionSummary> summaries;
    summaries.add(summary(earlier, true, false, 0, anchor(10, 12, false, 1)));
    summaries.add(summary(earlier, false, true, 0, zc::none, anchor(20, 22, true, 2)));
    summaries.add(summary(later, true, false, 0, anchor(30, 32, false, 3)));
    summaries.add(summary(later, false, true, 0, zc::none, anchor(40, 42, true, 4)));
    auto capability = classifyMutableGlobalCapabilities(summaries.asPtr());
    ZC_EXPECT(capability.unsupported);
    ZC_REQUIRE(capability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(capability.offendingModule), later));
    ZC_REQUIRE(capability.offendingSpan != zc::none);

    zc::Vector<ModuleInitializationActionSummary> anchorlessLater;
    anchorlessLater.add(summary(earlier, true, false, 0, anchor(10, 12, false, 1)));
    anchorlessLater.add(summary(earlier, false, true, 0, zc::none, anchor(20, 22, true, 2)));
    anchorlessLater.add(summary(later, true, false, 0));
    anchorlessLater.add(summary(later, false, true, 0));
    auto anchorlessCapability = classifyMutableGlobalCapabilities(anchorlessLater.asPtr());
    ZC_EXPECT(anchorlessCapability.unsupported);
    ZC_REQUIRE(anchorlessCapability.offendingModule != zc::none);
    ZC_EXPECT(sameKey(ZC_ASSERT_NONNULL(anchorlessCapability.offendingModule), later));
    ZC_EXPECT(anchorlessCapability.offendingSpan == zc::none);
    ZC_EXPECT(anchorlessCapability.offendingDefinition == zc::none);
  }
}

}  // namespace zomlang::compiler::workspace
