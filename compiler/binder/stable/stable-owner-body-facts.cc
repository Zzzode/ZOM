// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/stable/stable-binding-facts-internal.h"
#include "compiler/binder/stable/stable-binding-facts.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::binder {

using stable_binding_detail::inClosedRange;
using stable_binding_detail::moduleOf;
using stable_binding_detail::sameModule;
using stable_binding_detail::StableFactIndex;

namespace {

bool isOwnedBodyScope(const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& scope) {
  if (!scope.value().is<StableBodyScope>()) { return false; }
  return scope.value().get<StableBodyScope>().owner == owner;
}

bool isOwnedBodyParent(const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& parent) {
  if (!sameModule(owner.module(), moduleOf(parent))) { return false; }
  if (parent.value().is<StableBodyScope>()) {
    return parent.value().get<StableBodyScope>().owner == owner;
  }
  if (owner.owner().kind() == StableBodyOwnerKind::Module) {
    return parent.value().is<StableModuleScope>();
  }
  if (!parent.value().is<StableDefinitionScope>()) { return false; }
  ZC_IF_SOME(definition, owner.owner().definitionKey()) {
    return parent.value().get<StableDefinitionScope>().definition.definition() == definition;
  }
  ZC_UNREACHABLE
}

bool isOwnedBodyNodeScope(const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& scope) {
  return isOwnedBodyScope(owner, scope) ||
         (!scope.value().is<StableBodyScope>() && isOwnedBodyParent(owner, scope));
}

bool isOwnedBodyTarget(const StableOwnerBodyQueryKey& owner, const StableBindingTargetKey& target) {
  if (target.value().is<StableOwnerLocalBindingTarget>()) {
    return target.value().get<StableOwnerLocalBindingTarget>().owner == owner;
  }
  if (target.value().is<StableAnonymousOwnerBindingTarget>()) {
    return target.value().get<StableAnonymousOwnerBindingTarget>().owner == owner;
  }
  return true;
}

}  // namespace

struct StableBodyScopeFact::Impl final {
  StableOwnerBodyQueryKey owner;
  StableScopeOwnerKey scope;
  StableScopeOwnerKey parent;
  ScopeKind kind;
};

StableBodyScopeFact::~StableBodyScopeFact() noexcept(false) = default;
StableBodyScopeFact::StableBodyScopeFact(StableBodyScopeFact&&) noexcept = default;
StableBodyScopeFact& StableBodyScopeFact::operator=(StableBodyScopeFact&&) noexcept = default;
StableBodyScopeFact::StableBodyScopeFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableBodyScopeFact> StableBodyScopeFact::from(StableOwnerBodyQueryKey&& owner,
                                                         StableScopeOwnerKey&& scope,
                                                         StableScopeOwnerKey&& parent,
                                                         ScopeKind kind) {
  if (!isStableBindingValue(kind) || kind == ScopeKind::Module || !isOwnedBodyScope(owner, scope) ||
      !isOwnedBodyParent(owner, parent) || scope == parent) {
    return zc::none;
  }
  return StableBodyScopeFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(scope), zc::mv(parent), kind}));
}

StableBodyScopeFact StableBodyScopeFact::clone() const {
  return StableBodyScopeFact(zc::heap<Impl>(
      Impl{impl->owner.clone(), impl->scope.clone(), impl->parent.clone(), impl->kind}));
}
const StableOwnerBodyQueryKey& StableBodyScopeFact::owner() const noexcept { return impl->owner; }
const StableScopeOwnerKey& StableBodyScopeFact::scope() const noexcept { return impl->scope; }
const StableScopeOwnerKey& StableBodyScopeFact::parent() const noexcept { return impl->parent; }
ScopeKind StableBodyScopeFact::kind() const noexcept { return impl->kind; }
bool StableBodyScopeFact::operator==(const StableBodyScopeFact& other) const {
  return impl->owner == other.impl->owner && impl->scope == other.impl->scope &&
         impl->parent == other.impl->parent && impl->kind == other.impl->kind;
}

struct StableBodyNodeScopeFact::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath nodePath;
  StableScopeOwnerKey scope;
};

StableBodyNodeScopeFact::~StableBodyNodeScopeFact() noexcept(false) = default;
StableBodyNodeScopeFact::StableBodyNodeScopeFact(StableBodyNodeScopeFact&&) noexcept = default;
StableBodyNodeScopeFact& StableBodyNodeScopeFact::operator=(StableBodyNodeScopeFact&&) noexcept =
    default;
StableBodyNodeScopeFact::StableBodyNodeScopeFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableBodyNodeScopeFact> StableBodyNodeScopeFact::from(StableOwnerBodyQueryKey&& owner,
                                                                 LocalSyntaxPath&& nodePath,
                                                                 StableScopeOwnerKey&& scope) {
  if (!isOwnedBodyNodeScope(owner, scope)) { return zc::none; }
  return StableBodyNodeScopeFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(nodePath), zc::mv(scope)}));
}

StableBodyNodeScopeFact StableBodyNodeScopeFact::clone() const {
  return StableBodyNodeScopeFact(
      zc::heap<Impl>(Impl{impl->owner.clone(), impl->nodePath.clone(), impl->scope.clone()}));
}
const StableOwnerBodyQueryKey& StableBodyNodeScopeFact::owner() const noexcept {
  return impl->owner;
}
const LocalSyntaxPath& StableBodyNodeScopeFact::nodePath() const noexcept { return impl->nodePath; }
const StableScopeOwnerKey& StableBodyNodeScopeFact::scope() const noexcept { return impl->scope; }
bool StableBodyNodeScopeFact::operator==(const StableBodyNodeScopeFact& other) const {
  return impl->owner == other.impl->owner && impl->nodePath == other.impl->nodePath &&
         impl->scope == other.impl->scope;
}

struct StableOwnerLocalBindingFact::Impl final {
  StableOwnerBodyQueryKey owner;
  OwnerLocalBindingKey key;
  OwnerLocalBindingKind kind;
  identity::DeclaredDefinitionName name;
  Namespace nameSpace;
  StableScopeOwnerKey declaringScope;
  DefinitionActivation activation;
};

StableOwnerLocalBindingFact::~StableOwnerLocalBindingFact() noexcept(false) = default;
StableOwnerLocalBindingFact::StableOwnerLocalBindingFact(StableOwnerLocalBindingFact&&) noexcept =
    default;
StableOwnerLocalBindingFact& StableOwnerLocalBindingFact::operator=(
    StableOwnerLocalBindingFact&&) noexcept = default;
StableOwnerLocalBindingFact::StableOwnerLocalBindingFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableOwnerLocalBindingFact> StableOwnerLocalBindingFact::from(
    StableOwnerBodyQueryKey&& owner, OwnerLocalBindingKey&& key, OwnerLocalBindingKind kind,
    identity::DeclaredDefinitionName&& name, Namespace nameSpace,
    StableScopeOwnerKey&& declaringScope, DefinitionActivation activation) {
  if (owner.owner() != key.owner() || kind != key.kind() || name != key.name() ||
      static_cast<uint8_t>(nameSpace) != static_cast<uint8_t>(key.nameSpace()) ||
      !isOwnedBodyNodeScope(owner, declaringScope) ||
      !inClosedRange(activation, DefinitionActivation::GenericList,
                     DefinitionActivation::LoopPattern)) {
    return zc::none;
  }
  return StableOwnerLocalBindingFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(key), kind, zc::mv(name), nameSpace,
                          zc::mv(declaringScope), activation}));
}

