// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/workspace/materialization/verified-bound-module-query.h"

#include "compiler/binder/query/binding-query-rejection.h"
#include "compiler/binder/stable/stable-binding-codec.h"
#include "compiler/parser/query/parse-source-query.h"
#include "compiler/query/query-database.h"
#include "compiler/query/source-query-input.h"
#include "compiler/workspace/query/binding/workspace-owner-body-query.h"
#include "query-descriptor-inventory.generated.h"

namespace zomlang::compiler::workspace::module_graph_query {

namespace {

void appendOwnerLocalBindingFacts(zc::Vector<binder::OwnerLocalBindingFact>& result,
                                  zc::ArrayPtr<const binder::OwnerLocalBindingFact> facts) {
  for (const auto& fact : facts) {
    result.add(binder::OwnerLocalBindingFact{fact.identity, fact.node, fact.site.clone(), fact.kind,
                                             fact.name.clone(), fact.nameSpace, fact.declaringScope,
                                             fact.source.clone(), fact.activation});
  }
}

void appendAnonymousEntityFacts(zc::Vector<binder::AnonymousEntityFact>& result,
                                zc::ArrayPtr<const binder::AnonymousEntityFact> facts) {
  for (const auto& fact : facts) {
    result.add(binder::AnonymousEntityFact{fact.node, fact.site.clone(), fact.identity,
                                           fact.key.clone(), fact.source.clone()});
  }
}

zc::Vector<binder::DefinitionFact> cloneDefinitionFacts(
    zc::ArrayPtr<const binder::DefinitionFact> facts) {
  zc::Vector<binder::DefinitionFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Maybe<binder::MemberVisibility> memberVisibility;
    ZC_IF_SOME(value, fact.memberVisibility) { memberVisibility = value; }
    result.add(binder::DefinitionFact(
        fact.identity, fact.site.clone(), fact.kind, fact.name.clone(), fact.nameSpace,
        fact.declaringScope, fact.source.clone(), fact.activation, zc::mv(memberVisibility)));
  }
  return result;
}

zc::Vector<binder::ImplBindingFact> cloneImplementationBindings(
    zc::ArrayPtr<const binder::ImplBindingFact> facts) {
  zc::Vector<binder::ImplBindingFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Vector<identity::DefId> members(fact.members.size());
    for (const auto member : fact.members) { members.add(member); }
    result.add(binder::ImplBindingFact{fact.occurrence, fact.authority, fact.node, fact.scope,
                                       zc::mv(members), fact.source.clone()});
  }
  return result;
}

zc::Vector<binder::ScopeRecord> cloneScopeRecords(zc::ArrayPtr<const binder::ScopeRecord> records) {
  zc::Vector<binder::ScopeRecord> result(records.size());
  for (const auto& record : records) {
    zc::Maybe<binder::ScopeId> parent;
    ZC_IF_SOME(value, record.parent) { parent = value; }
    zc::Vector<binder::ScopeBindingEntry> bindings(record.bindings.size());
    for (const auto& entry : record.bindings) {
      zc::Maybe<identity::SourceSpan> alias;
      ZC_IF_SOME(value, entry.binding.aliasSpan) { alias = value.clone(); }
      bindings.add(binder::ScopeBindingEntry(
          entry.name.clone(),
          binder::NameBinding(entry.binding.bindingIdentity.clone(),
                              entry.binding.canonicalTarget.clone(), entry.binding.nameSpace,
                              entry.binding.origin, entry.binding.declarationSpan.clone(),
                              zc::mv(alias))));
    }
    result.add(binder::ScopeRecord(record.id, zc::mv(parent), record.owner.clone(), record.kind,
                                   zc::mv(bindings), record.source.clone()));
  }
  return result;
}

zc::Vector<binder::GenericParameterFact> cloneGenericParameterFacts(
    zc::ArrayPtr<const binder::GenericParameterFact> facts) {
  zc::Vector<binder::GenericParameterFact> result(facts.size());
  for (const auto& fact : facts) {
    result.add(binder::GenericParameterFact{fact.identity, fact.site.clone(), fact.name.clone(),
                                            fact.declaringScope, fact.source.clone()});
  }
  return result;
}

zc::Vector<binder::CallableParameterFact> cloneCallableParameterFacts(
    zc::ArrayPtr<const binder::CallableParameterFact> facts) {
  zc::Vector<binder::CallableParameterFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Maybe<identity::DeclaredDefinitionName> name;
    ZC_IF_SOME(value, fact.name) { name = value.clone(); }
    result.add(binder::CallableParameterFact{fact.identity, fact.site.clone(), zc::mv(name),
                                             fact.declaringScope, fact.source.clone(),
                                             fact.receiver});
  }
  return result;
}

zc::Vector<binder::ModuleAliasBindingFact> cloneModuleAliasFacts(
    zc::ArrayPtr<const binder::ModuleAliasBindingFact> facts) {
  zc::Vector<binder::ModuleAliasBindingFact> result(facts.size());
  for (const auto& fact : facts) {
    result.add(binder::ModuleAliasBindingFact{
        fact.node, fact.alias, fact.canonicalTarget,
        binder::ModuleAliasExportNamesRevision::fromDigest(fact.targetExportNamesRevision.digest()),
        fact.declarationSpan.clone(), fact.targetSpan.clone()});
  }
  return result;
}

zc::Vector<binder::LocalExportFact> cloneLocalExportFacts(
    zc::ArrayPtr<const binder::LocalExportFact> facts) {
  zc::Vector<binder::LocalExportFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Maybe<identity::SourceSpan> aliasSpan;
    ZC_IF_SOME(value, fact.aliasSpan) { aliasSpan = value.clone(); }
    zc::Vector<binder::ReexportProvenanceStep> reexportChain(fact.reexportChain.size());
    for (const auto& step : fact.reexportChain) { reexportChain.add(step.clone()); }
    result.add(binder::LocalExportFact{fact.node, fact.sourceBinding.clone(),
                                       fact.canonicalTarget.clone(), fact.bindingSpan.clone(),
                                       fact.canonicalDeclarationSpan.clone(), zc::mv(aliasSpan),
                                       fact.exportSpan.clone(), zc::mv(reexportChain)});
  }
  return result;
}

