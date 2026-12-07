// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/stable/stable-binding-facts-internal.h"
#include "compiler/binder/stable/stable-binding-facts.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::binder {

using stable_binding_detail::cloneMaybe;
using stable_binding_detail::inClosedRange;
using stable_binding_detail::sameMaybe;
using stable_binding_detail::sameModule;
using stable_binding_detail::StableFactIndex;

namespace {

using stable_binding_detail::moduleOf;

bool samePosition(identity::CallableParameterPosition left,
                  identity::CallableParameterPosition right) {
  return left.kind() == right.kind() && left.ordinal() == right.ordinal();
}

bool sameDefinitionSite(const StableHeaderSite& site, const IdentitySyntaxSiteKey& authority) {
  return site.value().is<DefinitionAuthoritySite>() &&
         site.value().get<DefinitionAuthoritySite>().site.sameAs(authority);
}

bool validGenericParameters(zc::ArrayPtr<const StableHeaderGenericParameter> values,
                            const identity::DefinitionKey& owner,
                            const IdentitySyntaxSiteKey& authority) {
  for (size_t index = 0; index < values.size(); ++index) {
    const auto& value = values[index];
    const auto& parameterOwner = value.record().owner();
    if (parameterOwner.kind() != identity::StableGenericParameterOwnerKind::Definition ||
        ZC_ASSERT_NONNULL(parameterOwner.definitionKey()) != owner ||
        !sameDefinitionSite(value.site(), authority) || value.ordinal() >= values.size()) {
      return false;
    }
    for (size_t prior = 0; prior < index; ++prior) {
      if (values[prior].ordinal() == value.ordinal()) { return false; }
    }
  }
  return true;
}

bool validImplementationGenericParameters(zc::ArrayPtr<const StableHeaderGenericParameter> values,
                                          const identity::ImplKey& owner,
                                          const ImplSourceOccurrenceKey& occurrence) {
  for (size_t index = 0; index < values.size(); ++index) {
    const auto& value = values[index];
    const auto& parameterOwner = value.record().owner();
    if (parameterOwner.kind() != identity::StableGenericParameterOwnerKind::Implementation ||
        ZC_ASSERT_NONNULL(parameterOwner.implKey()) != owner ||
        !value.site().value().is<ImplementationOccurrenceSite>() ||
        !value.site().value().get<ImplementationOccurrenceSite>().site.sameAs(occurrence) ||
        value.ordinal() >= values.size()) {
      return false;
    }
    for (size_t prior = 0; prior < index; ++prior) {
      if (values[prior].ordinal() == value.ordinal()) { return false; }
    }
  }
  return true;
}

bool validCallableParameters(zc::ArrayPtr<const StableHeaderCallableParameter> values,
                             const identity::DefinitionKey& owner,
                             const IdentitySyntaxSiteKey& authority) {
  size_t ordinaryCount = 0;
  for (const auto& value : values) {
    if (value.position().kind() == identity::CallableParameterPositionKind::Ordinary) {
      ++ordinaryCount;
    }
  }
  bool receiverSeen = false;
  for (size_t index = 0; index < values.size(); ++index) {
    const auto& value = values[index];
    if (value.record().owner() != owner || !sameDefinitionSite(value.site(), authority)) {
      return false;
    }
    if (value.position().kind() == identity::CallableParameterPositionKind::Receiver) {
      if (receiverSeen) { return false; }
      receiverSeen = true;
      continue;
    }
    const auto ordinal = ZC_ASSERT_NONNULL(value.position().ordinal());
    if (ordinal >= ordinaryCount) { return false; }
    for (size_t prior = 0; prior < index; ++prior) {
      if (samePosition(values[prior].position(), value.position())) { return false; }
    }
  }
  return true;
}

bool validScopeRoles(zc::ArrayPtr<const ScopeRole> values) {
  for (const auto value : values) {
    if (!isStableBindingValue(value)) { return false; }
  }
  return true;
}
const identity::ModuleKey& moduleOf(const StableHeaderSite& site) {
  if (site.value().is<DefinitionAuthoritySite>()) {
    return site.value().get<DefinitionAuthoritySite>().site.module();
  }
  return site.value().get<ImplementationOccurrenceSite>().site.site().module();
}

const identity::ModuleKey& moduleOf(const StableNodeSyntaxRoot& root) {
  const auto& value = root.value();
  if (value.is<StableModuleBodySyntaxRoot>()) {
    return value.get<StableModuleBodySyntaxRoot>().module;
  }
  if (value.is<StableDefinitionHeaderSyntaxRoot>()) {
    return value.get<StableDefinitionHeaderSyntaxRoot>().definition.module();
  }
  return value.get<StableImplementationHeaderSyntaxRoot>().occurrence.module();
}

const identity::ModuleKey& moduleOf(const BinderQueryOwner& owner) {
  const auto& value = owner.value();
  if (value.is<BinderModuleQueryOwner>()) { return value.get<BinderModuleQueryOwner>().module; }
  if (value.is<BinderDefinitionHeaderQueryOwner>()) {
    return value.get<BinderDefinitionHeaderQueryOwner>().definition.module();
  }
  if (value.is<BinderImplementationHeaderQueryOwner>()) {
    return value.get<BinderImplementationHeaderQueryOwner>().implementation.module();
  }
  return value.get<BinderBodyQueryOwner>().body.module();
}

bool ownsRoot(const StableNodeSyntaxRoot& root, const StableScopeOwnerKey& scope) {
  const auto& rootValue = root.value();
  const auto& scopeValue = scope.value();
  if (rootValue.is<StableModuleBodySyntaxRoot>()) { return scopeValue.is<StableModuleScope>(); }
  if (rootValue.is<StableDefinitionHeaderSyntaxRoot>()) {
    return scopeValue.is<StableDefinitionScope>() &&
           rootValue.get<StableDefinitionHeaderSyntaxRoot>().definition ==
               scopeValue.get<StableDefinitionScope>().definition;
  }
  return scopeValue.is<StableImplementationOccurrenceScope>() &&
         rootValue.get<StableImplementationHeaderSyntaxRoot>().occurrence ==
             scopeValue.get<StableImplementationOccurrenceScope>().occurrence;
}
zc::Maybe<size_t> findDefinition(const StableFactIndex& declarations,
                                 const identity::ModuleKey& module,
                                 const identity::DefinitionKey& definition) {
  auto key = StableDefinitionQueryKey::from(module.clone(), definition.clone());
  return find(declarations, key);
}
bool validScopeGraph(const identity::ModuleKey& module, zc::ArrayPtr<const StableScopeFact> scopes,
                     StableFactIndex& index) {
  bool hasModuleScope = false;
  for (size_t position = 0; position < scopes.size(); ++position) {
    const auto& scope = scopes[position];
    if (!sameModule(module, moduleOf(scope.owner())) ||
        scope.owner().value().is<StableBodyScope>() ||
        !index.add(StableBindingCodec<StableScopeOwnerKey>::encode(scope.owner()), position)) {
      return false;
    }
    hasModuleScope = hasModuleScope || scope.kind() == ScopeKind::Module;
  }
  zc::Vector<size_t> parents(scopes.size());
  zc::Vector<uint8_t> colors(scopes.size());
  for (const auto& scope : scopes) {
    ZC_IF_SOME(parent, scope.parent()) {
      ZC_IF_SOME(position, find(index, parent)) {
        parents.add(position);
      } else {
        return false;
      }
    } else {
      parents.add(scopes.size());
    }
    colors.add(0);
  }
  for (size_t start = 0; start < scopes.size(); ++start) {
    size_t cursor = start;
    while (cursor != scopes.size() && colors[cursor] == 0) {
      colors[cursor] = 1;
      cursor = parents[cursor];
    }
    if (cursor != scopes.size() && colors[cursor] == 1) { return false; }
    cursor = start;
    while (cursor != scopes.size() && colors[cursor] == 1) {
      colors[cursor] = 2;
      cursor = parents[cursor];
    }
  }
  return hasModuleScope;
}
bool fitsDenseRange(uint32_t begin, uint32_t count) {
  return static_cast<uint64_t>(begin) + static_cast<uint64_t>(count) <=
         stable_binding_codec_detail::kDenseLocalAllocationCount;
}

bool advanceDenseRange(uint32_t begin, uint32_t count, uint32_t& cursor) {
  if (begin != cursor || !fitsDenseRange(begin, count)) { return false; }
  cursor = static_cast<uint32_t>(static_cast<uint64_t>(begin) + count);
  return true;
}

}  // namespace

