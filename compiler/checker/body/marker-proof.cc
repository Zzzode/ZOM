// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/body/marker-proof.h"

#include <cstdint>

#include "compiler/basic/sort.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "zc/core/array.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::marker {
namespace {

using signature::CheckerInvariantFact;
using signature::CheckerInvariantKind;
using signature::CheckerInvariantStage;
using signature::CheckerVerificationFailure;
using signature::MarkerComponentEvidence;
using signature::MarkerComponentStep;
using signature::MarkerFact;
using signature::MarkerFactKey;
using signature::MarkerPolicy;
using signature::MarkerStructuralSubject;
using signature::Polarity;
using signature::SemanticSignature;

constexpr uint32_t kMaximumRebuildDepth = 256;
constexpr uint32_t kMaximumRebuildNodes = 65536;

bool sameKey(const MarkerFactKey& left, const MarkerFactKey& right) {
  return left.marker == right.marker && left.subject == right.subject;
}

CheckerVerificationFailure invariant(identity::ModuleId module, identity::DefId marker,
                                     CheckerInvariantKind kind, uint32_t ordinal = 0) {
  zc::Maybe<identity::DefId> owner = marker;
  zc::Maybe<ast::NodeId> noNode;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> noPath;
  zc::Maybe<identity::Sha256Digest> noExpected;
  zc::Maybe<identity::Sha256Digest> noActual;
  return CheckerVerificationFailure(CheckerInvariantFact{
      kind, CheckerInvariantStage::Verification, module, zc::mv(owner), zc::mv(noNode),
      zc::mv(noSpan), zc::mv(noPath), zc::mv(noExpected), zc::mv(noActual), ordinal});
}

MarkerProofResult reject(identity::ModuleId module, identity::DefId marker,
                         CheckerInvariantKind kind, uint32_t ordinal = 0) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(invariant(module, marker, kind, ordinal));
  return MarkerProofInvariantRejected{zc::mv(failures)};
}

bool contains(zc::ArrayPtr<const MarkerStructuralSubject> values,
              MarkerStructuralSubject expected) {
  for (const auto value : values) {
    if (value == expected) return true;
  }
  return false;
}

bool contains(zc::ArrayPtr<const signature::PrimitiveKind> values,
              signature::PrimitiveKind expected) {
  for (const auto value : values) {
    if (value == expected) return true;
  }
  return false;
}

zc::Maybe<const signature::MarkerPolicyReferenceRequirement&> referenceRule(
    const MarkerPolicy& policy, signature::Mutability mutability) {
  for (const auto& requirement : policy.referenceRequirements) {
    if (requirement.mutability == mutability) return requirement;
  }
  return zc::none;
}

bool allowsRawPointer(const MarkerPolicy& policy, signature::Mutability mutability) {
  for (const auto allowed : policy.rawPointerMutabilities) {
    if (allowed == mutability) return true;
  }
  return false;
}

zc::Maybe<const SemanticSignature&> localSignature(
    const signature::VerifiedSignatureFacts& signatures, identity::DefId definition) {
  for (const auto& value : signatures.signatures()) {
    if (value.definition == definition) return value;
  }
  return zc::none;
}

class ComponentTypeRebuilder final {
public:
  ComponentTypeRebuilder(
      const type::SemanticTypeStore& semanticTypes,
      SemanticTypeInterningCapability& componentInterner,
      zc::ArrayPtr<const type::semantic::TypeSubstitution> substitutions) noexcept
      : semanticTypes(semanticTypes),
        componentInterner(componentInterner),
        substitutions(substitutions) {}

  zc::Maybe<identity::SemanticTypeId> rebuild(identity::SemanticTypeId source) {
    uint32_t nodes = 0;
    return rebuild(source, 0, nodes);
  }

private:
  zc::Maybe<identity::SemanticTypeId> publish(type::semantic::TypeData&& data) {
    auto admitted = semanticTypes.canonicalizeClosed(zc::mv(data));
    if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto interned =
        componentInterner.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
    return interned.get<type::SemanticTypeInterned>().id;
  }

  zc::Maybe<identity::SemanticTypeId> rebuild(identity::SemanticTypeId source, uint32_t depth,
                                              uint32_t& nodes) {
    if (depth > kMaximumRebuildDepth || nodes == kMaximumRebuildNodes) return zc::none;
    ++nodes;
    auto lookup = semanticTypes.get(source);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::PrimitiveTypeData>()) return source;
    if (data.is<type::semantic::TypeParameterTypeData>()) {
      const auto& parameter = data.get<type::semantic::TypeParameterTypeData>().parameter;
      for (const auto& substitution : substitutions) {
        if (substitution.parameter == parameter) return substitution.argument;
      }
      return zc::none;
    }
    if (data.is<type::semantic::InterfaceSelfTypeData>()) return zc::none;

    const auto rebuildSequence = [&](zc::ArrayPtr<const identity::SemanticTypeId> values)
        -> zc::Maybe<zc::Vector<identity::SemanticTypeId>> {
      zc::Vector<identity::SemanticTypeId> rebuilt(values.size());
      for (const auto value : values) {
        auto item = rebuild(value, depth + 1, nodes);
        if (item == zc::none) return zc::none;
        ZC_IF_SOME(id, item) { rebuilt.add(id); }
      }
      return rebuilt;
    };

