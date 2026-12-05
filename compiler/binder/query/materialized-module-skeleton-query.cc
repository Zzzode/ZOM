// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/query/materialized-module-skeleton-query.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/binder/graph/module-skeleton-query.h"
#include "compiler/binder/query/binding-query-rejection.h"
#include "compiler/binder/query/binding-source-span.h"
#include "compiler/binder/stable/stable-binding-codec.h"
#include "compiler/driver/query/binding/named-item-query.h"
#include "compiler/driver/query/module-graph/module-graph-query-input.h"
#include "compiler/identity/source/source-query-input.h"
#include "compiler/parser/query/parse-source-query.h"
#include "query-descriptor-inventory.generated.h"

namespace zomlang::compiler::driver::module_graph_query {

namespace {

bool graphContainsModule(const MaterializedModuleGraph& graph, const identity::ModuleKey& module) {
  for (const auto& entry : graph.modules()) {
    if (entry.key() == module) { return true; }
  }
  return false;
}

zc::Maybe<MaterializedCompilationUnitEntry> materializedSkeletonCompilationUnit(
    const MaterializedModuleGraph& graph, const identity::ModuleKey& module) {
  for (const auto& crate : graph.crates()) {
    if (crate.key() != module.crate()) { continue; }
    for (const auto& unit : graph.units()) {
      if (unit.key() == crate.key().unit()) { return unit.clone(); }
    }
    return zc::none;
  }
  return zc::none;
}

zc::Maybe<binder::BinderKeyFailure> missingSelectedModuleSourceFailure(
    const identity::ModuleKey& module) {
  zc::Maybe<binder::LocalSyntaxPath> noPath;
  return binder::BinderKeyFailure::from(binder::BinderKeyFailureKind::MissingSelectedModuleSource,
                                        binder::BinderQueryOwner::module(module.clone()),
                                        zc::mv(noPath));
}

template <typename Context, typename Descriptor, typename Expected>
bool activeMembershipMatches(Context& context, const typename Descriptor::Key& key,
                             Expected expected) {
  auto membership = context.template get<Descriptor>(key.clone());
  return !membership.isRuntimeFailure() && membership.kind() == query::QueryValueKind::Value &&
         membership.value().isActive() && expected(membership.value().record());
}

template <typename Context>
bool skeletonMembershipsMatch(Context& context,
                              const incremental_binding_query::ContextualModuleKey& key,
                              const binder::BoundModuleSkeleton& skeleton) {
  for (const auto& declaration : skeleton.declarations().values()) {
    auto membershipKey = incremental_binding_query::ContextualDefinitionKey::from(
        key.contextRoots().clone(), declaration.queryKey().clone());
    if (!activeMembershipMatches<Context,
                                 incremental_binding_query::ActiveDefinitionMembershipQuery>(
            context, membershipKey, [&](const identity::DefinitionIdentityRecord& record) {
              return record == declaration.record();
            })) {
      return false;
    }
  }
  for (const auto& occurrence : skeleton.implementationOccurrences().values()) {
    auto membershipKey = incremental_binding_query::ContextualImplementationKey::from(
        key.contextRoots().clone(), occurrence.authority().clone());
    if (!activeMembershipMatches<Context,
                                 incremental_binding_query::ActiveImplementationMembershipQuery>(
            context, membershipKey,
            [&](const incremental_binding_query::ActiveImplementationMembershipRecord& record) {
              if (record.queryKey() != occurrence.authority() ||
                  record.record() != occurrence.record()) {
                return false;
              }
              for (const auto& equal : record.equalOccurrences()) {
                if (equal == occurrence.occurrence()) { return true; }
              }
              return false;
            })) {
      return false;
    }
  }
  for (const auto& parameter : skeleton.genericParameterDeclarations().values()) {
    auto membershipKey = incremental_binding_query::ContextualGenericParameterKey::from(
        key.contextRoots().clone(), parameter.queryKey().clone());
    if (!activeMembershipMatches<Context,
                                 incremental_binding_query::ActiveGenericParameterMembershipQuery>(
            context, membershipKey,
            [&](const incremental_binding_query::ActiveGenericParameterMembership& record) {
              return record.queryKey() == parameter.queryKey() &&
                     record.record() == parameter.record();
            })) {
      return false;
    }
  }
  for (const auto& parameter : skeleton.callableParameterDeclarations().values()) {
    auto membershipKey = incremental_binding_query::ContextualCallableParameterKey::from(
        key.contextRoots().clone(), parameter.queryKey().clone());
    if (!activeMembershipMatches<Context,
                                 incremental_binding_query::ActiveCallableParameterMembershipQuery>(
            context, membershipKey,
            [&](const incremental_binding_query::ActiveCallableParameterMembershipRecord& record) {
              return record.queryKey() == parameter.queryKey() &&
                     record.record() == parameter.record();
            })) {
      return false;
    }
  }
  return true;
}

using SkeletonProviderResult = query::CapabilityProviderResult<MaterializeModuleSkeleton>;

zc::Maybe<const MaterializedModuleEntry&> materializedModuleForHandle(
    const MaterializedModuleGraph& graph, identity::ModuleId handle) {
  zc::Maybe<const MaterializedModuleEntry&> result;
  for (const auto& entry : graph.modules()) {
    if (entry.handle() != handle) { continue; }
    if (result != zc::none) { return zc::none; }
    result = entry;
  }
  return result;
}

using DependencySkeletonAcquisition =
    zc::OneOf<zc::Vector<MaterializedModuleSkeleton::DependencySkeletonLease>,
              SkeletonProviderResult>;

bool containsDependencySkeleton(
    zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease> dependencies,
    const identity::ModuleKey& module) {
  for (const auto& dependency : dependencies) {
    if (dependency.capability().module() == module) { return true; }
  }
  return false;
}

DependencySkeletonAcquisition acquireDependencySkeletons(
    query::CapabilityQueryContext<MaterializeModuleSkeleton>& context,
    const incremental_binding_query::ContextualModuleKey& key,
    const MaterializedModuleGraph& graph) {
  zc::Vector<MaterializedModuleSkeleton::DependencySkeletonLease> result;
  for (const auto& edge : graph.requestEdges()) {
    auto requester = materializedModuleForHandle(graph, edge.requester());
    auto dependency = materializedModuleForHandle(graph, edge.dependency());
    if (requester == zc::none || dependency == zc::none) {
      return SkeletonProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    if (ZC_ASSERT_NONNULL(requester).key() != key.module()) { continue; }
    if (ZC_ASSERT_NONNULL(dependency).key() == key.module()) {
      return SkeletonProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    if (containsDependencySkeleton(result.asPtr(), ZC_ASSERT_NONNULL(dependency).key())) {
      continue;
    }
    auto dependencyKey = incremental_binding_query::ContextualModuleKey::from(
        key.contextRoots().clone(), ZC_ASSERT_NONNULL(dependency).key().clone());
    auto materialized = context.getCapability<MaterializeModuleSkeleton>(zc::mv(dependencyKey));
    if (materialized.isSourceRejected()) {
      return binder::forwardBindingSourceRejection<SkeletonProviderResult>(materialized);
    }
    if (materialized.isKeyRejected()) {
      return binder::forwardBindingKeyRejection<SkeletonProviderResult>(materialized);
    }
    if (materialized.isRuntimeRejected()) {
      return SkeletonProviderResult::runtimeRejected(materialized.runtimeFailure());
    }
    if (!materialized.isPublished()) {
      return SkeletonProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    result.add(zc::mv(materialized).takeLease());
  }
  return result;
}

zc::Maybe<binder::BoundModuleSkeleton> acquireSkeleton(
    query::CapabilityQueryContext<MaterializeModuleSkeleton>& context,
    const incremental_binding_query::ContextualModuleKey& key,
    zc::Maybe<SkeletonProviderResult>& rejection) {
  auto result = context.get<binder::BindModuleSkeleton>(key.module().clone());
  if (result.isRuntimeFailure() || result.kind() != query::QueryValueKind::Value) {
    return zc::none;
  }
  const auto& value = result.value().storage();
  if (value.is<binder::BinderSourceRejected>()) {
    auto encoded = binder::encodeStableBindingDiagnosticFacts(
        value.get<binder::BinderSourceRejected>().diagnostics.values());
    if (encoded == zc::none) { return zc::none; }
    auto diagnostics =
        query::CapabilityFailureContract<MaterializeModuleGraph,
                                         query::SourceRejection<diagnostics::DiagnosticFact>>::
            decode(ZC_ASSERT_NONNULL(encoded).asPtr());
    if (diagnostics == zc::none) { return zc::none; }
    rejection = SkeletonProviderResult::sourceRejected<diagnostics::DiagnosticFact>(
        zc::mv(ZC_ASSERT_NONNULL(diagnostics)));
    return zc::none;
  }
  if (value.is<binder::BinderKeyRejected>()) {
    rejection = SkeletonProviderResult::keyRejected<binder::BinderKeyFailure>(
        value.get<binder::BinderKeyRejected>().failure.clone());
    return zc::none;
  }
  const auto& bound = value.get<binder::BinderQueryValue<binder::BoundModuleSkeleton>>();
  if (bound.diagnostics.values().size() != 0 || bound.value.module() != key.module()) {
    return zc::none;
  }
  return bound.value.clone();
}

}  // namespace

zc::Maybe<zc::Vector<binder::DefinitionFact>> materializeDefinitionFacts(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    const binder::RevisionLocalDefinitionSites& definitionSites,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource) {
  const auto declarations = identities.stableWitness().declarations().values();
  const auto scopes = identities.stableWitness().scopes().values();
  if (declarations.size() != identities.definitions().size() ||
      declarations.size() != definitionSites.entries().size() ||
      scopes.size() != scopeIdentities.size() ||
      parsedSource.canonicalSourceKey() != source.encode().asPtr()) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  zc::Vector<binder::DefinitionFact> result(declarations.size());
  for (const auto& declaration : declarations) {
    zc::Maybe<identity::DefId> definition;
    for (const auto& entry : identities.definitions()) {
      if (entry.key() != declaration.queryKey().definition()) { continue; }
      if (definition != zc::none) { return zc::none; }
      definition = entry.handle();
    }
    zc::Maybe<const binder::RevisionLocalDefinitionSite&> site;
    for (const auto& entry : definitionSites.entries()) {
      if (entry.definition() != declaration.queryKey().definition()) { continue; }
      if (site != zc::none) { return zc::none; }
      site = entry;
    }
    zc::Maybe<binder::ScopeId> scope;
    for (size_t index = 0; index < scopes.size(); ++index) {
      if (scopes[index].owner() != declaration.declaringScope()) { continue; }
      if (scope != zc::none) { return zc::none; }
      scope = scopeIdentities[index];
    }
    if (definition == zc::none || site == zc::none || scope == zc::none ||
        ZC_ASSERT_NONNULL(site).site().source() != source) {
      return zc::none;
    }
    auto span = ZC_ASSERT_NONNULL(snapshot).span(ZC_ASSERT_NONNULL(site).byteStart(),
                                                 ZC_ASSERT_NONNULL(site).byteEnd());
    if (span == zc::none) { return zc::none; }
    zc::Maybe<binder::MemberVisibility> memberVisibility;
    ZC_IF_SOME(value, declaration.visibility()) { memberVisibility = value; }
    result.add(binder::DefinitionFact(
        ZC_ASSERT_NONNULL(definition),
        binder::DefinitionSite::declaration(ZC_ASSERT_NONNULL(site).node()), declaration.kind(),
        declaration.name().clone(), declaration.nameSpace(), ZC_ASSERT_NONNULL(scope),
        zc::mv(ZC_ASSERT_NONNULL(span)), declaration.activation(), zc::mv(memberVisibility)));
  }
  return result;
}

zc::Maybe<zc::Vector<binder::NodeScopeFact>> materializeSkeletonNodeScopes(
    const binder::ModuleBodyProvenance& provenance,
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities) {
  const auto stableNodeScopes = identities.stableWitness().nodeScopes().values();
  const auto stableScopes = identities.stableWitness().scopes().values();
  if (stableScopes.size() != scopeIdentities.size()) { return zc::none; }
  zc::Vector<binder::NodeScopeFact> result(stableNodeScopes.size());
  for (const auto& fact : stableNodeScopes) {
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenance.entries()) {
      if (entry.path != fact.nodePath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    zc::Maybe<binder::ScopeId> scope;
    for (size_t index = 0; index < stableScopes.size(); ++index) {
      if (stableScopes[index].owner() != fact.scope()) { continue; }
      if (scope != zc::none) { return zc::none; }
      scope = scopeIdentities[index];
    }
    if (node == zc::none || scope == zc::none) { return zc::none; }
    result.add(binder::NodeScopeFact{ZC_ASSERT_NONNULL(node), ZC_ASSERT_NONNULL(scope)});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::ImplBindingFact>> materializeImplementationBindings(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    const binder::RevisionLocalImplementationSites& implementationSites,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource) {
  const auto occurrences = identities.stableWitness().implementationOccurrences().values();
  const auto scopes = identities.stableWitness().scopes().values();
  if (occurrences.size() != implementationSites.entries().size() ||
      scopes.size() != scopeIdentities.size() ||
      parsedSource.canonicalSourceKey() != source.encode().asPtr()) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  auto allocator =
      binder::ModuleLocalIdentityAllocator::create(identities.context(), identities.module());
  if (snapshot == zc::none || allocator == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  zc::Vector<binder::ImplBindingFact> result(occurrences.size());
  for (const auto& occurrence : occurrences) {
    zc::Maybe<identity::ImplId> authority;
    for (const auto& entry : identities.implementations()) {
      if (entry.key() != occurrence.authority().implementation()) { continue; }
      if (authority != zc::none) { return zc::none; }
      authority = entry.handle();
    }
    zc::Maybe<const binder::RevisionLocalImplementationSite&> site;
    for (const auto& entry : implementationSites.entries()) {
      if (!entry.occurrence().sameAs(occurrence.occurrence().occurrence())) { continue; }
      if (site != zc::none) { return zc::none; }
      site = entry;
    }
    zc::Maybe<binder::ScopeId> scope;
    for (size_t index = 0; index < scopes.size(); ++index) {
      if (scopes[index].owner() != occurrence.declaringScope()) { continue; }
      if (scope != zc::none) { return zc::none; }
      scope = scopeIdentities[index];
    }
    auto identity = ZC_ASSERT_NONNULL(allocator).allocateImplOccurrence();
    auto span = site == zc::none
                    ? zc::Maybe<identity::SourceSpan>()
                    : ZC_ASSERT_NONNULL(snapshot).span(ZC_ASSERT_NONNULL(site).byteStart(),
                                                       ZC_ASSERT_NONNULL(site).byteEnd());
    if (authority == zc::none || site == zc::none || scope == zc::none || identity == zc::none ||
        span == zc::none) {
      return zc::none;
    }
    zc::Vector<identity::DefId> members;
    for (const auto& declaration : identities.stableWitness().declarations().values()) {
      if (declaration.declaringScope() != occurrence.declaringScope() ||
          declaration.activation() != binder::DefinitionActivation::ModuleSkeleton) {
        continue;
      }
      zc::Maybe<identity::DefId> member;
      for (const auto& entry : identities.definitions()) {
        if (entry.key() != declaration.queryKey().definition()) { continue; }
        if (member != zc::none) { return zc::none; }
        member = entry.handle();
      }
      if (member == zc::none) { return zc::none; }
      members.add(ZC_ASSERT_NONNULL(member));
    }
    result.add(binder::ImplBindingFact{ZC_ASSERT_NONNULL(identity), ZC_ASSERT_NONNULL(authority),
                                       ZC_ASSERT_NONNULL(site).node(), ZC_ASSERT_NONNULL(scope),
                                       zc::mv(members), zc::mv(ZC_ASSERT_NONNULL(span))});
  }
  return result;
}

zc::Maybe<size_t> scopeIndexFor(const binder::BoundModuleSkeleton& skeleton,
                                const binder::StableScopeOwnerKey& owner) {
  zc::Maybe<size_t> result;
  const auto scopes = skeleton.scopes().values();
  for (size_t index = 0; index < scopes.size(); ++index) {
    if (scopes[index].owner() != owner) { continue; }
    if (result != zc::none) { return zc::none; }
    result = index;
  }
  return result;
}

zc::Maybe<binder::ScopeOwner> materializeScopeOwner(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const binder::ImplBindingFact> implementations,
    const binder::StableScopeOwnerKey& stableOwner) {
  const auto& owner = stableOwner.value();
  if (owner.is<binder::StableModuleScope>()) {
    if (owner.get<binder::StableModuleScope>().module != identities.stableWitness().module()) {
      return zc::none;
    }
    return binder::ScopeOwner::module(identities.module());
  }
  if (owner.is<binder::StableDefinitionScope>()) {
    const auto& definition = owner.get<binder::StableDefinitionScope>().definition;
    for (const auto& identity : identities.definitions()) {
      if (identity.key() != definition.definition()) { continue; }
      return binder::ScopeOwner::definition(identity.handle());
    }
    return zc::none;
  }
  if (owner.is<binder::StableImplementationOccurrenceScope>()) {
    const auto& occurrence = owner.get<binder::StableImplementationOccurrenceScope>().occurrence;
    const auto stableOccurrences = identities.stableWitness().implementationOccurrences().values();
    if (stableOccurrences.size() != implementations.size()) { return zc::none; }
    for (size_t index = 0; index < stableOccurrences.size(); ++index) {
      if (stableOccurrences[index].occurrence() != occurrence) { continue; }
      return binder::ScopeOwner::implementation(implementations[index].occurrence);
    }
  }
  return zc::none;
}

zc::Maybe<identity::SourceSpan> materializeScopeSource(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const binder::DefinitionFact> definitions,
    zc::ArrayPtr<const binder::ImplBindingFact> implementations,
    const identity::ImmutableSourceSnapshot& snapshot, size_t sourceSize,
    const binder::StableScopeOwnerKey& stableOwner) {
  const auto& owner = stableOwner.value();
  if (owner.is<binder::StableModuleScope>()) { return snapshot.span(0, sourceSize); }
  if (owner.is<binder::StableDefinitionScope>()) {
    const auto& definition = owner.get<binder::StableDefinitionScope>().definition;
    for (const auto& identity : identities.definitions()) {
      if (identity.key() != definition.definition()) { continue; }
      for (const auto& fact : definitions) {
        if (fact.identity == identity.handle()) { return fact.source.clone(); }
      }
      return zc::none;
    }
    return zc::none;
  }
  if (owner.is<binder::StableImplementationOccurrenceScope>()) {
    const auto& occurrence = owner.get<binder::StableImplementationOccurrenceScope>().occurrence;
    const auto stableOccurrences = identities.stableWitness().implementationOccurrences().values();
    if (stableOccurrences.size() != implementations.size()) { return zc::none; }
    for (size_t index = 0; index < stableOccurrences.size(); ++index) {
      if (stableOccurrences[index].occurrence() == occurrence) {
        return implementations[index].source.clone();
      }
    }
  }
  return zc::none;
}

bool addScopeBinding(zc::Vector<binder::ScopeBindingEntry>& bindings, binder::BindingNameKey&& name,
                     binder::BindingTarget&& bindingIdentity,
                     binder::BindingTarget&& canonicalTarget, binder::Namespace nameSpace,
                     identity::SourceSpan&& source) {
  zc::Maybe<identity::SourceSpan> noAlias;
  bindings.add(binder::ScopeBindingEntry(
      zc::mv(name), binder::NameBinding(zc::mv(bindingIdentity), zc::mv(canonicalTarget), nameSpace,
                                        binder::BindingOrigin::LocalDeclaration, zc::mv(source),
                                        zc::mv(noAlias))));
  return true;
}

bool addScopeBinding(zc::Vector<binder::ScopeBindingEntry>& bindings, binder::BindingNameKey&& name,
                     binder::BindingTarget&& target, binder::Namespace nameSpace,
                     identity::SourceSpan&& source) {
  auto canonicalTarget = target.clone();
  return addScopeBinding(bindings, zc::mv(name), zc::mv(target), zc::mv(canonicalTarget), nameSpace,
                         zc::mv(source));
}

zc::Maybe<zc::Vector<binder::ModuleAliasBindingFact>> materializeModuleAliases(
    const MaterializedModuleGraph& graph,
    zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease> dependencies,
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const binder::DefinitionFact> definitions, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource);

zc::Maybe<binder::Namespace> materializedImportNamespace(identity::DefinitionNamespace value) {
  switch (value) {
    case identity::DefinitionNamespace::Value:
      return binder::Namespace::Value;
    case identity::DefinitionNamespace::Type:
      return binder::Namespace::Type;
    case identity::DefinitionNamespace::Module:
      return binder::Namespace::Module;
  }
  return zc::none;
}

bool isMaterializedImport(const identity::ImportBindingKey& binding) {
  return binding.operation() == identity::SemanticImportOperation::Import ||
         binding.operation() == identity::SemanticImportOperation::ForeignReexport;
}

size_t materializedImportCount(const binder::BoundModuleSkeleton& stableWitness) {
  size_t result = 0;
  for (const auto& stable : stableWitness.imports().values()) {
    if (isMaterializedImport(stable.queryKey().binding())) { ++result; }
  }
  return result;
}

bool sameMaterializedImportTarget(const binder::BindingTarget& left,
                                  const binder::BindingTarget& right) {
  const auto& leftValue = left.value();
  const auto& rightValue = right.value();
  if (leftValue.is<binder::DefinitionBindingTarget>()) {
    return rightValue.is<binder::DefinitionBindingTarget>() &&
           leftValue.get<binder::DefinitionBindingTarget>().definition ==
               rightValue.get<binder::DefinitionBindingTarget>().definition;
  }
  return leftValue.is<binder::ModuleBindingTarget>() &&
         rightValue.is<binder::ModuleBindingTarget>() &&
         leftValue.get<binder::ModuleBindingTarget>().module ==
             rightValue.get<binder::ModuleBindingTarget>().module;
}

zc::Maybe<identity::DefId> materializeDefinitionTarget(
    const binder::StableDefinitionQueryKey& definition,
    zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease> dependencies) {
  zc::Maybe<identity::DefId> result;
  const auto addCandidate = [&](identity::DefId candidate) {
    if (result != zc::none && ZC_ASSERT_NONNULL(result) != candidate) { return false; }
    if (result == zc::none) { result = candidate; }
    return true;
  };
  for (const auto& dependency : dependencies) {
    const auto& skeleton = dependency.capability();
    if (skeleton.module() == definition.module()) {
      for (const auto& identity : skeleton.identities().definitions()) {
        if (identity.key() != definition.definition()) { continue; }
        if (!addCandidate(identity.handle())) { return zc::none; }
      }
    }
    auto nested = materializeDefinitionTarget(definition, skeleton.dependencySkeletonLeases());
    if (nested != zc::none && !addCandidate(ZC_ASSERT_NONNULL(nested))) { return zc::none; }
  }
  return result;
}

zc::Maybe<binder::BindingTarget> materializeImportTarget(
    const binder::StableBindingTargetKey& stable,
    zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease> dependencies) {
  const auto& value = stable.value();
  if (value.is<binder::StableModuleBindingTarget>()) {
    const auto& module = value.get<binder::StableModuleBindingTarget>().module;
    for (const auto& dependency : dependencies) {
      if (dependency.capability().module() == module) {
        return binder::BindingTarget::module(dependency.capability().identities().module());
      }
    }
    return zc::none;
  }
  if (!value.is<binder::StableDefinitionBindingTarget>()) { return zc::none; }
  const auto& definition = value.get<binder::StableDefinitionBindingTarget>().definition;
  auto materialized = materializeDefinitionTarget(definition, dependencies);
  if (materialized == zc::none) { return zc::none; }
  return binder::BindingTarget::definition(ZC_ASSERT_NONNULL(materialized));
}

zc::Maybe<zc::Vector<binder::ImportBindingFact>> materializeImports(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease> dependencies,
    const MaterializedModuleGraph& graph,
    const module_graph_query::ModuleDependencyProvenanceMap& provenance) {
  const auto stableImports = identities.stableWitness().imports().values();
  zc::Vector<binder::ImportBindingFact> result(stableImports.size());
  for (const auto& stable : stableImports) {
    const auto& binding = stable.queryKey().binding();
    if (!isMaterializedImport(binding)) { continue; }
    const bool normal = binding.operation() == identity::SemanticImportOperation::Import;
    if ((!normal && binding.operation() != identity::SemanticImportOperation::ForeignReexport) ||
        binding.requester() != identities.stableWitness().module() ||
        stable.target().value().is<binder::StableSemanticImportBindingTarget>() == false ||
        stable.nameSpace() !=
            ZC_ASSERT_NONNULL(materializedImportNamespace(binding.localNamespace()))) {
      return zc::none;
    }
    auto canonical = materializeImportTarget(stable.canonicalTarget(), dependencies);
    if (canonical == zc::none) { return zc::none; }
    zc::Maybe<const module_graph_query::ModuleDependencyProvenanceEntry&> request;
    for (const auto& candidate : provenance.entries()) {
      if (candidate.request() != binding.resolution()) { continue; }
      if (request != zc::none ||
          candidate.origin().kind() !=
              module_graph_query::ModuleDependencyProvenanceOriginKind::Source ||
          candidate.origin().sites().size() != 1) {
        return zc::none;
      }
      request = candidate;
    }
    zc::Maybe<identity::ModuleKey> requestedModule;
    for (const auto& edge : graph.requestEdges()) {
      if (edge.requester() != identities.module() || edge.request() != binding.resolution()) {
        continue;
      }
      auto dependency = materializedModuleForHandle(graph, edge.dependency());
      if (dependency == zc::none || requestedModule != zc::none) { return zc::none; }
      requestedModule = ZC_ASSERT_NONNULL(dependency).key().clone();
    }
    if (request == zc::none || requestedModule == zc::none) { return zc::none; }
    zc::Maybe<const MaterializedModuleSkeleton&> source;
    for (const auto& dependency : dependencies) {
      if (dependency.capability().module() != ZC_ASSERT_NONNULL(requestedModule)) { continue; }
      if (source != zc::none) { return zc::none; }
      source = dependency.capability();
    }
    if (source == zc::none) { return zc::none; }
    const bool importsModule =
        ZC_ASSERT_NONNULL(canonical).value().is<binder::ModuleBindingTarget>();
    if (!importsModule) {
      bool matchedSurface = false;
      for (const auto& entry : ZC_ASSERT_NONNULL(source).bindingSurface().exports()) {
        auto sourceNamespace = materializedImportNamespace(binding.sourceNamespace());
        if (sourceNamespace == zc::none ||
            entry.name.nameSpace() != ZC_ASSERT_NONNULL(sourceNamespace) ||
            entry.name.name().text() != binding.sourceName().text() ||
            !sameMaterializedImportTarget(entry.canonicalTarget, ZC_ASSERT_NONNULL(canonical))) {
          continue;
        }
        if (matchedSurface) { return zc::none; }
        matchedSurface = true;
      }
      if (!matchedSurface) { return zc::none; }
    }
    zc::Maybe<identity::SourceSpan> noAlias;
    zc::Vector<binder::ReexportProvenanceStep> chain;
    auto declaration = ZC_ASSERT_NONNULL(request).origin().sites()[0].span().clone();
    if (!normal) {
      chain.add(binder::ReexportProvenanceStep{
          identities.module(), binder::BindingTarget::semanticImport(binding.clone()),
          ZC_ASSERT_NONNULL(canonical).clone(), declaration.clone()});
    }
    result.add(binder::ImportBindingFact{
        ZC_ASSERT_NONNULL(request).origin().sites()[0].node(), binding.clone(),
        zc::mv(ZC_ASSERT_NONNULL(canonical)), ZC_ASSERT_NONNULL(source).identities().module(),
        ZC_ASSERT_NONNULL(source).bindingSurface().revision(),
        normal ? binder::ImportBindingKind::Import : binder::ImportBindingKind::ForeignReexport,
        zc::mv(declaration), zc::mv(noAlias), zc::mv(chain)});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::ScopeRecord>> materializeScopeRecords(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities,
    zc::ArrayPtr<const binder::DefinitionFact> definitions,
    zc::ArrayPtr<const binder::GenericParameterFact> genericParameters,
    zc::ArrayPtr<const binder::CallableParameterFact> callableParameters,
    zc::ArrayPtr<const binder::ImplBindingFact> implementations,
    zc::ArrayPtr<const binder::ModuleAliasBindingFact> moduleAliases,
    zc::ArrayPtr<const binder::ImportBindingFact> imports, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource) {
  const auto& stableWitness = identities.stableWitness();
  const auto stableScopes = stableWitness.scopes().values();
  if (stableScopes.size() != scopeIdentities.size() ||
      stableWitness.moduleAliases().values().size() != moduleAliases.size() ||
      materializedImportCount(stableWitness) != imports.size() ||
      parsedSource.canonicalSourceKey() != source.encode().asPtr()) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  zc::Vector<zc::Vector<binder::ScopeBindingEntry>> bindings;
  bindings.resize(stableScopes.size());
  for (const auto& fact : definitions) {
    if (fact.activation != binder::DefinitionActivation::ModuleSkeleton) { continue; }
    zc::Maybe<size_t> index;
    for (size_t candidate = 0; candidate < scopeIdentities.size(); ++candidate) {
      if (scopeIdentities[candidate] != fact.declaringScope) { continue; }
      if (index != zc::none) { return zc::none; }
      index = candidate;
    }
    auto name = binder::BindingNameKey::from(fact.nameSpace, fact.name.clone());
    if (index == zc::none || name == zc::none ||
        !addScopeBinding(bindings[ZC_ASSERT_NONNULL(index)], zc::mv(ZC_ASSERT_NONNULL(name)),
                         binder::BindingTarget::definition(fact.identity), fact.nameSpace,
                         fact.source.clone())) {
      return zc::none;
    }
  }
  for (const auto& fact : genericParameters) {
    zc::Maybe<size_t> index;
    for (size_t candidate = 0; candidate < scopeIdentities.size(); ++candidate) {
      if (scopeIdentities[candidate] != fact.declaringScope) { continue; }
      if (index != zc::none) { return zc::none; }
      index = candidate;
    }
    auto name = binder::BindingNameKey::from(binder::Namespace::Type, fact.name.clone());
    if (index == zc::none || name == zc::none ||
        !addScopeBinding(bindings[ZC_ASSERT_NONNULL(index)], zc::mv(ZC_ASSERT_NONNULL(name)),
                         binder::BindingTarget::genericParameter(fact.identity),
                         binder::Namespace::Type, fact.source.clone())) {
      return zc::none;
    }
  }
  for (const auto& fact : callableParameters) {
    if (fact.name == zc::none) { continue; }
    zc::Maybe<size_t> index;
    for (size_t candidate = 0; candidate < scopeIdentities.size(); ++candidate) {
      if (scopeIdentities[candidate] != fact.declaringScope) { continue; }
      if (index != zc::none) { return zc::none; }
      index = candidate;
    }
    auto name = binder::BindingNameKey::from(binder::Namespace::Value,
                                             ZC_ASSERT_NONNULL(fact.name).clone());
    if (index == zc::none || name == zc::none ||
        !addScopeBinding(bindings[ZC_ASSERT_NONNULL(index)], zc::mv(ZC_ASSERT_NONNULL(name)),
                         binder::BindingTarget::callableParameter(fact.identity),
                         binder::Namespace::Value, fact.source.clone())) {
      return zc::none;
    }
  }
  for (const auto& alias : moduleAliases) {
    zc::Maybe<size_t> index;
    for (size_t candidate = 0; candidate < stableScopes.size(); ++candidate) {
      const auto& owner = stableScopes[candidate].owner().value();
      if (!owner.is<binder::StableModuleScope>() ||
          owner.get<binder::StableModuleScope>().module != identities.stableWitness().module()) {
        continue;
      }
      if (index != zc::none) { return zc::none; }
      index = candidate;
    }
    const binder::StableModuleAliasFact* stableAlias = nullptr;
    for (const auto& candidate : stableWitness.moduleAliases().values()) {
      zc::Maybe<identity::DefId> candidateIdentity;
      for (const auto& entry : identities.definitions()) {
        if (entry.key() != candidate.alias().definition()) { continue; }
        if (candidateIdentity != zc::none) { return zc::none; }
        candidateIdentity = entry.handle();
      }
      if (candidateIdentity == zc::none || ZC_ASSERT_NONNULL(candidateIdentity) != alias.alias) {
        continue;
      }
      if (stableAlias != nullptr) { return zc::none; }
      stableAlias = &candidate;
    }
    if (index == zc::none || stableAlias == nullptr ||
        stableAlias->queryKey().binding().localNamespace() !=
            identity::DefinitionNamespace::Module) {
      return zc::none;
    }
    auto name = binder::BindingNameKey::from(binder::Namespace::Module,
                                             stableAlias->queryKey().binding().localName().clone());
    if (name == zc::none ||
        !addScopeBinding(bindings[ZC_ASSERT_NONNULL(index)], zc::mv(ZC_ASSERT_NONNULL(name)),
                         binder::BindingTarget::definition(alias.alias),
                         binder::BindingTarget::module(alias.canonicalTarget),
                         binder::Namespace::Module, alias.declarationSpan.clone())) {
      return zc::none;
    }
  }
  for (const auto& import : imports) {
    zc::Maybe<size_t> index;
    for (size_t candidate = 0; candidate < stableScopes.size(); ++candidate) {
      const auto& owner = stableScopes[candidate].owner().value();
      if (!owner.is<binder::StableModuleScope>() ||
          owner.get<binder::StableModuleScope>().module != identities.stableWitness().module()) {
        continue;
      }
      if (index != zc::none) { return zc::none; }
      index = candidate;
    }
    const binder::StableImportFact* stableImport = nullptr;
    for (const auto& candidate : stableWitness.imports().values()) {
      if (candidate.queryKey().binding() != import.binding) { continue; }
      if (stableImport != nullptr) { return zc::none; }
      stableImport = &candidate;
    }
    const auto nameSpace = materializedImportNamespace(import.binding.localNamespace());
    if (index == zc::none || stableImport == nullptr || nameSpace == zc::none ||
        ZC_ASSERT_NONNULL(stableImport).nameSpace() != ZC_ASSERT_NONNULL(nameSpace) ||
        (import.kind == binder::ImportBindingKind::Import) !=
            (import.binding.operation() == identity::SemanticImportOperation::Import) ||
        !import.declarationSpan.belongsTo(source)) {
      return zc::none;
    }
    auto name = binder::BindingNameKey::from(ZC_ASSERT_NONNULL(nameSpace),
                                             import.binding.localName().clone());
    if (name == zc::none) { return zc::none; }
    zc::Maybe<identity::SourceSpan> aliasSpan;
    ZC_IF_SOME(value, import.aliasSpan) { aliasSpan = value.clone(); }
    bindings[ZC_ASSERT_NONNULL(index)].add(binder::ScopeBindingEntry(
        zc::mv(ZC_ASSERT_NONNULL(name)),
        binder::NameBinding(binder::BindingTarget::semanticImport(import.binding.clone()),
                            import.canonicalTarget.clone(), ZC_ASSERT_NONNULL(nameSpace),
                            import.kind == binder::ImportBindingKind::Import
                                ? binder::BindingOrigin::ImportAlias
                                : binder::BindingOrigin::ReexportAlias,
                            import.declarationSpan.clone(), zc::mv(aliasSpan))));
  }
  zc::Vector<binder::ScopeRecord> result(stableScopes.size());
  for (size_t index = 0; index < stableScopes.size(); ++index) {
    zc::Maybe<binder::ScopeId> parent;
    ZC_IF_SOME(stableParent, stableScopes[index].parent()) {
      auto parentIndex = scopeIndexFor(stableWitness, stableParent);
      if (parentIndex == zc::none) { return zc::none; }
      parent = scopeIdentities[ZC_ASSERT_NONNULL(parentIndex)];
    }
    auto owner = materializeScopeOwner(identities, implementations, stableScopes[index].owner());
    auto scopeSource = materializeScopeSource(
        identities, definitions, implementations, ZC_ASSERT_NONNULL(snapshot),
        parsedSource.sourceBytes().size(), stableScopes[index].owner());
    if (owner == zc::none || scopeSource == zc::none) { return zc::none; }
    result.add(binder::ScopeRecord(scopeIdentities[index], zc::mv(parent),
                                   zc::mv(ZC_ASSERT_NONNULL(owner)), stableScopes[index].kind(),
                                   zc::mv(bindings[index]),
                                   zc::mv(ZC_ASSERT_NONNULL(scopeSource))));
  }
  return result;
}

zc::Maybe<ast::NodeId> definitionNodeFor(const binder::RevisionLocalDefinitionSites& sites,
                                         const identity::DefinitionKey& definition) {
  zc::Maybe<ast::NodeId> result;
  for (const auto& site : sites.entries()) {
    if (site.definition() != definition) { continue; }
    if (result != zc::none) { return zc::none; }
    result = site.node();
  }
  return result;
}

zc::Maybe<ast::NodeId> implementationNodeFor(const binder::RevisionLocalImplementationSites& sites,
                                             const identity::ImplKey& implementation) {
  zc::Maybe<ast::NodeId> result;
  for (const auto& site : sites.entries()) {
    if (site.occurrence().implementation() != implementation) { continue; }
    if (result != zc::none) { return zc::none; }
    result = site.node();
  }
  return result;
}

zc::Maybe<binder::ScopeId> scopeForStableOwner(const binder::BoundModuleSkeleton& skeleton,
                                               zc::ArrayPtr<const binder::ScopeId> identities,
                                               const binder::StableScopeOwnerKey& owner) {
  const auto scopes = skeleton.scopes().values();
  if (scopes.size() != identities.size()) { return zc::none; }
  zc::Maybe<binder::ScopeId> result;
  for (size_t index = 0; index < scopes.size(); ++index) {
    if (scopes[index].owner() != owner) { continue; }
    if (result != zc::none) { return zc::none; }
    result = identities[index];
  }
  return result;
}

zc::Maybe<identity::SourceSpan> identifierTokenSpanForNode(
    const parser::CanonicalParsedSource& parsedSource,
    const identity::ImmutableSourceSnapshot& snapshot, ast::NodeId node, size_t ordinal) {
  auto nodeSpan = binder::sourceSpanForNode(parsedSource, snapshot, node);
  if (nodeSpan == zc::none) { return zc::none; }
  size_t identifierOrdinal = 0;
  for (const auto& token : parsedSource.tokens()) {
    if (token.kind != ast::SyntaxKind::Identifier ||
        token.byteStart < ZC_ASSERT_NONNULL(nodeSpan).byteStart() ||
        token.byteEnd > ZC_ASSERT_NONNULL(nodeSpan).byteEnd()) {
      continue;
    }
    if (identifierOrdinal++ == ordinal) { return snapshot.span(token.byteStart, token.byteEnd); }
  }
  return zc::none;
}

zc::Maybe<zc::Vector<binder::ModuleAliasBindingFact>> materializeModuleAliases(
    const MaterializedModuleGraph& graph,
    zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease> dependencies,
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const binder::DefinitionFact> definitions, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource) {
  const auto stableAliases = identities.stableWitness().moduleAliases().values();
  if (graph.context() != identities.context() || graph.revision() != identities.revision() ||
      parsedSource.canonicalSourceKey() != source.encode().asPtr()) {
    return zc::none;
  }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  const auto& tree = parsedSource.tree();
  zc::Vector<binder::ModuleAliasBindingFact> result(stableAliases.size());
  for (const auto& stableAlias : stableAliases) {
    const auto& owner = stableAlias.declaringScope().value();
    if (!owner.is<binder::StableModuleScope>() ||
        owner.get<binder::StableModuleScope>().module != identities.stableWitness().module() ||
        stableAlias.queryKey().binding().operation() !=
            identity::SemanticImportOperation::ModuleAlias ||
        stableAlias.queryKey().binding().localNamespace() !=
            identity::DefinitionNamespace::Module) {
      return zc::none;
    }
    zc::Maybe<identity::DefId> alias;
    for (const auto& entry : identities.definitions()) {
      if (entry.key() != stableAlias.alias().definition()) { continue; }
      if (alias != zc::none) { return zc::none; }
      alias = entry.handle();
    }
    zc::Maybe<const binder::DefinitionFact&> definition;
    for (const auto& candidate : definitions) {
      if (candidate.identity != alias) { continue; }
      if (definition != zc::none) { return zc::none; }
      definition = candidate;
    }
    auto target = graph.moduleHandle(stableAlias.canonicalModule());
    zc::Maybe<const MaterializedModuleSkeleton&> dependency;
    for (const auto& candidate : dependencies) {
      if (candidate.capability().module() != stableAlias.canonicalModule()) { continue; }
      if (dependency != zc::none) { return zc::none; }
      dependency = candidate.capability();
    }
    if (alias == zc::none || definition == zc::none || target == zc::none ||
        dependency == zc::none) {
      return zc::none;
    }
    const auto& definitionSite = ZC_ASSERT_NONNULL(definition).site.value();
    if (!definitionSite.is<binder::DeclarationDefinitionSite>()) { return zc::none; }
    const auto node = definitionSite.get<binder::DeclarationDefinitionSite>().node;
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::ModuleDeclaration ||
        static_cast<ast::ModuleDeclarationForm>(
            tree.node(node).payload.words[ast::kModuleDeclarationFormWord]) !=
            ast::ModuleDeclarationForm::Alias) {
      return zc::none;
    }
    const ast::NodeId targetNode(
        tree.node(node).payload.words[ast::kModuleDeclarationAliasTargetWord]);
    auto declarationSpan =
        binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot), node);
    auto targetSpan =
        binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot), targetNode);
    if (declarationSpan == zc::none || targetSpan == zc::none) { return zc::none; }
    result.add(binder::ModuleAliasBindingFact{
        node, ZC_ASSERT_NONNULL(alias), ZC_ASSERT_NONNULL(target),
        binder::ModuleAliasExportNamesRevision::fromDigest(
            stableAlias.targetExportNamesRevision().digest()),
        zc::mv(ZC_ASSERT_NONNULL(declarationSpan)), zc::mv(ZC_ASSERT_NONNULL(targetSpan))});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::LocalExportFact>> materializeLocalExports(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    zc::ArrayPtr<const binder::DefinitionFact> definitions,
    zc::ArrayPtr<const binder::ImportBindingFact> imports,
    zc::ArrayPtr<const binder::MaterializedDependencyExportSurface> dependencies,
    const binder::ModuleBodyProvenance& provenance, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource) {
  const auto stableExports = identities.stableWitness().localExports().values();
  if (parsedSource.canonicalSourceKey() != source.encode().asPtr()) { return zc::none; }
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  const auto& tree = parsedSource.tree();
  zc::Vector<binder::LocalExportFact> result(stableExports.size());
  for (const auto& stableExport : stableExports) {
    const auto& binding = stableExport.binding().value();
    const auto& canonical = stableExport.canonicalTarget().value();
    if (stableExport.declaringModule() != identities.stableWitness().module() ||
        !canonical.is<binder::StableDefinitionBindingTarget>()) {
      return zc::none;
    }
    if (binding.is<binder::StableSemanticImportBindingTarget>()) {
      const auto& importBinding =
          binding.get<binder::StableSemanticImportBindingTarget>().import.binding();
      zc::Maybe<const binder::ImportBindingFact&> imported;
      for (const auto& candidate : imports) {
        if (candidate.binding != importBinding) { continue; }
        if (imported != zc::none) { return zc::none; }
        imported = candidate;
      }
      if (imported == zc::none ||
          ZC_ASSERT_NONNULL(imported).kind != binder::ImportBindingKind::ForeignReexport) {
        return zc::none;
      }
      const auto& stableCanonical =
          canonical.get<binder::StableDefinitionBindingTarget>().definition;
      const auto& importedTarget = ZC_ASSERT_NONNULL(imported).canonicalTarget.value();
      if (!importedTarget.is<binder::DefinitionBindingTarget>()) { return zc::none; }
      bool matchingCanonicalTarget = false;
      for (const auto& dependency : dependencies) {
        if (dependency.module != ZC_ASSERT_NONNULL(imported).sourceModule ||
            dependency.surface.revision().digest() !=
                ZC_ASSERT_NONNULL(imported).sourceRevision.digest()) {
          continue;
        }
        for (const auto& identity : dependency.definitions) {
          if (identity.key() == stableCanonical.definition() &&
              identity.handle() ==
                  importedTarget.get<binder::DefinitionBindingTarget>().definition) {
            matchingCanonicalTarget = true;
          }
        }
      }
      if (!matchingCanonicalTarget) { return zc::none; }
      zc::Maybe<ast::NodeId> node;
      for (const auto& entry : provenance.entries()) {
        if (entry.path != stableExport.exportPath()) { continue; }
        if (node != zc::none) { return zc::none; }
        node = entry.node;
      }
      if (node == zc::none || !tree.contains(ZC_ASSERT_NONNULL(node)) ||
          tree.node(ZC_ASSERT_NONNULL(node)).kind != ast::SyntaxKind::ExportDeclaration) {
        return zc::none;
      }
      auto exportSpan = binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                                  ZC_ASSERT_NONNULL(node));
      if (exportSpan == zc::none) { return zc::none; }
      const binder::ExportSurfaceEntry* sourceEntry = nullptr;
      for (const auto& dependency : dependencies) {
        if (dependency.module != ZC_ASSERT_NONNULL(imported).sourceModule ||
            dependency.surface.revision().digest() !=
                ZC_ASSERT_NONNULL(imported).sourceRevision.digest()) {
          continue;
        }
        for (const auto& entry : dependency.surface.exports()) {
          if (!sameMaterializedImportTarget(entry.canonicalTarget,
                                            ZC_ASSERT_NONNULL(imported).canonicalTarget)) {
            continue;
          }
          if (sourceEntry != nullptr) { return zc::none; }
          sourceEntry = &entry;
        }
      }
      if (sourceEntry == nullptr || stableExport.reexportChain().values().size() != 1 ||
          ZC_ASSERT_NONNULL(imported).reexportChain.size() != 1) {
        return zc::none;
      }
      zc::Maybe<identity::SourceSpan> aliasSpan;
      ZC_IF_SOME(value, ZC_ASSERT_NONNULL(imported).aliasSpan) { aliasSpan = value.clone(); }
      zc::Vector<binder::ReexportProvenanceStep> chain;
      chain.add(ZC_ASSERT_NONNULL(imported).reexportChain[0].clone());
      result.add(binder::LocalExportFact{
          ZC_ASSERT_NONNULL(node), binder::BindingTarget::semanticImport(importBinding.clone()),
          ZC_ASSERT_NONNULL(imported).canonicalTarget.clone(),
          ZC_ASSERT_NONNULL(imported).declarationSpan.clone(),
          sourceEntry->canonicalDeclarationSpan.clone(), zc::mv(aliasSpan),
          zc::mv(ZC_ASSERT_NONNULL(exportSpan)), zc::mv(chain)});
      continue;
    }
    if (!binding.is<binder::StableDefinitionBindingTarget>()) { return zc::none; }
    const auto& bindingDefinition = binding.get<binder::StableDefinitionBindingTarget>().definition;
    const auto& canonicalDefinition =
        canonical.get<binder::StableDefinitionBindingTarget>().definition;
    if (bindingDefinition != canonicalDefinition ||
        bindingDefinition.module() != identities.stableWitness().module()) {
      return zc::none;
    }
    zc::Maybe<identity::DefId> definitionIdentity;
    for (const auto& identity : identities.definitions()) {
      if (identity.key() != bindingDefinition.definition()) { continue; }
      if (definitionIdentity != zc::none) { return zc::none; }
      definitionIdentity = identity.handle();
    }
    zc::Maybe<const binder::DefinitionFact&> definition;
    for (const auto& candidate : definitions) {
      if (candidate.identity != definitionIdentity) { continue; }
      if (definition != zc::none) { return zc::none; }
      definition = candidate;
    }
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenance.entries()) {
      if (entry.path != stableExport.exportPath()) { continue; }
      if (node != zc::none) { return zc::none; }
      node = entry.node;
    }
    if (definitionIdentity == zc::none || definition == zc::none || node == zc::none ||
        !tree.contains(ZC_ASSERT_NONNULL(node)) ||
        tree.node(ZC_ASSERT_NONNULL(node)).kind != ast::SyntaxKind::ExportDeclaration) {
      return zc::none;
    }
    const auto& exportSyntax = tree.node(ZC_ASSERT_NONNULL(node));
    const auto& definitionSite = ZC_ASSERT_NONNULL(definition).site.value();
    const ast::NodeId declaration(
        exportSyntax.payload.words[ast::kExportDeclarationDeclarationWord]);
    const ast::NodeList specifiers{
        exportSyntax.payload.words[ast::kExportDeclarationSpecifiersFirstWord],
        exportSyntax.payload.words[ast::kExportDeclarationSpecifiersSizeWord]};
    if (!definitionSite.is<binder::DeclarationDefinitionSite>() || !tree.contains(specifiers)) {
      return zc::none;
    }
    auto exportSpan = binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                                ZC_ASSERT_NONNULL(node));
    if (exportSpan == zc::none) { return zc::none; }
    zc::Maybe<identity::SourceSpan> aliasSpan;
    zc::Vector<binder::ReexportProvenanceStep> reexportChain;
    const auto stableChain = stableExport.reexportChain().values();
    if (stableChain.size() == 0) {
      // Two source forms publish a chain-less local export. An inline
      // `export fn Foo()` owns its declaration as the export's declaration
      // child, so the definition site must be exactly that node. A specifier
      // group `export {Foo}` owns no declaration child at all and identifies
      // its target through the specifier that names the definition, so
      // requiring an inline declaration would reject every group export.
      if (tree.contains(declaration)) {
        if (definitionSite.get<binder::DeclarationDefinitionSite>().node != declaration) {
          return zc::none;
        }
      } else {
        bool exactSpecifier = false;
        for (const auto specifier : tree.list(specifiers)) {
          if (!tree.contains(specifier) ||
              tree.node(specifier).kind != ast::SyntaxKind::ExportSpecifier) {
            return zc::none;
          }
          const auto& specifierSyntax = tree.node(specifier);
          const ast::IdentId sourceIdentifier(
              specifierSyntax.payload.words[ast::kExportSpecifierNameWord]);
          const ast::IdentId aliasIdentifier(
              specifierSyntax.payload.words[ast::kExportSpecifierAliasWord]);
          if (!sourceIdentifier) { return zc::none; }
          if (tree.ident(sourceIdentifier) != ZC_ASSERT_NONNULL(definition).name.text() ||
              tree.ident(aliasIdentifier ? aliasIdentifier : sourceIdentifier) !=
                  stableExport.name().name().text()) {
            continue;
          }
          // A renamed specifier publishes a re-export step, so a chain-less
          // export whose matching specifier carries an alias is inconsistent.
          if (aliasIdentifier || exactSpecifier) { return zc::none; }
          exactSpecifier = true;
        }
        if (!exactSpecifier) { return zc::none; }
      }
    } else if (stableChain.size() == 1) {
      const auto& stableStep = stableChain[0];
      if (stableStep.module() != identities.stableWitness().module() ||
          stableStep.exportPath() != stableExport.exportPath() ||
          stableStep.binding() != stableExport.binding() ||
          stableStep.canonicalTarget() != stableExport.canonicalTarget()) {
        return zc::none;
      }
      bool exactSpecifier = false;
      zc::Maybe<identity::SourceSpan> matchedAliasSpan;
      for (const auto specifier : tree.list(specifiers)) {
        if (!tree.contains(specifier) ||
            tree.node(specifier).kind != ast::SyntaxKind::ExportSpecifier) {
          return zc::none;
        }
        const auto& specifierSyntax = tree.node(specifier);
        const ast::IdentId sourceIdentifier(
            specifierSyntax.payload.words[ast::kExportSpecifierNameWord]);
        const ast::IdentId aliasIdentifier(
            specifierSyntax.payload.words[ast::kExportSpecifierAliasWord]);
        if (!sourceIdentifier) { return zc::none; }
        const auto sourceName = tree.ident(sourceIdentifier);
        const auto exportedName = tree.ident(aliasIdentifier ? aliasIdentifier : sourceIdentifier);
        if (sourceName != ZC_ASSERT_NONNULL(definition).name.text() ||
            exportedName != stableExport.name().name().text()) {
          continue;
        }
        if (exactSpecifier) { return zc::none; }
        if (aliasIdentifier) {
          auto candidateAliasSpan =
              identifierTokenSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot), specifier, 1);
          if (candidateAliasSpan == zc::none) { return zc::none; }
          matchedAliasSpan = zc::mv(ZC_ASSERT_NONNULL(candidateAliasSpan));
        }
        exactSpecifier = true;
      }
      if (!exactSpecifier) { return zc::none; }
      aliasSpan = zc::mv(matchedAliasSpan);
      reexportChain.add(binder::ReexportProvenanceStep{
          identities.module(),
          binder::BindingTarget::definition(ZC_ASSERT_NONNULL(definitionIdentity)),
          binder::BindingTarget::definition(ZC_ASSERT_NONNULL(definitionIdentity)),
          ZC_ASSERT_NONNULL(exportSpan).clone()});
    } else if (stableChain.size() != 0) {
      return zc::none;
    }
    result.add(binder::LocalExportFact{
        ZC_ASSERT_NONNULL(node),
        binder::BindingTarget::definition(ZC_ASSERT_NONNULL(definitionIdentity)),
        binder::BindingTarget::definition(ZC_ASSERT_NONNULL(definitionIdentity)),
        ZC_ASSERT_NONNULL(definition).source.clone(), ZC_ASSERT_NONNULL(definition).source.clone(),
        zc::mv(aliasSpan), zc::mv(ZC_ASSERT_NONNULL(exportSpan)), zc::mv(reexportChain)});
  }
  return result;
}

ast::NodeId genericBinderForDefinition(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node)) { return {}; }
  const auto& syntax = tree.node(node);
  switch (syntax.kind) {
    case ast::SyntaxKind::EnumDeclaration:
      return ast::NodeId(syntax.payload.words[ast::kEnumDeclarationTypeParamsIdWord]);
    case ast::SyntaxKind::FunctionDecl:
      return ast::NodeId(syntax.payload.words[ast::kFunctionDeclTypeParamsIdWord]);
    case ast::SyntaxKind::ClassDecl:
      return ast::NodeId(syntax.payload.words[ast::kClassDeclTypeParamsIdWord]);
    case ast::SyntaxKind::StructDecl:
      return ast::NodeId(syntax.payload.words[ast::kStructDeclTypeParamsIdWord]);
    case ast::SyntaxKind::InterfaceDecl:
      return ast::NodeId(syntax.payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
    case ast::SyntaxKind::AliasDecl:
      return ast::NodeId(syntax.payload.words[ast::kAliasDeclTypeParamsIdWord]);
    case ast::SyntaxKind::MethodDecl:
      return ast::NodeId(syntax.payload.words[ast::kMethodDeclTypeParamsIdWord]);
    case ast::SyntaxKind::AssociatedTypeDecl:
      return ast::NodeId(syntax.payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]);
    default:
      return {};
  }
}