StableOwnerLocalBindingFact StableOwnerLocalBindingFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->owner.clone(), impl->key.clone(), impl->kind,
                                impl->name.clone(), impl->nameSpace, impl->declaringScope.clone(),
                                impl->activation));
}
const StableOwnerBodyQueryKey& StableOwnerLocalBindingFact::owner() const noexcept {
  return impl->owner;
}
const OwnerLocalBindingKey& StableOwnerLocalBindingFact::key() const noexcept { return impl->key; }
OwnerLocalBindingKind StableOwnerLocalBindingFact::kind() const noexcept { return impl->kind; }
const identity::DeclaredDefinitionName& StableOwnerLocalBindingFact::name() const noexcept {
  return impl->name;
}
Namespace StableOwnerLocalBindingFact::nameSpace() const noexcept { return impl->nameSpace; }
const StableScopeOwnerKey& StableOwnerLocalBindingFact::declaringScope() const noexcept {
  return impl->declaringScope;
}
DefinitionActivation StableOwnerLocalBindingFact::activation() const noexcept {
  return impl->activation;
}
bool StableOwnerLocalBindingFact::operator==(const StableOwnerLocalBindingFact& other) const {
  return impl->owner == other.impl->owner && impl->key == other.impl->key &&
         impl->kind == other.impl->kind && impl->name == other.impl->name &&
         impl->nameSpace == other.impl->nameSpace &&
         impl->declaringScope == other.impl->declaringScope &&
         impl->activation == other.impl->activation;
}

struct StableResolutionFact::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath usePath;
  Namespace nameSpace;
  StableBindingTargetKey binding;
  StableBindingTargetKey canonicalTarget;
  BindingOrigin origin;
};

StableResolutionFact::~StableResolutionFact() noexcept(false) = default;
StableResolutionFact::StableResolutionFact(StableResolutionFact&&) noexcept = default;
StableResolutionFact& StableResolutionFact::operator=(StableResolutionFact&&) noexcept = default;
StableResolutionFact::StableResolutionFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableResolutionFact> StableResolutionFact::from(StableOwnerBodyQueryKey&& owner,
                                                           LocalSyntaxPath&& usePath,
                                                           Namespace nameSpace,
                                                           StableBindingTargetKey&& binding,
                                                           StableBindingTargetKey&& canonicalTarget,
                                                           BindingOrigin origin) {
  if (!inClosedRange(nameSpace, Namespace::Value, Namespace::Attribute) ||
      !inClosedRange(origin, BindingOrigin::LocalDeclaration, BindingOrigin::Prelude) ||
      !isOwnedBodyTarget(owner, binding) || !isOwnedBodyTarget(owner, canonicalTarget)) {
    return zc::none;
  }
  return StableResolutionFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(usePath), nameSpace, zc::mv(binding),
                          zc::mv(canonicalTarget), origin}));
}

StableResolutionFact StableResolutionFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->owner.clone(), impl->usePath.clone(), impl->nameSpace,
                                impl->binding.clone(), impl->canonicalTarget.clone(),
                                impl->origin));
}
const StableOwnerBodyQueryKey& StableResolutionFact::owner() const noexcept { return impl->owner; }
const LocalSyntaxPath& StableResolutionFact::usePath() const noexcept { return impl->usePath; }
Namespace StableResolutionFact::nameSpace() const noexcept { return impl->nameSpace; }
const StableBindingTargetKey& StableResolutionFact::binding() const noexcept {
  return impl->binding;
}
const StableBindingTargetKey& StableResolutionFact::canonicalTarget() const noexcept {
  return impl->canonicalTarget;
}
BindingOrigin StableResolutionFact::origin() const noexcept { return impl->origin; }
bool StableResolutionFact::operator==(const StableResolutionFact& other) const {
  return impl->owner == other.impl->owner && impl->usePath == other.impl->usePath &&
         impl->nameSpace == other.impl->nameSpace && impl->binding == other.impl->binding &&
         impl->canonicalTarget == other.impl->canonicalTarget && impl->origin == other.impl->origin;
}

struct StableDeferredMemberFact::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath usePath;
  LocalSyntaxPath basePath;
  MemberAccessKind accessKind;
  identity::DeclaredDefinitionName member;
  CanonicalNonEmptySequence<Namespace> expectedNamespaces;
  CanonicalSequence<LocalSyntaxPath> genericArgumentPaths;
};

StableDeferredMemberFact::~StableDeferredMemberFact() noexcept(false) = default;
StableDeferredMemberFact::StableDeferredMemberFact(StableDeferredMemberFact&&) noexcept = default;
StableDeferredMemberFact& StableDeferredMemberFact::operator=(StableDeferredMemberFact&&) noexcept =
    default;
StableDeferredMemberFact::StableDeferredMemberFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableDeferredMemberFact> StableDeferredMemberFact::from(
    StableOwnerBodyQueryKey&& owner, LocalSyntaxPath&& usePath, LocalSyntaxPath&& basePath,
    MemberAccessKind accessKind, identity::DeclaredDefinitionName&& member,
    CanonicalNonEmptySequence<Namespace>&& expectedNamespaces,
    CanonicalSequence<LocalSyntaxPath>&& genericArgumentPaths) {
  if (!inClosedRange(accessKind, MemberAccessKind::Dot, MemberAccessKind::Qualified) ||
      usePath == basePath) {
    return zc::none;
  }
  for (const auto& path : genericArgumentPaths.values()) {
    if (path == usePath || path == basePath) { return zc::none; }
  }
  return StableDeferredMemberFact(zc::heap<Impl>(
      Impl{zc::mv(owner), zc::mv(usePath), zc::mv(basePath), accessKind, zc::mv(member),
           zc::mv(expectedNamespaces), zc::mv(genericArgumentPaths)}));
}

StableDeferredMemberFact StableDeferredMemberFact::clone() const {
  return ZC_ASSERT_NONNULL(from(
      impl->owner.clone(), impl->usePath.clone(), impl->basePath.clone(), impl->accessKind,
      impl->member.clone(), impl->expectedNamespaces.clone(), impl->genericArgumentPaths.clone()));
}
const StableOwnerBodyQueryKey& StableDeferredMemberFact::owner() const noexcept {
  return impl->owner;
}
const LocalSyntaxPath& StableDeferredMemberFact::usePath() const noexcept { return impl->usePath; }
const LocalSyntaxPath& StableDeferredMemberFact::basePath() const noexcept {
  return impl->basePath;
}
MemberAccessKind StableDeferredMemberFact::accessKind() const noexcept { return impl->accessKind; }
const identity::DeclaredDefinitionName& StableDeferredMemberFact::member() const noexcept {
  return impl->member;
}
const CanonicalNonEmptySequence<Namespace>& StableDeferredMemberFact::expectedNamespaces()
    const noexcept {
  return impl->expectedNamespaces;
}
const CanonicalSequence<LocalSyntaxPath>& StableDeferredMemberFact::genericArgumentPaths()
    const noexcept {
  return impl->genericArgumentPaths;
}
bool StableDeferredMemberFact::operator==(const StableDeferredMemberFact& other) const {
  return impl->owner == other.impl->owner && impl->usePath == other.impl->usePath &&
         impl->basePath == other.impl->basePath && impl->accessKind == other.impl->accessKind &&
         impl->member == other.impl->member &&
         impl->expectedNamespaces == other.impl->expectedNamespaces &&
         impl->genericArgumentPaths == other.impl->genericArgumentPaths;
}

struct StableSelfOwner::Impl final {
  StableSelfOwnerValue value;
};

