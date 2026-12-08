// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/checker-identity-authority.h"

#include "compiler/binder/identity/identity-pre-admission.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker {
namespace {

template <typename Entry, typename Handle, typename Entries>
zc::Maybe<const Entry&> findUnique(Entries entries, Handle handle) {
  zc::Maybe<const Entry&> result;
  for (const auto& entry : entries) {
    if (entry.handle() != handle) { continue; }
    if (result != zc::none) { return zc::none; }
    result = entry;
  }
  return result;
}

template <typename Entry, typename Key, typename Entries>
zc::Maybe<const Entry&> findUniqueByKey(Entries entries, const Key& key) {
  zc::Maybe<const Entry&> result;
  for (const auto& entry : entries) {
    if (entry.key() != key) { continue; }
    if (result != zc::none) { return zc::none; }
    result = entry;
  }
  return result;
}

template <typename Key, typename Entry>
class UniqueIdentityIndex final {
public:
  void add(Key key, const Entry& entry) {
    values.upsert(key, zc::Maybe<const Entry&>(entry),
                  [](auto& existing, auto&&) { existing = zc::none; });
  }

  zc::Maybe<const Entry&> find(const Key& key) const noexcept {
    ZC_IF_SOME(value, values.find(key)) { return value; }
    return zc::none;
  }

private:
  zc::HashMap<Key, zc::Maybe<const Entry&>> values;
};

template <typename Entry, typename Handle>
class MaterializedIdentityIndex final {
public:
  void add(zc::ArrayPtr<const Entry> entries) {
    for (const auto& entry : entries) {
      handles.add(entry.handle(), entry);
      keys.add(entry.key().bytes(), entry);
    }
  }

  void addLocal(zc::ArrayPtr<const Entry> entries) {
    for (const auto& entry : entries) { handles.add(entry.handle(), entry); }
  }

  zc::Maybe<const Entry&> find(Handle handle) const noexcept { return handles.find(handle); }
  zc::Maybe<const Entry&> find(zc::ArrayPtr<const uint8_t> key) const noexcept {
    return keys.find(key);
  }

private:
  UniqueIdentityIndex<Handle, Entry> handles;
  UniqueIdentityIndex<zc::ArrayPtr<const uint8_t>, Entry> keys;
};

bool hasMatchingGraphMembership(
    const CheckerIdentityAuthority::BoundModuleView& module,
    const workspace::module_graph_query::MaterializedModuleGraph& graph) {
  size_t compilationUnitMatches = 0;
  size_t crateMatches = 0;
  size_t sourceMatches = 0;
  size_t moduleMatches = 0;
  bool sourceKeyMatches = false;
  bool moduleKeyMatches = false;
  const auto& bound = module.boundModuleLease().capability();
  for (const auto& entry : graph.units()) {
    if (entry.handle() == module.compilationUnit()) { ++compilationUnitMatches; }
  }
  for (const auto& entry : graph.crates()) {
    if (entry.handle() == module.crate()) { ++crateMatches; }
  }
  for (const auto& entry : graph.sources()) {
    if (entry.handle() != module.sourceFile()) { continue; }
    ++sourceMatches;
    sourceKeyMatches = entry.key() == bound.source();
  }
  for (const auto& entry : graph.modules()) {
    if (entry.handle() != module.module()) { continue; }
    ++moduleMatches;
    moduleKeyMatches = entry.key() == bound.module();
  }
  return compilationUnitMatches == 1 && crateMatches == 1 && sourceMatches == 1 &&
         moduleMatches == 1 && sourceKeyMatches && moduleKeyMatches;
}

bool hasMatchingIdentityAdmission(const CheckerIdentityAuthority::BoundModuleView& module) {
  const auto& bound = module.boundModuleLease().capability();
  const auto& skeleton = bound.skeletonLease().capability();
  const auto& admission = skeleton.identityAdmissionLease().capability();
  return skeleton.identityAdmissionLease().revision() == bound.revision() &&
         admission.module() == bound.module() && admission.source() == bound.source();
}

}  // namespace

struct CheckerIdentityAuthority::Impl final {
  Impl(GraphLease&& graph, zc::Vector<BoundModuleView>&& modules)
      : graph(zc::mv(graph)), modules(zc::mv(modules)) {
    for (const auto& module : this->modules) {
      const auto& definitions = module.definitions();
      const auto& identities = definitions.identities();
      namedDefinitions.add(identities.definitions());
      namedDefinitions.addLocal(definitions.closureDefinitionIdentities());
      implementations.add(identities.implementations());
      genericParameters.add(identities.genericParameters());
      callableParameters.add(identities.callableParameters());
    }
    for (const auto& module : this->modules) {
      const auto& skeleton = module.boundModuleLease().capability().skeletonLease().capability();
      const auto& admission = skeleton.identityAdmissionLease().capability();
      for (const auto& candidate : admission.definitions()) {
        ZC_IF_SOME(entry, namedDefinitions.find(candidate.authority.key().bytes())) {
          if (candidate.authority.record() == entry.record()) {
            definitionAuthorities.add(entry.handle(), candidate.authority);
          }
        }
      }
    }
  }

