// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::checker::signature {

using detail::encodeAscii;
using detail::EncodedSignature;
using detail::encodeRaw;
using detail::identityInvariant;
using detail::isKnownEnum;
using detail::isNominalDefinition;
using detail::lessBytes;
using detail::RecordEncodingResult;
using detail::RecordFailure;
using detail::RecordFailureKind;
using detail::sameBytes;

namespace {

bool sameTypeHead(const CanonicalTypeHead& left, const CanonicalTypeHead& right) {
  const auto& leftValue = left.variant();
  const auto& rightValue = right.variant();
  if (leftValue.which() != rightValue.which()) return false;
  if (leftValue.is<BlanketTypeHead>() || leftValue.is<ObjectTypeHead>() ||
      leftValue.is<DynamicArrayTypeHead>() || leftValue.is<SliceTypeHead>() ||
      leftValue.is<FixedArrayTypeHead>()) {
    return true;
  }
  if (leftValue.is<PrimitiveTypeHead>()) {
    return leftValue.get<PrimitiveTypeHead>().primitive ==
           rightValue.get<PrimitiveTypeHead>().primitive;
  }
  if (leftValue.is<TupleTypeHead>()) {
    return leftValue.get<TupleTypeHead>().arity == rightValue.get<TupleTypeHead>().arity;
  }
  if (leftValue.is<FunctionTypeHead>()) {
    const auto& leftFunction = leftValue.get<FunctionTypeHead>();
    const auto& rightFunction = rightValue.get<FunctionTypeHead>();
    return leftFunction.arity == rightFunction.arity &&
           leftFunction.hasRaises == rightFunction.hasRaises;
  }
  if (leftValue.is<NominalTypeHead>()) {
    return leftValue.get<NominalTypeHead>().definition ==
           rightValue.get<NominalTypeHead>().definition;
  }
  if (leftValue.is<UnionTypeHead>()) {
    return leftValue.get<UnionTypeHead>().arity == rightValue.get<UnionTypeHead>().arity;
  }
  if (leftValue.is<IntersectionTypeHead>()) {
    return leftValue.get<IntersectionTypeHead>().arity ==
           rightValue.get<IntersectionTypeHead>().arity;
  }
  if (leftValue.is<ReferenceTypeHead>()) {
    return leftValue.get<ReferenceTypeHead>().mutability ==
           rightValue.get<ReferenceTypeHead>().mutability;
  }
  if (leftValue.is<RawPointerTypeHead>()) {
    return leftValue.get<RawPointerTypeHead>().mutability ==
           rightValue.get<RawPointerTypeHead>().mutability;
  }
  return leftValue.get<ExistentialTypeHead>().interface ==
         rightValue.get<ExistentialTypeHead>().interface;
}

bool isCallableDefinition(identity::DefinitionKind kind) {
  switch (kind) {
    case identity::DefinitionKind::Function:
    case identity::DefinitionKind::Method:
    case identity::DefinitionKind::Constructor:
    case identity::DefinitionKind::Destructor:
    // RFC 0058: a closure publishes a CallableSignature on the
    // closure-definition rail.
    case identity::DefinitionKind::Closure:
      return true;
    default:
      return false;
  }
}

bool isValueDefinition(identity::DefinitionKind kind) {
  switch (kind) {
    case identity::DefinitionKind::Field:
    case identity::DefinitionKind::Constant:
    case identity::DefinitionKind::Static:
      return true;
    default:
      return false;
  }
}

bool payloadMatchesDefinition(const SemanticSignature& signature) {
  const auto& payload = signature.payload.variant();
  if (payload.is<CallableSignature>()) return isCallableDefinition(signature.definitionKind);
  if (payload.is<NominalSignature>()) return isNominalDefinition(signature.definitionKind);
  if (payload.is<InterfaceSignature>()) {
    return signature.definitionKind == identity::DefinitionKind::Interface;
  }
  if (payload.is<TypeAliasSignature>()) {
    return signature.definitionKind == identity::DefinitionKind::TypeAlias;
  }
  if (payload.is<AssociatedTypeSignature>()) {
    return signature.definitionKind == identity::DefinitionKind::AssociatedType;
  }
  if (payload.is<ValueSignature>()) return isValueDefinition(signature.definitionKind);
  if (payload.is<EnumVariantSignature>()) {
    return signature.definitionKind == identity::DefinitionKind::EnumVariant;
  }
  return false;
}

}  // namespace

SignatureFactsCanonicalEncoder::SignatureFactsCanonicalEncoder(
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes,
    const identity::ModuleKey& moduleKey, const identity::SourceFileKey& sourceKey)
    : identities(identities),
      semanticTypes(semanticTypes),
      moduleKey(moduleKey),
      sourceKey(sourceKey) {}

SignatureFactsCanonicalEncoder::SignatureFactsCanonicalEncoder(
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes,
    const identity::ModuleKey& moduleKey)
    : identities(identities), semanticTypes(semanticTypes), moduleKey(moduleKey) {}

SignatureFactsCanonicalEncoder::SignatureFactsCanonicalEncoder(
    const CheckerIdentityAuthority& identities, const identity::ModuleKey& moduleKey,
    const identity::SourceFileKey& sourceKey)
    : identities(identities), moduleKey(moduleKey), sourceKey(sourceKey) {}

RecordEncodingResult SignatureFactsCanonicalEncoder::encodeCanonicalConstValue(
    const CanonicalConstValue& value, uint32_t ordinal) {
  identity::CanonicalEncoder encoder;
  if (!encodeConst(encoder, value, ordinal)) { return failedRecord(ordinal); }
  return EncodedSignature{encoder.finish()};
}

RecordEncodingResult SignatureFactsCanonicalEncoder::encode(const SemanticSignature& signature,
                                                            uint32_t ordinal) {
  if (!payloadMatchesDefinition(signature) || !spanBelongsToSource(signature.declarationSpan)) {
    return RecordFailure{RecordFailureKind::InvalidFact, ordinal};
  }
  auto definitionRecord = lookupDefinitionRecord(signature.definition);
  if (definitionRecord == zc::none) {
    return RecordFailure{RecordFailureKind::CanonicalCodec, ordinal};
  }
  bool localDefinition = false;
  ZC_IF_SOME(value, definitionRecord) {
    const auto left = value.module().encode();
    const auto right = moduleKey.encode();
    localDefinition = sameBytes(left.asPtr(), right.asPtr());
  }
  if (!localDefinition) { return RecordFailure{RecordFailureKind::InvalidFact, ordinal}; }

  identity::CanonicalEncoder encoder;
  if (!encodeDefinition(encoder, signature.definition, ordinal) ||
      !encodeDefinitionKind(encoder, signature.definitionKind) ||
      !encodeScope(encoder, signature.scope, ordinal) ||
      !encodeModifiers(encoder, signature.modifiers.asPtr()) ||
      !encodeAttributes(encoder, signature.attributes.asPtr(), ordinal) ||
      !encodePayload(encoder, signature.payload, signature.definition, signature.definitionKind,
                     ordinal) ||
      !encodeSpan(encoder, signature.declarationSpan)) {
    if (identityFailure != zc::none) {
      ZC_IF_SOME(value, identityFailure) { return zc::mv(value); }
    }
    return RecordFailure{
        invalidFact ? RecordFailureKind::InvalidFact : RecordFailureKind::CanonicalCodec, ordinal};
  }
  return EncodedSignature{encoder.finish()};
}

