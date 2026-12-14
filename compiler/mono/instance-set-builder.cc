// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mono/instance-set-builder.h"

#include "compiler/checker/facts/checked-facts-repository.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/diagnostics/identity-invariant.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mono/instance-fixpoint.h"
#include "compiler/mono/instance-set.h"
#include "compiler/ownership/overlay/ownership-checked-mir.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/debug.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mono {
namespace {

using checker::checked::CanonicalSubstitutionId;
using checker::checked::CheckedFactsRecordView;
using checker::checked::SubstitutionData;
using checker::checked::WitnessArgumentsId;
using identity::IdentityInvariant;
using identity::IdentityInvariantKind;
using identity::SourceSpan;
using ir::InstanceId;
using ir::IrFailureDescriptor;
using ir::IrFailureDetail;
using ir::IrFailureFactory;
using ir::IrFailureKind;
using ir::IrFailureOwner;
using ir::IrFailurePhase;
using ir::IrOperationResult;
using mir::MirFunction;
using type::SemanticTypeStore;

/// \brief Repository-backed evidence provider for one module's mono pass.
class SessionMonoEvidenceProvider final : public MonoEvidenceProvider {
public:
  SessionMonoEvidenceProvider(const ownership::CheckedMir& checkedMir,
                              const checker::signature::VerifiedSignatureFacts& signatures,
                              const CheckedFactsRecordView& records,
                              const checker::CheckerIdentityAuthority& identities)
      : facts(records.facts()), identities(identities) {
    for (const auto& function : checkedMir.builtMir().functions()) {
      templates.insert(function.owner, function);
    }
    for (const auto& signature : signatures.signatures()) {
      const auto& payload = signature.payload.variant();
      if (!payload.is<checker::signature::CallableSignature>()) { continue; }
      const auto& callable = payload.get<checker::signature::CallableSignature>();
      if (!callable.genericParameters.empty()) { generics.insert(signature.definition, callable); }
    }
  }

  zc::Maybe<const MirFunction&> templateFor(identity::DefId definition) const override {
    ZC_IF_SOME(function, templates.find(definition)) { return function; }
    return zc::none;
  }

  bool isGeneric(identity::DefId definition) const { return generics.find(definition) != zc::none; }

  zc::Maybe<zc::Vector<identity::GenericParameterKey>> genericParameterKeys(
      identity::DefId definition) const override {
    ZC_IF_SOME(callable, generics.find(definition)) {
      zc::Vector<identity::GenericParameterKey> keys;
      for (const auto& parameter : ZC_ASSERT_NONNULL(callable).genericParameters) {
        keys.add(parameter.parameter.clone());
      }
      return zc::mv(keys);
    }
    return zc::none;
  }

  zc::Maybe<const SubstitutionData&> substitution(CanonicalSubstitutionId id) const override {
    ZC_IF_SOME(checked, facts) {
      return checked.substitutionStore().lookup(id).map(
          [](const auto& record) -> const SubstitutionData& { return record.value; });
    }
    return zc::none;
  }
  zc::Maybe<zc::ArrayPtr<const uint8_t>> substitutionRecord(
      CanonicalSubstitutionId id) const override {
    ZC_IF_SOME(checked, facts) {
      return checked.substitutionStore().lookup(id).map(
          [](const auto& record) { return record.canonicalRecord.asPtr(); });
    }
    return zc::none;
  }
  zc::Maybe<zc::ArrayPtr<const uint8_t>> witnessRecord(WitnessArgumentsId id) const override {
    ZC_IF_SOME(checked, facts) {
      return checked.witnessStore().lookup(id).map(
          [](const auto& record) { return record.canonicalRecord.asPtr(); });
    }
    return zc::none;
  }
  zc::Maybe<zc::Array<uint8_t>> definitionKey(identity::DefId definition) const override {
    auto entry = identities.definition(definition);
    if (entry == zc::none) { return zc::none; }
    return ZC_ASSERT_NONNULL(entry).key().encode();
  }

private:
  zc::HashMap<identity::DefId, zc::Maybe<const MirFunction&>> templates;
  zc::HashMap<identity::DefId, zc::Maybe<const checker::signature::CallableSignature&>> generics;
  zc::Maybe<const checker::checked::VerifiedCheckedFacts&> facts;
  const checker::CheckerIdentityAuthority& identities;
};

/// \brief Expands instance identities from definition keys and frozen records.
class MonoIdentityResolver final : public ir::IrFailureIdentityResolver {
public:
  MonoIdentityResolver(const checker::CheckerIdentityAuthority& identities,
                       const CheckedFactsRecordView& records)
      : identities(identities), records(records) {}

