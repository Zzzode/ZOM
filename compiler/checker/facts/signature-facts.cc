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

#include "compiler/basic/sort.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) { return left[index] < right[index]; }
  }
  return left.size() < right.size();
}

bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  return !lessBytes(left, right) && !lessBytes(right, left);
}

void encodeAscii(identity::CanonicalEncoder& encoder, zc::StringPtr value) {
  for (const auto character : value) { encoder.encodeUint8(static_cast<uint8_t>(character)); }
}

void encodeRaw(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const uint8_t> bytes) {
  for (const auto byte : bytes) { encoder.encodeUint8(byte); }
}

identity::IdentityInvariant identityInvariant(identity::IdentityInvariantKind kind,
                                              identity::IdentityAllocationPhase phase,
                                              uint32_t ordinal) {
  zc::Maybe<zc::Array<uint8_t>> noStructural;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto result =
      identity::IdentityInvariant::from(kind, phase, zc::mv(noStructural), zc::mv(noRange),
                                        identity::IdentityApiSite::HandleLookup, ordinal);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_UNREACHABLE
}

bool isNominalDefinition(identity::DefinitionKind kind) {
  switch (kind) {
    case identity::DefinitionKind::Class:
    case identity::DefinitionKind::Struct:
    case identity::DefinitionKind::Enum:
    case identity::DefinitionKind::Error:
      return true;
    default:
      return false;
  }
}