struct StableScopeFact::Impl final {
  StableScopeOwnerKey owner;
  zc::Maybe<StableScopeOwnerKey> parent;
  ScopeKind kind;
};

StableScopeFact::~StableScopeFact() noexcept(false) = default;
StableScopeFact::StableScopeFact(StableScopeFact&&) noexcept = default;
StableScopeFact& StableScopeFact::operator=(StableScopeFact&&) noexcept = default;
StableScopeFact::StableScopeFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableScopeFact> StableScopeFact::from(StableScopeOwnerKey&& owner,
                                                 zc::Maybe<StableScopeOwnerKey>&& parent,
                                                 ScopeKind kind) {
  const bool isModuleOwner = owner.value().is<StableModuleScope>();
  if (!isStableBindingValue(kind) || isModuleOwner != (kind == ScopeKind::Module) ||
      isModuleOwner != (parent == zc::none)) {
    return zc::none;
  }
  ZC_IF_SOME(parentOwner, parent) {
    if (!sameModule(moduleOf(owner), moduleOf(parentOwner)) || owner == parentOwner) {
      return zc::none;
    }
  }
  return StableScopeFact(zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(parent), kind}));
}

StableScopeFact StableScopeFact::clone() const {
  return StableScopeFact(
      zc::heap<Impl>(Impl{impl->owner.clone(), cloneMaybe(impl->parent), impl->kind}));
}
const StableScopeOwnerKey& StableScopeFact::owner() const noexcept { return impl->owner; }
const zc::Maybe<StableScopeOwnerKey>& StableScopeFact::parent() const noexcept {
  return impl->parent;
}
ScopeKind StableScopeFact::kind() const noexcept { return impl->kind; }
bool StableScopeFact::operator==(const StableScopeFact& other) const {
  return impl->owner == other.impl->owner && sameMaybe(impl->parent, other.impl->parent) &&
         impl->kind == other.impl->kind;
}

struct StableNodeScopeFact::Impl final {
  StableNodeSyntaxRoot root;
  LocalSyntaxPath nodePath;
  StableScopeOwnerKey scope;
};

StableNodeScopeFact::~StableNodeScopeFact() noexcept(false) = default;
StableNodeScopeFact::StableNodeScopeFact(StableNodeScopeFact&&) noexcept = default;
StableNodeScopeFact& StableNodeScopeFact::operator=(StableNodeScopeFact&&) noexcept = default;
StableNodeScopeFact::StableNodeScopeFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableNodeScopeFact> StableNodeScopeFact::from(StableNodeSyntaxRoot&& root,
                                                         LocalSyntaxPath&& nodePath,
                                                         StableScopeOwnerKey&& scope) {
  if (!sameModule(moduleOf(root), moduleOf(scope)) || !ownsRoot(root, scope)) { return zc::none; }
  return StableNodeScopeFact(zc::heap<Impl>(Impl{zc::mv(root), zc::mv(nodePath), zc::mv(scope)}));
}

StableNodeScopeFact StableNodeScopeFact::clone() const {
  return StableNodeScopeFact(
      zc::heap<Impl>(Impl{impl->root.clone(), impl->nodePath.clone(), impl->scope.clone()}));
}
const StableNodeSyntaxRoot& StableNodeScopeFact::root() const noexcept { return impl->root; }
const LocalSyntaxPath& StableNodeScopeFact::nodePath() const noexcept { return impl->nodePath; }
const StableScopeOwnerKey& StableNodeScopeFact::scope() const noexcept { return impl->scope; }
bool StableNodeScopeFact::operator==(const StableNodeScopeFact& other) const {
  return impl->root == other.impl->root && impl->nodePath == other.impl->nodePath &&
         impl->scope == other.impl->scope;
}

struct StableDeclarationFact::Impl final {
  StableDefinitionQueryKey queryKey;
  identity::DefinitionIdentityRecord record;
  StableScopeOwnerKey declaringScope;
  identity::DefinitionKind kind;
  Namespace nameSpace;
  identity::DeclaredDefinitionName name;
  DefinitionActivation activation;
  zc::Maybe<MemberVisibility> visibility;
};

StableDeclarationFact::~StableDeclarationFact() noexcept(false) = default;
StableDeclarationFact::StableDeclarationFact(StableDeclarationFact&&) noexcept = default;
StableDeclarationFact& StableDeclarationFact::operator=(StableDeclarationFact&&) noexcept = default;
StableDeclarationFact::StableDeclarationFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableDeclarationFact> StableDeclarationFact::from(
    StableDefinitionQueryKey&& queryKey, identity::DefinitionIdentityRecord&& record,
    StableScopeOwnerKey&& declaringScope, identity::DefinitionKind kind, Namespace nameSpace,
    identity::DeclaredDefinitionName&& name, DefinitionActivation activation,
    zc::Maybe<MemberVisibility>&& visibility) {
  if (!sameModule(queryKey.module(), record.module()) ||
      !sameModule(queryKey.module(), moduleOf(declaringScope)) ||
      queryKey.definition() != identity::DefinitionKey::compute(record) || kind != record.kind() ||
      static_cast<uint8_t>(nameSpace) != static_cast<uint8_t>(record.nameSpace()) ||
      name.text() != record.name() ||
      !inClosedRange(activation, DefinitionActivation::ModuleSkeleton,
                     DefinitionActivation::LoopPattern)) {
    return zc::none;
  }
  ZC_IF_SOME(value, visibility) {
    if (!inClosedRange(value, MemberVisibility::Public, MemberVisibility::Protected)) {
      return zc::none;
    }
  }
  return StableDeclarationFact(
      zc::heap<Impl>(Impl{zc::mv(queryKey), zc::mv(record), zc::mv(declaringScope), kind, nameSpace,
                          zc::mv(name), activation, zc::mv(visibility)}));
}