StableSelfOwner::~StableSelfOwner() noexcept(false) = default;
StableSelfOwner::StableSelfOwner(StableSelfOwner&&) noexcept = default;
StableSelfOwner& StableSelfOwner::operator=(StableSelfOwner&&) noexcept = default;
StableSelfOwner::StableSelfOwner(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

StableSelfOwner StableSelfOwner::nominal(StableDefinitionQueryKey&& definition) {
  return StableSelfOwner(
      zc::heap<Impl>(Impl{StableSelfOwnerValue(StableNominalSelfOwner{zc::mv(definition)})}));
}
StableSelfOwner StableSelfOwner::interface(StableDefinitionQueryKey&& definition) {
  return StableSelfOwner(
      zc::heap<Impl>(Impl{StableSelfOwnerValue(StableInterfaceSelfOwner{zc::mv(definition)})}));
}
StableSelfOwner StableSelfOwner::implementationOccurrence(
    StableImplementationOccurrenceQueryKey&& occurrence) {
  return StableSelfOwner(zc::heap<Impl>(
      Impl{StableSelfOwnerValue(StableImplementationOccurrenceSelfOwner{zc::mv(occurrence)})}));
}
StableSelfOwner StableSelfOwner::clone() const {
  if (impl->value.is<StableNominalSelfOwner>()) {
    return nominal(impl->value.get<StableNominalSelfOwner>().definition.clone());
  }
  if (impl->value.is<StableInterfaceSelfOwner>()) {
    return interface(impl->value.get<StableInterfaceSelfOwner>().definition.clone());
  }
  return implementationOccurrence(
      impl->value.get<StableImplementationOccurrenceSelfOwner>().occurrence.clone());
}
const StableSelfOwnerValue& StableSelfOwner::value() const noexcept { return impl->value; }
bool StableSelfOwner::operator==(const StableSelfOwner& other) const {
  if (impl->value.is<StableNominalSelfOwner>()) {
    return other.impl->value.is<StableNominalSelfOwner>() &&
           impl->value.get<StableNominalSelfOwner>().definition ==
               other.impl->value.get<StableNominalSelfOwner>().definition;
  }
  if (impl->value.is<StableInterfaceSelfOwner>()) {
    return other.impl->value.is<StableInterfaceSelfOwner>() &&
           impl->value.get<StableInterfaceSelfOwner>().definition ==
               other.impl->value.get<StableInterfaceSelfOwner>().definition;
  }
  return other.impl->value.is<StableImplementationOccurrenceSelfOwner>() &&
         impl->value.get<StableImplementationOccurrenceSelfOwner>().occurrence ==
             other.impl->value.get<StableImplementationOccurrenceSelfOwner>().occurrence;
}

namespace {

const identity::ModuleKey& moduleOf(const StableSelfOwner& owner) {
  if (owner.value().is<StableNominalSelfOwner>()) {
    return owner.value().get<StableNominalSelfOwner>().definition.module();
  }
  if (owner.value().is<StableInterfaceSelfOwner>()) {
    return owner.value().get<StableInterfaceSelfOwner>().definition.module();
  }
  return owner.value().get<StableImplementationOccurrenceSelfOwner>().occurrence.module();
}

}  // namespace

struct StableSelfTypeFact::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath syntaxPath;
  StableSelfOwner selfOwner;
};

StableSelfTypeFact::~StableSelfTypeFact() noexcept(false) = default;
StableSelfTypeFact::StableSelfTypeFact(StableSelfTypeFact&&) noexcept = default;
StableSelfTypeFact& StableSelfTypeFact::operator=(StableSelfTypeFact&&) noexcept = default;
StableSelfTypeFact::StableSelfTypeFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
zc::Maybe<StableSelfTypeFact> StableSelfTypeFact::from(StableOwnerBodyQueryKey&& owner,
                                                       LocalSyntaxPath&& syntaxPath,
                                                       StableSelfOwner&& selfOwner) {
  if (!sameModule(owner.module(), moduleOf(selfOwner))) { return zc::none; }
  return StableSelfTypeFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(syntaxPath), zc::mv(selfOwner)}));
}
StableSelfTypeFact StableSelfTypeFact::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->owner.clone(), impl->syntaxPath.clone(), impl->selfOwner.clone()));
}
const StableOwnerBodyQueryKey& StableSelfTypeFact::owner() const noexcept { return impl->owner; }
const LocalSyntaxPath& StableSelfTypeFact::syntaxPath() const noexcept { return impl->syntaxPath; }
const StableSelfOwner& StableSelfTypeFact::selfOwner() const noexcept { return impl->selfOwner; }
bool StableSelfTypeFact::operator==(const StableSelfTypeFact& other) const {
  return impl->owner == other.impl->owner && impl->syntaxPath == other.impl->syntaxPath &&
         impl->selfOwner == other.impl->selfOwner;
}

struct StableThisBindingFact::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath expressionPath;
  StableCallableParameterQueryKey receiver;
};

StableThisBindingFact::~StableThisBindingFact() noexcept(false) = default;
StableThisBindingFact::StableThisBindingFact(StableThisBindingFact&&) noexcept = default;
StableThisBindingFact& StableThisBindingFact::operator=(StableThisBindingFact&&) noexcept = default;
StableThisBindingFact::StableThisBindingFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
zc::Maybe<StableThisBindingFact> StableThisBindingFact::from(
    StableOwnerBodyQueryKey&& owner, LocalSyntaxPath&& expressionPath,
    StableCallableParameterQueryKey&& receiver) {
  if (!sameModule(owner.module(), receiver.module())) { return zc::none; }
  return StableThisBindingFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(expressionPath), zc::mv(receiver)}));
}
StableThisBindingFact StableThisBindingFact::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->owner.clone(), impl->expressionPath.clone(), impl->receiver.clone()));
}
const StableOwnerBodyQueryKey& StableThisBindingFact::owner() const noexcept { return impl->owner; }
const LocalSyntaxPath& StableThisBindingFact::expressionPath() const noexcept {
  return impl->expressionPath;
}
const StableCallableParameterQueryKey& StableThisBindingFact::receiver() const noexcept {
  return impl->receiver;
}
bool StableThisBindingFact::operator==(const StableThisBindingFact& other) const {
  return impl->owner == other.impl->owner && impl->expressionPath == other.impl->expressionPath &&
         impl->receiver == other.impl->receiver;
}

struct StableShadowTargetFact::Impl final {
  StableOwnerBodyQueryKey owner;
  StableBindingTargetKey binding;
  StableBindingTargetKey shadowed;
};

StableShadowTargetFact::~StableShadowTargetFact() noexcept(false) = default;
StableShadowTargetFact::StableShadowTargetFact(StableShadowTargetFact&&) noexcept = default;
StableShadowTargetFact& StableShadowTargetFact::operator=(StableShadowTargetFact&&) noexcept =
    default;
StableShadowTargetFact::StableShadowTargetFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
zc::Maybe<StableShadowTargetFact> StableShadowTargetFact::from(StableOwnerBodyQueryKey&& owner,
                                                               StableBindingTargetKey&& binding,
                                                               StableBindingTargetKey&& shadowed) {
  if (!isOwnedBodyTarget(owner, binding) || !isOwnedBodyTarget(owner, shadowed) ||
      binding == shadowed) {
    return zc::none;
  }
  return StableShadowTargetFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(binding), zc::mv(shadowed)}));
}
StableShadowTargetFact StableShadowTargetFact::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->owner.clone(), impl->binding.clone(), impl->shadowed.clone()));
}
const StableOwnerBodyQueryKey& StableShadowTargetFact::owner() const noexcept {
  return impl->owner;
}
const StableBindingTargetKey& StableShadowTargetFact::binding() const noexcept {
  return impl->binding;
}
const StableBindingTargetKey& StableShadowTargetFact::shadowed() const noexcept {
  return impl->shadowed;
}
bool StableShadowTargetFact::operator==(const StableShadowTargetFact& other) const {
  return impl->owner == other.impl->owner && impl->binding == other.impl->binding &&
         impl->shadowed == other.impl->shadowed;
}

struct StableLabelKey::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath declarationPath;
};

StableLabelKey::~StableLabelKey() noexcept(false) = default;
StableLabelKey::StableLabelKey(StableLabelKey&&) noexcept = default;
StableLabelKey& StableLabelKey::operator=(StableLabelKey&&) noexcept = default;
StableLabelKey::StableLabelKey(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
StableLabelKey StableLabelKey::from(StableOwnerBodyQueryKey&& owner,
                                    LocalSyntaxPath&& declarationPath) {
  return StableLabelKey(zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(declarationPath)}));
}
StableLabelKey StableLabelKey::clone() const {
  return from(impl->owner.clone(), impl->declarationPath.clone());
}
const StableOwnerBodyQueryKey& StableLabelKey::owner() const noexcept { return impl->owner; }
const LocalSyntaxPath& StableLabelKey::declarationPath() const noexcept {
  return impl->declarationPath;
}
bool StableLabelKey::operator==(const StableLabelKey& other) const {
  return impl->owner == other.impl->owner && impl->declarationPath == other.impl->declarationPath;
}