zc::Maybe<CanonicalTypeHead> typeHead(identity::SemanticTypeId type,
                                      const type::SemanticTypeStore& store) {
  auto lookup = store.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (data.is<type::semantic::PrimitiveTypeData>()) {
    return CanonicalTypeHead(PrimitiveTypeHead{data.get<type::semantic::PrimitiveTypeData>().kind});
  }
  if (data.is<type::semantic::TupleTypeData>()) {
    const auto size = data.get<type::semantic::TupleTypeData>().elements.size();
    if (size > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(TupleTypeHead{static_cast<uint32_t>(size)});
  }
  if (data.is<type::semantic::ObjectTypeData>()) return CanonicalTypeHead(ObjectTypeHead{});
  if (data.is<type::semantic::DynamicArrayTypeData>()) {
    return CanonicalTypeHead(DynamicArrayTypeHead{});
  }
  if (data.is<type::semantic::SliceTypeData>()) return CanonicalTypeHead(SliceTypeHead{});
  if (data.is<type::semantic::FixedArrayTypeData>()) return CanonicalTypeHead(FixedArrayTypeHead{});
  if (data.is<type::semantic::FunctionTypeData>()) {
    const auto& function = data.get<type::semantic::FunctionTypeData>();
    if (function.parameters.size() > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(FunctionTypeHead{static_cast<uint32_t>(function.parameters.size()),
                                              function.raises != zc::none});
  }
  if (data.is<type::semantic::NominalTypeData>()) {
    return CanonicalTypeHead(
        NominalTypeHead{data.get<type::semantic::NominalTypeData>().definition});
  }
  if (data.is<type::semantic::UnionTypeData>()) {
    const auto size = data.get<type::semantic::UnionTypeData>().alternatives.size();
    if (size > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(UnionTypeHead{static_cast<uint32_t>(size)});
  }
  if (data.is<type::semantic::IntersectionTypeData>()) {
    const auto size = data.get<type::semantic::IntersectionTypeData>().conjuncts.size();
    if (size > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(IntersectionTypeHead{static_cast<uint32_t>(size)});
  }
  if (data.is<type::semantic::ReferenceTypeData>()) {
    return CanonicalTypeHead(
        ReferenceTypeHead{data.get<type::semantic::ReferenceTypeData>().mutability});
  }
  if (data.is<type::semantic::RawPointerTypeData>()) {
    return CanonicalTypeHead(
        RawPointerTypeHead{data.get<type::semantic::RawPointerTypeData>().mutability});
  }
  if (data.is<type::semantic::ExistentialTypeData>()) {
    return CanonicalTypeHead(
        ExistentialTypeHead{data.get<type::semantic::ExistentialTypeData>().principal.definition});
  }
  return CanonicalTypeHead(BlanketTypeHead{});
}

}  // namespace detail

using detail::clonePlainVector;
using detail::encodeAscii;
using detail::isKnownEnum;
using detail::lessBytes;
using detail::sameBytes;
using detail::typeHead;

namespace {
bool encodeSortedRecordBytes(identity::CanonicalEncoder& encoder,
                             zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> records) {
  zc::Vector<zc::ArrayPtr<const uint8_t>> sorted(records.size());
  for (const auto record : records) { sorted.add(record); }
  basic::stableSort(sorted.asPtr(), lessBytes);
  for (size_t index = 1; index < sorted.size(); ++index) {
    if (sameBytes(sorted[index - 1], sorted[index])) return false;
  }
  encoder.encodeSequenceSize(sorted.size());
  for (const auto record : sorted) { encoder.encodeByteString(record); }
  return true;
}

zc::Maybe<identity::Sha256Digest> markerShapeRevisionDigest(
    const identity::Sha256Digest& fingerprint,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> records) {
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.marker-shape-inventory"_zcc);
  encoder.encodeUint8(0);
  encoder.encodeDigest(fingerprint);
  if (!encodeSortedRecordBytes(encoder, records)) return zc::none;
  return identity::sha256(encoder.finish().asPtr());
}

zc::Maybe<identity::Sha256Digest> markerPolicyConfigurationDigest(
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> records) {
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.marker-policy-configuration"_zcc);
  encoder.encodeUint8(0);
  if (!encodeSortedRecordBytes(encoder, records)) return zc::none;
  return identity::sha256(encoder.finish().asPtr());
}

zc::Maybe<identity::Sha256Digest> markerPolicyRegistryDigest(
    const identity::Sha256Digest& fingerprint, const identity::Sha256Digest& configurationRevision,
    const MarkerShapeInventoryRevision& inventoryRevision,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> records) {
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.marker-policy-registry"_zcc);
  encoder.encodeUint8(0);
  encoder.encodeDigest(fingerprint);
  encoder.encodeDigest(configurationRevision);
  encoder.encodeDigest(inventoryRevision.digest());
  if (!encodeSortedRecordBytes(encoder, records)) return zc::none;
  return identity::sha256(encoder.finish().asPtr());
}

}  // namespace

IntegerMagnitude::Inline IntegerMagnitude::copyInline(zc::ArrayPtr<const uint8_t> bytes) noexcept {
  Inline result{static_cast<uint8_t>(bytes.size()), {}};
  for (size_t index = 0; index < bytes.size(); ++index) { result.bytes[index] = bytes[index]; }
  return result;
}

IntegerMagnitude::IntegerMagnitude(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() <= sizeof(Inline::bytes)) {
    value = copyInline(bytes);
  } else {
    value = zc::heapArray<uint8_t>(bytes);
  }
}

IntegerMagnitude::IntegerMagnitude(zc::Array<uint8_t>&& bytes) noexcept {
  if (bytes.size() <= sizeof(Inline::bytes)) {
    value = copyInline(bytes.asPtr());
  } else {
    value = zc::mv(bytes);
  }
}

zc::ArrayPtr<const uint8_t> IntegerMagnitude::asPtr() const {
  ZC_IF_SOME(inlineBytes, value.tryGet<Inline>()) {
    return zc::arrayPtr(inlineBytes.bytes).first(inlineBytes.size);
  }
  return value.get<zc::Array<uint8_t>>().asPtr();
}

CanonicalInteger CanonicalInteger::fromScalar(IntegerSign sign, uint64_t magnitude) {
  uint8_t bytes[8];
  size_t first = sizeof(bytes);
  while (magnitude != 0) {
    bytes[--first] = static_cast<uint8_t>(magnitude & 0xff);
    magnitude >>= 8;
  }
  return CanonicalInteger(sign, zc::arrayPtr(bytes).slice(first, sizeof(bytes)).asConst());
}

CanonicalConstValue::CanonicalConstValue(Value&& value) noexcept : value(zc::mv(value)) {}
CanonicalConstValue::~CanonicalConstValue() noexcept(false) = default;
CanonicalConstValue::CanonicalConstValue(CanonicalConstValue&&) noexcept = default;
CanonicalConstValue& CanonicalConstValue::operator=(CanonicalConstValue&&) noexcept = default;

CanonicalConstValue CanonicalConstValue::integer(CanonicalInteger&& value) {
  return CanonicalConstValue(Value(ConstInteger{zc::mv(value)}));
}
CanonicalConstValue CanonicalConstValue::float32(uint32_t bits) {
  return CanonicalConstValue(Value(ConstFloat32{bits}));
}
CanonicalConstValue CanonicalConstValue::float64(uint64_t bits) {
  return CanonicalConstValue(Value(ConstFloat64{bits}));
}
CanonicalConstValue CanonicalConstValue::boolean(bool value) {
  return CanonicalConstValue(Value(ConstBool{value}));
}
CanonicalConstValue CanonicalConstValue::character(uint32_t scalar) {
  return CanonicalConstValue(Value(ConstChar{scalar}));
}
CanonicalConstValue CanonicalConstValue::string(zc::Array<uint8_t>&& bytes) {
  return CanonicalConstValue(Value(ConstString{zc::mv(bytes)}));
}
CanonicalConstValue CanonicalConstValue::null() { return CanonicalConstValue(Value(ConstNull{})); }
CanonicalConstValue CanonicalConstValue::unit() { return CanonicalConstValue(Value(ConstUnit{})); }
CanonicalConstValue CanonicalConstValue::tuple(zc::Vector<CanonicalConstValue>&& values) {
  return CanonicalConstValue(Value(ConstTuple{values.releaseAsArray()}));
}
CanonicalConstValue CanonicalConstValue::array(zc::Vector<CanonicalConstValue>&& values) {
  return CanonicalConstValue(Value(ConstArray{values.releaseAsArray()}));
}
CanonicalConstValue CanonicalConstValue::object(zc::Vector<ConstObjectField>&& fields) {
  return CanonicalConstValue(Value(ConstObject{fields.releaseAsArray()}));
}
CanonicalConstValue CanonicalConstValue::enumeration(identity::DefId variant,
                                                     zc::Vector<CanonicalConstValue>&& payload) {
  return CanonicalConstValue(Value(ConstEnum{variant, payload.releaseAsArray()}));
}

CanonicalConstValueTag CanonicalConstValue::tag() const noexcept {
  if (value.is<ConstInteger>()) return CanonicalConstValueTag::Integer;
  if (value.is<ConstFloat32>() || value.is<ConstFloat64>()) {
    return CanonicalConstValueTag::Float;
  }
  if (value.is<ConstBool>()) return CanonicalConstValueTag::Bool;
  if (value.is<ConstChar>()) return CanonicalConstValueTag::Char;
  if (value.is<ConstString>()) return CanonicalConstValueTag::String;
  if (value.is<ConstNull>()) return CanonicalConstValueTag::Null;
  if (value.is<ConstUnit>()) return CanonicalConstValueTag::Unit;
  if (value.is<ConstTuple>()) return CanonicalConstValueTag::Tuple;
  if (value.is<ConstArray>()) return CanonicalConstValueTag::Array;
  if (value.is<ConstObject>()) return CanonicalConstValueTag::Object;
  return CanonicalConstValueTag::Enum;
}

zc::Maybe<const CanonicalInteger&> CanonicalConstValue::integerValue() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstInteger>()) { return value.value; }
  return zc::none;
}