ast::NodeId genericBinderForImplementation(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::StandaloneImplDecl) {
    return {};
  }
  return ast::NodeId(tree.node(node).payload.words[ast::kStandaloneImplDeclTypeParamsIdWord]);
}

zc::Maybe<ast::NodeId> genericParameterNode(const ast::Tree& tree, ast::NodeId binder,
                                            uint32_t ordinal) {
  if (!tree.contains(binder) || tree.node(binder).kind != ast::SyntaxKind::GenericParams) {
    return zc::none;
  }
  const auto& syntax = tree.node(binder);
  const ast::NodeList parameters{syntax.payload.words[ast::kGenericParamsParamsFirstWord],
                                 syntax.payload.words[ast::kGenericParamsParamsSizeWord]};
  if (!tree.contains(parameters) || ordinal >= parameters.size) { return zc::none; }
  const auto result = tree.list(parameters)[ordinal];
  if (!tree.contains(result) || tree.node(result).kind != ast::SyntaxKind::GenericTypeParam) {
    return zc::none;
  }
  return result;
}

zc::Maybe<ast::NodeId> callableParameterNode(const ast::Tree& tree, ast::NodeId owner,
                                             identity::CallableParameterPosition position) {
  if (!tree.contains(owner)) { return zc::none; }
  const auto& syntax = tree.node(owner);
  ast::NodeList parameters;
  switch (syntax.kind) {
    case ast::SyntaxKind::FunctionDecl: {
      const ast::NodeId list(syntax.payload.words[ast::kFunctionDeclParamsIdWord]);
      if (!tree.contains(list) || tree.node(list).kind != ast::SyntaxKind::FunctionParameterList) {
        return zc::none;
      }
      const auto& listSyntax = tree.node(list);
      parameters =
          ast::NodeList{listSyntax.payload.words[ast::kFunctionParameterListParamsFirstWord],
                        listSyntax.payload.words[ast::kFunctionParameterListParamsSizeWord]};
      break;
    }
    case ast::SyntaxKind::MethodDecl: {
      const ast::NodeId list(syntax.payload.words[ast::kMethodDeclParamsIdWord]);
      if (!tree.contains(list) || tree.node(list).kind != ast::SyntaxKind::FunctionParameterList) {
        return zc::none;
      }
      const auto& listSyntax = tree.node(list);
      parameters =
          ast::NodeList{listSyntax.payload.words[ast::kFunctionParameterListParamsFirstWord],
                        listSyntax.payload.words[ast::kFunctionParameterListParamsSizeWord]};
      break;
    }
    case ast::SyntaxKind::ConstructorDecl: {
      const ast::NodeId list(syntax.payload.words[ast::kConstructorDeclParamsIdWord]);
      if (!tree.contains(list) || tree.node(list).kind != ast::SyntaxKind::FunctionParameterList) {
        return zc::none;
      }
      const auto& listSyntax = tree.node(list);
      parameters =
          ast::NodeList{listSyntax.payload.words[ast::kFunctionParameterListParamsFirstWord],
                        listSyntax.payload.words[ast::kFunctionParameterListParamsSizeWord]};
      break;
    }
    case ast::SyntaxKind::ExternDecl:
      parameters = ast::NodeList{syntax.payload.words[ast::kExternDeclParamsFirstWord],
                                 syntax.payload.words[ast::kExternDeclParamsSizeWord]};
      break;
    default:
      return zc::none;
  }
  if (!tree.contains(parameters)) { return zc::none; }
  bool hasReceiver = false;
  if (syntax.kind == ast::SyntaxKind::MethodDecl && parameters.size != 0) {
    const auto first = tree.list(parameters)[0];
    if (!tree.contains(first) || tree.node(first).kind != ast::SyntaxKind::FunctionParameterDecl) {
      return zc::none;
    }
    const auto& firstSyntax = tree.node(first);
    hasReceiver =
        tree.ident(ast::IdentId(firstSyntax.payload.words[ast::kFunctionParameterDeclNameWord])) ==
        "this"_zc;
  }
  uint32_t index = 0;
  if (position.kind() == identity::CallableParameterPositionKind::Ordinary) {
    auto ordinal = position.ordinal();
    if (ordinal == zc::none) { return zc::none; }
    index = ZC_ASSERT_NONNULL(ordinal);
    if (hasReceiver) { ++index; }
  } else if (position.kind() == identity::CallableParameterPositionKind::Receiver) {
    if (!hasReceiver) { return zc::none; }
  } else {
    return zc::none;
  }
  if (index >= parameters.size) { return zc::none; }
  const auto result = tree.list(parameters)[index];
  if (!tree.contains(result) || tree.node(result).kind != ast::SyntaxKind::FunctionParameterDecl) {
    return zc::none;
  }
  return result;
}