zc::Vector<binder::ImportBindingFact> cloneImportBindingFacts(
    zc::ArrayPtr<const binder::ImportBindingFact> facts) {
  zc::Vector<binder::ImportBindingFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Maybe<identity::SourceSpan> aliasSpan;
    ZC_IF_SOME(value, fact.aliasSpan) { aliasSpan = value.clone(); }
    zc::Vector<binder::ReexportProvenanceStep> reexportChain(fact.reexportChain.size());
    for (const auto& step : fact.reexportChain) { reexportChain.add(step.clone()); }
    result.add(binder::ImportBindingFact{
        fact.node, fact.binding.clone(), fact.canonicalTarget.clone(), fact.sourceModule,
        binder::ExportSurfaceRevision::fromDigest(fact.sourceRevision.digest()), fact.kind,
        fact.declarationSpan.clone(), zc::mv(aliasSpan), zc::mv(reexportChain)});
  }
  return result;
}

zc::Vector<binder::OwnerLocalBindingFact> cloneOwnerLocalBindingFacts(
    zc::ArrayPtr<const binder::OwnerLocalBindingFact> facts) {
  zc::Vector<binder::OwnerLocalBindingFact> result(facts.size());
  for (const auto& fact : facts) {
    result.add(binder::OwnerLocalBindingFact{fact.identity, fact.node, fact.site.clone(), fact.kind,
                                             fact.name.clone(), fact.nameSpace, fact.declaringScope,
                                             fact.source.clone(), fact.activation});
  }
  return result;
}

zc::Vector<binder::BindingResolution> cloneBindingResolutions(
    zc::ArrayPtr<const binder::BindingResolution> resolutions) {
  zc::Vector<binder::BindingResolution> result(resolutions.size());
  for (const auto& resolution : resolutions) {
    if (resolution.value.is<binder::BoundNameResolution>()) {
      const auto& name = resolution.value.get<binder::BoundNameResolution>();
      result.add(binder::BindingResolution{
          resolution.node, binder::BindingResolutionValue(binder::BoundNameResolution{
                               name.bindingIdentity.clone(), name.canonicalTarget.clone(),
                               name.nameSpace, name.origin})});
      continue;
    }
    if (resolution.value.is<binder::BoundLabelResolution>()) {
      const auto& label = resolution.value.get<binder::BoundLabelResolution>();
      result.add(binder::BindingResolution{
          resolution.node, binder::BindingResolutionValue(binder::BoundLabelResolution{
                               label.label.clone(), label.target.clone()})});
      continue;
    }
    ZC_UNREACHABLE
  }
  return result;
}

zc::Vector<binder::BoundSelfType> cloneSelfTypes(
    zc::ArrayPtr<const binder::BoundSelfType> selfTypes) {
  zc::Vector<binder::BoundSelfType> result(selfTypes.size());
  for (const auto& selfType : selfTypes) {
    const auto& owner = selfType.owner;
    if (owner.is<binder::NominalSelfOwner>()) {
      result.add(binder::BoundSelfType{selfType.syntax,
                                       binder::SelfOwner(binder::NominalSelfOwner{
                                           owner.get<binder::NominalSelfOwner>().definition}),
                                       selfType.source.clone()});
      continue;
    }
    if (owner.is<binder::InterfaceSelfOwner>()) {
      result.add(binder::BoundSelfType{selfType.syntax,
                                       binder::SelfOwner(binder::InterfaceSelfOwner{
                                           owner.get<binder::InterfaceSelfOwner>().definition}),
                                       selfType.source.clone()});
      continue;
    }
    ZC_UNREACHABLE
  }
  return result;
}

zc::Vector<binder::BoundThis> cloneThisBindings(zc::ArrayPtr<const binder::BoundThis> bindings) {
  zc::Vector<binder::BoundThis> result(bindings.size());
  for (const auto& binding : bindings) {
    result.add(binder::BoundThis{binding.expression,
                                 binder::ThisBinding{binding.binding.receiverParameter},
                                 binding.source.clone()});
  }
  return result;
}

zc::Vector<binder::ShadowTargetFact> cloneShadowTargetFacts(
    zc::ArrayPtr<const binder::ShadowTargetFact> shadows) {
  zc::Vector<binder::ShadowTargetFact> result(shadows.size());
  for (const auto& shadow : shadows) {
    result.add(binder::ShadowTargetFact{shadow.binding.clone(), shadow.target.clone()});
  }
  return result;
}

zc::Vector<binder::MaterializedFailedLookupFact> cloneMaterializedFailedLookups(
    zc::ArrayPtr<const binder::MaterializedFailedLookupFact> lookups) {
  zc::Vector<binder::MaterializedFailedLookupFact> result(lookups.size());
  for (const auto& lookup : lookups) {
    result.add(binder::MaterializedFailedLookupFact{lookup.node, lookup.nameSpace,
                                                    lookup.name.clone(), lookup.outcome.clone()});
  }
  return result;
}

zc::Vector<binder::MaterializedFailedControlTransferFact> cloneMaterializedFailedControlTransfers(
    zc::ArrayPtr<const binder::MaterializedFailedControlTransferFact> transfers) {
  zc::Vector<binder::MaterializedFailedControlTransferFact> result(transfers.size());
  for (const auto& transfer : transfers) {
    result.add(binder::MaterializedFailedControlTransferFact{transfer.node, transfer.kind,
                                                             transfer.reason});
  }
  return result;
}