zc::Maybe<CanonicalFloat> CanonicalConstValue::floatValue() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstFloat32>()) {
    return CanonicalFloat{CanonicalFloatWidth::Bits32, value.bits};
  }
  ZC_IF_SOME(value, this->value.tryGet<ConstFloat64>()) {
    return CanonicalFloat{CanonicalFloatWidth::Bits64, value.bits};
  }
  return zc::none;
}

zc::Maybe<bool> CanonicalConstValue::booleanValue() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstBool>()) { return value.value; }
  return zc::none;
}

zc::Maybe<uint32_t> CanonicalConstValue::characterValue() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstChar>()) { return value.scalar; }
  return zc::none;
}

zc::Maybe<zc::ArrayPtr<const uint8_t>> CanonicalConstValue::stringValue() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstString>()) { return value.bytes.asPtr(); }
  return zc::none;
}

zc::Maybe<zc::ArrayPtr<const CanonicalConstValue>> CanonicalConstValue::elements() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstTuple>()) { return value.values.asPtr(); }
  ZC_IF_SOME(value, this->value.tryGet<ConstArray>()) { return value.values.asPtr(); }
  return zc::none;
}

zc::Maybe<zc::ArrayPtr<const ConstObjectField>> CanonicalConstValue::objectFields() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstObject>()) { return value.fields.asPtr(); }
  return zc::none;
}

zc::Maybe<CanonicalEnumerationView> CanonicalConstValue::enumerationValue() const noexcept {
  ZC_IF_SOME(value, this->value.tryGet<ConstEnum>()) {
    return CanonicalEnumerationView{value.variant, value.payload.asPtr()};
  }
  return zc::none;
}

namespace {

zc::Vector<CanonicalConstValue> cloneConstValues(zc::ArrayPtr<const CanonicalConstValue> values) {
  zc::Vector<CanonicalConstValue> result(values.size());
  for (const auto& value : values) { result.add(value.clone()); }
  return result;
}

zc::Vector<InterfaceInstantiation> cloneInterfaces(
    zc::ArrayPtr<const InterfaceInstantiation> values) {
  zc::Vector<InterfaceInstantiation> result(values.size());
  for (const auto& value : values) {
    zc::Vector<identity::SemanticTypeId> arguments(value.arguments.size());
    for (const auto argument : value.arguments) { arguments.add(argument); }
    result.add(InterfaceInstantiation{value.interface, zc::mv(arguments)});
  }
  return result;
}

zc::Vector<GenericParameterSignature> cloneGenericParameters(
    zc::ArrayPtr<const GenericParameterSignature> values) {
  zc::Vector<GenericParameterSignature> result(values.size());
  for (const auto& value : values) {
    zc::Vector<identity::DefId> markerBounds(value.markerBounds.size());
    for (const auto marker : value.markerBounds) { markerBounds.add(marker); }
    result.add(GenericParameterSignature{value.parameter.clone(), value.index,
                                         cloneInterfaces(value.bounds.asPtr()),
                                         zc::mv(markerBounds), value.defaultType});
  }
  return result;
}

zc::Vector<identity::GenericParameterKey> cloneGenericParameterKeys(
    zc::ArrayPtr<const identity::GenericParameterKey> values) {
  zc::Vector<identity::GenericParameterKey> result(values.size());
  for (const auto& value : values) { result.add(value.clone()); }
  return result;
}

zc::Vector<ParameterSignature> cloneParameters(zc::ArrayPtr<const ParameterSignature> values) {
  zc::Vector<ParameterSignature> result(values.size());
  for (const auto& value : values) {
    result.add(ParameterSignature{value.parameter.clone(), value.label.clone(), value.type,
                                  value.mode, value.hasDefault});
  }
  return result;
}

zc::Maybe<ReceiverSignature> cloneReceiver(const zc::Maybe<ReceiverSignature>& value) {
  ZC_IF_SOME(receiver, value) {
    return ReceiverSignature{receiver.parameter.clone(), receiver.mode};
  }
  return zc::none;
}

zc::Vector<ObjectSafetyCause> cloneObjectSafetyCauses(
    zc::ArrayPtr<const ObjectSafetyCause> values) {
  zc::Vector<ObjectSafetyCause> result(values.size());
  for (const auto& value : values) { result.add(value.clone()); }
  return result;
}

zc::Vector<NormalizedAttributeFact> cloneAttributes(
    zc::ArrayPtr<const NormalizedAttributeFact> values) {
  zc::Vector<NormalizedAttributeFact> result(values.size());
  for (const auto& value : values) {
    result.add(NormalizedAttributeFact{value.target, value.attribute, value.sourceSpan.clone()});
  }
  return result;
}

zc::Vector<CanonicalConstraint> cloneConstraints(zc::ArrayPtr<const CanonicalConstraint> values) {
  zc::Vector<CanonicalConstraint> result(values.size());
  for (const auto& value : values) { result.add(value.clone()); }
  return result;
}

}  // namespace