struct StableLabelTarget::Impl final {
  StableLabelTargetValue value;
};

StableLabelTarget::~StableLabelTarget() noexcept(false) = default;
StableLabelTarget::StableLabelTarget(StableLabelTarget&&) noexcept = default;
StableLabelTarget& StableLabelTarget::operator=(StableLabelTarget&&) noexcept = default;
StableLabelTarget::StableLabelTarget(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
StableLabelTarget StableLabelTarget::block(StableScopeOwnerKey&& scope) {
  return StableLabelTarget(
      zc::heap<Impl>(Impl{StableLabelTargetValue(StableBlockLabelTarget{zc::mv(scope)})}));
}
StableLabelTarget StableLabelTarget::loop(StableScopeOwnerKey&& scope) {
  return StableLabelTarget(
      zc::heap<Impl>(Impl{StableLabelTargetValue(StableLoopLabelTarget{zc::mv(scope)})}));
}
StableLabelTarget StableLabelTarget::clone() const {
  return impl->value.is<StableBlockLabelTarget>()
             ? block(impl->value.get<StableBlockLabelTarget>().scope.clone())
             : loop(impl->value.get<StableLoopLabelTarget>().scope.clone());
}
const StableLabelTargetValue& StableLabelTarget::value() const noexcept { return impl->value; }
const StableScopeOwnerKey& StableLabelTarget::scope() const noexcept {
  if (impl->value.is<StableBlockLabelTarget>()) {
    return impl->value.get<StableBlockLabelTarget>().scope;
  }
  return impl->value.get<StableLoopLabelTarget>().scope;
}
bool StableLabelTarget::operator==(const StableLabelTarget& other) const {
  if (impl->value.is<StableBlockLabelTarget>()) {
    return other.impl->value.is<StableBlockLabelTarget>() &&
           impl->value.get<StableBlockLabelTarget>().scope ==
               other.impl->value.get<StableBlockLabelTarget>().scope;
  }
  return other.impl->value.is<StableLoopLabelTarget>() &&
         impl->value.get<StableLoopLabelTarget>().scope ==
             other.impl->value.get<StableLoopLabelTarget>().scope;
}

struct StableLabelFact::Impl final {
  StableLabelKey key;
  identity::DeclaredDefinitionName name;
  LocalSyntaxPath statementPath;
  StableLabelTarget target;
};

StableLabelFact::~StableLabelFact() noexcept(false) = default;
StableLabelFact::StableLabelFact(StableLabelFact&&) noexcept = default;
StableLabelFact& StableLabelFact::operator=(StableLabelFact&&) noexcept = default;
StableLabelFact::StableLabelFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
zc::Maybe<StableLabelFact> StableLabelFact::from(StableLabelKey&& key,
                                                 identity::DeclaredDefinitionName&& name,
                                                 LocalSyntaxPath&& statementPath,
                                                 StableLabelTarget&& target) {
  const auto& scope = target.scope();
  if (!isOwnedBodyScope(key.owner(), scope) ||
      scope.value().get<StableBodyScope>().path != statementPath ||
      key.declarationPath() == statementPath) {
    return zc::none;
  }
  return StableLabelFact(
      zc::heap<Impl>(Impl{zc::mv(key), zc::mv(name), zc::mv(statementPath), zc::mv(target)}));
}
StableLabelFact StableLabelFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->key.clone(), impl->name.clone(), impl->statementPath.clone(),
                                impl->target.clone()));
}
const StableLabelKey& StableLabelFact::key() const noexcept { return impl->key; }
const identity::DeclaredDefinitionName& StableLabelFact::name() const noexcept {
  return impl->name;
}
const LocalSyntaxPath& StableLabelFact::statementPath() const noexcept {
  return impl->statementPath;
}
const StableLabelTarget& StableLabelFact::target() const noexcept { return impl->target; }
bool StableLabelFact::operator==(const StableLabelFact& other) const {
  return impl->key == other.impl->key && impl->name == other.impl->name &&
         impl->statementPath == other.impl->statementPath && impl->target == other.impl->target;
}

struct StableControlTarget::Impl final {
  StableControlTargetValue value;
};

StableControlTarget::~StableControlTarget() noexcept(false) = default;
StableControlTarget::StableControlTarget(StableControlTarget&&) noexcept = default;
StableControlTarget& StableControlTarget::operator=(StableControlTarget&&) noexcept = default;
StableControlTarget::StableControlTarget(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
StableControlTarget StableControlTarget::explicitLabel(StableLabelKey&& label) {
  return StableControlTarget(zc::heap<Impl>(
      Impl{StableControlTargetValue(StableExplicitLabelControlTarget{zc::mv(label)})}));
}
StableControlTarget StableControlTarget::loop(StableScopeOwnerKey&& scope) {
  return StableControlTarget(
      zc::heap<Impl>(Impl{StableControlTargetValue(StableLoopControlTarget{zc::mv(scope)})}));
}
StableControlTarget StableControlTarget::match(StableScopeOwnerKey&& scope) {
  return StableControlTarget(
      zc::heap<Impl>(Impl{StableControlTargetValue(StableMatchControlTarget{zc::mv(scope)})}));
}
StableControlTarget StableControlTarget::clone() const {
  if (impl->value.is<StableExplicitLabelControlTarget>()) {
    return explicitLabel(impl->value.get<StableExplicitLabelControlTarget>().label.clone());
  }
  if (impl->value.is<StableLoopControlTarget>()) {
    return loop(impl->value.get<StableLoopControlTarget>().scope.clone());
  }
  return match(impl->value.get<StableMatchControlTarget>().scope.clone());
}
const StableControlTargetValue& StableControlTarget::value() const noexcept { return impl->value; }
bool StableControlTarget::operator==(const StableControlTarget& other) const {
  if (impl->value.is<StableExplicitLabelControlTarget>()) {
    return other.impl->value.is<StableExplicitLabelControlTarget>() &&
           impl->value.get<StableExplicitLabelControlTarget>().label ==
               other.impl->value.get<StableExplicitLabelControlTarget>().label;
  }
  if (impl->value.is<StableLoopControlTarget>()) {
    return other.impl->value.is<StableLoopControlTarget>() &&
           impl->value.get<StableLoopControlTarget>().scope ==
               other.impl->value.get<StableLoopControlTarget>().scope;
  }
  return other.impl->value.is<StableMatchControlTarget>() &&
         impl->value.get<StableMatchControlTarget>().scope ==
             other.impl->value.get<StableMatchControlTarget>().scope;
}

struct StableControlTransferFact::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath transferPath;
  ControlTransferKind kind;
  StableControlTarget target;
};

StableControlTransferFact::~StableControlTransferFact() noexcept(false) = default;
StableControlTransferFact::StableControlTransferFact(StableControlTransferFact&&) noexcept =
    default;
StableControlTransferFact& StableControlTransferFact::operator=(
    StableControlTransferFact&&) noexcept = default;
StableControlTransferFact::StableControlTransferFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
zc::Maybe<StableControlTransferFact> StableControlTransferFact::from(
    StableOwnerBodyQueryKey&& owner, LocalSyntaxPath&& transferPath, ControlTransferKind kind,
    StableControlTarget&& target) {
  if (!isStableBindingValue(kind) ||
      (kind == ControlTransferKind::Continue && target.value().is<StableMatchControlTarget>())) {
    return zc::none;
  }
  if (target.value().is<StableExplicitLabelControlTarget>()) {
    const auto& label = target.value().get<StableExplicitLabelControlTarget>().label;
    if (label.owner() != owner || label.declarationPath() == transferPath) { return zc::none; }
  } else {
    const auto& scope = target.value().is<StableLoopControlTarget>()
                            ? target.value().get<StableLoopControlTarget>().scope
                            : target.value().get<StableMatchControlTarget>().scope;
    if (!isOwnedBodyScope(owner, scope) ||
        scope.value().get<StableBodyScope>().path == transferPath) {
      return zc::none;
    }
  }
  return StableControlTransferFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(transferPath), kind, zc::mv(target)}));
}
StableControlTransferFact StableControlTransferFact::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->owner.clone(), impl->transferPath.clone(), impl->kind, impl->target.clone()));
}
const StableOwnerBodyQueryKey& StableControlTransferFact::owner() const noexcept {
  return impl->owner;
}
const LocalSyntaxPath& StableControlTransferFact::transferPath() const noexcept {
  return impl->transferPath;
}
ControlTransferKind StableControlTransferFact::kind() const noexcept { return impl->kind; }
const StableControlTarget& StableControlTransferFact::target() const noexcept {
  return impl->target;
}
bool StableControlTransferFact::operator==(const StableControlTransferFact& other) const {
  return impl->owner == other.impl->owner && impl->transferPath == other.impl->transferPath &&
         impl->kind == other.impl->kind && impl->target == other.impl->target;
}