RecordEncodingResult SignatureFactsCanonicalEncoder::encode(const ImplHead& head,
                                                            uint32_t ordinal) {
  identity::CanonicalEncoder encoder;
  constexpr zc::StringPtr patternDomain = "zom.impl-pattern\0"_zcc;
  auto patternHead = SignatureFactsCanonicalCodec::implPatternHead(head.pattern);
  if (semanticTypes == zc::none) { return RecordFailure{RecordFailureKind::InvalidFact, ordinal}; }
  auto semanticHead = SignatureFactsCanonicalCodec::canonicalTypeHead(
      head.selfType, ZC_ASSERT_NONNULL(semanticTypes));
  if (!spanBelongsToSource(head.declarationSpan) || !encodeImpl(encoder, head.impl, ordinal) ||
      !SignatureFactsCanonicalCodec::implPatternIsPublishable(head.pattern,
                                                              head.genericParameters.size()) ||
      head.pattern.bytes().size() <= patternDomain.size() || patternHead == zc::none ||
      semanticHead == zc::none) {
    return RecordFailure{RecordFailureKind::InvalidFact, ordinal};
  }
  ZC_IF_SOME(value, patternHead) {
    if (!sameTypeHead(value, head.head)) {
      return RecordFailure{RecordFailureKind::InvalidFact, ordinal};
    }
  }
  ZC_IF_SOME(value, semanticHead) {
    if (!sameTypeHead(value, head.head)) {
      return RecordFailure{RecordFailureKind::InvalidFact, ordinal};
    }
  }
  if (!SignatureFactsCanonicalCodec::implPatternKeyIsCanonical(head.pattern, identities)) {
    return RecordFailure{RecordFailureKind::CanonicalCodec, ordinal};
  }
  for (size_t index = 0; index < patternDomain.size(); ++index) {
    if (head.pattern.bytes()[index] != static_cast<uint8_t>(patternDomain[index])) {
      return RecordFailure{RecordFailureKind::CanonicalCodec, ordinal};
    }
  }
  encoder.encodeByteString(head.pattern.bytes());
  if (!encodeType(encoder, head.selfType, ordinal) ||
      !encodeTypeHead(encoder, head.head, ordinal)) {
    return failedRecord(ordinal);
  }
  encoder.encodeSequenceSize(head.genericParameters.size());
  for (size_t index = 0; index < head.genericParameters.size(); ++index) {
    for (size_t previous = 0; previous < index; ++previous) {
      if (head.genericParameters[previous] == head.genericParameters[index]) {
        return RecordFailure{RecordFailureKind::InvalidFact, ordinal};
      }
    }
    if (!encodeImplGenericParameterKey(encoder, head.genericParameters[index], head.impl,
                                       static_cast<uint32_t>(index))) {
      return failedRecord(ordinal);
    }
  }
  if (!encodeSorted(encoder, head.whereConstraints.asPtr(),
                    [&](identity::CanonicalEncoder& item, const CanonicalConstraint& constraint) {
                      return encodeConstraint(item, constraint, ordinal);
                    }) ||
      !isKnownEnum(head.safety, ImplSafety::Safe, ImplSafety::UnsafeAssertion)) {
    return failedRecord(ordinal);
  }
  encoder.encodeUint8(static_cast<uint8_t>(head.safety));
  if (!encodeSorted(
          encoder, head.associatedBindings.asPtr(),
          [&](identity::CanonicalEncoder& item, const AssociatedTypeBindingData& binding) {
            return encodeDefinition(item, binding.associated, ordinal) &&
                   encodeType(item, binding.type, ordinal);
          }) ||
      !encodeSpan(encoder, head.declarationSpan)) {
    return failedRecord(ordinal);
  }
  return EncodedSignature{encoder.finish()};
}

RecordEncodingResult SignatureFactsCanonicalEncoder::encode(const MarkerFact& fact,
                                                            uint32_t ordinal) {
  identity::CanonicalEncoder encoder;
  if (!encodeMarkerKey(encoder, fact.key, ordinal) ||
      !isKnownEnum(fact.polarity, Polarity::Positive, Polarity::Negative)) {
    return failedRecord(ordinal);
  }
  encoder.encodeUint8(static_cast<uint8_t>(fact.polarity));
  const auto& evidence = fact.evidence.variant();
  if (evidence.is<ExplicitMarkerEvidence>()) {
    encoder.encodeUint8(0x01);
    if (!encodeImpl(encoder, evidence.get<ExplicitMarkerEvidence>().impl, ordinal)) {
      return failedRecord(ordinal);
    }
  } else if (evidence.is<StructuralMarkerEvidence>()) {
    encoder.encodeUint8(0x02);
    if (!encodeSorted(
            encoder, evidence.get<StructuralMarkerEvidence>().components.asPtr(),
            [&](identity::CanonicalEncoder& item, const MarkerComponentEvidence& component) {
              return encodeMarkerComponent(item, component, ordinal);
            })) {
      return failedRecord(ordinal);
    }
  } else {
    const auto primitive = evidence.get<BuiltinMarkerEvidence>().primitive;
    if (!isKnownEnum(primitive, PrimitiveKind::I8, PrimitiveKind::Null)) {
      return RecordFailure{RecordFailureKind::CanonicalCodec, ordinal};
    }
    encoder.encodeUint8(0x03);
    encoder.encodeUint8(static_cast<uint8_t>(primitive));
  }
  if (fact.declarationSpan == zc::none) {
    encoder.encodeNone();
  } else {
    encoder.encodeSome();
    ZC_IF_SOME(span, fact.declarationSpan) {
      if (!encodeSpan(encoder, span)) { return failedRecord(ordinal); }
    }
  }
  return EncodedSignature{encoder.finish()};
}

RecordEncodingResult SignatureFactsCanonicalEncoder::encodeCanonicalConstraint(
    const CanonicalConstraint& constraint, uint32_t ordinal) {
  identity::CanonicalEncoder encoder;
  if (!encodeConstraint(encoder, constraint, ordinal)) { return failedRecord(ordinal); }
  return EncodedSignature{encoder.finish()};
}

RecordEncodingResult SignatureFactsCanonicalEncoder::encodeInterfaceInstantiation(
    const InterfaceInstantiation& interface, uint32_t ordinal) {
  identity::CanonicalEncoder encoder;
  if (!encodeInterface(encoder, interface, ordinal)) { return failedRecord(ordinal); }
  return EncodedSignature{encoder.finish()};
}

RecordEncodingResult SignatureFactsCanonicalEncoder::failedRecord(uint32_t ordinal) {
  if (identityFailure != zc::none) {
    ZC_IF_SOME(value, identityFailure) { return zc::mv(value); }
  }
  return RecordFailure{
      invalidFact ? RecordFailureKind::InvalidFact : RecordFailureKind::CanonicalCodec, ordinal};
}

bool SignatureFactsCanonicalEncoder::encodeImpl(identity::CanonicalEncoder& encoder,
                                                identity::ImplId implementation, uint32_t ordinal) {
  ZC_IF_SOME(entry, identities.implementation(implementation)) {
    entry.key().encode(encoder);
    return true;
  }
  return false;
}

bool SignatureFactsCanonicalEncoder::encodeMarkerKey(identity::CanonicalEncoder& encoder,
                                                     const MarkerFactKey& key, uint32_t ordinal) {
  return encodeDefinition(encoder, key.marker, ordinal) &&
         encodeType(encoder, key.subject, ordinal);
}

bool SignatureFactsCanonicalEncoder::encodeConstraint(identity::CanonicalEncoder& encoder,
                                                      const CanonicalConstraint& constraint,
                                                      uint32_t ordinal) {
  const auto& value = constraint.variant();
  if (value.is<ImplementsConstraint>()) {
    const auto& implements = value.get<ImplementsConstraint>();
    encoder.encodeUint8(0x01);
    return encodeType(encoder, implements.subject, ordinal) &&
           encodeInterface(encoder, implements.interface, ordinal);
  }
  if (value.is<MarkerConstraint>()) {
    const auto& marker = value.get<MarkerConstraint>();
    if (!isKnownEnum(marker.polarity, Polarity::Positive, Polarity::Negative)) return false;
    encoder.encodeUint8(0x02);
    if (!encodeType(encoder, marker.subject, ordinal) ||
        !encodeDefinition(encoder, marker.marker, ordinal)) {
      return false;
    }
    encoder.encodeUint8(static_cast<uint8_t>(marker.polarity));
    return true;
  }
  const auto& projection = value.get<ProjectionEqualsConstraint>();
  encoder.encodeUint8(0x03);
  return encodeType(encoder, projection.projection.subject, ordinal) &&
         encodeInterface(encoder, projection.projection.interface, ordinal) &&
         encodeDefinition(encoder, projection.projection.associated, ordinal) &&
         encodeType(encoder, projection.type, ordinal);
}