StableDeclarationFact StableDeclarationFact::clone() const {
  return StableDeclarationFact(zc::heap<Impl>(
      Impl{impl->queryKey.clone(), impl->record.clone(), impl->declaringScope.clone(), impl->kind,
           impl->nameSpace, impl->name.clone(), impl->activation, cloneMaybe(impl->visibility)}));
}
const StableDefinitionQueryKey& StableDeclarationFact::queryKey() const noexcept {
  return impl->queryKey;
}
const identity::DefinitionIdentityRecord& StableDeclarationFact::record() const noexcept {
  return impl->record;
}
const StableScopeOwnerKey& StableDeclarationFact::declaringScope() const noexcept {
  return impl->declaringScope;
}
identity::DefinitionKind StableDeclarationFact::kind() const noexcept { return impl->kind; }
Namespace StableDeclarationFact::nameSpace() const noexcept { return impl->nameSpace; }
const identity::DeclaredDefinitionName& StableDeclarationFact::name() const noexcept {
  return impl->name;
}
DefinitionActivation StableDeclarationFact::activation() const noexcept { return impl->activation; }
const zc::Maybe<MemberVisibility>& StableDeclarationFact::visibility() const noexcept {
  return impl->visibility;
}
bool StableDeclarationFact::operator==(const StableDeclarationFact& other) const {
  return impl->queryKey == other.impl->queryKey &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->declaringScope == other.impl->declaringScope && impl->kind == other.impl->kind &&
         impl->nameSpace == other.impl->nameSpace && impl->name == other.impl->name &&
         impl->activation == other.impl->activation &&
         sameMaybe(impl->visibility, other.impl->visibility);
}

struct StableImplementationOccurrenceFact::Impl final {
  StableImplementationOccurrenceQueryKey occurrence;
  StableImplementationQueryKey authority;
  identity::ImplIdentityRecord record;
  StableScopeOwnerKey declaringScope;
};

StableImplementationOccurrenceFact::~StableImplementationOccurrenceFact() noexcept(false) = default;
StableImplementationOccurrenceFact::StableImplementationOccurrenceFact(
    StableImplementationOccurrenceFact&&) noexcept = default;
StableImplementationOccurrenceFact& StableImplementationOccurrenceFact::operator=(
    StableImplementationOccurrenceFact&&) noexcept = default;