  ir::ExpandedIrIdentityResult expand(identity::ModuleId module) const override {
    auto entry = identities.module(module);
    if (entry == zc::none) { return rejectIdentity(); }
    return encodeExpanded(ZC_ASSERT_NONNULL(entry).key().encode());
  }

  ir::ExpandedIrIdentityResult expand(identity::DefId definition) const override {
    auto entry = identities.definition(definition);
    if (entry == zc::none) { return rejectIdentity(); }
    return encodeExpanded(ZC_ASSERT_NONNULL(entry).key().encode());
  }

  ir::ExpandedIrIdentityResult expand(InstanceId instance) const override {
    auto definition = identities.definition(instance.definition());
    auto substitution = records.substitutionRecord(instance.substitution());
    auto witness = records.witnessRecord(instance.witnesses());
    if (definition == zc::none || substitution == zc::none || witness == zc::none) {
      return rejectIdentity();
    }
    auto frame =
        ir::encodeInstanceIdentity(ZC_ASSERT_NONNULL(definition).key().encode().asPtr(),
                                   ZC_ASSERT_NONNULL(substitution), ZC_ASSERT_NONNULL(witness));
    if (frame == zc::none) { return rejectIdentity(); }
    return encodeExpanded(zc::mv(ZC_ASSERT_NONNULL(frame)));
  }

private:
  static ir::ExpandedIrIdentityResult encodeExpanded(zc::Array<uint8_t>&& bytes) {
    auto expanded = ir::ExpandedIrIdentity::from(zc::mv(bytes));
    if (expanded == zc::none) { return rejectIdentity(); }
    return ir::ExpandedIrIdentityValue{zc::mv(ZC_ASSERT_NONNULL(expanded))};
  }

  static ir::RejectedIrIdentityValue rejectIdentity() {
    zc::Maybe<zc::Array<uint8_t>> noKey;
    zc::Maybe<identity::UnbrandedSourceRange> noRange;
    auto invariant = IdentityInvariant::from(
        IdentityInvariantKind::InvalidHandle, identity::IdentityAllocationPhase::Registry,
        zc::mv(noKey), zc::mv(noRange), identity::IdentityApiSite::HandleLookup, 0);
    return ir::RejectedIrIdentityValue{zc::mv(ZC_ASSERT_NONNULL(invariant))};
  }