bool SignatureFactsCanonicalEncoder::encodeTypeHead(identity::CanonicalEncoder& encoder,
                                                    const CanonicalTypeHead& head,
                                                    uint32_t ordinal) {
  const auto& value = head.variant();
  if (value.is<BlanketTypeHead>()) {
    encoder.encodeUint8(0x01);
    return true;
  }
  if (value.is<PrimitiveTypeHead>()) {
    const auto primitive = value.get<PrimitiveTypeHead>().primitive;
    if (!isKnownEnum(primitive, PrimitiveKind::I8, PrimitiveKind::Null)) return false;
    encoder.encodeUint8(0x02);
    encoder.encodeUint8(static_cast<uint8_t>(primitive));
    return true;
  }
  if (value.is<TupleTypeHead>()) {
    encoder.encodeUint8(0x03);
    encoder.encodeUint32(value.get<TupleTypeHead>().arity);
    return true;
  }
  if (value.is<ObjectTypeHead>()) {
    encoder.encodeUint8(0x04);
    return true;
  }
  if (value.is<DynamicArrayTypeHead>()) {
    encoder.encodeUint8(0x05);
    return true;
  }
  if (value.is<SliceTypeHead>()) {
    encoder.encodeUint8(0x06);
    return true;
  }
  if (value.is<FixedArrayTypeHead>()) {
    encoder.encodeUint8(0x07);
    return true;
  }
  if (value.is<FunctionTypeHead>()) {
    const auto function = value.get<FunctionTypeHead>();
    encoder.encodeUint8(0x08);
    encoder.encodeUint32(function.arity);
    encoder.encodeBool(function.hasRaises);
    return true;
  }
  if (value.is<NominalTypeHead>()) {
    encoder.encodeUint8(0x09);
    return encodeDefinition(encoder, value.get<NominalTypeHead>().definition, ordinal);
  }
  if (value.is<UnionTypeHead>()) {
    encoder.encodeUint8(0x0a);
    encoder.encodeUint32(value.get<UnionTypeHead>().arity);
    return true;
  }
  if (value.is<IntersectionTypeHead>()) {
    encoder.encodeUint8(0x0b);
    encoder.encodeUint32(value.get<IntersectionTypeHead>().arity);
    return true;
  }
  if (value.is<ReferenceTypeHead>()) {
    const auto mutability = value.get<ReferenceTypeHead>().mutability;
    if (!isKnownEnum(mutability, Mutability::Const, Mutability::Mutable)) return false;
    encoder.encodeUint8(0x0c);
    encoder.encodeUint8(static_cast<uint8_t>(mutability));
    return true;
  }
  if (value.is<RawPointerTypeHead>()) {
    const auto mutability = value.get<RawPointerTypeHead>().mutability;
    if (!isKnownEnum(mutability, Mutability::Const, Mutability::Mutable)) return false;
    encoder.encodeUint8(0x0d);
    encoder.encodeUint8(static_cast<uint8_t>(mutability));
    return true;
  }
  encoder.encodeUint8(0x0e);
  return encodeDefinition(encoder, value.get<ExistentialTypeHead>().interface, ordinal);
}