zc::Maybe<zc::Vector<binder::GenericParameterFact>> materializeGenericParameters(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    const binder::RevisionLocalDefinitionSites& definitionSites,
    const binder::RevisionLocalImplementationSites& implementationSites,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource) {
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  const auto& tree = parsedSource.tree();
  const auto declarations = identities.stableWitness().genericParameterDeclarations().values();
  zc::Vector<binder::GenericParameterFact> result(declarations.size());
  for (const auto& declaration : declarations) {
    zc::Maybe<identity::GenericParameterId> parameter;
    for (const auto& entry : identities.genericParameters()) {
      if (entry.key() != declaration.queryKey().parameter()) { continue; }
      if (parameter != zc::none) { return zc::none; }
      parameter = entry.handle();
    }
    const auto& owner = declaration.record().owner();
    ast::NodeId ownerNode;
    bool definitionOwner = false;
    ZC_IF_SOME(definition, owner.definitionKey()) {
      auto node = definitionNodeFor(definitionSites, definition);
      if (node == zc::none) { return zc::none; }
      ownerNode = ZC_ASSERT_NONNULL(node);
      definitionOwner = true;
    } else {
      ZC_IF_SOME(implementation, owner.implKey()) {
        auto node = implementationNodeFor(implementationSites, implementation);
        if (node == zc::none) { return zc::none; }
        ownerNode = ZC_ASSERT_NONNULL(node);
      }
    }
    const auto binder = definitionOwner ? genericBinderForDefinition(tree, ownerNode)
                                        : genericBinderForImplementation(tree, ownerNode);
    auto node = genericParameterNode(tree, binder, declaration.record().ordinal());
    auto scope = scopeForStableOwner(identities.stableWitness(), scopeIdentities,
                                     declaration.declaringScope());
    auto span = node == zc::none
                    ? zc::Maybe<identity::SourceSpan>()
                    : binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                                ZC_ASSERT_NONNULL(node));
    if (parameter == zc::none || node == zc::none || scope == zc::none || span == zc::none) {
      return zc::none;
    }
    result.add(binder::GenericParameterFact{
        ZC_ASSERT_NONNULL(parameter), binder::DefinitionSite::declaration(ZC_ASSERT_NONNULL(node)),
        declaration.name().clone(), ZC_ASSERT_NONNULL(scope), zc::mv(ZC_ASSERT_NONNULL(span))});
  }
  return result;
}