CanonicalConstValue CanonicalConstValue::clone() const {
  if (value.is<ConstInteger>()) {
    const auto& integerValue = value.get<ConstInteger>().value;
    return integer(CanonicalInteger{integerValue.sign, integerValue.magnitude.asPtr()});
  }
  if (value.is<ConstFloat32>()) return float32(value.get<ConstFloat32>().bits);
  if (value.is<ConstFloat64>()) return float64(value.get<ConstFloat64>().bits);
  if (value.is<ConstBool>()) return boolean(value.get<ConstBool>().value);
  if (value.is<ConstChar>()) return character(value.get<ConstChar>().scalar);
  if (value.is<ConstString>()) {
    return string(zc::heapArray<uint8_t>(value.get<ConstString>().bytes.asPtr()));
  }
  if (value.is<ConstNull>()) return null();
  if (value.is<ConstUnit>()) return unit();
  if (value.is<ConstTuple>()) {
    return tuple(cloneConstValues(value.get<ConstTuple>().values.asPtr()));
  }
  if (value.is<ConstArray>()) {
    return array(cloneConstValues(value.get<ConstArray>().values.asPtr()));
  }
  if (value.is<ConstObject>()) {
    zc::Vector<ConstObjectField> fields(value.get<ConstObject>().fields.size());
    for (const auto& field : value.get<ConstObject>().fields) {
      fields.add(ConstObjectField{field.name.clone(), field.value.clone()});
    }
    return object(zc::mv(fields));
  }
  const auto& enumerationValue = value.get<ConstEnum>();
  return enumeration(enumerationValue.variant, cloneConstValues(enumerationValue.payload.asPtr()));
}

void CanonicalConstValue::appendReferencedDefinitions(zc::Vector<identity::DefId>& output) const {
  if (value.is<ConstTuple>()) {
    for (const auto& element : value.get<ConstTuple>().values) {
      element.appendReferencedDefinitions(output);
    }
  } else if (value.is<ConstArray>()) {
    for (const auto& element : value.get<ConstArray>().values) {
      element.appendReferencedDefinitions(output);
    }
  } else if (value.is<ConstObject>()) {
    for (const auto& field : value.get<ConstObject>().fields) {
      field.value.appendReferencedDefinitions(output);
    }
  } else if (value.is<ConstEnum>()) {
    const auto& enumeration = value.get<ConstEnum>();
    output.add(enumeration.variant);
    for (const auto& element : enumeration.payload) { element.appendReferencedDefinitions(output); }
  }
}

SignatureScope SignatureScope::clone() const {
  if (value.is<ModuleDefinitionSignatureScope>()) {
    return SignatureScope(ModuleDefinitionSignatureScope{});
  }
  if (value.is<MemberSignatureScope>()) {
    return SignatureScope(value.get<MemberSignatureScope>());
  }
  return SignatureScope(value.get<EnclosedSignatureScope>());
}

ObjectSafetyCause ObjectSafetyCause::clone() const {
  if (value.is<UnsafeSuperinterfaceCause>()) {
    return ObjectSafetyCause(value.get<UnsafeSuperinterfaceCause>());
  }
  if (value.is<GenericMethodCause>()) return ObjectSafetyCause(value.get<GenericMethodCause>());
  if (value.is<ReturnsSelfCause>()) return ObjectSafetyCause(value.get<ReturnsSelfCause>());
  if (value.is<MovesSelfCause>()) return ObjectSafetyCause(value.get<MovesSelfCause>());
  if (value.is<StaticMethodCause>()) return ObjectSafetyCause(value.get<StaticMethodCause>());
  if (value.is<GenericAssociatedTypeCause>()) {
    return ObjectSafetyCause(value.get<GenericAssociatedTypeCause>());
  }
  const auto& source = value.get<UnsizedParameterCause>();
  return ObjectSafetyCause(
      UnsizedParameterCause{source.method, source.parameter.clone(), source.type});
}

