// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/body/body-generic-bounds.h"

#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {
namespace {

using signature::CallableSignature;
using signature::ImplHead;
using signature::InterfaceInstantiation;
using signature::MarkerFact;
using signature::SignatureFactsCanonicalCodec;

identity::SemanticTypeId groundArgument(zc::ArrayPtr<const identity::SemanticTypeId> arguments,
                                        size_t index) {
  if (index >= arguments.size()) return identity::SemanticTypeId();
  return arguments[index];
}

bool substituteBoundArguments(const BodyCheckingInput& input, const InterfaceInstantiation& bound,
                              zc::ArrayPtr<const type::semantic::TypeSubstitution> substitutions,
                              zc::Vector<identity::SemanticTypeId>& result) {
  result = zc::Vector<identity::SemanticTypeId>(bound.arguments.size());
  for (const auto argument : bound.arguments) {
    auto substituted = type::semantic::substituteType(input.semanticTypes, argument, substitutions);
    if (!substituted.template is<identity::SemanticTypeId>()) return false;
    const auto id = substituted.template get<identity::SemanticTypeId>();
    if (type::semantic::containsOpenType(input.semanticTypes, id)) return false;
    result.add(id);
  }
  return true;
}

/// \brief Resolve one interface bound to a unique non-generic, unconditional
/// local impl. Generic impls, conditional impls, and impls owned by another
/// module are outside this slice and fail closed.
zc::Maybe<GenericBoundsDisposition> selectInterfaceImpl(
    const BodyCheckingInput& input, identity::DefId interface,
    zc::ArrayPtr<const identity::SemanticTypeId> interfaceArguments,
    identity::SemanticTypeId subject, identity::ImplId& selected,
    zc::Vector<checked::AssociatedTypeBindingData>& associatedBindings) {
  const ImplHead* selectedHead = nullptr;
  bool ambiguous = false;
  bool unsupportedCandidate = false;
  const auto consider = [&](const ImplHead& head) {
    if (SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) != interface) return;
    if (!head.genericParameters.empty() || !head.whereConstraints.empty()) {
      unsupportedCandidate = true;
      return;
    }
    if (head.selfType != subject || !SignatureFactsCanonicalCodec::matchesClosedImplPattern(
                                        head.pattern, subject, interface, interfaceArguments,
                                        input.semanticTypes, input.identities)) {
      return;
    }
    if (input.boundModule.definitions().implementation(head.impl) == zc::none) {
      // The impl exists in a sibling module of this package. Cross-module
      // satisfaction is not part of this slice.
      unsupportedCandidate = true;
      return;
    }
    if (selectedHead != nullptr && selectedHead->impl != head.impl) {
      ambiguous = true;
      return;
    }
    selectedHead = &head;
  };
  for (const auto& head : input.coherence.implHeads()) { consider(head); }
  for (const auto& module : input.importedSignatures.modules()) {
    for (const auto& head : module.projectionImplHeads()) { consider(head); }
  }
  if (ambiguous) return GenericBoundsDisposition::Unsupported;
  if (selectedHead == nullptr) {
    return unsupportedCandidate ? GenericBoundsDisposition::Unsupported
                                : GenericBoundsDisposition::MissingInterface;
  }
  selected = selectedHead->impl;
  associatedBindings =
      zc::Vector<checked::AssociatedTypeBindingData>(selectedHead->associatedBindings.size());
  for (const auto& binding : selectedHead->associatedBindings) {
    associatedBindings.add(checked::AssociatedTypeBindingData{binding.associated, binding.type});
  }
  return zc::none;
}

}  // namespace