bool SignatureFactsCanonicalEncoder::encodeMarkerComponentStep(identity::CanonicalEncoder& encoder,
                                                               const MarkerComponentStep& step,
                                                               uint32_t ordinal) {
  const auto& value = step.variant();
  if (value.is<TupleElementStep>()) {
    encoder.encodeUint8(0x01);
    encoder.encodeUint32(value.get<TupleElementStep>().index);
    return true;
  }
  if (value.is<ObjectFieldStep>()) {
    encoder.encodeUint8(0x02);
    value.get<ObjectFieldStep>().name.encode(encoder);
    return true;
  }
  if (value.is<ArrayElementStep>()) {
    encoder.encodeUint8(0x03);
    return true;
  }
  if (value.is<NominalFieldStep>()) {
    encoder.encodeUint8(0x04);
    return encodeDefinition(encoder, value.get<NominalFieldStep>().field, ordinal);
  }
  if (value.is<ReferenceReferentStep>()) {
    encoder.encodeUint8(0x05);
    return true;
  }
  if (value.is<EnumVariantPayloadStep>()) {
    encoder.encodeUint8(0x06);
    const auto& payload = value.get<EnumVariantPayloadStep>();
    if (!encodeDefinition(encoder, payload.variant, ordinal)) return false;
    encoder.encodeUint32(payload.index);
    return true;
  }
  encoder.encodeUint8(0x07);
  encoder.encodeUint32(value.get<UnionAlternativeStep>().index);
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeMarkerComponent(identity::CanonicalEncoder& encoder,
                                                           const MarkerComponentEvidence& component,
                                                           uint32_t ordinal) {
  if (component.path.size() == 0) return false;
  encoder.encodeSequenceSize(component.path.size());
  for (const auto& step : component.path) {
    if (!encodeMarkerComponentStep(encoder, step, ordinal)) return false;
  }
  return encodeType(encoder, component.componentType, ordinal) &&
         encodeMarkerKey(encoder, component.supportingFact, ordinal);
}

bool SignatureFactsCanonicalEncoder::encodeDefinition(identity::CanonicalEncoder& encoder,
                                                      identity::DefId definition,
                                                      uint32_t ordinal) {
  ZC_IF_SOME(entry, identities.definition(definition)) {
    entry.key().encode(encoder);
    return true;
  }
  return false;
}

bool SignatureFactsCanonicalEncoder::encodeType(identity::CanonicalEncoder& encoder,
                                                identity::SemanticTypeId type, uint32_t) {
  if (semanticTypes == zc::none) { return false; }
  auto result = ZC_ASSERT_NONNULL(semanticTypes).get(type);
  if (result.is<identity::IdentityInvariant>()) {
    identityFailure = result.get<identity::IdentityInvariant>().clone();
    return false;
  }
  const auto bytes = result.get<type::SemanticTypeLookup>().key().bytes();
  constexpr zc::StringPtr domain = "zom.semantic-type-key\0"_zcc;
  if (bytes.size() <= domain.size()) { return false; }
  for (size_t index = 0; index < domain.size(); ++index) {
    if (bytes[index] != static_cast<uint8_t>(domain[index])) { return false; }
  }
  encodeRaw(encoder, bytes.slice(domain.size(), bytes.size()));
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeSpan(identity::CanonicalEncoder& encoder,
                                                const identity::SourceSpan& span) {
  if (!spanBelongsToSource(span)) {
    invalidFact = true;
    return false;
  }
  span.encode(encoder);
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeDefinitionKind(identity::CanonicalEncoder& encoder,
                                                          identity::DefinitionKind kind) {
  if (!identity::isDefinitionKindValue(kind)) { return false; }
  encoder.encodeUint8(static_cast<uint8_t>(kind));
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeScope(identity::CanonicalEncoder& encoder,
                                                 const SignatureScope& scope, uint32_t ordinal) {
  const auto& value = scope.variant();
  if (value.is<ModuleDefinitionSignatureScope>()) {
    encoder.encodeUint8(0x01);
    return true;
  }
  if (value.is<MemberSignatureScope>()) {
    const auto& member = value.get<MemberSignatureScope>();
    if (!isKnownEnum(member.visibility, MemberVisibility::Public, MemberVisibility::Private)) {
      return false;
    }
    encoder.encodeUint8(0x02);
    return encodeDefinition(encoder, member.owner, ordinal) &&
           (encoder.encodeUint8(static_cast<uint8_t>(member.visibility)), true);
  }
  encoder.encodeUint8(0x03);
  return encodeDefinition(encoder, value.get<EnclosedSignatureScope>().owner, ordinal);
}

bool SignatureFactsCanonicalEncoder::encodeModifiers(
    identity::CanonicalEncoder& encoder, zc::ArrayPtr<const SignatureModifier> modifiers) {
  encoder.encodeSequenceSize(modifiers.size());
  uint8_t previous = 0;
  for (const auto modifier : modifiers) {
    const auto tag = static_cast<uint8_t>(modifier);
    if (tag <= previous ||
        !isKnownEnum(modifier, SignatureModifier::Static, SignatureModifier::Abstract)) {
      return false;
    }
    previous = tag;
    encoder.encodeUint8(tag);
  }
  return true;
}

template <typename T, typename Encode>
bool SignatureFactsCanonicalEncoder::encodeSorted(identity::CanonicalEncoder& encoder,
                                                  zc::ArrayPtr<const T> values,
                                                  Encode encodeValue) {
  zc::Vector<zc::Array<uint8_t>> encoded(values.size());
  for (const auto& value : values) {
    identity::CanonicalEncoder item;
    if (!encodeValue(item, value)) { return false; }
    encoded.add(item.finish());
  }
  for (size_t index = 1; index < encoded.size(); ++index) {
    if (!lessBytes(encoded[index - 1].asPtr(), encoded[index].asPtr())) { return false; }
  }
  encoder.encodeSequenceSize(encoded.size());
  for (const auto& item : encoded) { encodeRaw(encoder, item.asPtr()); }
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeAttributes(
    identity::CanonicalEncoder& encoder, zc::ArrayPtr<const NormalizedAttributeFact> attributes,
    uint32_t ordinal) {
  return encodeSorted(
      encoder, attributes,
      [&](identity::CanonicalEncoder& item, const NormalizedAttributeFact& attribute) {
        if (attribute.attribute != NormalizedAttribute::MoveReceiver) { return false; }
        if (!spanBelongsToSource(attribute.sourceSpan)) {
          invalidFact = true;
          return false;
        }
        return encodeDefinition(item, attribute.target, ordinal) &&
               (item.encodeUint8(static_cast<uint8_t>(attribute.attribute)),
                attribute.sourceSpan.encode(item), true);
      });
}

bool SignatureFactsCanonicalEncoder::encodeInterface(identity::CanonicalEncoder& encoder,
                                                     const InterfaceInstantiation& interface,
                                                     uint32_t ordinal) {
  if (!encodeDefinition(encoder, interface.interface, ordinal)) { return false; }
  encoder.encodeSequenceSize(interface.arguments.size());
  for (const auto argument : interface.arguments) {
    if (!encodeType(encoder, argument, ordinal)) return false;
  }
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeGenericParameterKey(
    identity::CanonicalEncoder& encoder, const identity::GenericParameterKey& key,
    identity::DefId owner, uint32_t index) {
  auto ownerKey = lookupDefinitionKey(owner);
  auto parameter = identities.genericParameter(key);
  if (ownerKey == zc::none || parameter == zc::none) return false;
  ZC_IF_SOME(value, parameter) {
    if (value.record().kind() != identity::GenericParameterKind::Type ||
        value.record().ordinal() != index) {
      return false;
    }
    ZC_IF_SOME(expected, ownerKey) {
      ZC_IF_SOME(actual, value.record().owner().definitionKey()) {
        if (actual != expected) return false;
        key.encode(encoder);
        return true;
      }
    }
  }
  return false;
}

bool SignatureFactsCanonicalEncoder::encodeImplGenericParameterKey(
    identity::CanonicalEncoder& encoder, const identity::GenericParameterKey& key,
    identity::ImplId owner, uint32_t index) {
  auto ownerKey = lookupImplementationKey(owner);
  auto parameter = identities.genericParameter(key);
  if (ownerKey == zc::none || parameter == zc::none) return false;
  ZC_IF_SOME(value, parameter) {
    if (value.record().kind() != identity::GenericParameterKind::Type ||
        value.record().ordinal() != index) {
      return false;
    }
    ZC_IF_SOME(expected, ownerKey) {
      ZC_IF_SOME(actual, value.record().owner().implKey()) {
        if (actual != expected) return false;
        key.encode(encoder);
        return true;
      }
    }
  }
  return false;
}

bool SignatureFactsCanonicalEncoder::encodeCallableParameterKey(
    identity::CanonicalEncoder& encoder, const identity::CallableParameterKey& key,
    identity::DefId owner, identity::CallableParameterPositionKind positionKind,
    const zc::Maybe<uint32_t>& positionOrdinal, bool requireExactOrdinal) {
  auto ownerKey = lookupDefinitionKey(owner);
  if (ownerKey == zc::none) return false;
  // RFC 0057 slice 1b: a closure is not a skeleton definition, so its
  // ordinary parameters have no materialized callable-parameter inventory
  // record. Their keys are synthesized content-addressed from the closure
  // DefinitionKey at each ordinary position; re-derive the expected key and
  // compare rather than resolving the inventory. Receivers stay impossible
  // for closures (the header match above already rejects them).
  bool ownerIsClosure = false;
  {
    auto ownerEntry = identities.definition(owner);
    ZC_IF_SOME(entry, ownerEntry) {
      ownerIsClosure = entry.record().kind() == identity::DefinitionKind::Closure;
    }
  }
  if (ownerIsClosure) {
    if (positionKind != identity::CallableParameterPositionKind::Ordinary ||
        positionOrdinal == zc::none) {
      return false;
    }
    uint32_t positionOrdinalValue = 0;
    ZC_IF_SOME(value, positionOrdinal) { positionOrdinalValue = value; }
    auto expectedRecord = identity::CallableParameterIdentityRecord::from(
        ZC_ASSERT_NONNULL(ownerKey).clone(),
        identity::CallableParameterPosition::ordinary(positionOrdinalValue));
    identity::CallableParameterKey expectedKey =
        identity::CallableParameterKey::compute(expectedRecord);
    if (key != expectedKey) { return false; }
    key.encode(encoder);
    return true;
  }
  auto parameter = identities.callableParameter(key);
  if (parameter == zc::none) return false;
  ZC_IF_SOME(value, parameter) {
    if (value.record().position().kind() != positionKind) { return false; }
    ZC_IF_SOME(expected, ownerKey) {
      if (value.record().owner() != expected) return false;
    }
    if (requireExactOrdinal && value.record().position().ordinal() != positionOrdinal) {
      return false;
    }
    key.encode(encoder);
    return true;
  }
  return false;
}

bool SignatureFactsCanonicalEncoder::callableHeaderMatches(
    identity::DefId definition, const CallableSignature& signature) const {
  {
    // RFC 0058: a closure is interned in the later owner-body phase, so it has
    // no skeleton identity-admission entry and therefore no overload-header
    // authority. The admitted shape is header-less: no generics and no
    // receiver. RFC 0058 B0/B1/B2 closures publish zero user parameters
    // (their environment is synthetic HIR-only); RFC 0057 slice 1b closures
    // publish one or more ordinary scalar value parameters whose keys are
    // synthesized from the closure key, so any ordinary parameter count is
    // accepted here (each key is re-derived during parameter encoding).
    auto closureEntry = identities.definition(definition);
    bool isClosure = false;
    ZC_IF_SOME(entry, closureEntry) {
      isClosure = entry.record().kind() == identity::DefinitionKind::Closure;
    }
    if (isClosure) {
      return signature.genericParameters.size() == 0 && signature.receiver == zc::none;
    }
  }
  auto definitionAuthority = identities.definitionAuthority(definition);
  if (definitionAuthority == zc::none) { return false; }
  ZC_IF_SOME(authority, definitionAuthority) {
    if (!authority.verify()) { return false; }
    auto overload = authority.overloadHeaderAuthority();
    if (overload == zc::none) {
      // Destructors do not carry an overload header in the binder. Verify the
      // canonical destructor shape directly: no generics, no receiver, and no
      // ordinary parameters.
      auto entry = identities.definition(definition);
      if (entry == zc::none) { return false; }
      ZC_IF_SOME(value, entry) {
        if (value.record().kind() != identity::DefinitionKind::Destructor) { return false; }
      }
      return signature.genericParameters.size() == 0 && signature.receiver == zc::none &&
             signature.parameters.size() == 0;
    }
    ZC_IF_SOME(overloadValue, overload) {
      const auto& header = overloadValue.header();
      if (header.genericParameters().size() != signature.genericParameters.size() ||
          header.parameters().size() != signature.parameters.size() ||
          (header.receiver() == zc::none) != (signature.receiver == zc::none)) {
        return false;
      }
      for (size_t index = 0; index < signature.genericParameters.size(); ++index) {
        if ((header.genericParameters()[index].defaultType() == zc::none) !=
            (signature.genericParameters[index].defaultType == zc::none)) {
          return false;
        }
      }
      ZC_IF_SOME(expectedReceiver, header.receiver()) {
        ZC_IF_SOME(receiver, signature.receiver) {
          switch (expectedReceiver) {
            case identity::ReceiverShape::Shared:
              if (receiver.mode != ReceiverMode::Shared) return false;
              break;
            case identity::ReceiverShape::Mutable:
              if (receiver.mode != ReceiverMode::Mutable) return false;
              break;
            case identity::ReceiverShape::Move:
              if (receiver.mode != ReceiverMode::Move) return false;
              break;
          }
        }
      }
      for (size_t index = 0; index < signature.parameters.size(); ++index) {
        if (header.parameters()[index].label() != signature.parameters[index].label.text() ||
            header.parameters()[index].hasDefault() != signature.parameters[index].hasDefault) {
          return false;
        }
      }
      return true;
    }
  }
  return false;
}

bool SignatureFactsCanonicalEncoder::encodeGenericParameter(
    identity::CanonicalEncoder& encoder, const GenericParameterSignature& parameter,
    identity::DefId owner, uint32_t ordinal) {
  if (!encodeGenericParameterKey(encoder, parameter.parameter, owner, parameter.index)) {
    return false;
  }
  encoder.encodeUint32(parameter.index);
  if (!encodeSorted(encoder, parameter.bounds.asPtr(),
                    [&](identity::CanonicalEncoder& item, const InterfaceInstantiation& interface) {
                      return encodeInterface(item, interface, ordinal);
                    }) ||
      !encodeSorted(encoder, parameter.markerBounds.asPtr(),
                    [&](identity::CanonicalEncoder& item, identity::DefId marker) {
                      return encodeDefinition(item, marker, ordinal);
                    })) {
    return false;
  }
  if (parameter.defaultType == zc::none) {
    encoder.encodeNone();
    return true;
  }
  encoder.encodeSome();
  ZC_IF_SOME(value, parameter.defaultType) { return encodeType(encoder, value, ordinal); }
  return false;
}

bool SignatureFactsCanonicalEncoder::encodeGenericParameters(
    identity::CanonicalEncoder& encoder, zc::ArrayPtr<const GenericParameterSignature> parameters,
    identity::DefId owner, uint32_t ordinal) {
  encoder.encodeSequenceSize(parameters.size());
  for (size_t index = 0; index < parameters.size(); ++index) {
    for (size_t previous = 0; previous < index; ++previous) {
      if (parameters[previous].parameter == parameters[index].parameter) return false;
    }
    if (parameters[index].index != index ||
        !encodeGenericParameter(encoder, parameters[index], owner, ordinal)) {
      return false;
    }
  }
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeTypeSequence(
    identity::CanonicalEncoder& encoder, zc::ArrayPtr<const identity::SemanticTypeId> values,
    uint32_t ordinal) {
  encoder.encodeSequenceSize(values.size());
  for (const auto value : values) {
    if (!encodeType(encoder, value, ordinal)) return false;
  }
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeOptionalType(
    identity::CanonicalEncoder& encoder, const zc::Maybe<identity::SemanticTypeId>& value,
    uint32_t ordinal) {
  if (value == zc::none) {
    encoder.encodeNone();
    return true;
  }
  encoder.encodeSome();
  ZC_IF_SOME(type, value) { return encodeType(encoder, type, ordinal); }
  return false;
}

template <typename T>
bool SignatureFactsCanonicalEncoder::encodeOptionalEnum(identity::CanonicalEncoder& encoder,
                                                        const zc::Maybe<T>& value, T first,
                                                        T last) {
  if (value == zc::none) {
    encoder.encodeNone();
    return true;
  }
  encoder.encodeSome();
  ZC_IF_SOME(item, value) {
    if (!isKnownEnum(item, first, last)) return false;
    encoder.encodeUint8(static_cast<uint8_t>(item));
    return true;
  }
  return false;
}

bool SignatureFactsCanonicalEncoder::encodeInteger(identity::CanonicalEncoder& encoder,
                                                   const CanonicalInteger& value) {
  if (!isKnownEnum(value.sign, IntegerSign::NonNegative, IntegerSign::Negative)) return false;
  if (value.magnitude.size() == 0 && value.sign == IntegerSign::Negative) return false;
  if (value.magnitude.size() != 0 && value.magnitude[0] == 0) return false;
  encoder.encodeUint8(static_cast<uint8_t>(value.sign));
  encoder.encodeByteString(value.magnitude.asPtr());
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeConst(identity::CanonicalEncoder& encoder,
                                                 const CanonicalConstValue& value,
                                                 uint32_t ordinal) {
  encoder.encodeUint8(static_cast<uint8_t>(value.tag()));
  const auto& variant = value.value;
  if (variant.is<CanonicalConstValue::ConstInteger>()) {
    return encodeInteger(encoder, variant.get<CanonicalConstValue::ConstInteger>().value);
  }
  if (variant.is<CanonicalConstValue::ConstFloat32>()) {
    encoder.encodeUint8(0x01);
    encoder.encodeUint32(variant.get<CanonicalConstValue::ConstFloat32>().bits);
    return true;
  }
  if (variant.is<CanonicalConstValue::ConstFloat64>()) {
    encoder.encodeUint8(0x02);
    encoder.encodeUint64(variant.get<CanonicalConstValue::ConstFloat64>().bits);
    return true;
  }
  if (variant.is<CanonicalConstValue::ConstBool>()) {
    encoder.encodeBool(variant.get<CanonicalConstValue::ConstBool>().value);
    return true;
  }
  if (variant.is<CanonicalConstValue::ConstChar>()) {
    const auto scalar = variant.get<CanonicalConstValue::ConstChar>().scalar;
    if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return false;
    encoder.encodeUint32(scalar);
    return true;
  }
  if (variant.is<CanonicalConstValue::ConstString>()) {
    encoder.encodeByteString(variant.get<CanonicalConstValue::ConstString>().bytes.asPtr());
    return true;
  }
  if (variant.is<CanonicalConstValue::ConstNull>() || variant.is<CanonicalConstValue::ConstUnit>())
    return true;
  if (variant.is<CanonicalConstValue::ConstTuple>()) {
    const auto& values = variant.get<CanonicalConstValue::ConstTuple>().values;
    encoder.encodeSequenceSize(values.size());
    for (const auto& item : values) {
      if (!encodeConst(encoder, item, ordinal)) return false;
    }
    return true;
  }
  if (variant.is<CanonicalConstValue::ConstArray>()) {
    const auto& values = variant.get<CanonicalConstValue::ConstArray>().values;
    encoder.encodeSequenceSize(values.size());
    for (const auto& item : values) {
      if (!encodeConst(encoder, item, ordinal)) return false;
    }
    return true;
  }
  if (variant.is<CanonicalConstValue::ConstObject>()) {
    const auto& fields = variant.get<CanonicalConstValue::ConstObject>().fields;
    zc::Vector<zc::Array<uint8_t>> names(fields.size());
    zc::Vector<zc::Array<uint8_t>> records(fields.size());
    for (const auto& field : fields) {
      identity::CanonicalEncoder nameEncoder;
      field.name.encode(nameEncoder);
      names.add(nameEncoder.finish());
      identity::CanonicalEncoder recordEncoder;
      field.name.encode(recordEncoder);
      if (!encodeConst(recordEncoder, field.value, ordinal)) return false;
      records.add(recordEncoder.finish());
    }
    for (size_t index = 1; index < names.size(); ++index) {
      if (!lessBytes(names[index - 1].asPtr(), names[index].asPtr())) return false;
    }
    encoder.encodeSequenceSize(records.size());
    for (const auto& record : records) { encodeRaw(encoder, record.asPtr()); }
    return true;
  }
  const auto& enumeration = variant.get<CanonicalConstValue::ConstEnum>();
  if (!encodeDefinition(encoder, enumeration.variant, ordinal)) return false;
  encoder.encodeSequenceSize(enumeration.payload.size());
  for (const auto& item : enumeration.payload) {
    if (!encodeConst(encoder, item, ordinal)) return false;
  }
  return true;
}

bool SignatureFactsCanonicalEncoder::encodeObjectSafetyCause(identity::CanonicalEncoder& encoder,
                                                             const ObjectSafetyCause& cause,
                                                             uint32_t ordinal) {
  const auto& value = cause.variant();
  if (value.is<UnsafeSuperinterfaceCause>()) {
    encoder.encodeUint8(0x01);
    return encodeDefinition(encoder, value.get<UnsafeSuperinterfaceCause>().interface, ordinal);
  }
  if (value.is<GenericMethodCause>()) {
    encoder.encodeUint8(0x02);
    return encodeDefinition(encoder, value.get<GenericMethodCause>().method, ordinal);
  }
  if (value.is<ReturnsSelfCause>()) {
    encoder.encodeUint8(0x03);
    return encodeDefinition(encoder, value.get<ReturnsSelfCause>().method, ordinal);
  }
  if (value.is<MovesSelfCause>()) {
    encoder.encodeUint8(0x04);
    return encodeDefinition(encoder, value.get<MovesSelfCause>().method, ordinal);
  }
  if (value.is<StaticMethodCause>()) {
    encoder.encodeUint8(0x05);
    return encodeDefinition(encoder, value.get<StaticMethodCause>().method, ordinal);
  }
  if (value.is<GenericAssociatedTypeCause>()) {
    encoder.encodeUint8(0x06);
    return encodeDefinition(encoder, value.get<GenericAssociatedTypeCause>().associated, ordinal);
  }
  const auto& unsized = value.get<UnsizedParameterCause>();
  encoder.encodeUint8(0x07);
  zc::Maybe<uint32_t> anyOrdinaryOrdinal;
  return encodeDefinition(encoder, unsized.method, ordinal) &&
         encodeCallableParameterKey(encoder, unsized.parameter, unsized.method,
                                    identity::CallableParameterPositionKind::Ordinary,
                                    anyOrdinaryOrdinal, false) &&
         encodeType(encoder, unsized.type, ordinal);
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalEncoder::encodeObjectSafetyCauseBytes(
    const ObjectSafetyCause& cause, uint32_t ordinal) {
  identity::CanonicalEncoder encoder;
  if (!encodeObjectSafetyCause(encoder, cause, ordinal)) { return zc::none; }
  return encoder.finish();
}

bool SignatureFactsCanonicalEncoder::encodePayload(identity::CanonicalEncoder& encoder,
                                                   const SemanticSignaturePayload& payload,
                                                   identity::DefId definition,
                                                   identity::DefinitionKind definitionKind,
                                                   uint32_t ordinal) {
  const auto& value = payload.variant();
  if (value.is<CallableSignature>()) {
    const auto& callable = value.get<CallableSignature>();
    encoder.encodeUint8(0x01);
    if (!callableHeaderMatches(definition, callable)) return false;
    if (!encodeGenericParameters(encoder, callable.genericParameters.asPtr(), definition,
                                 ordinal)) {
      return false;
    }
    if (callable.receiver == zc::none) {
      encoder.encodeNone();
    } else {
      encoder.encodeSome();
      ZC_IF_SOME(receiver, callable.receiver) {
        zc::Maybe<uint32_t> noOrdinal;
        if (!encodeCallableParameterKey(encoder, receiver.parameter, definition,
                                        identity::CallableParameterPositionKind::Receiver,
                                        noOrdinal, true) ||
            !isKnownEnum(receiver.mode, ReceiverMode::Static, ReceiverMode::Move)) {
          return false;
        }
        encoder.encodeUint8(static_cast<uint8_t>(receiver.mode));
      }
    }
    encoder.encodeSequenceSize(callable.parameters.size());
    for (size_t index = 0; index < callable.parameters.size(); ++index) {
      const auto& parameter = callable.parameters[index];
      for (size_t previous = 0; previous < index; ++previous) {
        if (callable.parameters[previous].parameter == parameter.parameter) return false;
      }
      zc::Maybe<uint32_t> parameterOrdinal = static_cast<uint32_t>(index);
      if (!encodeCallableParameterKey(encoder, parameter.parameter, definition,
                                      identity::CallableParameterPositionKind::Ordinary,
                                      parameterOrdinal, true)) {
        return false;
      }
      parameter.label.encode(encoder);
      if (!encodeType(encoder, parameter.type, ordinal) ||
          !isKnownEnum(parameter.mode, ParameterMode::Value, ParameterMode::MutableReference)) {
        return false;
      }
      encoder.encodeUint8(static_cast<uint8_t>(parameter.mode));
      encoder.encodeBool(parameter.hasDefault);
    }
    return encodeType(encoder, callable.success, ordinal) &&
           encodeOptionalType(encoder, callable.raises, ordinal) &&
           encodeOptionalEnum(encoder, callable.abi, ExternAbi::Cdecl, ExternAbi::ZomNative) &&
           encodeOptionalEnum(
               encoder,
               callable.intrinsic.map([](const IntrinsicDeclaration& value) { return value.role; }),
               ast::CoreIntrinsicRole::TaskSpawn, ast::CoreIntrinsicRole::TaskJoin);
  }
  if (value.is<NominalSignature>()) {
    const auto& nominal = value.get<NominalSignature>();
    encoder.encodeUint8(0x02);
    if (!encodeGenericParameters(encoder, nominal.genericParameters.asPtr(), definition, ordinal) ||
        !encodeOptionalType(encoder, nominal.base, ordinal) ||
        !encodeSorted(
            encoder, nominal.interfaces.asPtr(),
            [&](identity::CanonicalEncoder& item, const InterfaceInstantiation& interface) {
              return encodeInterface(item, interface, ordinal);
            })) {
      return false;
    }
    const auto encodeDefinitions = [&](zc::ArrayPtr<const identity::DefId> definitions) {
      return encodeSorted(encoder, definitions,
                          [&](identity::CanonicalEncoder& item, identity::DefId definition) {
                            return encodeDefinition(item, definition, ordinal);
                          });
    };
    return encodeDefinitions(nominal.fields.asPtr()) &&
           encodeDefinitions(nominal.variants.asPtr()) &&
           encodeDefinitions(nominal.members.asPtr());
  }
  if (value.is<InterfaceSignature>()) {
    const auto& interface = value.get<InterfaceSignature>();
    encoder.encodeUint8(0x03);
    if (!encodeGenericParameters(encoder, interface.genericParameters.asPtr(), definition,
                                 ordinal) ||
        !encodeSorted(encoder, interface.parents.asPtr(),
                      [&](identity::CanonicalEncoder& item, const InterfaceInstantiation& parent) {
                        return encodeInterface(item, parent, ordinal);
                      }) ||
        !encodeSorted(encoder, interface.members.asPtr(),
                      [&](identity::CanonicalEncoder& item, identity::DefId member) {
                        return encodeDefinition(item, member, ordinal);
                      }) ||
        !encodeSorted(encoder, interface.associatedTypes.asPtr(),
                      [&](identity::CanonicalEncoder& item, identity::DefId associated) {
                        return encodeDefinition(item, associated, ordinal);
                      })) {
      return false;
    }
    encoder.encodeBool(interface.markerOnly);
    return encodeSorted(encoder, interface.objectSafetyCauses.asPtr(),
                        [&](identity::CanonicalEncoder& item, const ObjectSafetyCause& cause) {
                          return encodeObjectSafetyCause(item, cause, ordinal);
                        });
  }
  if (value.is<TypeAliasSignature>()) {
    const auto& alias = value.get<TypeAliasSignature>();
    encoder.encodeUint8(0x04);
    return encodeGenericParameters(encoder, alias.genericParameters.asPtr(), definition, ordinal) &&
           encodeType(encoder, alias.target, ordinal);
  }
  if (value.is<AssociatedTypeSignature>()) {
    const auto& associated = value.get<AssociatedTypeSignature>();
    encoder.encodeUint8(0x05);
    return encodeGenericParameters(encoder, associated.genericParameters.asPtr(), definition,
                                   ordinal) &&
           encodeSorted(encoder, associated.bounds.asPtr(),
                        [&](identity::CanonicalEncoder& item, const InterfaceInstantiation& bound) {
                          return encodeInterface(item, bound, ordinal);
                        }) &&
           encodeSorted(encoder, associated.markerBounds.asPtr(),
                        [&](identity::CanonicalEncoder& item, identity::DefId marker) {
                          return encodeDefinition(item, marker, ordinal);
                        }) &&
           encodeOptionalType(encoder, associated.defaultType, ordinal);
  }
  if (value.is<ValueSignature>()) {
    const auto& binding = value.get<ValueSignature>();
    if (!isKnownEnum(binding.mutability, Mutability::Const, Mutability::Mutable)) return false;
    if (definitionKind == identity::DefinitionKind::Constant) {
      if (!binding.hasInitializer || binding.mutability != Mutability::Const ||
          binding.constantValue == zc::none || binding.runtimeConstantMirror != zc::none) {
        invalidFact = true;
        return false;
      }
    } else if (definitionKind == identity::DefinitionKind::Static) {
      // Immutable module bindings require a constant value; mutable bindings
      // may carry a constant writable image or leave it absent for a dynamic
      // runtime initializer.
      if (binding.mutability == Mutability::Const &&
          (binding.hasInitializer != (binding.constantValue != zc::none) ||
           binding.runtimeConstantMirror != zc::none)) {
        invalidFact = true;
        return false;
      }
      // A runtime constant mirror belongs only to a dynamic mutable static
      // initializer and never coexists with a stored constant image.
      if (binding.runtimeConstantMirror != zc::none &&
          (binding.mutability != Mutability::Mutable || !binding.hasInitializer ||
           binding.constantValue != zc::none)) {
        invalidFact = true;
        return false;
      }
    } else if (binding.constantValue != zc::none || binding.runtimeConstantMirror != zc::none) {
      invalidFact = true;
      return false;
    }
    encoder.encodeUint8(0x06);
    if (!encodeType(encoder, binding.type, ordinal)) return false;
    encoder.encodeUint8(static_cast<uint8_t>(binding.mutability));
    encoder.encodeBool(binding.hasInitializer);
    if (binding.constantValue == zc::none) {
      encoder.encodeNone();
    } else {
      encoder.encodeSome();
      ZC_IF_SOME(constant, binding.constantValue) {
        if (!encodeConst(encoder, constant, ordinal)) return false;
      }
    }
    if (!encodeOptionalEnum(encoder, binding.abi, ExternAbi::Cdecl, ExternAbi::ZomNative)) {
      return false;
    }
    if (binding.runtimeConstantMirror == zc::none) {
      encoder.encodeNone();
      return true;
    }
    encoder.encodeSome();
    ZC_IF_SOME(mirror, binding.runtimeConstantMirror) {
      return encodeConst(encoder, mirror, ordinal);
    }
    ZC_UNREACHABLE
  }
  if (value.is<EnumVariantSignature>()) {
    const auto& variant = value.get<EnumVariantSignature>();
    encoder.encodeUint8(0x07);
    if (!encodeTypeSequence(encoder, variant.payload.asPtr(), ordinal)) return false;
    if (!encodeInteger(encoder, variant.discriminant.value)) return false;
    encoder.encodeBool(variant.discriminant.explicitValue);
    return true;
  }
  ZC_UNREACHABLE
}

zc::Maybe<const identity::DefinitionIdentityRecord&>
SignatureFactsCanonicalEncoder::lookupDefinitionRecord(identity::DefId definition) const {
  ZC_IF_SOME(entry, identities.definition(definition)) { return entry.record(); }
  return zc::none;
}

zc::Maybe<const identity::DefinitionKey&> SignatureFactsCanonicalEncoder::lookupDefinitionKey(
    identity::DefId definition) const {
  ZC_IF_SOME(entry, identities.definition(definition)) { return entry.key(); }
  return zc::none;
}

zc::Maybe<const identity::ImplKey&> SignatureFactsCanonicalEncoder::lookupImplementationKey(
    identity::ImplId implementation) const {
  ZC_IF_SOME(entry, identities.implementation(implementation)) { return entry.key(); }
  return zc::none;
}

bool SignatureFactsCanonicalEncoder::spanBelongsToSource(const identity::SourceSpan& span) const {
  ZC_IF_SOME(source, sourceKey) { return span.belongsTo(source); }
  return false;
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeSignature(
    const SemanticSignature& signature, identity::ModuleId owningModule,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes) {
  auto module = identities.module(owningModule);
  auto source = identities.sourceFile(signature.declarationSpan.source());
  if (module == zc::none || source == zc::none) { return zc::none; }
  ZC_IF_SOME(moduleEntry, module) {
    ZC_IF_SOME(sourceEntry, source) {
      if (!signature.declarationSpan.belongsTo(sourceEntry.key()) ||
          sourceEntry.key().crate().encode().asPtr() !=
              moduleEntry.key().crate().encode().asPtr()) {
        return zc::none;
      }
      SignatureFactsCanonicalEncoder encoder(identities, semanticTypes, moduleEntry.key(),
                                             sourceEntry.key());
      auto result = encoder.encode(signature, 0);
      if (result.is<EncodedSignature>()) { return zc::mv(result.get<EncodedSignature>().bytes); }
    }
  }
  return zc::none;
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeObjectSafetyCause(
    const ObjectSafetyCause& cause, identity::ModuleId owningModule,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes) {
  auto module = identities.module(owningModule);
  if (module == zc::none) { return zc::none; }
  SignatureFactsCanonicalEncoder encoder(identities, semanticTypes,
                                         ZC_ASSERT_NONNULL(module).key());
  return encoder.encodeObjectSafetyCauseBytes(cause, 0);
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeTypeFreeInterfaceSignature(
    const SemanticSignature& signature, identity::ModuleId owningModule,
    const CheckerIdentityAuthority& identities) {
  if (signature.definitionKind != identity::DefinitionKind::Interface ||
      !signature.scope.variant().is<ModuleDefinitionSignatureScope>() ||
      signature.modifiers.size() != 0 || signature.attributes.size() != 0 ||
      !signature.payload.variant().is<InterfaceSignature>()) {
    return zc::none;
  }
  const auto& interface = signature.payload.variant().get<InterfaceSignature>();
  if (interface.genericParameters.size() != 0 || interface.parents.size() != 0 ||
      interface.members.size() != 0 || interface.associatedTypes.size() != 0 ||
      !interface.markerOnly || interface.objectSafetyCauses.size() != 0) {
    return zc::none;
  }
  auto module = identities.module(owningModule);
  auto source = identities.sourceFile(signature.declarationSpan.source());
  if (module == zc::none || source == zc::none) { return zc::none; }
  ZC_IF_SOME(moduleEntry, module) {
    ZC_IF_SOME(sourceEntry, source) {
      if (!signature.declarationSpan.belongsTo(sourceEntry.key()) ||
          sourceEntry.key().crate().encode().asPtr() !=
              moduleEntry.key().crate().encode().asPtr()) {
        return zc::none;
      }
      SignatureFactsCanonicalEncoder encoder(identities, moduleEntry.key(), sourceEntry.key());
      auto result = encoder.encode(signature, 0);
      if (result.is<EncodedSignature>()) { return zc::mv(result.get<EncodedSignature>().bytes); }
    }
  }
  return zc::none;
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeImplHead(
    const ImplHead& head, const CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  auto implementation = identities.implementation(head.impl);
  auto source = identities.sourceFile(head.declarationSpan.source());
  if (implementation == zc::none || source == zc::none) { return zc::none; }
  ZC_IF_SOME(implementationEntry, implementation) {
    ZC_IF_SOME(sourceEntry, source) {
      if (!head.declarationSpan.belongsTo(sourceEntry.key()) ||
          sourceEntry.key().crate().encode().asPtr() !=
              implementationEntry.record().module().crate().encode().asPtr()) {
        return zc::none;
      }
      SignatureFactsCanonicalEncoder encoder(
          identities, semanticTypes, implementationEntry.record().module(), sourceEntry.key());
      auto result = encoder.encode(head, 0);
      if (result.is<EncodedSignature>()) { return zc::mv(result.get<EncodedSignature>().bytes); }
    }
  }
  return zc::none;
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeMarkerFact(
    const MarkerFact& fact, const CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  zc::Maybe<const identity::ModuleKey&> module;
  const auto& evidence = fact.evidence.variant();
  if (evidence.is<ExplicitMarkerEvidence>()) {
    ZC_IF_SOME(entry, identities.implementation(evidence.get<ExplicitMarkerEvidence>().impl)) {
      module = entry.record().module();
    }
  }
  if (module == zc::none) {
    ZC_IF_SOME(entry, identities.definition(fact.key.marker)) { module = entry.record().module(); }
  }
  if (module == zc::none) { return zc::none; }
  ZC_IF_SOME(moduleKey, module) {
    ZC_IF_SOME(span, fact.declarationSpan) {
      auto source = identities.sourceFile(span.source());
      if (source == zc::none || !span.belongsTo(ZC_ASSERT_NONNULL(source).key())) {
        return zc::none;
      }
      SignatureFactsCanonicalEncoder encoder(identities, semanticTypes, moduleKey,
                                             ZC_ASSERT_NONNULL(source).key());
      auto result = encoder.encode(fact, 0);
      if (result.is<EncodedSignature>()) { return zc::mv(result.get<EncodedSignature>().bytes); }
    }
    SignatureFactsCanonicalEncoder encoder(identities, semanticTypes, moduleKey);
    auto result = encoder.encode(fact, 0);
    if (result.is<EncodedSignature>()) { return zc::mv(result.get<EncodedSignature>().bytes); }
  }
  return zc::none;
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeConstraint(
    const CanonicalConstraint& constraint, identity::ModuleId owningModule,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes) {
  auto module = identities.module(owningModule);
  ZC_IF_SOME(moduleEntry, module) {
    SignatureFactsCanonicalEncoder encoder(identities, semanticTypes, moduleEntry.key());
    auto result = encoder.encodeCanonicalConstraint(constraint, 0);
    if (result.is<EncodedSignature>()) { return zc::mv(result.get<EncodedSignature>().bytes); }
  }
  return zc::none;
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeInterfaceInstantiation(
    const InterfaceInstantiation& interface, identity::ModuleId owningModule,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes) {
  auto module = identities.module(owningModule);
  ZC_IF_SOME(moduleEntry, module) {
    SignatureFactsCanonicalEncoder encoder(identities, semanticTypes, moduleEntry.key());
    auto result = encoder.encodeInterfaceInstantiation(interface, 0);
    if (result.is<EncodedSignature>()) { return zc::mv(result.get<EncodedSignature>().bytes); }
  }
  return zc::none;
}

zc::Maybe<zc::Array<uint8_t>> SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
    const CanonicalConstValue& value, identity::ModuleId owningModule,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes) {
  if (identities.module(owningModule) == zc::none ||
      semanticTypes.context() != identities.semanticContext()) {
    return zc::none;
  }
  const auto encodeInteger = [](identity::CanonicalEncoder& encoder,
                                const CanonicalInteger& integer) {
    if (!isKnownEnum(integer.sign, IntegerSign::NonNegative, IntegerSign::Negative) ||
        (integer.magnitude.size() == 0 && integer.sign == IntegerSign::Negative) ||
        (integer.magnitude.size() != 0 && integer.magnitude[0] == 0)) {
      return false;
    }
    encoder.encodeUint8(static_cast<uint8_t>(integer.sign));
    encoder.encodeByteString(integer.magnitude.asPtr());
    return true;
  };
  const auto encodeValue = [&](auto&& self, identity::CanonicalEncoder& encoder,
                               const CanonicalConstValue& current) -> bool {
    encoder.encodeUint8(static_cast<uint8_t>(current.tag()));
    const auto& variant = current.value;
    if (variant.is<CanonicalConstValue::ConstInteger>())
      return encodeInteger(encoder, variant.get<CanonicalConstValue::ConstInteger>().value);
    if (variant.is<CanonicalConstValue::ConstFloat32>()) {
      encoder.encodeUint8(0x01);
      encoder.encodeUint32(variant.get<CanonicalConstValue::ConstFloat32>().bits);
      return true;
    }
    if (variant.is<CanonicalConstValue::ConstFloat64>()) {
      encoder.encodeUint8(0x02);
      encoder.encodeUint64(variant.get<CanonicalConstValue::ConstFloat64>().bits);
      return true;
    }
    if (variant.is<CanonicalConstValue::ConstBool>()) {
      encoder.encodeBool(variant.get<CanonicalConstValue::ConstBool>().value);
      return true;
    }
    if (variant.is<CanonicalConstValue::ConstChar>()) {
      const auto scalar = variant.get<CanonicalConstValue::ConstChar>().scalar;
      if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return false;
      encoder.encodeUint32(scalar);
      return true;
    }
    if (variant.is<CanonicalConstValue::ConstString>()) {
      encoder.encodeByteString(variant.get<CanonicalConstValue::ConstString>().bytes.asPtr());
      return true;
    }
    if (variant.is<CanonicalConstValue::ConstNull>() ||
        variant.is<CanonicalConstValue::ConstUnit>())
      return true;
    if (variant.is<CanonicalConstValue::ConstTuple>()) {
      const auto& values = variant.get<CanonicalConstValue::ConstTuple>().values;
      encoder.encodeSequenceSize(values.size());
      for (const auto& item : values) {
        if (!self(self, encoder, item)) return false;
      }
      return true;
    }
    if (variant.is<CanonicalConstValue::ConstArray>()) {
      const auto& values = variant.get<CanonicalConstValue::ConstArray>().values;
      encoder.encodeSequenceSize(values.size());
      for (const auto& item : values) {
        if (!self(self, encoder, item)) return false;
      }
      return true;
    }
    if (variant.is<CanonicalConstValue::ConstObject>()) {
      const auto& fields = variant.get<CanonicalConstValue::ConstObject>().fields;
      zc::Vector<zc::Array<uint8_t>> names(fields.size());
      zc::Vector<zc::Array<uint8_t>> records(fields.size());
      for (const auto& field : fields) {
        identity::CanonicalEncoder nameEncoder;
        field.name.encode(nameEncoder);
        names.add(nameEncoder.finish());
        identity::CanonicalEncoder recordEncoder;
        field.name.encode(recordEncoder);
        if (!self(self, recordEncoder, field.value)) return false;
        records.add(recordEncoder.finish());
      }
      for (size_t index = 1; index < names.size(); ++index) {
        if (!lessBytes(names[index - 1].asPtr(), names[index].asPtr())) return false;
      }
      encoder.encodeSequenceSize(records.size());
      for (const auto& record : records) encodeRaw(encoder, record.asPtr());
      return true;
    }
    const auto& enumeration = variant.get<CanonicalConstValue::ConstEnum>();
    ZC_IF_SOME(entry, identities.definition(enumeration.variant)) {
      entry.key().encode(encoder);
      encoder.encodeSequenceSize(enumeration.payload.size());
      for (const auto& item : enumeration.payload) {
        if (!self(self, encoder, item)) return false;
      }
      return true;
    }
    return false;
  };
  identity::CanonicalEncoder encoder;
  if (!encodeValue(encodeValue, encoder, value)) return zc::none;
  return encoder.finish();
}

}  // namespace zomlang::compiler::checker::signature