StableImplementationOccurrenceFact::StableImplementationOccurrenceFact(
    zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableImplementationOccurrenceFact> StableImplementationOccurrenceFact::from(
    StableImplementationOccurrenceQueryKey&& occurrence, StableImplementationQueryKey&& authority,
    identity::ImplIdentityRecord&& record, StableScopeOwnerKey&& declaringScope) {
  if (!sameModule(occurrence.module(), authority.module()) ||
      !sameModule(occurrence.module(), record.module()) ||
      !sameModule(occurrence.module(), moduleOf(declaringScope)) ||
      occurrence.occurrence().implementation() != authority.implementation() ||
      authority.implementation() != identity::ImplKey::compute(record)) {
    return zc::none;
  }
  return StableImplementationOccurrenceFact(zc::heap<Impl>(
      Impl{zc::mv(occurrence), zc::mv(authority), zc::mv(record), zc::mv(declaringScope)}));
}

StableImplementationOccurrenceFact StableImplementationOccurrenceFact::clone() const {
  return StableImplementationOccurrenceFact(
      zc::heap<Impl>(Impl{impl->occurrence.clone(), impl->authority.clone(), impl->record.clone(),
                          impl->declaringScope.clone()}));
}
const StableImplementationOccurrenceQueryKey& StableImplementationOccurrenceFact::occurrence()
    const noexcept {
  return impl->occurrence;
}
const StableImplementationQueryKey& StableImplementationOccurrenceFact::authority() const noexcept {
  return impl->authority;
}
const identity::ImplIdentityRecord& StableImplementationOccurrenceFact::record() const noexcept {
  return impl->record;
}
const StableScopeOwnerKey& StableImplementationOccurrenceFact::declaringScope() const noexcept {
  return impl->declaringScope;
}
bool StableImplementationOccurrenceFact::operator==(
    const StableImplementationOccurrenceFact& other) const {
  return impl->occurrence == other.impl->occurrence && impl->authority == other.impl->authority &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->declaringScope == other.impl->declaringScope;
}

struct StableGenericParameterDeclarationFact::Impl final {
  StableGenericParameterQueryKey queryKey;
  identity::GenericParameterIdentityRecord record;
  StableHeaderSite headerSite;
  StableScopeOwnerKey declaringScope;
  identity::DeclaredDefinitionName name;
};

StableGenericParameterDeclarationFact::~StableGenericParameterDeclarationFact() noexcept(false) =
    default;
StableGenericParameterDeclarationFact::StableGenericParameterDeclarationFact(
    StableGenericParameterDeclarationFact&&) noexcept = default;
StableGenericParameterDeclarationFact& StableGenericParameterDeclarationFact::operator=(
    StableGenericParameterDeclarationFact&&) noexcept = default;
StableGenericParameterDeclarationFact::StableGenericParameterDeclarationFact(
    zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableGenericParameterDeclarationFact> StableGenericParameterDeclarationFact::from(
    StableGenericParameterQueryKey&& queryKey, identity::GenericParameterIdentityRecord&& record,
    StableHeaderSite&& headerSite, StableScopeOwnerKey&& declaringScope,
    identity::DeclaredDefinitionName&& name) {
  const auto& owner = record.owner();
  const bool validOwner =
      (headerSite.value().is<DefinitionAuthoritySite>() &&
       owner.kind() == identity::StableGenericParameterOwnerKind::Definition) ||
      (headerSite.value().is<ImplementationOccurrenceSite>() &&
       owner.kind() == identity::StableGenericParameterOwnerKind::Implementation &&
       ZC_ASSERT_NONNULL(owner.implKey()) ==
           headerSite.value().get<ImplementationOccurrenceSite>().site.implementation());
  if (!sameModule(queryKey.module(), moduleOf(headerSite)) ||
      !sameModule(queryKey.module(), moduleOf(declaringScope)) ||
      queryKey.parameter() != identity::GenericParameterKey::compute(record) || !validOwner) {
    return zc::none;
  }
  return StableGenericParameterDeclarationFact(zc::heap<Impl>(Impl{
      zc::mv(queryKey), zc::mv(record), zc::mv(headerSite), zc::mv(declaringScope), zc::mv(name)}));
}

StableGenericParameterDeclarationFact StableGenericParameterDeclarationFact::clone() const {
  return StableGenericParameterDeclarationFact(
      zc::heap<Impl>(Impl{impl->queryKey.clone(), impl->record.clone(), impl->headerSite.clone(),
                          impl->declaringScope.clone(), impl->name.clone()}));
}
const StableGenericParameterQueryKey& StableGenericParameterDeclarationFact::queryKey()
    const noexcept {
  return impl->queryKey;
}
const identity::GenericParameterIdentityRecord& StableGenericParameterDeclarationFact::record()
    const noexcept {
  return impl->record;
}
const StableHeaderSite& StableGenericParameterDeclarationFact::headerSite() const noexcept {
  return impl->headerSite;
}
const StableScopeOwnerKey& StableGenericParameterDeclarationFact::declaringScope() const noexcept {
  return impl->declaringScope;
}
const identity::DeclaredDefinitionName& StableGenericParameterDeclarationFact::name()
    const noexcept {
  return impl->name;
}
bool StableGenericParameterDeclarationFact::operator==(
    const StableGenericParameterDeclarationFact& other) const {
  return impl->queryKey == other.impl->queryKey &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->headerSite == other.impl->headerSite &&
         impl->declaringScope == other.impl->declaringScope && impl->name == other.impl->name;
}

struct StableCallableParameterDeclarationFact::Impl final {
  StableCallableParameterQueryKey queryKey;
  identity::CallableParameterIdentityRecord record;
  StableHeaderSite headerSite;
  StableScopeOwnerKey declaringScope;
  zc::Maybe<identity::DeclaredDefinitionName> name;
};

StableCallableParameterDeclarationFact::~StableCallableParameterDeclarationFact() noexcept(false) =
    default;
StableCallableParameterDeclarationFact::StableCallableParameterDeclarationFact(
    StableCallableParameterDeclarationFact&&) noexcept = default;
StableCallableParameterDeclarationFact& StableCallableParameterDeclarationFact::operator=(
    StableCallableParameterDeclarationFact&&) noexcept = default;
StableCallableParameterDeclarationFact::StableCallableParameterDeclarationFact(
    zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableCallableParameterDeclarationFact> StableCallableParameterDeclarationFact::from(
    StableCallableParameterQueryKey&& queryKey, identity::CallableParameterIdentityRecord&& record,
    StableHeaderSite&& headerSite, StableScopeOwnerKey&& declaringScope,
    zc::Maybe<identity::DeclaredDefinitionName>&& name) {
  const bool isReceiver =
      record.position().kind() == identity::CallableParameterPositionKind::Receiver;
  if (!sameModule(queryKey.module(), moduleOf(headerSite)) ||
      !sameModule(queryKey.module(), moduleOf(declaringScope)) ||
      queryKey.parameter() != identity::CallableParameterKey::compute(record) ||
      !headerSite.value().is<DefinitionAuthoritySite>() || (isReceiver && name != zc::none) ||
      (!isReceiver && name == zc::none)) {
    return zc::none;
  }
  return StableCallableParameterDeclarationFact(zc::heap<Impl>(Impl{
      zc::mv(queryKey), zc::mv(record), zc::mv(headerSite), zc::mv(declaringScope), zc::mv(name)}));
}

StableCallableParameterDeclarationFact StableCallableParameterDeclarationFact::clone() const {
  return StableCallableParameterDeclarationFact(
      zc::heap<Impl>(Impl{impl->queryKey.clone(), impl->record.clone(), impl->headerSite.clone(),
                          impl->declaringScope.clone(), cloneMaybe(impl->name)}));
}
const StableCallableParameterQueryKey& StableCallableParameterDeclarationFact::queryKey()
    const noexcept {
  return impl->queryKey;
}
const identity::CallableParameterIdentityRecord& StableCallableParameterDeclarationFact::record()
    const noexcept {
  return impl->record;
}
const StableHeaderSite& StableCallableParameterDeclarationFact::headerSite() const noexcept {
  return impl->headerSite;
}
const StableScopeOwnerKey& StableCallableParameterDeclarationFact::declaringScope() const noexcept {
  return impl->declaringScope;
}
const zc::Maybe<identity::DeclaredDefinitionName>& StableCallableParameterDeclarationFact::name()
    const noexcept {
  return impl->name;
}
bool StableCallableParameterDeclarationFact::operator==(
    const StableCallableParameterDeclarationFact& other) const {
  return impl->queryKey == other.impl->queryKey &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->headerSite == other.impl->headerSite &&
         impl->declaringScope == other.impl->declaringScope &&
         sameMaybe(impl->name, other.impl->name);
}

struct OwnerAllocationRange::Impl final {
  StableOwnerBodyQueryKey owner;
  uint32_t scopeBegin;
  uint32_t scopeCount;
  uint32_t ownerLocalBegin;
  uint32_t ownerLocalCount;
  uint32_t anonymousBegin;
  uint32_t anonymousCount;
  uint32_t labelBegin;
  uint32_t labelCount;
};

OwnerAllocationRange::~OwnerAllocationRange() noexcept(false) = default;
OwnerAllocationRange::OwnerAllocationRange(OwnerAllocationRange&&) noexcept = default;
OwnerAllocationRange& OwnerAllocationRange::operator=(OwnerAllocationRange&&) noexcept = default;
OwnerAllocationRange::OwnerAllocationRange(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<OwnerAllocationRange> OwnerAllocationRange::from(
    StableOwnerBodyQueryKey&& owner, uint32_t scopeBegin, uint32_t scopeCount,
    uint32_t ownerLocalBegin, uint32_t ownerLocalCount, uint32_t anonymousBegin,
    uint32_t anonymousCount, uint32_t labelBegin, uint32_t labelCount) {
  if (!fitsDenseRange(scopeBegin, scopeCount) ||
      !fitsDenseRange(ownerLocalBegin, ownerLocalCount) ||
      !fitsDenseRange(anonymousBegin, anonymousCount) || !fitsDenseRange(labelBegin, labelCount)) {
    return zc::none;
  }
  return OwnerAllocationRange(
      zc::heap<Impl>(Impl{zc::mv(owner), scopeBegin, scopeCount, ownerLocalBegin, ownerLocalCount,
                          anonymousBegin, anonymousCount, labelBegin, labelCount}));
}

OwnerAllocationRange OwnerAllocationRange::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->owner.clone(), impl->scopeBegin, impl->scopeCount,
                                impl->ownerLocalBegin, impl->ownerLocalCount, impl->anonymousBegin,
                                impl->anonymousCount, impl->labelBegin, impl->labelCount));
}
const StableOwnerBodyQueryKey& OwnerAllocationRange::owner() const noexcept { return impl->owner; }
uint32_t OwnerAllocationRange::scopeBegin() const noexcept { return impl->scopeBegin; }
uint32_t OwnerAllocationRange::scopeCount() const noexcept { return impl->scopeCount; }
uint32_t OwnerAllocationRange::ownerLocalBegin() const noexcept { return impl->ownerLocalBegin; }
uint32_t OwnerAllocationRange::ownerLocalCount() const noexcept { return impl->ownerLocalCount; }
uint32_t OwnerAllocationRange::anonymousBegin() const noexcept { return impl->anonymousBegin; }
uint32_t OwnerAllocationRange::anonymousCount() const noexcept { return impl->anonymousCount; }
uint32_t OwnerAllocationRange::labelBegin() const noexcept { return impl->labelBegin; }
uint32_t OwnerAllocationRange::labelCount() const noexcept { return impl->labelCount; }
bool OwnerAllocationRange::operator==(const OwnerAllocationRange& other) const {
  return impl->owner == other.impl->owner && impl->scopeBegin == other.impl->scopeBegin &&
         impl->scopeCount == other.impl->scopeCount &&
         impl->ownerLocalBegin == other.impl->ownerLocalBegin &&
         impl->ownerLocalCount == other.impl->ownerLocalCount &&
         impl->anonymousBegin == other.impl->anonymousBegin &&
         impl->anonymousCount == other.impl->anonymousCount &&
         impl->labelBegin == other.impl->labelBegin && impl->labelCount == other.impl->labelCount;
}

struct ModuleBindingAllocationPlan::Impl final {
  identity::ModuleKey key;
  uint32_t skeletonScopeCount;
  uint32_t implementationOccurrenceCount;
  CanonicalSequence<OwnerAllocationRange> owners;
};

ModuleBindingAllocationPlan::~ModuleBindingAllocationPlan() noexcept(false) = default;
ModuleBindingAllocationPlan::ModuleBindingAllocationPlan(ModuleBindingAllocationPlan&&) noexcept =
    default;
ModuleBindingAllocationPlan& ModuleBindingAllocationPlan::operator=(
    ModuleBindingAllocationPlan&&) noexcept = default;
ModuleBindingAllocationPlan::ModuleBindingAllocationPlan(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<ModuleBindingAllocationPlan> ModuleBindingAllocationPlan::from(
    identity::ModuleKey&& key, uint32_t skeletonScopeCount, uint32_t implementationOccurrenceCount,
    CanonicalSequence<OwnerAllocationRange>&& owners) {
  uint32_t scopeCursor = skeletonScopeCount;
  uint32_t ownerLocalCursor = 0;
  uint32_t anonymousCursor = 0;
  uint32_t labelCursor = 0;
  const auto values = owners.values();
  for (size_t index = 0; index < values.size(); ++index) {
    const auto& range = values[index];
    if (!sameModule(key, range.owner().module()) ||
        !advanceDenseRange(range.scopeBegin(), range.scopeCount(), scopeCursor) ||
        !advanceDenseRange(range.ownerLocalBegin(), range.ownerLocalCount(), ownerLocalCursor) ||
        !advanceDenseRange(range.anonymousBegin(), range.anonymousCount(), anonymousCursor) ||
        !advanceDenseRange(range.labelBegin(), range.labelCount(), labelCursor)) {
      return zc::none;
    }
    if (index != 0) {
      const auto previous = values[index - 1].owner().encodeCanonical();
      const auto current = range.owner().encodeCanonical();
      if (stable_binding_codec_detail::compareBytes(previous.asPtr(), current.asPtr()) >= 0) {
        return zc::none;
      }
    }
  }
  return ModuleBindingAllocationPlan(zc::heap<Impl>(
      Impl{zc::mv(key), skeletonScopeCount, implementationOccurrenceCount, zc::mv(owners)}));
}

ModuleBindingAllocationPlan ModuleBindingAllocationPlan::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->key.clone(), impl->skeletonScopeCount,
                                impl->implementationOccurrenceCount, impl->owners.clone()));
}
const identity::ModuleKey& ModuleBindingAllocationPlan::key() const noexcept { return impl->key; }
uint32_t ModuleBindingAllocationPlan::skeletonScopeCount() const noexcept {
  return impl->skeletonScopeCount;
}
uint32_t ModuleBindingAllocationPlan::implementationOccurrenceCount() const noexcept {
  return impl->implementationOccurrenceCount;
}
const CanonicalSequence<OwnerAllocationRange>& ModuleBindingAllocationPlan::owners()
    const noexcept {
  return impl->owners;
}
bool ModuleBindingAllocationPlan::operator==(const ModuleBindingAllocationPlan& other) const {
  return sameModule(impl->key, other.impl->key) &&
         impl->skeletonScopeCount == other.impl->skeletonScopeCount &&
         impl->implementationOccurrenceCount == other.impl->implementationOccurrenceCount &&
         impl->owners == other.impl->owners;
}