zc::Maybe<GenericBoundsSolution> solveGenericCallBounds(
    const BodyCheckingInput& input, const CallableSignature& callable,
    zc::ArrayPtr<const identity::SemanticTypeId> arguments) {
  if (arguments.size() != callable.genericParameters.size()) return zc::none;

  bool hasConstraint = false;
  for (const auto& generic : callable.genericParameters) {
    if (!generic.bounds.empty() || !generic.markerBounds.empty()) {
      hasConstraint = true;
      break;
    }
  }
  GenericBoundsSolution solution;
  if (!hasConstraint) {
    solution.disposition = GenericBoundsDisposition::Unbounded;
    return solution;
  }

  zc::Vector<type::semantic::TypeSubstitution> substitutions(callable.genericParameters.size());
  for (size_t index = 0; index < callable.genericParameters.size(); ++index) {
    substitutions.add(type::semantic::TypeSubstitution{
        callable.genericParameters[index].parameter.clone(), arguments[index]});
  }

  // Marker proof construction validates the exact body lineage; any failed
  // authority or invariant keeps the call on the capability drain.
  zc::Maybe<marker::MarkerProofInput> proofInput;
  bool needsMarkerProof = false;
  for (const auto& generic : callable.genericParameters) {
    if (!generic.markerBounds.empty()) needsMarkerProof = true;
  }
  if (needsMarkerProof) {
    proofInput = marker::MarkerProofInput::from(input);
    if (proofInput == zc::none) {
      solution.disposition = GenericBoundsDisposition::Unsupported;
      return solution;
    }
  }
  zc::Maybe<zc::Own<marker::MarkerProofEngine>> proofEngine;
  ZC_IF_SOME(value, proofInput) {
    proofEngine = zc::heap<marker::MarkerProofEngine>(zc::mv(value));
  }

  for (size_t parameterIndex = 0; parameterIndex < callable.genericParameters.size();
       ++parameterIndex) {
    const auto& generic = callable.genericParameters[parameterIndex];
    const auto subject = groundArgument(arguments, parameterIndex);
    if (!subject.isValid()) return zc::none;
    for (const auto& bound : generic.bounds) {
      zc::Vector<identity::SemanticTypeId> substitutedArguments;
      if (!substituteBoundArguments(input, bound, substitutions.asPtr(), substitutedArguments)) {
        solution = GenericBoundsSolution{};
        solution.disposition = GenericBoundsDisposition::Unsupported;
        return solution;
      }
      identity::ImplId selected;
      zc::Vector<checked::AssociatedTypeBindingData> associatedBindings;
      const auto selection =
          selectInterfaceImpl(input, bound.interface, substitutedArguments.asPtr(), subject,
                              selected, associatedBindings);
      if (selection != zc::none) {
        solution = GenericBoundsSolution{};
        solution.disposition = ZC_ASSERT_NONNULL(selection);
        if (solution.disposition == GenericBoundsDisposition::MissingInterface) {
          solution.missingBound = bound.interface;
          solution.missingSubject = subject;
        }
        return solution;
      }
      solution.witnesses.entries.add(checked::WitnessEntry{
          subject,
          InterfaceInstantiation{bound.interface, zc::mv(substitutedArguments)},
          selected,
          zc::mv(associatedBindings),
          {}});
    }
    for (const auto marker : generic.markerBounds) {
      if (proofEngine == zc::none) return zc::none;
      auto proof = ZC_ASSERT_NONNULL(proofEngine)->prove(marker, subject);
      if (proof.is<marker::MarkerProofInvariantRejected>()) {
        solution = GenericBoundsSolution{};
        solution.disposition = GenericBoundsDisposition::Unsupported;
        return solution;
      }
      bool explicitPositive = false;
      identity::ImplId explicitImpl;
      if (proof.is<marker::MarkerProofPositive>()) {
        const MarkerFact& fact = proof.get<marker::MarkerProofPositive>().proof;
        if (fact.key.marker == marker && fact.key.subject == subject &&
            fact.evidence.variant().is<signature::ExplicitMarkerEvidence>()) {
          explicitPositive = true;
          explicitImpl = fact.evidence.variant().get<signature::ExplicitMarkerEvidence>().impl;
        }
      }
      if (!explicitPositive) {
        solution = GenericBoundsSolution{};
        if (proof.is<marker::MarkerProofNegative>() || proof.is<marker::MarkerProofUnsatisfied>()) {
          solution.disposition = GenericBoundsDisposition::MissingMarker;
          solution.missingBound = marker;
          solution.missingSubject = subject;
        } else {
          // Builtin and structural proofs carry no impl evidence this slice can
          // publish to the independent mono verifier.
          solution.disposition = GenericBoundsDisposition::Unsupported;
        }
        return solution;
      }
      solution.witnesses.entries.add(checked::WitnessEntry{
          subject,
          InterfaceInstantiation{marker, zc::Vector<identity::SemanticTypeId>()},
          explicitImpl,
          zc::Vector<checked::AssociatedTypeBindingData>(),
          {}});
    }
  }
  solution.disposition = GenericBoundsDisposition::Satisfied;
  return solution;
}

}  // namespace zomlang::compiler::checker::body::detail