  const checker::CheckerIdentityAuthority& identities;
  const CheckedFactsRecordView& records;
};

IdentityInvariant invalidMonoIdentity() {
  zc::Maybe<zc::Array<uint8_t>> noKey;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto invariant = IdentityInvariant::from(
      IdentityInvariantKind::InvalidHandle, identity::IdentityAllocationPhase::Registry,
      zc::mv(noKey), zc::mv(noRange), identity::IdentityApiSite::HandleLookup, 0);
  return zc::mv(ZC_ASSERT_NONNULL(invariant));
}

template <typename VerifiedValue>
IrOperationResult<VerifiedValue> rejectMonoIdentity(IdentityInvariant invariant) {
  zc::Vector<IdentityInvariant> failures;
  failures.add(zc::mv(invariant));
  auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
  ZC_IF_SOME(values, sorted) {
    return IrOperationResult<VerifiedValue>::identityInvariantRejected(zc::mv(values));
  }
  ZC_UNREACHABLE
}

/// \brief Admits one legal mono capability descriptor into a sorted failure set.
///
/// Mono descriptors are constructed exclusively in legal 0x0a matrix rows; the
/// fallback context (needed by the admission API) is therefore never consumed.
template <typename VerifiedValue>
IrOperationResult<VerifiedValue> rejectMonoCapability(IrFailureKind kind, InstanceId owner,
                                                      IrFailureDetail&& detail,
                                                      zc::Maybe<SourceSpan> span,
                                                      const ir::IrFailureIdentityResolver& resolver,
                                                      uint32_t ordinal) {
  zc::Maybe<ir::IrFailureSite> site;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::CapabilityRejected, ir::IrFailurePhase::Monomorphization, kind,
      ir::IrFailureOwner::instance(owner), zc::mv(site), detail.clone(), zc::mv(span),
      zc::Vector<uint32_t>(), ordinal);
  ZC_IREQUIRE(ir::isLegalIrFailureShape(descriptor.shape()),
              "mono capability descriptor must be a legal RFC 0010 matrix row");
  auto fallback = ir::IrFailureFallbackContext::from(
      ir::IrFailurePhase::MirConstruction, ir::IrFailureOwner::definition(owner.definition()));
  ZC_IREQUIRE(fallback != zc::none, "mono fallback context must be a legal matrix row");
  auto admitted =
      IrFailureFactory::admit(zc::mv(descriptor), ZC_ASSERT_NONNULL(fallback), resolver);
  if (admitted.is<ir::IdentityRejectedIrFailureDescriptor>()) {
    return rejectMonoIdentity<VerifiedValue>(
        zc::mv(admitted).get<ir::IdentityRejectedIrFailureDescriptor>().failure);
  }
  zc::Vector<ir::IrFailureFact> facts;
  if (admitted.is<ir::AcceptedIrFailureDescriptor>()) {
    facts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
  } else {
    facts.add(zc::mv(admitted).get<ir::FallbackIrFailureDescriptor>().fact);
  }
  auto sorted = ir::SortedCapabilityFailureFacts::from(zc::mv(facts));
  ZC_IF_SOME(values, sorted) {
    return IrOperationResult<VerifiedValue>::capabilityRejected(zc::mv(values));
  }
  ZC_UNREACHABLE
}

/// \brief Selects the non-generic source roots in deterministic MIR order.
zc::Vector<const MirFunction*> sourceRoots(const ownership::CheckedMir& checkedMir,
                                           const SessionMonoEvidenceProvider& provider) {
  zc::Vector<const MirFunction*> roots;
  for (const auto& function : checkedMir.builtMir().functions()) {
    if (!provider.isGeneric(function.owner)) { roots.add(&function); }
  }
  return roots;
}

zc::Vector<InstanceId> cloneChain(zc::ArrayPtr<const InstanceId> chain) {
  zc::Vector<InstanceId> cloned;
  for (const auto& instance : chain) { cloned.add(instance); }
  return cloned;
}

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  for (size_t i = 0; i < left.size() && i < right.size(); ++i) {
    if (left[i] != right[i]) { return left[i] < right[i]; }
  }
  return left.size() < right.size();
}

const checker::signature::CallableSignature* genericCallable(
    const checker::signature::VerifiedSignatureFacts& signatures, identity::DefId definition) {
  for (const auto& signature : signatures.signatures()) {
    if (signature.definition != definition ||
        !signature.payload.variant().is<checker::signature::CallableSignature>()) {
      continue;
    }
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    if (!callable.genericParameters.empty()) return &callable;
  }
  return nullptr;
}

bool sameTypeArguments(zc::ArrayPtr<const identity::SemanticTypeId> left,
                       zc::ArrayPtr<const identity::SemanticTypeId> right) {
  if (left.size() != right.size()) return false;
  for (size_t index = 0; index < left.size(); ++index) {
    if (left[index] != right[index]) return false;
  }
  return true;
}

bool substitutionMatches(zc::ArrayPtr<const identity::GenericParameterKey> keys,
                         const SubstitutionData& substitution) {
  if (keys.size() != substitution.parameters.size() ||
      substitution.parameters.size() != substitution.arguments.size()) {
    return false;
  }
  for (size_t index = 0; index < keys.size(); ++index) {
    if (keys[index] != substitution.parameters[index]) return false;
  }
  return true;
}

/// \brief One independently derived witness row for a bounded instance.
struct ExpectedWitness final {
  identity::SemanticTypeId subject;
  checker::signature::InterfaceInstantiation interface;
  bool marker;
};

