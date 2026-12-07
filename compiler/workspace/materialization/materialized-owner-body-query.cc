// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/materialization/materialized-owner-body-query.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/binder/query/binding-query-rejection.h"
#include "compiler/binder/query/binding-source-span.h"
#include "compiler/binder/stable/stable-binding-codec.h"
#include "compiler/parser/query/parse-source-query.h"
#include "compiler/query/query-database.h"
#include "compiler/query/source-query-input.h"
#include "compiler/workspace/query/binding/workspace-owner-body-query.h"
#include "query-descriptor-inventory.generated.h"

namespace zomlang::compiler::workspace::module_graph_query {
namespace {

using OwnerBodyProviderResult = query::CapabilityProviderResult<MaterializeOwnerBody>;

bool skeletonContainsOwner(const binder::BoundModuleSkeleton& skeleton,
                           const binder::StableOwnerBodyQueryKey& owner) {
  for (const auto& candidate : skeleton.bodyOwners().values()) {
    if (candidate == owner) { return true; }
  }
  return false;
}

zc::Maybe<binder::BoundOwnerBody> acquireOwnerBody(
    query::CapabilityQueryContext<MaterializeOwnerBody>& context,
    const incremental_binding_query::ContextualBodyOwnerKey& key,
    zc::Maybe<OwnerBodyProviderResult>& rejection) {
  auto result = context.get<binder::BindOwnerBody>(key.clone());
  if (result.isRuntimeFailure() || result.kind() != query::QueryValueKind::Value) {
    return zc::none;
  }
  const auto& value = result.value().storage();
  if (value.is<binder::BinderSourceRejected>()) {
    auto encoded = binder::encodeStableBindingDiagnosticFacts(
        value.get<binder::BinderSourceRejected>().diagnostics.values());
    if (encoded == zc::none) { return zc::none; }
    auto diagnostics =
        query::CapabilityFailureContract<MaterializeOwnerBody,
                                         query::SourceRejection<diagnostics::DiagnosticFact>>::
            decode(ZC_ASSERT_NONNULL(encoded).asPtr());
    if (diagnostics == zc::none) { return zc::none; }
    rejection = OwnerBodyProviderResult::sourceRejected<diagnostics::DiagnosticFact>(
        zc::mv(ZC_ASSERT_NONNULL(diagnostics)));
    return zc::none;
  }
  if (value.is<binder::BinderKeyRejected>()) {
    rejection = OwnerBodyProviderResult::keyRejected<binder::BinderKeyFailure>(
        value.get<binder::BinderKeyRejected>().failure.clone());
    return zc::none;
  }
  const auto& bound = value.get<binder::BinderQueryValue<binder::BoundOwnerBody>>();
  if (bound.diagnostics.values().size() != 0 || bound.value.owner() != key.body()) {
    return zc::none;
  }
  return bound.value.clone();
}

zc::Maybe<binder::OwnerAllocationRange> acquireOwnerAllocation(
    query::CapabilityQueryContext<MaterializeOwnerBody>& context,
    const incremental_binding_query::ContextualBodyOwnerKey& key,
    zc::Maybe<OwnerBodyProviderResult>& rejection) {
  auto moduleKey = incremental_binding_query::ContextualModuleKey::from(
      key.contextRoots().clone(), key.body().module().clone());
  auto result = context.get<binder::ModuleBindingAllocationPlanQuery>(zc::mv(moduleKey));
  if (result.isRuntimeFailure() || result.kind() != query::QueryValueKind::Value) {
    return zc::none;
  }
  const auto& value = result.value().storage();
  if (value.is<binder::BinderSourceRejected>()) {
    auto encoded = binder::encodeStableBindingDiagnosticFacts(
        value.get<binder::BinderSourceRejected>().diagnostics.values());
    if (encoded == zc::none) { return zc::none; }
    auto diagnostics =
        query::CapabilityFailureContract<MaterializeOwnerBody,
                                         query::SourceRejection<diagnostics::DiagnosticFact>>::
            decode(ZC_ASSERT_NONNULL(encoded).asPtr());
    if (diagnostics == zc::none) { return zc::none; }
    rejection = OwnerBodyProviderResult::sourceRejected<diagnostics::DiagnosticFact>(
        zc::mv(ZC_ASSERT_NONNULL(diagnostics)));
    return zc::none;
  }
  if (value.is<binder::BinderKeyRejected>()) {
    rejection = OwnerBodyProviderResult::keyRejected<binder::BinderKeyFailure>(
        value.get<binder::BinderKeyRejected>().failure.clone());
    return zc::none;
  }
  const auto& plan = value.get<binder::BinderQueryValue<binder::ModuleBindingAllocationPlan>>();
  if (plan.diagnostics.values().size() != 0 || plan.value.key() != key.body().module()) {
    return zc::none;
  }
  zc::Maybe<binder::OwnerAllocationRange> allocation;
  for (const auto& candidate : plan.value.owners().values()) {
    if (candidate.owner() != key.body()) { continue; }
    if (allocation != zc::none) { return zc::none; }
    allocation = candidate.clone();
  }
  return allocation;
}

zc::Maybe<zc::Vector<binder::OwnerLocalBindingId>> materializeOwnerLocalBindings(
    identity::SemanticContextBrand context, identity::ModuleId module,
    const binder::OwnerAllocationRange& allocation, const binder::BoundOwnerBody& stableWitness) {
  if (!module.belongsTo(context) || allocation.owner() != stableWitness.owner() ||
      allocation.ownerLocalCount() != stableWitness.bindings().values().size()) {
    return zc::none;
  }
  auto allocator = binder::ModuleLocalIdentityAllocator::create(context, module);
  if (allocator == zc::none ||
      !ZC_ASSERT_NONNULL(allocator).skipOwnerLocalBindings(allocation.ownerLocalBegin())) {
    return zc::none;
  }
  zc::Vector<binder::OwnerLocalBindingId> identities(allocation.ownerLocalCount());
  for (uint32_t index = 0; index < allocation.ownerLocalCount(); ++index) {
    auto identity = ZC_ASSERT_NONNULL(allocator).allocateOwnerLocalBinding();
    if (identity == zc::none) { return zc::none; }
    identities.add(ZC_ASSERT_NONNULL(identity));
  }
  return identities;
}

zc::Maybe<identity::DefId> materializedDefinition(const MaterializedModuleSkeleton& skeleton,
                                                  const binder::StableDefinitionQueryKey& key);

zc::Maybe<binder::BindingTarget> materializeBindingTarget(
    const MaterializedModuleSkeleton& skeleton, const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> ownerLocalIdentities,
    const binder::StableBindingTargetKey& stableTarget) {
  const auto& value = stableTarget.value();
  if (value.is<binder::StableDefinitionBindingTarget>()) {
    const auto& definition = value.get<binder::StableDefinitionBindingTarget>().definition;
    auto materialized = materializedDefinition(skeleton, definition);
    if (materialized == zc::none) { return zc::none; }
    return binder::BindingTarget::definition(ZC_ASSERT_NONNULL(materialized));
  }
  if (value.is<binder::StableModuleBindingTarget>()) {
    const auto& module = value.get<binder::StableModuleBindingTarget>().module;
    if (module != skeleton.module()) { return zc::none; }
    return binder::BindingTarget::module(skeleton.identities().module());
  }
  if (value.is<binder::StableSemanticImportBindingTarget>()) {
    return binder::BindingTarget::semanticImport(
        value.get<binder::StableSemanticImportBindingTarget>().import.binding().clone());
  }
  if (value.is<binder::StableOwnerLocalBindingTarget>()) {
    const auto& local = value.get<binder::StableOwnerLocalBindingTarget>();
    if (local.owner != stableWitness.owner() ||
        ownerLocalIdentities.size() != stableWitness.bindings().values().size()) {
      return zc::none;
    }
    for (size_t index = 0; index < stableWitness.bindings().values().size(); ++index) {
      if (stableWitness.bindings().values()[index].key() == local.binding) {
        return binder::BindingTarget::ownerLocal(ownerLocalIdentities[index]);
      }
    }
    return zc::none;
  }
  if (value.is<binder::StableGenericParameterBindingTarget>()) {
    const auto& parameter = value.get<binder::StableGenericParameterBindingTarget>().parameter;
    if (parameter.module() != skeleton.module()) { return zc::none; }
    for (const auto& identity : skeleton.identities().genericParameters()) {
      if (identity.key() == parameter.parameter()) {
        return binder::BindingTarget::genericParameter(identity.handle());
      }
    }
    return zc::none;
  }
  if (value.is<binder::StableCallableParameterBindingTarget>()) {
    const auto& parameter = value.get<binder::StableCallableParameterBindingTarget>().parameter;
    if (parameter.module() != skeleton.module()) { return zc::none; }
    for (const auto& identity : skeleton.identities().callableParameters()) {
      if (identity.key() == parameter.parameter()) {
        return binder::BindingTarget::callableParameter(identity.handle());
      }
    }
  }
  return zc::none;
}

zc::Maybe<identity::DefId> materializedDefinition(const MaterializedModuleSkeleton& skeleton,
                                                  const binder::StableDefinitionQueryKey& key) {
  const auto findIn = [&](const binder::MaterializedModuleSkeletonIdentities& identities)
      -> zc::Maybe<identity::DefId> {
    zc::Maybe<identity::DefId> result;
    for (const auto& candidate : identities.definitions()) {
      if (candidate.key() != key.definition()) { continue; }
      if (result != zc::none) { return zc::none; }
      result = candidate.handle();
    }
    return result;
  };
  auto result = findIn(skeleton.identities());
  for (const auto& dependency : skeleton.dependencySkeletonLeases()) {
    auto candidate = findIn(dependency.capability().identities());
    if (candidate == zc::none) { continue; }
    if (result != zc::none) { return zc::none; }
    result = ZC_ASSERT_NONNULL(candidate);
  }
  return result;
}

zc::Maybe<zc::Vector<binder::ShadowTargetFact>> materializeShadowTargets(
    const MaterializedModuleSkeleton& skeleton, const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> ownerLocalIdentities) {
  zc::Vector<binder::ShadowTargetFact> result(stableWitness.shadowTargets().values().size());
  for (const auto& stable : stableWitness.shadowTargets().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    auto binding =
        materializeBindingTarget(skeleton, stableWitness, ownerLocalIdentities, stable.binding());
    auto shadowed =
        materializeBindingTarget(skeleton, stableWitness, ownerLocalIdentities, stable.shadowed());
    if (binding == zc::none || shadowed == zc::none) { return zc::none; }
    result.add(binder::ShadowTargetFact{zc::mv(ZC_ASSERT_NONNULL(binding)),
                                        zc::mv(ZC_ASSERT_NONNULL(shadowed))});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::ClosureFreeVariableFact>> materializeClosureFreeVariables(
    const MaterializedModuleSkeleton& skeleton, const binder::OwnerBodyProvenance& provenance,
    const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> ownerLocalIdentities) {
  const auto& provenanceEntries = provenance.detachedProvenance().entries();
  zc::Vector<binder::ClosureFreeVariableFact> result(
      stableWitness.closureFreeVariables().values().size());
  for (const auto& stable : stableWitness.closureFreeVariables().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    zc::Vector<binder::FreeVariableFact> variables(stable.variables().values().size());
    for (const auto& variable : stable.variables().values()) {
      auto target = materializeBindingTarget(skeleton, stableWitness, ownerLocalIdentities,
                                             variable.target());
      if (target == zc::none) { return zc::none; }
      zc::Vector<ast::NodeId> referenceSites(variable.referencePaths().values().size());
      for (const auto& path : variable.referencePaths().values()) {
        zc::Maybe<ast::NodeId> node;
        for (const auto& entry : provenanceEntries) {
          if (entry.path != path) { continue; }
          if (node != zc::none) { return zc::none; }
          node = entry.node;
        }
        if (node == zc::none) { return zc::none; }
        referenceSites.add(ZC_ASSERT_NONNULL(node));
      }
      variables.add(
          binder::FreeVariableFact{zc::mv(ZC_ASSERT_NONNULL(target)), zc::mv(referenceSites)});
    }
    result.add(binder::ClosureFreeVariableFact{stable.closure().clone(), zc::mv(variables)});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::ExplicitClosureCaptureFact>> materializeExplicitClosureCaptures(
    const MaterializedModuleSkeleton& skeleton, const identity::SourceFileKey& source,
    const binder::OwnerBodyProvenance& provenance, const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> ownerLocalIdentities,
    const parser::CanonicalParsedSource& parsedSource) {
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none || parsedSource.canonicalSourceKey() != source.encode().asPtr() ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest())
    return zc::none;
  zc::Vector<binder::ExplicitClosureCaptureFact> result(
      stableWitness.explicitClosureCaptures().values().size());
  for (const auto& stable : stableWitness.explicitClosureCaptures().values()) {
    if (stable.owner() != stableWitness.owner()) return zc::none;
    zc::Maybe<ast::NodeId> captureList;
    for (const auto& entry : provenance.detachedProvenance().entries()) {
      if (entry.path != stable.captureListPath()) continue;
      if (captureList != zc::none) return zc::none;
      captureList = entry.node;
    }
    auto span = captureList == zc::none
                    ? zc::Maybe<identity::SourceSpan>()
                    : binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                                ZC_ASSERT_NONNULL(captureList));
    if (captureList == zc::none || span == zc::none ||
        !parsedSource.tree().contains(ZC_ASSERT_NONNULL(captureList)) ||
        parsedSource.tree().node(ZC_ASSERT_NONNULL(captureList)).kind !=
            ast::SyntaxKind::CaptureList)
      return zc::none;
    zc::Vector<binder::ExplicitCaptureBindingFact> captures(stable.captures().values().size());
    for (const auto& capture : stable.captures().values()) {
      zc::Maybe<ast::NodeId> item;
      for (const auto& entry : provenance.detachedProvenance().entries()) {
        if (entry.path != capture.itemPath()) continue;
        if (item != zc::none) return zc::none;
        item = entry.node;
      }
      auto target =
          materializeBindingTarget(skeleton, stableWitness, ownerLocalIdentities, capture.target());
      auto itemSpan = item == zc::none
                          ? zc::Maybe<identity::SourceSpan>()
                          : binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                                      ZC_ASSERT_NONNULL(item));
      if (item == zc::none || target == zc::none || itemSpan == zc::none) return zc::none;
      captures.add(binder::ExplicitCaptureBindingFact{ZC_ASSERT_NONNULL(item),
                                                      zc::mv(ZC_ASSERT_NONNULL(target)),
                                                      zc::mv(ZC_ASSERT_NONNULL(itemSpan))});
    }
    result.add(
        binder::ExplicitClosureCaptureFact{stable.closure().clone(), ZC_ASSERT_NONNULL(captureList),
                                           zc::mv(ZC_ASSERT_NONNULL(span)), zc::mv(captures)});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::BindingResolution>> materializeResolutions(
    const MaterializedModuleSkeleton& skeleton, const binder::OwnerBodyProvenance& provenance,
    const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> ownerLocalIdentities) {
  const auto& provenanceEntries = provenance.detachedProvenance().entries();
  zc::Vector<binder::BindingResolution> result(stableWitness.resolutions().values().size());
  for (const auto& stable : stableWitness.resolutions().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenanceEntries) {
      if (entry.path != stable.usePath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    auto binding =
        materializeBindingTarget(skeleton, stableWitness, ownerLocalIdentities, stable.binding());
    auto canonicalTarget = materializeBindingTarget(skeleton, stableWitness, ownerLocalIdentities,
                                                    stable.canonicalTarget());
    if (node == zc::none || binding == zc::none || canonicalTarget == zc::none) { return zc::none; }
    result.add(binder::BindingResolution{
        ZC_ASSERT_NONNULL(node),
        binder::BindingResolutionValue(binder::BoundNameResolution{
            zc::mv(ZC_ASSERT_NONNULL(binding)), zc::mv(ZC_ASSERT_NONNULL(canonicalTarget)),
            stable.nameSpace(), stable.origin()})});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::BoundSelfType>> materializeSelfTypes(
    const MaterializedModuleSkeleton& skeleton, const identity::SourceFileKey& source,
    const binder::OwnerBodyProvenance& provenance, const binder::BoundOwnerBody& stableWitness,
    const parser::CanonicalParsedSource& parsedSource) {
  if (parsedSource.canonicalSourceKey() != source.encode().asPtr()) { return zc::none; }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  zc::Vector<binder::BoundSelfType> result(stableWitness.selfTypes().values().size());
  for (const auto& stable : stableWitness.selfTypes().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenance.detachedProvenance().entries()) {
      if (entry.path != stable.syntaxPath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    if (node == zc::none || !parsedSource.tree().contains(ZC_ASSERT_NONNULL(node)) ||
        parsedSource.tree().node(ZC_ASSERT_NONNULL(node)).kind != ast::SyntaxKind::NamedTypeExpr) {
      return zc::none;
    }
    zc::Maybe<identity::DefId> definition;
    const auto& stableOwner = stable.selfOwner().value();
    if (stableOwner.is<binder::StableNominalSelfOwner>()) {
      const auto& target = stableOwner.get<binder::StableNominalSelfOwner>().definition;
      definition = materializedDefinition(skeleton, target);
      if (definition == zc::none) { return zc::none; }
      auto span = binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                            ZC_ASSERT_NONNULL(node));
      if (span == zc::none) { return zc::none; }
      result.add(binder::BoundSelfType{
          ZC_ASSERT_NONNULL(node),
          binder::SelfOwner(binder::NominalSelfOwner{ZC_ASSERT_NONNULL(definition)}),
          zc::mv(ZC_ASSERT_NONNULL(span))});
      continue;
    }
    if (stableOwner.is<binder::StableInterfaceSelfOwner>()) {
      const auto& target = stableOwner.get<binder::StableInterfaceSelfOwner>().definition;
      definition = materializedDefinition(skeleton, target);
      if (definition == zc::none) { return zc::none; }
      auto span = binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                            ZC_ASSERT_NONNULL(node));
      if (span == zc::none) { return zc::none; }
      result.add(binder::BoundSelfType{
          ZC_ASSERT_NONNULL(node),
          binder::SelfOwner(binder::InterfaceSelfOwner{ZC_ASSERT_NONNULL(definition)}),
          zc::mv(ZC_ASSERT_NONNULL(span))});
      continue;
    }
    return zc::none;
  }
  return result;
}

zc::Maybe<zc::Vector<binder::BoundThis>> materializeThisBindings(
    const MaterializedModuleSkeleton& skeleton, const identity::SourceFileKey& source,
    const binder::OwnerBodyProvenance& provenance, const binder::BoundOwnerBody& stableWitness,
    const parser::CanonicalParsedSource& parsedSource) {
  if (parsedSource.canonicalSourceKey() != source.encode().asPtr()) { return zc::none; }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  zc::Vector<binder::BoundThis> result(stableWitness.thisBindings().values().size());
  for (const auto& stable : stableWitness.thisBindings().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenance.detachedProvenance().entries()) {
      if (entry.path != stable.expressionPath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    zc::Maybe<identity::CallableParameterId> receiver;
    for (const auto& identity : skeleton.identities().callableParameters()) {
      if (identity.key() != stable.receiver().parameter()) { continue; }
      if (receiver != zc::none) { return zc::none; }
      receiver = identity.handle();
    }
    auto span = node == zc::none
                    ? zc::Maybe<identity::SourceSpan>()
                    : binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                                ZC_ASSERT_NONNULL(node));
    if (node == zc::none || receiver == zc::none || span == zc::none ||
        !parsedSource.tree().contains(ZC_ASSERT_NONNULL(node)) ||
        parsedSource.tree().node(ZC_ASSERT_NONNULL(node)).kind != ast::SyntaxKind::ThisExpr) {
      return zc::none;
    }
    result.add(binder::BoundThis{ZC_ASSERT_NONNULL(node),
                                 binder::ThisBinding{ZC_ASSERT_NONNULL(receiver)},
                                 zc::mv(ZC_ASSERT_NONNULL(span))});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::MaterializedFailedLookupFact>> materializeFailedLookups(
    const binder::OwnerBodyProvenance& provenance, const binder::BoundOwnerBody& stableWitness) {
  const auto& provenanceEntries = provenance.detachedProvenance().entries();
  zc::Vector<binder::MaterializedFailedLookupFact> result(
      stableWitness.failedLookups().values().size());
  for (const auto& stable : stableWitness.failedLookups().values()) {
    const auto& owner = stable.owner().value();
    if (!owner.is<binder::BinderBodyQueryOwner>() ||
        owner.get<binder::BinderBodyQueryOwner>().body != stableWitness.owner()) {
      return zc::none;
    }
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenanceEntries) {
      if (entry.path != stable.usePath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    if (node == zc::none) { return zc::none; }
    result.add(binder::MaterializedFailedLookupFact{ZC_ASSERT_NONNULL(node), stable.nameSpace(),
                                                    stable.name().clone(),
                                                    stable.outcome().clone()});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::MaterializedFailedControlTransferFact>>
materializeFailedControlTransfers(const binder::OwnerBodyProvenance& provenance,
                                  const binder::BoundOwnerBody& stableWitness) {
  const auto& provenanceEntries = provenance.detachedProvenance().entries();
  zc::Vector<binder::MaterializedFailedControlTransferFact> result(
      stableWitness.failedControlTransfers().values().size());
  for (const auto& stable : stableWitness.failedControlTransfers().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenanceEntries) {
      if (entry.path != stable.transferPath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    if (node == zc::none) { return zc::none; }
    result.add(binder::MaterializedFailedControlTransferFact{ZC_ASSERT_NONNULL(node), stable.kind(),
                                                             stable.reason()});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::DeferredMemberFact>> materializeDeferredMembers(
    const identity::SourceFileKey& source, const binder::OwnerBodyProvenance& provenance,
    const binder::BoundOwnerBody& stableWitness,
    const parser::CanonicalParsedSource& parsedSource) {
  if (parsedSource.canonicalSourceKey() != source.encode().asPtr()) { return zc::none; }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  const auto& entries = provenance.detachedProvenance().entries();
  const auto findNode = [&](const binder::LocalSyntaxPath& path) -> zc::Maybe<ast::NodeId> {
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : entries) {
      if (entry.path != path) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    return node;
  };
  const auto& tree = parsedSource.tree();
  zc::Vector<binder::DeferredMemberFact> result(stableWitness.deferredMembers().values().size());
  for (const auto& stable : stableWitness.deferredMembers().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    auto node = findNode(stable.usePath());
    auto base = findNode(stable.basePath());
    if (node == zc::none || base == zc::none || !tree.contains(ZC_ASSERT_NONNULL(node)) ||
        !tree.contains(ZC_ASSERT_NONNULL(base))) {
      return zc::none;
    }
    zc::Vector<binder::Namespace> expectedNamespaces(stable.expectedNamespaces().values().size());
    for (const auto nameSpace : stable.expectedNamespaces().values()) {
      expectedNamespaces.add(nameSpace);
    }
    zc::Vector<ast::NodeId> genericArguments(stable.genericArgumentPaths().values().size());
    for (const auto& path : stable.genericArgumentPaths().values()) {
      auto argument = findNode(path);
      if (argument == zc::none || !tree.contains(ZC_ASSERT_NONNULL(argument))) { return zc::none; }
      genericArguments.add(ZC_ASSERT_NONNULL(argument));
    }
    const auto& syntax = tree.node(ZC_ASSERT_NONNULL(node));
    zc::Maybe<identity::DeclaredDefinitionName> name;
    if (syntax.kind == ast::SyntaxKind::MemberExpression) {
      if (ast::NodeId(syntax.payload.words[ast::kMemberExpressionObjectWord]) !=
          ZC_ASSERT_NONNULL(base)) {
        return zc::none;
      }
      const auto access = static_cast<ast::MemberAccessKind>(
          syntax.payload.words[ast::kMemberExpressionAccessWord]);
      if ((stable.accessKind() == binder::MemberAccessKind::Dot &&
           access != ast::MemberAccessKind::Dot) ||
          (stable.accessKind() == binder::MemberAccessKind::Optional &&
           access != ast::MemberAccessKind::Optional) ||
          (stable.accessKind() == binder::MemberAccessKind::Qualified &&
           access != ast::MemberAccessKind::Qualified)) {
        return zc::none;
      }
      name = identity::DeclaredDefinitionName::fromSource(
          tree.ident(ast::IdentId(syntax.payload.words[ast::kMemberExpressionPropertyWord])));
    } else if (syntax.kind == ast::SyntaxKind::NamedTypeExpr &&
               stable.accessKind() == binder::MemberAccessKind::Qualified &&
               ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]) ==
                   ZC_ASSERT_NONNULL(base) &&
               tree.node(ZC_ASSERT_NONNULL(base)).kind == ast::SyntaxKind::ModulePath) {
      const auto& pathSyntax = tree.node(ZC_ASSERT_NONNULL(base));
      const ast::IdentList segments{pathSyntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                    pathSyntax.payload.words[ast::kModulePathSegmentsSizeWord]};
      const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                    syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
      if (!tree.contains(segments) || !tree.contains(arguments)) { return zc::none; }
      const auto names = tree.identList(segments);
      const auto argumentNodes = tree.list(arguments);
      if (names.size() < 2 || argumentNodes.size() != genericArguments.size()) { return zc::none; }
      for (size_t index = 0; index < argumentNodes.size(); ++index) {
        if (argumentNodes[index] != genericArguments[index]) { return zc::none; }
      }
      name = identity::DeclaredDefinitionName::fromSource(tree.ident(names[names.size() - 1]));
    } else {
      return zc::none;
    }
    auto span = binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                          ZC_ASSERT_NONNULL(node));
    if (name == zc::none || ZC_ASSERT_NONNULL(name) != stable.member() || span == zc::none) {
      return zc::none;
    }
    result.add(binder::DeferredMemberFact{
        ZC_ASSERT_NONNULL(node), ZC_ASSERT_NONNULL(base), zc::mv(ZC_ASSERT_NONNULL(name)),
        zc::mv(expectedNamespaces), zc::mv(genericArguments), zc::mv(ZC_ASSERT_NONNULL(span))});
  }
  return result;
}

}  // namespace

struct MaterializedOwnerBody::Impl final {
  Impl(incremental_binding_query::ContextualBodyOwnerKey&& key,
       identity::SemanticContextBrand context, query::DatabaseRevision revision,
       identity::ContextFingerprint&& fingerprint, identity::ModuleId module,
       SkeletonLease&& skeleton, identity::SourceFileKey&& source, ProvenanceLease&& provenance,
       binder::BoundOwnerBody&& stableWitness, binder::OwnerAllocationRange&& allocation,
       zc::Vector<binder::ScopeId>&& scopeIdentities,
       zc::Vector<binder::NodeScopeFact>&& nodeScopes,
       zc::Vector<binder::OwnerLocalBindingFact>&& ownerLocalBindings,
       zc::Vector<binder::AnonymousEntityFact>&& anonymousEntities,
       zc::Vector<binder::BindingResolution>&& resolutions,
       zc::Vector<binder::BoundSelfType>&& selfTypes, zc::Vector<binder::BoundThis>&& thisBindings,
       zc::Vector<binder::ShadowTargetFact>&& shadowTargets, zc::Vector<binder::LabelFact>&& labels,
       zc::Vector<binder::ControlTransferFact>&& controlTransfers,
       zc::Vector<binder::ClosureFreeVariableFact>&& closureFreeVariables,
       zc::Vector<binder::ExplicitClosureCaptureFact>&& explicitCaptures,
       zc::Vector<binder::MaterializedFailedLookupFact>&& failedLookups,
       zc::Vector<binder::MaterializedFailedControlTransferFact>&& failedControlTransfers,
       zc::Vector<binder::DeferredMemberFact>&& deferredMembers) noexcept
      : key(zc::mv(key)),
        context(context),
        revision(revision),
        fingerprint(zc::mv(fingerprint)),
        module(module),
        skeleton(zc::mv(skeleton)),
        source(zc::mv(source)),
        provenance(zc::mv(provenance)),
        stableWitness(zc::mv(stableWitness)),
        allocation(zc::mv(allocation)),
        scopeIdentities(zc::mv(scopeIdentities)),
        nodeScopes(zc::mv(nodeScopes)),
        ownerLocalBindings(zc::mv(ownerLocalBindings)),
        anonymousEntities(zc::mv(anonymousEntities)),
        resolutions(zc::mv(resolutions)),
        selfTypes(zc::mv(selfTypes)),
        thisBindings(zc::mv(thisBindings)),
        shadowTargets(zc::mv(shadowTargets)),
        labels(zc::mv(labels)),
        controlTransfers(zc::mv(controlTransfers)),
        closureFreeVariables(zc::mv(closureFreeVariables)),
        explicitCaptures(zc::mv(explicitCaptures)),
        failedLookups(zc::mv(failedLookups)),
        failedControlTransfers(zc::mv(failedControlTransfers)),
        deferredMembers(zc::mv(deferredMembers)) {}

  incremental_binding_query::ContextualBodyOwnerKey key;
  identity::SemanticContextBrand context;
  query::DatabaseRevision revision;
  identity::ContextFingerprint fingerprint;
  identity::ModuleId module;
  SkeletonLease skeleton;
  identity::SourceFileKey source;
  ProvenanceLease provenance;
  binder::BoundOwnerBody stableWitness;
  binder::OwnerAllocationRange allocation;
  zc::Vector<binder::ScopeId> scopeIdentities;
  zc::Vector<binder::NodeScopeFact> nodeScopes;
  zc::Vector<binder::OwnerLocalBindingFact> ownerLocalBindings;
  zc::Vector<binder::AnonymousEntityFact> anonymousEntities;
  zc::Vector<binder::BindingResolution> resolutions;
  zc::Vector<binder::BoundSelfType> selfTypes;
  zc::Vector<binder::BoundThis> thisBindings;
  zc::Vector<binder::ShadowTargetFact> shadowTargets;
  zc::Vector<binder::LabelFact> labels;
  zc::Vector<binder::ControlTransferFact> controlTransfers;
  zc::Vector<binder::ClosureFreeVariableFact> closureFreeVariables;
  zc::Vector<binder::ExplicitClosureCaptureFact> explicitCaptures;
  zc::Vector<binder::MaterializedFailedLookupFact> failedLookups;
  zc::Vector<binder::MaterializedFailedControlTransferFact> failedControlTransfers;
  zc::Vector<binder::DeferredMemberFact> deferredMembers;
};

MaterializedOwnerBody::MaterializedOwnerBody(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
MaterializedOwnerBody::~MaterializedOwnerBody() noexcept(false) = default;
MaterializedOwnerBody::MaterializedOwnerBody(MaterializedOwnerBody&&) noexcept = default;
MaterializedOwnerBody& MaterializedOwnerBody::operator=(MaterializedOwnerBody&&) noexcept = default;

zc::Maybe<zc::Vector<binder::ScopeId>> MaterializedOwnerBody::materializeScopeIdentities(
    identity::ModuleId module, const binder::OwnerAllocationRange& allocation,
    const binder::BoundOwnerBody& stableWitness) {
  if (allocation.owner() != stableWitness.owner() ||
      allocation.scopeCount() != stableWitness.scopes().values().size() ||
      static_cast<uint64_t>(allocation.scopeBegin()) + allocation.scopeCount() >
          static_cast<uint64_t>(0xffffffffu)) {
    return zc::none;
  }
  zc::Vector<binder::ScopeId> identities(allocation.scopeCount());
  for (uint32_t index = 0; index < allocation.scopeCount(); ++index) {
    identities.add(binder::ScopeId(module, allocation.scopeBegin() + index));
  }
  return identities;
}

zc::Maybe<zc::Vector<binder::NodeScopeFact>> MaterializedOwnerBody::materializeNodeScopes(
    const MaterializedModuleSkeleton& skeleton, const binder::OwnerBodyProvenance& provenance,
    const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities) {
  const auto bodyScopes = stableWitness.scopes().values();
  if (bodyScopes.size() != scopeIdentities.size()) { return zc::none; }
  zc::Vector<binder::NodeScopeFact> result(stableWitness.nodeScopes().values().size());
  for (const auto& fact : stableWitness.nodeScopes().values()) {
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenance.detachedProvenance().entries()) {
      if (entry.path != fact.nodePath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    auto scope = skeleton.scopeFor(fact.scope());
    if (scope == zc::none) {
      for (size_t index = 0; index < bodyScopes.size(); ++index) {
        if (bodyScopes[index].scope() == fact.scope()) {
          scope = scopeIdentities[index];
          break;
        }
      }
    }
    if (node == zc::none || scope == zc::none) { return zc::none; }
    result.add(binder::NodeScopeFact{ZC_ASSERT_NONNULL(node), ZC_ASSERT_NONNULL(scope)});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::OwnerLocalBindingFact>>
MaterializedOwnerBody::materializeOwnerLocalBindingFacts(
    const MaterializedModuleSkeleton& skeleton, const identity::SourceFileKey& source,
    const binder::OwnerBodyProvenance& provenance, const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities,
    zc::ArrayPtr<const binder::OwnerLocalBindingId> identities,
    const binder::OwnerBodySyntax& syntax, const parser::CanonicalParsedSource& parsedSource) {
  if (identities.size() != stableWitness.bindings().values().size() ||
      parsedSource.canonicalSourceKey() != source.encode().asPtr() ||
      syntax.owner() != stableWitness.owner().owner()) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  auto traversal = binder::OwnerBodySyntaxTraversal::from(syntax.detachedSyntax());
  if (traversal == zc::none) { return zc::none; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  zc::Vector<binder::OwnerLocalBindingFact> result(identities.size());
  for (size_t index = 0; index < identities.size(); ++index) {
    const auto& fact = stableWitness.bindings().values()[index];
    zc::Maybe<size_t> entryIndex;
    zc::Maybe<const binder::ModuleBodyProvenanceEntry&> provenanceEntry;
    for (size_t candidate = 0; candidate < entries.size(); ++candidate) {
      if (entries[candidate].path == fact.key().path()) {
        if (entryIndex != zc::none) { return zc::none; }
        entryIndex = candidate;
      }
    }
    for (const auto& candidate : provenance.detachedProvenance().entries()) {
      if (candidate.path == fact.key().path()) {
        if (provenanceEntry != zc::none) { return zc::none; }
        provenanceEntry = candidate;
      }
    }
    auto scope = skeleton.scopeFor(fact.declaringScope());
    if (scope == zc::none) {
      for (size_t candidate = 0; candidate < stableWitness.scopes().values().size(); ++candidate) {
        if (stableWitness.scopes().values()[candidate].scope() == fact.declaringScope()) {
          scope = scopeIdentities[candidate];
          break;
        }
      }
    }
    if (entryIndex == zc::none || provenanceEntry == zc::none || scope == zc::none) {
      return zc::none;
    }
    const auto& entry = entries[ZC_ASSERT_NONNULL(entryIndex)];
    binder::DefinitionSite site =
        binder::DefinitionSite::declaration(ZC_ASSERT_NONNULL(provenanceEntry).node);
    if (fact.kind() == binder::OwnerLocalBindingKind::Local ||
        fact.kind() == binder::OwnerLocalBindingKind::PatternBinding) {
      uint32_t ancestorIndex = entry.parentIndex;
      zc::Maybe<size_t> introducerIndex;
      const auto expectedKind = fact.kind() == binder::OwnerLocalBindingKind::Local
                                    ? ast::SyntaxKind::VariableDeclarator
                                    : ast::SyntaxKind::ForInStatement;
      while (ancestorIndex != 0xffffffffu) {
        if (ancestorIndex >= entries.size()) { return zc::none; }
        const auto& ancestor = entries[ancestorIndex];
        if (ancestor.syntaxKind == expectedKind ||
            (fact.kind() == binder::OwnerLocalBindingKind::PatternBinding &&
             (ancestor.syntaxKind == ast::SyntaxKind::MatchArmStmt ||
              ancestor.syntaxKind == ast::SyntaxKind::MatchArmExpr))) {
          introducerIndex = ancestorIndex;
          break;
        }
        ancestorIndex = ancestor.parentIndex;
      }
      if (introducerIndex == zc::none) { return zc::none; }
      const auto& introducer = entries[ZC_ASSERT_NONNULL(introducerIndex)];
      zc::Maybe<ast::NodeId> introducerNode;
      for (const auto& candidate : provenance.detachedProvenance().entries()) {
        if (candidate.path != introducer.path) { continue; }
        if (introducerNode != zc::none) { return zc::none; }
        introducerNode = candidate.node;
      }
      if (introducerNode == zc::none ||
          introducer.path.components().size() >= entry.path.components().size()) {
        return zc::none;
      }
      zc::Vector<uint32_t> patternPath;
      for (size_t component = introducer.path.components().size();
           component < entry.path.components().size(); ++component) {
        patternPath.add(entry.path.components()[component]);
      }
      site =
          binder::DefinitionSite::pattern(ZC_ASSERT_NONNULL(introducerNode), zc::mv(patternPath));
    }
    auto span = ZC_ASSERT_NONNULL(snapshot).span(ZC_ASSERT_NONNULL(provenanceEntry).byteStart,
                                                 ZC_ASSERT_NONNULL(provenanceEntry).byteEnd);
    if (span == zc::none) { return zc::none; }
    result.add(binder::OwnerLocalBindingFact{
        identities[index], ZC_ASSERT_NONNULL(provenanceEntry).node, zc::mv(site), fact.kind(),
        fact.name().clone(), fact.nameSpace(), ZC_ASSERT_NONNULL(scope),
        zc::mv(ZC_ASSERT_NONNULL(span)), fact.activation()});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::AnonymousEntityFact>>
MaterializedOwnerBody::materializeAnonymousEntities(
    identity::SemanticContextBrand context, identity::ModuleId module,
    const binder::OwnerAllocationRange& allocation, const identity::SourceFileKey& source,
    const binder::OwnerBodyProvenance& provenance, const binder::BoundOwnerBody& stableWitness,
    const parser::CanonicalParsedSource& parsedSource) {
  const size_t expectedCount = stableWitness.closures().values().size() +
                               stableWitness.explicitClosureCaptures().values().size();
  if (!module.belongsTo(context) || allocation.owner() != stableWitness.owner() ||
      allocation.anonymousCount() != expectedCount ||
      parsedSource.canonicalSourceKey() != source.encode().asPtr()) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  auto allocator = binder::ModuleLocalIdentityAllocator::create(context, module);
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest() ||
      allocator == zc::none ||
      !ZC_ASSERT_NONNULL(allocator).skipAnonymousOwnerLocals(allocation.anonymousBegin())) {
    return zc::none;
  }

  zc::Vector<binder::AnonymousEntityFact> result(expectedCount);
  auto append = [&](const binder::AnonymousOwnerLocalKey& key) {
    zc::Maybe<const binder::ModuleBodyProvenanceEntry&> provenanceEntry;
    for (const auto& entry : provenance.detachedProvenance().entries()) {
      if (entry.path != key.path()) { continue; }
      if (provenanceEntry != zc::none) { return false; }
      provenanceEntry = entry;
    }
    if (provenanceEntry == zc::none ||
        !parsedSource.tree().contains(ZC_ASSERT_NONNULL(provenanceEntry).node)) {
      return false;
    }
    const auto node = ZC_ASSERT_NONNULL(provenanceEntry).node;
    const auto syntax = parsedSource.tree().node(node).kind;
    if ((key.role() == binder::AnonymousOwnerLocalRole::Closure &&
         syntax != ast::SyntaxKind::FunctionExpression &&
         syntax != ast::SyntaxKind::LambdaExpression) ||
        (key.role() == binder::AnonymousOwnerLocalRole::FunctionExpression &&
         syntax != ast::SyntaxKind::FunctionExpression)) {
      return false;
    }
    auto identity = ZC_ASSERT_NONNULL(allocator).allocateAnonymousOwnerLocal();
    auto span = binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot), node);
    if (identity == zc::none || span == zc::none) { return false; }
    result.add(binder::AnonymousEntityFact{node, binder::DefinitionSite::declaration(node),
                                           ZC_ASSERT_NONNULL(identity), key.clone(),
                                           zc::mv(ZC_ASSERT_NONNULL(span))});
    return true;
  };
  for (const auto& closure : stableWitness.closures().values()) {
    if (closure.owner() != stableWitness.owner() || !append(closure.closure())) { return zc::none; }
  }
  for (const auto& capture : stableWitness.explicitClosureCaptures().values()) {
    if (capture.owner() != stableWitness.owner() || !append(capture.closure())) { return zc::none; }
  }
  return result;
}

zc::Maybe<zc::Vector<binder::LabelFact>> MaterializedOwnerBody::materializeLabels(
    identity::ModuleId module, const MaterializedModuleSkeleton& skeleton,
    const identity::SourceFileKey& source, const binder::OwnerBodyProvenance& provenance,
    const binder::BoundOwnerBody& stableWitness, const binder::OwnerAllocationRange& allocation,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities,
    const parser::CanonicalParsedSource& parsedSource) {
  const auto stableLabels = stableWitness.labels().values();
  if (parsedSource.canonicalSourceKey() != source.encode().asPtr() ||
      allocation.labelCount() != stableLabels.size() ||
      static_cast<uint64_t>(allocation.labelBegin()) + allocation.labelCount() >
          static_cast<uint64_t>(0xffffffffu)) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  const auto labelOwner =
      [&](const binder::StableScopeOwnerKey& targetScope) -> zc::Maybe<binder::LabelOwner> {
    auto scope = targetScope.clone();
    for (size_t depth = 0; depth <= stableWitness.scopes().values().size(); ++depth) {
      for (const auto& closure : stableWitness.closures().values()) {
        if (closure.scope() == scope) {
          return binder::LabelOwner::anonymous(module, closure.closure().clone());
        }
      }
      zc::Maybe<const binder::StableBodyScopeFact&> bodyScope;
      for (const auto& candidate : stableWitness.scopes().values()) {
        if (candidate.scope() != scope) { continue; }
        if (bodyScope != zc::none) { return zc::none; }
        bodyScope = candidate;
      }
      if (bodyScope == zc::none) { break; }
      scope = ZC_ASSERT_NONNULL(bodyScope).parent().clone();
    }
    if (stableWitness.owner().owner().kind() == binder::StableBodyOwnerKind::Module) {
      return binder::LabelOwner::module(module);
    }
    auto stableDefinition = stableWitness.owner().owner().definitionKey();
    if (stableDefinition == zc::none) { return zc::none; }
    for (const auto& definition : skeleton.identities().definitions()) {
      if (definition.key() == ZC_ASSERT_NONNULL(stableDefinition)) {
        return binder::LabelOwner::callable(definition.handle());
      }
    }
    return zc::none;
  };
  const auto& entries = provenance.detachedProvenance().entries();
  zc::Vector<binder::LabelFact> result(stableLabels.size());
  for (size_t index = 0; index < stableLabels.size(); ++index) {
    const auto& stable = stableLabels[index];
    if (stable.key().owner() != stableWitness.owner()) { return zc::none; }
    zc::Maybe<const binder::ModuleBodyProvenanceEntry&> declaration;
    zc::Maybe<const binder::ModuleBodyProvenanceEntry&> statement;
    for (const auto& entry : entries) {
      if (entry.path == stable.key().declarationPath()) {
        if (declaration != zc::none) { return zc::none; }
        declaration = entry;
      }
      if (entry.path == stable.statementPath()) {
        if (statement != zc::none) { return zc::none; }
        statement = entry;
      }
    }
    auto owner = labelOwner(stable.target().scope());
    auto scope = skeleton.scopeFor(stable.target().scope());
    if (scope == zc::none) {
      for (size_t scopeIndex = 0; scopeIndex < stableWitness.scopes().values().size();
           ++scopeIndex) {
        if (stableWitness.scopes().values()[scopeIndex].scope() == stable.target().scope() &&
            scopeIndex < scopeIdentities.size()) {
          scope = scopeIdentities[scopeIndex];
          break;
        }
      }
    }
    if (scope == zc::none) { return zc::none; }
    auto name = identity::SemanticIdentifier::fromCanonical(stable.name().text());
    auto declarationSpan = declaration == zc::none ? zc::Maybe<identity::SourceSpan>()
                                                   : ZC_ASSERT_NONNULL(snapshot).span(
                                                         ZC_ASSERT_NONNULL(declaration).byteStart,
                                                         ZC_ASSERT_NONNULL(declaration).byteEnd);
    if (owner == zc::none || statement == zc::none || name == zc::none ||
        declarationSpan == zc::none) {
      return zc::none;
    }
    binder::LabelTarget target = stable.target().value().is<binder::StableBlockLabelTarget>()
                                     ? binder::LabelTarget::block(ZC_ASSERT_NONNULL(scope))
                                     : binder::LabelTarget::loop(ZC_ASSERT_NONNULL(scope));
    result.add(binder::LabelFact{
        binder::LabelId(ZC_ASSERT_NONNULL(owner).clone(), allocation.labelBegin() + index),
        zc::mv(ZC_ASSERT_NONNULL(name)), ZC_ASSERT_NONNULL(owner).clone(),
        ZC_ASSERT_NONNULL(statement).node, zc::mv(target),
        zc::mv(ZC_ASSERT_NONNULL(declarationSpan))});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::ControlTransferFact>>
MaterializedOwnerBody::materializeControlTransfers(
    const MaterializedModuleSkeleton& skeleton, const identity::SourceFileKey& source,
    const binder::OwnerBodyProvenance& provenance, const binder::BoundOwnerBody& stableWitness,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities,
    zc::ArrayPtr<const binder::LabelFact> labels,
    const parser::CanonicalParsedSource& parsedSource) {
  if (parsedSource.canonicalSourceKey() != source.encode().asPtr() ||
      labels.size() != stableWitness.labels().values().size()) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  const auto& entries = provenance.detachedProvenance().entries();
  zc::Vector<binder::ControlTransferFact> result(stableWitness.controlTransfers().values().size());
  for (const auto& stable : stableWitness.controlTransfers().values()) {
    if (stable.owner() != stableWitness.owner()) { return zc::none; }
    zc::Maybe<const binder::ModuleBodyProvenanceEntry&> transfer;
    for (const auto& entry : entries) {
      if (entry.path != stable.transferPath()) { continue; }
      if (transfer != zc::none) { return zc::none; }
      transfer = entry;
    }
    if (transfer == zc::none) { return zc::none; }
    auto span = ZC_ASSERT_NONNULL(snapshot).span(ZC_ASSERT_NONNULL(transfer).byteStart,
                                                 ZC_ASSERT_NONNULL(transfer).byteEnd);
    if (span == zc::none) { return zc::none; }
    const auto& targetValue = stable.target().value();
    if (targetValue.is<binder::StableExplicitLabelControlTarget>()) {
      const auto& targetLabel = targetValue.get<binder::StableExplicitLabelControlTarget>().label;
      zc::Maybe<size_t> labelIndex;
      for (size_t index = 0; index < stableWitness.labels().values().size(); ++index) {
        if (stableWitness.labels().values()[index].key() != targetLabel) { continue; }
        if (labelIndex != zc::none) { return zc::none; }
        labelIndex = index;
      }
      if (labelIndex == zc::none) { return zc::none; }
      result.add(binder::ControlTransferFact{
          ZC_ASSERT_NONNULL(transfer).node, stable.kind(),
          binder::ControlTarget(binder::ExplicitLabelControlTarget{
              binder::LabelId(labels[ZC_ASSERT_NONNULL(labelIndex)].identity.owner().clone(),
                              labels[ZC_ASSERT_NONNULL(labelIndex)].identity.index())}),
          zc::mv(ZC_ASSERT_NONNULL(span))});
      continue;
    }
    const auto& stableScope = targetValue.is<binder::StableLoopControlTarget>()
                                  ? targetValue.get<binder::StableLoopControlTarget>().scope
                                  : targetValue.get<binder::StableMatchControlTarget>().scope;
    auto scope = skeleton.scopeFor(stableScope);
    if (scope == zc::none) {
      for (size_t scopeIndex = 0; scopeIndex < stableWitness.scopes().values().size();
           ++scopeIndex) {
        if (stableWitness.scopes().values()[scopeIndex].scope() == stableScope &&
            scopeIndex < scopeIdentities.size()) {
          scope = scopeIdentities[scopeIndex];
          break;
        }
      }
    }
    if (scope == zc::none) { return zc::none; }
    auto target = targetValue.is<binder::StableLoopControlTarget>()
                      ? binder::ControlTarget(binder::LoopControlTarget{ZC_ASSERT_NONNULL(scope)})
                      : binder::ControlTarget(binder::MatchControlTarget{ZC_ASSERT_NONNULL(scope)});
    result.add(binder::ControlTransferFact{ZC_ASSERT_NONNULL(transfer).node, stable.kind(),
                                           zc::mv(target), zc::mv(ZC_ASSERT_NONNULL(span))});
  }
  return result;
}

bool appendLabelResolutions(zc::Vector<binder::BindingResolution>& resolutions,
                            zc::ArrayPtr<const binder::LabelFact> labels,
                            zc::ArrayPtr<const binder::ControlTransferFact> transfers) {
  for (const auto& transfer : transfers) {
    if (!transfer.target.is<binder::ExplicitLabelControlTarget>()) { continue; }
    const auto& target = transfer.target.get<binder::ExplicitLabelControlTarget>().label;
    zc::Maybe<const binder::LabelFact&> label;
    for (const auto& candidate : labels) {
      if (candidate.identity != target) { continue; }
      if (label != zc::none) { return false; }
      label = candidate;
    }
    if (label == zc::none) { return false; }
    resolutions.add(binder::BindingResolution{
        transfer.node,
        binder::BindingResolutionValue(binder::BoundLabelResolution{
            ZC_ASSERT_NONNULL(label).identity.clone(), ZC_ASSERT_NONNULL(label).target.clone()})});
  }
  return true;
}

zc::Maybe<MaterializedOwnerBody> MaterializedOwnerBody::from(
    incremental_binding_query::ContextualBodyOwnerKey&& key, identity::SemanticContextBrand context,
    query::DatabaseRevision revision, identity::ContextFingerprint&& fingerprint,
    identity::ModuleId module, SkeletonLease&& skeleton, identity::SourceFileKey&& source,
    ProvenanceLease&& provenance, binder::BoundOwnerBody&& stableWitness,
    binder::OwnerAllocationRange&& allocation, const binder::OwnerBodySyntax& syntax,
    const MaterializedModuleSkeleton::ParsedSourceLease& parsedSourceLease) {
  const auto& parsedSource = parsedSourceLease.capability();
  const auto& skeletonValue = skeleton.capability();
  if (!context.isValid() || revision.value() == 0 || !module.belongsTo(context) ||
      !skeletonValue.parsedSourceLease().samePublication(parsedSourceLease) ||
      parsedSourceLease.revision() != skeleton.revision() ||
      skeletonValue.contextRoots() != key.contextRoots() ||
      skeletonValue.module() != key.body().module() || skeletonValue.source() != source ||
      skeletonValue.fingerprint().digest() != fingerprint.digest() ||
      skeletonValue.dependencyProvenanceLease().capability().sourceDigest() !=
          parsedSource.contentDigest() ||
      skeleton.capability().revision() != revision || skeleton.capability().context() != context ||
      skeleton.capability().identities().module() != module ||
      provenance.revision() != skeleton.revision() ||
      provenance.capability().owner() != key.body().owner() ||
      syntax.owner() != key.body().owner() ||
      provenance.capability().detachedProvenance().source() != source ||
      key.body() != stableWitness.owner() || allocation.owner() != stableWitness.owner() ||
      allocation.scopeCount() != stableWitness.scopes().values().size() ||
      allocation.ownerLocalCount() != stableWitness.bindings().values().size() ||
      allocation.anonymousCount() != stableWitness.closures().values().size() +
                                         stableWitness.explicitClosureCaptures().values().size() ||
      allocation.labelCount() != stableWitness.labels().values().size()) {
    return zc::none;
  }
  auto ownerLocalBindings =
      materializeOwnerLocalBindings(context, module, allocation, stableWitness);
  auto scopeIdentities = materializeScopeIdentities(module, allocation, stableWitness);
  if (ownerLocalBindings == zc::none || scopeIdentities == zc::none) { return zc::none; }
  auto nodeScopes =
      materializeNodeScopes(skeleton.capability(), provenance.capability(), stableWitness,
                            ZC_ASSERT_NONNULL(scopeIdentities).asPtr());
  auto ownerLocalFacts = materializeOwnerLocalBindingFacts(
      skeleton.capability(), source, provenance.capability(), stableWitness,
      ZC_ASSERT_NONNULL(scopeIdentities).asPtr(), ZC_ASSERT_NONNULL(ownerLocalBindings).asPtr(),
      syntax, parsedSource);
  auto anonymousEntities = materializeAnonymousEntities(
      context, module, allocation, source, provenance.capability(), stableWitness, parsedSource);
  auto resolutions =
      materializeResolutions(skeleton.capability(), provenance.capability(), stableWitness,
                             ZC_ASSERT_NONNULL(ownerLocalBindings).asPtr());
  auto selfTypes = materializeSelfTypes(skeleton.capability(), source, provenance.capability(),
                                        stableWitness, parsedSource);
  auto thisBindings = materializeThisBindings(skeleton.capability(), source,
                                              provenance.capability(), stableWitness, parsedSource);
  auto shadowTargets = materializeShadowTargets(skeleton.capability(), stableWitness,
                                                ZC_ASSERT_NONNULL(ownerLocalBindings).asPtr());
  auto closureFreeVariables =
      materializeClosureFreeVariables(skeleton.capability(), provenance.capability(), stableWitness,
                                      ZC_ASSERT_NONNULL(ownerLocalBindings).asPtr());
  auto explicitCaptures = materializeExplicitClosureCaptures(
      skeleton.capability(), source, provenance.capability(), stableWitness,
      ZC_ASSERT_NONNULL(ownerLocalBindings).asPtr(), parsedSource);
  auto labels = materializeLabels(module, skeleton.capability(), source, provenance.capability(),
                                  stableWitness, allocation,
                                  ZC_ASSERT_NONNULL(scopeIdentities).asPtr(), parsedSource);
  auto controlTransfers =
      labels == zc::none
          ? zc::Maybe<zc::Vector<binder::ControlTransferFact>>()
          : materializeControlTransfers(skeleton.capability(), source, provenance.capability(),
                                        stableWitness, ZC_ASSERT_NONNULL(scopeIdentities).asPtr(),
                                        ZC_ASSERT_NONNULL(labels).asPtr(), parsedSource);
  auto failedLookups = materializeFailedLookups(provenance.capability(), stableWitness);
  auto failedControlTransfers =
      materializeFailedControlTransfers(provenance.capability(), stableWitness);
  auto deferredMembers =
      materializeDeferredMembers(source, provenance.capability(), stableWitness, parsedSource);
  if (nodeScopes == zc::none || ownerLocalFacts == zc::none || anonymousEntities == zc::none ||
      resolutions == zc::none || selfTypes == zc::none || thisBindings == zc::none ||
      shadowTargets == zc::none || closureFreeVariables == zc::none ||
      explicitCaptures == zc::none || labels == zc::none || controlTransfers == zc::none ||
      failedLookups == zc::none || failedControlTransfers == zc::none ||
      deferredMembers == zc::none) {
    return zc::none;
  }
  if (!appendLabelResolutions(ZC_ASSERT_NONNULL(resolutions), ZC_ASSERT_NONNULL(labels).asPtr(),
                              ZC_ASSERT_NONNULL(controlTransfers).asPtr())) {
    return zc::none;
  }
  return MaterializedOwnerBody(zc::heap<Impl>(
      zc::mv(key), context, revision, zc::mv(fingerprint), module, zc::mv(skeleton), zc::mv(source),
      zc::mv(provenance), zc::mv(stableWitness), zc::mv(allocation),
      zc::mv(ZC_ASSERT_NONNULL(scopeIdentities)), zc::mv(ZC_ASSERT_NONNULL(nodeScopes)),
      zc::mv(ZC_ASSERT_NONNULL(ownerLocalFacts)), zc::mv(ZC_ASSERT_NONNULL(anonymousEntities)),
      zc::mv(ZC_ASSERT_NONNULL(resolutions)), zc::mv(ZC_ASSERT_NONNULL(selfTypes)),
      zc::mv(ZC_ASSERT_NONNULL(thisBindings)), zc::mv(ZC_ASSERT_NONNULL(shadowTargets)),
      zc::mv(ZC_ASSERT_NONNULL(labels)), zc::mv(ZC_ASSERT_NONNULL(controlTransfers)),
      zc::mv(ZC_ASSERT_NONNULL(closureFreeVariables)), zc::mv(ZC_ASSERT_NONNULL(explicitCaptures)),
      zc::mv(ZC_ASSERT_NONNULL(failedLookups)), zc::mv(ZC_ASSERT_NONNULL(failedControlTransfers)),
      zc::mv(ZC_ASSERT_NONNULL(deferredMembers))));
}

const incremental_binding_query::CompilationRootSetQueryKey& MaterializedOwnerBody::contextRoots()
    const noexcept {
  return impl->key.contextRoots();
}

const binder::StableOwnerBodyQueryKey& MaterializedOwnerBody::owner() const noexcept {
  return impl->key.body();
}

identity::SemanticContextBrand MaterializedOwnerBody::context() const noexcept {
  return impl->context;
}

query::DatabaseRevision MaterializedOwnerBody::revision() const noexcept { return impl->revision; }

const identity::ContextFingerprint& MaterializedOwnerBody::fingerprint() const noexcept {
  return impl->fingerprint;
}

identity::ModuleId MaterializedOwnerBody::module() const noexcept { return impl->module; }

const identity::SourceFileKey& MaterializedOwnerBody::source() const noexcept {
  return impl->source;
}

const MaterializedOwnerBody::SkeletonLease& MaterializedOwnerBody::skeletonLease() const noexcept {
  return impl->skeleton;
}

const MaterializedOwnerBody::ProvenanceLease& MaterializedOwnerBody::provenanceLease()
    const noexcept {
  return impl->provenance;
}

const binder::BoundOwnerBody& MaterializedOwnerBody::stableWitness() const noexcept {
  return impl->stableWitness;
}

const binder::OwnerAllocationRange& MaterializedOwnerBody::allocation() const noexcept {
  return impl->allocation;
}

zc::ArrayPtr<const binder::ScopeId> MaterializedOwnerBody::scopeIdentities() const noexcept {
  return impl->scopeIdentities.asPtr();
}

zc::Maybe<binder::ScopeId> MaterializedOwnerBody::scopeFor(
    const binder::StableScopeOwnerKey& scope) const noexcept {
  const auto scopes = stableWitness().scopes().values();
  if (scopes.size() != impl->scopeIdentities.size()) { return zc::none; }
  for (size_t index = 0; index < scopes.size(); ++index) {
    if (scopes[index].scope() == scope) { return impl->scopeIdentities[index]; }
  }
  return zc::none;
}

zc::ArrayPtr<const binder::NodeScopeFact> MaterializedOwnerBody::materializedNodeScopes()
    const noexcept {
  return impl->nodeScopes.asPtr();
}

zc::ArrayPtr<const binder::OwnerLocalBindingFact>
MaterializedOwnerBody::materializedOwnerLocalBindings() const noexcept {
  return impl->ownerLocalBindings.asPtr();
}

zc::ArrayPtr<const binder::AnonymousEntityFact>
MaterializedOwnerBody::materializedAnonymousEntities() const noexcept {
  return impl->anonymousEntities.asPtr();
}

zc::ArrayPtr<const binder::BindingResolution> MaterializedOwnerBody::materializedResolutions()
    const noexcept {
  return impl->resolutions.asPtr();
}

zc::ArrayPtr<const binder::BoundSelfType> MaterializedOwnerBody::materializedSelfTypes()
    const noexcept {
  return impl->selfTypes.asPtr();
}

zc::ArrayPtr<const binder::BoundThis> MaterializedOwnerBody::materializedThisBindings()
    const noexcept {
  return impl->thisBindings.asPtr();
}

zc::ArrayPtr<const binder::ShadowTargetFact> MaterializedOwnerBody::materializedShadowTargets()
    const noexcept {
  return impl->shadowTargets.asPtr();
}

zc::ArrayPtr<const binder::LabelFact> MaterializedOwnerBody::materializedLabels() const noexcept {
  return impl->labels.asPtr();
}

zc::ArrayPtr<const binder::ControlTransferFact>
MaterializedOwnerBody::materializedControlTransfers() const noexcept {
  return impl->controlTransfers.asPtr();
}

zc::ArrayPtr<const binder::ClosureFreeVariableFact>
MaterializedOwnerBody::materializedClosureFreeVariables() const noexcept {
  return impl->closureFreeVariables.asPtr();
}

zc::ArrayPtr<const binder::ExplicitClosureCaptureFact>
MaterializedOwnerBody::materializedExplicitClosureCaptures() const noexcept {
  return impl->explicitCaptures.asPtr();
}

zc::ArrayPtr<const binder::MaterializedFailedLookupFact>
MaterializedOwnerBody::materializedFailedLookups() const noexcept {
  return impl->failedLookups.asPtr();
}

zc::ArrayPtr<const binder::MaterializedFailedControlTransferFact>
MaterializedOwnerBody::materializedFailedControlTransfers() const noexcept {
  return impl->failedControlTransfers.asPtr();
}

zc::ArrayPtr<const binder::DeferredMemberFact> MaterializedOwnerBody::materializedDeferredMembers()
    const noexcept {
  return impl->deferredMembers.asPtr();
}

const binder::CanonicalSequence<binder::StableBodyScopeFact>& MaterializedOwnerBody::scopes()
    const noexcept {
  return stableWitness().scopes();
}

const binder::CanonicalSequence<binder::StableBodyNodeScopeFact>&
MaterializedOwnerBody::nodeScopes() const noexcept {
  return stableWitness().nodeScopes();
}

const binder::CanonicalSequence<binder::StableOwnerLocalBindingFact>&
MaterializedOwnerBody::bindings() const noexcept {
  return stableWitness().bindings();
}

const binder::CanonicalSequence<binder::StableResolutionFact>& MaterializedOwnerBody::resolutions()
    const noexcept {
  return stableWitness().resolutions();
}

const binder::CanonicalSequence<binder::StableDeferredMemberFact>&
MaterializedOwnerBody::deferredMembers() const noexcept {
  return stableWitness().deferredMembers();
}

const binder::CanonicalSequence<binder::StableSelfTypeFact>& MaterializedOwnerBody::selfTypes()
    const noexcept {
  return stableWitness().selfTypes();
}

const binder::CanonicalSequence<binder::StableThisBindingFact>&
MaterializedOwnerBody::thisBindings() const noexcept {
  return stableWitness().thisBindings();
}

const binder::CanonicalSequence<binder::StableShadowTargetFact>&
MaterializedOwnerBody::shadowTargets() const noexcept {
  return stableWitness().shadowTargets();
}

const binder::CanonicalSequence<binder::StableLabelFact>& MaterializedOwnerBody::labels()
    const noexcept {
  return stableWitness().labels();
}

const binder::CanonicalSequence<binder::StableControlTransferFact>&
MaterializedOwnerBody::controlTransfers() const noexcept {
  return stableWitness().controlTransfers();
}

const binder::CanonicalSequence<binder::StableClosureFreeVariableFact>&
MaterializedOwnerBody::closureFreeVariables() const noexcept {
  return stableWitness().closureFreeVariables();
}

const binder::CanonicalSequence<binder::StableExplicitClosureCaptureFact>&
MaterializedOwnerBody::explicitClosureCaptures() const noexcept {
  return stableWitness().explicitClosureCaptures();
}

const binder::CanonicalSequence<binder::StableFailedLookupFact>&
MaterializedOwnerBody::failedLookups() const noexcept {
  return stableWitness().failedLookups();
}

const binder::CanonicalSequence<binder::StableFailedControlTransferFact>&
MaterializedOwnerBody::failedControlTransfers() const noexcept {
  return stableWitness().failedControlTransfers();
}

zc::Array<uint8_t> MaterializeOwnerBody::encodeKey(const Key& key) { return key.encodeCanonical(); }

zc::Maybe<MaterializeOwnerBody::Key> MaterializeOwnerBody::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return incremental_binding_query::ContextualBodyOwnerKey::decodeCanonical(bytes);
}

query::CapabilityProviderResult<MaterializeOwnerBody> MaterializeOwnerBody::provide(
    query::CapabilityQueryContext<MaterializeOwnerBody>& context, const Key& key) {
  auto skeletonKey = incremental_binding_query::ContextualModuleKey::from(
      key.contextRoots().clone(), key.body().module().clone());
  auto skeleton = context.getCapability<MaterializeModuleSkeleton>(zc::mv(skeletonKey));
  if (skeleton.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<OwnerBodyProviderResult>(skeleton);
  }
  if (skeleton.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<OwnerBodyProviderResult>(skeleton);
  }
  if (skeleton.isRuntimeRejected()) {
    return OwnerBodyProviderResult::runtimeRejected(skeleton.runtimeFailure());
  }
  if (!skeleton.isPublished()) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  const auto& skeletonValue = skeleton.lease().capability();
  if (skeletonValue.contextRoots() != key.contextRoots() ||
      !skeletonContainsOwner(skeletonValue.identities().stableWitness(), key.body())) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto provenance =
      context.getCapability<incremental_binding_query::OwnerBodyProvenanceQuery>(key.clone());
  if (provenance.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<OwnerBodyProviderResult>(provenance);
  }
  if (provenance.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<OwnerBodyProviderResult>(provenance);
  }
  if (provenance.isRuntimeRejected()) {
    return OwnerBodyProviderResult::runtimeRejected(provenance.runtimeFailure());
  }
  if (!provenance.isPublished() || provenance.lease().revision() != skeleton.lease().revision() ||
      provenance.lease().capability().owner() != key.body().owner() ||
      provenance.lease().capability().detachedProvenance().source() != skeletonValue.source()) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto syntax = context.get<incremental_binding_query::OwnerBodySyntaxQuery>(key.clone());
  if (syntax.isRuntimeFailure()) {
    return OwnerBodyProviderResult::runtimeRejected(syntax.runtimeFailure());
  }
  if (syntax.kind() != query::QueryValueKind::Value ||
      syntax.value().owner() != key.body().owner()) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto sourceKey =
      identity::source_query::StableSourceQueryKey::fromVerified(skeletonValue.source());
  if (sourceKey == zc::none) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto parsed =
      context.getCapability<parser::ParseSourceQuery>(zc::mv(ZC_ASSERT_NONNULL(sourceKey)));
  if (parsed.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<OwnerBodyProviderResult>(parsed);
  }
  if (parsed.isRuntimeRejected()) {
    return OwnerBodyProviderResult::runtimeRejected(parsed.runtimeFailure());
  }
  if (!parsed.isPublished() ||
      parsed.lease().capability().canonicalSourceKey() != skeletonValue.source().encode().asPtr()) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  zc::Maybe<OwnerBodyProviderResult> rejection;
  auto body = acquireOwnerBody(context, key, rejection);
  if (rejection != zc::none) { return zc::mv(ZC_ASSERT_NONNULL(rejection)); }
  if (body == zc::none) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto allocation = acquireOwnerAllocation(context, key, rejection);
  if (rejection != zc::none) { return zc::mv(ZC_ASSERT_NONNULL(rejection)); }
  if (allocation == zc::none) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  const auto ownerContext = skeletonValue.context();
  const auto ownerRevision = skeletonValue.revision();
  auto ownerFingerprint = skeletonValue.fingerprint().clone();
  const auto ownerModule = skeletonValue.identities().module();
  auto ownerSource = skeletonValue.source().clone();
  auto ownerSkeleton = zc::mv(skeleton).takeLease();
  auto ownerProvenance = zc::mv(provenance).takeLease();
  auto candidate = MaterializedOwnerBody::from(
      key.clone(), ownerContext, ownerRevision, zc::mv(ownerFingerprint), ownerModule,
      zc::mv(ownerSkeleton), zc::mv(ownerSource), zc::mv(ownerProvenance),
      zc::mv(ZC_ASSERT_NONNULL(body)), zc::mv(ZC_ASSERT_NONNULL(allocation)), syntax.value(),
      parsed.lease());
  if (candidate == zc::none) {
    return OwnerBodyProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto owned = zc::heap<Capability>(zc::mv(ZC_ASSERT_NONNULL(candidate)));
  return OwnerBodyProviderResult::candidate(zc::mv(owned));
}

bool MaterializeOwnerBody::verify(query::CapabilityQueryContext<MaterializeOwnerBody>& context,
                                  const Key& key, const Capability& candidate) {
  return candidate.contextRoots() == key.contextRoots() && candidate.owner() == key.body() &&
         candidate.skeletonLease().revision() == context.snapshotRevision();
}

}  // namespace zomlang::compiler::workspace::module_graph_query

namespace zomlang::compiler::query {

using MaterializeOwnerBodyDescriptor = workspace::module_graph_query::MaterializeOwnerBody;

zc::Array<uint8_t> CapabilityFailureContract<
    MaterializeOwnerBodyDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::encode(const Sequence& diagnostics) {
  auto encoded = binder::encodeStableBindingDiagnosticFacts(diagnostics.values());
  return zc::mv(ZC_ASSERT_NONNULL(encoded));
}

zc::Maybe<CapabilityFailureContract<MaterializeOwnerBodyDescriptor,
                                    SourceRejection<diagnostics::DiagnosticFact>>::Sequence>
CapabilityFailureContract<
    MaterializeOwnerBodyDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  auto facts = binder::decodeStableBindingDiagnosticFacts(bytes);
  if (facts == zc::none) { return zc::none; }
  return Sequence(zc::mv(ZC_ASSERT_NONNULL(facts)));
}

CapabilityRejectionCheck CapabilityFailureContract<MaterializeOwnerBodyDescriptor,
                                                   SourceRejection<diagnostics::DiagnosticFact>>::
    verify(CapabilityQueryContext<MaterializeOwnerBodyDescriptor>& context,
           const MaterializeOwnerBodyDescriptor::Key& key, const Sequence& diagnostics) {
  auto skeletonKey = workspace::incremental_binding_query::ContextualModuleKey::from(
      key.contextRoots().clone(), key.body().module().clone());
  auto skeleton = context.getCapability<workspace::module_graph_query::MaterializeModuleSkeleton>(
      zc::mv(skeletonKey));
  if (skeleton.isSourceRejected()) {
    auto actual = encode(skeleton.diagnostics());
    auto expected = encode(diagnostics);
    return actual.asPtr() == expected.asPtr() ? CapabilityRejectionCheck::Verified
                                              : CapabilityRejectionCheck::Rejected;
  }
  auto bound = context.get<binder::BindOwnerBody>(key.clone());
  if (bound.isRuntimeFailure() || bound.kind() != QueryValueKind::Value) {
    return CapabilityRejectionCheck::Rejected;
  }
  const auto& result = bound.value().storage();
  if (!result.is<binder::BinderSourceRejected>()) { return CapabilityRejectionCheck::Rejected; }
  auto actual = binder::encodeStableBindingDiagnosticFacts(
      result.get<binder::BinderSourceRejected>().diagnostics.values());
  auto expected = binder::encodeStableBindingDiagnosticFacts(diagnostics.values());
  return actual != zc::none && expected != zc::none &&
                 ZC_ASSERT_NONNULL(actual).asPtr() == ZC_ASSERT_NONNULL(expected).asPtr()
             ? CapabilityRejectionCheck::Verified
             : CapabilityRejectionCheck::Rejected;
}

zc::Array<uint8_t> CapabilityFailureContract<
    MaterializeOwnerBodyDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::encode(const binder::BinderKeyFailure& failure) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::encode(failure);
}

zc::Maybe<binder::BinderKeyFailure> CapabilityFailureContract<
    MaterializeOwnerBodyDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::decode(bytes);
}

CapabilityRejectionCheck
CapabilityFailureContract<MaterializeOwnerBodyDescriptor, KeyRejection<binder::BinderKeyFailure>>::
    verify(CapabilityQueryContext<MaterializeOwnerBodyDescriptor>& context,
           const MaterializeOwnerBodyDescriptor::Key& key,
           const binder::BinderKeyFailure& failure) {
  auto skeletonKey = workspace::incremental_binding_query::ContextualModuleKey::from(
      key.contextRoots().clone(), key.body().module().clone());
  auto skeleton = context.getCapability<workspace::module_graph_query::MaterializeModuleSkeleton>(
      zc::mv(skeletonKey));
  if (skeleton.isKeyRejected()) {
    return skeleton.keyFailure() == failure ? CapabilityRejectionCheck::Verified
                                            : CapabilityRejectionCheck::Rejected;
  }
  auto bound = context.get<binder::BindOwnerBody>(key.clone());
  if (bound.isRuntimeFailure() || bound.kind() != QueryValueKind::Value) {
    return CapabilityRejectionCheck::Rejected;
  }
  const auto& result = bound.value().storage();
  return result.is<binder::BinderKeyRejected>() &&
                 result.get<binder::BinderKeyRejected>().failure == failure
             ? CapabilityRejectionCheck::Verified
             : CapabilityRejectionCheck::Rejected;
}

}  // namespace zomlang::compiler::query