struct BoundModuleSkeleton::Impl final {
  identity::ModuleKey module;
  CanonicalSequence<StableScopeFact> scopes;
  CanonicalSequence<StableNodeScopeFact> nodeScopes;
  CanonicalSequence<StableDeclarationFact> declarations;
  CanonicalSequence<StableImplementationOccurrenceFact> implementationOccurrences;
  CanonicalSequence<StableGenericParameterDeclarationFact> genericParameterDeclarations;
  CanonicalSequence<StableCallableParameterDeclarationFact> callableParameterDeclarations;
  CanonicalSequence<StableModuleAliasFact> moduleAliases;
  CanonicalSequence<StableImportFact> imports;
  CanonicalSequence<StableLocalExportFact> localExports;
  CanonicalNonEmptySequence<StableOwnerBodyQueryKey> bodyOwners;
  CanonicalSequence<StableFailedLookupFact> failedLookups;
};

BoundModuleSkeleton::~BoundModuleSkeleton() noexcept(false) = default;
BoundModuleSkeleton::BoundModuleSkeleton(BoundModuleSkeleton&&) noexcept = default;
BoundModuleSkeleton& BoundModuleSkeleton::operator=(BoundModuleSkeleton&&) noexcept = default;
BoundModuleSkeleton::BoundModuleSkeleton(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<BoundModuleSkeleton> BoundModuleSkeleton::from(
    identity::ModuleKey&& module, CanonicalSequence<StableScopeFact>&& scopes,
    CanonicalSequence<StableNodeScopeFact>&& nodeScopes,
    CanonicalSequence<StableDeclarationFact>&& declarations,
    CanonicalSequence<StableImplementationOccurrenceFact>&& implementationOccurrences,
    CanonicalSequence<StableGenericParameterDeclarationFact>&& genericParameterDeclarations,
    CanonicalSequence<StableCallableParameterDeclarationFact>&& callableParameterDeclarations,
    CanonicalSequence<StableModuleAliasFact>&& moduleAliases,
    CanonicalSequence<StableImportFact>&& imports,
    CanonicalSequence<StableLocalExportFact>&& localExports,
    CanonicalNonEmptySequence<StableOwnerBodyQueryKey>&& bodyOwners,
    CanonicalSequence<StableFailedLookupFact>&& failedLookups) {
  StableFactIndex scopeIndex(scopes.values().size());
  StableFactIndex declarationIndex(declarations.values().size());
  StableFactIndex occurrenceIndex(implementationOccurrences.values().size());
  if (!validScopeGraph(module, scopes.values(), scopeIndex)) { return zc::none; }
  for (const auto& value : declarations.values()) {
    if (!sameModule(module, value.queryKey().module()) ||
        find(scopeIndex, value.declaringScope()) == zc::none ||
        !declarationIndex.add(value.queryKey().encodeCanonical(), 0))
      return zc::none;
  }
  for (const auto& value : implementationOccurrences.values()) {
    if (!sameModule(module, value.occurrence().module()) ||
        find(scopeIndex, value.declaringScope()) == zc::none ||
        !occurrenceIndex.add(value.occurrence().encodeCanonical(), 0))
      return zc::none;
  }
  bool hasModuleBodyOwner = false;
  for (const auto& value : bodyOwners.values()) {
    if (!sameModule(module, value.module())) { return zc::none; }
    if (value.owner().kind() == StableBodyOwnerKind::Module) {
      hasModuleBodyOwner = true;
    } else if (findDefinition(declarationIndex, module,
                              ZC_ASSERT_NONNULL(value.owner().definitionKey())) == zc::none)
      return zc::none;
  }
  if (!hasModuleBodyOwner) { return zc::none; }
  for (const auto& scope : scopes.values()) {
    const auto& owner = scope.owner().value();
    if (owner.is<StableDefinitionScope>() &&
        find(declarationIndex, owner.get<StableDefinitionScope>().definition) == zc::none)
      return zc::none;
    if (owner.is<StableImplementationOccurrenceScope>() &&
        find(occurrenceIndex, owner.get<StableImplementationOccurrenceScope>().occurrence) ==
            zc::none)
      return zc::none;
  }
  for (size_t position = 0; position < nodeScopes.values().size(); ++position) {
    const auto& value = nodeScopes.values()[position];
    if (!sameModule(module, moduleOf(value.root())) ||
        find(scopeIndex, value.scope()) == zc::none ||
        (position != 0 && value.root() == nodeScopes.values()[position - 1].root() &&
         value.nodePath() == nodeScopes.values()[position - 1].nodePath()))
      return zc::none;
  }
  for (size_t position = 0; position < genericParameterDeclarations.values().size(); ++position) {
    const auto& value = genericParameterDeclarations.values()[position];
    const auto& owner = value.record().owner();
    const bool definitionExists =
        owner.kind() == identity::StableGenericParameterOwnerKind::Definition &&
        findDefinition(declarationIndex, module, ZC_ASSERT_NONNULL(owner.definitionKey())) !=
            zc::none;
    bool implementationExists =
        owner.kind() == identity::StableGenericParameterOwnerKind::Implementation;
    if (implementationExists) {
      const auto& site = value.headerSite().value().get<ImplementationOccurrenceSite>().site;
      auto occurrence = ZC_ASSERT_NONNULL(
          StableImplementationOccurrenceQueryKey::from(module.clone(), site.clone()));
      implementationExists = find(occurrenceIndex, occurrence) != zc::none;
    }
    if (!sameModule(module, value.queryKey().module()) ||
        find(scopeIndex, value.declaringScope()) == zc::none ||
        (!definitionExists && !implementationExists) ||
        (position != 0 &&
         value.queryKey() == genericParameterDeclarations.values()[position - 1].queryKey() &&
         value.headerSite() == genericParameterDeclarations.values()[position - 1].headerSite()))
      return zc::none;
  }
  for (size_t position = 0; position < callableParameterDeclarations.values().size(); ++position) {
    const auto& value = callableParameterDeclarations.values()[position];
    if (!sameModule(module, value.queryKey().module()) ||
        find(scopeIndex, value.declaringScope()) == zc::none ||
        findDefinition(declarationIndex, module, value.record().owner()) == zc::none ||
        (position != 0 &&
         value.queryKey() == callableParameterDeclarations.values()[position - 1].queryKey()))
      return zc::none;
  }
  StableFactIndex importIndex(moduleAliases.values().size() + imports.values().size());
  for (const auto& value : moduleAliases.values()) {
    if (!sameModule(module, value.queryKey().requester()) ||
        find(scopeIndex, value.declaringScope()) == zc::none ||
        find(declarationIndex, value.alias()) == zc::none ||
        !importIndex.add(value.queryKey().encodeCanonical(), 0))
      return zc::none;
  }
  for (const auto& value : imports.values()) {
    if (!sameModule(module, value.queryKey().requester()) ||
        find(scopeIndex, value.declaringScope()) == zc::none ||
        !importIndex.add(value.queryKey().encodeCanonical(), 0))
      return zc::none;
  }
  for (size_t position = 0; position < localExports.values().size(); ++position) {
    const auto& value = localExports.values()[position];
    if (!sameModule(module, value.declaringModule()) ||
        (position != 0 && value.exportPath() == localExports.values()[position - 1].exportPath() &&
         value.name().nameSpace() == localExports.values()[position - 1].name().nameSpace() &&
         value.name().name() == localExports.values()[position - 1].name().name()))
      return zc::none;
  }
  for (size_t position = 0; position < failedLookups.values().size(); ++position) {
    const auto& value = failedLookups.values()[position];
    const auto& owner = value.owner().value();
    if (!sameModule(module, moduleOf(value.owner())) || owner.is<BinderBodyQueryOwner>() ||
        (position != 0 && value.owner() == failedLookups.values()[position - 1].owner() &&
         value.usePath() == failedLookups.values()[position - 1].usePath()))
      return zc::none;
    if (owner.is<BinderDefinitionHeaderQueryOwner>() &&
        find(declarationIndex, owner.get<BinderDefinitionHeaderQueryOwner>().definition) ==
            zc::none)
      return zc::none;
    if (owner.is<BinderImplementationHeaderQueryOwner>() &&
        find(occurrenceIndex, owner.get<BinderImplementationHeaderQueryOwner>().implementation) ==
            zc::none)
      return zc::none;
  }
  return BoundModuleSkeleton(zc::heap<Impl>(
      Impl{zc::mv(module), zc::mv(scopes), zc::mv(nodeScopes), zc::mv(declarations),
           zc::mv(implementationOccurrences), zc::mv(genericParameterDeclarations),
           zc::mv(callableParameterDeclarations), zc::mv(moduleAliases), zc::mv(imports),
           zc::mv(localExports), zc::mv(bodyOwners), zc::mv(failedLookups)}));
}
BoundModuleSkeleton BoundModuleSkeleton::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->module.clone(), impl->scopes.clone(), impl->nodeScopes.clone(),
           impl->declarations.clone(), impl->implementationOccurrences.clone(),
           impl->genericParameterDeclarations.clone(), impl->callableParameterDeclarations.clone(),
           impl->moduleAliases.clone(), impl->imports.clone(), impl->localExports.clone(),
           impl->bodyOwners.clone(), impl->failedLookups.clone()));
}
const identity::ModuleKey& BoundModuleSkeleton::module() const noexcept { return impl->module; }
#define ZOM_DEFINE_SKELETON_ACCESSOR(Type, Name) \
  const Type& BoundModuleSkeleton::Name() const noexcept { return impl->Name; }
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableScopeFact>, scopes)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableNodeScopeFact>, nodeScopes)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableDeclarationFact>, declarations)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableImplementationOccurrenceFact>,
                             implementationOccurrences)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableGenericParameterDeclarationFact>,
                             genericParameterDeclarations)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableCallableParameterDeclarationFact>,
                             callableParameterDeclarations)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableModuleAliasFact>, moduleAliases)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableImportFact>, imports)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableLocalExportFact>, localExports)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalNonEmptySequence<StableOwnerBodyQueryKey>, bodyOwners)