SemanticSignaturePayload SemanticSignaturePayload::clone() const {
  if (value.is<CallableSignature>()) {
    const auto& source = value.get<CallableSignature>();
    return SemanticSignaturePayload(CallableSignature{
        cloneGenericParameters(source.genericParameters.asPtr()), cloneReceiver(source.receiver),
        cloneParameters(source.parameters.asPtr()), source.success, source.raises, source.abi,
        source.intrinsic});
  }
  if (value.is<NominalSignature>()) {
    const auto& source = value.get<NominalSignature>();
    return SemanticSignaturePayload(NominalSignature{
        cloneGenericParameters(source.genericParameters.asPtr()), source.base,
        cloneInterfaces(source.interfaces.asPtr()), clonePlainVector(source.fields.asPtr()),
        clonePlainVector(source.declaredFields.asPtr()), clonePlainVector(source.variants.asPtr()),
        clonePlainVector(source.members.asPtr())});
  }
  if (value.is<InterfaceSignature>()) {
    const auto& source = value.get<InterfaceSignature>();
    return SemanticSignaturePayload(InterfaceSignature{
        cloneGenericParameters(source.genericParameters.asPtr()),
        cloneInterfaces(source.parents.asPtr()), clonePlainVector(source.members.asPtr()),
        clonePlainVector(source.associatedTypes.asPtr()), source.markerOnly,
        cloneObjectSafetyCauses(source.objectSafetyCauses.asPtr())});
  }
  if (value.is<TypeAliasSignature>()) {
    const auto& source = value.get<TypeAliasSignature>();
    return SemanticSignaturePayload(TypeAliasSignature{
        cloneGenericParameters(source.genericParameters.asPtr()), source.target});
  }
  if (value.is<AssociatedTypeSignature>()) {
    const auto& source = value.get<AssociatedTypeSignature>();
    return SemanticSignaturePayload(
        AssociatedTypeSignature{cloneGenericParameters(source.genericParameters.asPtr()),
                                cloneInterfaces(source.bounds.asPtr()),
                                clonePlainVector(source.markerBounds.asPtr()), source.defaultType});
  }
  if (value.is<ValueSignature>()) {
    const auto& source = value.get<ValueSignature>();
    zc::Maybe<CanonicalConstValue> constantValue;
    ZC_IF_SOME(constant, source.constantValue) { constantValue = constant.clone(); }
    zc::Maybe<CanonicalConstValue> runtimeConstantMirror;
    ZC_IF_SOME(mirror, source.runtimeConstantMirror) { runtimeConstantMirror = mirror.clone(); }
    return SemanticSignaturePayload(ValueSignature{source.type, source.mutability,
                                                   source.hasInitializer, zc::mv(constantValue),
                                                   source.abi, zc::mv(runtimeConstantMirror)});
  }
  if (value.is<EnumVariantSignature>()) {
    const auto& source = value.get<EnumVariantSignature>();
    return SemanticSignaturePayload(EnumVariantSignature{clonePlainVector(source.payload.asPtr()),
                                                         source.discriminant.clone()});
  }
  ZC_UNREACHABLE
}

SemanticSignature SemanticSignature::clone() const {
  return SemanticSignature{definition,
                           definitionKind,
                           scope.clone(),
                           clonePlainVector(modifiers.asPtr()),
                           cloneAttributes(attributes.asPtr()),
                           payload.clone(),
                           declarationSpan.clone()};
}

CanonicalConstraint CanonicalConstraint::clone() const {
  if (value.is<ImplementsConstraint>()) {
    const auto& source = value.get<ImplementsConstraint>();
    zc::Vector<identity::SemanticTypeId> arguments(source.interface.arguments.size());
    for (const auto argument : source.interface.arguments) { arguments.add(argument); }
    return CanonicalConstraint(ImplementsConstraint{
        source.subject, InterfaceInstantiation{source.interface.interface, zc::mv(arguments)}});
  }
  if (value.is<MarkerConstraint>()) return CanonicalConstraint(value.get<MarkerConstraint>());
  const auto& source = value.get<ProjectionEqualsConstraint>();
  zc::Vector<identity::SemanticTypeId> arguments(source.projection.interface.arguments.size());
  for (const auto argument : source.projection.interface.arguments) { arguments.add(argument); }
  return CanonicalConstraint(ProjectionEqualsConstraint{
      ProjectionKey{
          source.projection.subject,
          InterfaceInstantiation{source.projection.interface.interface, zc::mv(arguments)},
          source.projection.associated},
      source.type});
}