struct StableClosureFact::Impl final {
  StableOwnerBodyQueryKey owner;
  AnonymousOwnerLocalKey closure;
  StableScopeOwnerKey scope;
};

StableClosureFact::~StableClosureFact() noexcept(false) = default;
StableClosureFact::StableClosureFact(StableClosureFact&&) noexcept = default;
StableClosureFact& StableClosureFact::operator=(StableClosureFact&&) noexcept = default;
StableClosureFact::StableClosureFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
zc::Maybe<StableClosureFact> StableClosureFact::from(StableOwnerBodyQueryKey&& owner,
                                                     AnonymousOwnerLocalKey&& closure,
                                                     StableScopeOwnerKey&& scope) {
  if (closure.owner() != owner.owner() || closure.role() != AnonymousOwnerLocalRole::Closure ||
      !isOwnedBodyScope(owner, scope) ||
      scope.value().get<StableBodyScope>().path != closure.path()) {
    return zc::none;
  }
  return StableClosureFact(zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(closure), zc::mv(scope)}));
}
StableClosureFact StableClosureFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->owner.clone(), impl->closure.clone(), impl->scope.clone()));
}
const StableOwnerBodyQueryKey& StableClosureFact::owner() const noexcept { return impl->owner; }
const AnonymousOwnerLocalKey& StableClosureFact::closure() const noexcept { return impl->closure; }
const StableScopeOwnerKey& StableClosureFact::scope() const noexcept { return impl->scope; }
bool StableClosureFact::operator==(const StableClosureFact& other) const {
  return impl->owner == other.impl->owner && impl->closure == other.impl->closure &&
         impl->scope == other.impl->scope;
}

struct StableClosureFreeVariable::Impl final {
  StableBindingTargetKey target;
  CanonicalNonEmptySequence<LocalSyntaxPath> referencePaths;
};

StableClosureFreeVariable::~StableClosureFreeVariable() noexcept(false) = default;
StableClosureFreeVariable::StableClosureFreeVariable(StableClosureFreeVariable&&) noexcept =
    default;
StableClosureFreeVariable& StableClosureFreeVariable::operator=(
    StableClosureFreeVariable&&) noexcept = default;
StableClosureFreeVariable::StableClosureFreeVariable(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
StableClosureFreeVariable StableClosureFreeVariable::from(
    StableBindingTargetKey&& target, CanonicalNonEmptySequence<LocalSyntaxPath>&& referencePaths) {
  return StableClosureFreeVariable(zc::heap<Impl>(Impl{zc::mv(target), zc::mv(referencePaths)}));
}
StableClosureFreeVariable StableClosureFreeVariable::clone() const {
  return from(impl->target.clone(), impl->referencePaths.clone());
}
const StableBindingTargetKey& StableClosureFreeVariable::target() const noexcept {
  return impl->target;
}
const CanonicalNonEmptySequence<LocalSyntaxPath>& StableClosureFreeVariable::referencePaths()
    const noexcept {
  return impl->referencePaths;
}
bool StableClosureFreeVariable::operator==(const StableClosureFreeVariable& other) const {
  return impl->target == other.impl->target && impl->referencePaths == other.impl->referencePaths;
}

struct StableClosureFreeVariableFact::Impl final {
  StableOwnerBodyQueryKey owner;
  AnonymousOwnerLocalKey closure;
  CanonicalSequence<StableClosureFreeVariable> variables;
};

StableClosureFreeVariableFact::~StableClosureFreeVariableFact() noexcept(false) = default;
StableClosureFreeVariableFact::StableClosureFreeVariableFact(
    StableClosureFreeVariableFact&&) noexcept = default;
StableClosureFreeVariableFact& StableClosureFreeVariableFact::operator=(
    StableClosureFreeVariableFact&&) noexcept = default;
StableClosureFreeVariableFact::StableClosureFreeVariableFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
zc::Maybe<StableClosureFreeVariableFact> StableClosureFreeVariableFact::from(
    StableOwnerBodyQueryKey&& owner, AnonymousOwnerLocalKey&& closure,
    CanonicalSequence<StableClosureFreeVariable>&& variables) {
  if (closure.owner() != owner.owner() || closure.role() != AnonymousOwnerLocalRole::Closure) {
    return zc::none;
  }
  for (const auto& variable : variables.values()) {
    if (!isOwnedBodyTarget(owner, variable.target())) { return zc::none; }
  }
  return StableClosureFreeVariableFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(closure), zc::mv(variables)}));
}
StableClosureFreeVariableFact StableClosureFreeVariableFact::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->owner.clone(), impl->closure.clone(), impl->variables.clone()));
}
const StableOwnerBodyQueryKey& StableClosureFreeVariableFact::owner() const noexcept {
  return impl->owner;
}
const AnonymousOwnerLocalKey& StableClosureFreeVariableFact::closure() const noexcept {
  return impl->closure;
}
const CanonicalSequence<StableClosureFreeVariable>& StableClosureFreeVariableFact::variables()
    const noexcept {
  return impl->variables;
}
bool StableClosureFreeVariableFact::operator==(const StableClosureFreeVariableFact& other) const {
  return impl->owner == other.impl->owner && impl->closure == other.impl->closure &&
         impl->variables == other.impl->variables;
}

struct StableExplicitCaptureBindingFact::Impl final {
  LocalSyntaxPath itemPath;
  StableBindingTargetKey target;
  StableExplicitCaptureMode mode;
};

StableExplicitCaptureBindingFact::~StableExplicitCaptureBindingFact() noexcept(false) = default;
StableExplicitCaptureBindingFact::StableExplicitCaptureBindingFact(
    StableExplicitCaptureBindingFact&&) noexcept = default;
StableExplicitCaptureBindingFact& StableExplicitCaptureBindingFact::operator=(
    StableExplicitCaptureBindingFact&&) noexcept = default;
StableExplicitCaptureBindingFact::StableExplicitCaptureBindingFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
zc::Maybe<StableExplicitCaptureBindingFact> StableExplicitCaptureBindingFact::from(
    LocalSyntaxPath&& itemPath, StableBindingTargetKey&& target, StableExplicitCaptureMode mode) {
  if (!isStableBindingValue(mode) || (mode == StableExplicitCaptureMode::This &&
                                      !target.value().is<StableCallableParameterBindingTarget>())) {
    return zc::none;
  }
  return StableExplicitCaptureBindingFact(
      zc::heap<Impl>(Impl{zc::mv(itemPath), zc::mv(target), mode}));
}
StableExplicitCaptureBindingFact StableExplicitCaptureBindingFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->itemPath.clone(), impl->target.clone(), impl->mode));
}
const LocalSyntaxPath& StableExplicitCaptureBindingFact::itemPath() const noexcept {
  return impl->itemPath;
}
const StableBindingTargetKey& StableExplicitCaptureBindingFact::target() const noexcept {
  return impl->target;
}
StableExplicitCaptureMode StableExplicitCaptureBindingFact::mode() const noexcept {
  return impl->mode;
}
bool StableExplicitCaptureBindingFact::operator==(
    const StableExplicitCaptureBindingFact& other) const {
  return impl->itemPath == other.impl->itemPath && impl->target == other.impl->target &&
         impl->mode == other.impl->mode;
}