    if (data.is<type::semantic::TupleTypeData>()) {
      auto elements = rebuildSequence(data.get<type::semantic::TupleTypeData>().elements.asPtr());
      if (elements == zc::none) return zc::none;
      ZC_IF_SOME(value, elements) {
        return publish(type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::ObjectTypeData>()) {
      zc::Vector<type::semantic::ObjectFieldData> fields;
      for (const auto& field : data.get<type::semantic::ObjectTypeData>().fields) {
        auto fieldType = rebuild(field.type, depth + 1, nodes);
        if (fieldType == zc::none) return zc::none;
        ZC_IF_SOME(value, fieldType) {
          fields.add(type::semantic::ObjectFieldData{field.name.clone(), value, field.mutability,
                                                     field.presence});
        }
      }
      return publish(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(fields)}));
    }
    if (data.is<type::semantic::DynamicArrayTypeData>()) {
      auto element =
          rebuild(data.get<type::semantic::DynamicArrayTypeData>().element, depth + 1, nodes);
      if (element == zc::none) return zc::none;
      ZC_IF_SOME(value, element) {
        return publish(type::semantic::TypeData(type::semantic::DynamicArrayTypeData{value}));
      }
    }
    if (data.is<type::semantic::SliceTypeData>()) {
      auto element = rebuild(data.get<type::semantic::SliceTypeData>().element, depth + 1, nodes);
      if (element == zc::none) return zc::none;
      ZC_IF_SOME(value, element) {
        return publish(type::semantic::TypeData(type::semantic::SliceTypeData{value}));
      }
    }
    if (data.is<type::semantic::FixedArrayTypeData>()) {
      const auto& array = data.get<type::semantic::FixedArrayTypeData>();
      auto element = rebuild(array.element, depth + 1, nodes);
      if (element == zc::none) return zc::none;
      ZC_IF_SOME(value, element) {
        return publish(
            type::semantic::TypeData(type::semantic::FixedArrayTypeData{value, array.length}));
      }
    }
    if (data.is<type::semantic::FunctionTypeData>()) {
      const auto& function = data.get<type::semantic::FunctionTypeData>();
      auto parameters = rebuildSequence(function.parameters.asPtr());
      auto success = rebuild(function.success, depth + 1, nodes);
      if (parameters == zc::none || success == zc::none) return zc::none;
      zc::Maybe<identity::SemanticTypeId> raises;
      ZC_IF_SOME(value, function.raises) {
        auto rebuilt = rebuild(value, depth + 1, nodes);
        if (rebuilt == zc::none) return zc::none;
        ZC_IF_SOME(id, rebuilt) { raises = id; }
      }
      ZC_IF_SOME(parameterValues, parameters) {
        ZC_IF_SOME(successValue, success) {
          return publish(type::semantic::TypeData(type::semantic::FunctionTypeData{
              zc::mv(parameterValues), successValue, zc::mv(raises)}));
        }
      }
    }
    if (data.is<type::semantic::NominalTypeData>()) {
      const auto& nominal = data.get<type::semantic::NominalTypeData>();
      auto arguments = rebuildSequence(nominal.arguments.asPtr());
      if (arguments == zc::none) return zc::none;
      ZC_IF_SOME(value, arguments) {
        return publish(type::semantic::TypeData(
            type::semantic::NominalTypeData{nominal.definition, zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::UnionTypeData>()) {
      auto alternatives =
          rebuildSequence(data.get<type::semantic::UnionTypeData>().alternatives.asPtr());
      if (alternatives == zc::none) return zc::none;
      ZC_IF_SOME(value, alternatives) {
        return publish(type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::IntersectionTypeData>()) {
      auto conjuncts =
          rebuildSequence(data.get<type::semantic::IntersectionTypeData>().conjuncts.asPtr());
      if (conjuncts == zc::none) return zc::none;
      ZC_IF_SOME(value, conjuncts) {
        return publish(
            type::semantic::TypeData(type::semantic::IntersectionTypeData{zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::ReferenceTypeData>()) {
      const auto& reference = data.get<type::semantic::ReferenceTypeData>();
      auto referent = rebuild(reference.referent, depth + 1, nodes);
      if (referent == zc::none) return zc::none;
      ZC_IF_SOME(value, referent) {
        return publish(type::semantic::TypeData(
            type::semantic::ReferenceTypeData{reference.mutability, value}));
      }
    }
    if (data.is<type::semantic::RawPointerTypeData>()) {
      const auto& pointer = data.get<type::semantic::RawPointerTypeData>();
      auto pointee = rebuild(pointer.pointee, depth + 1, nodes);
      if (pointee == zc::none) return zc::none;
      ZC_IF_SOME(value, pointee) {
        return publish(type::semantic::TypeData(
            type::semantic::RawPointerTypeData{pointer.mutability, value}));
      }
    }
    if (data.is<type::semantic::ExistentialTypeData>()) {
      const auto& existential = data.get<type::semantic::ExistentialTypeData>();
      auto rebuildInterface = [&](const type::semantic::ExistentialInterfaceData& interface)
          -> zc::Maybe<type::semantic::ExistentialInterfaceData> {
        auto arguments = rebuildSequence(interface.arguments.asPtr());
        if (arguments == zc::none) return zc::none;
        ZC_IF_SOME(value, arguments) {
          return type::semantic::ExistentialInterfaceData{interface.definition, zc::mv(value)};
        }
        return zc::none;
      };
      auto principal = rebuildInterface(existential.principal);
      if (principal == zc::none) return zc::none;
      zc::Vector<type::semantic::ExistentialInterfaceData> additional;
      for (const auto& interface : existential.additionalInterfaces) {
        auto rebuilt = rebuildInterface(interface);
        if (rebuilt == zc::none) return zc::none;
        ZC_IF_SOME(value, rebuilt) { additional.add(zc::mv(value)); }
      }
      zc::Vector<identity::DefId> markers(existential.markers.size());
      for (const auto marker : existential.markers) { markers.add(marker); }
      zc::Vector<type::semantic::AssociatedTypeBindingData> bindings;
      for (const auto& binding : existential.associatedBindings) {
        auto bindingType = rebuild(binding.type, depth + 1, nodes);
        if (bindingType == zc::none) return zc::none;
        ZC_IF_SOME(value, bindingType) {
          bindings.add(type::semantic::AssociatedTypeBindingData{binding.associated, value});
        }
      }
      ZC_IF_SOME(principalValue, principal) {
        return publish(type::semantic::TypeData(type::semantic::ExistentialTypeData{
            zc::mv(principalValue), zc::mv(additional), zc::mv(markers), zc::mv(bindings)}));
      }
    }
    if (data.is<type::semantic::InterfaceBoundTypeData>()) {
      const auto& interface = data.get<type::semantic::InterfaceBoundTypeData>().interface;
      auto arguments = rebuildSequence(interface.arguments.asPtr());
      if (arguments == zc::none) return zc::none;
      ZC_IF_SOME(value, arguments) {
        return publish(type::semantic::TypeData(type::semantic::InterfaceBoundTypeData{
            type::semantic::InterfaceInstantiation{interface.interface, zc::mv(value)}}));
      }
    }
    return zc::none;
  }

  const type::SemanticTypeStore& semanticTypes;
  SemanticTypeInterningCapability& componentInterner;
  zc::ArrayPtr<const type::semantic::TypeSubstitution> substitutions;
};

}  // namespace

struct SemanticTypeInterningCapability::Impl final {
  explicit Impl(type::SemanticTypeStore& semanticTypes) noexcept : semanticTypes(semanticTypes) {}

  type::SemanticTypeStore& semanticTypes;
};

SemanticTypeInterningCapability::SemanticTypeInterningCapability(zc::Own<Impl>&& value) noexcept
    : impl(zc::mv(value)) {}
SemanticTypeInterningCapability::~SemanticTypeInterningCapability() noexcept(false) = default;
SemanticTypeInterningCapability::SemanticTypeInterningCapability(
    SemanticTypeInterningCapability&&) noexcept = default;
SemanticTypeInterningCapability& SemanticTypeInterningCapability::operator=(
    SemanticTypeInterningCapability&&) noexcept = default;

type::SemanticTypeInternResult SemanticTypeInterningCapability::intern(
    type::semantic::CanonicalTypeData&& canonical) {
  return impl->semanticTypes.intern(zc::mv(canonical));
}

struct MarkerProofInput::Impl final {
  Impl(CheckerBoundModuleView&& boundModule, const CheckerIdentityAuthority& identities,
       const signature::VerifiedMarkerPolicyRegistry& policy,
       const core::VerifiedCoreStandardMarkerAuthority& standardMarkers,
       const signature::VerifiedSignatureFacts& localSignatures,
       const cross_module::ImportedSignatureView& importedSignatures,
       const coherence::FrozenCoherenceView& coherence,
       const type::SemanticTypeStore& semanticTypes,
       SemanticTypeInterningCapability&& componentInterner) noexcept
      : boundModule(zc::mv(boundModule)),
        identities(identities),
        policy(policy),
        standardMarkers(standardMarkers),
        localSignatures(localSignatures),
        importedSignatures(importedSignatures),
        coherence(coherence),
        semanticTypes(semanticTypes),
        componentInterner(zc::mv(componentInterner)) {}

  CheckerBoundModuleView boundModule;
  const CheckerIdentityAuthority& identities;
  const signature::VerifiedMarkerPolicyRegistry& policy;
  const core::VerifiedCoreStandardMarkerAuthority& standardMarkers;
  const signature::VerifiedSignatureFacts& localSignatures;
  const cross_module::ImportedSignatureView& importedSignatures;
  const coherence::FrozenCoherenceView& coherence;
  const type::SemanticTypeStore& semanticTypes;
  SemanticTypeInterningCapability componentInterner;
};

MarkerProofInput::MarkerProofInput(zc::Own<Impl>&& value) noexcept : impl(zc::mv(value)) {}
MarkerProofInput::~MarkerProofInput() noexcept(false) = default;
MarkerProofInput::MarkerProofInput(MarkerProofInput&&) noexcept = default;
MarkerProofInput& MarkerProofInput::operator=(MarkerProofInput&&) noexcept = default;

zc::Maybe<MarkerProofInput> MarkerProofInput::from(const body::BodyCheckingInput& bodyInput) {
  const auto& policy = bodyInput.markerPolicies;
  const auto& standardMarkers = bodyInput.standardMarkers;
  const auto context = bodyInput.boundModule.semanticContext();
  const auto module = bodyInput.boundModule.module();
  const auto& parsedModule = bodyInput.boundModule.parsedModule();
  if (!context.isValid() || policy.semanticContext() != context ||
      standardMarkers.context() != context || bodyInput.identities.semanticContext() != context ||
      bodyInput.signatureFacts.semanticContext() != context ||
      bodyInput.importedSignatures.semanticContext() != context ||
      bodyInput.coherence.semanticContext() != context ||
      bodyInput.semanticTypes.context() != context ||
      bodyInput.requirements.semanticContext() != context ||
      bodyInput.signatureFacts.module() != module ||
      bodyInput.importedSignatures.requester() != module ||
      bodyInput.requirements.module() != module ||
      bodyInput.identities.boundModule(module) == zc::none ||
      bodyInput.boundModule.bindingSurface().revision().digest() !=
          bodyInput.signatureFacts.bindingSurfaceRevision().digest() ||
      bodyInput.boundModule.semanticFingerprint().digest() !=
          policy.contextFingerprint().digest() ||
      bodyInput.boundModule.semanticFingerprint().digest() !=
          standardMarkers.fingerprint().digest() ||
      bodyInput.boundModule.semanticFingerprint().digest() !=
          bodyInput.signatureFacts.contextFingerprint().digest() ||
      bodyInput.boundModule.semanticFingerprint().digest() !=
          bodyInput.importedSignatures.contextFingerprint().digest() ||
      bodyInput.boundModule.semanticFingerprint().digest() !=
          bodyInput.coherence.contextFingerprint().digest() ||
      parsedModule.contentDigest() != bodyInput.signatureFacts.sourceContentDigest() ||
      parsedModule.contentDigest() != bodyInput.requirements.sourceContentDigest() ||
      parsedModule.receipt().digest() != bodyInput.signatureFacts.parsedModuleReceipt().digest() ||
      parsedModule.receipt().digest() != bodyInput.requirements.parsedModuleReceipt().digest() ||
      bodyInput.signatureFacts.markerPolicyRegistryRevision().digest() !=
          policy.revision().digest() ||
      bodyInput.coherence.markerPolicyRegistryRevision().digest() != policy.revision().digest()) {
    return zc::none;
  }
  for (const auto role :
       {source::core::CoreSemanticRole::Copy, source::core::CoreSemanticRole::Linear,
        source::core::CoreSemanticRole::Send, source::core::CoreSemanticRole::Sync}) {
    const auto definition = standardMarkers.definition(role);
    if (!definition.isValid() || bodyInput.identities.definition(definition) == zc::none) {
      return zc::none;
    }
  }
  SemanticTypeInterningCapability componentInterner(
      zc::heap<SemanticTypeInterningCapability::Impl>(bodyInput.semanticTypes));
  return MarkerProofInput(zc::heap<MarkerProofInput::Impl>(
      bodyInput.boundModule.retain(), bodyInput.identities, policy, standardMarkers,
      bodyInput.signatureFacts, bodyInput.importedSignatures, bodyInput.coherence,
      bodyInput.semanticTypes, zc::mv(componentInterner)));
}

struct MarkerProofEngine::Impl final {
  explicit Impl(MarkerProofInput&& input) noexcept
      : boundModule(zc::mv(input.impl->boundModule)),
        identities(input.impl->identities),
        policy(input.impl->policy),
        copyMarker(input.impl->standardMarkers.definition(source::core::CoreSemanticRole::Copy)),
        linearMarker(
            input.impl->standardMarkers.definition(source::core::CoreSemanticRole::Linear)),
        localSignatures(input.impl->localSignatures),
        importedSignatures(input.impl->importedSignatures),
        coherence(input.impl->coherence),
        semanticTypes(input.impl->semanticTypes),
        componentInterner(zc::mv(input.impl->componentInterner)) {}

  // A definition's signature is local, part of an imported module's lookup
  // surface (a definition the requester imported by name), or part of its
  // support surface (a definition reached only through another published
  // signature). A definition carrying more than one of those records is
  // ambiguous and fails closed; a foreign nominal type must resolve here, so
  // the structural marker proof cannot restrict itself to the support surface.
  zc::Maybe<const SemanticSignature&> signature(identity::DefId definition) const {
    auto local = localSignature(localSignatures, definition);
    auto lookup = importedSignatures.lookupDefinition(definition);
    auto support = importedSignatures.supportDefinition(definition);
    if (local != zc::none && (lookup != zc::none || support != zc::none)) return zc::none;
    if (lookup != zc::none && support != zc::none) return zc::none;
    ZC_IF_SOME(value, local) { return value; }
    ZC_IF_SOME(value, lookup) { return value; }
    ZC_IF_SOME(value, support) { return value; }
    return zc::none;
  }

  zc::Maybe<const SemanticSignature&> existentialInterfaceSignature(
      identity::DefId definition) const {
    if (identities.definition(definition) == zc::none) return zc::none;
    ZC_IF_SOME(value, localSignature(localSignatures, definition)) { return value; }
    // An interface can be a lookup root in one import and a support definition
    // in another, such as a prelude marker inherited by an imported interface.
    ZC_IF_SOME(value, importedSignatures.lookupDefinition(definition)) { return value; }
    return importedSignatures.supportDefinition(definition);
  }

  zc::Maybe<zc::Vector<identity::DefId>> requiredExistentialMarkers(
      const type::semantic::ExistentialTypeData& existential) const {
    zc::Vector<identity::DefId> pending;
    pending.addAll(existential.markers.asPtr());
    pending.add(existential.principal.definition);
    for (const auto& interface : existential.additionalInterfaces) {
      pending.add(interface.definition);
    }

    zc::HashSet<identity::DefId> visited;
    zc::Vector<identity::DefId> markers;
    while (!pending.empty()) {
      const auto definition = pending.back();
      pending.removeLast();
      if (visited.contains(definition)) continue;
      visited.insert(definition);
      ZC_IF_SOME(selected, existentialInterfaceSignature(definition)) {
        const auto& payload = selected.payload.variant();
        if (!payload.is<signature::InterfaceSignature>()) return zc::none;
        const auto& interface = payload.get<signature::InterfaceSignature>();
        if (interface.markerOnly) markers.add(definition);
        for (const auto& parent : interface.parents) { pending.add(parent.interface); }
      } else {
        return zc::none;
      }
    }
    basic::stableSort(markers.asPtr(), [&](identity::DefId left, identity::DefId right) {
      return ZC_ASSERT_NONNULL(identities.definition(left)).key() <
             ZC_ASSERT_NONNULL(identities.definition(right)).key();
    });
    return zc::mv(markers);
  }

  zc::Maybe<identity::DefId> materializedDefinitionForType(identity::DefId definition) const {
    auto entry = identities.definition(definition);
    ZC_IF_SOME(value, entry) { return value.handle(); }
    return zc::none;
  }

  MarkerProofResult resolveComponent(identity::DefId marker, identity::SemanticTypeId type,
                                     MarkerComponentStep&& step, zc::Vector<MarkerFactKey>& active,
                                     zc::Vector<MarkerComponentEvidence>& components) {
    auto support = resolve(marker, type, active);
    if (support.is<MarkerProofInvariantRejected>()) {
      return zc::mv(support).get<MarkerProofInvariantRejected>();
    }
    if (!support.is<MarkerProofPositive>()) return MarkerProofUnsatisfied{};
    const auto& proof = support.get<MarkerProofPositive>().proof;
    const MarkerFactKey expected{marker, type};
    if (!sameKey(proof.key, expected) || proof.polarity != Polarity::Positive) {
      return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
    }
    zc::Vector<MarkerComponentStep> path;
    path.add(zc::mv(step));
    components.add(MarkerComponentEvidence{zc::mv(path), type, proof.key});
    return MarkerProofUnsatisfied{};
  }

  MarkerProofResult structural(identity::DefId marker, identity::SemanticTypeId subject,
                               const MarkerPolicy& markerPolicy,
                               const type::semantic::TypeData& data,
                               zc::Vector<MarkerFactKey>& active) {
    zc::Vector<MarkerComponentEvidence> components;
    const auto addComponent = [&](identity::DefId requiredMarker,
                                  identity::SemanticTypeId componentType,
                                  MarkerComponentStep&& step) -> MarkerProofResult {
      const auto before = components.size();
      auto result =
          resolveComponent(requiredMarker, componentType, zc::mv(step), active, components);
      if (result.is<MarkerProofInvariantRejected>()) return result;
      if (components.size() != before + 1) return MarkerProofUnsatisfied{};
      return MarkerProofPositive{MarkerFact{
          MarkerFactKey{marker, subject}, Polarity::Positive,
          signature::MarkerEvidence(
              signature::StructuralMarkerEvidence{zc::Vector<MarkerComponentEvidence>()}),
          zc::none}};
    };

    if (data.is<type::semantic::TupleTypeData>()) {
      if (!contains(markerPolicy.structuralSubjects.asPtr(), MarkerStructuralSubject::Tuple)) {
        return MarkerProofUnsatisfied{};
      }
      const auto& elements = data.get<type::semantic::TupleTypeData>().elements;
      for (size_t index = 0; index < elements.size(); ++index) {
        if (index > UINT32_MAX) return MarkerProofUnsatisfied{};
        auto result = addComponent(
            marker, elements[index],
            MarkerComponentStep(signature::TupleElementStep{static_cast<uint32_t>(index)}));
        if (!result.is<MarkerProofPositive>()) return result;
      }
    } else if (data.is<type::semantic::ObjectTypeData>()) {
      if (!contains(markerPolicy.structuralSubjects.asPtr(), MarkerStructuralSubject::Object)) {
        return MarkerProofUnsatisfied{};
      }
      for (const auto& field : data.get<type::semantic::ObjectTypeData>().fields) {
        auto result =
            addComponent(marker, field.type,
                         MarkerComponentStep(signature::ObjectFieldStep{field.name.clone()}));
        if (!result.is<MarkerProofPositive>()) return result;
      }
    } else if (data.is<type::semantic::UnionTypeData>()) {
      if (!contains(markerPolicy.structuralSubjects.asPtr(), MarkerStructuralSubject::Union)) {
        return MarkerProofUnsatisfied{};
      }
      const auto& alternatives = data.get<type::semantic::UnionTypeData>().alternatives;
      for (size_t index = 0; index < alternatives.size(); ++index) {
        if (index > UINT32_MAX) return MarkerProofUnsatisfied{};
        auto result = addComponent(
            marker, alternatives[index],
            MarkerComponentStep(signature::UnionAlternativeStep{static_cast<uint32_t>(index)}));
        if (!result.is<MarkerProofPositive>()) return result;
      }
    } else if (data.is<type::semantic::FixedArrayTypeData>()) {
      if (!contains(markerPolicy.structuralSubjects.asPtr(), MarkerStructuralSubject::FixedArray)) {
        return MarkerProofUnsatisfied{};
      }
      auto result = addComponent(marker, data.get<type::semantic::FixedArrayTypeData>().element,
                                 MarkerComponentStep(signature::ArrayElementStep{}));
      if (!result.is<MarkerProofPositive>()) return result;
    } else if (data.is<type::semantic::ReferenceTypeData>()) {
      const auto& reference = data.get<type::semantic::ReferenceTypeData>();
      auto rule = referenceRule(markerPolicy, reference.mutability);
      if (rule == zc::none) return MarkerProofUnsatisfied{};
      ZC_IF_SOME(value, rule) {
        ZC_IF_SOME(requiredMarker, value.requiredMarker) {
          auto result = addComponent(requiredMarker, reference.referent,
                                     MarkerComponentStep(signature::ReferenceReferentStep{}));
          if (!result.is<MarkerProofPositive>()) return result;
        }
      }
    } else if (data.is<type::semantic::RawPointerTypeData>()) {
      const auto& pointer = data.get<type::semantic::RawPointerTypeData>();
      if (!allowsRawPointer(markerPolicy, pointer.mutability)) return MarkerProofUnsatisfied{};
    } else if (data.is<type::semantic::FunctionTypeData>()) {
      // A bare function value carries only a code address.
      if (marker != copyMarker) return MarkerProofUnsatisfied{};
    } else if (data.is<type::semantic::ExistentialTypeData>()) {
      auto markers = requiredExistentialMarkers(data.get<type::semantic::ExistentialTypeData>());
      if (markers == zc::none || !ZC_ASSERT_NONNULL(markers).contains(marker)) {
        return MarkerProofUnsatisfied{};
      }
    } else if (data.is<type::semantic::NominalTypeData>()) {
      const auto& nominalType = data.get<type::semantic::NominalTypeData>();
      auto nominalDefinition = materializedDefinitionForType(nominalType.definition);
      if (nominalDefinition == zc::none) {
        return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
      }
      identity::DefId definition;
      ZC_IF_SOME(value, nominalDefinition) { definition = value; }
      auto signatureValue = signature(definition);
      if (signatureValue == zc::none) {
        return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
      }
      ZC_IF_SOME(selected, signatureValue) {
        if (!selected.payload.variant().is<signature::NominalSignature>()) {
          return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
        }
        const bool isStruct = selected.definitionKind == identity::DefinitionKind::Struct;
        const bool isEnum = selected.definitionKind == identity::DefinitionKind::Enum;
        if ((!isStruct && !isEnum) ||
            (isStruct && !contains(markerPolicy.structuralSubjects.asPtr(),
                                   MarkerStructuralSubject::NominalStruct)) ||
            (isEnum && !contains(markerPolicy.structuralSubjects.asPtr(),
                                 MarkerStructuralSubject::NominalEnum))) {
          return MarkerProofUnsatisfied{};
        }
        const auto& nominalSignature =
            selected.payload.variant().get<signature::NominalSignature>();
        for (const auto member : nominalSignature.members) {
          auto memberEntry = identities.definition(member);
          if (memberEntry == zc::none) {
            return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
          }
          ZC_IF_SOME(value, memberEntry) {
            if (value.record().kind() == identity::DefinitionKind::Destructor) {
              return MarkerProofUnsatisfied{};
            }
          }
        }
        zc::Vector<type::semantic::TypeSubstitution> substitutions;
        if (!signature::nominalTypeSubstitutions(identities, definition, nominalSignature,
                                                 nominalType, substitutions)) {
          return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
        }
        ComponentTypeRebuilder rebuilder(semanticTypes, componentInterner, substitutions.asPtr());
        if (isStruct) {
          for (const auto field : nominalSignature.fields) {
            auto fieldSignature = signature(field);
            if (fieldSignature == zc::none) {
              return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
            }
            ZC_IF_SOME(fieldValue, fieldSignature) {
              if (fieldValue.definitionKind != identity::DefinitionKind::Field ||
                  !fieldValue.payload.variant().is<signature::ValueSignature>() ||
                  !fieldValue.scope.variant().is<signature::MemberSignatureScope>() ||
                  fieldValue.scope.variant().get<signature::MemberSignatureScope>().owner !=
                      definition) {
                return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
              }
              auto component = rebuilder.rebuild(
                  fieldValue.payload.variant().get<signature::ValueSignature>().type);
              if (component == zc::none) {
                return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
              }
              ZC_IF_SOME(value, component) {
                auto result = addComponent(marker, value,
                                           MarkerComponentStep(signature::NominalFieldStep{field}));
                if (!result.is<MarkerProofPositive>()) return result;
              }
            }
          }
        } else {
          for (const auto variant : nominalSignature.variants) {
            auto variantSignature = signature(variant);
            if (variantSignature == zc::none) {
              return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
            }
            ZC_IF_SOME(variantValue, variantSignature) {
              if (variantValue.definitionKind != identity::DefinitionKind::EnumVariant ||
                  !variantValue.payload.variant().is<signature::EnumVariantSignature>() ||
                  !variantValue.scope.variant().is<signature::EnclosedSignatureScope>() ||
                  variantValue.scope.variant().get<signature::EnclosedSignatureScope>().owner !=
                      definition) {
                return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
              }
              const auto& payload =
                  variantValue.payload.variant().get<signature::EnumVariantSignature>().payload;
              for (size_t index = 0; index < payload.size(); ++index) {
                if (index > UINT32_MAX) return MarkerProofUnsatisfied{};
                auto component = rebuilder.rebuild(payload[index]);
                if (component == zc::none) {
                  return reject(localSignatures.module(), marker,
                                CheckerInvariantKind::InvalidFact);
                }
                ZC_IF_SOME(value, component) {
                  auto result = addComponent(marker, value,
                                             MarkerComponentStep(signature::EnumVariantPayloadStep{
                                                 variant, static_cast<uint32_t>(index)}));
                  if (!result.is<MarkerProofPositive>()) return result;
                }
              }
            }
          }
        }
      }
    } else {
      return MarkerProofUnsatisfied{};
    }

    zc::Maybe<identity::SourceSpan> noSpan;
    return MarkerProofPositive{MarkerFact{
        MarkerFactKey{marker, subject}, Polarity::Positive,
        signature::MarkerEvidence(signature::StructuralMarkerEvidence{zc::mv(components)}),
        zc::mv(noSpan)}};
  }

  MarkerProofResult resolve(identity::DefId marker, identity::SemanticTypeId subject,
                            zc::Vector<MarkerFactKey>& active) {
    if (identities.definition(marker) == zc::none) {
      return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
    }
    auto subjectLookup = semanticTypes.get(subject);
    if (!subjectLookup.is<type::SemanticTypeLookup>()) {
      return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
    }
    const MarkerFactKey key{marker, subject};
    ZC_IF_SOME(explicitFact, coherence.marker(key)) {
      if (!explicitFact.evidence.variant().is<signature::ExplicitMarkerEvidence>() ||
          explicitFact.declarationSpan == zc::none) {
        return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
      }
      auto record = signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
          explicitFact, identities, semanticTypes);
      if (record == zc::none) {
        return reject(localSignatures.module(), marker,
                      CheckerInvariantKind::CanonicalCodecMismatch);
      }
      if (explicitFact.polarity == Polarity::Positive) {
        return MarkerProofPositive{explicitFact.clone()};
      }
      if (explicitFact.polarity == Polarity::Negative) {
        return MarkerProofNegative{explicitFact.clone()};
      }
      return reject(localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
    }

    auto markerPolicy = policy.policy(marker);
    const auto& data = subjectLookup.get<type::SemanticTypeLookup>().data();
    if (markerPolicy == zc::none) {
      // Linear has no structural derivation rule, but an explicit existential
      // bound still requires it on the erased concrete value.
      if (marker == linearMarker && data.is<type::semantic::ExistentialTypeData>()) {
        auto markers = requiredExistentialMarkers(data.get<type::semantic::ExistentialTypeData>());
        if (markers == zc::none || !ZC_ASSERT_NONNULL(markers).contains(marker)) {
          return MarkerProofUnsatisfied{};
        }
        return MarkerProofPositive{MarkerFact{
            MarkerFactKey{marker, subject}, Polarity::Positive,
            signature::MarkerEvidence(
                signature::StructuralMarkerEvidence{zc::Vector<MarkerComponentEvidence>()}),
            zc::none}};
      }
      return MarkerProofUnsatisfied{};
    }
    ZC_IF_SOME(value, markerPolicy) {
      if (data.is<type::semantic::PrimitiveTypeData>()) {
        const auto primitive = data.get<type::semantic::PrimitiveTypeData>().kind;
        if (contains(value.builtinPrimitives.asPtr(), primitive)) {
          zc::Maybe<identity::SourceSpan> noSpan;
          return MarkerProofPositive{
              MarkerFact{MarkerFactKey{marker, subject}, Polarity::Positive,
                         signature::MarkerEvidence(signature::BuiltinMarkerEvidence{primitive}),
                         zc::mv(noSpan)}};
        }
      }
      for (const auto& activeKey : active) {
        if (sameKey(activeKey, key)) return MarkerProofUnsatisfied{};
      }
      active.add(key);
      auto result = structural(marker, subject, value, data, active);
      active.removeLast();
      return result;
    }
    return MarkerProofUnsatisfied{};
  }

  MarkerProofResult resolve(identity::DefId marker, identity::SemanticTypeId subject) {
    zc::Vector<MarkerFactKey> active;
    return resolve(marker, subject, active);
  }

  CheckerBoundModuleView boundModule;
  const CheckerIdentityAuthority& identities;
  const signature::VerifiedMarkerPolicyRegistry& policy;
  const identity::DefId copyMarker;
  const identity::DefId linearMarker;
  const signature::VerifiedSignatureFacts& localSignatures;
  const cross_module::ImportedSignatureView& importedSignatures;
  const coherence::FrozenCoherenceView& coherence;
  const type::SemanticTypeStore& semanticTypes;
  SemanticTypeInterningCapability componentInterner;
};

MarkerProofEngine::MarkerProofEngine(MarkerProofInput&& input)
    : impl(zc::heap<Impl>(zc::mv(input))) {}
MarkerProofEngine::~MarkerProofEngine() noexcept(false) = default;

zc::Maybe<OwnedStructure> MarkerProofEngine::ownedStructure(identity::SemanticTypeId subject) {
  const auto lookup = impl->semanticTypes.get(subject);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) return OwnedStructure{};
  const auto& nominal = data.get<type::semantic::NominalTypeData>();
  const auto definition = impl->materializedDefinitionForType(nominal.definition);
  if (definition == zc::none) return zc::none;
  const auto owner = ZC_ASSERT_NONNULL(definition);
  const auto selected = impl->signature(owner);
  if (selected == zc::none) return zc::none;
  const auto& declaration = ZC_ASSERT_NONNULL(selected);
  if (declaration.definitionKind != identity::DefinitionKind::Struct &&
      declaration.definitionKind != identity::DefinitionKind::Class &&
      declaration.definitionKind != identity::DefinitionKind::Enum)
    return OwnedStructure{};
  if (!declaration.payload.variant().is<signature::NominalSignature>()) return zc::none;
  const auto& structure = declaration.payload.variant().get<signature::NominalSignature>();
  OwnedStructure result;
  for (const auto member : structure.members) {
    const auto entry = impl->identities.definition(member);
    if (entry == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(entry).record().kind() == identity::DefinitionKind::Destructor) {
      if (result.deinitializer != zc::none) return zc::none;
      result.deinitializer = member;
    }
  }
  if (result.deinitializer != zc::none) return result;
  // The storage of a class reference does not contain the instance fields.
  if (declaration.definitionKind == identity::DefinitionKind::Class) return result;
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  if (!signature::nominalTypeSubstitutions(impl->identities, owner, structure, nominal,
                                           substitutions))
    return zc::none;
  ComponentTypeRebuilder rebuilder(impl->semanticTypes, impl->componentInterner,
                                   substitutions.asPtr());
  if (declaration.definitionKind == identity::DefinitionKind::Enum) {
    for (const auto variant : structure.variants) {
      const auto variantSignature = impl->signature(variant);
      if (variantSignature == zc::none) return zc::none;
      const auto& value = ZC_ASSERT_NONNULL(variantSignature);
      if (value.definitionKind != identity::DefinitionKind::EnumVariant ||
          !value.payload.variant().is<signature::EnumVariantSignature>() ||
          !value.scope.variant().is<signature::EnclosedSignatureScope>() ||
          value.scope.variant().get<signature::EnclosedSignatureScope>().owner != owner)
        return zc::none;
      const auto& payload = value.payload.variant().get<signature::EnumVariantSignature>().payload;
      for (size_t index = 0; index < payload.size(); ++index) {
        if (index >= UINT32_MAX) return zc::none;
        const auto type = rebuilder.rebuild(payload[index]);
        if (type == zc::none) return zc::none;
        result.fields.add(OwnedStructure::Field{variant, ZC_ASSERT_NONNULL(type),
                                                static_cast<uint32_t>(index + 1)});
      }
    }
    return result;
  }
  // Cleanup reverses source declaration order. The signature's canonical
  // field set is sorted by identity digest, independently of that order.
  for (const auto field : structure.declaredFields) {
    const auto fieldSignature = impl->signature(field);
    if (fieldSignature == zc::none) return zc::none;
    const auto& value = ZC_ASSERT_NONNULL(fieldSignature);
    if (value.definitionKind != identity::DefinitionKind::Field ||
        !value.payload.variant().is<signature::ValueSignature>() ||
        !value.scope.variant().is<signature::MemberSignatureScope>() ||
        value.scope.variant().get<signature::MemberSignatureScope>().owner != owner)
      return zc::none;
    const auto type =
        rebuilder.rebuild(value.payload.variant().get<signature::ValueSignature>().type);
    if (type == zc::none) return zc::none;
    result.fields.add(OwnedStructure::Field{field, ZC_ASSERT_NONNULL(type)});
  }
  return result;
}

zc::Maybe<bool> MarkerProofEngine::hasDropComponent(identity::SemanticTypeId subject) {
  zc::Vector<identity::SemanticTypeId> pending;
  zc::HashSet<identity::SemanticTypeId> visited;
  pending.add(subject);
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.removeLast();
    if (visited.contains(current)) continue;
    visited.insert(current);
    const auto proof = prove(impl->linearMarker, current);
    if (proof.is<MarkerProofInvariantRejected>()) return zc::none;
    if (proof.is<MarkerProofPositive>()) return true;
    const auto lookup = impl->semanticTypes.get(current);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::TupleTypeData>()) {
      pending.addAll(data.get<type::semantic::TupleTypeData>().elements.asPtr());
    } else if (data.is<type::semantic::ObjectTypeData>()) {
      const auto& fields = data.get<type::semantic::ObjectTypeData>().fields;
      for (const auto& field : fields) {
        if (field.presence != type::semantic::FieldPresence::Required) return zc::none;
        pending.add(field.type);
      }
    } else if (data.is<type::semantic::UnionTypeData>()) {
      pending.addAll(data.get<type::semantic::UnionTypeData>().alternatives.asPtr());
    } else if (data.is<type::semantic::FixedArrayTypeData>()) {
      const auto& array = data.get<type::semantic::FixedArrayTypeData>();
      if (array.length != 0) pending.add(array.element);
    } else if (data.is<type::semantic::NominalTypeData>()) {
      const auto structure = ownedStructure(current);
      if (structure == zc::none) return zc::none;
      if (ZC_ASSERT_NONNULL(structure).deinitializer != zc::none) return true;
      for (const auto& field : ZC_ASSERT_NONNULL(structure).fields) pending.add(field.type);
    } else if (data.is<type::semantic::ExistentialTypeData>()) {
      const auto copy = prove(impl->copyMarker, current);
      if (copy.is<MarkerProofInvariantRejected>()) return zc::none;
      return !copy.is<MarkerProofPositive>();
    }
  }
  return false;
}

zc::Maybe<ConcreteDropClosure> MarkerProofEngine::concreteDropClosure(
    identity::SemanticTypeId subject) {
  ConcreteDropClosure closure;
  zc::Vector<identity::SemanticTypeId> pending;
  zc::HashSet<identity::SemanticTypeId> visited;
  pending.add(subject);
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.removeLast();
    if (visited.contains(current)) continue;
    visited.insert(current);
    const auto proof = prove(impl->linearMarker, current);
    if (proof.is<MarkerProofInvariantRejected>()) return zc::none;
    if (proof.is<MarkerProofPositive>()) closure.linear = true;
    const auto lookup = impl->semanticTypes.get(current);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::PrimitiveTypeData>() ||
        data.is<type::semantic::ReferenceTypeData>() ||
        data.is<type::semantic::RawPointerTypeData>() ||
        data.is<type::semantic::FunctionTypeData>() || data.is<type::semantic::SliceTypeData>()) {
      continue;
    }
    if (data.is<type::semantic::TupleTypeData>()) {
      pending.addAll(data.get<type::semantic::TupleTypeData>().elements.asPtr());
    } else if (data.is<type::semantic::ObjectTypeData>()) {
      for (const auto& field : data.get<type::semantic::ObjectTypeData>().fields) {
        if (field.presence != type::semantic::FieldPresence::Required) return zc::none;
        pending.add(field.type);
      }
    } else if (data.is<type::semantic::UnionTypeData>()) {
      pending.addAll(data.get<type::semantic::UnionTypeData>().alternatives.asPtr());
    } else if (data.is<type::semantic::FixedArrayTypeData>()) {
      const auto& array = data.get<type::semantic::FixedArrayTypeData>();
      if (array.length != 0) pending.add(array.element);
    } else if (data.is<type::semantic::NominalTypeData>()) {
      const auto structure = ownedStructure(current);
      if (structure == zc::none) return zc::none;
      if (ZC_ASSERT_NONNULL(structure).deinitializer != zc::none) {
        closure.cleanup = true;
        continue;
      }
      for (const auto& field : ZC_ASSERT_NONNULL(structure).fields) pending.add(field.type);
    } else if (data.is<type::semantic::ExistentialTypeData>()) {
      closure.cleanup = true;
    } else {
      return zc::none;
    }
  }
  return closure;
}

zc::Maybe<zc::Vector<identity::DefId>> MarkerProofEngine::requiredExistentialMarkers(
    const type::semantic::ExistentialTypeData& existential) const {
  return impl->requiredExistentialMarkers(existential);
}

MarkerProofResult MarkerProofEngine::prove(identity::DefId marker,
                                           identity::SemanticTypeId subject) {
  auto produced = impl->resolve(marker, subject);
  auto verified = impl->resolve(marker, subject);
  if (produced.which() != verified.which()) {
    return reject(impl->localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
  }
  if (produced.is<MarkerProofPositive>()) {
    auto producedRecord = signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
        produced.get<MarkerProofPositive>().proof, impl->identities, impl->semanticTypes);
    auto verifiedRecord = signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
        verified.get<MarkerProofPositive>().proof, impl->identities, impl->semanticTypes);
    if (producedRecord == zc::none || verifiedRecord == zc::none) {
      return reject(impl->localSignatures.module(), marker,
                    CheckerInvariantKind::CanonicalCodecMismatch);
    }
    bool recordsMatch = false;
    ZC_IF_SOME(left, producedRecord) {
      ZC_IF_SOME(right, verifiedRecord) { recordsMatch = left.asPtr() == right.asPtr(); }
    }
    if (!recordsMatch) {
      return reject(impl->localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
    }
  } else if (produced.is<MarkerProofNegative>()) {
    auto producedRecord = signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
        produced.get<MarkerProofNegative>().explicitFact, impl->identities, impl->semanticTypes);
    auto verifiedRecord = signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
        verified.get<MarkerProofNegative>().explicitFact, impl->identities, impl->semanticTypes);
    if (producedRecord == zc::none || verifiedRecord == zc::none) {
      return reject(impl->localSignatures.module(), marker,
                    CheckerInvariantKind::CanonicalCodecMismatch);
    }
    bool recordsMatch = false;
    ZC_IF_SOME(left, producedRecord) {
      ZC_IF_SOME(right, verifiedRecord) { recordsMatch = left.asPtr() == right.asPtr(); }
    }
    if (!recordsMatch) {
      return reject(impl->localSignatures.module(), marker, CheckerInvariantKind::InvalidFact);
    }
  }
  return produced;
}

}  // namespace zomlang::compiler::checker::marker