CanonicalTypeHead CanonicalTypeHead::clone() const {
  if (value.is<BlanketTypeHead>()) return CanonicalTypeHead(value.get<BlanketTypeHead>());
  if (value.is<PrimitiveTypeHead>()) return CanonicalTypeHead(value.get<PrimitiveTypeHead>());
  if (value.is<TupleTypeHead>()) return CanonicalTypeHead(value.get<TupleTypeHead>());
  if (value.is<ObjectTypeHead>()) return CanonicalTypeHead(value.get<ObjectTypeHead>());
  if (value.is<DynamicArrayTypeHead>()) return CanonicalTypeHead(value.get<DynamicArrayTypeHead>());
  if (value.is<SliceTypeHead>()) return CanonicalTypeHead(value.get<SliceTypeHead>());
  if (value.is<FixedArrayTypeHead>()) return CanonicalTypeHead(value.get<FixedArrayTypeHead>());
  if (value.is<FunctionTypeHead>()) return CanonicalTypeHead(value.get<FunctionTypeHead>());
  if (value.is<NominalTypeHead>()) return CanonicalTypeHead(value.get<NominalTypeHead>());
  if (value.is<UnionTypeHead>()) return CanonicalTypeHead(value.get<UnionTypeHead>());
  if (value.is<IntersectionTypeHead>()) {
    return CanonicalTypeHead(value.get<IntersectionTypeHead>());
  }
  if (value.is<ReferenceTypeHead>()) return CanonicalTypeHead(value.get<ReferenceTypeHead>());
  if (value.is<RawPointerTypeHead>()) return CanonicalTypeHead(value.get<RawPointerTypeHead>());
  return CanonicalTypeHead(value.get<ExistentialTypeHead>());
}

ImplHead ImplHead::clone() const {
  zc::Vector<AssociatedTypeBindingData> bindings(associatedBindings.size());
  for (const auto& binding : associatedBindings) {
    bindings.add(AssociatedTypeBindingData{binding.associated, binding.type});
  }
  return ImplHead{impl,
                  pattern.clone(),
                  selfType,
                  head.clone(),
                  cloneGenericParameterKeys(genericParameters.asPtr()),
                  cloneConstraints(whereConstraints.asPtr()),
                  safety,
                  zc::mv(bindings),
                  declarationSpan.clone()};
}

MarkerComponentStep MarkerComponentStep::clone() const {
  if (value.is<TupleElementStep>()) return MarkerComponentStep(value.get<TupleElementStep>());
  if (value.is<ObjectFieldStep>()) {
    return MarkerComponentStep(ObjectFieldStep{value.get<ObjectFieldStep>().name.clone()});
  }
  if (value.is<ArrayElementStep>()) return MarkerComponentStep(value.get<ArrayElementStep>());
  if (value.is<NominalFieldStep>()) return MarkerComponentStep(value.get<NominalFieldStep>());
  if (value.is<ReferenceReferentStep>()) {
    return MarkerComponentStep(value.get<ReferenceReferentStep>());
  }
  if (value.is<EnumVariantPayloadStep>()) {
    return MarkerComponentStep(value.get<EnumVariantPayloadStep>());
  }
  return MarkerComponentStep(value.get<UnionAlternativeStep>());
}

MarkerEvidence MarkerEvidence::clone() const {
  if (value.is<ExplicitMarkerEvidence>()) {
    return MarkerEvidence(value.get<ExplicitMarkerEvidence>());
  }
  if (value.is<BuiltinMarkerEvidence>()) return MarkerEvidence(value.get<BuiltinMarkerEvidence>());
  zc::Vector<MarkerComponentEvidence> components(
      value.get<StructuralMarkerEvidence>().components.size());
  for (const auto& component : value.get<StructuralMarkerEvidence>().components) {
    zc::Vector<MarkerComponentStep> path(component.path.size());
    for (const auto& step : component.path) { path.add(step.clone()); }
    components.add(
        MarkerComponentEvidence{zc::mv(path), component.componentType, component.supportingFact});
  }
  return MarkerEvidence(StructuralMarkerEvidence{zc::mv(components)});
}

MarkerFact MarkerFact::clone() const {
  zc::Maybe<identity::SourceSpan> span;
  ZC_IF_SOME(value, declarationSpan) { span = value.clone(); }
  return MarkerFact{key, polarity, evidence.clone(), zc::mv(span)};
}

zc::Maybe<CanonicalTypeHead> SignatureFactsCanonicalCodec::canonicalTypeHead(
    identity::SemanticTypeId type, const type::SemanticTypeStore& semanticTypes) {
  return typeHead(type, semanticTypes);
}

MarkerShapeInventoryRevision::MarkerShapeInventoryRevision(
    const identity::Sha256Digest& input) noexcept
    : value(input) {}

const identity::Sha256Digest& MarkerShapeInventoryRevision::digest() const noexcept {
  return value;
}
zc::Maybe<MarkerShapeInventoryRevision> MarkerShapeInventoryRevision::computeFramed(
    const identity::Sha256Digest& contextFingerprint,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> shapeRecords) {
  auto digest = markerShapeRevisionDigest(contextFingerprint, shapeRecords);
  ZC_IF_SOME(value, digest) { return MarkerShapeInventoryRevision(value); }
  return zc::none;
}

MarkerPolicyReferenceConfiguration MarkerPolicyReferenceConfiguration::clone() const {
  zc::Maybe<identity::DefinitionKey> required;
  ZC_IF_SOME(value, requiredMarker) { required = value.clone(); }
  return MarkerPolicyReferenceConfiguration{mutability, zc::mv(required)};
}

