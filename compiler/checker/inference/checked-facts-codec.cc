// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/basic/sort.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/checker/inference/checked-facts-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::checked {

using detail::encodeAscii;
using detail::encodeRaw;
using detail::lessBytes;
using detail::sameBindingTarget;
using detail::sameBytes;

namespace {

bool encodeSemanticType(identity::CanonicalEncoder& encoder,
                        const type::SemanticTypeStore& semanticTypes,
                        identity::SemanticTypeId semanticType) {
  auto lookup = semanticTypes.get(semanticType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto bytes = lookup.get<type::SemanticTypeLookup>().key().bytes();
  constexpr zc::StringPtr domain = "zom.semantic-type-key\0"_zcc;
  if (bytes.size() <= domain.size()) return false;
  for (size_t index = 0; index < domain.size(); ++index) {
    if (bytes[index] != static_cast<uint8_t>(domain[index])) return false;
  }
  encodeRaw(encoder, bytes.slice(domain.size(), bytes.size()));
  return true;
}

bool encodeSubstitutionData(identity::CanonicalEncoder& encoder, const SubstitutionData& value,
                            const CheckerIdentityAuthority& identities,
                            const type::SemanticTypeStore& semanticTypes) {
  if (value.parameters.size() != value.arguments.size()) return false;
  for (size_t index = 0; index < value.parameters.size(); ++index) {
    for (size_t previous = 0; previous < index; ++previous) {
      if (value.parameters[previous] == value.parameters[index]) return false;
    }
  }
  encoder.encodeSequenceSize(value.parameters.size());
  for (const auto& parameter : value.parameters) {
    auto entry = identities.genericParameter(parameter);
    if (entry == zc::none) return false;
    ZC_ASSERT_NONNULL(entry).key().encode(encoder);
  }
  encoder.encodeSequenceSize(value.arguments.size());
  for (const auto argument : value.arguments) {
    if (!encodeSemanticType(encoder, semanticTypes, argument)) return false;
  }
  return true;
}

class CheckedFactEncoder final {
public:
  CheckedFactEncoder(const CheckedFactsCandidate& candidate,
                     const CheckedFactsVerificationInput& input)
      : candidate(candidate), input(input) {
    for (const auto& requirement : input.nodeRequirements) {
      siteKeys.upsert(requirement.node.value, zc::Maybe<const CheckedNodeKey&>(requirement.key),
                      [](auto& existing, auto&& addition) {
                        if (existing == zc::none) return;
                        const auto& left = ZC_ASSERT_NONNULL(existing);
                        const auto& right = ZC_ASSERT_NONNULL(addition);
                        if (left.syntaxKind != right.syntaxKind ||
                            left.schemaPreorder != right.schemaPreorder ||
                            left.sourceSpan != right.sourceSpan) {
                          existing = zc::none;
                        }
                      });
    }
  }

  zc::Maybe<zc::Array<uint8_t>> substitution(uint32_t recordIndex) {
    if (recordIndex >= candidate.substitutionStore.records().size()) return zc::none;
    return CheckedFactsCanonicalCodec::encodeSubstitution(
        candidate.substitutionStore.records()[recordIndex].value, input.identities,
        input.semanticTypes);
  }

  zc::Maybe<zc::Array<uint8_t>> witness(uint32_t recordIndex) {
    if (recordIndex >= candidate.witnessStore.records().size()) return zc::none;
    zc::Vector<uint8_t> active(candidate.witnessStore.records().size());
    for (size_t index = 0; index < candidate.witnessStore.records().size(); ++index) active.add(0);
    identity::CanonicalEncoder encoder;
    if (!encodeWitnessByIndex(encoder, recordIndex, active)) return zc::none;
    return encoder.finish();
  }

  zc::Maybe<identity::Sha256Digest> constantRevision(const ConstantEvaluationFact& fact) const {
    identity::CanonicalEncoder encoder;
    encodeAscii(encoder, "zom.constant-evaluation"_zcc);
    encoder.encodeUint8(0);
    encoder.encodeDigest(input.contextFingerprint.digest());
    if (!encodeDefinition(encoder, fact.definition) || !encodeType(encoder, fact.type) ||
        !encodeConstValue(encoder, fact.value)) {
      return zc::none;
    }
    encoder.encodeUint32(fact.sourceOrdinal);
    zc::Vector<zc::Array<uint8_t>> dependencies(fact.dependencies.size());
    for (const auto& dependency : fact.dependencies.entries()) {
      identity::CanonicalEncoder dependencyEncoder;
      if (!encodeDefinition(dependencyEncoder, dependency.key)) return zc::none;
      dependencyEncoder.encodeDigest(dependency.value);
      dependencies.add(dependencyEncoder.finish());
    }
    basic::stableSort(dependencies.asPtr(), [](const auto& left, const auto& right) {
      return lessBytes(left.asPtr(), right.asPtr());
    });
    for (size_t index = 1; index < dependencies.size(); ++index) {
      if (sameBytes(dependencies[index - 1].asPtr(), dependencies[index].asPtr())) {
        return zc::none;
      }
    }
    encoder.encodeSequenceSize(dependencies.size());
    for (const auto& dependency : dependencies) encodeRaw(encoder, dependency.asPtr());
    return identity::sha256(encoder.finish().asPtr());
  }

  zc::Maybe<zc::Array<uint8_t>> nodeFact(CheckedFactGroup group, ast::NodeId node) {
    auto key = checkedNode(node);
    if (key == zc::none) return zc::none;
    identity::CanonicalEncoder encoder;
    bool encoded = false;
    ZC_IF_SOME(nodeKey, key) {
      switch (group) {
        case CheckedFactGroup::NodeType:
          encoded = encodeNodeType(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Literal:
          encoded = encodeLiteral(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Aggregate:
          encoded = encodeAggregate(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Place:
          encoded = encodePlaceMapFact(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Coercion:
          encoded = encodeCoercionMapFact(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Cast:
          encoded = encodeCast(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Call:
          encoded = encodeCall(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Member:
          encoded = encodeMember(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Index:
          encoded = encodeIndex(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Pattern:
          encoded = encodePatternMapFact(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::MarkerObligation:
          encoded = encodeMarkerObligation(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Exhaustiveness:
          encoded = encodeExhaustiveness(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::UnsafeOperation:
          encoded = encodeUnsafeOperation(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::ErrorUnionShape:
          encoded = encodeErrorUnionShape(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::ErrorOperator:
          encoded = encodeErrorOperator(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Spawn:
          encoded = encodeTaskSpawn(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::Join:
          encoded = encodeTaskJoin(encoder, nodeKey, node);
          break;
        case CheckedFactGroup::DefinitionType:
        case CheckedFactGroup::Constant:
        case CheckedFactGroup::Capture:
          break;
      }
    }
    if (!encoded) return zc::none;
    return encoder.finish();
  }

  zc::Maybe<zc::Array<uint8_t>> definitionFact(CheckedFactGroup group, identity::DefId definition) {
    identity::CanonicalEncoder encoder;
    bool encoded = false;
    if (group == CheckedFactGroup::DefinitionType) {
      ZC_IF_SOME(entry, candidate.definitionTypes.entryFor(definition)) {
        encoded = encodeDefinition(encoder, entry.key) && encodeType(encoder, entry.value);
      }
    } else if (group == CheckedFactGroup::Constant) {
      ZC_IF_SOME(entry, candidate.constants.entryFor(definition)) {
        encoded = encodeConstant(encoder, entry.value);
      }
    }
    if (!encoded) return zc::none;
    return encoder.finish();
  }

  zc::Maybe<zc::Array<uint8_t>> captureFact(const CaptureKey& key) {
    identity::CanonicalEncoder encoder;
    bool encoded = false;
    ZC_IF_SOME(entry, candidate.captures.entryFor(key)) {
      const auto& fact = entry.value;
      auto node = checkedNode(fact.place.node);
      ZC_IF_SOME(nodeKey, node) {
        encoded = fact.closure == key.closure && sameBindingTarget(fact.target, key.target) &&
                  encodeClosure(encoder, fact.closure) &&
                  encodeCaptureTarget(encoder, fact.closure, fact.target) &&
                  encodePlace(encoder, nodeKey, fact.place) &&
                  enumInRange(fact.mode, CaptureMode::SharedReference, CaptureMode::Copy) &&
                  enumInRange(fact.origin, CaptureOrigin::Explicit, CaptureOrigin::Inferred);
        if (encoded) {
          encoder.encodeUint8(static_cast<uint8_t>(fact.mode));
          encoder.encodeUint8(static_cast<uint8_t>(fact.origin));
          encoded = encodeType(encoder, fact.capturedType);
          if (encoded) fact.sourceSpan.encode(encoder);
        }
      }
    }
    if (!encoded) return zc::none;
    return encoder.finish();
  }

private:
  template <typename Enum>
  static bool enumInRange(Enum value, Enum first, Enum last) noexcept {
    return value >= first && value <= last;
  }

  template <typename Items, typename EncodeItem>
  bool encodeSortedUnique(identity::CanonicalEncoder& encoder, const Items& items,
                          EncodeItem&& encodeItem) const {
    zc::Vector<zc::Array<uint8_t>> records(items.size());
    for (const auto& item : items) {
      identity::CanonicalEncoder itemEncoder;
      if (!encodeItem(itemEncoder, item)) return false;
      records.add(itemEncoder.finish());
    }
    for (size_t index = 1; index < records.size(); ++index) {
      if (!lessBytes(records[index - 1].asPtr(), records[index].asPtr())) return false;
    }
    encoder.encodeSequenceSize(records.size());
    for (const auto& record : records) encodeRaw(encoder, record.asPtr());
    return true;
  }

  zc::Maybe<const CheckedNodeKey&> checkedNode(ast::NodeId node) const {
    ZC_IF_SOME(key, siteKeys.find(node.value)) { return key; }
    return zc::none;
  }

  void encodeNode(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key) const {
    encoder.encodeUint32(key.syntaxKind);
    encoder.encodeUint32(key.schemaPreorder);
    key.sourceSpan.encode(encoder);
  }

  bool encodeNode(identity::CanonicalEncoder& encoder, ast::NodeId node) const {
    auto key = checkedNode(node);
    ZC_IF_SOME(value, key) {
      encodeNode(encoder, value);
      return true;
    }
    return false;
  }

  bool encodeDefinition(identity::CanonicalEncoder& encoder, identity::DefId definition) const {
    ZC_IF_SOME(entry, input.identities.definition(definition)) {
      entry.key().encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeClosure(identity::CanonicalEncoder& encoder,
                     const binder::AnonymousOwnerLocalKey& closure) const {
    if (closure.owner().kind() == binder::StableBodyOwnerKind::Module) {
      ZC_IF_SOME(owner, closure.owner().moduleKey()) {
        if (input.identities.module(owner) == zc::none) return false;
      } else {
        return false;
      }
    } else {
      ZC_IF_SOME(owner, closure.owner().definitionKey()) {
        if (input.identities.definition(owner) == zc::none) return false;
      } else {
        return false;
      }
    }
    for (const auto& entry : input.anonymousEntities) {
      if (entry.key != closure) continue;
      closure.encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeCaptureTarget(identity::CanonicalEncoder& encoder,
                           const binder::AnonymousOwnerLocalKey& closure,
                           const binder::BindingTarget& target) const {
    const auto& value = target.value();
    if (value.is<binder::CallableParameterBindingTarget>()) {
      const auto parameter = value.get<binder::CallableParameterBindingTarget>().parameter;
      encoder.encodeUint8(0x03);
      ZC_IF_SOME(authority, input.identities.callableParameter(parameter)) {
        ZC_IF_SOME(owner, closure.owner().definitionKey()) {
          if (authority.record().owner() != owner) return false;
          authority.key().encode(encoder);
          return true;
        }
      }
      return false;
    }
    if (value.is<binder::OwnerLocalBindingTarget>()) {
      const auto binding = value.get<binder::OwnerLocalBindingTarget>().binding;
      encoder.encodeUint8(0x04);
      for (const auto& entry : input.ownerLocalBindings) {
        if (entry.binding != binding) continue;
        if (entry.key.owner() != closure.owner()) return false;
        entry.key.encode(encoder);
        return true;
      }
    }
    return false;
  }

  bool encodeImpl(identity::CanonicalEncoder& encoder, identity::ImplId implementation) const {
    ZC_IF_SOME(entry, input.identities.implementation(implementation)) {
      entry.key().encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeType(identity::CanonicalEncoder& encoder,
                  identity::SemanticTypeId semanticType) const {
    return encodeSemanticType(encoder, input.semanticTypes, semanticType);
  }

  bool encodeOptionalType(identity::CanonicalEncoder& encoder,
                          const zc::Maybe<identity::SemanticTypeId>& value) const {
    if (value == zc::none) {
      encoder.encodeNone();
      return true;
    }
    encoder.encodeSome();
    ZC_IF_SOME(type, value) { return encodeType(encoder, type); }
    return false;
  }

  bool encodeInterface(identity::CanonicalEncoder& encoder,
                       const InterfaceInstantiation& interface) const {
    if (!encodeDefinition(encoder, interface.interface)) return false;
    encoder.encodeSequenceSize(interface.arguments.size());
    for (const auto argument : interface.arguments) {
      if (!encodeType(encoder, argument)) return false;
    }
    return true;
  }

  bool encodeConstValue(identity::CanonicalEncoder& encoder,
                        const CanonicalConstValue& value) const {
    auto bytes = signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
        value, candidate.module, input.identities, input.semanticTypes);
    ZC_IF_SOME(record, bytes) {
      encodeRaw(encoder, record.asPtr());
      return true;
    }
    return false;
  }

  zc::Maybe<uint32_t> witnessIndex(WitnessArgumentsId id) const {
    for (uint32_t index = 0; index < candidate.witnessStore.records().size(); ++index) {
      ZC_IF_SOME(candidateId, candidate.witnessStore.idAt(index)) {
        if (candidateId == id) return index;
      }
    }
    return zc::none;
  }

  bool encodeSubstitutionRecord(identity::CanonicalEncoder& encoder,
                                CanonicalSubstitutionId id) const {
    ZC_IF_SOME(record, candidate.substitutionStore.lookup(id)) {
      return encodeSubstitutionData(encoder, record.value, input.identities, input.semanticTypes);
    }
    return false;
  }

  bool encodeWitnessByIndex(identity::CanonicalEncoder& encoder, uint32_t recordIndex,
                            zc::Vector<uint8_t>& active) const {
    const auto records = candidate.witnessStore.records();
    if (recordIndex >= records.size() || active[recordIndex] != 0) return false;
    active[recordIndex] = 1;
    const auto& value = records[recordIndex].value;
    encoder.encodeSequenceSize(value.entries.size());
    for (const auto& entry : value.entries) {
      if (!encodeType(encoder, entry.subject) || !encodeInterface(encoder, entry.interface) ||
          !encodeImpl(encoder, entry.impl)) {
        active[recordIndex] = 0;
        return false;
      }
      for (size_t index = 0; index < entry.associatedBindings.size(); ++index) {
        for (size_t previous = 0; previous < index; ++previous) {
          if (entry.associatedBindings[previous].associated ==
              entry.associatedBindings[index].associated) {
            active[recordIndex] = 0;
            return false;
          }
        }
      }
      if (!encodeSortedUnique(
              encoder, entry.associatedBindings,
              [&](identity::CanonicalEncoder& item, const AssociatedTypeBindingData& binding) {
                return encodeDefinition(item, binding.associated) && encodeType(item, binding.type);
              })) {
        active[recordIndex] = 0;
        return false;
      }
      encoder.encodeSequenceSize(entry.nested.size());
      for (const auto nested : entry.nested) {
        auto index = witnessIndex(nested);
        bool encoded = false;
        ZC_IF_SOME(valueIndex, index) {
          encoded = valueIndex < recordIndex && encodeWitnessByIndex(encoder, valueIndex, active);
        }
        if (!encoded) {
          active[recordIndex] = 0;
          return false;
        }
      }
    }
    active[recordIndex] = 0;
    return true;
  }

  bool encodeWitnessRecord(identity::CanonicalEncoder& encoder, WitnessArgumentsId id) const {
    auto index = witnessIndex(id);
    ZC_IF_SOME(value, index) {
      zc::Vector<uint8_t> active(candidate.witnessStore.records().size());
      for (size_t item = 0; item < candidate.witnessStore.records().size(); ++item) active.add(0);
      return encodeWitnessByIndex(encoder, value, active);
    }
    return false;
  }

  bool encodeOptionalSubstitution(identity::CanonicalEncoder& encoder,
                                  const zc::Maybe<CanonicalSubstitutionId>& value) const {
    if (value == zc::none) {
      encoder.encodeNone();
      return true;
    }
    encoder.encodeSome();
    ZC_IF_SOME(id, value) { return encodeSubstitutionRecord(encoder, id); }
    return false;
  }

  bool encodeOptionalWitnesses(identity::CanonicalEncoder& encoder,
                               const zc::Maybe<WitnessArgumentsId>& value) const {
    if (value == zc::none) {
      encoder.encodeNone();
      return true;
    }
    encoder.encodeSome();
    ZC_IF_SOME(id, value) { return encodeWitnessRecord(encoder, id); }
    return false;
  }

  bool encodeCoercion(identity::CanonicalEncoder& encoder,
                      const CoercionAdjustment& adjustment) const {
    if (!enumInRange(adjustment.site, CoercionSite::AnnotatedInitializer,
                     CoercionSite::ExplicitDynAnnotation)) {
      return false;
    }
    encoder.encodeUint8(static_cast<uint8_t>(adjustment.site));
    if (!encodeType(encoder, adjustment.source) || !encodeType(encoder, adjustment.destination)) {
      return false;
    }
    encoder.encodeSequenceSize(adjustment.steps.size());
    for (const auto& step : adjustment.steps) {
      const auto& value = step.variant();
      if (value.is<NeverToStep>()) {
        encoder.encodeUint8(0x01);
      } else if (value.is<ToAnyStep>()) {
        encoder.encodeUint8(0x02);
      } else if (value.is<ReborrowSharedStep>()) {
        encoder.encodeUint8(0x03);
      } else if (value.is<ReferenceToRawConstStep>()) {
        encoder.encodeUint8(0x04);
      } else if (value.is<ReferenceToRawMutableStep>()) {
        encoder.encodeUint8(0x05);
      } else if (value.is<RawMutToConstStep>()) {
        encoder.encodeUint8(0x06);
      } else if (value.is<UnionInjectStep>()) {
        const auto& inject = value.get<UnionInjectStep>();
        encoder.encodeUint8(0x07);
        encoder.encodeUint32(inject.alternativeIndex);
        if (!encodeType(encoder, inject.alternative)) return false;
      } else if (value.is<DynEraseStep>()) {
        const auto& erase = value.get<DynEraseStep>();
        encoder.encodeUint8(0x08);
        if (!encodeInterface(encoder, erase.interface) || !encodeImpl(encoder, erase.impl) ||
            !encodeWitnessRecord(encoder, erase.witnesses)) {
          return false;
        }
      } else if (value.is<DynUpcastStep>()) {
        const auto& upcast = value.get<DynUpcastStep>();
        encoder.encodeUint8(0x09);
        encoder.encodeSequenceSize(upcast.path.size());
        for (const auto definition : upcast.path) {
          if (!encodeDefinition(encoder, definition)) return false;
        }
      } else {
        return false;
      }
    }
    adjustment.sourceSpan.encode(encoder);
    return true;
  }

  bool encodeOptionalCoercion(identity::CanonicalEncoder& encoder,
                              const zc::Maybe<CoercionAdjustment>& value) const {
    if (value == zc::none) {
      encoder.encodeNone();
      return true;
    }
    encoder.encodeSome();
    ZC_IF_SOME(adjustment, value) { return encodeCoercion(encoder, adjustment); }
    return false;
  }

  bool encodeReceiverAdjustment(identity::CanonicalEncoder& encoder,
                                const ReceiverAdjustment& adjustment) const {
    if (!encodeType(encoder, adjustment.source) || !encodeType(encoder, adjustment.destination) ||
        adjustment.steps.size() == 0) {
      return false;
    }
    encoder.encodeSequenceSize(adjustment.steps.size());
    for (const auto step : adjustment.steps) {
      if (!enumInRange(step, ReceiverAdjustmentStep::DereferenceShared,
                       ReceiverAdjustmentStep::CopyValue)) {
        return false;
      }
      encoder.encodeUint8(static_cast<uint8_t>(step));
    }
    adjustment.sourceSpan.encode(encoder);
    return true;
  }

  bool encodeArgument(identity::CanonicalEncoder& encoder,
                      const CheckedArgumentFact& argument) const {
    return encodeNode(encoder, argument.sourceNode) && encodeType(encoder, argument.sourceType) &&
           encodeType(encoder, argument.parameterType) &&
           encodeOptionalCoercion(encoder, argument.adjustment);
  }

  bool encodeSelected(identity::CanonicalEncoder& encoder, const SelectedCallable& selected) const {
    const auto& value = selected.variant();
    if (value.is<DirectCallable>()) {
      encoder.encodeUint8(0x01);
      return encodeDefinition(encoder, value.get<DirectCallable>().callee);
    }
    if (value.is<ConcreteMethodCallable>()) {
      encoder.encodeUint8(0x02);
      return encodeDefinition(encoder, value.get<ConcreteMethodCallable>().method);
    }
    if (value.is<ImplMethodCallable>()) {
      const auto& method = value.get<ImplMethodCallable>();
      encoder.encodeUint8(0x03);
      return encodeImpl(encoder, method.impl) && encodeDefinition(encoder, method.method);
    }
    if (value.is<WitnessMethodCallable>()) {
      const auto& method = value.get<WitnessMethodCallable>();
      encoder.encodeUint8(0x04);
      return encodeDefinition(encoder, method.witnessParameter) &&
             encodeDefinition(encoder, method.interface) &&
             encodeDefinition(encoder, method.method);
    }
    if (value.is<DynMethodCallable>()) {
      const auto& method = value.get<DynMethodCallable>();
      encoder.encodeUint8(0x05);
      return encodeDefinition(encoder, method.interface) &&
             encodeDefinition(encoder, method.method);
    }
    if (value.is<IndirectCallable>()) {
      encoder.encodeUint8(0x07);
      return true;
    }
    if (!value.is<PrimitiveCallable>()) return false;
    const auto operation = value.get<PrimitiveCallable>().operation;
    if (!enumInRange(operation, PrimitiveOperation::UnaryPlus, PrimitiveOperation::NullCoalesce)) {
      return false;
    }
    encoder.encodeUint8(0x06);
    encoder.encodeUint8(static_cast<uint8_t>(operation));
    return true;
  }

  bool encodeCallEnvelope(identity::CanonicalEncoder& encoder,
                          const CheckedCallEnvelope& invocation) const {
    if (!encodeSelected(encoder, invocation.selected) ||
        !encodeType(encoder, invocation.calleeType)) {
      return false;
    }
    if (invocation.receiver == zc::none) {
      encoder.encodeNone();
    } else {
      encoder.encodeSome();
      bool encoded = false;
      ZC_IF_SOME(receiver, invocation.receiver) { encoded = encodeArgument(encoder, receiver); }
      if (!encoded) return false;
    }
    if (invocation.receiverMode == zc::none) {
      encoder.encodeNone();
    } else {
      encoder.encodeSome();
      bool encoded = false;
      ZC_IF_SOME(mode, invocation.receiverMode) {
        encoded = enumInRange(mode, ReceiverMode::Static, ReceiverMode::Move);
        if (encoded) encoder.encodeUint8(static_cast<uint8_t>(mode));
      }
      if (!encoded) return false;
    }
    if (invocation.receiverAdjustment == zc::none) {
      encoder.encodeNone();
    } else {
      encoder.encodeSome();
      bool encoded = false;
      ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
        encoded = encodeReceiverAdjustment(encoder, adjustment);
      }
      if (!encoded) return false;
    }
    encoder.encodeSequenceSize(invocation.arguments.size());
    for (const auto& argument : invocation.arguments) {
      if (!encodeArgument(encoder, argument)) return false;
    }
    return encodeType(encoder, invocation.successType) &&
           encodeType(encoder, invocation.resultType) &&
           encodeOptionalSubstitution(encoder, invocation.substitutions) &&
           encodeOptionalWitnesses(encoder, invocation.witnesses) &&
           encodeOptionalType(encoder, invocation.raises);
  }

  bool encodePatternConstructor(identity::CanonicalEncoder& encoder,
                                const PatternConstructor& constructor) const {
    const auto& value = constructor.variant();
    if (value.is<WildcardPattern>()) {
      encoder.encodeUint8(0x01);
      return true;
    }
    if (value.is<LiteralPattern>()) {
      encoder.encodeUint8(0x02);
      return encodeConstValue(encoder, value.get<LiteralPattern>().value);
    }
    if (value.is<TuplePattern>()) {
      encoder.encodeUint8(0x03);
      encoder.encodeUint32(value.get<TuplePattern>().arity);
      return true;
    }
    if (value.is<ObjectPattern>()) {
      encoder.encodeUint8(0x04);
      const auto& fields = value.get<ObjectPattern>().fields;
      return encodeSortedUnique(
          encoder, fields,
          [](identity::CanonicalEncoder& item, const identity::SemanticIdentifier& field) {
            field.encode(item);
            return true;
          });
    }
    if (value.is<UnionAlternativePattern>()) {
      const auto& alternative = value.get<UnionAlternativePattern>();
      encoder.encodeUint8(0x05);
      encoder.encodeUint32(alternative.index);
      return encodeType(encoder, alternative.type);
    }
    if (value.is<EnumVariantPattern>()) {
      encoder.encodeUint8(0x06);
      return encodeDefinition(encoder, value.get<EnumVariantPattern>().variant);
    }
    if (!value.is<NominalPattern>()) return false;
    encoder.encodeUint8(0x07);
    return encodeDefinition(encoder, value.get<NominalPattern>().definition);
  }

  bool encodePlace(identity::CanonicalEncoder& encoder, const CheckedNodeKey& node,
                   const CheckedPlaceFact& fact) const {
    encodeNode(encoder, node);
    const auto& root = fact.root.variant();
    bool encodedRoot = false;
    if (root.is<DefinitionPlaceRoot>()) {
      encoder.encodeUint8(0x01);
      encodedRoot = encodeDefinition(encoder, root.get<DefinitionPlaceRoot>().definition);
    } else if (root.is<OwnerLocalPlaceRoot>()) {
      encoder.encodeUint8(0x04);
      const auto binding = root.get<OwnerLocalPlaceRoot>().binding;
      if (!binding.isValid() || !binding.belongsTo(input.module)) return false;
      for (const auto& entry : input.ownerLocalBindings) {
        if (entry.binding != binding) continue;
        entry.key.encode(encoder);
        encodedRoot = true;
        break;
      }
    } else if (root.is<CallableParameterPlaceRoot>()) {
      encoder.encodeUint8(0x05);
      auto parameter =
          input.identities.callableParameter(root.get<CallableParameterPlaceRoot>().parameter);
      auto module = input.identities.module(input.module);
      ZC_IF_SOME(parameterValue, parameter) {
        ZC_IF_SOME(moduleValue, module) {
          auto owner = input.identities.definition(parameterValue.record().owner());
          ZC_IF_SOME(ownerValue, owner) {
            const auto ownerModule = ownerValue.record().module().encode();
            const auto currentModule = moduleValue.key().encode();
            if (sameBytes(ownerModule.asPtr(), currentModule.asPtr())) {
              parameterValue.key().encode(encoder);
              encodedRoot = true;
            }
          }
        }
      }
    } else if (root.is<DereferencePlaceRoot>()) {
      encoder.encodeUint8(0x02);
      encodedRoot = encodeNode(encoder, root.get<DereferencePlaceRoot>().node);
    } else if (root.is<TemporaryPlaceRoot>()) {
      encoder.encodeUint8(0x03);
      encodedRoot = encodeNode(encoder, root.get<TemporaryPlaceRoot>().node);
    }
    if (!encodedRoot) return false;
    encoder.encodeSequenceSize(fact.projections.size());
    for (const auto& projection : fact.projections) {
      const auto& value = projection.variant();
      if (value.is<FieldProjection>()) {
        encoder.encodeUint8(0x01);
        if (!encodeDefinition(encoder, value.get<FieldProjection>().field)) return false;
      } else if (value.is<TupleIndexProjection>()) {
        encoder.encodeUint8(0x02);
        encoder.encodeUint32(value.get<TupleIndexProjection>().index);
      } else if (value.is<IndexProjection>()) {
        encoder.encodeUint8(0x03);
        if (!encodeNode(encoder, value.get<IndexProjection>().index)) return false;
      } else {
        return false;
      }
    }
    if (!encodeType(encoder, fact.type)) return false;
    encoder.encodeBool(fact.mutablePlace);
    encoder.encodeBool(fact.movable);
    return true;
  }

  bool encodeMarkerEvidence(identity::CanonicalEncoder& encoder,
                            const MarkerEvidence& evidence) const {
    const auto& value = evidence.variant();
    if (value.is<signature::ExplicitMarkerEvidence>()) {
      encoder.encodeUint8(0x01);
      return encodeImpl(encoder, value.get<signature::ExplicitMarkerEvidence>().impl);
    }
    if (value.is<signature::StructuralMarkerEvidence>()) {
      encoder.encodeUint8(0x02);
      const auto& components = value.get<signature::StructuralMarkerEvidence>().components;
      return encodeSortedUnique(
          encoder, components,
          [&](identity::CanonicalEncoder& item,
              const signature::MarkerComponentEvidence& component) {
            item.encodeSequenceSize(component.path.size());
            for (const auto& step : component.path) {
              const auto& stepValue = step.variant();
              if (stepValue.is<signature::TupleElementStep>()) {
                item.encodeUint8(0x01);
                item.encodeUint32(stepValue.get<signature::TupleElementStep>().index);
              } else if (stepValue.is<signature::ObjectFieldStep>()) {
                item.encodeUint8(0x02);
                stepValue.get<signature::ObjectFieldStep>().name.encode(item);
              } else if (stepValue.is<signature::ArrayElementStep>()) {
                item.encodeUint8(0x03);
              } else if (stepValue.is<signature::NominalFieldStep>()) {
                item.encodeUint8(0x04);
                if (!encodeDefinition(item, stepValue.get<signature::NominalFieldStep>().field)) {
                  return false;
                }
              } else if (stepValue.is<signature::ReferenceReferentStep>()) {
                item.encodeUint8(0x05);
              } else if (stepValue.is<signature::EnumVariantPayloadStep>()) {
                const auto& payload = stepValue.get<signature::EnumVariantPayloadStep>();
                item.encodeUint8(0x06);
                if (!encodeDefinition(item, payload.variant)) return false;
                item.encodeUint32(payload.index);
              } else if (stepValue.is<signature::UnionAlternativeStep>()) {
                item.encodeUint8(0x07);
                item.encodeUint32(stepValue.get<signature::UnionAlternativeStep>().index);
              } else {
                return false;
              }
            }
            return encodeType(item, component.componentType) &&
                   encodeDefinition(item, component.supportingFact.marker) &&
                   encodeType(item, component.supportingFact.subject);
          });
    }
    if (!value.is<signature::BuiltinMarkerEvidence>()) return false;
    const auto primitive = value.get<signature::BuiltinMarkerEvidence>().primitive;
    if (!enumInRange(primitive, type::semantic::PrimitiveKind::I8,
                     type::semantic::PrimitiveKind::Null)) {
      return false;
    }
    encoder.encodeUint8(0x03);
    encoder.encodeUint8(static_cast<uint8_t>(primitive));
    return true;
  }

  bool encodeNodeType(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                      ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.nodeTypes.entryFor(node)) {
      encodeNode(encoder, key);
      return encodeType(encoder, entry.value);
    }
    return false;
  }

  bool encodeLiteral(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                     ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.literals.entryFor(node)) {
      encodeNode(encoder, key);
      return encodeConstValue(encoder, entry.value.literal) &&
             encodeType(encoder, entry.value.type) &&
             (entry.value.sourceSpan.encode(encoder), true);
    }
    return false;
  }

  bool encodeConstant(identity::CanonicalEncoder& encoder,
                      const ConstantEvaluationFact& fact) const {
    auto revision = constantRevision(fact);
    bool revisionMatches = false;
    ZC_IF_SOME(value, revision) { revisionMatches = value == fact.evaluationRevision; }
    if (!revisionMatches) return false;
    if (!encodeDefinition(encoder, fact.definition) || !encodeNode(encoder, fact.expression) ||
        !encodeConstValue(encoder, fact.value) || !encodeType(encoder, fact.type)) {
      return false;
    }
    encoder.encodeUint32(fact.sourceOrdinal);
    const auto dependencies = fact.dependencies.entries();
    for (size_t index = 0; index < dependencies.size(); ++index) {
      for (size_t previous = 0; previous < index; ++previous) {
        if (dependencies[previous].key == dependencies[index].key) return false;
      }
    }
    if (!encodeSortedUnique(encoder, dependencies,
                            [&](identity::CanonicalEncoder& item,
                                const ImmutableFactMap<identity::DefId,
                                                       identity::Sha256Digest>::Entry& dependency) {
                              if (!encodeDefinition(item, dependency.key)) return false;
                              item.encodeDigest(dependency.value);
                              return true;
                            })) {
      return false;
    }
    encoder.encodeDigest(fact.evaluationRevision);
    return true;
  }

  bool encodeAggregate(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                       ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.aggregates.entryFor(node)) {
      const auto& fact = entry.value;
      encodeNode(encoder, key);
      const auto& kind = fact.kind.variant();
      if (kind.is<TupleAggregate>()) {
        encoder.encodeUint8(0x01);
      } else if (kind.is<ArrayAggregate>()) {
        encoder.encodeUint8(0x02);
      } else if (kind.is<ObjectAggregate>()) {
        encoder.encodeUint8(0x03);
      } else if (kind.is<NominalAggregate>()) {
        encoder.encodeUint8(0x04);
        if (!encodeDefinition(encoder, kind.get<NominalAggregate>().definition)) return false;
      } else {
        return false;
      }
      if (!encodeType(encoder, fact.resultType)) return false;
      encoder.encodeSequenceSize(fact.elements.size());
      for (const auto& element : fact.elements) {
        if (!encodeNode(encoder, element.sourceNode)) return false;
        if (element.field == zc::none) {
          encoder.encodeNone();
        } else {
          encoder.encodeSome();
          bool fieldEncoded = false;
          ZC_IF_SOME(field, element.field) { fieldEncoded = encodeDefinition(encoder, field); }
          if (!fieldEncoded) return false;
        }
        encoder.encodeUint32(element.index);
        if (!encodeType(encoder, element.sourceType) ||
            !encodeType(encoder, element.destinationType) ||
            !encodeOptionalCoercion(encoder, element.adjustment)) {
          return false;
        }
      }
      fact.sourceSpan.encode(encoder);
      return true;
    }
    return false;
  }

  bool encodePlaceMapFact(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                          ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.places.entryFor(node)) {
      return encodePlace(encoder, key, entry.value);
    }
    return false;
  }

  bool encodeCoercionMapFact(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                             ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.coercions.entryFor(node)) {
      encodeNode(encoder, key);
      return encodeCoercion(encoder, entry.value);
    }
    return false;
  }

  bool encodeCast(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                  ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.casts.entryFor(node)) {
      const auto& fact = entry.value;
      if (!enumInRange(fact.mode, CastMode::Guaranteed, CastMode::ForcedChecked) ||
          !enumInRange(fact.kind, CastKind::IntegerWiden, CastKind::PointerIdentity) ||
          !enumInRange(fact.unsafeRequirement, UnsafeRequirement::None,
                       UnsafeRequirement::RawPointerBoundary)) {
        return false;
      }
      encodeNode(encoder, key);
      encoder.encodeUint8(static_cast<uint8_t>(fact.mode));
      encoder.encodeUint8(static_cast<uint8_t>(fact.kind));
      if (!encodeType(encoder, fact.source) || !encodeType(encoder, fact.target) ||
          !encodeType(encoder, fact.result)) {
        return false;
      }
      if (fact.impl == zc::none) {
        encoder.encodeNone();
      } else {
        encoder.encodeSome();
        bool encoded = false;
        ZC_IF_SOME(value, fact.impl) { encoded = encodeImpl(encoder, value); }
        if (!encoded) return false;
      }
      if (!encodeOptionalWitnesses(encoder, fact.witnesses)) return false;
      encoder.encodeSequenceSize(fact.dynPath.size());
      for (const auto definition : fact.dynPath) {
        if (!encodeDefinition(encoder, definition)) return false;
      }
      encoder.encodeUint8(static_cast<uint8_t>(fact.unsafeRequirement));
      fact.sourceSpan.encode(encoder);
      if (fact.kind == CastKind::ReferenceToRawConst) {
        return encodeOptionalType(encoder, fact.mutableRawIntermediate);
      }
      return fact.mutableRawIntermediate == zc::none;
    }
    return false;
  }

  bool encodeCall(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                  ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.calls.entryFor(node)) {
      encodeNode(encoder, key);
      if (!encodeCallEnvelope(encoder, entry.value.invocation)) return false;
      entry.value.sourceSpan.encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeMember(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                    ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.members.entryFor(node)) {
      const auto& fact = entry.value;
      encodeNode(encoder, key);
      return encodeType(encoder, fact.receiverType) && encodeDefinition(encoder, fact.member) &&
             encodeType(encoder, fact.memberType) &&
             encodeOptionalCoercion(encoder, fact.adjustment);
    }
    return false;
  }

  bool encodeIndex(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                   ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.indexes.entryFor(node)) {
      const auto& fact = entry.value;
      if (!enumInRange(fact.accessMode, IndexAccessMode::Read, IndexAccessMode::MutablePlace)) {
        return false;
      }
      encodeNode(encoder, key);
      if (!encodeType(encoder, fact.collectionType) || !encodeType(encoder, fact.indexType) ||
          !encodeType(encoder, fact.elementType)) {
        return false;
      }
      encoder.encodeUint8(static_cast<uint8_t>(fact.accessMode));
      return encodeType(encoder, fact.accessResultType);
    }
    return false;
  }

  bool encodePatternMapFact(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                            ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.patterns.entryFor(node)) {
      const auto& fact = entry.value;
      encodeNode(encoder, key);
      if (!encodeType(encoder, fact.scrutineeType) ||
          !encodePatternConstructor(encoder, fact.constructor)) {
        return false;
      }
      for (size_t index = 0; index < fact.bindings.size(); ++index) {
        for (size_t previous = 0; previous < index; ++previous) {
          if (fact.bindings[previous].binding == fact.bindings[index].binding) return false;
        }
      }
      if (!encodeSortedUnique(
              encoder, fact.bindings,
              [&](identity::CanonicalEncoder& item, const PatternBindingFact& binding) {
                return encodeDefinition(item, binding.binding) && encodeType(item, binding.type);
              })) {
        return false;
      }
      for (size_t index = 0; index < fact.refinements.size(); ++index) {
        for (size_t previous = 0; previous < index; ++previous) {
          if (fact.refinements[previous].node == fact.refinements[index].node) return false;
        }
      }
      if (!encodeSortedUnique(
              encoder, fact.refinements,
              [&](identity::CanonicalEncoder& item, const PatternRefinementFact& refinement) {
                return encodeNode(item, refinement.node) && encodeType(item, refinement.type);
              })) {
        return false;
      }
      encoder.encodeBool(fact.reachable);
      return encodeOptionalType(encoder, fact.guardMayRaise);
    }
    return false;
  }

  bool encodeMarkerObligation(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                              ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.markerObligations.entryFor(node)) {
      const auto& fact = entry.value;
      if (!enumInRange(fact.polarity, Polarity::Positive, Polarity::Negative)) return false;
      encodeNode(encoder, key);
      if (!encodeType(encoder, fact.subject) || !encodeDefinition(encoder, fact.marker)) {
        return false;
      }
      encoder.encodeUint8(static_cast<uint8_t>(fact.polarity));
      return encodeMarkerEvidence(encoder, fact.evidence);
    }
    return false;
  }

  bool encodeExhaustiveness(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                            ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.exhaustiveness.entryFor(node)) {
      const auto& fact = entry.value;
      if (!enumInRange(fact.domain, ExhaustivenessDomain::Closed,
                       ExhaustivenessDomain::OpenRequiresCatchAll)) {
        return false;
      }
      encodeNode(encoder, key);
      if (!encodeType(encoder, fact.scrutineeType)) return false;
      encoder.encodeUint8(static_cast<uint8_t>(fact.domain));
      if (!encodeSortedUnique(
              encoder, fact.coveredConstructors,
              [&](identity::CanonicalEncoder& item, const PatternConstructor& constructor) {
                return encodePatternConstructor(item, constructor);
              }) ||
          !encodeSortedUnique(
              encoder, fact.missingConstructors,
              [&](identity::CanonicalEncoder& item, const PatternConstructor& constructor) {
                return encodePatternConstructor(item, constructor);
              }) ||
          !encodeSortedUnique(encoder, fact.unreachableArms,
                              [&](identity::CanonicalEncoder& item, ast::NodeId arm) {
                                return encodeNode(item, arm);
                              })) {
        return false;
      }
      return true;
    }
    return false;
  }

  bool encodeUnsafeOperation(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                             ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.unsafeOperations.entryFor(node)) {
      const auto& fact = entry.value;
      if (!enumInRange(fact.operation, UnsafeOperation::RawDereference,
                       UnsafeOperation::PackedFieldAccess)) {
        return false;
      }
      encodeNode(encoder, key);
      encoder.encodeUint8(static_cast<uint8_t>(fact.operation));
      if (fact.enclosingUnsafeNode == zc::none) {
        encoder.encodeNone();
      } else {
        encoder.encodeSome();
        bool encoded = false;
        ZC_IF_SOME(value, fact.enclosingUnsafeNode) { encoded = encodeNode(encoder, value); }
        if (!encoded) return false;
      }
      encoder.encodeBool(fact.acknowledged);
      return true;
    }
    return false;
  }

  bool encodeErrorUnionShape(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                             ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.errorUnionShapes.entryFor(node)) {
      const auto& fact = entry.value;
      if (!enumInRange(fact.origin, ErrorUnionShapeOrigin::RaisingCall,
                       ErrorUnionShapeOrigin::Coercion)) {
        return false;
      }
      encodeNode(encoder, key);
      if (!encodeType(encoder, fact.valueType) || !encodeType(encoder, fact.successType) ||
          !encodeType(encoder, fact.residualType)) {
        return false;
      }
      encoder.encodeUint8(static_cast<uint8_t>(fact.origin));
      fact.sourceSpan.encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeErrorOperator(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                           ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.errorOperators.entryFor(node)) {
      const auto& fact = entry.value;
      if (!enumInRange(fact.kind, ErrorOperatorKind::Propagate, ErrorOperatorKind::ForcedUnwrap)) {
        return false;
      }
      encodeNode(encoder, key);
      encoder.encodeUint8(static_cast<uint8_t>(fact.kind));
      if (!encodeType(encoder, fact.operandType) || !encodeType(encoder, fact.successType) ||
          !encodeType(encoder, fact.residualType) ||
          !encodeOptionalType(encoder, fact.enclosingRaises)) {
        return false;
      }
      fact.sourceSpan.encode(encoder);
      return true;
    }
    return false;
  }

  // RFC 0066 G3 task intrinsic facts. The record is node-keyed, then the entry
  // callee, the i64 argument/handle node, the relevant semantic type, and the
  // source span. All identity handles expand through the authority-backed
  // encoders, so no revision-local slot reaches the byte stream.
  bool encodeTaskSpawn(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                       ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.taskSpawns.entryFor(node)) {
      const auto& fact = entry.value;
      encodeNode(encoder, key);
      if (!encodeDefinition(encoder, fact.entryCallee) || !encodeNode(encoder, fact.argumentNode) ||
          !encodeType(encoder, fact.handleType)) {
        return false;
      }
      fact.sourceSpan.encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeTaskJoin(identity::CanonicalEncoder& encoder, const CheckedNodeKey& key,
                      ast::NodeId node) const {
    ZC_IF_SOME(entry, candidate.taskJoins.entryFor(node)) {
      const auto& fact = entry.value;
      encodeNode(encoder, key);
      if (!encodeNode(encoder, fact.handleNode) || !encodeType(encoder, fact.resultType)) {
        return false;
      }
      fact.sourceSpan.encode(encoder);
      return true;
    }
    return false;
  }

  zc::HashMap<uint32_t, zc::Maybe<const CheckedNodeKey&>> siteKeys;
  const CheckedFactsCandidate& candidate;
  const CheckedFactsVerificationInput& input;
};

}  // namespace

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeConstantDependencyRecord(
    identity::DefId definition, const identity::Sha256Digest& digest,
    const CheckerIdentityAuthority& identities) {
  auto entry = identities.definition(definition);
  if (entry == zc::none) return zc::none;
  identity::CanonicalEncoder encoder;
  ZC_ASSERT_NONNULL(entry).key().encode(encoder);
  encoder.encodeDigest(digest);
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeSubstitution(
    const SubstitutionData& value, const CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  identity::CanonicalEncoder encoder;
  if (!encodeSubstitutionData(encoder, value, identities, semanticTypes)) return zc::none;
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeWitness(
    const WitnessArgumentsData& value, const CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  identity::CanonicalEncoder encoder;
  encoder.encodeSequenceSize(value.entries.size());
  for (const auto& entry : value.entries) {
    if (!encodeSemanticType(encoder, semanticTypes, entry.subject)) return zc::none;
    auto interfaceEntry = identities.definition(entry.interface.interface);
    if (interfaceEntry == zc::none) return zc::none;
    ZC_ASSERT_NONNULL(interfaceEntry).key().encode(encoder);
    encoder.encodeSequenceSize(entry.interface.arguments.size());
    for (const auto argument : entry.interface.arguments) {
      if (!encodeSemanticType(encoder, semanticTypes, argument)) return zc::none;
    }
    auto implementationEntry = identities.implementation(entry.impl);
    if (implementationEntry == zc::none) return zc::none;
    ZC_ASSERT_NONNULL(implementationEntry).key().encode(encoder);
    zc::Vector<zc::Array<uint8_t>> bindingRecords;
    for (size_t index = 0; index < entry.associatedBindings.size(); ++index) {
      for (size_t previous = 0; previous < index; ++previous) {
        if (entry.associatedBindings[previous].associated ==
            entry.associatedBindings[index].associated) {
          return zc::none;
        }
      }
      const auto& binding = entry.associatedBindings[index];
      auto associatedEntry = identities.definition(binding.associated);
      if (associatedEntry == zc::none) return zc::none;
      identity::CanonicalEncoder item;
      ZC_ASSERT_NONNULL(associatedEntry).key().encode(item);
      if (!encodeSemanticType(item, semanticTypes, binding.type)) return zc::none;
      bindingRecords.add(item.finish());
    }
    for (size_t index = 1; index < bindingRecords.size(); ++index) {
      if (!lessBytes(bindingRecords[index - 1].asPtr(), bindingRecords[index].asPtr())) {
        return zc::none;
      }
    }
    encoder.encodeSequenceSize(bindingRecords.size());
    for (const auto& record : bindingRecords) { encodeRaw(encoder, record.asPtr()); }
    // Nested handles name earlier slots of one concrete store, so a standalone
    // leaf record cannot encode them.
    if (!entry.nested.empty()) return zc::none;
    encoder.encodeSequenceSize(0);
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeSubstitution(
    uint32_t recordIndex, const CheckedFactsCandidate& candidate,
    const CheckedFactsVerificationInput& input) {
  return CheckedFactEncoder(candidate, input).substitution(recordIndex);
}

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeWitness(
    uint32_t recordIndex, const CheckedFactsCandidate& candidate,
    const CheckedFactsVerificationInput& input) {
  return CheckedFactEncoder(candidate, input).witness(recordIndex);
}

zc::Maybe<identity::Sha256Digest> CheckedFactsCanonicalCodec::computeConstantEvaluationRevision(
    const ConstantEvaluationFact& fact, const CheckedFactsCandidate& candidate,
    const CheckedFactsVerificationInput& input) {
  return CheckedFactEncoder(candidate, input).constantRevision(fact);
}

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeNodeFact(
    CheckedFactGroup group, ast::NodeId node, const CheckedFactsCandidate& candidate,
    const CheckedFactsVerificationInput& input) {
  return CheckedFactEncoder(candidate, input).nodeFact(group, node);
}

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeDefinitionFact(
    CheckedFactGroup group, identity::DefId definition, const CheckedFactsCandidate& candidate,
    const CheckedFactsVerificationInput& input) {
  return CheckedFactEncoder(candidate, input).definitionFact(group, definition);
}

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeCaptureFact(
    const CaptureKey& key, const CheckedFactsCandidate& candidate,
    const CheckedFactsVerificationInput& input) {
  return CheckedFactEncoder(candidate, input).captureFact(key);
}

bool CheckedFactsCanonicalCodec::recordsMatch(const CheckedFactsCandidate& candidate,
                                              const CheckedFactsVerificationInput& input) {
  CheckedFactEncoder encoder(candidate, input);
  for (uint32_t index = 0; index < candidate.substitutionStore.records().size(); ++index) {
    auto expected = encoder.substitution(index);
    if (expected == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(record, expected) {
      matches = sameBytes(record.asPtr(),
                          candidate.substitutionStore.records()[index].canonicalRecord.asPtr());
    }
    if (!matches) return false;
  }
  for (uint32_t index = 0; index < candidate.witnessStore.records().size(); ++index) {
    auto expected = encoder.witness(index);
    if (expected == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(record, expected) {
      matches = sameBytes(record.asPtr(),
                          candidate.witnessStore.records()[index].canonicalRecord.asPtr());
    }
    if (!matches) return false;
  }

#define ZOM_MATCH_NODE_RECORDS(name, group)                               \
  for (const auto& entry : candidate.name.entries()) {                    \
    auto expected = encoder.nodeFact(CheckedFactGroup::group, entry.key); \
    if (expected == zc::none) return false;                               \
    bool matches = false;                                                 \
    ZC_IF_SOME(record, expected) {                                        \
      matches = sameBytes(record.asPtr(), entry.canonicalRecord.asPtr()); \
    }                                                                     \
    if (!matches) return false;                                           \
  }
  ZOM_MATCH_NODE_RECORDS(nodeTypes, NodeType)
  ZOM_MATCH_NODE_RECORDS(literals, Literal)
  ZOM_MATCH_NODE_RECORDS(aggregates, Aggregate)
  ZOM_MATCH_NODE_RECORDS(places, Place)
  ZOM_MATCH_NODE_RECORDS(coercions, Coercion)
  ZOM_MATCH_NODE_RECORDS(casts, Cast)
  ZOM_MATCH_NODE_RECORDS(calls, Call)
  ZOM_MATCH_NODE_RECORDS(members, Member)
  ZOM_MATCH_NODE_RECORDS(indexes, Index)
  ZOM_MATCH_NODE_RECORDS(patterns, Pattern)
  ZOM_MATCH_NODE_RECORDS(markerObligations, MarkerObligation)
  ZOM_MATCH_NODE_RECORDS(exhaustiveness, Exhaustiveness)
  ZOM_MATCH_NODE_RECORDS(unsafeOperations, UnsafeOperation)
  ZOM_MATCH_NODE_RECORDS(errorUnionShapes, ErrorUnionShape)
  ZOM_MATCH_NODE_RECORDS(errorOperators, ErrorOperator)
  ZOM_MATCH_NODE_RECORDS(taskSpawns, Spawn)
  ZOM_MATCH_NODE_RECORDS(taskJoins, Join)
#undef ZOM_MATCH_NODE_RECORDS

#define ZOM_MATCH_DEFINITION_RECORDS(name, group)                               \
  for (const auto& entry : candidate.name.entries()) {                          \
    auto expected = encoder.definitionFact(CheckedFactGroup::group, entry.key); \
    if (expected == zc::none) return false;                                     \
    bool matches = false;                                                       \
    ZC_IF_SOME(record, expected) {                                              \
      matches = sameBytes(record.asPtr(), entry.canonicalRecord.asPtr());       \
    }                                                                           \
    if (!matches) return false;                                                 \
  }
  ZOM_MATCH_DEFINITION_RECORDS(definitionTypes, DefinitionType)
  ZOM_MATCH_DEFINITION_RECORDS(constants, Constant)
#undef ZOM_MATCH_DEFINITION_RECORDS

  for (const auto& entry : candidate.captures.entries()) {
    auto expected = encoder.captureFact(entry.key);
    if (expected == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(record, expected) {
      matches = sameBytes(record.asPtr(), entry.canonicalRecord.asPtr());
    }
    if (!matches) return false;
  }
  return true;
}

bool CheckedFactsCanonicalCodec::writeCanonicalRecords(CheckedFactsCandidate& candidate,
                                                       const CheckedFactsVerificationInput& input) {
  CheckedFactEncoder encoder(candidate, input);
  for (uint32_t index = 0; index < candidate.substitutionStore.impl->records.size(); ++index) {
    auto encoded = encoder.substitution(index);
    if (encoded == zc::none) return false;
    ZC_IF_SOME(record, encoded) {
      candidate.substitutionStore.impl->records[index].canonicalRecord = zc::mv(record);
    }
  }
  for (uint32_t index = 0; index < candidate.witnessStore.impl->records.size(); ++index) {
    auto encoded = encoder.witness(index);
    if (encoded == zc::none) return false;
    ZC_IF_SOME(record, encoded) {
      candidate.witnessStore.impl->records[index].canonicalRecord = zc::mv(record);
    }
  }

#define ZOM_WRITE_NODE_RECORDS(name, group)                                 \
  for (auto& entry : candidate.name.values) {                               \
    auto encoded = encoder.nodeFact(CheckedFactGroup::group, entry.key);    \
    if (encoded == zc::none) return false;                                  \
    ZC_IF_SOME(record, encoded) { entry.canonicalRecord = zc::mv(record); } \
  }
  ZOM_WRITE_NODE_RECORDS(nodeTypes, NodeType)
  ZOM_WRITE_NODE_RECORDS(literals, Literal)
  ZOM_WRITE_NODE_RECORDS(aggregates, Aggregate)
  ZOM_WRITE_NODE_RECORDS(places, Place)
  ZOM_WRITE_NODE_RECORDS(coercions, Coercion)
  ZOM_WRITE_NODE_RECORDS(casts, Cast)
  ZOM_WRITE_NODE_RECORDS(calls, Call)
  ZOM_WRITE_NODE_RECORDS(members, Member)
  ZOM_WRITE_NODE_RECORDS(indexes, Index)
  ZOM_WRITE_NODE_RECORDS(patterns, Pattern)
  ZOM_WRITE_NODE_RECORDS(markerObligations, MarkerObligation)
  ZOM_WRITE_NODE_RECORDS(exhaustiveness, Exhaustiveness)
  ZOM_WRITE_NODE_RECORDS(unsafeOperations, UnsafeOperation)
  ZOM_WRITE_NODE_RECORDS(errorUnionShapes, ErrorUnionShape)
  ZOM_WRITE_NODE_RECORDS(errorOperators, ErrorOperator)
  ZOM_WRITE_NODE_RECORDS(taskSpawns, Spawn)
  ZOM_WRITE_NODE_RECORDS(taskJoins, Join)
#undef ZOM_WRITE_NODE_RECORDS

  for (auto& entry : candidate.constants.values) {
    auto revision = encoder.constantRevision(entry.value);
    if (revision == zc::none) return false;
    ZC_IF_SOME(value, revision) { entry.value.evaluationRevision = value; }
  }

#define ZOM_WRITE_DEFINITION_RECORDS(name, group)                              \
  for (auto& entry : candidate.name.values) {                                  \
    auto encoded = encoder.definitionFact(CheckedFactGroup::group, entry.key); \
    if (encoded == zc::none) return false;                                     \
    ZC_IF_SOME(record, encoded) { entry.canonicalRecord = zc::mv(record); }    \
  }
  ZOM_WRITE_DEFINITION_RECORDS(definitionTypes, DefinitionType)
  ZOM_WRITE_DEFINITION_RECORDS(constants, Constant)
#undef ZOM_WRITE_DEFINITION_RECORDS

  for (auto& entry : candidate.captures.values) {
    auto encoded = encoder.captureFact(entry.key);
    if (encoded == zc::none) return false;
    ZC_IF_SOME(record, encoded) { entry.canonicalRecord = zc::mv(record); }
  }

#define ZOM_SORT_RECORDS(name)                                                               \
  basic::stableSort(candidate.name.values.asPtr(), [](const auto& left, const auto& right) { \
    return lessBytes(left.canonicalRecord.asPtr(), right.canonicalRecord.asPtr());           \
  });                                                                                        \
  candidate.name.refreshIndex();
  ZOM_SORT_RECORDS(nodeTypes)
  ZOM_SORT_RECORDS(definitionTypes)
  ZOM_SORT_RECORDS(literals)
  ZOM_SORT_RECORDS(constants)
  ZOM_SORT_RECORDS(aggregates)
  ZOM_SORT_RECORDS(places)
  ZOM_SORT_RECORDS(coercions)
  ZOM_SORT_RECORDS(casts)
  ZOM_SORT_RECORDS(calls)
  ZOM_SORT_RECORDS(members)
  ZOM_SORT_RECORDS(indexes)
  ZOM_SORT_RECORDS(patterns)
  ZOM_SORT_RECORDS(captures)
  ZOM_SORT_RECORDS(markerObligations)
  ZOM_SORT_RECORDS(exhaustiveness)
  ZOM_SORT_RECORDS(unsafeOperations)
  ZOM_SORT_RECORDS(errorUnionShapes)
  ZOM_SORT_RECORDS(errorOperators)
  ZOM_SORT_RECORDS(taskSpawns)
  ZOM_SORT_RECORDS(taskJoins)
#undef ZOM_SORT_RECORDS
  return true;
}

}  // namespace zomlang::compiler::checker::checked