zc::Vector<binder::ClosureFreeVariableFact> cloneClosureFreeVariableFacts(
    zc::ArrayPtr<const binder::ClosureFreeVariableFact> facts) {
  zc::Vector<binder::ClosureFreeVariableFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Vector<binder::FreeVariableFact> variables(fact.variables.size());
    for (const auto& variable : fact.variables) {
      zc::Vector<ast::NodeId> referenceSites(variable.referenceSites.size());
      for (const auto node : variable.referenceSites) { referenceSites.add(node); }
      variables.add(binder::FreeVariableFact{variable.target.clone(), zc::mv(referenceSites)});
    }
    result.add(binder::ClosureFreeVariableFact{fact.closure.clone(), zc::mv(variables)});
  }
  return result;
}

zc::Vector<binder::ExplicitClosureCaptureFact> cloneExplicitClosureCaptureFacts(
    zc::ArrayPtr<const binder::ExplicitClosureCaptureFact> facts) {
  zc::Vector<binder::ExplicitClosureCaptureFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Vector<binder::ExplicitCaptureBindingFact> captures(fact.captures.size());
    for (const auto& capture : fact.captures) {
      captures.add(binder::ExplicitCaptureBindingFact{capture.item, capture.target.clone(),
                                                      capture.source.clone()});
    }
    result.add(binder::ExplicitClosureCaptureFact{fact.closure.clone(), fact.captureList,
                                                  fact.source.clone(), zc::mv(captures)});
  }
  return result;
}

zc::Vector<binder::DeferredMemberFact> cloneDeferredMemberFacts(
    zc::ArrayPtr<const binder::DeferredMemberFact> facts) {
  zc::Vector<binder::DeferredMemberFact> result(facts.size());
  for (const auto& fact : facts) {
    zc::Vector<binder::Namespace> expectedNamespaces(fact.expectedNamespaces.size());
    for (const auto nameSpace : fact.expectedNamespaces) { expectedNamespaces.add(nameSpace); }
    zc::Vector<ast::NodeId> genericArguments(fact.genericArguments.size());
    for (const auto argument : fact.genericArguments) { genericArguments.add(argument); }
    result.add(binder::DeferredMemberFact{fact.node, fact.base, fact.member.clone(),
                                          zc::mv(expectedNamespaces), zc::mv(genericArguments),
                                          fact.source.clone()});
  }
  return result;
}

template <typename T>
void appendFacts(zc::Vector<T>& destination, zc::Vector<T>&& source) {
  for (auto& fact : source) { destination.add(zc::mv(fact)); }
}

zc::Vector<binder::NodeScopeFact> cloneNodeScopeFacts(
    zc::ArrayPtr<const binder::NodeScopeFact> facts) {
  zc::Vector<binder::NodeScopeFact> result(facts.size());
  for (const auto& fact : facts) { result.add(binder::NodeScopeFact{fact.node, fact.scope}); }
  return result;
}

zc::Vector<binder::LabelFact> cloneLabelFacts(zc::ArrayPtr<const binder::LabelFact> facts) {
  zc::Vector<binder::LabelFact> result(facts.size());
  for (const auto& fact : facts) {
    result.add(binder::LabelFact{fact.identity.clone(), fact.name.clone(), fact.owner.clone(),
                                 fact.statement, fact.target.clone(), fact.source.clone()});
  }
  return result;
}

zc::Vector<binder::ControlTransferFact> cloneControlTransferFacts(
    zc::ArrayPtr<const binder::ControlTransferFact> facts) {
  zc::Vector<binder::ControlTransferFact> result(facts.size());
  for (const auto& fact : facts) {
    const auto& target = fact.target;
    if (target.is<binder::ExplicitLabelControlTarget>()) {
      result.add(binder::ControlTransferFact{
          fact.node, fact.kind,
          binder::ControlTarget(binder::ExplicitLabelControlTarget{
              target.get<binder::ExplicitLabelControlTarget>().label.clone()}),
          fact.source.clone()});
      continue;
    }
    if (target.is<binder::LoopControlTarget>()) {
      result.add(binder::ControlTransferFact{fact.node, fact.kind,
                                             binder::ControlTarget(binder::LoopControlTarget{
                                                 target.get<binder::LoopControlTarget>().scope}),
                                             fact.source.clone()});
      continue;
    }
    result.add(binder::ControlTransferFact{fact.node, fact.kind,
                                           binder::ControlTarget(binder::MatchControlTarget{
                                               target.get<binder::MatchControlTarget>().scope}),
                                           fact.source.clone()});
  }
  return result;
}

struct AggregatedMaterializedBindingFacts final {
  zc::Vector<binder::NodeScopeFact> nodeScopes;
  zc::Vector<binder::BindingResolution> nodeBindings;
  zc::Vector<binder::BoundSelfType> selfTypes;
  zc::Vector<binder::BoundThis> thisBindings;
  zc::Vector<binder::DefinitionFact> definitions;
  zc::Vector<binder::ImplBindingFact> implementations;
  zc::Vector<binder::ScopeRecord> scopes;
  zc::Vector<binder::ModuleAliasBindingFact> moduleAliases;
  zc::Vector<binder::ImportBindingFact> imports;
  zc::Vector<binder::LocalExportFact> localExports;
  zc::Vector<binder::DeferredMemberFact> deferredMembers;
  zc::Vector<binder::LabelFact> labels;
  zc::Vector<binder::ControlTransferFact> controlTransfers;
  zc::Vector<binder::ShadowTargetFact> shadowTargets;
  zc::Vector<binder::ClosureFreeVariableFact> closureFreeVariables;
  zc::Vector<binder::ExplicitClosureCaptureFact> explicitClosureCaptures;
  zc::Vector<binder::GenericParameterFact> genericParameters;
  zc::Vector<binder::CallableParameterFact> callableParameters;
  zc::Vector<binder::OwnerLocalBindingFact> ownerLocalBindings;
  zc::Vector<binder::MaterializedFailedLookupFact> failedLookups;
  zc::Vector<binder::MaterializedFailedControlTransferFact> failedControlTransfers;