MarkerPolicyConfigurationEntry MarkerPolicyConfigurationEntry::clone() const {
  zc::Vector<MarkerPolicyReferenceConfiguration> references(referenceRequirements.size());
  for (const auto& reference : referenceRequirements) { references.add(reference.clone()); }
  return MarkerPolicyConfigurationEntry{
      marker.clone(), clonePlainVector(structuralSubjects.asPtr()),
      clonePlainVector(builtinPrimitives.asPtr()), zc::mv(references),
      clonePlainVector(rawPointerMutabilities.asPtr())};
}

MarkerPolicy MarkerPolicy::clone() const {
  zc::Vector<MarkerPolicyReferenceRequirement> references(referenceRequirements.size());
  for (const auto& reference : referenceRequirements) {
    zc::Maybe<identity::DefId> required;
    ZC_IF_SOME(value, reference.requiredMarker) { required = value; }
    references.add(MarkerPolicyReferenceRequirement{reference.mutability, zc::mv(required)});
  }
  return MarkerPolicy{clonePlainVector(structuralSubjects.asPtr()),
                      clonePlainVector(builtinPrimitives.asPtr()), zc::mv(references),
                      clonePlainVector(rawPointerMutabilities.asPtr())};
}

namespace detail {

zc::Maybe<zc::Array<uint8_t>> encodePolicyConfigurationEntry(
    const MarkerPolicyConfigurationEntry& entry) {
  identity::CanonicalEncoder encoder;
  entry.marker.encode(encoder);
  encoder.encodeSequenceSize(entry.structuralSubjects.size());
  uint8_t previousSubject = 0;
  for (const auto subject : entry.structuralSubjects) {
    const auto tag = static_cast<uint8_t>(subject);
    if (tag <= previousSubject ||
        !isKnownEnum(subject, MarkerStructuralSubject::Tuple, MarkerStructuralSubject::Union)) {
      return zc::none;
    }
    previousSubject = tag;
    encoder.encodeUint8(tag);
  }
  encoder.encodeSequenceSize(entry.builtinPrimitives.size());
  uint8_t previousPrimitive = 0;
  for (const auto primitive : entry.builtinPrimitives) {
    const auto tag = static_cast<uint8_t>(primitive);
    if (tag <= previousPrimitive ||
        !isKnownEnum(primitive, PrimitiveKind::I8, PrimitiveKind::Null)) {
      return zc::none;
    }
    previousPrimitive = tag;
    encoder.encodeUint8(tag);
  }
  uint8_t previousReference = 0;
  encoder.encodeSequenceSize(entry.referenceRequirements.size());
  for (const auto& reference : entry.referenceRequirements) {
    const auto tag = static_cast<uint8_t>(reference.mutability);
    if (tag <= previousReference ||
        !isKnownEnum(reference.mutability, Mutability::Const, Mutability::Mutable)) {
      return zc::none;
    }
    previousReference = tag;
    encoder.encodeUint8(tag);
    encoder.encodeBool(reference.requiredMarker != zc::none);
    ZC_IF_SOME(marker, reference.requiredMarker) { marker.encode(encoder); }
  }
  encoder.encodeSequenceSize(entry.rawPointerMutabilities.size());
  uint8_t previousPointer = 0;
  for (const auto pointer : entry.rawPointerMutabilities) {
    const auto tag = static_cast<uint8_t>(pointer);
    if (tag <= previousPointer || !isKnownEnum(pointer, Mutability::Const, Mutability::Mutable)) {
      return zc::none;
    }
    previousPointer = tag;
    encoder.encodeUint8(tag);
  }
  return encoder.finish();
}

}  // namespace detail

struct MarkerPolicyConfiguration::Impl final {
  Impl(const identity::Sha256Digest& revision, zc::Vector<MarkerPolicyConfigurationEntry>&& entries)
      : revision(revision), entries(zc::mv(entries)) {}

  identity::Sha256Digest revision;
  zc::Vector<MarkerPolicyConfigurationEntry> entries;
};

MarkerPolicyConfiguration::MarkerPolicyConfiguration(zc::Own<Impl>&& input) noexcept
    : impl(zc::mv(input)) {}
MarkerPolicyConfiguration::~MarkerPolicyConfiguration() noexcept(false) = default;
MarkerPolicyConfiguration::MarkerPolicyConfiguration(MarkerPolicyConfiguration&&) noexcept =
    default;
MarkerPolicyConfiguration& MarkerPolicyConfiguration::operator=(
    MarkerPolicyConfiguration&&) noexcept = default;