zc::Maybe<zc::Vector<binder::CallableParameterFact>> materializeCallableParameters(
    const binder::MaterializedModuleSkeletonIdentities& identities,
    const binder::RevisionLocalDefinitionSites& definitionSites,
    zc::ArrayPtr<const binder::ScopeId> scopeIdentities, const identity::SourceFileKey& source,
    const parser::CanonicalParsedSource& parsedSource) {
  auto snapshot = identity::ImmutableSourceSnapshot::from(
      source.clone(), zc::heapArray<uint8_t>(parsedSource.sourceBytes()));
  if (snapshot == zc::none ||
      ZC_ASSERT_NONNULL(snapshot).contentDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  const auto& tree = parsedSource.tree();
  const auto declarations = identities.stableWitness().callableParameterDeclarations().values();
  zc::Vector<binder::CallableParameterFact> result(declarations.size());
  for (const auto& declaration : declarations) {
    zc::Maybe<identity::CallableParameterId> parameter;
    for (const auto& entry : identities.callableParameters()) {
      if (entry.key() != declaration.queryKey().parameter()) { continue; }
      if (parameter != zc::none) { return zc::none; }
      parameter = entry.handle();
    }
    auto owner = definitionNodeFor(definitionSites, declaration.record().owner());
    auto node = owner == zc::none ? zc::Maybe<ast::NodeId>()
                                  : callableParameterNode(tree, ZC_ASSERT_NONNULL(owner),
                                                          declaration.record().position());
    auto scope = scopeForStableOwner(identities.stableWitness(), scopeIdentities,
                                     declaration.declaringScope());
    auto span = node == zc::none
                    ? zc::Maybe<identity::SourceSpan>()
                    : binder::sourceSpanForNode(parsedSource, ZC_ASSERT_NONNULL(snapshot),
                                                ZC_ASSERT_NONNULL(node));
    if (parameter == zc::none || node == zc::none || scope == zc::none || span == zc::none) {
      return zc::none;
    }
    zc::Maybe<identity::DeclaredDefinitionName> name;
    ZC_IF_SOME(value, declaration.name()) { name = value.clone(); }
    result.add(binder::CallableParameterFact{
        ZC_ASSERT_NONNULL(parameter), binder::DefinitionSite::declaration(ZC_ASSERT_NONNULL(node)),
        zc::mv(name), ZC_ASSERT_NONNULL(scope), zc::mv(ZC_ASSERT_NONNULL(span)),
        declaration.record().position().kind() ==
            identity::CallableParameterPositionKind::Receiver});
  }
  return result;
}

bool addDependencyDefinitionIdentity(
    zc::Vector<binder::MaterializedDefinitionIdentityEntry>& identities,
    const binder::MaterializedDefinitionIdentityEntry& candidate) {
  for (const auto& existing : identities) {
    if (existing.handle() != candidate.handle()) { continue; }
    return existing.key() == candidate.key() && existing.record() == candidate.record();
  }
  identities.add(candidate.clone());
  return true;
}

bool collectDependencyDefinitionIdentities(
    zc::Vector<binder::MaterializedDefinitionIdentityEntry>& identities,
    const MaterializedModuleSkeleton& dependency) {
  for (const auto& identity : dependency.identities().definitions()) {
    if (!addDependencyDefinitionIdentity(identities, identity)) { return false; }
  }
  for (const auto& nested : dependency.dependencySkeletonLeases()) {
    if (!collectDependencyDefinitionIdentities(identities, nested.capability())) { return false; }
  }
  return true;
}

zc::Maybe<zc::Vector<binder::MaterializedDependencyExportSurface>> materializedDependencySurfaces(
    zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease> dependencies) {
  zc::Vector<binder::MaterializedDependencyExportSurface> result(dependencies.size());
  for (const auto& dependency : dependencies) {
    zc::Vector<binder::MaterializedDefinitionIdentityEntry> definitions;
    if (!collectDependencyDefinitionIdentities(definitions, dependency.capability())) {
      return zc::none;
    }
    result.add(binder::MaterializedDependencyExportSurface{
        dependency.capability().module().clone(), dependency.capability().identities().module(),
        dependency.capability().bindingSurface().clone(), zc::mv(definitions)});
  }
  return result;
}

size_t requiredDefinitionProvenanceCount(const binder::BoundModuleSkeleton& skeleton) {
  size_t result = 0;
  for (const auto& declaration : skeleton.declarations().values()) {
    if (declaration.activation() == binder::DefinitionActivation::ModuleSkeleton) { ++result; }
  }
  return result;
}

bool isSkeletonFailedLookupOwner(const binder::BoundModuleSkeleton& stableWitness,
                                 const binder::BinderQueryOwner& owner) {
  const auto& value = owner.value();
  if (value.is<binder::BinderModuleQueryOwner>()) {
    return value.get<binder::BinderModuleQueryOwner>().module == stableWitness.module();
  }
  if (value.is<binder::BinderDefinitionHeaderQueryOwner>()) {
    const auto& definition = value.get<binder::BinderDefinitionHeaderQueryOwner>().definition;
    for (const auto& declaration : stableWitness.declarations().values()) {
      if (declaration.queryKey() == definition) { return true; }
    }
    return false;
  }
  if (value.is<binder::BinderImplementationHeaderQueryOwner>()) {
    const auto& implementation =
        value.get<binder::BinderImplementationHeaderQueryOwner>().implementation;
    for (const auto& occurrence : stableWitness.implementationOccurrences().values()) {
      if (occurrence.occurrence() == implementation) { return true; }
    }
    return false;
  }
  return false;
}

zc::Maybe<zc::Vector<binder::MaterializedFailedLookupFact>> materializeSkeletonFailedLookups(
    const binder::ModuleBodyProvenance& provenance,
    const binder::BoundModuleSkeleton& stableWitness) {
  zc::Vector<binder::MaterializedFailedLookupFact> result(
      stableWitness.failedLookups().values().size());
  for (const auto& stable : stableWitness.failedLookups().values()) {
    if (!isSkeletonFailedLookupOwner(stableWitness, stable.owner())) { return zc::none; }
    zc::Maybe<ast::NodeId> node;
    for (const auto& entry : provenance.entries()) {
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

struct MaterializedModuleSkeleton::Impl final {
  Impl(incremental_binding_query::ContextualModuleKey&& key, GraphLease&& graph,
       zc::Vector<DependencySkeletonLease>&& dependencySkeletons, identity::SourceFileKey&& source,
       binder::ModuleBodyProvenance&& provenance, DependencyProvenanceLease&& dependencyProvenance,
       binder::MaterializedModuleSkeletonIdentities&& identities,
       IdentityAdmissionLease&& identityAdmission,
       zc::Vector<binder::MaterializedDependencyExportSurface>&& dependencySurfaces,
       zc::Vector<binder::ScopeId>&& scopeIdentities, DefinitionSitesLease&& definitionSites,
       zc::Vector<binder::DefinitionFact>&& definitions,
       zc::Vector<binder::GenericParameterFact>&& genericParameters,
       zc::Vector<binder::CallableParameterFact>&& callableParameters,
       zc::Vector<binder::ModuleAliasBindingFact>&& moduleAliases,
       zc::Vector<binder::ImportBindingFact>&& imports,
       zc::Vector<binder::LocalExportFact>&& localExports,
       binder::VerifiedExportSurface&& bindingSurface,
       zc::Vector<binder::NodeScopeFact>&& nodeScopes,
       zc::Vector<binder::MaterializedFailedLookupFact>&& failedLookups,
       ImplementationSitesLease&& implementationSites,
       zc::Vector<binder::ImplBindingFact>&& implementations,
       zc::Vector<binder::ScopeRecord>&& scopes,
       zc::Vector<DefinitionProvenanceLease>&& definitionProvenances,
       ParsedSourceLease&& parsedSource) noexcept
      : key(zc::mv(key)),
        graph(zc::mv(graph)),
        dependencySkeletons(zc::mv(dependencySkeletons)),
        source(zc::mv(source)),
        provenance(zc::mv(provenance)),
        dependencyProvenance(zc::mv(dependencyProvenance)),
        identities(zc::mv(identities)),
        identityAdmission(zc::mv(identityAdmission)),
        dependencySurfaces(zc::mv(dependencySurfaces)),
        scopeIdentities(zc::mv(scopeIdentities)),
        definitionSites(zc::mv(definitionSites)),
        definitions(zc::mv(definitions)),
        genericParameters(zc::mv(genericParameters)),
        callableParameters(zc::mv(callableParameters)),
        moduleAliases(zc::mv(moduleAliases)),
        imports(zc::mv(imports)),
        localExports(zc::mv(localExports)),
        bindingSurface(zc::mv(bindingSurface)),
        nodeScopes(zc::mv(nodeScopes)),
        failedLookups(zc::mv(failedLookups)),
        implementationSites(zc::mv(implementationSites)),
        implementations(zc::mv(implementations)),
        scopes(zc::mv(scopes)),
        definitionProvenances(zc::mv(definitionProvenances)),
        parsedSource(zc::mv(parsedSource)) {}

  incremental_binding_query::ContextualModuleKey key;
  GraphLease graph;
  zc::Vector<DependencySkeletonLease> dependencySkeletons;
  identity::SourceFileKey source;
  binder::ModuleBodyProvenance provenance;
  DependencyProvenanceLease dependencyProvenance;
  binder::MaterializedModuleSkeletonIdentities identities;
  IdentityAdmissionLease identityAdmission;
  zc::Vector<binder::MaterializedDependencyExportSurface> dependencySurfaces;
  zc::Vector<binder::ScopeId> scopeIdentities;
  DefinitionSitesLease definitionSites;
  zc::Vector<binder::DefinitionFact> definitions;
  zc::Vector<binder::GenericParameterFact> genericParameters;
  zc::Vector<binder::CallableParameterFact> callableParameters;
  zc::Vector<binder::ModuleAliasBindingFact> moduleAliases;
  zc::Vector<binder::ImportBindingFact> imports;
  zc::Vector<binder::LocalExportFact> localExports;
  binder::VerifiedExportSurface bindingSurface;
  zc::Vector<binder::NodeScopeFact> nodeScopes;
  zc::Vector<binder::MaterializedFailedLookupFact> failedLookups;
  ImplementationSitesLease implementationSites;
  zc::Vector<binder::ImplBindingFact> implementations;
  zc::Vector<binder::ScopeRecord> scopes;
  zc::Vector<DefinitionProvenanceLease> definitionProvenances;
  ParsedSourceLease parsedSource;
};

MaterializedModuleSkeleton::MaterializedModuleSkeleton(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
MaterializedModuleSkeleton::~MaterializedModuleSkeleton() noexcept(false) = default;
MaterializedModuleSkeleton::MaterializedModuleSkeleton(MaterializedModuleSkeleton&&) noexcept =
    default;
MaterializedModuleSkeleton& MaterializedModuleSkeleton::operator=(
    MaterializedModuleSkeleton&&) noexcept = default;

zc::Maybe<zc::Vector<binder::ScopeId>> MaterializedModuleSkeleton::materializeScopeIdentities(
    identity::ModuleId module, const binder::BoundModuleSkeleton& stableWitness) {
  const auto scopes = stableWitness.scopes().values();
  if (scopes.size() > static_cast<size_t>(0xffffffffu)) { return zc::none; }
  zc::Vector<zc::Maybe<uint32_t>> depths;
  depths.resize(scopes.size());
  zc::Vector<uint8_t> states;
  states.resize(scopes.size());
  for (auto& state : states) { state = 0; }
  auto depthFor = [&](auto&& self, size_t index) -> zc::Maybe<uint32_t> {
    if (index >= scopes.size() || states[index] == 1) { return zc::none; }
    ZC_IF_SOME(value, depths[index]) { return value; }
    states[index] = 1;
    uint32_t depth = 0;
    ZC_IF_SOME(parent, scopes[index].parent()) {
      zc::Maybe<size_t> parentIndex;
      for (size_t candidate = 0; candidate < scopes.size(); ++candidate) {
        if (scopes[candidate].owner() != parent) { continue; }
        if (parentIndex != zc::none) { return zc::none; }
        parentIndex = candidate;
      }
      if (parentIndex == zc::none) { return zc::none; }
      auto parentDepth = self(self, ZC_ASSERT_NONNULL(parentIndex));
      if (parentDepth == zc::none || ZC_ASSERT_NONNULL(parentDepth) == 0xffffffffu) {
        return zc::none;
      }
      depth = ZC_ASSERT_NONNULL(parentDepth) + 1;
    }
    states[index] = 2;
    depths[index] = depth;
    return depth;
  };
  zc::Vector<size_t> order(scopes.size());
  for (size_t index = 0; index < scopes.size(); ++index) {
    if (depthFor(depthFor, index) == zc::none) { return zc::none; }
    order.add(index);
  }
  for (size_t index = 1; index < order.size(); ++index) {
    const auto current = order[index];
    size_t insertion = index;
    while (insertion != 0) {
      const auto previous = order[insertion - 1];
      const auto currentDepth = ZC_ASSERT_NONNULL(depths[current]);
      const auto previousDepth = ZC_ASSERT_NONNULL(depths[previous]);
      const auto currentBytes =
          binder::StableBindingCodec<binder::StableScopeOwnerKey>::encode(scopes[current].owner());
      const auto previousBytes =
          binder::StableBindingCodec<binder::StableScopeOwnerKey>::encode(scopes[previous].owner());
      if (currentDepth > previousDepth || (currentDepth == previousDepth &&
                                           binder::stable_binding_codec_detail::compareBytes(
                                               currentBytes.asPtr(), previousBytes.asPtr()) >= 0)) {
        break;
      }
      order[insertion] = previous;
      --insertion;
    }
    order[insertion] = current;
  }
  zc::Vector<zc::Maybe<binder::ScopeId>> slots;
  slots.resize(scopes.size());
  for (size_t index = 0; index < order.size(); ++index) {
    slots[order[index]] = binder::ScopeId(module, static_cast<uint32_t>(index));
  }
  zc::Vector<binder::ScopeId> identities(scopes.size());
  for (size_t index = 0; index < slots.size(); ++index) {
    if (slots[index] == zc::none) { return zc::none; }
    identities.add(ZC_ASSERT_NONNULL(slots[index]));
  }
  return identities;
}

zc::Maybe<MaterializedModuleSkeleton> MaterializedModuleSkeleton::from(
    incremental_binding_query::ContextualModuleKey&& key, GraphLease&& graph,
    zc::Vector<DependencySkeletonLease>&& dependencySkeletons, identity::SourceFileKey&& source,
    binder::ModuleBodyProvenance&& provenance, DependencyProvenanceLease&& dependencyProvenance,
    binder::MaterializedModuleSkeletonIdentities&& identities,
    IdentityAdmissionLease&& identityAdmission, DefinitionSitesLease&& definitionSites,
    ImplementationSitesLease&& implementationSites,
    zc::Vector<DefinitionProvenanceLease>&& definitionProvenances,
    ParsedSourceLease&& parsedSourceLease) {
  const auto& parsedSource = parsedSourceLease.capability();
  if (!identities.context().isValid() || identities.revision().value() == 0 ||
      graph.capability().witness().contextRoots() != key.contextRoots() ||
      graph.capability().witness().fingerprint().digest() != identities.fingerprint().digest() ||
      graph.capability().revision() != identities.revision() ||
      graph.capability().context() != identities.context() ||
      !graphContainsModule(graph.capability(), key.module()) ||
      key.module() != identities.stableWitness().module() ||
      !source.belongsTo(key.module().crate()) || provenance.source() != source ||
      dependencyProvenance.revision() != graph.revision() ||
      parsedSourceLease.revision() != graph.revision() ||
      dependencyProvenance.capability().module() != key.module() ||
      dependencyProvenance.capability().source() != source ||
      dependencyProvenance.capability().sourceDigest() != parsedSource.contentDigest()) {
    return zc::none;
  }
  if (identityAdmission.revision() != graph.revision() ||
      identityAdmission.capability().module() != key.module() ||
      identityAdmission.capability().source() != source) {
    return zc::none;
  }
  for (const auto& dependency : dependencySkeletons) {
    if (dependency.revision() != graph.revision() ||
        dependency.capability().contextRoots() != key.contextRoots() ||
        dependency.capability().context() != identities.context() ||
        dependency.capability().module() == key.module() ||
        !dependency.capability().graphLease().samePublication(graph)) {
      return zc::none;
    }
  }
  size_t dependencyIndex = 0;
  for (const auto& edge : graph.capability().requestEdges()) {
    auto requester = materializedModuleForHandle(graph.capability(), edge.requester());
    auto dependency = materializedModuleForHandle(graph.capability(), edge.dependency());
    if (requester == zc::none || dependency == zc::none) { return zc::none; }
    if (ZC_ASSERT_NONNULL(requester).key() != key.module()) { continue; }
    if (containsDependencySkeleton(dependencySkeletons.asPtr().first(dependencyIndex),
                                   ZC_ASSERT_NONNULL(dependency).key())) {
      continue;
    }
    if (dependencyIndex >= dependencySkeletons.size() ||
        dependencySkeletons[dependencyIndex].capability().module() !=
            ZC_ASSERT_NONNULL(dependency).key()) {
      return zc::none;
    }
    ++dependencyIndex;
  }
  if (dependencyIndex != dependencySkeletons.size()) { return zc::none; }
  auto scopeIdentities =
      materializeScopeIdentities(identities.module(), identities.stableWitness());
  if (scopeIdentities == zc::none || definitionSites.revision() != graph.revision() ||
      implementationSites.revision() != graph.revision() ||
      definitionProvenances.size() !=
          requiredDefinitionProvenanceCount(identities.stableWitness())) {
    return zc::none;
  }
  auto definitions =
      materializeDefinitionFacts(identities, definitionSites.capability(),
                                 ZC_ASSERT_NONNULL(scopeIdentities).asPtr(), source, parsedSource);
  auto genericParameters = materializeGenericParameters(
      identities, definitionSites.capability(), implementationSites.capability(),
      ZC_ASSERT_NONNULL(scopeIdentities).asPtr(), source, parsedSource);
  auto callableParameters = materializeCallableParameters(
      identities, definitionSites.capability(), ZC_ASSERT_NONNULL(scopeIdentities).asPtr(), source,
      parsedSource);
  auto nodeScopes = materializeSkeletonNodeScopes(provenance, identities,
                                                  ZC_ASSERT_NONNULL(scopeIdentities).asPtr());
  auto failedLookups = materializeSkeletonFailedLookups(provenance, identities.stableWitness());
  auto implementations = materializeImplementationBindings(
      identities, implementationSites.capability(), ZC_ASSERT_NONNULL(scopeIdentities).asPtr(),
      source, parsedSource);
  auto moduleAliases =
      definitions == zc::none
          ? zc::Maybe<zc::Vector<binder::ModuleAliasBindingFact>>()
          : materializeModuleAliases(graph.capability(), dependencySkeletons.asPtr(), identities,
                                     ZC_ASSERT_NONNULL(definitions).asPtr(), source, parsedSource);
  auto imports = materializedImportCount(identities.stableWitness()) == 0
                     ? zc::Maybe<zc::Vector<binder::ImportBindingFact>>(
                           zc::Vector<binder::ImportBindingFact>())
                     : materializeImports(identities, dependencySkeletons.asPtr(),
                                          graph.capability(), dependencyProvenance.capability());
  auto dependencySurfaces = materializedDependencySurfaces(dependencySkeletons.asPtr());
  auto localExports =
      definitions == zc::none ? zc::Maybe<zc::Vector<binder::LocalExportFact>>()
      : imports == zc::none
          ? zc::Maybe<zc::Vector<binder::LocalExportFact>>()
          : materializeLocalExports(identities, ZC_ASSERT_NONNULL(definitions).asPtr(),
                                    ZC_ASSERT_NONNULL(imports).asPtr(),
                                    ZC_ASSERT_NONNULL(dependencySurfaces).asPtr(), provenance,
                                    source, parsedSource);
  auto scopes =
      definitions == zc::none || genericParameters == zc::none || callableParameters == zc::none ||
              implementations == zc::none || moduleAliases == zc::none || imports == zc::none ||
              localExports == zc::none
          ? zc::Maybe<zc::Vector<binder::ScopeRecord>>()
          : materializeScopeRecords(identities, ZC_ASSERT_NONNULL(scopeIdentities).asPtr(),
                                    ZC_ASSERT_NONNULL(definitions).asPtr(),
                                    ZC_ASSERT_NONNULL(genericParameters).asPtr(),
                                    ZC_ASSERT_NONNULL(callableParameters).asPtr(),
                                    ZC_ASSERT_NONNULL(implementations).asPtr(),
                                    ZC_ASSERT_NONNULL(moduleAliases).asPtr(),
                                    ZC_ASSERT_NONNULL(imports).asPtr(), source, parsedSource);
  auto compilationUnit = materializedSkeletonCompilationUnit(graph.capability(), key.module());
  auto bindingSurface =
      definitions == zc::none || imports == zc::none || localExports == zc::none ||
              compilationUnit == zc::none
          ? zc::Maybe<binder::VerifiedExportSurface>()
          : binder::MaterializedExportSurfaceVerifier::from(
                identities.context(), identities.fingerprint(), key.module(), identities.module(),
                ZC_ASSERT_NONNULL(compilationUnit).key(),
                ZC_ASSERT_NONNULL(compilationUnit).handle(), source, identities.stableWitness(),
                identities.definitions(), ZC_ASSERT_NONNULL(definitions).asPtr(),
                ZC_ASSERT_NONNULL(dependencySurfaces).asPtr(), ZC_ASSERT_NONNULL(imports).asPtr(),
                ZC_ASSERT_NONNULL(localExports).asPtr());
  if (definitions == zc::none || genericParameters == zc::none || callableParameters == zc::none ||
      nodeScopes == zc::none || implementations == zc::none || moduleAliases == zc::none ||
      imports == zc::none || dependencySurfaces == zc::none || localExports == zc::none ||
      scopes == zc::none || failedLookups == zc::none || bindingSurface == zc::none) {
    return zc::none;
  }
  size_t provenanceIndex = 0;
  for (const auto& declaration : identities.stableWitness().declarations().values()) {
    if (declaration.activation() != binder::DefinitionActivation::ModuleSkeleton) { continue; }
    const auto expectedKey = incremental_binding_query::ContextualDefinitionKey::from(
        key.contextRoots().clone(), declaration.queryKey().clone());
    if (provenanceIndex >= definitionProvenances.size() ||
        definitionProvenances[provenanceIndex].revision() != graph.revision() ||
        definitionProvenances[provenanceIndex].key().canonicalBytes() !=
            expectedKey.encodeCanonical().asPtr() ||
        definitionProvenances[provenanceIndex].capability().detachedProvenance().source() !=
            source) {
      return zc::none;
    }
    ++provenanceIndex;
  }
  if (provenanceIndex != definitionProvenances.size()) { return zc::none; }
  return MaterializedModuleSkeleton(zc::heap<Impl>(
      zc::mv(key), zc::mv(graph), zc::mv(dependencySkeletons), zc::mv(source), zc::mv(provenance),
      zc::mv(dependencyProvenance), zc::mv(identities), zc::mv(identityAdmission),
      zc::mv(ZC_ASSERT_NONNULL(dependencySurfaces)), zc::mv(ZC_ASSERT_NONNULL(scopeIdentities)),
      zc::mv(definitionSites), zc::mv(ZC_ASSERT_NONNULL(definitions)),
      zc::mv(ZC_ASSERT_NONNULL(genericParameters)), zc::mv(ZC_ASSERT_NONNULL(callableParameters)),
      zc::mv(ZC_ASSERT_NONNULL(moduleAliases)), zc::mv(ZC_ASSERT_NONNULL(imports)),
      zc::mv(ZC_ASSERT_NONNULL(localExports)), zc::mv(ZC_ASSERT_NONNULL(bindingSurface)),
      zc::mv(ZC_ASSERT_NONNULL(nodeScopes)), zc::mv(ZC_ASSERT_NONNULL(failedLookups)),
      zc::mv(implementationSites), zc::mv(ZC_ASSERT_NONNULL(implementations)),
      zc::mv(ZC_ASSERT_NONNULL(scopes)), zc::mv(definitionProvenances), zc::mv(parsedSourceLease)));
}

const incremental_binding_query::CompilationRootSetQueryKey&
MaterializedModuleSkeleton::contextRoots() const noexcept {
  return impl->key.contextRoots();
}

const identity::ModuleKey& MaterializedModuleSkeleton::module() const noexcept {
  return impl->key.module();
}

identity::SemanticContextBrand MaterializedModuleSkeleton::context() const noexcept {
  return impl->identities.context();
}

query::DatabaseRevision MaterializedModuleSkeleton::revision() const noexcept {
  return impl->identities.revision();
}

const identity::ContextFingerprint& MaterializedModuleSkeleton::fingerprint() const noexcept {
  return impl->identities.fingerprint();
}

const identity::SourceFileKey& MaterializedModuleSkeleton::source() const noexcept {
  return impl->source;
}

const binder::ModuleBodyProvenance& MaterializedModuleSkeleton::provenance() const noexcept {
  return impl->provenance;
}

const MaterializedModuleSkeleton::DependencyProvenanceLease&
MaterializedModuleSkeleton::dependencyProvenanceLease() const noexcept {
  return impl->dependencyProvenance;
}

const binder::MaterializedModuleSkeletonIdentities& MaterializedModuleSkeleton::identities()
    const noexcept {
  return impl->identities;
}

const MaterializedModuleSkeleton::IdentityAdmissionLease&
MaterializedModuleSkeleton::identityAdmissionLease() const noexcept {
  return impl->identityAdmission;
}

const MaterializedModuleSkeleton::GraphLease& MaterializedModuleSkeleton::graphLease()
    const noexcept {
  return impl->graph;
}

const MaterializedModuleSkeleton::ParsedSourceLease& MaterializedModuleSkeleton::parsedSourceLease()
    const noexcept {
  return impl->parsedSource;
}

zc::ArrayPtr<const MaterializedModuleSkeleton::DependencySkeletonLease>
MaterializedModuleSkeleton::dependencySkeletonLeases() const noexcept {
  return impl->dependencySkeletons.asPtr();
}

zc::ArrayPtr<const binder::MaterializedDependencyExportSurface>
MaterializedModuleSkeleton::dependencySurfaces() const noexcept {
  return impl->dependencySurfaces.asPtr();
}

zc::Maybe<const binder::MaterializedDependencyExportSurface&>
MaterializedModuleSkeleton::preludeSurface() const noexcept {
  zc::Maybe<const binder::MaterializedDependencyExportSurface&> result;
  for (const auto& edge : impl->graph.capability().requestEdges()) {
    if (edge.requester() != impl->identities.module() ||
        edge.request().dependencyKind() != identity::ModuleDependencyKind::Prelude) {
      continue;
    }
    for (const auto& surface : impl->dependencySurfaces) {
      if (surface.module != edge.dependency()) { continue; }
      if (result != zc::none) { return zc::none; }
      result = surface;
    }
  }
  return result;
}

const MaterializedModuleSkeleton::DefinitionSitesLease&
MaterializedModuleSkeleton::definitionSitesLease() const noexcept {
  return impl->definitionSites;
}

const MaterializedModuleSkeleton::ImplementationSitesLease&
MaterializedModuleSkeleton::implementationSitesLease() const noexcept {
  return impl->implementationSites;
}

zc::ArrayPtr<const MaterializedModuleSkeleton::DefinitionProvenanceLease>
MaterializedModuleSkeleton::definitionProvenanceLeases() const noexcept {
  return impl->definitionProvenances.asPtr();
}

zc::ArrayPtr<const binder::DefinitionFact> MaterializedModuleSkeleton::materializedDefinitions()
    const noexcept {
  return impl->definitions.asPtr();
}

zc::ArrayPtr<const binder::GenericParameterFact>
MaterializedModuleSkeleton::materializedGenericParameters() const noexcept {
  return impl->genericParameters.asPtr();
}

zc::ArrayPtr<const binder::CallableParameterFact>
MaterializedModuleSkeleton::materializedCallableParameters() const noexcept {
  return impl->callableParameters.asPtr();
}

zc::ArrayPtr<const binder::ModuleAliasBindingFact>
MaterializedModuleSkeleton::materializedModuleAliases() const noexcept {
  return impl->moduleAliases.asPtr();
}

zc::ArrayPtr<const binder::LocalExportFact> MaterializedModuleSkeleton::materializedLocalExports()
    const noexcept {
  return impl->localExports.asPtr();
}

zc::ArrayPtr<const binder::ImportBindingFact> MaterializedModuleSkeleton::materializedImports()
    const noexcept {
  return impl->imports.asPtr();
}

const binder::VerifiedExportSurface& MaterializedModuleSkeleton::bindingSurface() const noexcept {
  return impl->bindingSurface;
}

zc::ArrayPtr<const binder::NodeScopeFact> MaterializedModuleSkeleton::materializedNodeScopes()
    const noexcept {
  return impl->nodeScopes.asPtr();
}

zc::ArrayPtr<const binder::MaterializedFailedLookupFact>
MaterializedModuleSkeleton::materializedFailedLookups() const noexcept {
  return impl->failedLookups.asPtr();
}

zc::ArrayPtr<const binder::ImplBindingFact>
MaterializedModuleSkeleton::materializedImplementations() const noexcept {
  return impl->implementations.asPtr();
}

zc::ArrayPtr<const binder::ScopeRecord> MaterializedModuleSkeleton::materializedScopes()
    const noexcept {
  return impl->scopes.asPtr();
}

zc::ArrayPtr<const binder::ScopeId> MaterializedModuleSkeleton::scopeIdentities() const noexcept {
  return impl->scopeIdentities.asPtr();
}

zc::Maybe<binder::ScopeId> MaterializedModuleSkeleton::scopeFor(
    const binder::StableScopeOwnerKey& scope) const noexcept {
  const auto scopes = identities().stableWitness().scopes().values();
  if (scopes.size() != impl->scopeIdentities.size()) { return zc::none; }
  for (size_t index = 0; index < scopes.size(); ++index) {
    if (scopes[index].owner() == scope) { return impl->scopeIdentities[index]; }
  }
  return zc::none;
}

zc::Array<uint8_t> MaterializeModuleSkeleton::encodeKey(const Key& key) {
  return key.encodeCanonical();
}

zc::Maybe<MaterializeModuleSkeleton::Key> MaterializeModuleSkeleton::decodeKey(
    zc::ArrayPtr<const uint8_t> bytes) {
  return incremental_binding_query::ContextualModuleKey::decodeCanonical(bytes);
}

query::CapabilityProviderResult<MaterializeModuleSkeleton> MaterializeModuleSkeleton::provide(
    query::CapabilityQueryContext<MaterializeModuleSkeleton>& context, const Key& key) {
  auto selected = context.get<SelectedModuleSource>(key.module());
  if (selected.isRuntimeFailure()) {
    if (selected.runtimeFailure() != query::QueryRuntimeFailure::MissingInput) {
      return SkeletonProviderResult::runtimeRejected(selected.runtimeFailure());
    }
    auto failure = missingSelectedModuleSourceFailure(key.module());
    if (failure == zc::none) {
      return SkeletonProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    return SkeletonProviderResult::keyRejected<binder::BinderKeyFailure>(
        zc::mv(ZC_ASSERT_NONNULL(failure)));
  }
  if (selected.kind() == query::QueryValueKind::Absence ||
      selected.kind() == query::QueryValueKind::SemanticFailure) {
    auto failure = missingSelectedModuleSourceFailure(key.module());
    if (failure == zc::none) {
      return SkeletonProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    return SkeletonProviderResult::keyRejected<binder::BinderKeyFailure>(
        zc::mv(ZC_ASSERT_NONNULL(failure)));
  }
  if (selected.kind() != query::QueryValueKind::Value) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }

  auto graph = context.getCapability<MaterializeModuleGraph>(key.contextRoots().clone());
  if (graph.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<SkeletonProviderResult>(graph);
  }
  if (graph.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<SkeletonProviderResult>(graph);
  }
  if (graph.isRuntimeRejected()) {
    return SkeletonProviderResult::runtimeRejected(graph.runtimeFailure());
  }
  if (!graph.isPublished()) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  const auto& graphValue = graph.lease().capability();
  auto resources =
      context.template semanticContextResources<ModuleGraphIdentityMaterializationResources>();
  if (resources == zc::none ||
      graphValue.context() != ZC_ASSERT_NONNULL(resources).semanticContext() ||
      !graphContainsModule(graphValue, key.module())) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto dependencies = acquireDependencySkeletons(context, key, graphValue);
  if (dependencies.is<SkeletonProviderResult>()) {
    return zc::mv(dependencies).get<SkeletonProviderResult>();
  }
  zc::Maybe<SkeletonProviderResult> rejection;
  auto skeleton = acquireSkeleton(context, key, rejection);
  if (rejection != zc::none) { return zc::mv(ZC_ASSERT_NONNULL(rejection)); }
  if (skeleton == zc::none ||
      !skeletonMembershipsMatch(context, key, ZC_ASSERT_NONNULL(skeleton))) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto sourceKey = identity::source_query::StableSourceQueryKey::fromVerified(selected.value());
  if (sourceKey == zc::none) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto parsed =
      context.getCapability<parser::ParseSourceQuery>(zc::mv(ZC_ASSERT_NONNULL(sourceKey)));
  if (parsed.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<SkeletonProviderResult>(parsed);
  }
  if (parsed.isRuntimeRejected()) {
    return SkeletonProviderResult::runtimeRejected(parsed.runtimeFailure());
  }
  if (!parsed.isPublished() ||
      parsed.lease().capability().canonicalSourceKey() != selected.value().encode().asPtr()) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto moduleKey = incremental_binding_query::StableModuleQueryKey::fromVerified(key.module());
  if (moduleKey == zc::none) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto identityAdmission =
      context.getCapability<incremental_binding_query::StableIdentityAdmissionQuery>(
          ZC_ASSERT_NONNULL(moduleKey).clone());
  if (identityAdmission.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<SkeletonProviderResult>(identityAdmission);
  }
  if (identityAdmission.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<SkeletonProviderResult>(identityAdmission);
  }
  if (identityAdmission.isRuntimeRejected()) {
    return SkeletonProviderResult::runtimeRejected(identityAdmission.runtimeFailure());
  }
  if (!identityAdmission.isPublished()) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto definitionSites =
      context.getCapability<incremental_binding_query::RevisionLocalDefinitionSitesQuery>(
          ZC_ASSERT_NONNULL(moduleKey).clone());
  if (definitionSites.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<SkeletonProviderResult>(definitionSites);
  }
  if (definitionSites.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<SkeletonProviderResult>(definitionSites);
  }
  if (definitionSites.isRuntimeRejected()) {
    return SkeletonProviderResult::runtimeRejected(definitionSites.runtimeFailure());
  }
  if (!definitionSites.isPublished()) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto implementationSites =
      context.getCapability<incremental_binding_query::RevisionLocalImplementationSitesQuery>(
          ZC_ASSERT_NONNULL(moduleKey).clone());
  if (implementationSites.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<SkeletonProviderResult>(implementationSites);
  }
  if (implementationSites.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<SkeletonProviderResult>(implementationSites);
  }
  if (implementationSites.isRuntimeRejected()) {
    return SkeletonProviderResult::runtimeRejected(implementationSites.runtimeFailure());
  }
  if (!implementationSites.isPublished()) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto provenance = context.getCapability<incremental_binding_query::ModuleBodyProvenanceQuery>(
      zc::mv(ZC_ASSERT_NONNULL(moduleKey)));
  if (provenance.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<SkeletonProviderResult>(provenance);
  }
  if (provenance.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<SkeletonProviderResult>(provenance);
  }
  if (provenance.isRuntimeRejected()) {
    return SkeletonProviderResult::runtimeRejected(provenance.runtimeFailure());
  }
  if (!provenance.isPublished()) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto dependencyProvenance =
      context.getCapability<ModuleDependencyProvenance>(key.module().clone());
  if (dependencyProvenance.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<SkeletonProviderResult>(dependencyProvenance);
  }
  if (dependencyProvenance.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<SkeletonProviderResult>(dependencyProvenance);
  }
  if (dependencyProvenance.isRuntimeRejected()) {
    return SkeletonProviderResult::runtimeRejected(dependencyProvenance.runtimeFailure());
  }
  if (!dependencyProvenance.isPublished()) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto identities = binder::MaterializedModuleSkeletonIdentities::from(
      graphValue.context(), graphValue.revision(), graphValue.witness().fingerprint(),
      ZC_ASSERT_NONNULL(skeleton), ZC_ASSERT_NONNULL(resources).identityInterners());
  if (identities == zc::none) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  zc::Vector<MaterializedModuleSkeleton::DefinitionProvenanceLease> definitionProvenances;
  for (const auto& declaration : ZC_ASSERT_NONNULL(skeleton).declarations().values()) {
    if (declaration.activation() != binder::DefinitionActivation::ModuleSkeleton) { continue; }
    auto definitionKey = incremental_binding_query::ContextualDefinitionKey::from(
        key.contextRoots().clone(), declaration.queryKey().clone());
    auto definition = context.getCapability<incremental_binding_query::NamedItemProvenanceQuery>(
        zc::mv(definitionKey));
    if (definition.isSourceRejected()) {
      return binder::forwardBindingSourceRejection<SkeletonProviderResult>(definition);
    }
    if (definition.isKeyRejected()) {
      return binder::forwardBindingKeyRejection<SkeletonProviderResult>(definition);
    }
    if (definition.isRuntimeRejected()) {
      return SkeletonProviderResult::runtimeRejected(definition.runtimeFailure());
    }
    if (!definition.isPublished()) {
      return SkeletonProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    definitionProvenances.add(zc::mv(definition).takeLease());
  }
  auto candidate = MaterializedModuleSkeleton::from(
      key.clone(), zc::mv(graph).takeLease(),
      zc::mv(dependencies).get<zc::Vector<MaterializedModuleSkeleton::DependencySkeletonLease>>(),
      selected.value().clone(), provenance.lease().capability().clone(),
      zc::mv(dependencyProvenance).takeLease(), zc::mv(ZC_ASSERT_NONNULL(identities)),
      zc::mv(identityAdmission).takeLease(), zc::mv(definitionSites).takeLease(),
      zc::mv(implementationSites).takeLease(), zc::mv(definitionProvenances),
      zc::mv(parsed).takeLease());
  if (candidate == zc::none) {
    return SkeletonProviderResult::runtimeRejected(query::QueryRuntimeFailure::InvariantViolation);
  }
  auto owned = zc::heap<Capability>(zc::mv(ZC_ASSERT_NONNULL(candidate)));
  return SkeletonProviderResult::candidate(zc::mv(owned));
}

bool MaterializeModuleSkeleton::verify(
    query::CapabilityQueryContext<MaterializeModuleSkeleton>& context, const Key& key,
    const Capability& candidate) {
  auto resources = context.semanticContextResources<ModuleGraphIdentityMaterializationResources>();
  return resources != zc::none &&
         candidate.context() == ZC_ASSERT_NONNULL(resources).semanticContext() &&
         candidate.graphLease().revision() == context.snapshotRevision() &&
         candidate.contextRoots() == key.contextRoots() && candidate.module() == key.module();
}

}  // namespace zomlang::compiler::driver::module_graph_query

namespace zomlang::compiler::query {

using MaterializeModuleSkeletonDescriptor = driver::module_graph_query::MaterializeModuleSkeleton;

zc::Array<uint8_t> CapabilityFailureContract<
    MaterializeModuleSkeletonDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::encode(const Sequence& diagnostics) {
  auto encoded = binder::encodeStableBindingDiagnosticFacts(diagnostics.values());
  return zc::mv(ZC_ASSERT_NONNULL(encoded));
}

zc::Maybe<CapabilityFailureContract<MaterializeModuleSkeletonDescriptor,
                                    SourceRejection<diagnostics::DiagnosticFact>>::Sequence>
CapabilityFailureContract<
    MaterializeModuleSkeletonDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  auto facts = binder::decodeStableBindingDiagnosticFacts(bytes);
  if (facts == zc::none) { return zc::none; }
  return Sequence(zc::mv(ZC_ASSERT_NONNULL(facts)));
}

CapabilityRejectionCheck CapabilityFailureContract<MaterializeModuleSkeletonDescriptor,
                                                   SourceRejection<diagnostics::DiagnosticFact>>::
    verify(CapabilityQueryContext<MaterializeModuleSkeletonDescriptor>& context,
           const MaterializeModuleSkeletonDescriptor::Key& key, const Sequence& diagnostics) {
  auto graph = context.getCapability<driver::module_graph_query::MaterializeModuleGraph>(
      key.contextRoots().clone());
  if (graph.isSourceRejected()) {
    auto actual = encode(graph.diagnostics());
    auto expected = encode(diagnostics);
    return actual.asPtr() == expected.asPtr() ? CapabilityRejectionCheck::Verified
                                              : CapabilityRejectionCheck::Rejected;
  }
  auto bound = context.get<binder::BindModuleSkeleton>(key.module().clone());
  if (bound.isRuntimeFailure() || bound.kind() != QueryValueKind::Value) {
    return CapabilityRejectionCheck::Rejected;
  }
  const auto& result = bound.value().storage();
  const auto matches = [&](const auto& actual) {
    return actual.values() == diagnostics.values() ? CapabilityRejectionCheck::Verified
                                                   : CapabilityRejectionCheck::Rejected;
  };
  const auto matchesBinder =
      [&](const binder::CanonicalNonEmptySequence<diagnostics::DiagnosticFact>& actual) {
        auto actualBytes = binder::encodeStableBindingDiagnosticFacts(actual.values());
        auto expectedBytes = binder::encodeStableBindingDiagnosticFacts(diagnostics.values());
        return actualBytes != zc::none && expectedBytes != zc::none &&
                       ZC_ASSERT_NONNULL(actualBytes).asPtr() ==
                           ZC_ASSERT_NONNULL(expectedBytes).asPtr()
                   ? CapabilityRejectionCheck::Verified
                   : CapabilityRejectionCheck::Rejected;
      };
  if (result.is<binder::BinderSourceRejected>()) {
    return matchesBinder(result.get<binder::BinderSourceRejected>().diagnostics);
  }
  if (!result.is<binder::BinderQueryValue<binder::BoundModuleSkeleton>>()) {
    return CapabilityRejectionCheck::Rejected;
  }
  auto selected = context.get<driver::module_graph_query::SelectedModuleSource>(key.module());
  if (selected.isRuntimeFailure() || selected.kind() != QueryValueKind::Value) {
    return CapabilityRejectionCheck::Rejected;
  }
  auto moduleKey =
      driver::incremental_binding_query::StableModuleQueryKey::fromVerified(key.module());
  if (moduleKey == zc::none) { return CapabilityRejectionCheck::Rejected; }
  auto provenance =
      context.getCapability<driver::incremental_binding_query::ModuleBodyProvenanceQuery>(
          zc::mv(ZC_ASSERT_NONNULL(moduleKey)));
  return provenance.isSourceRejected() ? matches(provenance.diagnostics())
                                       : CapabilityRejectionCheck::Rejected;
}

zc::Array<uint8_t> CapabilityFailureContract<
    MaterializeModuleSkeletonDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::encode(const binder::BinderKeyFailure& failure) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::encode(failure);
}

zc::Maybe<binder::BinderKeyFailure> CapabilityFailureContract<
    MaterializeModuleSkeletonDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::decode(bytes);
}

CapabilityRejectionCheck CapabilityFailureContract<MaterializeModuleSkeletonDescriptor,
                                                   KeyRejection<binder::BinderKeyFailure>>::
    verify(CapabilityQueryContext<MaterializeModuleSkeletonDescriptor>& context,
           const MaterializeModuleSkeletonDescriptor::Key& key,
           const binder::BinderKeyFailure& failure) {
  auto selected = context.get<driver::module_graph_query::SelectedModuleSource>(key.module());
  if (selected.isRuntimeFailure() &&
      selected.runtimeFailure() != QueryRuntimeFailure::MissingInput) {
    return CapabilityRejectionCheck::Rejected;
  }
  if ((selected.isRuntimeFailure() &&
       selected.runtimeFailure() == QueryRuntimeFailure::MissingInput) ||
      selected.kind() == QueryValueKind::Absence ||
      selected.kind() == QueryValueKind::SemanticFailure) {
    zc::Maybe<binder::LocalSyntaxPath> noPath;
    auto expected = binder::BinderKeyFailure::from(
        binder::BinderKeyFailureKind::MissingSelectedModuleSource,
        binder::BinderQueryOwner::module(key.module().clone()), zc::mv(noPath));
    return expected != zc::none && ZC_ASSERT_NONNULL(expected) == failure
               ? CapabilityRejectionCheck::Verified
               : CapabilityRejectionCheck::Rejected;
  }
  if (selected.kind() != QueryValueKind::Value) { return CapabilityRejectionCheck::Rejected; }

  auto graph = context.getCapability<driver::module_graph_query::MaterializeModuleGraph>(
      key.contextRoots().clone());
  if (graph.isKeyRejected()) {
    return graph.keyFailure() == failure ? CapabilityRejectionCheck::Verified
                                         : CapabilityRejectionCheck::Rejected;
  }
  auto bound = context.get<binder::BindModuleSkeleton>(key.module().clone());
  if (bound.isRuntimeFailure() || bound.kind() != QueryValueKind::Value) {
    return CapabilityRejectionCheck::Rejected;
  }
  const auto& result = bound.value().storage();
  if (result.is<binder::BinderKeyRejected>()) {
    return result.get<binder::BinderKeyRejected>().failure == failure
               ? CapabilityRejectionCheck::Verified
               : CapabilityRejectionCheck::Rejected;
  }
  if (!result.is<binder::BinderQueryValue<binder::BoundModuleSkeleton>>()) {
    return CapabilityRejectionCheck::Rejected;
  }
  auto moduleKey =
      driver::incremental_binding_query::StableModuleQueryKey::fromVerified(key.module());
  if (moduleKey == zc::none) { return CapabilityRejectionCheck::Rejected; }
  auto provenance =
      context.getCapability<driver::incremental_binding_query::ModuleBodyProvenanceQuery>(
          zc::mv(ZC_ASSERT_NONNULL(moduleKey)));
  return provenance.isKeyRejected() && provenance.keyFailure() == failure
             ? CapabilityRejectionCheck::Verified
             : CapabilityRejectionCheck::Rejected;
}

}  // namespace zomlang::compiler::query