bool buildExpectedWitnesses(const MonomorphizationInput& input,
                            const checker::signature::CallableSignature& callable,
                            const SubstitutionData& substitution,
                            zc::Vector<ExpectedWitness>& expected) {
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  for (size_t index = 0; index < substitution.parameters.size(); ++index) {
    substitutions.add(type::semantic::TypeSubstitution{substitution.parameters[index].clone(),
                                                       substitution.arguments[index]});
  }
  if (callable.genericParameters.size() != substitution.arguments.size()) return false;
  for (size_t parameterIndex = 0; parameterIndex < callable.genericParameters.size();
       ++parameterIndex) {
    const auto& generic = callable.genericParameters[parameterIndex];
    const auto subject = substitution.arguments[parameterIndex];
    for (const auto& bound : generic.bounds) {
      zc::Vector<identity::SemanticTypeId> arguments;
      for (const auto argument : bound.arguments) {
        auto substituted =
            type::semantic::substituteType(input.semanticTypes, argument, substitutions.asPtr());
        if (!substituted.template is<identity::SemanticTypeId>()) return false;
        const auto id = substituted.template get<identity::SemanticTypeId>();
        if (type::semantic::containsOpenType(input.semanticTypes, id)) return false;
        arguments.add(id);
      }
      expected.add(ExpectedWitness{
          subject, checker::signature::InterfaceInstantiation{bound.interface, zc::mv(arguments)},
          false});
    }
    for (const auto marker : generic.markerBounds) {
      expected.add(ExpectedWitness{subject,
                                   checker::signature::InterfaceInstantiation{
                                       marker, zc::Vector<identity::SemanticTypeId>()},
                                   true});
    }
  }
  return true;
}

bool associatedBindingsMatch(
    zc::ArrayPtr<const checker::checked::AssociatedTypeBindingData> witnessBindings,
    zc::ArrayPtr<const checker::signature::AssociatedTypeBindingData> headBindings) {
  if (witnessBindings.size() != headBindings.size()) return false;
  for (size_t index = 0; index < witnessBindings.size(); ++index) {
    if (witnessBindings[index].associated != headBindings[index].associated ||
        witnessBindings[index].type != headBindings[index].type) {
      return false;
    }
  }
  return true;
}

bool witnessRowMatches(const MonomorphizationInput& input, const ExpectedWitness& expected,
                       const checker::checked::WitnessEntry& entry) {
  using Codec = checker::signature::SignatureFactsCanonicalCodec;
  if (entry.subject != expected.subject ||
      entry.interface.interface != expected.interface.interface ||
      !sameTypeArguments(entry.interface.arguments.asPtr(), expected.interface.arguments.asPtr()) ||
      !entry.nested.empty() || input.identities.implementation(entry.impl) == zc::none) {
    return false;
  }
  if (input.coherence == nullptr) return false;
  const auto& coherence = *input.coherence;
  if (expected.marker) {
    if (!entry.associatedBindings.empty()) return false;
    auto fact = coherence.marker(
        checker::signature::MarkerFactKey{expected.interface.interface, expected.subject});
    if (fact == zc::none) return false;
    const auto& marker = ZC_ASSERT_NONNULL(fact);
    if (marker.polarity != checker::signature::Polarity::Positive ||
        !marker.evidence.variant().is<checker::signature::ExplicitMarkerEvidence>()) {
      return false;
    }
    return marker.evidence.variant().get<checker::signature::ExplicitMarkerEvidence>().impl ==
           entry.impl;
  }
  for (const auto& head : coherence.implHeads()) {
    if (head.impl != entry.impl ||
        Codec::implPatternInterface(head.pattern) != expected.interface.interface ||
        head.selfType != expected.subject || !head.genericParameters.empty() ||
        !head.whereConstraints.empty() ||
        !Codec::matchesClosedImplPattern(
            head.pattern, expected.subject, expected.interface.interface,
            expected.interface.arguments.asPtr(), input.semanticTypes, input.identities)) {
      continue;
    }
    return associatedBindingsMatch(entry.associatedBindings.asPtr(),
                                   head.associatedBindings.asPtr());
  }
  return false;
}

bool witnessMatchesExpected(const MonomorphizationInput& input,
                            zc::ArrayPtr<const ExpectedWitness> expected,
                            const checker::checked::WitnessArgumentsData& witness) {
  if (witness.entries.size() != expected.size()) return false;
  for (size_t index = 0; index < expected.size(); ++index) {
    if (!witnessRowMatches(input, expected[index], witness.entries[index])) return false;
  }
  return true;
}

}  // namespace