  ZC_NODISCARD binder::MaterializedBindingFacts view() const noexcept {
    return binder::MaterializedBindingFacts{nodeScopes.asPtr(),
                                            nodeBindings.asPtr(),
                                            selfTypes.asPtr(),
                                            thisBindings.asPtr(),
                                            definitions.asPtr(),
                                            implementations.asPtr(),
                                            scopes.asPtr(),
                                            moduleAliases.asPtr(),
                                            imports.asPtr(),
                                            localExports.asPtr(),
                                            deferredMembers.asPtr(),
                                            labels.asPtr(),
                                            controlTransfers.asPtr(),
                                            shadowTargets.asPtr(),
                                            closureFreeVariables.asPtr(),
                                            explicitClosureCaptures.asPtr(),
                                            genericParameters.asPtr(),
                                            callableParameters.asPtr(),
                                            ownerLocalBindings.asPtr(),
                                            failedLookups.asPtr(),
                                            failedControlTransfers.asPtr()};
  }
};

AggregatedMaterializedBindingFacts aggregateMaterializedBindingFacts(
    const MaterializedModuleSkeleton& skeleton,
    zc::ArrayPtr<const VerifiedBoundModule::OwnerBodyLease> ownerBodies) {
  AggregatedMaterializedBindingFacts result;
  appendFacts(result.nodeScopes, cloneNodeScopeFacts(skeleton.materializedNodeScopes()));
  appendFacts(result.definitions, cloneDefinitionFacts(skeleton.materializedDefinitions()));
  appendFacts(result.implementations,
              cloneImplementationBindings(skeleton.materializedImplementations()));
  appendFacts(result.scopes, cloneScopeRecords(skeleton.materializedScopes()));
  appendFacts(result.moduleAliases, cloneModuleAliasFacts(skeleton.materializedModuleAliases()));
  appendFacts(result.imports, cloneImportBindingFacts(skeleton.materializedImports()));
  appendFacts(result.localExports, cloneLocalExportFacts(skeleton.materializedLocalExports()));
  appendFacts(result.genericParameters,
              cloneGenericParameterFacts(skeleton.materializedGenericParameters()));
  appendFacts(result.callableParameters,
              cloneCallableParameterFacts(skeleton.materializedCallableParameters()));
  appendFacts(result.failedLookups,
              cloneMaterializedFailedLookups(skeleton.materializedFailedLookups()));
  for (const auto& bodyLease : ownerBodies) {
    const auto& body = bodyLease.capability();
    appendFacts(result.nodeScopes, cloneNodeScopeFacts(body.materializedNodeScopes()));
    appendFacts(result.nodeBindings, cloneBindingResolutions(body.materializedResolutions()));
    appendFacts(result.selfTypes, cloneSelfTypes(body.materializedSelfTypes()));
    appendFacts(result.thisBindings, cloneThisBindings(body.materializedThisBindings()));
    appendFacts(result.deferredMembers,
                cloneDeferredMemberFacts(body.materializedDeferredMembers()));
    appendFacts(result.labels, cloneLabelFacts(body.materializedLabels()));
    appendFacts(result.controlTransfers,
                cloneControlTransferFacts(body.materializedControlTransfers()));
    appendFacts(result.shadowTargets, cloneShadowTargetFacts(body.materializedShadowTargets()));
    appendFacts(result.closureFreeVariables,
                cloneClosureFreeVariableFacts(body.materializedClosureFreeVariables()));
    appendFacts(result.explicitClosureCaptures,
                cloneExplicitClosureCaptureFacts(body.materializedExplicitClosureCaptures()));
    appendFacts(result.ownerLocalBindings,
                cloneOwnerLocalBindingFacts(body.materializedOwnerLocalBindings()));
    appendFacts(result.failedLookups,
                cloneMaterializedFailedLookups(body.materializedFailedLookups()));
    appendFacts(result.failedControlTransfers,
                cloneMaterializedFailedControlTransfers(body.materializedFailedControlTransfers()));
  }
  return result;
}

using BoundModuleProviderResult = query::CapabilityProviderResult<VerifyBoundModule>;

bool graphContainsSource(const MaterializedModuleGraph& graph,
                         const identity::SourceFileKey& source) {
  for (const auto& entry : graph.sources()) {
    if (entry.key() == source) { return true; }
  }
  return false;
}

struct MaterializedModuleOwnership final {
  identity::CompilationUnitId compilationUnit;
  identity::CrateId crate;
};

zc::Maybe<MaterializedModuleOwnership> materializedModuleOwnership(
    const MaterializedModuleGraph& graph, const identity::ModuleKey& module) {
  for (const auto& materializedModule : graph.modules()) {
    if (materializedModule.key() != module) { continue; }
    for (const auto& materializedCrate : graph.crates()) {
      if (materializedCrate.key() != module.crate()) { continue; }
      for (const auto& materializedUnit : graph.units()) {
        if (materializedUnit.key() != materializedCrate.key().unit()) { continue; }
        return MaterializedModuleOwnership{materializedUnit.handle(), materializedCrate.handle()};
      }
      return zc::none;
    }
    return zc::none;
  }
  return zc::none;
}