ZOM_DEFINE_SKELETON_ACCESSOR(CanonicalSequence<StableFailedLookupFact>, failedLookups)
#undef ZOM_DEFINE_SKELETON_ACCESSOR
bool BoundModuleSkeleton::operator==(const BoundModuleSkeleton& other) const {
  return sameModule(impl->module, other.impl->module) && impl->scopes == other.impl->scopes &&
         impl->nodeScopes == other.impl->nodeScopes &&
         impl->declarations == other.impl->declarations &&
         impl->implementationOccurrences == other.impl->implementationOccurrences &&
         impl->genericParameterDeclarations == other.impl->genericParameterDeclarations &&
         impl->callableParameterDeclarations == other.impl->callableParameterDeclarations &&
         impl->moduleAliases == other.impl->moduleAliases && impl->imports == other.impl->imports &&
         impl->localExports == other.impl->localExports &&
         impl->bodyOwners == other.impl->bodyOwners &&
         impl->failedLookups == other.impl->failedLookups;
}

struct StableHeaderGenericParameter::Impl final {
  identity::GenericParameterKey key;
  identity::GenericParameterIdentityRecord record;
  StableHeaderSite site;
  identity::DeclaredDefinitionName name;
  uint32_t ordinal;
};

StableHeaderGenericParameter::~StableHeaderGenericParameter() noexcept(false) = default;
StableHeaderGenericParameter::StableHeaderGenericParameter(
    StableHeaderGenericParameter&&) noexcept = default;
StableHeaderGenericParameter& StableHeaderGenericParameter::operator=(
    StableHeaderGenericParameter&&) noexcept = default;