IrOperationResult<MonoInstanceSetCandidate> MonoInstanceSetBuilder::build(
    const MonomorphizationInput& input) {
  SessionMonoEvidenceProvider provider(input.checkedMir, input.signatures, input.records,
                                       input.identities);
  MonoIdentityResolver resolver(input.identities, input.records);
  auto roots = sourceRoots(input.checkedMir, provider);
  auto result = collectInstances(roots.asPtr(), provider, input.semanticTypes, input.instanceBudget,
                                 input.substitutionNodeBudget);
  if (result.is<MonoCycleError>()) {
    const auto& cycle = result.get<MonoCycleError>();
    auto detail = ir::IrFailureDetail::instantiationCycle(cycle.root, cloneChain(cycle.chain));
    if (detail == zc::none) {
      return rejectMonoIdentity<MonoInstanceSetCandidate>(invalidMonoIdentity());
    }
    return rejectMonoCapability<MonoInstanceSetCandidate>(
        IrFailureKind::RecursiveInstantiation, cycle.root, zc::mv(ZC_ASSERT_NONNULL(detail)),
        input.checkedMir.builtMir().sourceFiles().expand(cycle.span), resolver, 0);
  }
  if (result.is<MonoBudgetError>()) {
    const auto& budget = result.get<MonoBudgetError>();
    auto detail = ir::IrFailureDetail::instantiationBudget(
        budget.root, cloneChain(budget.chain), budget.requestedInstanceCount,
        budget.requestedSubstitutionNodeCount, budget.instanceLimit, budget.substitutionNodeLimit);
    if (detail == zc::none) {
      return rejectMonoIdentity<MonoInstanceSetCandidate>(invalidMonoIdentity());
    }
    return rejectMonoCapability<MonoInstanceSetCandidate>(
        IrFailureKind::InstantiationBudgetExceeded, budget.root, zc::mv(ZC_ASSERT_NONNULL(detail)),
        input.checkedMir.builtMir().sourceFiles().expand(budget.span), resolver, 0);
  }
  if (result.is<MonoUnresolvedEdgeError>()) {
    return rejectMonoIdentity<MonoInstanceSetCandidate>(invalidMonoIdentity());
  }

  auto collected = zc::mv(result.get<zc::Vector<MonoRawInstance>>());
  sortInstancesByIdentity(collected);
  zc::Vector<MonoInstance> instances;
  for (auto& raw : collected) {
    instances.add(
        MonoInstance{raw.identity, zc::mv(raw.body), zc::mv(raw.identityFrame), raw.callSiteSpan});
  }
  return IrOperationResult<MonoInstanceSetCandidate>::verified(
      MonoInstanceSetCandidate(input.checkedMir, zc::mv(instances)));
}