bool validBoundModuleLeaseLineage(
    const VerifiedBoundModule::GraphLease& graph,
    const VerifiedBoundModule::SkeletonLease& skeleton, const identity::SourceFileKey& source,
    const VerifiedBoundModule::ParsedSourceLease& parsedSource,
    zc::ArrayPtr<const VerifiedBoundModule::OwnerBodyLease> ownerBodies) {
  const auto& graphValue = graph.capability();
  const auto& skeletonValue = skeleton.capability();
  const auto expectedOwners = skeletonValue.identities().stableWitness().bodyOwners().values();
  if (!skeletonValue.graphLease().samePublication(graph) ||
      !skeletonValue.parsedSourceLease().samePublication(parsedSource) ||
      graphValue.context() != skeletonValue.context() ||
      graphValue.revision() != skeletonValue.revision() ||
      graph.revision() != skeleton.revision() || graph.revision() != parsedSource.revision() ||
      skeletonValue.source() != source || !graphContainsSource(graphValue, source) ||
      parsedSource.capability().canonicalSourceKey() != source.encode().asPtr() ||
      parsedSource.capability().contentDigest() !=
          skeletonValue.dependencyProvenanceLease().capability().sourceDigest() ||
      ownerBodies.size() != expectedOwners.size()) {
    return false;
  }
  for (size_t index = 0; index < ownerBodies.size(); ++index) {
    const auto& lease = ownerBodies[index];
    const auto& body = lease.capability();
    if (!body.skeletonLease().samePublication(skeleton) || lease.revision() != graph.revision() ||
        body.context() != skeletonValue.context() || body.revision() != skeletonValue.revision() ||
        body.module() != skeletonValue.identities().module() || body.source() != source ||
        body.owner() != expectedOwners[index]) {
      return false;
    }
  }
  return true;
}

zc::Maybe<identity::DeclaredDefinitionName> closureSyntheticName(
    const binder::LocalSyntaxPath& path) {
  auto text = zc::str("__closure_");
  const auto components = path.components();
  for (size_t index = 0; index < components.size(); ++index) {
    text = zc::str(text.asPtr(), index == 0 ? "" : "_", components[index]);
  }
  return identity::DeclaredDefinitionName::fromSource(text.asPtr());
}

zc::Maybe<binder::MaterializedClosureDefinitionEntry> materializeClosureDefinition(
    const MaterializedModuleSkeleton& skeleton, identity::IdentityInternerSet& interners,
    const binder::StableClosureFact& fact, const binder::AnonymousEntityFact& materialized) {
  const auto context = skeleton.identities().context();
  zc::Vector<identity::EnclosingStableOwnerKey> owners;
  const auto& bodyOwner = fact.owner().owner();
  if (bodyOwner.kind() == binder::StableBodyOwnerKind::Definition) {
    const auto ownerDefinitionKey = bodyOwner.definitionKey();
    if (ownerDefinitionKey == zc::none) { return zc::none; }
    bool foundOwner = false;
    for (const auto& entry : skeleton.identities().definitions()) {
      if (entry.key() != ZC_ASSERT_NONNULL(ownerDefinitionKey)) { continue; }
      foundOwner = true;
      for (const auto& enclosing : entry.record().owners()) { owners.add(enclosing.clone()); }
      break;
    }
    if (!foundOwner) { return zc::none; }
    owners.add(identity::EnclosingStableOwnerKey::definition(
        ZC_ASSERT_NONNULL(ownerDefinitionKey).clone()));
  }
  auto name = closureSyntheticName(fact.closure().path());
  if (name == zc::none) { return zc::none; }
  auto record = identity::DefinitionIdentityRecord::from(
      skeleton.identities().stableWitness().module().clone(), zc::mv(owners),
      identity::DefinitionKind::Closure, identity::DefinitionNamespace::Value,
      ZC_ASSERT_NONNULL(name).clone(), zc::none);
  if (record == zc::none) { return zc::none; }
  const auto key = identity::DefinitionKey::compute(ZC_ASSERT_NONNULL(record));
  auto interned = interners.internDefinition(context, key, ZC_ASSERT_NONNULL(record));
  if (!interned.is<identity::DefId>()) { return zc::none; }
  const auto handle = interned.get<identity::DefId>();
  const auto reverse = interners.definition(handle);
  if (reverse == zc::none || !handle.belongsTo(context) ||
      ZC_ASSERT_NONNULL(reverse).handle() != handle || ZC_ASSERT_NONNULL(reverse).key() != key ||
      ZC_ASSERT_NONNULL(reverse).record() != ZC_ASSERT_NONNULL(record)) {
    return zc::none;
  }
  return binder::MaterializedClosureDefinitionEntry{materialized.node,
                                                    materialized.site.clone(),
                                                    handle,
                                                    key.clone(),
                                                    zc::mv(ZC_ASSERT_NONNULL(record)),
                                                    fact.closure().clone(),
                                                    materialized.source.clone()};
}

zc::Maybe<zc::Vector<binder::MaterializedClosureDefinitionEntry>> materializeClosureDefinitions(
    const MaterializedModuleSkeleton& skeleton, identity::IdentityInternerSet& interners,
    zc::ArrayPtr<const VerifiedBoundModule::OwnerBodyLease> ownerBodies) {
  zc::Vector<binder::MaterializedClosureDefinitionEntry> result;
  for (const auto& lease : ownerBodies) {
    const auto& body = lease.capability();
    for (const auto& closure : body.stableWitness().closures().values()) {
      zc::Maybe<const binder::AnonymousEntityFact&> materialized;
      for (const auto& anonymous : body.materializedAnonymousEntities()) {
        if (anonymous.key.role() == binder::AnonymousOwnerLocalRole::Closure &&
            anonymous.key == closure.closure()) {
          if (materialized != zc::none) { return zc::none; }
          materialized = anonymous;
        }
      }
      if (materialized == zc::none) { return zc::none; }
      auto entry = materializeClosureDefinition(skeleton, interners, closure,
                                                ZC_ASSERT_NONNULL(materialized));
      if (entry == zc::none) { return zc::none; }
      result.add(zc::mv(ZC_ASSERT_NONNULL(entry)));
    }
  }
  return result;
}

}  // namespace