StableHeaderGenericParameter::StableHeaderGenericParameter(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableHeaderGenericParameter> StableHeaderGenericParameter::from(
    identity::GenericParameterKey&& key, identity::GenericParameterIdentityRecord&& record,
    StableHeaderSite&& site, identity::DeclaredDefinitionName&& name, uint32_t ordinal) {
  if (key != identity::GenericParameterKey::compute(record) || ordinal != record.ordinal()) {
    return zc::none;
  }
  const auto& owner = record.owner();
  if ((site.value().is<DefinitionAuthoritySite>() &&
       owner.kind() != identity::StableGenericParameterOwnerKind::Definition) ||
      (site.value().is<ImplementationOccurrenceSite>() &&
       (owner.kind() != identity::StableGenericParameterOwnerKind::Implementation ||
        ZC_ASSERT_NONNULL(owner.implKey()) !=
            site.value().get<ImplementationOccurrenceSite>().site.implementation()))) {
    return zc::none;
  }
  return StableHeaderGenericParameter(
      zc::heap<Impl>(Impl{zc::mv(key), zc::mv(record), zc::mv(site), zc::mv(name), ordinal}));
}

StableHeaderGenericParameter StableHeaderGenericParameter::clone() const {
  return StableHeaderGenericParameter(
      zc::heap<Impl>(Impl{impl->key.clone(), impl->record.clone(), impl->site.clone(),
                          impl->name.clone(), impl->ordinal}));
}

const identity::GenericParameterKey& StableHeaderGenericParameter::key() const noexcept {
  return impl->key;
}
const identity::GenericParameterIdentityRecord& StableHeaderGenericParameter::record()
    const noexcept {
  return impl->record;
}
const StableHeaderSite& StableHeaderGenericParameter::site() const noexcept { return impl->site; }
const identity::DeclaredDefinitionName& StableHeaderGenericParameter::name() const noexcept {
  return impl->name;
}
uint32_t StableHeaderGenericParameter::ordinal() const noexcept { return impl->ordinal; }

bool StableHeaderGenericParameter::operator==(const StableHeaderGenericParameter& other) const {
  return impl->key == other.impl->key &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->site == other.impl->site && impl->name == other.impl->name &&
         impl->ordinal == other.impl->ordinal;
}

struct StableHeaderCallableParameter::Impl final {
  identity::CallableParameterKey key;
  identity::CallableParameterIdentityRecord record;
  StableHeaderSite site;
  zc::Maybe<identity::DeclaredDefinitionName> name;
  identity::CallableParameterPosition position;
};

StableHeaderCallableParameter::~StableHeaderCallableParameter() noexcept(false) = default;
StableHeaderCallableParameter::StableHeaderCallableParameter(
    StableHeaderCallableParameter&&) noexcept = default;
StableHeaderCallableParameter& StableHeaderCallableParameter::operator=(
    StableHeaderCallableParameter&&) noexcept = default;
StableHeaderCallableParameter::StableHeaderCallableParameter(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableHeaderCallableParameter> StableHeaderCallableParameter::from(
    identity::CallableParameterKey&& key, identity::CallableParameterIdentityRecord&& record,
    StableHeaderSite&& site, zc::Maybe<identity::DeclaredDefinitionName>&& name,
    identity::CallableParameterPosition position) {
  if (key != identity::CallableParameterKey::compute(record) ||
      !samePosition(position, record.position()) || !site.value().is<DefinitionAuthoritySite>()) {
    return zc::none;
  }
  const bool isReceiver = position.kind() == identity::CallableParameterPositionKind::Receiver;
  if ((isReceiver && name != zc::none) || (!isReceiver && name == zc::none)) { return zc::none; }
  return StableHeaderCallableParameter(
      zc::heap<Impl>(Impl{zc::mv(key), zc::mv(record), zc::mv(site), zc::mv(name), position}));
}

StableHeaderCallableParameter StableHeaderCallableParameter::clone() const {
  return StableHeaderCallableParameter(
      zc::heap<Impl>(Impl{impl->key.clone(), impl->record.clone(), impl->site.clone(),
                          cloneMaybe(impl->name), impl->position}));
}

const identity::CallableParameterKey& StableHeaderCallableParameter::key() const noexcept {
  return impl->key;
}
const identity::CallableParameterIdentityRecord& StableHeaderCallableParameter::record()
    const noexcept {
  return impl->record;
}
const StableHeaderSite& StableHeaderCallableParameter::site() const noexcept { return impl->site; }
const zc::Maybe<identity::DeclaredDefinitionName>& StableHeaderCallableParameter::name()
    const noexcept {
  return impl->name;
}
identity::CallableParameterPosition StableHeaderCallableParameter::position() const noexcept {
  return impl->position;
}

bool StableHeaderCallableParameter::operator==(const StableHeaderCallableParameter& other) const {
  return impl->key == other.impl->key &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->site == other.impl->site && sameMaybe(impl->name, other.impl->name) &&
         samePosition(impl->position, other.impl->position);
}

struct StableDefinitionHeader::Impl final {
  StableDefinitionQueryKey queryKey;
  identity::DefinitionIdentityRecord record;
  IdentitySyntaxSiteKey authoritySite;
  identity::DefinitionKind kind;
  Namespace nameSpace;
  identity::DeclaredDefinitionName name;
  DefinitionActivation activation;
  zc::Maybe<MemberVisibility> visibility;
  DefinitionBodyDisposition bodyDisposition;
  CanonicalSequence<StableHeaderGenericParameter> genericParameters;
  CanonicalSequence<StableHeaderCallableParameter> callableParameters;
  CanonicalSequence<ScopeRole> declaredScopeRoles;
};

StableDefinitionHeader::~StableDefinitionHeader() noexcept(false) = default;
StableDefinitionHeader::StableDefinitionHeader(StableDefinitionHeader&&) noexcept = default;
StableDefinitionHeader& StableDefinitionHeader::operator=(StableDefinitionHeader&&) noexcept =
    default;
StableDefinitionHeader::StableDefinitionHeader(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableDefinitionHeader> StableDefinitionHeader::from(
    StableDefinitionQueryKey&& queryKey, identity::DefinitionIdentityRecord&& record,
    IdentitySyntaxSiteKey&& authoritySite, identity::DefinitionKind kind, Namespace nameSpace,
    identity::DeclaredDefinitionName&& name, DefinitionActivation activation,
    zc::Maybe<MemberVisibility>&& visibility, DefinitionBodyDisposition bodyDisposition,
    CanonicalSequence<StableHeaderGenericParameter>&& genericParameters,
    CanonicalSequence<StableHeaderCallableParameter>&& callableParameters,
    CanonicalSequence<ScopeRole>&& declaredScopeRoles) {
  if (!sameModule(queryKey.module(), record.module()) ||
      queryKey.definition() != identity::DefinitionKey::compute(record) ||
      !sameModule(queryKey.module(), authoritySite.module()) || kind != record.kind() ||
      static_cast<uint8_t>(nameSpace) != static_cast<uint8_t>(record.nameSpace()) ||
      name.text() != record.name() ||
      !inClosedRange(activation, DefinitionActivation::ModuleSkeleton,
                     DefinitionActivation::LoopPattern) ||
      !isStableBindingValue(bodyDisposition) ||
      !validGenericParameters(genericParameters.values(), queryKey.definition(), authoritySite) ||
      !validCallableParameters(callableParameters.values(), queryKey.definition(), authoritySite) ||
      !validScopeRoles(declaredScopeRoles.values())) {
    return zc::none;
  }
  ZC_IF_SOME(value, visibility) {
    if (!inClosedRange(value, MemberVisibility::Public, MemberVisibility::Protected)) {
      return zc::none;
    }
  }
  return StableDefinitionHeader(zc::heap<Impl>(
      Impl{zc::mv(queryKey), zc::mv(record), zc::mv(authoritySite), kind, nameSpace, zc::mv(name),
           activation, zc::mv(visibility), bodyDisposition, zc::mv(genericParameters),
           zc::mv(callableParameters), zc::mv(declaredScopeRoles)}));
}

StableDefinitionHeader StableDefinitionHeader::clone() const {
  return StableDefinitionHeader(zc::heap<Impl>(
      Impl{impl->queryKey.clone(), impl->record.clone(), impl->authoritySite.clone(), impl->kind,
           impl->nameSpace, impl->name.clone(), impl->activation, cloneMaybe(impl->visibility),
           impl->bodyDisposition, impl->genericParameters.clone(), impl->callableParameters.clone(),
           impl->declaredScopeRoles.clone()}));
}

const StableDefinitionQueryKey& StableDefinitionHeader::queryKey() const noexcept {
  return impl->queryKey;
}
const identity::DefinitionIdentityRecord& StableDefinitionHeader::record() const noexcept {
  return impl->record;
}
const IdentitySyntaxSiteKey& StableDefinitionHeader::authoritySite() const noexcept {
  return impl->authoritySite;
}
identity::DefinitionKind StableDefinitionHeader::kind() const noexcept { return impl->kind; }
Namespace StableDefinitionHeader::nameSpace() const noexcept { return impl->nameSpace; }
const identity::DeclaredDefinitionName& StableDefinitionHeader::name() const noexcept {
  return impl->name;
}
DefinitionActivation StableDefinitionHeader::activation() const noexcept {
  return impl->activation;
}
const zc::Maybe<MemberVisibility>& StableDefinitionHeader::visibility() const noexcept {
  return impl->visibility;
}
DefinitionBodyDisposition StableDefinitionHeader::bodyDisposition() const noexcept {
  return impl->bodyDisposition;
}
const CanonicalSequence<StableHeaderGenericParameter>& StableDefinitionHeader::genericParameters()
    const noexcept {
  return impl->genericParameters;
}
const CanonicalSequence<StableHeaderCallableParameter>& StableDefinitionHeader::callableParameters()
    const noexcept {
  return impl->callableParameters;
}
const CanonicalSequence<ScopeRole>& StableDefinitionHeader::declaredScopeRoles() const noexcept {
  return impl->declaredScopeRoles;
}

bool StableDefinitionHeader::operator==(const StableDefinitionHeader& other) const {
  return impl->queryKey == other.impl->queryKey &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->authoritySite.sameAs(other.impl->authoritySite) && impl->kind == other.impl->kind &&
         impl->nameSpace == other.impl->nameSpace && impl->name == other.impl->name &&
         impl->activation == other.impl->activation &&
         sameMaybe(impl->visibility, other.impl->visibility) &&
         impl->bodyDisposition == other.impl->bodyDisposition &&
         impl->genericParameters == other.impl->genericParameters &&
         impl->callableParameters == other.impl->callableParameters &&
         impl->declaredScopeRoles == other.impl->declaredScopeRoles;
}

struct StableImplementationOccurrenceHeader::Impl final {
  StableImplementationOccurrenceQueryKey queryKey;
  StableImplementationQueryKey authority;
  identity::ImplIdentityRecord record;
  CanonicalSequence<StableHeaderGenericParameter> genericParameters;
  CanonicalSequence<ScopeRole> declaredScopeRoles;
  ImplementationSourceForm sourceForm;
};

StableImplementationOccurrenceHeader::~StableImplementationOccurrenceHeader() noexcept(false) =
    default;
StableImplementationOccurrenceHeader::StableImplementationOccurrenceHeader(
    StableImplementationOccurrenceHeader&&) noexcept = default;
StableImplementationOccurrenceHeader& StableImplementationOccurrenceHeader::operator=(
    StableImplementationOccurrenceHeader&&) noexcept = default;
StableImplementationOccurrenceHeader::StableImplementationOccurrenceHeader(
    zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableImplementationOccurrenceHeader> StableImplementationOccurrenceHeader::from(
    StableImplementationOccurrenceQueryKey&& queryKey, StableImplementationQueryKey&& authority,
    identity::ImplIdentityRecord&& record,
    CanonicalSequence<StableHeaderGenericParameter>&& genericParameters,
    CanonicalSequence<ScopeRole>&& declaredScopeRoles, ImplementationSourceForm sourceForm) {
  if (!sameModule(queryKey.module(), authority.module()) ||
      !sameModule(queryKey.module(), record.module()) ||
      queryKey.occurrence().implementation() != authority.implementation() ||
      authority.implementation() != identity::ImplKey::compute(record) ||
      !validImplementationGenericParameters(genericParameters.values(), authority.implementation(),
                                            queryKey.occurrence()) ||
      !validScopeRoles(declaredScopeRoles.values()) || !isStableBindingValue(sourceForm)) {
    return zc::none;
  }
  return StableImplementationOccurrenceHeader(
      zc::heap<Impl>(Impl{zc::mv(queryKey), zc::mv(authority), zc::mv(record),
                          zc::mv(genericParameters), zc::mv(declaredScopeRoles), sourceForm}));
}

StableImplementationOccurrenceHeader StableImplementationOccurrenceHeader::clone() const {
  return StableImplementationOccurrenceHeader(zc::heap<Impl>(
      Impl{impl->queryKey.clone(), impl->authority.clone(), impl->record.clone(),
           impl->genericParameters.clone(), impl->declaredScopeRoles.clone(), impl->sourceForm}));
}

const StableImplementationOccurrenceQueryKey& StableImplementationOccurrenceHeader::queryKey()
    const noexcept {
  return impl->queryKey;
}
const StableImplementationQueryKey& StableImplementationOccurrenceHeader::authority()
    const noexcept {
  return impl->authority;
}
const identity::ImplIdentityRecord& StableImplementationOccurrenceHeader::record() const noexcept {
  return impl->record;
}
const CanonicalSequence<StableHeaderGenericParameter>&
StableImplementationOccurrenceHeader::genericParameters() const noexcept {
  return impl->genericParameters;
}
const CanonicalSequence<ScopeRole>& StableImplementationOccurrenceHeader::declaredScopeRoles()
    const noexcept {
  return impl->declaredScopeRoles;
}
ImplementationSourceForm StableImplementationOccurrenceHeader::sourceForm() const noexcept {
  return impl->sourceForm;
}

bool StableImplementationOccurrenceHeader::operator==(
    const StableImplementationOccurrenceHeader& other) const {
  return impl->queryKey == other.impl->queryKey && impl->authority == other.impl->authority &&
         stable_binding_detail::sameElement(impl->record, other.impl->record) &&
         impl->genericParameters == other.impl->genericParameters &&
         impl->declaredScopeRoles == other.impl->declaredScopeRoles &&
         impl->sourceForm == other.impl->sourceForm;
}

}  // namespace zomlang::compiler::binder
