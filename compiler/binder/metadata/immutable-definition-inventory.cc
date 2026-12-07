// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/metadata/immutable-definition-inventory.h"

#include "compiler/binder/stable/stable-binding-facts.h"
#include "zc/core/map.h"

namespace zomlang::compiler::binder {
namespace {

template <typename Handle>
using NodeHandles = zc::HashMap<uint32_t, Handle>;

struct ImplementationOccurrenceEntry final {
  ast::NodeId node;
  ImplOccurrenceId occurrence;
  identity::ImplId authority;
};

bool sameOwner(const StableOwnerBodyQueryKey& left, const StableOwnerBodyQueryKey& right) {
  return left.encodeCanonical().asPtr() == right.encodeCanonical().asPtr();
}

bool exactOwnerCoverage(const MaterializedModuleSkeletonIdentities& identities,
                        zc::ArrayPtr<const BoundOwnerBody> ownerBodies) {
  const auto expected = identities.stableWitness().bodyOwners().values();
  if (expected.size() != ownerBodies.size()) { return false; }
  for (size_t index = 0; index < expected.size(); ++index) {
    if (!sameOwner(expected[index], ownerBodies[index].owner())) { return false; }
  }
  return true;
}

zc::Maybe<ast::NodeId> declarationNode(const DefinitionSite& site) {
  const auto& value = site.value();
  if (!value.is<DeclarationDefinitionSite>() || !value.get<DeclarationDefinitionSite>().node) {
    return zc::none;
  }
  return value.get<DeclarationDefinitionSite>().node;
}

bool sameDefinitionSite(const DefinitionSite& left, const DefinitionSite& right) {
  const auto& leftValue = left.value();
  const auto& rightValue = right.value();
  if (leftValue.is<DeclarationDefinitionSite>()) {
    return rightValue.is<DeclarationDefinitionSite>() &&
           leftValue.get<DeclarationDefinitionSite>().node ==
               rightValue.get<DeclarationDefinitionSite>().node;
  }
  if (!rightValue.is<PatternBindingSite>()) { return false; }
  const auto& leftPattern = leftValue.get<PatternBindingSite>();
  const auto& rightPattern = rightValue.get<PatternBindingSite>();
  return leftPattern.introducer == rightPattern.introducer &&
         leftPattern.patternPath.asPtr() == rightPattern.patternPath.asPtr();
}

template <typename Entry, typename Handle>
zc::Maybe<const Entry&> findByHandle(zc::ArrayPtr<const Entry> entries, Handle handle) noexcept {
  for (const auto& entry : entries) {
    if (entry.handle() == handle) { return entry; }
  }
  return zc::none;
}

template <typename Entry>
auto indexHandles(zc::ArrayPtr<const Entry> entries) {
  using Handle = decltype(zc::instance<const Entry&>().handle());
  zc::HashMap<Handle, size_t> result;
  result.reserve(entries.size());
  for (size_t index = 0; index < entries.size(); ++index) {
    const auto handle = entries[index].handle();
    result.findOrCreate(handle, [&] { return typename decltype(result)::Entry{handle, index}; });
  }
  return result;
}

static auto copyNodeHandles(const auto& nodes) {
  zc::Decay<decltype(nodes)> result;
  result.reserve(nodes.size());
  result.insertAll(nodes);
  return result;
}

template <typename Entry>
zc::Vector<Entry> cloneEntries(zc::ArrayPtr<const Entry> entries) {
  zc::Vector<Entry> result(entries.size());
  result.addAll(entries);
  return result;
}

template <typename Handle>
zc::Maybe<Handle> handleAt(const NodeHandles<Handle>& entries, ast::NodeId node) noexcept {
  ZC_IF_SOME(handle, entries.find(node.value)) { return handle; }
  return zc::none;
}

template <typename Entry>
bool sameEntries(zc::ArrayPtr<const Entry> left, zc::ArrayPtr<const Entry> right) {
  if (left.size() != right.size()) { return false; }
  for (size_t index = 0; index < left.size(); ++index) {
    if (left[index].handle() != right[index].handle() || left[index].key() != right[index].key() ||
        left[index].record() != right[index].record()) {
      return false;
    }
  }
  return true;
}

}  // namespace

struct ImmutableDefinitionInventory::Impl final {
  Impl(MaterializedModuleSkeletonIdentities&& identities, zc::Vector<BoundOwnerBody>&& ownerBodies,
       NodeHandles<identity::DefId>&& definitionNodes,
       NodeHandles<identity::GenericParameterId>&& genericParameterNodes,
       NodeHandles<identity::CallableParameterId>&& callableParameterNodes,
       NodeHandles<OwnerLocalBindingId>&& ownerLocalBindingNodes,
       zc::Vector<MaterializedDefinitionInventoryEntry>&& definitions,
       zc::Vector<MaterializedGenericParameterInventoryEntry>&& genericParameters,
       zc::Vector<MaterializedCallableParameterInventoryEntry>&& callableParameters,
       zc::Vector<MaterializedOwnerLocalBindingInventoryEntry>&& ownerLocalBindings,
       zc::Vector<MaterializedAnonymousEntityEntry>&& anonymousEntities,
       zc::Vector<MaterializedClosureDefinitionEntry>&& closureDefinitions,
       zc::Vector<MaterializedDefinitionIdentityEntry>&& closureDefinitionIdentities,
       zc::Vector<MaterializedImplAuthorityInventoryEntry>&& implAuthorities,
       zc::Vector<MaterializedImplOccurrenceInventoryEntry>&& impls,
       zc::Vector<ImplementationOccurrenceEntry>&& implementations)
      : identities(zc::mv(identities)),
        ownerBodies(zc::mv(ownerBodies)),
        definitionNodes(zc::mv(definitionNodes)),
        genericParameterNodes(zc::mv(genericParameterNodes)),
        callableParameterNodes(zc::mv(callableParameterNodes)),
        ownerLocalBindingNodes(zc::mv(ownerLocalBindingNodes)),
        definitions(zc::mv(definitions)),
        genericParameters(zc::mv(genericParameters)),
        callableParameters(zc::mv(callableParameters)),
        ownerLocalBindings(zc::mv(ownerLocalBindings)),
        anonymousEntities(zc::mv(anonymousEntities)),
        closureDefinitions(zc::mv(closureDefinitions)),
        closureDefinitionIdentities(zc::mv(closureDefinitionIdentities)),
        implAuthorities(zc::mv(implAuthorities)),
        impls(zc::mv(impls)),
        implementations(zc::mv(implementations)) {
    definitionIndices.reserve(this->definitions.size());
    namedDefinitions.reserve(this->definitions.size());
    for (size_t index = 0; index < this->definitions.size(); ++index) {
      const auto& definition = this->definitions[index];
      definitionIndices.findOrCreate(definition.definition, [&] {
        return decltype(definitionIndices)::Entry{definition.definition, index};
      });
      namedDefinitions.findOrCreate(definition.key.bytes(), [&] {
        return decltype(namedDefinitions)::Entry{definition.key.bytes(), definition.definition};
      });
    }
  }