struct VerifiedBoundModule::Impl final {
  Impl(GraphLease&& graph, SkeletonLease&& skeleton, identity::SourceFileKey&& source,
       ParsedSourceLease&& parsedSource, identity::CompilationUnitId compilationUnit,
       identity::CrateId crate, zc::Vector<OwnerBodyLease>&& ownerBodies,
       binder::ImmutableDefinitionInventory&& definitions,
       binder::ImmutableBindingMetadata&& bindings) noexcept
      : graph(zc::mv(graph)),
        skeleton(zc::mv(skeleton)),
        source(zc::mv(source)),
        parsedSource(zc::mv(parsedSource)),
        compilationUnit(compilationUnit),
        crate(crate),
        ownerBodies(zc::mv(ownerBodies)),
        definitions(zc::mv(definitions)),
        bindings(zc::mv(bindings)) {}

  GraphLease graph;
  SkeletonLease skeleton;
  identity::SourceFileKey source;
  ParsedSourceLease parsedSource;
  identity::CompilationUnitId compilationUnit;
  identity::CrateId crate;
  zc::Vector<OwnerBodyLease> ownerBodies;
  binder::ImmutableDefinitionInventory definitions;
  binder::ImmutableBindingMetadata bindings;
};

VerifiedBoundModule::VerifiedBoundModule(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedBoundModule::~VerifiedBoundModule() noexcept(false) = default;
VerifiedBoundModule::VerifiedBoundModule(VerifiedBoundModule&&) noexcept = default;
VerifiedBoundModule& VerifiedBoundModule::operator=(VerifiedBoundModule&&) noexcept = default;

zc::Maybe<VerifiedBoundModule> VerifiedBoundModule::from(
    GraphLease&& graph, SkeletonLease&& skeleton, identity::SourceFileKey&& source,
    ParsedSourceLease&& parsedSource, zc::Vector<OwnerBodyLease>&& ownerBodies,
    zc::Vector<binder::MaterializedClosureDefinitionEntry>&& closureDefinitions) {
  if (graph.revision() != graph.capability().revision() ||
      skeleton.revision() != skeleton.capability().revision() ||
      !validBoundModuleLeaseLineage(graph, skeleton, source, parsedSource, ownerBodies.asPtr())) {
    return zc::none;
  }
  auto ownership = materializedModuleOwnership(graph.capability(), skeleton.capability().module());
  if (ownership == zc::none ||
      skeleton.capability().bindingSurface().sourceModule() !=
          skeleton.capability().identities().module() ||
      skeleton.capability().bindingSurface().sourceCompilationUnit() !=
          ZC_ASSERT_NONNULL(ownership).compilationUnit) {
    return zc::none;
  }
  zc::Vector<binder::BoundOwnerBody> definitionBodies;
  zc::Vector<binder::BoundOwnerBody> bindingBodies;
  zc::Vector<binder::OwnerLocalBindingFact> ownerLocalBindings;
  zc::Vector<binder::AnonymousEntityFact> anonymousEntities;
  for (const auto& ownerBody : ownerBodies) {
    definitionBodies.add(ownerBody.capability().stableWitness().clone());
    bindingBodies.add(ownerBody.capability().stableWitness().clone());
    appendOwnerLocalBindingFacts(ownerLocalBindings,
                                 ownerBody.capability().materializedOwnerLocalBindings());
    appendAnonymousEntityFacts(anonymousEntities,
                               ownerBody.capability().materializedAnonymousEntities());
  }
  auto definitions = binder::ImmutableDefinitionInventory::from(
      skeleton.capability().identities().clone(), zc::mv(definitionBodies),
      skeleton.capability().materializedDefinitions(),
      skeleton.capability().materializedGenericParameters(),
      skeleton.capability().materializedCallableParameters(),
      skeleton.capability().materializedImplementations(), ownerLocalBindings.asPtr(),
      anonymousEntities.asPtr(), closureDefinitions.asPtr());
  if (definitions == zc::none) { return zc::none; }
  auto materializedFacts =
      aggregateMaterializedBindingFacts(skeleton.capability(), ownerBodies.asPtr());
  auto bindings = binder::ImmutableBindingMetadata::from(
      skeleton.capability().context(), skeleton.capability().revision(),
      skeleton.capability().fingerprint(),
      skeleton.capability().identities().stableWitness().clone(), zc::mv(bindingBodies),
      materializedFacts.view());
  if (bindings == zc::none) { return zc::none; }
  return VerifiedBoundModule(
      zc::heap<Impl>(zc::mv(graph), zc::mv(skeleton), zc::mv(source), zc::mv(parsedSource),
                     ZC_ASSERT_NONNULL(ownership).compilationUnit,
                     ZC_ASSERT_NONNULL(ownership).crate, zc::mv(ownerBodies),
                     zc::mv(ZC_ASSERT_NONNULL(definitions)), zc::mv(ZC_ASSERT_NONNULL(bindings))));
}

const incremental_binding_query::CompilationRootSetQueryKey& VerifiedBoundModule::contextRoots()
    const noexcept {
  return skeletonLease().capability().contextRoots();
}

const identity::ModuleKey& VerifiedBoundModule::module() const noexcept {
  return skeletonLease().capability().module();
}

identity::SemanticContextBrand VerifiedBoundModule::context() const noexcept {
  return skeletonLease().capability().context();
}

query::DatabaseRevision VerifiedBoundModule::revision() const noexcept {
  return skeletonLease().capability().revision();
}

const identity::ContextFingerprint& VerifiedBoundModule::fingerprint() const noexcept {
  return skeletonLease().capability().fingerprint();
}

identity::CompilationUnitId VerifiedBoundModule::compilationUnit() const noexcept {
  return impl->compilationUnit;
}

identity::CrateId VerifiedBoundModule::crate() const noexcept { return impl->crate; }

const identity::SourceFileKey& VerifiedBoundModule::source() const noexcept { return impl->source; }

const VerifiedBoundModule::GraphLease& VerifiedBoundModule::graphLease() const noexcept {
  return impl->graph;
}

const VerifiedBoundModule::SkeletonLease& VerifiedBoundModule::skeletonLease() const noexcept {
  return impl->skeleton;
}

const VerifiedBoundModule::ParsedSourceLease& VerifiedBoundModule::parsedSourceLease()
    const noexcept {
  return impl->parsedSource;
}

zc::ArrayPtr<const VerifiedBoundModule::OwnerBodyLease> VerifiedBoundModule::ownerBodyLeases()
    const noexcept {
  return impl->ownerBodies.asPtr();
}

const binder::ImmutableDefinitionInventory& VerifiedBoundModule::definitions() const noexcept {
  return impl->definitions;
}

const binder::ImmutableBindingMetadata& VerifiedBoundModule::bindings() const noexcept {
  return impl->bindings;
}

const binder::VerifiedExportSurface& VerifiedBoundModule::bindingSurface() const noexcept {
  return skeletonLease().capability().bindingSurface();
}

zc::Array<uint8_t> VerifyBoundModule::encodeKey(const Key& key) { return key.encodeCanonical(); }

zc::Maybe<VerifyBoundModule::Key> VerifyBoundModule::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return incremental_binding_query::ContextualModuleKey::decodeCanonical(bytes);
}

