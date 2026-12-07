// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/stable/stable-binding-facts.h"

#include "compiler/binder/stable/stable-binding-facts-internal.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::binder {

using stable_binding_detail::cloneMaybe;
using stable_binding_detail::inClosedRange;
using stable_binding_detail::moduleOf;
using stable_binding_detail::sameMaybe;
using stable_binding_detail::sameModule;

namespace {

inline constexpr size_t kStableBindingFactEntityCount = 0
#define ZOM_STABLE_BINDING_RECORD(...) +1
#define ZOM_STABLE_BINDING_NESTED_RECORD(...) +1
#define ZOM_STABLE_BINDING_SUM(...) +1
#define ZOM_STABLE_BINDING_RUNTIME_SUM(...) +1
#include "compiler/binder/stable-binding-schema.def"
    ;
#undef ZOM_STABLE_BINDING_RUNTIME_SUM
#undef ZOM_STABLE_BINDING_SUM
#undef ZOM_STABLE_BINDING_NESTED_RECORD
#undef ZOM_STABLE_BINDING_RECORD

static_assert(kStableBindingFactEntityCount != 0);

}  // namespace

namespace stable_binding_detail {

const identity::ModuleKey& moduleOf(const StableScopeOwnerKey& owner) {
  const auto& value = owner.value();
  if (value.is<StableModuleScope>()) { return value.get<StableModuleScope>().module; }
  if (value.is<StableDefinitionScope>()) {
    return value.get<StableDefinitionScope>().definition.module();
  }
  if (value.is<StableImplementationOccurrenceScope>()) {
    return value.get<StableImplementationOccurrenceScope>().occurrence.module();
  }
  return value.get<StableBodyScope>().owner.module();
}

}  // namespace stable_binding_detail

bool isStableBindingValue(DefinitionBodyDisposition value) noexcept {
  return inClosedRange(value, DefinitionBodyDisposition::NoExecutableBody,
                       DefinitionBodyDisposition::ExecutableBody);
}

bool isStableBindingValue(ImplementationSourceForm value) noexcept {
  return inClosedRange(value, ImplementationSourceForm::Ordinary,
                       ImplementationSourceForm::BodylessMarker);
}

bool isStableBindingValue(ScopeRole value) noexcept {
  return inClosedRange(value, ScopeRole::Declaration, ScopeRole::Implementation);
}

bool isStableBindingValue(ScopeKind value) noexcept {
  return inClosedRange(value, ScopeKind::Module, ScopeKind::UnsafeBlock);
}

bool isStableBindingValue(ControlTransferKind value) noexcept {
  return inClosedRange(value, ControlTransferKind::Break, ControlTransferKind::Continue);
}
bool isStableBindingValue(StableExplicitCaptureMode value) noexcept {
  return inClosedRange(value, StableExplicitCaptureMode::ByValue, StableExplicitCaptureMode::This);
}