struct StableExplicitClosureCaptureFact::Impl final {
  StableOwnerBodyQueryKey owner;
  AnonymousOwnerLocalKey closure;
  LocalSyntaxPath captureListPath;
  CanonicalSequence<StableExplicitCaptureBindingFact> captures;
};

StableExplicitClosureCaptureFact::~StableExplicitClosureCaptureFact() noexcept(false) = default;
StableExplicitClosureCaptureFact::StableExplicitClosureCaptureFact(
    StableExplicitClosureCaptureFact&&) noexcept = default;
StableExplicitClosureCaptureFact& StableExplicitClosureCaptureFact::operator=(
    StableExplicitClosureCaptureFact&&) noexcept = default;
StableExplicitClosureCaptureFact::StableExplicitClosureCaptureFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
zc::Maybe<StableExplicitClosureCaptureFact> StableExplicitClosureCaptureFact::from(
    StableOwnerBodyQueryKey&& owner, AnonymousOwnerLocalKey&& closure,
    LocalSyntaxPath&& captureListPath,
    CanonicalSequence<StableExplicitCaptureBindingFact>&& captures) {
  if (closure.owner() != owner.owner() ||
      closure.role() != AnonymousOwnerLocalRole::FunctionExpression ||
      closure.path() == captureListPath) {
    return zc::none;
  }
  for (size_t index = 0; index < captures.values().size(); ++index) {
    const auto& capture = captures.values()[index];
    if (!isOwnedBodyTarget(owner, capture.target()) || capture.itemPath() == closure.path() ||
        capture.itemPath() == captureListPath) {
      return zc::none;
    }
    for (size_t prior = 0; prior < index; ++prior) {
      if (captures.values()[prior].itemPath() == capture.itemPath()) { return zc::none; }
    }
  }
  return StableExplicitClosureCaptureFact(zc::heap<Impl>(
      Impl{zc::mv(owner), zc::mv(closure), zc::mv(captureListPath), zc::mv(captures)}));
}
StableExplicitClosureCaptureFact StableExplicitClosureCaptureFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->owner.clone(), impl->closure.clone(),
                                impl->captureListPath.clone(), impl->captures.clone()));
}
const StableOwnerBodyQueryKey& StableExplicitClosureCaptureFact::owner() const noexcept {
  return impl->owner;
}
const AnonymousOwnerLocalKey& StableExplicitClosureCaptureFact::closure() const noexcept {
  return impl->closure;
}
const LocalSyntaxPath& StableExplicitClosureCaptureFact::captureListPath() const noexcept {
  return impl->captureListPath;
}
const CanonicalSequence<StableExplicitCaptureBindingFact>&
StableExplicitClosureCaptureFact::captures() const noexcept {
  return impl->captures;
}
bool StableExplicitClosureCaptureFact::operator==(
    const StableExplicitClosureCaptureFact& other) const {
  return impl->owner == other.impl->owner && impl->closure == other.impl->closure &&
         impl->captureListPath == other.impl->captureListPath &&
         impl->captures == other.impl->captures;
}

namespace {

bool validOwnerScopeGraph(const StableOwnerBodyQueryKey& owner,
                          zc::ArrayPtr<const StableBodyScopeFact> scopes, StableFactIndex& index,
                          zc::Vector<size_t>& entries, zc::Vector<size_t>& exits,
                          zc::Vector<size_t>& callableRoots) {
  const auto sentinel = scopes.size();
  for (size_t position = 0; position < scopes.size(); ++position) {
    const auto& scope = scopes[position];
    if (scope.owner() != owner ||
        !index.add(StableBindingCodec<StableScopeOwnerKey>::encode(scope.scope()), position))
      return false;
  }
  zc::Vector<size_t> parents, firstChildren, nextSiblings, pending;
  for (const auto& scope : scopes) {
    if (scope.parent().value().is<StableBodyScope>()) {
      ZC_IF_SOME(position, find(index, scope.parent())) {
        parents.add(position);
      } else {
        return false;
      }
    } else {
      parents.add(sentinel);
    }
    firstChildren.add(sentinel);
    nextSiblings.add(sentinel);
    entries.add(sentinel);
    exits.add(sentinel);
    callableRoots.add(sentinel);
  }
  for (size_t child = 0; child < sentinel; ++child) {
    const auto parent = parents[child];
    if (parent != sentinel) {
      nextSiblings[child] = firstChildren[parent];
      firstChildren[parent] = child;
    }
  }
  size_t clock = 0;
  for (size_t root = 0; root < sentinel; ++root) {
    if (parents[root] == sentinel) pending.add(root);
    while (pending.size() != 0) {
      const auto visit = pending.back();
      pending.removeLast();
      if (visit >= sentinel) {
        exits[visit - sentinel] = clock;
        continue;
      }
      const auto parent = parents[visit];
      const auto kind = scopes[visit].kind();
      entries[visit] = clock++;
      callableRoots[visit] =
          parent == sentinel || kind == ScopeKind::Function || kind == ScopeKind::Closure
              ? visit
              : callableRoots[parent];
      pending.add(visit + sentinel);
      for (size_t child = firstChildren[visit]; child != sentinel; child = nextSiblings[child])
        pending.add(child);
    }
  }
  return clock == sentinel;
}
zc::Array<uint8_t> pathNamespaceKey(const LocalSyntaxPath& path, Namespace nameSpace) {
  identity::CanonicalEncoder encoder;
  path.encode(encoder);
  encoder.encodeUint8(static_cast<uint8_t>(nameSpace));
  return encoder.finish();
}
using BodyScopeFacts = CanonicalSequence<StableBodyScopeFact>;
using BodyNodeScopeFacts = CanonicalSequence<StableBodyNodeScopeFact>;
using LocalBindingFacts = CanonicalSequence<StableOwnerLocalBindingFact>;
using ResolutionFacts = CanonicalSequence<StableResolutionFact>;
using Members = CanonicalSequence<StableDeferredMemberFact>;
using SelfTypeFacts = CanonicalSequence<StableSelfTypeFact>;
using ThisBindingFacts = CanonicalSequence<StableThisBindingFact>;
using ShadowFacts = CanonicalSequence<StableShadowTargetFact>;
using LabelFacts = CanonicalSequence<StableLabelFact>;
using ControlFacts = CanonicalSequence<StableControlTransferFact>;
using ClosureFacts = CanonicalSequence<StableClosureFact>;
using FreeVariableFacts = CanonicalSequence<StableClosureFreeVariableFact>;
using CaptureFacts = CanonicalSequence<StableExplicitClosureCaptureFact>;
using FailedFacts = CanonicalSequence<StableFailedLookupFact>;
using FailedControlFacts = CanonicalSequence<StableFailedControlTransferFact>;

}  // namespace