  GraphLease graph;
  zc::Vector<BoundModuleView> modules;
  // All references in these indexes are owned by the retained module capabilities.
  MaterializedIdentityIndex<binder::MaterializedDefinitionIdentityEntry, identity::DefId>
      namedDefinitions;
  MaterializedIdentityIndex<binder::MaterializedImplementationIdentityEntry, identity::ImplId>
      implementations;
  MaterializedIdentityIndex<binder::MaterializedGenericParameterIdentityEntry,
                            identity::GenericParameterId>
      genericParameters;
  MaterializedIdentityIndex<binder::MaterializedCallableParameterIdentityEntry,
                            identity::CallableParameterId>
      callableParameters;
  UniqueIdentityIndex<identity::DefId, identity::DefinitionIdentityAuthority> definitionAuthorities;
};

CheckerIdentityAuthority::CheckerIdentityAuthority(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
CheckerIdentityAuthority::~CheckerIdentityAuthority() noexcept(false) = default;
CheckerIdentityAuthority::CheckerIdentityAuthority(CheckerIdentityAuthority&&) noexcept = default;
CheckerIdentityAuthority& CheckerIdentityAuthority::operator=(CheckerIdentityAuthority&&) noexcept =
    default;

zc::Maybe<CheckerIdentityAuthority> CheckerIdentityAuthority::from(
    zc::Vector<BoundModuleView>&& modules) {
  if (modules.empty()) { return zc::none; }
  auto graph = modules[0].boundModuleLease().capability().graphLease().retain();
  const auto& graphValue = graph.capability();
  if (!graphValue.context().isValid() || graph.revision().value() < graphValue.revision().value() ||
      modules.size() != graphValue.modules().size()) {
    return zc::none;
  }
  for (size_t index = 0; index < graphValue.modules().size(); ++index) {
    if (modules[index].module() != graphValue.modules()[index].handle()) { return zc::none; }
  }
  for (const auto& module : modules) {
    const auto& bound = module.boundModuleLease().capability();
    if (module.semanticContext() != graphValue.context() ||
        module.semanticFingerprint().digest() != graphValue.witness().fingerprint().digest() ||
        !bound.graphLease().samePublication(graph) || bound.revision() != graphValue.revision() ||
        !hasMatchingGraphMembership(module, graphValue) || !hasMatchingIdentityAdmission(module)) {
      return zc::none;
    }
  }
  return CheckerIdentityAuthority(zc::heap<Impl>(zc::mv(graph), zc::mv(modules)));
}

CheckerIdentityAuthority CheckerIdentityAuthority::clone() const {
  zc::Vector<BoundModuleView> modules(impl->modules.size());
  for (const auto& module : impl->modules) { modules.add(module.retain()); }
  ZC_IF_SOME(value, from(zc::mv(modules))) { return zc::mv(value); }
  ZC_UNREACHABLE
}

identity::SemanticContextBrand CheckerIdentityAuthority::semanticContext() const noexcept {
  return impl->graph.capability().context();
}

query::DatabaseRevision CheckerIdentityAuthority::revision() const noexcept {
  return impl->graph.capability().revision();
}

const identity::ContextFingerprint& CheckerIdentityAuthority::fingerprint() const noexcept {
  return impl->graph.capability().witness().fingerprint();
}

const CheckerIdentityAuthority::GraphLease& CheckerIdentityAuthority::graphLease() const noexcept {
  return impl->graph;
}

zc::ArrayPtr<const CheckerIdentityAuthority::BoundModuleView> CheckerIdentityAuthority::modules()
    const noexcept {
  return impl->modules.asPtr();
}

zc::Maybe<const CheckerIdentityAuthority::BoundModuleView&> CheckerIdentityAuthority::boundModule(
    identity::ModuleId handle) const noexcept {
  zc::Maybe<const BoundModuleView&> result;
  for (const auto& module : impl->modules) {
    if (module.module() != handle) { continue; }
    if (result != zc::none) { return zc::none; }
    result = module;
  }
  return result;
}

zc::Maybe<const workspace::module_graph_query::MaterializedCompilationUnitEntry&>
CheckerIdentityAuthority::compilationUnit(identity::CompilationUnitId handle) const noexcept {
  return findUnique<workspace::module_graph_query::MaterializedCompilationUnitEntry>(
      impl->graph.capability().units(), handle);
}

zc::Maybe<const workspace::module_graph_query::MaterializedCompilationUnitEntry&>
CheckerIdentityAuthority::compilationUnit(
    const identity::CompilationUnitIdentity& key) const noexcept {
  return findUniqueByKey<workspace::module_graph_query::MaterializedCompilationUnitEntry>(
      impl->graph.capability().units(), key);
}

zc::Maybe<const workspace::module_graph_query::MaterializedCrateEntry&>
CheckerIdentityAuthority::crate(identity::CrateId handle) const noexcept {
  return findUnique<workspace::module_graph_query::MaterializedCrateEntry>(
      impl->graph.capability().crates(), handle);
}

zc::Maybe<const workspace::module_graph_query::MaterializedCrateEntry&>
CheckerIdentityAuthority::crate(const identity::CrateKey& key) const noexcept {
  return findUniqueByKey<workspace::module_graph_query::MaterializedCrateEntry>(
      impl->graph.capability().crates(), key);
}

zc::Maybe<const workspace::module_graph_query::MaterializedSourceEntry&>
CheckerIdentityAuthority::sourceFile(identity::SourceFileId handle) const noexcept {
  return findUnique<workspace::module_graph_query::MaterializedSourceEntry>(
      impl->graph.capability().sources(), handle);
}

zc::Maybe<const workspace::module_graph_query::MaterializedSourceEntry&>
CheckerIdentityAuthority::sourceFile(const identity::SourceFileKey& key) const noexcept {
  zc::Maybe<const workspace::module_graph_query::MaterializedSourceEntry&> result;
  for (const auto& entry : impl->graph.capability().sources()) {
    if (entry.key() != key) { continue; }
    if (result != zc::none) { return zc::none; }
    result = entry;
  }
  return result;
}

zc::Maybe<const workspace::module_graph_query::MaterializedModuleEntry&>
CheckerIdentityAuthority::module(identity::ModuleId handle) const noexcept {
  return findUnique<workspace::module_graph_query::MaterializedModuleEntry>(
      impl->graph.capability().modules(), handle);
}

zc::Maybe<const workspace::module_graph_query::MaterializedModuleEntry&>
CheckerIdentityAuthority::module(const identity::ModuleKey& key) const noexcept {
  return findUniqueByKey<workspace::module_graph_query::MaterializedModuleEntry>(
      impl->graph.capability().modules(), key);
}

zc::Maybe<const binder::MaterializedDefinitionIdentityEntry&> CheckerIdentityAuthority::definition(
    identity::DefId handle) const noexcept {
  return impl->namedDefinitions.find(handle);
}

zc::Maybe<const binder::MaterializedDefinitionIdentityEntry&> CheckerIdentityAuthority::definition(
    const identity::DefinitionKey& key) const noexcept {
  return impl->namedDefinitions.find(key.bytes());
}

zc::Maybe<const binder::MaterializedDefinitionInventoryEntry&>
CheckerIdentityAuthority::definitionDeclaration(identity::DefId handle) const noexcept {
  ZC_IF_SOME(identity, definition(handle)) {
    ZC_IF_SOME(ownerModule, module(identity.record().module())) {
      ZC_IF_SOME(view, boundModule(ownerModule.handle())) {
        const auto& inventory = view.definitions();
        ZC_IF_SOME(index, inventory.indexOf(handle)) { return inventory.definitions()[index]; }
      }
    }
  }
  return zc::none;
}

zc::Maybe<const identity::DefinitionIdentityAuthority&>
CheckerIdentityAuthority::definitionAuthority(identity::DefId handle) const noexcept {
  if (definition(handle) == zc::none) return zc::none;
  ZC_IF_SOME(authority, impl->definitionAuthorities.find(handle)) {
    if (authority.verify()) return authority;
  }
  return zc::none;
}

zc::Maybe<const binder::MaterializedImplementationIdentityEntry&>
CheckerIdentityAuthority::implementation(identity::ImplId handle) const noexcept {
  return impl->implementations.find(handle);
}

zc::Maybe<const binder::MaterializedImplementationIdentityEntry&>
CheckerIdentityAuthority::implementation(const identity::ImplKey& key) const noexcept {
  return impl->implementations.find(key.bytes());
}

zc::Maybe<const binder::MaterializedGenericParameterIdentityEntry&>
CheckerIdentityAuthority::genericParameter(identity::GenericParameterId handle) const noexcept {
  return impl->genericParameters.find(handle);
}

zc::Maybe<const binder::MaterializedGenericParameterIdentityEntry&>
CheckerIdentityAuthority::genericParameter(
    const identity::GenericParameterKey& key) const noexcept {
  return impl->genericParameters.find(key.bytes());
}

zc::Maybe<const binder::MaterializedCallableParameterIdentityEntry&>
CheckerIdentityAuthority::callableParameter(identity::CallableParameterId handle) const noexcept {
  return impl->callableParameters.find(handle);
}

zc::Maybe<const binder::MaterializedCallableParameterIdentityEntry&>
CheckerIdentityAuthority::callableParameter(
    const identity::CallableParameterKey& key) const noexcept {
  return impl->callableParameters.find(key.bytes());
}

}  // namespace zomlang::compiler::checker