query::CapabilityProviderResult<VerifyBoundModule> VerifyBoundModule::provide(
    query::CapabilityQueryContext<VerifyBoundModule>& context, const Key& key) {
  auto graph = context.getCapability<MaterializeModuleGraph>(key.contextRoots().clone());
  if (graph.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<BoundModuleProviderResult>(graph);
  }
  if (graph.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<BoundModuleProviderResult>(graph);
  }
  if (graph.isRuntimeRejected()) {
    return BoundModuleProviderResult::runtimeRejected(graph.runtimeFailure());
  }
  if (!graph.isPublished()) {
    return BoundModuleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto skeleton = context.getCapability<MaterializeModuleSkeleton>(key.clone());
  if (skeleton.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<BoundModuleProviderResult>(skeleton);
  }
  if (skeleton.isKeyRejected()) {
    return binder::forwardBindingKeyRejection<BoundModuleProviderResult>(skeleton);
  }
  if (skeleton.isRuntimeRejected()) {
    return BoundModuleProviderResult::runtimeRejected(skeleton.runtimeFailure());
  }
  if (!skeleton.isPublished()) {
    return BoundModuleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  const auto& source = skeleton.lease().capability().source();
  auto sourceKey = identity::source_query::StableSourceQueryKey::fromVerified(source);
  if (sourceKey == zc::none) {
    return BoundModuleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto parsed =
      context.getCapability<parser::ParseSourceQuery>(zc::mv(ZC_ASSERT_NONNULL(sourceKey)));
  if (parsed.isSourceRejected()) {
    return binder::forwardBindingSourceRejection<BoundModuleProviderResult>(parsed);
  }
  if (parsed.isRuntimeRejected()) {
    return BoundModuleProviderResult::runtimeRejected(parsed.runtimeFailure());
  }
  if (!parsed.isPublished()) {
    return BoundModuleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto selectedSource = source.clone();
  zc::Vector<VerifiedBoundModule::OwnerBodyLease> ownerBodies;
  for (const auto& owner :
       skeleton.lease().capability().identities().stableWitness().bodyOwners().values()) {
    auto ownerKey = incremental_binding_query::ContextualBodyOwnerKey::from(
        key.contextRoots().clone(), owner.clone());
    auto body = context.getCapability<MaterializeOwnerBody>(zc::mv(ownerKey));
    if (body.isSourceRejected()) {
      return binder::forwardBindingSourceRejection<BoundModuleProviderResult>(body);
    }
    if (body.isKeyRejected()) {
      return binder::forwardBindingKeyRejection<BoundModuleProviderResult>(body);
    }
    if (body.isRuntimeRejected()) {
      return BoundModuleProviderResult::runtimeRejected(body.runtimeFailure());
    }
    if (!body.isPublished()) {
      return BoundModuleProviderResult::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    ownerBodies.add(zc::mv(body).takeLease());
  }
  auto resources =
      context.template semanticContextResources<ModuleGraphIdentityMaterializationResources>();
  if (resources == zc::none ||
      ZC_ASSERT_NONNULL(resources).semanticContext() != skeleton.lease().capability().context()) {
    return BoundModuleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto closureDefinitions = materializeClosureDefinitions(
      skeleton.lease().capability(), ZC_ASSERT_NONNULL(resources).identityInterners(),
      ownerBodies.asPtr());
  if (closureDefinitions == zc::none) {
    return BoundModuleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto candidate =
      VerifiedBoundModule::from(zc::mv(graph).takeLease(), zc::mv(skeleton).takeLease(),
                                zc::mv(selectedSource), zc::mv(parsed).takeLease(),
                                zc::mv(ownerBodies), zc::mv(ZC_ASSERT_NONNULL(closureDefinitions)));
  if (candidate == zc::none) {
    return BoundModuleProviderResult::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto owned = zc::heap<Capability>(zc::mv(ZC_ASSERT_NONNULL(candidate)));
  return BoundModuleProviderResult::candidate(zc::mv(owned));
}

bool VerifyBoundModule::verify(query::CapabilityQueryContext<VerifyBoundModule>& context,
                               const Key& key, const Capability& candidate) {
  return candidate.contextRoots() == key.contextRoots() && candidate.module() == key.module() &&
         candidate.graphLease().revision() == context.snapshotRevision() &&
         candidate.definitions().module() ==
             candidate.skeletonLease().capability().identities().module() &&
         candidate.bindings().semanticContext() == candidate.context();
}

bool registerBoundModuleQueries(query::QueryDatabase& database) {
  return database.registerDescriptor<MaterializeModuleSkeleton>().isRegistered() &&
         database.registerDescriptor<MaterializeOwnerBody>().isRegistered() &&
         database.registerDescriptor<VerifyBoundModule>().isRegistered();
}

}  // namespace zomlang::compiler::workspace::module_graph_query

namespace zomlang::compiler::query {

using VerifyBoundModuleDescriptor = workspace::module_graph_query::VerifyBoundModule;

zc::Array<uint8_t> CapabilityFailureContract<
    VerifyBoundModuleDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::encode(const Sequence& diagnostics) {
  auto encoded = binder::encodeStableBindingDiagnosticFacts(diagnostics.values());
  return zc::mv(ZC_ASSERT_NONNULL(encoded));
}

zc::Maybe<CapabilityFailureContract<VerifyBoundModuleDescriptor,
                                    SourceRejection<diagnostics::DiagnosticFact>>::Sequence>
CapabilityFailureContract<
    VerifyBoundModuleDescriptor,
    SourceRejection<diagnostics::DiagnosticFact>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  auto facts = binder::decodeStableBindingDiagnosticFacts(bytes);
  if (facts == zc::none) { return zc::none; }
  return Sequence(zc::mv(ZC_ASSERT_NONNULL(facts)));
}

CapabilityRejectionCheck CapabilityFailureContract<VerifyBoundModuleDescriptor,
                                                   SourceRejection<diagnostics::DiagnosticFact>>::
    verify(CapabilityQueryContext<VerifyBoundModuleDescriptor>& context,
           const VerifyBoundModuleDescriptor::Key& key, const Sequence& diagnostics) {
  const auto matches = [&](const auto& actual) {
    return actual.values() == diagnostics.values() ? CapabilityRejectionCheck::Verified
                                                   : CapabilityRejectionCheck::Rejected;
  };
  auto graph = context.getCapability<workspace::module_graph_query::MaterializeModuleGraph>(
      key.contextRoots().clone());
  if (graph.isSourceRejected()) { return matches(graph.diagnostics()); }
  auto skeleton =
      context.getCapability<workspace::module_graph_query::MaterializeModuleSkeleton>(key.clone());
  if (skeleton.isSourceRejected()) { return matches(skeleton.diagnostics()); }
  if (!skeleton.isPublished()) { return CapabilityRejectionCheck::Rejected; }
  auto sourceKey = identity::source_query::StableSourceQueryKey::fromVerified(
      skeleton.lease().capability().source());
  if (sourceKey == zc::none) { return CapabilityRejectionCheck::Rejected; }
  auto parsed =
      context.getCapability<parser::ParseSourceQuery>(zc::mv(ZC_ASSERT_NONNULL(sourceKey)));
  if (parsed.isSourceRejected()) { return matches(parsed.diagnostics()); }
  if (!parsed.isPublished()) { return CapabilityRejectionCheck::Rejected; }
  for (const auto& owner :
       skeleton.lease().capability().identities().stableWitness().bodyOwners().values()) {
    auto ownerKey = workspace::incremental_binding_query::ContextualBodyOwnerKey::from(
        key.contextRoots().clone(), owner.clone());
    auto body = context.getCapability<workspace::module_graph_query::MaterializeOwnerBody>(
        zc::mv(ownerKey));
    if (body.isSourceRejected()) { return matches(body.diagnostics()); }
  }
  return CapabilityRejectionCheck::Rejected;
}

zc::Array<uint8_t> CapabilityFailureContract<
    VerifyBoundModuleDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::encode(const binder::BinderKeyFailure& failure) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::encode(failure);
}

zc::Maybe<binder::BinderKeyFailure> CapabilityFailureContract<
    VerifyBoundModuleDescriptor,
    KeyRejection<binder::BinderKeyFailure>>::decode(zc::ArrayPtr<const uint8_t> bytes) {
  return binder::StableBindingCodec<binder::BinderKeyFailure>::decode(bytes);
}

CapabilityRejectionCheck
CapabilityFailureContract<VerifyBoundModuleDescriptor, KeyRejection<binder::BinderKeyFailure>>::
    verify(CapabilityQueryContext<VerifyBoundModuleDescriptor>& context,
           const VerifyBoundModuleDescriptor::Key& key, const binder::BinderKeyFailure& failure) {
  auto graph = context.getCapability<workspace::module_graph_query::MaterializeModuleGraph>(
      key.contextRoots().clone());
  if (graph.isKeyRejected()) {
    return graph.keyFailure() == failure ? CapabilityRejectionCheck::Verified
                                         : CapabilityRejectionCheck::Rejected;
  }
  auto skeleton =
      context.getCapability<workspace::module_graph_query::MaterializeModuleSkeleton>(key.clone());
  if (skeleton.isKeyRejected()) {
    return skeleton.keyFailure() == failure ? CapabilityRejectionCheck::Verified
                                            : CapabilityRejectionCheck::Rejected;
  }
  if (!skeleton.isPublished()) { return CapabilityRejectionCheck::Rejected; }
  auto sourceKey = identity::source_query::StableSourceQueryKey::fromVerified(
      skeleton.lease().capability().source());
  if (sourceKey == zc::none) { return CapabilityRejectionCheck::Rejected; }
  auto parsed =
      context.getCapability<parser::ParseSourceQuery>(zc::mv(ZC_ASSERT_NONNULL(sourceKey)));
  if (!parsed.isPublished()) { return CapabilityRejectionCheck::Rejected; }
  for (const auto& owner :
       skeleton.lease().capability().identities().stableWitness().bodyOwners().values()) {
    auto ownerKey = workspace::incremental_binding_query::ContextualBodyOwnerKey::from(
        key.contextRoots().clone(), owner.clone());
    auto body = context.getCapability<workspace::module_graph_query::MaterializeOwnerBody>(
        zc::mv(ownerKey));
    if (body.isKeyRejected()) {
      return body.keyFailure() == failure ? CapabilityRejectionCheck::Verified
                                          : CapabilityRejectionCheck::Rejected;
    }
  }
  return CapabilityRejectionCheck::Rejected;
}

}  // namespace zomlang::compiler::query