struct BoundOwnerBody::Impl final {
  StableOwnerBodyQueryKey owner;
  CanonicalSequence<StableBodyScopeFact> scopes;
  CanonicalSequence<StableBodyNodeScopeFact> nodeScopes;
  CanonicalSequence<StableOwnerLocalBindingFact> bindings;
  CanonicalSequence<StableResolutionFact> resolutions;
  CanonicalSequence<StableDeferredMemberFact> deferredMembers;
  CanonicalSequence<StableSelfTypeFact> selfTypes;
  CanonicalSequence<StableThisBindingFact> thisBindings;
  CanonicalSequence<StableShadowTargetFact> shadowTargets;
  CanonicalSequence<StableLabelFact> labels;
  CanonicalSequence<StableControlTransferFact> controlTransfers;
  CanonicalSequence<StableClosureFact> closures;
  CanonicalSequence<StableClosureFreeVariableFact> closureFreeVariables;
  CanonicalSequence<StableExplicitClosureCaptureFact> explicitClosureCaptures;
  CanonicalSequence<StableFailedLookupFact> failedLookups;
  CanonicalSequence<StableFailedControlTransferFact> failedControlTransfers;
  bool operator==(const Impl& other) const = default;
};
BoundOwnerBody::~BoundOwnerBody() noexcept(false) = default;
BoundOwnerBody::BoundOwnerBody(BoundOwnerBody&&) noexcept = default;
BoundOwnerBody& BoundOwnerBody::operator=(BoundOwnerBody&&) noexcept = default;
BoundOwnerBody::BoundOwnerBody(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
zc::Maybe<BoundOwnerBody> BoundOwnerBody::from(
    StableOwnerBodyQueryKey&& owner, BodyScopeFacts&& scopes, BodyNodeScopeFacts&& nodeScopes,
    LocalBindingFacts&& bindings, ResolutionFacts&& resolutions, Members&& deferredMembers,
    SelfTypeFacts&& selfTypes, ThisBindingFacts&& thisBindings, ShadowFacts&& shadowTargets,
    LabelFacts&& labels, ControlFacts&& controlTransfers, ClosureFacts&& closures,
    FreeVariableFacts&& closureFreeVariables, CaptureFacts&& explicitClosureCaptures,
    FailedFacts&& failedLookups, FailedControlFacts&& failedControlTransfers) {
  StableFactIndex scopeIndex(scopes.values().size()), nodeIndex(nodeScopes.values().size()),
      bindingIndex(bindings.values().size());
  StableFactIndex lookupIndex(resolutions.values().size() + deferredMembers.values().size() +
                              failedLookups.values().size());
  StableFactIndex deferredIndex(deferredMembers.values().size()),
      selfIndex(selfTypes.values().size()), thisIndex(thisBindings.values().size());
  StableFactIndex shadowIndex(shadowTargets.values().size()), labelIndex(labels.values().size()),
      controlIndex(controlTransfers.values().size());
  StableFactIndex closureIndex(closures.values().size()),
      freeVariableIndex(closureFreeVariables.values().size()),
      captureIndex(explicitClosureCaptures.values().size()),
      failedIndex(failedLookups.values().size()),
      failedControlIndex(failedControlTransfers.values().size());
  zc::Vector<size_t> scopeEntries, scopeExits, callableRoots;
  if (!validOwnerScopeGraph(owner, scopes.values(), scopeIndex, scopeEntries, scopeExits,
                            callableRoots))
    return zc::none;
  auto containsScope = [&](size_t ancestor, size_t node) {
    if (ancestor >= scopeEntries.size() || node >= scopeEntries.size()) return false;
    return scopeEntries[ancestor] <= scopeEntries[node] &&
           scopeEntries[node] < scopeExits[ancestor];
  };
  for (size_t position = 0; position < nodeScopes.values().size(); ++position) {
    const auto& value = nodeScopes.values()[position];
    const auto scopePosition = find(scopeIndex, value.scope());
    if (value.owner() != owner ||
        (scopePosition == zc::none &&
         (value.scope().value().is<StableBodyScope>() || !isOwnedBodyParent(owner, value.scope()))))
      return zc::none;
    const auto indexedScope =
        scopePosition == zc::none ? scopes.values().size() : ZC_ASSERT_NONNULL(scopePosition);
    if (!nodeIndex.add(value.nodePath().encode(), indexedScope)) return zc::none;
  }
  auto covered = [&](const LocalSyntaxPath& path) { return find(nodeIndex, path) != zc::none; };
  for (const auto& value : scopes.values())
    if (!covered(value.scope().value().get<StableBodyScope>().path)) return zc::none;
  for (size_t position = 0; position < bindings.values().size(); ++position) {
    const auto& value = bindings.values()[position];
    const auto declaringScope = find(scopeIndex, value.declaringScope());
    if (value.owner() != owner || !covered(value.key().path()) ||
        (declaringScope == zc::none && (value.declaringScope().value().is<StableBodyScope>() ||
                                        !isOwnedBodyParent(owner, value.declaringScope()))) ||
        !bindingIndex.add(value.key().encode(), position))
      return zc::none;
  }
  for (size_t closurePosition = 0; closurePosition < closures.values().size(); ++closurePosition) {
    const auto& value = closures.values()[closurePosition];
    const auto scope = find(scopeIndex, value.scope());
    if (value.owner() != owner || !covered(value.closure().path()) || scope == zc::none ||
        !closureIndex.add(value.closure().path().encode(), closurePosition))
      return zc::none;
    ZC_IF_SOME(position, scope) {
      if (scopes.values()[position].kind() != ScopeKind::Closure) return zc::none;
    }
  }
  for (const auto& value : explicitClosureCaptures.values()) {
    auto path = value.closure().path().encode();
    if (value.owner() != owner || closureIndex.find(path.asPtr()) == zc::none ||
        !covered(value.captureListPath()) || !captureIndex.add(zc::mv(path), 0))
      return zc::none;
  }
  auto targetExists = [&](const StableBindingTargetKey& target, Namespace expected) {
    const auto& value = target.value();
    if (value.is<StableOwnerLocalBindingTarget>()) {
      const auto& local = value.get<StableOwnerLocalBindingTarget>();
      const auto encoded = local.binding.encode();
      const auto position = bindingIndex.find(encoded.asPtr());
      return local.owner == owner && position != zc::none &&
             bindings.values()[ZC_ASSERT_NONNULL(position)].nameSpace() == expected;
    }
    if (value.is<StableAnonymousOwnerBindingTarget>()) {
      const auto& local = value.get<StableAnonymousOwnerBindingTarget>();
      if (local.owner != owner || expected != Namespace::Value) return false;
      return local.binding.role() == AnonymousOwnerLocalRole::Closure
                 ? find(closureIndex, local.binding.path()) != zc::none
                 : find(captureIndex, local.binding.path()) != zc::none;
    }
    if (value.is<StableGenericParameterBindingTarget>()) return expected == Namespace::Type;
    if (value.is<StableCallableParameterBindingTarget>()) return expected == Namespace::Value;
    if (value.is<StableModuleBindingTarget>()) return expected == Namespace::Module;
    if (value.is<StableSemanticImportBindingTarget>())
      return expected ==
             static_cast<Namespace>(
                 value.get<StableSemanticImportBindingTarget>().import.binding().localNamespace());
    return true;
  };
  for (const auto& value : resolutions.values()) {
    if (value.owner() != owner || !covered(value.usePath()) ||
        !lookupIndex.add(pathNamespaceKey(value.usePath(), value.nameSpace()), 0) ||
        !targetExists(value.binding(), value.nameSpace()) ||
        !targetExists(value.canonicalTarget(), value.nameSpace()))
      return zc::none;
  }
  for (const auto& value : deferredMembers.values()) {
    if (value.owner() != owner || !covered(value.usePath()) || !covered(value.basePath()) ||
        !deferredIndex.add(value.usePath().encode(), 0))
      return zc::none;
    for (const auto& path : value.genericArgumentPaths().values())
      if (!covered(path)) return zc::none;
    for (const auto nameSpace : value.expectedNamespaces().values())
      if (!lookupIndex.add(pathNamespaceKey(value.usePath(), nameSpace), 0)) return zc::none;
  }
  for (const auto& value : selfTypes.values())
    if (value.owner() != owner || !covered(value.syntaxPath()) ||
        !selfIndex.add(value.syntaxPath().encode(), 0))
      return zc::none;
  for (const auto& value : thisBindings.values())
    if (value.owner() != owner || !covered(value.expressionPath()) ||
        !thisIndex.add(value.expressionPath().encode(), 0))
      return zc::none;
  for (size_t labelPosition = 0; labelPosition < labels.values().size(); ++labelPosition) {
    const auto& value = labels.values()[labelPosition];
    const auto target = find(scopeIndex, value.target().scope());
    if (value.key().owner() != owner || !covered(value.key().declarationPath()) ||
        !covered(value.statementPath()) || target == zc::none ||
        !labelIndex.add(value.key().declarationPath().encode(), labelPosition))
      return zc::none;
    ZC_IF_SOME(position, target) {
      const auto required =
          value.target().value().is<StableLoopLabelTarget>() ? ScopeKind::Loop : ScopeKind::Block;
      if (scopes.values()[position].kind() != required) return zc::none;
    }
  }
  for (const auto& value : closureFreeVariables.values()) {
    auto path = value.closure().path().encode();
    const auto closurePosition = closureIndex.find(path.asPtr());
    if (value.owner() != owner || closurePosition == zc::none ||
        !freeVariableIndex.add(zc::mv(path), 0))
      return zc::none;
    const auto scopePosition =
        find(scopeIndex, closures.values()[ZC_ASSERT_NONNULL(closurePosition)].scope());
    StableFactIndex targetIndex(value.variables().values().size());
    size_t referenceCount = 0;
    for (const auto& variable : value.variables().values())
      referenceCount += variable.referencePaths().values().size();
    StableFactIndex referenceIndex(referenceCount);
    for (const auto& variable : value.variables().values()) {
      if (!targetExists(variable.target(), Namespace::Value) ||
          !targetIndex.add(StableBindingCodec<StableBindingTargetKey>::encode(variable.target()),
                           0))
        return zc::none;
      for (const auto& reference : variable.referencePaths().values()) {
        const auto source = find(nodeIndex, reference);
        if (source == zc::none ||
            !containsScope(ZC_ASSERT_NONNULL(scopePosition), ZC_ASSERT_NONNULL(source)) ||
            !referenceIndex.add(reference.encode(), 0))
          return zc::none;
      }
    }
  }
  if (closureFreeVariables.values().size() != closures.values().size()) return zc::none;
  for (const auto& value : explicitClosureCaptures.values()) {
    StableFactIndex targetIndex(value.captures().values().size());
    for (const auto& capture : value.captures().values())
      if (!covered(capture.itemPath()) || !targetExists(capture.target(), Namespace::Value) ||
          !targetIndex.add(StableBindingCodec<StableBindingTargetKey>::encode(capture.target()), 0))
        return zc::none;
  }
  for (const auto& value : controlTransfers.values()) {
    if (value.owner() != owner || !covered(value.transferPath()) ||
        !controlIndex.add(value.transferPath().encode(), 0))
      return zc::none;
    const auto& target = value.target().value();
    size_t targetPosition;
    if (target.is<StableExplicitLabelControlTarget>()) {
      const auto labelPosition =
          find(labelIndex, target.get<StableExplicitLabelControlTarget>().label.declarationPath());
      if (labelPosition == zc::none) return zc::none;
      const auto& label = labels.values()[ZC_ASSERT_NONNULL(labelPosition)];
      if (value.kind() == ControlTransferKind::Continue &&
          !label.target().value().is<StableLoopLabelTarget>())
        return zc::none;
      targetPosition = ZC_ASSERT_NONNULL(find(scopeIndex, label.target().scope()));
    } else {
      const auto& scope = target.is<StableLoopControlTarget>()
                              ? target.get<StableLoopControlTarget>().scope
                              : target.get<StableMatchControlTarget>().scope;
      const auto position = find(scopeIndex, scope);
      const auto required =
          target.is<StableLoopControlTarget>() ? ScopeKind::Loop : ScopeKind::Match;
      if (position == zc::none || scopes.values()[ZC_ASSERT_NONNULL(position)].kind() != required)
        return zc::none;
      targetPosition = ZC_ASSERT_NONNULL(position);
    }
    const auto sourcePosition = find(nodeIndex, value.transferPath());
    if (sourcePosition == zc::none ||
        !containsScope(targetPosition, ZC_ASSERT_NONNULL(sourcePosition)) ||
        callableRoots[targetPosition] != callableRoots[ZC_ASSERT_NONNULL(sourcePosition)])
      return zc::none;
  }
  for (const auto& value : shadowTargets.values()) {
    const bool valueTargets = targetExists(value.binding(), Namespace::Value) &&
                              targetExists(value.shadowed(), Namespace::Value);
    const bool typeTargets = targetExists(value.binding(), Namespace::Type) &&
                             targetExists(value.shadowed(), Namespace::Type);
    if (value.owner() != owner ||
        !shadowIndex.add(StableBindingCodec<StableBindingTargetKey>::encode(value.binding()), 0) ||
        (!valueTargets && !typeTargets))
      return zc::none;
  }
  for (const auto& value : failedLookups.values()) {
    if (!value.owner().value().is<BinderBodyQueryOwner>() ||
        value.owner().value().get<BinderBodyQueryOwner>().body != owner ||
        !covered(value.usePath()) || !failedIndex.add(value.usePath().encode(), 0) ||
        !lookupIndex.add(pathNamespaceKey(value.usePath(), value.nameSpace()), 0))
      return zc::none;
    if (value.outcome().value().is<StableAmbiguousLookupOutcome>())
      for (const auto& candidate :
           value.outcome().value().get<StableAmbiguousLookupOutcome>().candidates.values())
        if (!targetExists(candidate, value.nameSpace())) return zc::none;
  }
  for (const auto& value : failedControlTransfers.values()) {
    if (value.owner() != owner || !covered(value.transferPath()) ||
        !failedControlIndex.add(value.transferPath().encode(), 0))
      return zc::none;
  }
  return BoundOwnerBody(zc::heap<Impl>(Impl{
      zc::mv(owner), zc::mv(scopes), zc::mv(nodeScopes), zc::mv(bindings), zc::mv(resolutions),
      zc::mv(deferredMembers), zc::mv(selfTypes), zc::mv(thisBindings), zc::mv(shadowTargets),
      zc::mv(labels), zc::mv(controlTransfers), zc::mv(closures), zc::mv(closureFreeVariables),
      zc::mv(explicitClosureCaptures), zc::mv(failedLookups), zc::mv(failedControlTransfers)}));
}
BoundOwnerBody BoundOwnerBody::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->owner.clone(), impl->scopes.clone(), impl->nodeScopes.clone(),
           impl->bindings.clone(), impl->resolutions.clone(), impl->deferredMembers.clone(),
           impl->selfTypes.clone(), impl->thisBindings.clone(), impl->shadowTargets.clone(),
           impl->labels.clone(), impl->controlTransfers.clone(), impl->closures.clone(),
           impl->closureFreeVariables.clone(), impl->explicitClosureCaptures.clone(),
           impl->failedLookups.clone(), impl->failedControlTransfers.clone()));
}
const StableOwnerBodyQueryKey& BoundOwnerBody::owner() const noexcept { return impl->owner; }
const BodyScopeFacts& BoundOwnerBody::scopes() const noexcept { return impl->scopes; }
const BodyNodeScopeFacts& BoundOwnerBody::nodeScopes() const noexcept { return impl->nodeScopes; }
const LocalBindingFacts& BoundOwnerBody::bindings() const noexcept { return impl->bindings; }
const ResolutionFacts& BoundOwnerBody::resolutions() const noexcept { return impl->resolutions; }
const Members& BoundOwnerBody::deferredMembers() const noexcept { return impl->deferredMembers; }
const SelfTypeFacts& BoundOwnerBody::selfTypes() const noexcept { return impl->selfTypes; }
const ThisBindingFacts& BoundOwnerBody::thisBindings() const noexcept { return impl->thisBindings; }
const ShadowFacts& BoundOwnerBody::shadowTargets() const noexcept { return impl->shadowTargets; }
const LabelFacts& BoundOwnerBody::labels() const noexcept { return impl->labels; }
const ControlFacts& BoundOwnerBody::controlTransfers() const noexcept {
  return impl->controlTransfers;
}
const ClosureFacts& BoundOwnerBody::closures() const noexcept { return impl->closures; }
const FreeVariableFacts& BoundOwnerBody::closureFreeVariables() const noexcept {
  return impl->closureFreeVariables;
}
const CaptureFacts& BoundOwnerBody::explicitClosureCaptures() const noexcept {
  return impl->explicitClosureCaptures;
}
const FailedFacts& BoundOwnerBody::failedLookups() const noexcept { return impl->failedLookups; }
const FailedControlFacts& BoundOwnerBody::failedControlTransfers() const noexcept {
  return impl->failedControlTransfers;
}
bool BoundOwnerBody::operator==(const BoundOwnerBody& other) const { return *impl == *other.impl; }

}  // namespace zomlang::compiler::binder