IrOperationResult<VerifiedMonoInstanceSet> MonoInstanceSetVerifier::verify(
    MonoInstanceSetCandidate&& candidate, const MonomorphizationInput& input) {
  if (&candidate.source != &input.checkedMir || candidate.instances.size() > input.instanceBudget) {
    return rejectMonoIdentity<VerifiedMonoInstanceSet>(invalidMonoIdentity());
  }
  SessionMonoEvidenceProvider provider(input.checkedMir, input.signatures, input.records,
                                       input.identities);
  MonoIdentityResolver resolver(input.identities, input.records);
  zc::HashMap<InstanceId, size_t> members;
  zc::ArrayPtr<const uint8_t> previousFrame;
  for (size_t index = 0; index < candidate.instances.size(); ++index) {
    const auto& instance = candidate.instances[index];
    const auto id = instance.identity;
    if (!id.isValid() || id.definition() != instance.body.owner ||
        provider.templateFor(id.definition()) == zc::none || members.find(id) != zc::none ||
        !input.checkedMir.builtMir().sourceFiles().contains(instance.callSiteSpan) ||
        instance.identityFrame.size() == 0 ||
        (previousFrame.size() != 0 && !lessBytes(previousFrame, instance.identityFrame.asPtr()))) {
      return rejectMonoIdentity<VerifiedMonoInstanceSet>(invalidMonoIdentity());
    }
    members.insert(id, index);
    previousFrame = instance.identityFrame.asPtr();
  }
  auto successors = zc::heapArray<zc::Vector<size_t>>(candidate.instances.size());
  // Preserve the canonical identity order of body diagnostics while
  // recording the edges used by the root reachability check.
  for (size_t index = 0; index < candidate.instances.size(); ++index) {
    const auto& instance = candidate.instances[index];
    auto recordEdge = [&](InstanceId id) {
      ZC_IF_SOME(target, members.find(id)) {
        successors[index].add(target);
        return true;
      }
      return false;
    };
    auto keys = provider.genericParameterKeys(instance.identity.definition());
    auto substitution = provider.substitution(instance.identity.substitution());
    const auto witness = input.records.witnesses(instance.identity.witnesses());
    if (keys == zc::none || substitution == zc::none || witness == zc::none) {
      return rejectMonoIdentity<VerifiedMonoInstanceSet>(invalidMonoIdentity());
    }
    // Independently derive the declared bound witnesses from the definition's
    // verified generic signature and the frozen substitution. Unbounded calls
    // still require the canonical empty witness.
    const auto* callable = genericCallable(input.signatures, instance.identity.definition());
    if (callable == nullptr ||
        !substitutionMatches(ZC_ASSERT_NONNULL(keys).asPtr(), ZC_ASSERT_NONNULL(substitution))) {
      return rejectMonoIdentity<VerifiedMonoInstanceSet>(invalidMonoIdentity());
    }
    zc::Vector<ExpectedWitness> expectedWitnesses;
    if (!buildExpectedWitnesses(input, *callable, ZC_ASSERT_NONNULL(substitution),
                                expectedWitnesses) ||
        !witnessMatchesExpected(input, expectedWitnesses.asPtr(), ZC_ASSERT_NONNULL(witness))) {
      return rejectMonoIdentity<VerifiedMonoInstanceSet>(invalidMonoIdentity());
    }
    auto body = validateInstanceBody(instance.body, ZC_ASSERT_NONNULL(keys).asPtr(),
                                     ZC_ASSERT_NONNULL(substitution).arguments.asPtr(),
                                     input.semanticTypes);
    auto edge = validateCallEdges(instance.body, provider, recordEdge);
    if (body != zc::none || edge != zc::none) {
      const uint32_t block = body != zc::none ? ZC_ASSERT_NONNULL(body).blockOrdinal
                                              : ZC_ASSERT_NONNULL(edge).blockOrdinal;
      return rejectMonoCapability<VerifiedMonoInstanceSet>(
          IrFailureKind::UnsupportedSourceConstruct, instance.identity, IrFailureDetail::none(),
          input.checkedMir.builtMir().sourceFiles().expand(instance.callSiteSpan), resolver, block);
    }
  }
  auto reached = zc::heapArray<bool>(candidate.instances.size());
  for (auto& visited : reached) { visited = false; }
  zc::Vector<size_t> pending;
  const auto mark = [&](size_t index) {
    if (!reached[index]) {
      reached[index] = true;
      pending.add(index);
    }
  };
  auto markRootEdges = [&](InstanceId id) {
    ZC_IF_SOME(index, members.find(id)) {
      mark(index);
      return true;
    }
    return false;
  };
  for (const auto* root : sourceRoots(input.checkedMir, provider)) {
    if (validateCallEdges(*root, provider, markRootEdges) != zc::none) {
      return rejectMonoIdentity<VerifiedMonoInstanceSet>(invalidMonoIdentity());
    }
  }
  for (size_t next = 0; next < pending.size(); ++next) {
    for (const auto successor : successors[pending[next]]) { mark(successor); }
  }
  if (pending.size() != candidate.instances.size()) {
    return rejectMonoIdentity<VerifiedMonoInstanceSet>(invalidMonoIdentity());
  }
  return IrOperationResult<VerifiedMonoInstanceSet>::verified(publishMonoInstanceSet(
      input.checkedMir.semanticContext(), input.checkedMir.module(),
      input.checkedMir.builtMir().sourceFiles(), zc::mv(candidate.instances)));
}

}  // namespace zomlang::compiler::mono