#define ZOM_DEFINE_STABLE_ROUTED_KEY(Name, OwnerType, OwnerName, KeyType, KeyName)            \
  Name::Name(OwnerType&& OwnerName, KeyType&& KeyName) noexcept                               \
      : OwnerName##Field(zc::mv(OwnerName)), KeyName##Field(zc::mv(KeyName)) {}               \
  Name Name::clone() const { return Name(OwnerName##Field.clone(), KeyName##Field.clone()); } \
  const OwnerType& Name::OwnerName() const noexcept { return OwnerName##Field; }              \
  const KeyType& Name::KeyName() const noexcept { return KeyName##Field; }                    \
  bool Name::operator==(const Name& other) const {                                            \
    return stable_binding_detail::sameElement(OwnerName##Field, other.OwnerName##Field) &&    \
           stable_binding_detail::sameElement(KeyName##Field, other.KeyName##Field);          \
  }

ZOM_DEFINE_STABLE_ROUTED_KEY(StableDefinitionQueryKey, identity::ModuleKey, module,
                             identity::DefinitionKey, definition)
ZOM_DEFINE_STABLE_ROUTED_KEY(StableImplementationQueryKey, identity::ModuleKey, module,
                             identity::ImplKey, implementation)
ZOM_DEFINE_STABLE_ROUTED_KEY(StableImplementationOccurrenceQueryKey, identity::ModuleKey, module,
                             ImplSourceOccurrenceKey, occurrence)
ZOM_DEFINE_STABLE_ROUTED_KEY(StableGenericParameterQueryKey, identity::ModuleKey, module,
                             identity::GenericParameterKey, parameter)
ZOM_DEFINE_STABLE_ROUTED_KEY(StableCallableParameterQueryKey, identity::ModuleKey, module,
                             identity::CallableParameterKey, parameter)
ZOM_DEFINE_STABLE_ROUTED_KEY(StableSemanticImportQueryKey, identity::ModuleKey, requester,
                             identity::ImportBindingKey, binding)
ZOM_DEFINE_STABLE_ROUTED_KEY(StableOwnerBodyQueryKey, identity::ModuleKey, module,
                             StableBodyOwnerKey, owner)

#undef ZOM_DEFINE_STABLE_ROUTED_KEY

StableDefinitionQueryKey StableDefinitionQueryKey::from(identity::ModuleKey&& module,
                                                        identity::DefinitionKey&& definition) {
  return StableDefinitionQueryKey(zc::mv(module), zc::mv(definition));
}

StableImplementationQueryKey StableImplementationQueryKey::from(
    identity::ModuleKey&& module, identity::ImplKey&& implementation) {
  return StableImplementationQueryKey(zc::mv(module), zc::mv(implementation));
}

zc::Maybe<StableImplementationOccurrenceQueryKey> StableImplementationOccurrenceQueryKey::from(
    identity::ModuleKey&& module, ImplSourceOccurrenceKey&& occurrence) {
  if (!sameModule(module, occurrence.site().module())) { return zc::none; }
  StableImplementationOccurrenceQueryKey result(zc::mv(module), zc::mv(occurrence));
  if (result.encodeCanonical().size() > 65536) { return zc::none; }
  return zc::mv(result);
}

StableGenericParameterQueryKey StableGenericParameterQueryKey::from(
    identity::ModuleKey&& module, identity::GenericParameterKey&& parameter) {
  return StableGenericParameterQueryKey(zc::mv(module), zc::mv(parameter));
}

StableCallableParameterQueryKey StableCallableParameterQueryKey::from(
    identity::ModuleKey&& module, identity::CallableParameterKey&& parameter) {
  return StableCallableParameterQueryKey(zc::mv(module), zc::mv(parameter));
}

zc::Maybe<StableSemanticImportQueryKey> StableSemanticImportQueryKey::from(
    identity::ModuleKey&& requester, identity::ImportBindingKey&& binding) {
  if (!sameModule(requester, binding.requester())) { return zc::none; }
  StableSemanticImportQueryKey result(zc::mv(requester), zc::mv(binding));
  if (result.encodeCanonical().size() > 65536) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<StableOwnerBodyQueryKey> StableOwnerBodyQueryKey::from(identity::ModuleKey&& module,
                                                                 StableBodyOwnerKey&& owner) {
  ZC_IF_SOME(ownerModule, owner.moduleKey()) {
    if (!sameModule(module, ownerModule)) { return zc::none; }
  }
  StableOwnerBodyQueryKey result(zc::mv(module), zc::mv(owner));
  if (result.encodeCanonical().size() > 65536) { return zc::none; }
  return zc::mv(result);
}

StableExportedBindingQueryKey::StableExportedBindingQueryKey(identity::ModuleKey&& module,
                                                             BindingNameKey&& name) noexcept
    : moduleField(zc::mv(module)), nameField(zc::mv(name)) {}

StableExportedBindingQueryKey StableExportedBindingQueryKey::from(identity::ModuleKey&& module,
                                                                  BindingNameKey&& name) {
  return StableExportedBindingQueryKey(zc::mv(module), zc::mv(name));
}

StableExportedBindingQueryKey StableExportedBindingQueryKey::clone() const {
  return from(moduleField.clone(), nameField.clone());
}
const identity::ModuleKey& StableExportedBindingQueryKey::module() const noexcept {
  return moduleField;
}
const BindingNameKey& StableExportedBindingQueryKey::name() const noexcept { return nameField; }
bool StableExportedBindingQueryKey::operator==(const StableExportedBindingQueryKey& other) const {
  return sameModule(moduleField, other.moduleField) &&
         stable_binding_detail::sameElement(nameField, other.nameField);
}

StableHeaderSite::StableHeaderSite(StableHeaderSiteValue&& value) noexcept
    : valueField(zc::mv(value)) {}

StableHeaderSite StableHeaderSite::definition(IdentitySyntaxSiteKey&& site) {
  return StableHeaderSite(StableHeaderSiteValue(DefinitionAuthoritySite{zc::mv(site)}));
}

StableHeaderSite StableHeaderSite::implementation(ImplSourceOccurrenceKey&& site) {
  return StableHeaderSite(StableHeaderSiteValue(ImplementationOccurrenceSite{zc::mv(site)}));
}

StableHeaderSite StableHeaderSite::clone() const {
  if (valueField.is<DefinitionAuthoritySite>()) {
    return definition(valueField.get<DefinitionAuthoritySite>().site.clone());
  }
  return implementation(valueField.get<ImplementationOccurrenceSite>().site.clone());
}

const StableHeaderSiteValue& StableHeaderSite::value() const noexcept { return valueField; }

bool StableHeaderSite::operator==(const StableHeaderSite& other) const {
  if (valueField.is<DefinitionAuthoritySite>()) {
    return other.valueField.is<DefinitionAuthoritySite>() &&
           valueField.get<DefinitionAuthoritySite>().site.sameAs(
               other.valueField.get<DefinitionAuthoritySite>().site);
  }
  return other.valueField.is<ImplementationOccurrenceSite>() &&
         valueField.get<ImplementationOccurrenceSite>().site.sameAs(
             other.valueField.get<ImplementationOccurrenceSite>().site);
}

StableScopeOwnerKey::StableScopeOwnerKey(StableScopeOwnerValue&& value) noexcept
    : valueField(zc::mv(value)) {}
StableScopeOwnerKey StableScopeOwnerKey::module(identity::ModuleKey&& module) {
  return StableScopeOwnerKey(StableScopeOwnerValue(StableModuleScope{zc::mv(module)}));
}
zc::Maybe<StableScopeOwnerKey> StableScopeOwnerKey::definition(
    StableDefinitionQueryKey&& definition, ScopeRole role) {
  if (!isStableBindingValue(role)) { return zc::none; }
  return StableScopeOwnerKey(
      StableScopeOwnerValue(StableDefinitionScope{zc::mv(definition), role}));
}
zc::Maybe<StableScopeOwnerKey> StableScopeOwnerKey::implementationOccurrence(
    StableImplementationOccurrenceQueryKey&& occurrence, ScopeRole role) {
  if (!isStableBindingValue(role)) { return zc::none; }
  return StableScopeOwnerKey(
      StableScopeOwnerValue(StableImplementationOccurrenceScope{zc::mv(occurrence), role}));
}
StableScopeOwnerKey StableScopeOwnerKey::body(StableOwnerBodyQueryKey&& owner,
                                              LocalSyntaxPath&& path) {
  return StableScopeOwnerKey(StableScopeOwnerValue(StableBodyScope{zc::mv(owner), zc::mv(path)}));
}
StableScopeOwnerKey StableScopeOwnerKey::clone() const {
  if (valueField.is<StableModuleScope>()) {
    return module(valueField.get<StableModuleScope>().module.clone());
  }
  if (valueField.is<StableDefinitionScope>()) {
    const auto& value = valueField.get<StableDefinitionScope>();
    return ZC_ASSERT_NONNULL(definition(value.definition.clone(), value.role));
  }
  if (valueField.is<StableImplementationOccurrenceScope>()) {
    const auto& value = valueField.get<StableImplementationOccurrenceScope>();
    return ZC_ASSERT_NONNULL(implementationOccurrence(value.occurrence.clone(), value.role));
  }
  const auto& value = valueField.get<StableBodyScope>();
  return body(value.owner.clone(), value.path.clone());
}
const StableScopeOwnerValue& StableScopeOwnerKey::value() const noexcept { return valueField; }
bool StableScopeOwnerKey::operator==(const StableScopeOwnerKey& other) const {
  if (valueField.is<StableModuleScope>()) {
    return other.valueField.is<StableModuleScope>() &&
           sameModule(valueField.get<StableModuleScope>().module,
                      other.valueField.get<StableModuleScope>().module);
  }
#define ZOM_SAME_SCOPE(Variant, First, Second)                                         \
  if (valueField.is<Variant>()) {                                                      \
    return other.valueField.is<Variant>() &&                                           \
           valueField.get<Variant>().First == other.valueField.get<Variant>().First && \
           valueField.get<Variant>().Second == other.valueField.get<Variant>().Second; \
  }
  ZOM_SAME_SCOPE(StableDefinitionScope, definition, role)
  ZOM_SAME_SCOPE(StableImplementationOccurrenceScope, occurrence, role)
  ZOM_SAME_SCOPE(StableBodyScope, owner, path)
#undef ZOM_SAME_SCOPE
  ZC_UNREACHABLE
}

StableScopeNameBucketQueryKey::StableScopeNameBucketQueryKey(StableScopeOwnerKey&& scope,
                                                             BindingNameKey&& name) noexcept
    : scopeField(zc::mv(scope)), nameField(zc::mv(name)) {}

zc::Maybe<StableScopeNameBucketQueryKey> StableScopeNameBucketQueryKey::from(
    StableScopeOwnerKey&& scope, BindingNameKey&& name) {
  if (scope.value().is<StableBodyScope>()) { return zc::none; }
  return StableScopeNameBucketQueryKey(zc::mv(scope), zc::mv(name));
}

StableScopeNameBucketQueryKey StableScopeNameBucketQueryKey::clone() const {
  return ZC_ASSERT_NONNULL(from(scopeField.clone(), nameField.clone()));
}

const StableScopeOwnerKey& StableScopeNameBucketQueryKey::scope() const noexcept {
  return scopeField;
}
const BindingNameKey& StableScopeNameBucketQueryKey::name() const noexcept { return nameField; }
bool StableScopeNameBucketQueryKey::operator==(const StableScopeNameBucketQueryKey& other) const {
  return scopeField == other.scopeField && nameField.nameSpace() == other.nameField.nameSpace() &&
         nameField.name() == other.nameField.name();
}

StableNodeSyntaxRoot::StableNodeSyntaxRoot(StableNodeSyntaxRootValue&& value) noexcept
    : valueField(zc::mv(value)) {}
StableNodeSyntaxRoot StableNodeSyntaxRoot::moduleBody(identity::ModuleKey&& module) {
  return StableNodeSyntaxRoot(
      StableNodeSyntaxRootValue(StableModuleBodySyntaxRoot{zc::mv(module)}));
}
StableNodeSyntaxRoot StableNodeSyntaxRoot::definitionHeader(StableDefinitionQueryKey&& definition) {
  return StableNodeSyntaxRoot(
      StableNodeSyntaxRootValue(StableDefinitionHeaderSyntaxRoot{zc::mv(definition)}));
}
StableNodeSyntaxRoot StableNodeSyntaxRoot::implementationHeader(
    StableImplementationOccurrenceQueryKey&& occurrence) {
  return StableNodeSyntaxRoot(
      StableNodeSyntaxRootValue(StableImplementationHeaderSyntaxRoot{zc::mv(occurrence)}));
}
StableNodeSyntaxRoot StableNodeSyntaxRoot::clone() const {
#define ZOM_CLONE_SYNTAX_ROOT(Variant, Factory, Field) \
  if (valueField.is<Variant>()) { return Factory(valueField.get<Variant>().Field.clone()); }
  ZOM_CLONE_SYNTAX_ROOT(StableModuleBodySyntaxRoot, moduleBody, module)
  ZOM_CLONE_SYNTAX_ROOT(StableDefinitionHeaderSyntaxRoot, definitionHeader, definition)
#undef ZOM_CLONE_SYNTAX_ROOT
  return implementationHeader(
      valueField.get<StableImplementationHeaderSyntaxRoot>().occurrence.clone());
}
const StableNodeSyntaxRootValue& StableNodeSyntaxRoot::value() const noexcept { return valueField; }
bool StableNodeSyntaxRoot::operator==(const StableNodeSyntaxRoot& other) const {
#define ZOM_SAME_SYNTAX_ROOT(Variant, Field)                                          \
  if (valueField.is<Variant>()) {                                                     \
    return other.valueField.is<Variant>() &&                                          \
           stable_binding_detail::sameElement(valueField.get<Variant>().Field,        \
                                              other.valueField.get<Variant>().Field); \
  }
  ZOM_SAME_SYNTAX_ROOT(StableModuleBodySyntaxRoot, module)
  ZOM_SAME_SYNTAX_ROOT(StableDefinitionHeaderSyntaxRoot, definition)
  ZOM_SAME_SYNTAX_ROOT(StableImplementationHeaderSyntaxRoot, occurrence)
#undef ZOM_SAME_SYNTAX_ROOT
  ZC_UNREACHABLE
}

StableBindingTargetKey::StableBindingTargetKey(StableBindingTargetValue&& value) noexcept
    : valueField(zc::mv(value)) {}
#define ZOM_DEFINE_STABLE_TARGET_FACTORY(Method, Variant, Type)                      \
  StableBindingTargetKey StableBindingTargetKey::Method(Type&& value) {              \
    return StableBindingTargetKey(StableBindingTargetValue(Variant{zc::mv(value)})); \
  }
ZOM_DEFINE_STABLE_TARGET_FACTORY(definition, StableDefinitionBindingTarget,
                                 StableDefinitionQueryKey)
ZOM_DEFINE_STABLE_TARGET_FACTORY(implementation, StableImplementationBindingTarget,
                                 StableImplementationQueryKey)
ZOM_DEFINE_STABLE_TARGET_FACTORY(module, StableModuleBindingTarget, identity::ModuleKey)
ZOM_DEFINE_STABLE_TARGET_FACTORY(semanticImport, StableSemanticImportBindingTarget,
                                 StableSemanticImportQueryKey)
ZOM_DEFINE_STABLE_TARGET_FACTORY(genericParameter, StableGenericParameterBindingTarget,
                                 StableGenericParameterQueryKey)
ZOM_DEFINE_STABLE_TARGET_FACTORY(callableParameter, StableCallableParameterBindingTarget,
                                 StableCallableParameterQueryKey)
#undef ZOM_DEFINE_STABLE_TARGET_FACTORY
zc::Maybe<StableBindingTargetKey> StableBindingTargetKey::ownerLocal(
    StableOwnerBodyQueryKey&& owner, OwnerLocalBindingKey&& binding) {
  if (owner.owner() != binding.owner()) { return zc::none; }
  return StableBindingTargetKey(
      StableBindingTargetValue(StableOwnerLocalBindingTarget{zc::mv(owner), zc::mv(binding)}));
}
zc::Maybe<StableBindingTargetKey> StableBindingTargetKey::anonymousOwner(
    StableOwnerBodyQueryKey&& owner, AnonymousOwnerLocalKey&& binding) {
  if (owner.owner() != binding.owner()) { return zc::none; }
  return StableBindingTargetKey(
      StableBindingTargetValue(StableAnonymousOwnerBindingTarget{zc::mv(owner), zc::mv(binding)}));
}
StableBindingTargetKey StableBindingTargetKey::clone() const {
#define ZOM_CLONE_STABLE_TARGET(Variant, Factory, Field) \
  if (valueField.is<Variant>()) { return Factory(valueField.get<Variant>().Field.clone()); }
  ZOM_CLONE_STABLE_TARGET(StableDefinitionBindingTarget, definition, definition)
  ZOM_CLONE_STABLE_TARGET(StableImplementationBindingTarget, implementation, implementation)
  ZOM_CLONE_STABLE_TARGET(StableModuleBindingTarget, module, module)
  ZOM_CLONE_STABLE_TARGET(StableSemanticImportBindingTarget, semanticImport, import)
  if (valueField.is<StableOwnerLocalBindingTarget>()) {
    const auto& value = valueField.get<StableOwnerLocalBindingTarget>();
    return ZC_ASSERT_NONNULL(ownerLocal(value.owner.clone(), value.binding.clone()));
  }
  if (valueField.is<StableAnonymousOwnerBindingTarget>()) {
    const auto& value = valueField.get<StableAnonymousOwnerBindingTarget>();
    return ZC_ASSERT_NONNULL(anonymousOwner(value.owner.clone(), value.binding.clone()));
  }
  ZOM_CLONE_STABLE_TARGET(StableGenericParameterBindingTarget, genericParameter, parameter)
#undef ZOM_CLONE_STABLE_TARGET
  return callableParameter(
      valueField.get<StableCallableParameterBindingTarget>().parameter.clone());
}
const StableBindingTargetValue& StableBindingTargetKey::value() const noexcept {
  return valueField;
}
bool StableBindingTargetKey::operator==(const StableBindingTargetKey& other) const {
#define ZOM_SAME_TARGET(Variant, Field)                                               \
  if (valueField.is<Variant>()) {                                                     \
    return other.valueField.is<Variant>() &&                                          \
           stable_binding_detail::sameElement(valueField.get<Variant>().Field,        \
                                              other.valueField.get<Variant>().Field); \
  }
  ZOM_SAME_TARGET(StableDefinitionBindingTarget, definition)
  ZOM_SAME_TARGET(StableImplementationBindingTarget, implementation)
  ZOM_SAME_TARGET(StableModuleBindingTarget, module)
  ZOM_SAME_TARGET(StableSemanticImportBindingTarget, import)
#define ZOM_SAME_TARGET_PAIR(Variant)                                                    \
  if (valueField.is<Variant>()) {                                                        \
    return other.valueField.is<Variant>() &&                                             \
           valueField.get<Variant>().owner == other.valueField.get<Variant>().owner &&   \
           valueField.get<Variant>().binding == other.valueField.get<Variant>().binding; \
  }
  ZOM_SAME_TARGET_PAIR(StableOwnerLocalBindingTarget)
  ZOM_SAME_TARGET_PAIR(StableAnonymousOwnerBindingTarget)
#undef ZOM_SAME_TARGET_PAIR
  ZOM_SAME_TARGET(StableGenericParameterBindingTarget, parameter)
  ZOM_SAME_TARGET(StableCallableParameterBindingTarget, parameter)
#undef ZOM_SAME_TARGET
  ZC_UNREACHABLE
}

struct StableExportedBinding::Impl final {
  BindingNameKey name;
  StableBindingTargetKey binding;
  StableBindingTargetKey canonicalTarget;
  zc::Maybe<MemberVisibility> visibility;
  bool exported;
};

StableExportedBinding::~StableExportedBinding() noexcept(false) = default;
StableExportedBinding::StableExportedBinding(StableExportedBinding&&) noexcept = default;
StableExportedBinding& StableExportedBinding::operator=(StableExportedBinding&&) noexcept = default;
StableExportedBinding::StableExportedBinding(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableExportedBinding> StableExportedBinding::from(
    BindingNameKey&& name, StableBindingTargetKey&& binding,
    StableBindingTargetKey&& canonicalTarget, zc::Maybe<MemberVisibility>&& visibility,
    bool exported) {
  if (!exported) { return zc::none; }
  ZC_IF_SOME(value, visibility) {
    if (!inClosedRange(value, MemberVisibility::Public, MemberVisibility::Protected)) {
      return zc::none;
    }
  }
  return StableExportedBinding(zc::heap<Impl>(
      Impl{zc::mv(name), zc::mv(binding), zc::mv(canonicalTarget), zc::mv(visibility), exported}));
}

StableExportedBinding StableExportedBinding::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->name.clone(), impl->binding.clone(),
                                impl->canonicalTarget.clone(), cloneMaybe(impl->visibility),
                                impl->exported));
}
const BindingNameKey& StableExportedBinding::name() const noexcept { return impl->name; }
const StableBindingTargetKey& StableExportedBinding::binding() const noexcept {
  return impl->binding;
}
const StableBindingTargetKey& StableExportedBinding::canonicalTarget() const noexcept {
  return impl->canonicalTarget;
}
const zc::Maybe<MemberVisibility>& StableExportedBinding::visibility() const noexcept {
  return impl->visibility;
}
bool StableExportedBinding::exported() const noexcept { return impl->exported; }
bool StableExportedBinding::operator==(const StableExportedBinding& other) const {
  return impl->name.nameSpace() == other.impl->name.nameSpace() &&
         impl->name.name() == other.impl->name.name() && impl->binding == other.impl->binding &&
         impl->canonicalTarget == other.impl->canonicalTarget &&
         sameMaybe(impl->visibility, other.impl->visibility) &&
         impl->exported == other.impl->exported;
}

struct StableImportFact::Impl final {
  StableSemanticImportQueryKey queryKey;
  StableScopeOwnerKey declaringScope;
  StableBindingTargetKey target;
  StableBindingTargetKey canonicalTarget;
  Namespace nameSpace;
  BindingOrigin origin;
  zc::Maybe<MemberVisibility> visibility;
  bool exported;
};

StableImportFact::~StableImportFact() noexcept(false) = default;
StableImportFact::StableImportFact(StableImportFact&&) noexcept = default;
StableImportFact& StableImportFact::operator=(StableImportFact&&) noexcept = default;
StableImportFact::StableImportFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableImportFact> StableImportFact::from(
    StableSemanticImportQueryKey&& queryKey, StableScopeOwnerKey&& declaringScope,
    StableBindingTargetKey&& target, StableBindingTargetKey&& canonicalTarget, Namespace nameSpace,
    BindingOrigin origin, zc::Maybe<MemberVisibility>&& visibility, bool exported) {
  const bool reexport =
      queryKey.binding().operation() == identity::SemanticImportOperation::ForeignReexport;
  const bool validOrigin =
      reexport ? origin == BindingOrigin::ReexportAlias
               : origin == BindingOrigin::ImportAlias || origin == BindingOrigin::Prelude;
  if (!sameModule(queryKey.requester(), moduleOf(declaringScope)) ||
      static_cast<uint8_t>(nameSpace) !=
          static_cast<uint8_t>(queryKey.binding().localNamespace()) ||
      !validOrigin || exported != reexport) {
    return zc::none;
  }
  ZC_IF_SOME(value, visibility) {
    if (!inClosedRange(value, MemberVisibility::Public, MemberVisibility::Protected)) {
      return zc::none;
    }
  }
  return StableImportFact(zc::heap<Impl>(Impl{zc::mv(queryKey), zc::mv(declaringScope),
                                              zc::mv(target), zc::mv(canonicalTarget), nameSpace,
                                              origin, zc::mv(visibility), exported}));
}

StableImportFact StableImportFact::clone() const {
  return StableImportFact(
      zc::heap<Impl>(Impl{impl->queryKey.clone(), impl->declaringScope.clone(),
                          impl->target.clone(), impl->canonicalTarget.clone(), impl->nameSpace,
                          impl->origin, cloneMaybe(impl->visibility), impl->exported}));
}
const StableSemanticImportQueryKey& StableImportFact::queryKey() const noexcept {
  return impl->queryKey;
}
const StableScopeOwnerKey& StableImportFact::declaringScope() const noexcept {
  return impl->declaringScope;
}
const StableBindingTargetKey& StableImportFact::target() const noexcept { return impl->target; }
const StableBindingTargetKey& StableImportFact::canonicalTarget() const noexcept {
  return impl->canonicalTarget;
}
Namespace StableImportFact::nameSpace() const noexcept { return impl->nameSpace; }
BindingOrigin StableImportFact::origin() const noexcept { return impl->origin; }
const zc::Maybe<MemberVisibility>& StableImportFact::visibility() const noexcept {
  return impl->visibility;
}
bool StableImportFact::exported() const noexcept { return impl->exported; }
bool StableImportFact::operator==(const StableImportFact& other) const {
  return impl->queryKey == other.impl->queryKey &&
         impl->declaringScope == other.impl->declaringScope && impl->target == other.impl->target &&
         impl->canonicalTarget == other.impl->canonicalTarget &&
         impl->nameSpace == other.impl->nameSpace && impl->origin == other.impl->origin &&
         sameMaybe(impl->visibility, other.impl->visibility) &&
         impl->exported == other.impl->exported;
}

struct StableModuleAliasFact::Impl final {
  StableSemanticImportQueryKey queryKey;
  StableScopeOwnerKey declaringScope;
  StableDefinitionQueryKey alias;
  identity::ModuleKey canonicalModule;
  ModuleAliasExportNamesRevision targetExportNamesRevision;
};

StableModuleAliasFact::~StableModuleAliasFact() noexcept(false) = default;
StableModuleAliasFact::StableModuleAliasFact(StableModuleAliasFact&&) noexcept = default;
StableModuleAliasFact& StableModuleAliasFact::operator=(StableModuleAliasFact&&) noexcept = default;
StableModuleAliasFact::StableModuleAliasFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableModuleAliasFact> StableModuleAliasFact::from(
    StableSemanticImportQueryKey&& queryKey, StableScopeOwnerKey&& declaringScope,
    StableDefinitionQueryKey&& alias, identity::ModuleKey&& canonicalModule,
    ModuleAliasExportNamesRevision targetExportNamesRevision) {
  if (!sameModule(queryKey.requester(), moduleOf(declaringScope)) ||
      !sameModule(queryKey.requester(), alias.module()) ||
      queryKey.binding().operation() != identity::SemanticImportOperation::ModuleAlias ||
      queryKey.binding().sourceNamespace() != identity::DefinitionNamespace::Module ||
      queryKey.binding().localNamespace() != identity::DefinitionNamespace::Module) {
    return zc::none;
  }
  return StableModuleAliasFact(
      zc::heap<Impl>(Impl{zc::mv(queryKey), zc::mv(declaringScope), zc::mv(alias),
                          zc::mv(canonicalModule), targetExportNamesRevision}));
}

StableModuleAliasFact StableModuleAliasFact::clone() const {
  return StableModuleAliasFact(
      zc::heap<Impl>(Impl{impl->queryKey.clone(), impl->declaringScope.clone(), impl->alias.clone(),
                          impl->canonicalModule.clone(), impl->targetExportNamesRevision}));
}
const StableSemanticImportQueryKey& StableModuleAliasFact::queryKey() const noexcept {
  return impl->queryKey;
}
const StableScopeOwnerKey& StableModuleAliasFact::declaringScope() const noexcept {
  return impl->declaringScope;
}
const StableDefinitionQueryKey& StableModuleAliasFact::alias() const noexcept {
  return impl->alias;
}
const identity::ModuleKey& StableModuleAliasFact::canonicalModule() const noexcept {
  return impl->canonicalModule;
}
const ModuleAliasExportNamesRevision& StableModuleAliasFact::targetExportNamesRevision()
    const noexcept {
  return impl->targetExportNamesRevision;
}
bool StableModuleAliasFact::operator==(const StableModuleAliasFact& other) const {
  return impl->queryKey == other.impl->queryKey &&
         impl->declaringScope == other.impl->declaringScope && impl->alias == other.impl->alias &&
         sameModule(impl->canonicalModule, other.impl->canonicalModule) &&
         impl->targetExportNamesRevision.digest() == other.impl->targetExportNamesRevision.digest();
}

struct StableReexportStep::Impl final {
  identity::ModuleKey module;
  LocalSyntaxPath exportPath;
  StableBindingTargetKey binding;
  StableBindingTargetKey canonicalTarget;
};

StableReexportStep::~StableReexportStep() noexcept(false) = default;
StableReexportStep::StableReexportStep(StableReexportStep&&) noexcept = default;
StableReexportStep& StableReexportStep::operator=(StableReexportStep&&) noexcept = default;
StableReexportStep::StableReexportStep(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

StableReexportStep StableReexportStep::from(identity::ModuleKey&& module,
                                            LocalSyntaxPath&& exportPath,
                                            StableBindingTargetKey&& binding,
                                            StableBindingTargetKey&& canonicalTarget) {
  return StableReexportStep(zc::heap<Impl>(
      Impl{zc::mv(module), zc::mv(exportPath), zc::mv(binding), zc::mv(canonicalTarget)}));
}
StableReexportStep StableReexportStep::clone() const {
  return from(impl->module.clone(), impl->exportPath.clone(), impl->binding.clone(),
              impl->canonicalTarget.clone());
}
const identity::ModuleKey& StableReexportStep::module() const noexcept { return impl->module; }
const LocalSyntaxPath& StableReexportStep::exportPath() const noexcept { return impl->exportPath; }
const StableBindingTargetKey& StableReexportStep::binding() const noexcept { return impl->binding; }
const StableBindingTargetKey& StableReexportStep::canonicalTarget() const noexcept {
  return impl->canonicalTarget;
}
bool StableReexportStep::operator==(const StableReexportStep& other) const {
  return sameModule(impl->module, other.impl->module) &&
         impl->exportPath == other.impl->exportPath && impl->binding == other.impl->binding &&
         impl->canonicalTarget == other.impl->canonicalTarget;
}

struct StableLocalExportFact::Impl final {
  identity::ModuleKey declaringModule;
  LocalSyntaxPath exportPath;
  BindingNameKey name;
  StableBindingTargetKey binding;
  StableBindingTargetKey canonicalTarget;
  zc::Maybe<MemberVisibility> visibility;
  CanonicalSequence<StableReexportStep> reexportChain;
};

StableLocalExportFact::~StableLocalExportFact() noexcept(false) = default;
StableLocalExportFact::StableLocalExportFact(StableLocalExportFact&&) noexcept = default;
StableLocalExportFact& StableLocalExportFact::operator=(StableLocalExportFact&&) noexcept = default;
StableLocalExportFact::StableLocalExportFact(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}

zc::Maybe<StableLocalExportFact> StableLocalExportFact::from(
    identity::ModuleKey&& declaringModule, LocalSyntaxPath&& exportPath, BindingNameKey&& name,
    StableBindingTargetKey&& binding, StableBindingTargetKey&& canonicalTarget,
    zc::Maybe<MemberVisibility>&& visibility,
    CanonicalSequence<StableReexportStep>&& reexportChain) {
  ZC_IF_SOME(value, visibility) {
    if (!inClosedRange(value, MemberVisibility::Public, MemberVisibility::Protected)) {
      return zc::none;
    }
  }
  return StableLocalExportFact(zc::heap<Impl>(
      Impl{zc::mv(declaringModule), zc::mv(exportPath), zc::mv(name), zc::mv(binding),
           zc::mv(canonicalTarget), zc::mv(visibility), zc::mv(reexportChain)}));
}
StableLocalExportFact StableLocalExportFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->declaringModule.clone(), impl->exportPath.clone(),
                                impl->name.clone(), impl->binding.clone(),
                                impl->canonicalTarget.clone(), cloneMaybe(impl->visibility),
                                impl->reexportChain.clone()));
}
const identity::ModuleKey& StableLocalExportFact::declaringModule() const noexcept {
  return impl->declaringModule;
}
const LocalSyntaxPath& StableLocalExportFact::exportPath() const noexcept {
  return impl->exportPath;
}
const BindingNameKey& StableLocalExportFact::name() const noexcept { return impl->name; }
const StableBindingTargetKey& StableLocalExportFact::binding() const noexcept {
  return impl->binding;
}
const StableBindingTargetKey& StableLocalExportFact::canonicalTarget() const noexcept {
  return impl->canonicalTarget;
}
const zc::Maybe<MemberVisibility>& StableLocalExportFact::visibility() const noexcept {
  return impl->visibility;
}
const CanonicalSequence<StableReexportStep>& StableLocalExportFact::reexportChain() const noexcept {
  return impl->reexportChain;
}
bool StableLocalExportFact::operator==(const StableLocalExportFact& other) const {
  return sameModule(impl->declaringModule, other.impl->declaringModule) &&
         impl->exportPath == other.impl->exportPath &&
         impl->name.nameSpace() == other.impl->name.nameSpace() &&
         impl->name.name() == other.impl->name.name() && impl->binding == other.impl->binding &&
         impl->canonicalTarget == other.impl->canonicalTarget &&
         sameMaybe(impl->visibility, other.impl->visibility) &&
         impl->reexportChain == other.impl->reexportChain;
}

BinderQueryOwner::BinderQueryOwner(BinderQueryOwnerValue&& value) noexcept
    : valueField(zc::mv(value)) {}

#define ZOM_DEFINE_BINDER_QUERY_OWNER(Name, Variant, Field)                   \
  BinderQueryOwner BinderQueryOwner::Name(decltype(Variant::Field)&& value) { \
    return BinderQueryOwner(BinderQueryOwnerValue(Variant{zc::mv(value)}));   \
  }

ZOM_DEFINE_BINDER_QUERY_OWNER(module, BinderModuleQueryOwner, module)
ZOM_DEFINE_BINDER_QUERY_OWNER(definitionHeader, BinderDefinitionHeaderQueryOwner, definition)
ZOM_DEFINE_BINDER_QUERY_OWNER(implementationHeader, BinderImplementationHeaderQueryOwner,
                              implementation)
ZOM_DEFINE_BINDER_QUERY_OWNER(body, BinderBodyQueryOwner, body)

#undef ZOM_DEFINE_BINDER_QUERY_OWNER

BinderQueryOwner BinderQueryOwner::clone() const {
  if (valueField.is<BinderModuleQueryOwner>()) {
    return module(valueField.get<BinderModuleQueryOwner>().module.clone());
  }
  if (valueField.is<BinderDefinitionHeaderQueryOwner>()) {
    return definitionHeader(valueField.get<BinderDefinitionHeaderQueryOwner>().definition.clone());
  }
  if (valueField.is<BinderImplementationHeaderQueryOwner>()) {
    return implementationHeader(
        valueField.get<BinderImplementationHeaderQueryOwner>().implementation.clone());
  }
  return body(valueField.get<BinderBodyQueryOwner>().body.clone());
}

const BinderQueryOwnerValue& BinderQueryOwner::value() const noexcept { return valueField; }

bool BinderQueryOwner::operator==(const BinderQueryOwner& other) const {
#define ZOM_SAME_BINDER_QUERY_OWNER(Variant, Field)                                   \
  if (valueField.is<Variant>()) {                                                     \
    return other.valueField.is<Variant>() &&                                          \
           stable_binding_detail::sameElement(valueField.get<Variant>().Field,        \
                                              other.valueField.get<Variant>().Field); \
  }
  ZOM_SAME_BINDER_QUERY_OWNER(BinderModuleQueryOwner, module)
  ZOM_SAME_BINDER_QUERY_OWNER(BinderDefinitionHeaderQueryOwner, definition)
  ZOM_SAME_BINDER_QUERY_OWNER(BinderImplementationHeaderQueryOwner, implementation)
  ZOM_SAME_BINDER_QUERY_OWNER(BinderBodyQueryOwner, body)
#undef ZOM_SAME_BINDER_QUERY_OWNER
  ZC_UNREACHABLE
}

struct StableFailedLookupOutcome::Impl final {
  StableFailedLookupOutcomeValue value;
};

StableFailedLookupOutcome::~StableFailedLookupOutcome() noexcept(false) = default;
StableFailedLookupOutcome::StableFailedLookupOutcome(StableFailedLookupOutcome&&) noexcept =
    default;
StableFailedLookupOutcome& StableFailedLookupOutcome::operator=(
    StableFailedLookupOutcome&&) noexcept = default;
StableFailedLookupOutcome::StableFailedLookupOutcome(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

StableFailedLookupOutcome StableFailedLookupOutcome::missing() {
  return StableFailedLookupOutcome(
      zc::heap<Impl>(Impl{StableFailedLookupOutcomeValue(StableMissingLookupOutcome{})}));
}
StableFailedLookupOutcome StableFailedLookupOutcome::namespaceMismatch(
    CanonicalNonEmptySequence<Namespace>&& availableNamespaces) {
  return StableFailedLookupOutcome(zc::heap<Impl>(Impl{StableFailedLookupOutcomeValue(
      StableNamespaceMismatchLookupOutcome{zc::mv(availableNamespaces)})}));
}
zc::Maybe<StableFailedLookupOutcome> StableFailedLookupOutcome::ambiguous(
    CanonicalNonEmptySequence<StableBindingTargetKey>&& candidates) {
  if (candidates.values().size() < 2) { return zc::none; }
  return StableFailedLookupOutcome(zc::heap<Impl>(
      Impl{StableFailedLookupOutcomeValue(StableAmbiguousLookupOutcome{zc::mv(candidates)})}));
}
StableFailedLookupOutcome StableFailedLookupOutcome::clone() const {
  if (impl->value.is<StableMissingLookupOutcome>()) { return missing(); }
  if (impl->value.is<StableNamespaceMismatchLookupOutcome>()) {
    return namespaceMismatch(
        impl->value.get<StableNamespaceMismatchLookupOutcome>().availableNamespaces.clone());
  }
  return ZC_ASSERT_NONNULL(
      ambiguous(impl->value.get<StableAmbiguousLookupOutcome>().candidates.clone()));
}
const StableFailedLookupOutcomeValue& StableFailedLookupOutcome::value() const noexcept {
  return impl->value;
}
bool StableFailedLookupOutcome::operator==(const StableFailedLookupOutcome& other) const {
  if (impl->value.is<StableMissingLookupOutcome>()) {
    return other.impl->value.is<StableMissingLookupOutcome>();
  }
  if (impl->value.is<StableNamespaceMismatchLookupOutcome>()) {
    return other.impl->value.is<StableNamespaceMismatchLookupOutcome>() &&
           impl->value.get<StableNamespaceMismatchLookupOutcome>().availableNamespaces ==
               other.impl->value.get<StableNamespaceMismatchLookupOutcome>().availableNamespaces;
  }
  return other.impl->value.is<StableAmbiguousLookupOutcome>() &&
         impl->value.get<StableAmbiguousLookupOutcome>().candidates ==
             other.impl->value.get<StableAmbiguousLookupOutcome>().candidates;
}

struct StableFailedLookupFact::Impl final {
  BinderQueryOwner owner;
  LocalSyntaxPath usePath;
  Namespace nameSpace;
  identity::DeclaredDefinitionName name;
  StableFailedLookupOutcome outcome;
};

StableFailedLookupFact::~StableFailedLookupFact() noexcept(false) = default;
StableFailedLookupFact::StableFailedLookupFact(StableFailedLookupFact&&) noexcept = default;
StableFailedLookupFact& StableFailedLookupFact::operator=(StableFailedLookupFact&&) noexcept =
    default;
StableFailedLookupFact::StableFailedLookupFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableFailedLookupFact> StableFailedLookupFact::from(
    BinderQueryOwner&& owner, LocalSyntaxPath&& usePath, Namespace nameSpace,
    identity::DeclaredDefinitionName&& name, StableFailedLookupOutcome&& outcome) {
  if (!inClosedRange(nameSpace, Namespace::Value, Namespace::Attribute)) { return zc::none; }
  if (outcome.value().is<StableNamespaceMismatchLookupOutcome>()) {
    for (const auto available :
         outcome.value().get<StableNamespaceMismatchLookupOutcome>().availableNamespaces.values()) {
      if (available == nameSpace) { return zc::none; }
    }
  }
  return StableFailedLookupFact(zc::heap<Impl>(
      Impl{zc::mv(owner), zc::mv(usePath), nameSpace, zc::mv(name), zc::mv(outcome)}));
}
StableFailedLookupFact StableFailedLookupFact::clone() const {
  return ZC_ASSERT_NONNULL(from(impl->owner.clone(), impl->usePath.clone(), impl->nameSpace,
                                impl->name.clone(), impl->outcome.clone()));
}
const BinderQueryOwner& StableFailedLookupFact::owner() const noexcept { return impl->owner; }
const LocalSyntaxPath& StableFailedLookupFact::usePath() const noexcept { return impl->usePath; }
Namespace StableFailedLookupFact::nameSpace() const noexcept { return impl->nameSpace; }
const identity::DeclaredDefinitionName& StableFailedLookupFact::name() const noexcept {
  return impl->name;
}
const StableFailedLookupOutcome& StableFailedLookupFact::outcome() const noexcept {
  return impl->outcome;
}
bool StableFailedLookupFact::operator==(const StableFailedLookupFact& other) const {
  return impl->owner == other.impl->owner && impl->usePath == other.impl->usePath &&
         impl->nameSpace == other.impl->nameSpace && impl->name == other.impl->name &&
         impl->outcome == other.impl->outcome;
}

struct StableFailedControlTransferFact::Impl final {
  StableOwnerBodyQueryKey owner;
  LocalSyntaxPath transferPath;
  ControlTransferKind kind;
  StableFailedControlTransferReason reason;
};

StableFailedControlTransferFact::~StableFailedControlTransferFact() noexcept(false) = default;
StableFailedControlTransferFact::StableFailedControlTransferFact(
    StableFailedControlTransferFact&&) noexcept = default;
StableFailedControlTransferFact& StableFailedControlTransferFact::operator=(
    StableFailedControlTransferFact&&) noexcept = default;
StableFailedControlTransferFact::StableFailedControlTransferFact(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}

zc::Maybe<StableFailedControlTransferFact> StableFailedControlTransferFact::from(
    StableOwnerBodyQueryKey&& owner, LocalSyntaxPath&& transferPath, ControlTransferKind kind,
    StableFailedControlTransferReason reason) {
  if (!inClosedRange(kind, ControlTransferKind::Break, ControlTransferKind::Continue) ||
      !inClosedRange(reason, StableFailedControlTransferReason::BreakTargetNotFound,
                     StableFailedControlTransferReason::ContinueTargetNotLoop)) {
    return zc::none;
  }
  if (kind == ControlTransferKind::Break &&
      reason != StableFailedControlTransferReason::BreakTargetNotFound) {
    return zc::none;
  }
  if (kind == ControlTransferKind::Continue &&
      reason == StableFailedControlTransferReason::BreakTargetNotFound) {
    return zc::none;
  }
  return StableFailedControlTransferFact(
      zc::heap<Impl>(Impl{zc::mv(owner), zc::mv(transferPath), kind, reason}));
}
StableFailedControlTransferFact StableFailedControlTransferFact::clone() const {
  return ZC_ASSERT_NONNULL(
      from(impl->owner.clone(), impl->transferPath.clone(), impl->kind, impl->reason));
}
const StableOwnerBodyQueryKey& StableFailedControlTransferFact::owner() const noexcept {
  return impl->owner;
}
const LocalSyntaxPath& StableFailedControlTransferFact::transferPath() const noexcept {
  return impl->transferPath;
}
ControlTransferKind StableFailedControlTransferFact::kind() const noexcept { return impl->kind; }
StableFailedControlTransferReason StableFailedControlTransferFact::reason() const noexcept {
  return impl->reason;
}
bool StableFailedControlTransferFact::operator==(
    const StableFailedControlTransferFact& other) const {
  return impl->owner == other.impl->owner && impl->transferPath == other.impl->transferPath &&
         impl->kind == other.impl->kind && impl->reason == other.impl->reason;
}

bool isStableBindingValue(BinderKeyFailureKind value) noexcept {
  return inClosedRange(value, BinderKeyFailureKind::MissingSelectedModuleSource,
                       BinderKeyFailureKind::CrossBoundaryPath);
}

BinderKeyFailure::BinderKeyFailure(BinderKeyFailureKind kind, BinderQueryOwner&& owner,
                                   zc::Maybe<LocalSyntaxPath>&& path) noexcept
    : kindField(kind), ownerField(zc::mv(owner)), pathField(zc::mv(path)) {}

zc::Maybe<BinderKeyFailure> BinderKeyFailure::from(BinderKeyFailureKind kind,
                                                   BinderQueryOwner&& owner,
                                                   zc::Maybe<LocalSyntaxPath>&& path) {
  if (!isStableBindingValue(kind)) { return zc::none; }
  const bool requiresPath = kind >= BinderKeyFailureKind::BoundaryMismatch;
  if (requiresPath != (path != zc::none)) { return zc::none; }
  return BinderKeyFailure(kind, zc::mv(owner), zc::mv(path));
}

BinderKeyFailure BinderKeyFailure::clone() const {
  return BinderKeyFailure(kindField, ownerField.clone(), cloneMaybe(pathField));
}

BinderKeyFailureKind BinderKeyFailure::kind() const noexcept { return kindField; }
const BinderQueryOwner& BinderKeyFailure::owner() const noexcept { return ownerField; }
const zc::Maybe<LocalSyntaxPath>& BinderKeyFailure::path() const noexcept { return pathField; }

bool BinderKeyFailure::operator==(const BinderKeyFailure& other) const {
  return kindField == other.kindField && ownerField == other.ownerField &&
         sameMaybe(pathField, other.pathField);
}

}  // namespace zomlang::compiler::binder