  MaterializedModuleSkeletonIdentities identities;
  zc::Vector<BoundOwnerBody> ownerBodies;
  NodeHandles<identity::DefId> definitionNodes;
  NodeHandles<identity::GenericParameterId> genericParameterNodes;
  NodeHandles<identity::CallableParameterId> callableParameterNodes;
  NodeHandles<OwnerLocalBindingId> ownerLocalBindingNodes;
  zc::Vector<MaterializedDefinitionInventoryEntry> definitions;
  zc::Vector<MaterializedGenericParameterInventoryEntry> genericParameters;
  zc::Vector<MaterializedCallableParameterInventoryEntry> callableParameters;
  zc::Vector<MaterializedOwnerLocalBindingInventoryEntry> ownerLocalBindings;
  zc::Vector<MaterializedAnonymousEntityEntry> anonymousEntities;
  zc::Vector<MaterializedClosureDefinitionEntry> closureDefinitions;
  zc::Vector<MaterializedDefinitionIdentityEntry> closureDefinitionIdentities;
  zc::Vector<MaterializedImplAuthorityInventoryEntry> implAuthorities;
  zc::Vector<MaterializedImplOccurrenceInventoryEntry> impls;
  zc::Vector<ImplementationOccurrenceEntry> implementations;
  zc::HashMap<identity::DefId, size_t> definitionIndices;
  // The borrowed digests refer to the frozen definitions above.
  zc::HashMap<zc::ArrayPtr<const uint8_t>, identity::DefId> namedDefinitions;
};

ImmutableDefinitionInventory::ImmutableDefinitionInventory(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
ImmutableDefinitionInventory::~ImmutableDefinitionInventory() noexcept(false) = default;
ImmutableDefinitionInventory::ImmutableDefinitionInventory(
    ImmutableDefinitionInventory&&) noexcept = default;
ImmutableDefinitionInventory& ImmutableDefinitionInventory::operator=(
    ImmutableDefinitionInventory&&) noexcept = default;

zc::Maybe<ImmutableDefinitionInventory> ImmutableDefinitionInventory::from(
    MaterializedModuleSkeletonIdentities&& identities, zc::Vector<BoundOwnerBody>&& ownerBodies,
    zc::ArrayPtr<const DefinitionFact> definitions,
    zc::ArrayPtr<const GenericParameterFact> genericParameters,
    zc::ArrayPtr<const CallableParameterFact> callableParameters,
    zc::ArrayPtr<const ImplBindingFact> implementations,
    zc::ArrayPtr<const OwnerLocalBindingFact> ownerLocalBindings,
    zc::ArrayPtr<const AnonymousEntityFact> anonymousEntities,
    zc::ArrayPtr<const MaterializedClosureDefinitionEntry> closureDefinitions) {
  if (!identities.context().isValid() || identities.revision().value() == 0 ||
      !identities.module().belongsTo(identities.context()) ||
      !exactOwnerCoverage(identities, ownerBodies.asPtr()) ||
      definitions.size() != identities.definitions().size() ||
      genericParameters.size() != identities.genericParameters().size() ||
      callableParameters.size() != identities.callableParameters().size()) {
    return zc::none;
  }

  NodeHandles<identity::DefId> definitionNodes;
  definitionNodes.reserve(definitions.size());
  const auto definitionHandles = indexHandles(identities.definitions());
  zc::Vector<MaterializedDefinitionInventoryEntry> definitionEntries(definitions.size());
  for (const auto& fact : definitions) {
    const auto node = declarationNode(fact.site);
    const auto identity = definitionHandles.find(fact.identity);
    if (node == zc::none || identity == zc::none ||
        definitionNodes.find(ZC_ASSERT_NONNULL(node).value) != zc::none) {
      return zc::none;
    }
    definitionNodes.insert(ZC_ASSERT_NONNULL(node).value, fact.identity);
    zc::Maybe<identity::DeclaredDefinitionName> bindingName = fact.name.clone();
    definitionEntries.add(MaterializedDefinitionInventoryEntry{
        ZC_ASSERT_NONNULL(node), fact.site.clone(), fact.identity,
        identities.definitions()[ZC_ASSERT_NONNULL(identity)].key().clone(),
        identities.definitions()[ZC_ASSERT_NONNULL(identity)].record().clone(), zc::mv(bindingName),
        fact.source.clone()});
  }

  NodeHandles<identity::GenericParameterId> genericParameterNodes;
  genericParameterNodes.reserve(genericParameters.size());
  const auto genericParameterHandles = indexHandles(identities.genericParameters());
  zc::Vector<MaterializedGenericParameterInventoryEntry> genericParameterEntries(
      genericParameters.size());
  for (const auto& fact : genericParameters) {
    const auto node = declarationNode(fact.site);
    const auto identity = genericParameterHandles.find(fact.identity);
    if (node == zc::none || identity == zc::none ||
        genericParameterNodes.find(ZC_ASSERT_NONNULL(node).value) != zc::none) {
      return zc::none;
    }
    genericParameterNodes.insert(ZC_ASSERT_NONNULL(node).value, fact.identity);
    genericParameterEntries.add(MaterializedGenericParameterInventoryEntry{
        ZC_ASSERT_NONNULL(node), fact.site.clone(), fact.identity,
        identities.genericParameters()[ZC_ASSERT_NONNULL(identity)].key().clone(),
        identities.genericParameters()[ZC_ASSERT_NONNULL(identity)].record().clone(),
        fact.name.clone(), fact.source.clone()});
  }

  NodeHandles<identity::CallableParameterId> callableParameterNodes;
  callableParameterNodes.reserve(callableParameters.size());
  const auto callableParameterHandles = indexHandles(identities.callableParameters());
  zc::Vector<MaterializedCallableParameterInventoryEntry> callableParameterEntries(
      callableParameters.size());
  for (const auto& fact : callableParameters) {
    const auto node = declarationNode(fact.site);
    const auto identity = callableParameterHandles.find(fact.identity);
    if (node == zc::none || identity == zc::none ||
        callableParameterNodes.find(ZC_ASSERT_NONNULL(node).value) != zc::none) {
      return zc::none;
    }
    callableParameterNodes.insert(ZC_ASSERT_NONNULL(node).value, fact.identity);
    zc::Maybe<identity::DeclaredDefinitionName> bindingName;
    ZC_IF_SOME(value, fact.name) { bindingName = value.clone(); }
    callableParameterEntries.add(MaterializedCallableParameterInventoryEntry{
        ZC_ASSERT_NONNULL(node), fact.site.clone(), fact.identity,
        identities.callableParameters()[ZC_ASSERT_NONNULL(identity)].key().clone(),
        identities.callableParameters()[ZC_ASSERT_NONNULL(identity)].record().clone(),
        zc::mv(bindingName), fact.source.clone()});
  }

  size_t expectedOwnerLocals = 0;
  size_t expectedAnonymous = 0;
  for (const auto& body : ownerBodies) {
    expectedOwnerLocals += body.bindings().values().size();
    expectedAnonymous +=
        body.closures().values().size() + body.explicitClosureCaptures().values().size();
  }
  if (ownerLocalBindings.size() != expectedOwnerLocals ||
      anonymousEntities.size() != expectedAnonymous) {
    return zc::none;
  }

  NodeHandles<OwnerLocalBindingId> ownerLocalBindingNodes;
  ownerLocalBindingNodes.reserve(ownerLocalBindings.size());
  zc::Vector<MaterializedOwnerLocalBindingInventoryEntry> ownerLocalEntries(
      ownerLocalBindings.size());
  size_t ownerLocalIndex = 0;
  for (const auto& body : ownerBodies) {
    for (const auto& stable : body.bindings().values()) {
      if (ownerLocalIndex >= ownerLocalBindings.size()) { return zc::none; }
      const auto& fact = ownerLocalBindings[ownerLocalIndex++];
      if (!fact.node || !fact.identity.belongsTo(identities.context()) ||
          !fact.identity.belongsTo(identities.module()) ||
          ownerLocalBindingNodes.find(fact.node.value) != zc::none || fact.kind != stable.kind() ||
          fact.name != stable.name() || fact.nameSpace != stable.nameSpace() ||
          fact.activation != stable.activation()) {
        return zc::none;
      }
      ownerLocalBindingNodes.insert(fact.node.value, fact.identity);
      ownerLocalEntries.add(MaterializedOwnerLocalBindingInventoryEntry{
          fact.node, fact.site.clone(), fact.identity, stable.key().clone(), fact.source.clone()});
    }
  }
  if (ownerLocalIndex != ownerLocalBindings.size()) { return zc::none; }

  zc::Vector<MaterializedAnonymousEntityEntry> anonymousEntries(anonymousEntities.size());
  size_t anonymousIndex = 0;
  for (const auto& body : ownerBodies) {
    for (const auto& stable : body.closures().values()) {
      if (anonymousIndex >= anonymousEntities.size() ||
          anonymousEntities[anonymousIndex].key != stable.closure()) {
        return zc::none;
      }
      ++anonymousIndex;
    }
    for (const auto& stable : body.explicitClosureCaptures().values()) {
      if (anonymousIndex >= anonymousEntities.size() ||
          anonymousEntities[anonymousIndex].key != stable.closure()) {
        return zc::none;
      }
      ++anonymousIndex;
    }
  }
  if (anonymousIndex != anonymousEntities.size()) { return zc::none; }
  for (const auto& fact : anonymousEntities) {
    const auto node = declarationNode(fact.site);
    if (!fact.node || node == zc::none || ZC_ASSERT_NONNULL(node) != fact.node ||
        !fact.identity.belongsTo(identities.context()) ||
        !fact.identity.belongsTo(identities.module())) {
      return zc::none;
    }
    for (const auto& entry : anonymousEntries) {
      if (entry.node == fact.node && entry.key.role() == fact.key.role()) { return zc::none; }
    }
    anonymousEntries.add(MaterializedAnonymousEntityEntry{
        fact.node, fact.site.clone(), fact.identity, fact.key.clone(), fact.source.clone()});
  }

  size_t expectedClosureDefinitions = 0;
  for (const auto& body : ownerBodies) {
    expectedClosureDefinitions += body.closures().values().size();
  }
  if (closureDefinitions.size() != expectedClosureDefinitions) { return zc::none; }
  zc::Vector<MaterializedClosureDefinitionEntry> closureEntries(closureDefinitions.size());
  zc::Vector<MaterializedDefinitionIdentityEntry> closureIdentityEntries(closureDefinitions.size());
  size_t closureIndex = 0;
  for (const auto& body : ownerBodies) {
    for (const auto& stable : body.closures().values()) {
      if (closureIndex >= closureDefinitions.size()) { return zc::none; }
      const auto& supplied = closureDefinitions[closureIndex++];
      if (supplied.closureKey != stable.closure() || !supplied.definition.isValid() ||
          !supplied.definition.belongsTo(identities.context()) ||
          supplied.record.kind() != identity::DefinitionKind::Closure ||
          supplied.record.nameSpace() != identity::DefinitionNamespace::Value ||
          supplied.record.overloadHeader() != zc::none ||
          !(identity::DefinitionKey::compute(supplied.record) == supplied.key)) {
        return zc::none;
      }
      zc::Maybe<ast::NodeId> closureNode;
      for (const auto& anonymous : anonymousEntries) {
        if (anonymous.key.role() == AnonymousOwnerLocalRole::Closure &&
            anonymous.key == supplied.closureKey) {
          if (closureNode != zc::none) { return zc::none; }
          closureNode = anonymous.node;
        }
      }
      const auto declaredNode = declarationNode(supplied.site);
      if (closureNode == zc::none || declaredNode == zc::none ||
          ZC_ASSERT_NONNULL(closureNode) != supplied.node ||
          ZC_ASSERT_NONNULL(declaredNode) != supplied.node) {
        return zc::none;
      }
      for (const auto& accepted : closureEntries) {
        if (accepted.node == supplied.node || accepted.definition == supplied.definition ||
            accepted.key == supplied.key) {
          return zc::none;
        }
      }
      closureEntries.add(MaterializedClosureDefinitionEntry{
          supplied.node, supplied.site.clone(), supplied.definition, supplied.key.clone(),
          supplied.record.clone(), supplied.closureKey.clone(), supplied.source.clone()});
      closureIdentityEntries.add(MaterializedDefinitionIdentityEntry::fromVerified(
          supplied.key.clone(), supplied.record.clone(), supplied.definition));
    }
  }
  if (closureIndex != closureDefinitions.size()) { return zc::none; }

  zc::Vector<ImplementationOccurrenceEntry> implementationEntries(implementations.size());
  zc::Vector<MaterializedImplAuthorityInventoryEntry> implAuthorityEntries(
      identities.implementations().size());
  for (const auto& identity : identities.implementations()) {
    implAuthorityEntries.add(MaterializedImplAuthorityInventoryEntry{
        identity.handle(), identity.key().clone(), identity.record().clone()});
  }
  const auto stableImplementations =
      identities.stableWitness().implementationOccurrences().values();
  if (implementations.size() != stableImplementations.size()) { return zc::none; }
  zc::Vector<MaterializedImplOccurrenceInventoryEntry> implEntries(implementations.size());
  for (size_t index = 0; index < implementations.size(); ++index) {
    const auto& fact = implementations[index];
    const auto& stable = stableImplementations[index];
    if (!fact.node || !fact.occurrence.belongsTo(identities.context()) ||
        !fact.occurrence.belongsTo(identities.module()) ||
        findByHandle(identities.implementations(), fact.authority) == zc::none) {
      return zc::none;
    }
    for (const auto& entry : implementationEntries) {
      if (entry.node == fact.node || entry.occurrence == fact.occurrence) { return zc::none; }
    }
    implementationEntries.add(
        ImplementationOccurrenceEntry{fact.node, fact.occurrence, fact.authority});
    implEntries.add(MaterializedImplOccurrenceInventoryEntry{
        fact.occurrence, stable.occurrence().occurrence().clone(), fact.authority, fact.node,
        fact.source.clone()});
  }

  return ImmutableDefinitionInventory(zc::heap<Impl>(
      zc::mv(identities), zc::mv(ownerBodies), zc::mv(definitionNodes),
      zc::mv(genericParameterNodes), zc::mv(callableParameterNodes), zc::mv(ownerLocalBindingNodes),
      zc::mv(definitionEntries), zc::mv(genericParameterEntries), zc::mv(callableParameterEntries),
      zc::mv(ownerLocalEntries), zc::mv(anonymousEntries), zc::mv(closureEntries),
      zc::mv(closureIdentityEntries), zc::mv(implAuthorityEntries), zc::mv(implEntries),
      zc::mv(implementationEntries)));
}

ImmutableDefinitionInventory ImmutableDefinitionInventory::clone() const {
  zc::Vector<BoundOwnerBody> ownerBodies;
  for (const auto& ownerBody : impl->ownerBodies) { ownerBodies.add(ownerBody.clone()); }
  zc::Vector<MaterializedDefinitionInventoryEntry> definitions;
  for (const auto& entry : impl->definitions) {
    zc::Maybe<identity::DeclaredDefinitionName> bindingName;
    ZC_IF_SOME(value, entry.bindingName) { bindingName = value.clone(); }
    definitions.add(MaterializedDefinitionInventoryEntry{
        entry.node, entry.site.clone(), entry.definition, entry.key.clone(), entry.record.clone(),
        zc::mv(bindingName), entry.source.clone()});
  }
  zc::Vector<MaterializedGenericParameterInventoryEntry> genericParameters;
  for (const auto& entry : impl->genericParameters) {
    genericParameters.add(MaterializedGenericParameterInventoryEntry{
        entry.node, entry.site.clone(), entry.parameter, entry.key.clone(), entry.record.clone(),
        entry.bindingName.clone(), entry.source.clone()});
  }
  zc::Vector<MaterializedCallableParameterInventoryEntry> callableParameters;
  for (const auto& entry : impl->callableParameters) {
    zc::Maybe<identity::DeclaredDefinitionName> bindingName;
    ZC_IF_SOME(value, entry.bindingName) { bindingName = value.clone(); }
    callableParameters.add(MaterializedCallableParameterInventoryEntry{
        entry.node, entry.site.clone(), entry.parameter, entry.key.clone(), entry.record.clone(),
        zc::mv(bindingName), entry.source.clone()});
  }
  zc::Vector<MaterializedOwnerLocalBindingInventoryEntry> ownerLocalBindings;
  for (const auto& entry : impl->ownerLocalBindings) {
    ownerLocalBindings.add(MaterializedOwnerLocalBindingInventoryEntry{
        entry.node, entry.site.clone(), entry.binding, entry.key.clone(), entry.source.clone()});
  }
  zc::Vector<MaterializedAnonymousEntityEntry> anonymousEntities;
  for (const auto& entry : impl->anonymousEntities) {
    anonymousEntities.add(MaterializedAnonymousEntityEntry{
        entry.node, entry.site.clone(), entry.entity, entry.key.clone(), entry.source.clone()});
  }
  zc::Vector<MaterializedClosureDefinitionEntry> closureDefinitions;
  for (const auto& entry : impl->closureDefinitions) {
    closureDefinitions.add(MaterializedClosureDefinitionEntry{
        entry.node, entry.site.clone(), entry.definition, entry.key.clone(), entry.record.clone(),
        entry.closureKey.clone(), entry.source.clone()});
  }
  zc::Vector<MaterializedDefinitionIdentityEntry> closureDefinitionIdentities;
  for (const auto& entry : impl->closureDefinitionIdentities) {
    closureDefinitionIdentities.add(entry.clone());
  }
  zc::Vector<MaterializedImplAuthorityInventoryEntry> implAuthorities;
  for (const auto& entry : impl->implAuthorities) {
    implAuthorities.add(MaterializedImplAuthorityInventoryEntry{
        entry.implementation, entry.key.clone(), entry.record.clone()});
  }
  zc::Vector<MaterializedImplOccurrenceInventoryEntry> impls;
  for (const auto& entry : impl->impls) {
    impls.add(MaterializedImplOccurrenceInventoryEntry{
        entry.occurrence, entry.key.clone(), entry.authority, entry.node, entry.source.clone()});
  }
  auto definitionNodes = copyNodeHandles(impl->definitionNodes);
  auto genericParameterNodes = copyNodeHandles(impl->genericParameterNodes);
  auto callableParameterNodes = copyNodeHandles(impl->callableParameterNodes);
  auto ownerLocalBindingNodes = copyNodeHandles(impl->ownerLocalBindingNodes);
  auto implementations = cloneEntries(impl->implementations.asPtr());
  return ImmutableDefinitionInventory(zc::heap<Impl>(
      impl->identities.clone(), zc::mv(ownerBodies), zc::mv(definitionNodes),
      zc::mv(genericParameterNodes), zc::mv(callableParameterNodes), zc::mv(ownerLocalBindingNodes),
      zc::mv(definitions), zc::mv(genericParameters), zc::mv(callableParameters),
      zc::mv(ownerLocalBindings), zc::mv(anonymousEntities), zc::mv(closureDefinitions),
      zc::mv(closureDefinitionIdentities), zc::mv(implAuthorities), zc::mv(impls),
      zc::mv(implementations)));
}

identity::SemanticContextBrand ImmutableDefinitionInventory::semanticContext() const noexcept {
  return impl->identities.context();
}

query::DatabaseRevision ImmutableDefinitionInventory::revision() const noexcept {
  return impl->identities.revision();
}

const identity::ContextFingerprint& ImmutableDefinitionInventory::fingerprint() const noexcept {
  return impl->identities.fingerprint();
}

identity::ModuleId ImmutableDefinitionInventory::module() const noexcept {
  return impl->identities.module();
}

const MaterializedModuleSkeletonIdentities& ImmutableDefinitionInventory::identities()
    const noexcept {
  return impl->identities;
}

zc::ArrayPtr<const BoundOwnerBody> ImmutableDefinitionInventory::ownerBodies() const noexcept {
  return impl->ownerBodies.asPtr();
}

zc::ArrayPtr<const MaterializedDefinitionInventoryEntry> ImmutableDefinitionInventory::definitions()
    const noexcept {
  return impl->definitions.asPtr();
}

zc::ArrayPtr<const MaterializedGenericParameterInventoryEntry>
ImmutableDefinitionInventory::genericParameters() const noexcept {
  return impl->genericParameters.asPtr();
}

zc::ArrayPtr<const MaterializedCallableParameterInventoryEntry>
ImmutableDefinitionInventory::callableParameters() const noexcept {
  return impl->callableParameters.asPtr();
}

zc::ArrayPtr<const MaterializedOwnerLocalBindingInventoryEntry>
ImmutableDefinitionInventory::ownerLocalBindings() const noexcept {
  return impl->ownerLocalBindings.asPtr();
}

zc::ArrayPtr<const MaterializedImplAuthorityInventoryEntry>
ImmutableDefinitionInventory::implAuthorities() const noexcept {
  return impl->implAuthorities.asPtr();
}

zc::ArrayPtr<const MaterializedImplOccurrenceInventoryEntry> ImmutableDefinitionInventory::impls()
    const noexcept {
  return impl->impls.asPtr();
}

zc::Maybe<const MaterializedDefinitionIdentityEntry&> ImmutableDefinitionInventory::definition(
    identity::DefId handle) const noexcept {
  auto skeleton = findByHandle(identities().definitions(), handle);
  if (skeleton != zc::none) { return skeleton; }
  // Closure DefIds are interned in the later owner-body phase and live on the
  // separate closure rail, so the skeleton identity set cannot hold them.
  return findByHandle(impl->closureDefinitionIdentities.asPtr(), handle);
}

zc::Maybe<size_t> ImmutableDefinitionInventory::indexOf(identity::DefId definition) const noexcept {
  ZC_IF_SOME(index, impl->definitionIndices.find(definition)) { return index; }
  return zc::none;
}

zc::Maybe<identity::DefId> ImmutableDefinitionInventory::namedDefinition(
    const identity::DefinitionKey& key) const noexcept {
  ZC_IF_SOME(definition, impl->namedDefinitions.find(key.bytes())) { return definition; }
  return zc::none;
}

zc::Maybe<const MaterializedImplementationIdentityEntry&>
ImmutableDefinitionInventory::implementation(identity::ImplId handle) const noexcept {
  return findByHandle(identities().implementations(), handle);
}

zc::Maybe<const MaterializedGenericParameterIdentityEntry&>
ImmutableDefinitionInventory::genericParameter(identity::GenericParameterId handle) const noexcept {
  return findByHandle(identities().genericParameters(), handle);
}

zc::Maybe<const MaterializedCallableParameterIdentityEntry&>
ImmutableDefinitionInventory::callableParameter(
    identity::CallableParameterId handle) const noexcept {
  return findByHandle(identities().callableParameters(), handle);
}

zc::Maybe<identity::DefId> ImmutableDefinitionInventory::definitionAt(
    ast::NodeId node) const noexcept {
  return handleAt(impl->definitionNodes, node);
}

zc::Maybe<identity::GenericParameterId> ImmutableDefinitionInventory::genericParameterAt(
    ast::NodeId node) const noexcept {
  return handleAt(impl->genericParameterNodes, node);
}

zc::Maybe<identity::CallableParameterId> ImmutableDefinitionInventory::callableParameterAt(
    ast::NodeId node) const noexcept {
  return handleAt(impl->callableParameterNodes, node);
}

zc::Maybe<OwnerLocalBindingId> ImmutableDefinitionInventory::ownerLocalBindingAt(
    ast::NodeId node) const noexcept {
  return handleAt(impl->ownerLocalBindingNodes, node);
}

zc::Maybe<const MaterializedAnonymousEntityEntry&> ImmutableDefinitionInventory::anonymousEntityAt(
    ast::NodeId node, AnonymousOwnerLocalRole role) const noexcept {
  for (const auto& entry : impl->anonymousEntities) {
    if (entry.node == node && entry.key.role() == role) { return entry; }
  }
  return zc::none;
}

zc::Maybe<ImplOccurrenceId> ImmutableDefinitionInventory::implementationAt(
    ast::NodeId node) const noexcept {
  for (const auto& entry : impl->implementations) {
    if (entry.node == node) { return entry.occurrence; }
  }
  return zc::none;
}

zc::Maybe<identity::ImplId> ImmutableDefinitionInventory::implementationAuthority(
    ImplOccurrenceId occurrence) const noexcept {
  for (const auto& entry : impl->implementations) {
    if (entry.occurrence == occurrence) { return entry.authority; }
  }
  return zc::none;
}

zc::ArrayPtr<const MaterializedAnonymousEntityEntry>
ImmutableDefinitionInventory::anonymousEntities() const noexcept {
  return impl->anonymousEntities.asPtr();
}

zc::ArrayPtr<const MaterializedClosureDefinitionEntry>
ImmutableDefinitionInventory::closureDefinitions() const noexcept {
  return impl->closureDefinitions.asPtr();
}

zc::ArrayPtr<const MaterializedDefinitionIdentityEntry>
ImmutableDefinitionInventory::closureDefinitionIdentities() const noexcept {
  return impl->closureDefinitionIdentities.asPtr();
}

zc::Maybe<const MaterializedClosureDefinitionEntry&>
ImmutableDefinitionInventory::closureDefinition(identity::DefId handle) const noexcept {
  for (const auto& entry : impl->closureDefinitions) {
    if (entry.definition == handle) { return entry; }
  }
  return zc::none;
}

zc::Maybe<identity::DefId> ImmutableDefinitionInventory::closureDefinitionAt(
    ast::NodeId node) const noexcept {
  for (const auto& entry : impl->closureDefinitions) {
    if (entry.node == node) { return entry.definition; }
  }
  return zc::none;
}

bool ImmutableDefinitionInventory::matches(
    const MaterializedModuleSkeletonIdentities& source,
    zc::ArrayPtr<const BoundOwnerBody> sourceOwnerBodies,
    zc::ArrayPtr<const DefinitionFact> definitions,
    zc::ArrayPtr<const GenericParameterFact> genericParameters,
    zc::ArrayPtr<const CallableParameterFact> callableParameters,
    zc::ArrayPtr<const ImplBindingFact> implementations,
    zc::ArrayPtr<const OwnerLocalBindingFact> ownerLocalBindings,
    zc::ArrayPtr<const AnonymousEntityFact> anonymousEntities,
    zc::ArrayPtr<const MaterializedClosureDefinitionEntry> closureDefinitions) const {
  if (semanticContext() != source.context() || revision() != source.revision() ||
      fingerprint().digest() != source.fingerprint().digest() || module() != source.module() ||
      !sameEntries(identities().definitions(), source.definitions()) ||
      !sameEntries(identities().implementations(), source.implementations()) ||
      !sameEntries(identities().genericParameters(), source.genericParameters()) ||
      !sameEntries(identities().callableParameters(), source.callableParameters()) ||
      ownerBodies().size() != sourceOwnerBodies.size() ||
      impl->definitionNodes.size() != definitions.size() ||
      impl->genericParameterNodes.size() != genericParameters.size() ||
      impl->callableParameterNodes.size() != callableParameters.size() ||
      impl->ownerLocalBindingNodes.size() != ownerLocalBindings.size() ||
      impl->anonymousEntities.size() != anonymousEntities.size() ||
      impl->closureDefinitions.size() != closureDefinitions.size() ||
      impl->implementations.size() != implementations.size()) {
    return false;
  }
  for (size_t index = 0; index < ownerBodies().size(); ++index) {
    if (!(ownerBodies()[index] == sourceOwnerBodies[index])) { return false; }
  }
  for (const auto& fact : definitions) {
    const auto node = declarationNode(fact.site);
    if (node == zc::none || definitionAt(ZC_ASSERT_NONNULL(node)) != fact.identity) {
      return false;
    }
  }
  for (const auto& fact : genericParameters) {
    const auto node = declarationNode(fact.site);
    if (node == zc::none || genericParameterAt(ZC_ASSERT_NONNULL(node)) != fact.identity) {
      return false;
    }
  }
  for (const auto& fact : callableParameters) {
    const auto node = declarationNode(fact.site);
    if (node == zc::none || callableParameterAt(ZC_ASSERT_NONNULL(node)) != fact.identity) {
      return false;
    }
  }
  for (const auto& fact : ownerLocalBindings) {
    if (ownerLocalBindingAt(fact.node) != fact.identity) { return false; }
  }
  for (const auto& fact : anonymousEntities) {
    auto entry = anonymousEntityAt(fact.node, fact.key.role());
    if (entry == zc::none || ZC_ASSERT_NONNULL(entry).entity != fact.identity ||
        ZC_ASSERT_NONNULL(entry).key != fact.key ||
        !sameDefinitionSite(ZC_ASSERT_NONNULL(entry).site, fact.site) ||
        ZC_ASSERT_NONNULL(entry).source != fact.source) {
      return false;
    }
  }
  for (size_t index = 0; index < closureDefinitions.size(); ++index) {
    const auto& stored = impl->closureDefinitions[index];
    const auto& rederived = closureDefinitions[index];
    if (stored.definition != rederived.definition || stored.node != rederived.node ||
        stored.key != rederived.key || stored.closureKey != rederived.closureKey ||
        stored.record.encode().asPtr() != rederived.record.encode().asPtr() ||
        !sameDefinitionSite(stored.site, rederived.site) || stored.source != rederived.source) {
      return false;
    }
  }
  for (const auto& fact : implementations) {
    if (implementationAt(fact.node) != fact.occurrence ||
        implementationAuthority(fact.occurrence) != fact.authority) {
      return false;
    }
  }
  return true;
}

}  // namespace zomlang::compiler::binder