zc::Maybe<MarkerPolicyConfiguration> MarkerPolicyConfiguration::from(
    zc::Vector<MarkerPolicyConfigurationEntry>&& entries) {
  struct EncodedEntry final {
    MarkerPolicyConfigurationEntry entry;
    zc::Array<uint8_t> record;
  };
  zc::Vector<EncodedEntry> encoded(entries.size());
  for (auto& entry : entries) {
    auto record = detail::encodePolicyConfigurationEntry(entry);
    if (record == zc::none) return zc::none;
    ZC_IF_SOME(value, record) { encoded.add(EncodedEntry{zc::mv(entry), zc::mv(value)}); }
  }
  basic::stableSort(encoded.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.record.asPtr(), right.record.asPtr());
  });
  zc::Vector<zc::ArrayPtr<const uint8_t>> records(encoded.size());
  zc::Vector<MarkerPolicyConfigurationEntry> sorted(encoded.size());
  for (auto& entry : encoded) {
    records.add(entry.record.asPtr());
    sorted.add(zc::mv(entry.entry));
  }
  auto revision = markerPolicyConfigurationDigest(records.asPtr());
  if (revision == zc::none) return zc::none;
  ZC_IF_SOME(value, revision) {
    return MarkerPolicyConfiguration(
        zc::heap<MarkerPolicyConfiguration::Impl>(value, zc::mv(sorted)));
  }
  return zc::none;
}

MarkerPolicyConfiguration MarkerPolicyConfiguration::explicitOnly() {
  auto result = from(zc::Vector<MarkerPolicyConfigurationEntry>());
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_UNREACHABLE
}

const identity::Sha256Digest& MarkerPolicyConfiguration::revision() const noexcept {
  return impl->revision;
}
zc::ArrayPtr<const MarkerPolicyConfigurationEntry> MarkerPolicyConfiguration::entries()
    const noexcept {
  return impl->entries.asPtr();
}

MarkerPolicyRegistryRevision::MarkerPolicyRegistryRevision(
    const identity::Sha256Digest& input) noexcept
    : value(input) {}

const identity::Sha256Digest& MarkerPolicyRegistryRevision::digest() const noexcept {
  return value;
}
zc::Maybe<MarkerPolicyRegistryRevision> MarkerPolicyRegistryRevision::computeFramed(
    const identity::Sha256Digest& contextFingerprint,
    const identity::Sha256Digest& configurationRevision,
    const MarkerShapeInventoryRevision& shapeInventoryRevision,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> entryRecords) {
  auto digest = markerPolicyRegistryDigest(contextFingerprint, configurationRevision,
                                           shapeInventoryRevision, entryRecords);
  ZC_IF_SOME(value, digest) { return MarkerPolicyRegistryRevision(value); }
  return zc::none;
}

SignatureFactsRevision::SignatureFactsRevision(const identity::Sha256Digest& digest) noexcept
    : value(digest) {}

const identity::Sha256Digest& SignatureFactsRevision::digest() const noexcept { return value; }

zc::Maybe<SignatureFactsRevision> SignatureFactsRevision::computeFramed(
    const identity::Sha256Digest& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedOwningModule,
    const identity::Sha256Digest& sourceContentDigest,
    const identity::Sha256Digest& bindingSurfaceRevision,
    const identity::Sha256Digest& markerPolicyRegistryRevision,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> signatureRecords,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> implHeadRecords,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> markerFactRecords) {
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.signature-facts-revision"_zcc);
  encoder.encodeUint8(0);
  encoder.encodeDigest(contextFingerprint);
  encoder.encodeByteString(expandedOwningModule);
  encoder.encodeDigest(sourceContentDigest);
  encoder.encodeDigest(bindingSurfaceRevision);
  encoder.encodeDigest(markerPolicyRegistryRevision);

  const auto encodeRecords = [&](zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> records) {
    zc::Vector<zc::ArrayPtr<const uint8_t>> sorted(records.size());
    for (const auto record : records) { sorted.add(record); }
    basic::stableSort(sorted.asPtr(), lessBytes);
    for (size_t index = 1; index < sorted.size(); ++index) {
      if (sameBytes(sorted[index - 1], sorted[index])) return false;
    }
    encoder.encodeSequenceSize(sorted.size());
    for (const auto record : sorted) { encoder.encodeByteString(record); }
    return true;
  };

  if (!encodeRecords(signatureRecords) || !encodeRecords(implHeadRecords) ||
      !encodeRecords(markerFactRecords)) {
    return zc::none;
  }
  auto digest = identity::sha256(encoder.finish().asPtr());
  ZC_IF_SOME(value, digest) { return SignatureFactsRevision(value); }
  return zc::none;
}

SourceTypeResolution resolveSourceType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId typeSyntax,
    const cross_module::ImportedSignatureView* importedSignatures,
    const VerifiedSignatureFacts* localSignatures) {
  zc::Maybe<zc::ArrayPtr<const SemanticSignature>> localDeclarations;
  if (localSignatures != nullptr) localDeclarations = localSignatures->signatures();
  SourceTypeResolution result;
  detail::SourceTypeBuilder builder(boundModule, identities, semanticTypes, {}, result.failures,
                                    zc::none, zc::none, importedSignatures, true, nullptr,
                                    localDeclarations);
  auto built = builder.build(typeSyntax);
  ZC_IF_SOME(value, built) { result.type = value.type; }
  if (result.type == zc::none && result.failures.empty()) {
    ZC_IF_SOME(failure, detail::signatureSourceFailure(
                            SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
                            boundModule, typeSyntax, typeSyntax)) {
      result.failures.add(zc::mv(failure));
    }
  }
  return result;
}

}  // namespace zomlang::compiler::checker::signature
