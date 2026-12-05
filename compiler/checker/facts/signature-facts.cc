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

#include "compiler/ast/generated/node-accessors.h"
#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/ownership/admission/surface-admission.h"
#include "zc/core/map.h"
#include "zc/core/one-of.h"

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
using detail::EncodedSignature;
using detail::identityInvariant;
using detail::isNominalDefinition;
using detail::lessBytes;
using detail::RecordEncodingResult;
using detail::RecordFailure;
using detail::RecordFailureKind;
using detail::sameBytes;
using detail::typeHead;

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

void encodeRaw(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const uint8_t> bytes) {
  for (const auto byte : bytes) { encoder.encodeUint8(byte); }
}

template <typename T>
bool isKnownEnum(T value, T first, T last) {
  const auto encoded = static_cast<uint64_t>(value);
  return encoded >= static_cast<uint64_t>(first) && encoded <= static_cast<uint64_t>(last);
}

bool decodeAscii(identity::CanonicalDecoder& decoder, zc::StringPtr expected) {
  for (const auto character : expected) {
    auto decoded = decoder.decodeUint8();
    if (decoded == zc::none) return false;
    ZC_IF_SOME(value, decoded) {
      if (value != static_cast<uint8_t>(character)) return false;
    }
  }
  return true;
}

class PatternByteDecoder final {
public:
  PatternByteDecoder(identity::CanonicalDecoder& decoder,
                     const CheckerIdentityAuthority& identities) noexcept
      : decoder(decoder), identities(identities) {}

  zc::Maybe<TypeKeyPattern> decodePattern(uint32_t depth = 0) {
    if (depth > kMaximumPatternDepth || remainingNodes == 0) return zc::none;
    --remainingNodes;
    auto tag = decoder.decodeUint8();
    if (tag == zc::none) return zc::none;
    ZC_IF_SOME(value, tag) {
      switch (static_cast<TypeKeyPatternTag>(value)) {
        case TypeKeyPatternTag::Primitive:
          return decodePrimitive();
        case TypeKeyPatternTag::Tuple:
          return decodeTuple(depth);
        case TypeKeyPatternTag::Object:
          return decodeObject(depth);
        case TypeKeyPatternTag::DynamicArray:
          return decodeUnary(depth, &TypeKeyPattern::dynamicArray);
        case TypeKeyPatternTag::Slice:
          return decodeUnary(depth, &TypeKeyPattern::slice);
        case TypeKeyPatternTag::FixedArray:
          return decodeFixedArray(depth);
        case TypeKeyPatternTag::Function:
          return decodeFunction(depth);
        case TypeKeyPatternTag::Nominal:
          return decodeNominal(depth);
        case TypeKeyPatternTag::TypeParameter:
          return decodeTypeParameter();
        case TypeKeyPatternTag::Union:
          return decodeCollection(depth, &TypeKeyPattern::unionOf);
        case TypeKeyPatternTag::Intersection:
          return decodeCollection(depth, &TypeKeyPattern::intersection);
        case TypeKeyPatternTag::Reference:
          return decodeQualifiedUnary(depth, &TypeKeyPattern::reference);
        case TypeKeyPatternTag::RawPointer:
          return decodeQualifiedUnary(depth, &TypeKeyPattern::rawPointer);
        case TypeKeyPatternTag::Existential:
          return decodeExistential(depth);
        case TypeKeyPatternTag::InterfaceBound:
          return decodeInterfaceBound(depth);
        case TypeKeyPatternTag::InterfaceSelf:
          return decodeInterfaceSelf();
        case TypeKeyPatternTag::Parameter:
          return decodeParameter();
      }
    }
    return zc::none;
  }

  zc::Maybe<PatternInterfaceInstantiation> decodePatternInterface(uint32_t depth = 0) {
    auto interface = decodeDefinition();
    if (interface == zc::none) return zc::none;
    auto arguments = decodePatternSequence(depth);
    if (arguments == zc::none) return zc::none;
    ZC_IF_SOME(interfaceValue, interface) {
      ZC_IF_SOME(argumentValues, arguments) {
        return PatternInterfaceInstantiation{interfaceValue, zc::mv(argumentValues)};
      }
    }
    return zc::none;
  }

private:
  static constexpr uint32_t kMaximumPatternDepth = 256;
  static constexpr uint64_t kMaximumPatternNodes = 65536;

  using UnaryFactory = TypeKeyPattern (*)(TypeKeyPattern&&);
  using QualifiedUnaryFactory = TypeKeyPattern (*)(Mutability, TypeKeyPattern&&);
  using CollectionFactory = TypeKeyPattern (*)(zc::Vector<TypeKeyPattern>&&);

  zc::Maybe<TypeKeyPattern> decodePrimitive() {
    auto kind = decoder.decodeUint8();
    ZC_IF_SOME(value, kind) {
      const auto decoded = static_cast<PrimitiveKind>(value);
      if (isKnownEnum(decoded, PrimitiveKind::I8, PrimitiveKind::Null)) {
        return TypeKeyPattern::primitive(decoded);
      }
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeTuple(uint32_t depth) {
    auto elements = decodePatternSequence(depth);
    ZC_IF_SOME(values, elements) { return TypeKeyPattern::tuple(zc::mv(values)); }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeObject(uint32_t depth) {
    auto count = decoder.decodeSequenceSize(kMaximumPatternNodes);
    if (count == zc::none) return zc::none;
    ZC_IF_SOME(size, count) {
      zc::Vector<PatternObjectField> fields(size);
      for (uint64_t index = 0; index < size; ++index) {
        auto name = identity::SemanticIdentifier::decodeCanonical(decoder);
        auto type = decodePattern(depth + 1);
        auto mutability = decodeMutability();
        auto presence = decodeFieldPresence();
        if (name == zc::none || type == zc::none || mutability == zc::none ||
            presence == zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(nameValue, name) {
          ZC_IF_SOME(typeValue, type) {
            ZC_IF_SOME(mutabilityValue, mutability) {
              ZC_IF_SOME(presenceValue, presence) {
                fields.add(PatternObjectField{zc::mv(nameValue), zc::mv(typeValue), mutabilityValue,
                                              presenceValue});
              }
            }
          }
        }
      }
      return TypeKeyPattern::object(zc::mv(fields));
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeUnary(uint32_t depth, UnaryFactory factory) {
    auto child = decodePattern(depth + 1);
    ZC_IF_SOME(value, child) { return factory(zc::mv(value)); }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeFixedArray(uint32_t depth) {
    auto element = decodePattern(depth + 1);
    auto length = decoder.decodeUint64();
    if (element == zc::none || length == zc::none) return zc::none;
    ZC_IF_SOME(elementValue, element) {
      ZC_IF_SOME(lengthValue, length) {
        return TypeKeyPattern::fixedArray(zc::mv(elementValue), lengthValue);
      }
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeFunction(uint32_t depth) {
    auto parameters = decodePatternSequence(depth);
    auto success = decodePattern(depth + 1);
    auto optionalTag = decoder.decodeUint8();
    if (parameters == zc::none || success == zc::none || optionalTag == zc::none) {
      return zc::none;
    }
    zc::Maybe<TypeKeyPattern> raises;
    ZC_IF_SOME(value, optionalTag) {
      if (value == 0x01) {
        auto decodedRaises = decodePattern(depth + 1);
        if (decodedRaises == zc::none) return zc::none;
        ZC_IF_SOME(raisesValue, decodedRaises) { raises = zc::mv(raisesValue); }
      } else if (value != 0x00) {
        return zc::none;
      }
    }
    ZC_IF_SOME(parameterValues, parameters) {
      ZC_IF_SOME(successValue, success) {
        return TypeKeyPattern::function(
            PatternFunctionType{zc::mv(parameterValues), zc::mv(successValue), zc::mv(raises)});
      }
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeNominal(uint32_t depth) {
    auto definition = decodeDefinition();
    auto arguments = decodePatternSequence(depth);
    if (definition == zc::none || arguments == zc::none) return zc::none;
    ZC_IF_SOME(definitionValue, definition) {
      ZC_IF_SOME(argumentValues, arguments) {
        return TypeKeyPattern::nominal(definitionValue, zc::mv(argumentValues));
      }
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeTypeParameter() {
    auto bytes = decoder.decodeBytes(32);
    if (bytes == zc::none) return zc::none;
    ZC_IF_SOME(value, bytes) {
      auto key = identity::GenericParameterKey::fromBytes(value.asPtr());
      if (key == zc::none) return zc::none;
      ZC_IF_SOME(keyValue, key) {
        if (identities.genericParameter(keyValue) == zc::none) return zc::none;
        return TypeKeyPattern::typeParameter(zc::mv(keyValue));
      }
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeCollection(uint32_t depth, CollectionFactory factory) {
    auto values = decodePatternSequence(depth);
    ZC_IF_SOME(decoded, values) { return factory(zc::mv(decoded)); }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeQualifiedUnary(uint32_t depth, QualifiedUnaryFactory factory) {
    auto mutability = decodeMutability();
    auto child = decodePattern(depth + 1);
    if (mutability == zc::none || child == zc::none) return zc::none;
    ZC_IF_SOME(mutabilityValue, mutability) {
      ZC_IF_SOME(childValue, child) { return factory(mutabilityValue, zc::mv(childValue)); }
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeExistential(uint32_t depth) {
    auto principal = decodeExistentialInterface(depth);
    auto additional = decodeExistentialInterfaces(depth);
    auto markers = decodeDefinitions();
    auto bindings = decodeAssociatedBindings(depth);
    if (principal == zc::none || additional == zc::none || markers == zc::none ||
        bindings == zc::none) {
      return zc::none;
    }
    ZC_IF_SOME(principalValue, principal) {
      ZC_IF_SOME(additionalValues, additional) {
        ZC_IF_SOME(markerValues, markers) {
          ZC_IF_SOME(bindingValues, bindings) {
            return TypeKeyPattern::existential(
                PatternExistentialType{zc::mv(principalValue), zc::mv(additionalValues),
                                       zc::mv(markerValues), zc::mv(bindingValues)});
          }
        }
      }
    }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeInterfaceBound(uint32_t depth) {
    auto interface = decodePatternInterface(depth);
    ZC_IF_SOME(value, interface) { return TypeKeyPattern::interfaceBound(zc::mv(value)); }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeInterfaceSelf() {
    auto interface = decodeDefinition();
    ZC_IF_SOME(value, interface) { return TypeKeyPattern::interfaceSelf(value); }
    return zc::none;
  }

  zc::Maybe<TypeKeyPattern> decodeParameter() {
    auto index = decoder.decodeUint32();
    ZC_IF_SOME(value, index) { return TypeKeyPattern::parameter(value); }
    return zc::none;
  }

  zc::Maybe<zc::Vector<TypeKeyPattern>> decodePatternSequence(uint32_t depth) {
    auto count = decoder.decodeSequenceSize(kMaximumPatternNodes);
    if (count == zc::none) return zc::none;
    ZC_IF_SOME(size, count) {
      zc::Vector<TypeKeyPattern> patterns(size);
      for (uint64_t index = 0; index < size; ++index) {
        auto pattern = decodePattern(depth + 1);
        if (pattern == zc::none) return zc::none;
        ZC_IF_SOME(value, pattern) { patterns.add(zc::mv(value)); }
      }
      return patterns;
    }
    return zc::none;
  }

  zc::Maybe<PatternExistentialInterface> decodeExistentialInterface(uint32_t depth) {
    auto definition = decodeDefinition();
    auto arguments = decodePatternSequence(depth);
    if (definition == zc::none || arguments == zc::none) return zc::none;
    ZC_IF_SOME(definitionValue, definition) {
      ZC_IF_SOME(argumentValues, arguments) {
        return PatternExistentialInterface{definitionValue, zc::mv(argumentValues)};
      }
    }
    return zc::none;
  }

  zc::Maybe<zc::Vector<PatternExistentialInterface>> decodeExistentialInterfaces(uint32_t depth) {
    auto count = decoder.decodeSequenceSize(kMaximumPatternNodes);
    if (count == zc::none) return zc::none;
    ZC_IF_SOME(size, count) {
      zc::Vector<PatternExistentialInterface> interfaces(size);
      for (uint64_t index = 0; index < size; ++index) {
        auto interface = decodeExistentialInterface(depth);
        if (interface == zc::none) return zc::none;
        ZC_IF_SOME(value, interface) { interfaces.add(zc::mv(value)); }
      }
      return interfaces;
    }
    return zc::none;
  }

  zc::Maybe<zc::Vector<identity::DefId>> decodeDefinitions() {
    auto count = decoder.decodeSequenceSize(kMaximumPatternNodes);
    if (count == zc::none) return zc::none;
    ZC_IF_SOME(size, count) {
      zc::Vector<identity::DefId> definitions(size);
      for (uint64_t index = 0; index < size; ++index) {
        auto definition = decodeDefinition();
        if (definition == zc::none) return zc::none;
        ZC_IF_SOME(value, definition) { definitions.add(value); }
      }
      return definitions;
    }
    return zc::none;
  }

  zc::Maybe<zc::Vector<PatternAssociatedTypeBinding>> decodeAssociatedBindings(uint32_t depth) {
    auto count = decoder.decodeSequenceSize(kMaximumPatternNodes);
    if (count == zc::none) return zc::none;
    ZC_IF_SOME(size, count) {
      zc::Vector<PatternAssociatedTypeBinding> bindings(size);
      for (uint64_t index = 0; index < size; ++index) {
        auto associated = decodeDefinition();
        auto type = decodePattern(depth + 1);
        if (associated == zc::none || type == zc::none) return zc::none;
        ZC_IF_SOME(associatedValue, associated) {
          ZC_IF_SOME(typeValue, type) {
            bindings.add(PatternAssociatedTypeBinding{associatedValue, zc::mv(typeValue)});
          }
        }
      }
      return bindings;
    }
    return zc::none;
  }

  zc::Maybe<identity::DefId> decodeDefinition() {
    auto bytes = decoder.decodeBytes(32);
    if (bytes == zc::none) return zc::none;
    ZC_IF_SOME(value, bytes) {
      auto key = identity::DefinitionKey::fromBytes(value.asPtr());
      ZC_IF_SOME(keyValue, key) {
        ZC_IF_SOME(entry, identities.definition(keyValue)) { return entry.handle(); }
      }
    }
    return zc::none;
  }

  zc::Maybe<Mutability> decodeMutability() {
    auto value = decoder.decodeUint8();
    ZC_IF_SOME(encoded, value) {
      const auto decoded = static_cast<Mutability>(encoded);
      if (isKnownEnum(decoded, Mutability::Const, Mutability::Mutable)) return decoded;
    }
    return zc::none;
  }

  zc::Maybe<FieldPresence> decodeFieldPresence() {
    auto value = decoder.decodeUint8();
    ZC_IF_SOME(encoded, value) {
      const auto decoded = static_cast<FieldPresence>(encoded);
      if (isKnownEnum(decoded, FieldPresence::Required, FieldPresence::Optional)) return decoded;
    }
    return zc::none;
  }

  identity::CanonicalDecoder& decoder;
  const CheckerIdentityAuthority& identities;
  uint64_t remainingNodes = kMaximumPatternNodes;
};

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
    return SemanticSignaturePayload(ValueSignature{
        source.type, source.mutability, source.hasInitializer, zc::mv(constantValue), source.abi});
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

namespace {

struct PatternPrimitive final {
  PrimitiveKind kind;
};
struct PatternTuple final {
  zc::Vector<TypeKeyPattern> elements;
};
struct PatternObject final {
  zc::Vector<PatternObjectField> fields;
};
struct PatternDynamicArray final {
  TypeKeyPattern element;
};
struct PatternSlice final {
  TypeKeyPattern element;
};
struct PatternFixedArray final {
  TypeKeyPattern element;
  uint64_t length;
};
struct PatternFunction final {
  PatternFunctionType function;
};
struct PatternNominal final {
  identity::DefId definition;
  zc::Vector<TypeKeyPattern> arguments;
};
struct PatternTypeParameter final {
  identity::GenericParameterKey parameter;
};
struct PatternUnion final {
  zc::Vector<TypeKeyPattern> alternatives;
};
struct PatternIntersection final {
  zc::Vector<TypeKeyPattern> conjuncts;
};
struct PatternReference final {
  Mutability mutability;
  TypeKeyPattern referent;
};
struct PatternRawPointer final {
  Mutability mutability;
  TypeKeyPattern pointee;
};
struct PatternExistential final {
  PatternExistentialType existential;
};
struct PatternInterfaceBound final {
  PatternInterfaceInstantiation interface;
};
struct PatternInterfaceSelf final {
  identity::DefId interface;
};
struct PatternParameter final {
  uint32_t index;
};

zc::Vector<TypeKeyPattern> clonePatterns(zc::ArrayPtr<const TypeKeyPattern> values) {
  zc::Vector<TypeKeyPattern> result(values.size());
  for (const auto& value : values) { result.add(value.clone()); }
  return result;
}

PatternInterfaceInstantiation clonePatternInterface(const PatternInterfaceInstantiation& value) {
  return PatternInterfaceInstantiation{value.interface, clonePatterns(value.arguments.asPtr())};
}

PatternExistentialInterface clonePatternExistentialInterface(
    const PatternExistentialInterface& value) {
  return PatternExistentialInterface{value.definition, clonePatterns(value.arguments.asPtr())};
}

PatternExistentialType clonePatternExistential(const PatternExistentialType& value) {
  zc::Vector<PatternExistentialInterface> additional(value.additionalInterfaces.size());
  for (const auto& interface : value.additionalInterfaces) {
    additional.add(clonePatternExistentialInterface(interface));
  }
  zc::Vector<PatternAssociatedTypeBinding> associated(value.associatedBindings.size());
  for (const auto& binding : value.associatedBindings) {
    associated.add(PatternAssociatedTypeBinding{binding.associated, binding.type.clone()});
  }
  return PatternExistentialType{clonePatternExistentialInterface(value.principal),
                                zc::mv(additional), clonePlainVector(value.markers.asPtr()),
                                zc::mv(associated)};
}

}  // namespace

struct TypeKeyPattern::Impl final {
  explicit Impl(PatternPrimitive value) : value(value) {}
  explicit Impl(PatternTuple&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternObject&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternDynamicArray&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternSlice&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternFixedArray&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternFunction&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternNominal&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternTypeParameter&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternUnion&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternIntersection&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternReference&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternRawPointer&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternExistential&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternInterfaceBound&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternInterfaceSelf value) : value(value) {}
  explicit Impl(PatternParameter value) : value(value) {}

  zc::OneOf<PatternPrimitive, PatternTuple, PatternObject, PatternDynamicArray, PatternSlice,
            PatternFixedArray, PatternFunction, PatternNominal, PatternTypeParameter, PatternUnion,
            PatternIntersection, PatternReference, PatternRawPointer, PatternExistential,
            PatternInterfaceBound, PatternInterfaceSelf, PatternParameter>
      value;
};

TypeKeyPattern::TypeKeyPattern(zc::Own<Impl>&& input) noexcept : impl(zc::mv(input)) {}
TypeKeyPattern::~TypeKeyPattern() noexcept(false) = default;
TypeKeyPattern::TypeKeyPattern(TypeKeyPattern&&) noexcept = default;
TypeKeyPattern& TypeKeyPattern::operator=(TypeKeyPattern&&) noexcept = default;

TypeKeyPattern TypeKeyPattern::primitive(PrimitiveKind kind) {
  return TypeKeyPattern(zc::heap<Impl>(PatternPrimitive{kind}));
}
TypeKeyPattern TypeKeyPattern::tuple(zc::Vector<TypeKeyPattern>&& elements) {
  return TypeKeyPattern(zc::heap<Impl>(PatternTuple{zc::mv(elements)}));
}
TypeKeyPattern TypeKeyPattern::object(zc::Vector<PatternObjectField>&& fields) {
  return TypeKeyPattern(zc::heap<Impl>(PatternObject{zc::mv(fields)}));
}
TypeKeyPattern TypeKeyPattern::dynamicArray(TypeKeyPattern&& element) {
  return TypeKeyPattern(zc::heap<Impl>(PatternDynamicArray{zc::mv(element)}));
}
TypeKeyPattern TypeKeyPattern::slice(TypeKeyPattern&& element) {
  return TypeKeyPattern(zc::heap<Impl>(PatternSlice{zc::mv(element)}));
}
TypeKeyPattern TypeKeyPattern::fixedArray(TypeKeyPattern&& element, uint64_t length) {
  return TypeKeyPattern(zc::heap<Impl>(PatternFixedArray{zc::mv(element), length}));
}
TypeKeyPattern TypeKeyPattern::function(PatternFunctionType&& function) {
  return TypeKeyPattern(zc::heap<Impl>(PatternFunction{zc::mv(function)}));
}
TypeKeyPattern TypeKeyPattern::nominal(identity::DefId definition,
                                       zc::Vector<TypeKeyPattern>&& arguments) {
  return TypeKeyPattern(zc::heap<Impl>(PatternNominal{definition, zc::mv(arguments)}));
}
TypeKeyPattern TypeKeyPattern::typeParameter(identity::GenericParameterKey&& parameter) {
  return TypeKeyPattern(zc::heap<Impl>(PatternTypeParameter{zc::mv(parameter)}));
}
TypeKeyPattern TypeKeyPattern::unionOf(zc::Vector<TypeKeyPattern>&& alternatives) {
  return TypeKeyPattern(zc::heap<Impl>(PatternUnion{zc::mv(alternatives)}));
}
TypeKeyPattern TypeKeyPattern::intersection(zc::Vector<TypeKeyPattern>&& conjuncts) {
  return TypeKeyPattern(zc::heap<Impl>(PatternIntersection{zc::mv(conjuncts)}));
}
TypeKeyPattern TypeKeyPattern::reference(Mutability mutability, TypeKeyPattern&& referent) {
  return TypeKeyPattern(zc::heap<Impl>(PatternReference{mutability, zc::mv(referent)}));
}
TypeKeyPattern TypeKeyPattern::rawPointer(Mutability mutability, TypeKeyPattern&& pointee) {
  return TypeKeyPattern(zc::heap<Impl>(PatternRawPointer{mutability, zc::mv(pointee)}));
}
TypeKeyPattern TypeKeyPattern::existential(PatternExistentialType&& existential) {
  return TypeKeyPattern(zc::heap<Impl>(PatternExistential{zc::mv(existential)}));
}
TypeKeyPattern TypeKeyPattern::interfaceBound(PatternInterfaceInstantiation&& interface) {
  return TypeKeyPattern(zc::heap<Impl>(PatternInterfaceBound{zc::mv(interface)}));
}
TypeKeyPattern TypeKeyPattern::interfaceSelf(identity::DefId interface) {
  return TypeKeyPattern(zc::heap<Impl>(PatternInterfaceSelf{interface}));
}
TypeKeyPattern TypeKeyPattern::parameter(uint32_t index) {
  return TypeKeyPattern(zc::heap<Impl>(PatternParameter{index}));
}

TypeKeyPatternTag TypeKeyPattern::tag() const noexcept {
  const auto& value = impl->value;
  if (value.is<PatternPrimitive>()) return TypeKeyPatternTag::Primitive;
  if (value.is<PatternTuple>()) return TypeKeyPatternTag::Tuple;
  if (value.is<PatternObject>()) return TypeKeyPatternTag::Object;
  if (value.is<PatternDynamicArray>()) return TypeKeyPatternTag::DynamicArray;
  if (value.is<PatternSlice>()) return TypeKeyPatternTag::Slice;
  if (value.is<PatternFixedArray>()) return TypeKeyPatternTag::FixedArray;
  if (value.is<PatternFunction>()) return TypeKeyPatternTag::Function;
  if (value.is<PatternNominal>()) return TypeKeyPatternTag::Nominal;
  if (value.is<PatternTypeParameter>()) return TypeKeyPatternTag::TypeParameter;
  if (value.is<PatternUnion>()) return TypeKeyPatternTag::Union;
  if (value.is<PatternIntersection>()) return TypeKeyPatternTag::Intersection;
  if (value.is<PatternReference>()) return TypeKeyPatternTag::Reference;
  if (value.is<PatternRawPointer>()) return TypeKeyPatternTag::RawPointer;
  if (value.is<PatternExistential>()) return TypeKeyPatternTag::Existential;
  if (value.is<PatternInterfaceBound>()) return TypeKeyPatternTag::InterfaceBound;
  if (value.is<PatternInterfaceSelf>()) return TypeKeyPatternTag::InterfaceSelf;
  return TypeKeyPatternTag::Parameter;
}

TypeKeyPattern TypeKeyPattern::clone() const {
  const auto& value = impl->value;
  if (value.is<PatternPrimitive>()) return primitive(value.get<PatternPrimitive>().kind);
  if (value.is<PatternTuple>())
    return tuple(clonePatterns(value.get<PatternTuple>().elements.asPtr()));
  if (value.is<PatternObject>()) {
    zc::Vector<PatternObjectField> fields(value.get<PatternObject>().fields.size());
    for (const auto& field : value.get<PatternObject>().fields) {
      fields.add(PatternObjectField{field.name.clone(), field.type.clone(), field.mutability,
                                    field.presence});
    }
    return object(zc::mv(fields));
  }
  if (value.is<PatternDynamicArray>()) {
    return dynamicArray(value.get<PatternDynamicArray>().element.clone());
  }
  if (value.is<PatternSlice>()) return slice(value.get<PatternSlice>().element.clone());
  if (value.is<PatternFixedArray>()) {
    const auto& source = value.get<PatternFixedArray>();
    return fixedArray(source.element.clone(), source.length);
  }
  if (value.is<PatternFunction>()) {
    const auto& source = value.get<PatternFunction>().function;
    zc::Maybe<TypeKeyPattern> raises;
    ZC_IF_SOME(value, source.raises) { raises = value.clone(); }
    return function(PatternFunctionType{clonePatterns(source.parameters.asPtr()),
                                        source.success.clone(), zc::mv(raises)});
  }
  if (value.is<PatternNominal>()) {
    const auto& source = value.get<PatternNominal>();
    return nominal(source.definition, clonePatterns(source.arguments.asPtr()));
  }
  if (value.is<PatternTypeParameter>()) {
    return typeParameter(value.get<PatternTypeParameter>().parameter.clone());
  }
  if (value.is<PatternUnion>()) {
    return unionOf(clonePatterns(value.get<PatternUnion>().alternatives.asPtr()));
  }
  if (value.is<PatternIntersection>()) {
    return intersection(clonePatterns(value.get<PatternIntersection>().conjuncts.asPtr()));
  }
  if (value.is<PatternReference>()) {
    const auto& source = value.get<PatternReference>();
    return reference(source.mutability, source.referent.clone());
  }
  if (value.is<PatternRawPointer>()) {
    const auto& source = value.get<PatternRawPointer>();
    return rawPointer(source.mutability, source.pointee.clone());
  }
  if (value.is<PatternExistential>()) {
    return existential(clonePatternExistential(value.get<PatternExistential>().existential));
  }
  if (value.is<PatternInterfaceBound>()) {
    return interfaceBound(clonePatternInterface(value.get<PatternInterfaceBound>().interface));
  }
  if (value.is<PatternInterfaceSelf>()) {
    return interfaceSelf(value.get<PatternInterfaceSelf>().interface);
  }
  return parameter(value.get<PatternParameter>().index);
}

ImplPattern ImplPattern::clone() const {
  return ImplPattern{clonePatternInterface(interface), self.clone()};
}

TypeKeyPatternKey::TypeKeyPatternKey(zc::Array<uint8_t>&& bytes, TypeKeyPattern&& pattern) noexcept
    : value(zc::mv(bytes)), decoded(zc::heap<TypeKeyPattern>(zc::mv(pattern))) {}
zc::ArrayPtr<const uint8_t> TypeKeyPatternKey::bytes() const noexcept { return value.asPtr(); }
TypeKeyPatternKey TypeKeyPatternKey::clone() const {
  return TypeKeyPatternKey(zc::heapArray<uint8_t>(value.asPtr()), decoded->clone());
}

ImplPatternKey::ImplPatternKey(zc::Array<uint8_t>&& bytes, ImplPattern&& pattern) noexcept
    : value(zc::mv(bytes)), decoded(zc::heap<ImplPattern>(zc::mv(pattern))) {}
zc::ArrayPtr<const uint8_t> ImplPatternKey::bytes() const noexcept { return value.asPtr(); }
ImplPatternKey ImplPatternKey::clone() const {
  return ImplPatternKey(zc::heapArray<uint8_t>(value.asPtr()), decoded->clone());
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
  return MarkerComponentStep(value.get<EnumVariantPayloadStep>());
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
  encoder.encodeUint8(0x06);
  const auto& payload = value.get<EnumVariantPayloadStep>();
  if (!encodeDefinition(encoder, payload.variant, ordinal)) return false;
  encoder.encodeUint32(payload.index);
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
    if ((definitionKind == identity::DefinitionKind::Constant) !=
        (binding.constantValue != zc::none)) {
      invalidFact = true;
      return false;
    }
    if (definitionKind == identity::DefinitionKind::Constant &&
        (!binding.hasInitializer || binding.mutability != Mutability::Const)) {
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
    return encodeOptionalEnum(encoder, binding.abi, ExternAbi::Cdecl, ExternAbi::ZomNative);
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

bool SignatureFactsCanonicalCodec::encodePatternInterface(
    identity::CanonicalEncoder& encoder, const PatternInterfaceInstantiation& interface,
    const CheckerIdentityAuthority& identities) {
  ZC_IF_SOME(entry, identities.definition(interface.interface)) {
    entry.key().encode(encoder);
  } else {
    return false;
  }
  encoder.encodeSequenceSize(interface.arguments.size());
  for (const auto& argument : interface.arguments) {
    if (!encodePattern(encoder, argument, identities)) return false;
  }
  return true;
}

bool SignatureFactsCanonicalCodec::encodePattern(identity::CanonicalEncoder& encoder,
                                                 const TypeKeyPattern& pattern,
                                                 const CheckerIdentityAuthority& identities) {
  const auto& value = pattern.impl->value;
  const auto encodeDefinition = [&](identity::CanonicalEncoder& target,
                                    identity::DefId definition) {
    ZC_IF_SOME(entry, identities.definition(definition)) {
      entry.key().encode(target);
      return true;
    }
    return false;
  };
  const auto encodePatternSequence = [&](identity::CanonicalEncoder& target,
                                         zc::ArrayPtr<const TypeKeyPattern> patterns) {
    target.encodeSequenceSize(patterns.size());
    for (const auto& item : patterns) {
      if (!encodePattern(target, item, identities)) return false;
    }
    return true;
  };
  if (value.is<PatternPrimitive>()) {
    const auto kind = value.get<PatternPrimitive>().kind;
    if (!isKnownEnum(kind, PrimitiveKind::I8, PrimitiveKind::Null)) return false;
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Primitive));
    encoder.encodeUint8(static_cast<uint8_t>(kind));
    return true;
  }
  if (value.is<PatternTuple>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Tuple));
    return encodePatternSequence(encoder, value.get<PatternTuple>().elements.asPtr());
  }
  if (value.is<PatternObject>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Object));
    const auto& fields = value.get<PatternObject>().fields;
    zc::Vector<zc::Array<uint8_t>> keys(fields.size());
    zc::Vector<zc::Array<uint8_t>> records(fields.size());
    for (const auto& field : fields) {
      if (!isKnownEnum(field.mutability, Mutability::Const, Mutability::Mutable) ||
          !isKnownEnum(field.presence, FieldPresence::Required, FieldPresence::Optional)) {
        return false;
      }
      identity::CanonicalEncoder key;
      field.name.encode(key);
      keys.add(key.finish());
      identity::CanonicalEncoder item;
      field.name.encode(item);
      if (!encodePattern(item, field.type, identities)) return false;
      item.encodeUint8(static_cast<uint8_t>(field.mutability));
      item.encodeUint8(static_cast<uint8_t>(field.presence));
      records.add(item.finish());
    }
    for (size_t index = 1; index < keys.size(); ++index) {
      if (!lessBytes(keys[index - 1].asPtr(), keys[index].asPtr())) return false;
    }
    encoder.encodeSequenceSize(records.size());
    for (const auto& record : records) { encodeRaw(encoder, record.asPtr()); }
    return true;
  }
  if (value.is<PatternDynamicArray>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::DynamicArray));
    return encodePattern(encoder, value.get<PatternDynamicArray>().element, identities);
  }
  if (value.is<PatternSlice>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Slice));
    return encodePattern(encoder, value.get<PatternSlice>().element, identities);
  }
  if (value.is<PatternFixedArray>()) {
    const auto& fixed = value.get<PatternFixedArray>();
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::FixedArray));
    if (!encodePattern(encoder, fixed.element, identities)) return false;
    encoder.encodeUint64(fixed.length);
    return true;
  }
  if (value.is<PatternFunction>()) {
    const auto& function = value.get<PatternFunction>().function;
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Function));
    if (!encodePatternSequence(encoder, function.parameters.asPtr()) ||
        !encodePattern(encoder, function.success, identities)) {
      return false;
    }
    if (function.raises == zc::none) {
      encoder.encodeNone();
      return true;
    }
    encoder.encodeSome();
    ZC_IF_SOME(raises, function.raises) { return encodePattern(encoder, raises, identities); }
    return false;
  }
  if (value.is<PatternNominal>()) {
    const auto& nominal = value.get<PatternNominal>();
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Nominal));
    return encodeDefinition(encoder, nominal.definition) &&
           encodePatternSequence(encoder, nominal.arguments.asPtr());
  }
  if (value.is<PatternTypeParameter>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::TypeParameter));
    const auto& parameter = value.get<PatternTypeParameter>().parameter;
    if (identities.genericParameter(parameter) == zc::none) return false;
    parameter.encode(encoder);
    return true;
  }
  const auto encodeSortedPatterns = [&](identity::CanonicalEncoder& target,
                                        zc::ArrayPtr<const TypeKeyPattern> patterns) {
    zc::Vector<zc::Array<uint8_t>> records(patterns.size());
    for (const auto& item : patterns) {
      identity::CanonicalEncoder encoded;
      if (!encodePattern(encoded, item, identities)) return false;
      records.add(encoded.finish());
    }
    for (size_t index = 1; index < records.size(); ++index) {
      if (!lessBytes(records[index - 1].asPtr(), records[index].asPtr())) return false;
    }
    target.encodeSequenceSize(records.size());
    for (const auto& record : records) { encodeRaw(target, record.asPtr()); }
    return true;
  };
  if (value.is<PatternUnion>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Union));
    return encodeSortedPatterns(encoder, value.get<PatternUnion>().alternatives.asPtr());
  }
  if (value.is<PatternIntersection>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Intersection));
    return encodeSortedPatterns(encoder, value.get<PatternIntersection>().conjuncts.asPtr());
  }
  if (value.is<PatternReference>()) {
    const auto& reference = value.get<PatternReference>();
    if (!isKnownEnum(reference.mutability, Mutability::Const, Mutability::Mutable)) return false;
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Reference));
    encoder.encodeUint8(static_cast<uint8_t>(reference.mutability));
    return encodePattern(encoder, reference.referent, identities);
  }
  if (value.is<PatternRawPointer>()) {
    const auto& pointer = value.get<PatternRawPointer>();
    if (!isKnownEnum(pointer.mutability, Mutability::Const, Mutability::Mutable)) return false;
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::RawPointer));
    encoder.encodeUint8(static_cast<uint8_t>(pointer.mutability));
    return encodePattern(encoder, pointer.pointee, identities);
  }
  if (value.is<PatternExistential>()) {
    const auto& existential = value.get<PatternExistential>().existential;
    const auto encodeExistentialInterface = [&](identity::CanonicalEncoder& target,
                                                const PatternExistentialInterface& interface) {
      return encodeDefinition(target, interface.definition) &&
             encodePatternSequence(target, interface.arguments.asPtr());
    };
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Existential));
    if (!encodeExistentialInterface(encoder, existential.principal)) return false;
    zc::Vector<zc::Array<uint8_t>> interfaces(existential.additionalInterfaces.size());
    for (const auto& interface : existential.additionalInterfaces) {
      identity::CanonicalEncoder item;
      if (!encodeExistentialInterface(item, interface)) return false;
      interfaces.add(item.finish());
    }
    for (size_t index = 1; index < interfaces.size(); ++index) {
      if (!lessBytes(interfaces[index - 1].asPtr(), interfaces[index].asPtr())) return false;
    }
    encoder.encodeSequenceSize(interfaces.size());
    for (const auto& item : interfaces) { encodeRaw(encoder, item.asPtr()); }
    zc::Vector<zc::Array<uint8_t>> markers(existential.markers.size());
    for (const auto marker : existential.markers) {
      identity::CanonicalEncoder item;
      if (!encodeDefinition(item, marker)) return false;
      markers.add(item.finish());
    }
    for (size_t index = 1; index < markers.size(); ++index) {
      if (!lessBytes(markers[index - 1].asPtr(), markers[index].asPtr())) return false;
    }
    encoder.encodeSequenceSize(markers.size());
    for (const auto& item : markers) { encodeRaw(encoder, item.asPtr()); }
    zc::Vector<zc::Array<uint8_t>> bindingKeys(existential.associatedBindings.size());
    zc::Vector<zc::Array<uint8_t>> bindings(existential.associatedBindings.size());
    for (const auto& binding : existential.associatedBindings) {
      identity::CanonicalEncoder key;
      if (!encodeDefinition(key, binding.associated)) return false;
      bindingKeys.add(key.finish());
      identity::CanonicalEncoder item;
      if (!encodeDefinition(item, binding.associated) ||
          !encodePattern(item, binding.type, identities)) {
        return false;
      }
      bindings.add(item.finish());
    }
    for (size_t index = 1; index < bindingKeys.size(); ++index) {
      if (!lessBytes(bindingKeys[index - 1].asPtr(), bindingKeys[index].asPtr())) return false;
    }
    encoder.encodeSequenceSize(bindings.size());
    for (const auto& item : bindings) { encodeRaw(encoder, item.asPtr()); }
    return true;
  }
  if (value.is<PatternInterfaceBound>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::InterfaceBound));
    return encodePatternInterface(encoder, value.get<PatternInterfaceBound>().interface,
                                  identities);
  }
  if (value.is<PatternInterfaceSelf>()) {
    encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::InterfaceSelf));
    return encodeDefinition(encoder, value.get<PatternInterfaceSelf>().interface);
  }
  encoder.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Parameter));
  encoder.encodeUint32(value.get<PatternParameter>().index);
  return true;
}

zc::Maybe<TypeKeyPatternKey> SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
    const TypeKeyPattern& pattern, const CheckerIdentityAuthority& identities) {
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.type-key-pattern"_zcc);
  encoder.encodeUint8(0);
  if (!encodePattern(encoder, pattern, identities)) { return zc::none; }
  return TypeKeyPatternKey(encoder.finish(), pattern.clone());
}

zc::Maybe<TypeKeyPatternKey> SignatureFactsCanonicalCodec::decodeTypeKeyPatternKey(
    zc::ArrayPtr<const uint8_t> bytes, const CheckerIdentityAuthority& identities) {
  identity::CanonicalDecoder decoder(bytes);
  if (!decodeAscii(decoder, "zom.type-key-pattern"_zcc)) return zc::none;
  auto delimiter = decoder.decodeUint8();
  if (delimiter == zc::none) return zc::none;
  ZC_IF_SOME(value, delimiter) {
    if (value != 0x00) return zc::none;
  }
  PatternByteDecoder patternDecoder(decoder, identities);
  auto pattern = patternDecoder.decodePattern();
  if (pattern == zc::none || !decoder.finished()) return zc::none;
  ZC_IF_SOME(value, pattern) {
    auto result = makeTypeKeyPatternKey(value, identities);
    if (result == zc::none) return zc::none;
    ZC_IF_SOME(key, result) {
      if (sameBytes(key.bytes(), bytes)) return zc::mv(key);
    }
  }
  return zc::none;
}

bool SignatureFactsCanonicalCodec::typeKeyPatternKeyIsCanonical(
    const TypeKeyPatternKey& pattern, const CheckerIdentityAuthority& identities) {
  auto computed = makeTypeKeyPatternKey(*pattern.decoded, identities);
  if (computed == zc::none) return false;
  ZC_IF_SOME(value, computed) { return sameBytes(value.bytes(), pattern.bytes()); }
  return false;
}

zc::Maybe<ImplPatternKey> SignatureFactsCanonicalCodec::makeImplPatternKey(
    const ImplPattern& pattern, const CheckerIdentityAuthority& identities) {
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.impl-pattern"_zcc);
  encoder.encodeUint8(0);
  if (!encodePatternInterface(encoder, pattern.interface, identities) ||
      !encodePattern(encoder, pattern.self, identities)) {
    return zc::none;
  }
  return ImplPatternKey(encoder.finish(), pattern.clone());
}

zc::Maybe<ImplPatternKey> SignatureFactsCanonicalCodec::decodeImplPatternKey(
    zc::ArrayPtr<const uint8_t> bytes, const CheckerIdentityAuthority& identities) {
  identity::CanonicalDecoder decoder(bytes);
  if (!decodeAscii(decoder, "zom.impl-pattern"_zcc)) return zc::none;
  auto delimiter = decoder.decodeUint8();
  if (delimiter == zc::none) return zc::none;
  ZC_IF_SOME(value, delimiter) {
    if (value != 0x00) return zc::none;
  }
  PatternByteDecoder patternDecoder(decoder, identities);
  auto interface = patternDecoder.decodePatternInterface();
  auto self = patternDecoder.decodePattern();
  if (interface == zc::none || self == zc::none || !decoder.finished()) return zc::none;
  ZC_IF_SOME(interfaceValue, interface) {
    ZC_IF_SOME(selfValue, self) {
      const ImplPattern pattern{zc::mv(interfaceValue), zc::mv(selfValue)};
      auto result = makeImplPatternKey(pattern, identities);
      if (result == zc::none) return zc::none;
      ZC_IF_SOME(key, result) {
        if (sameBytes(key.bytes(), bytes)) return zc::mv(key);
      }
    }
  }
  return zc::none;
}

bool SignatureFactsCanonicalCodec::implPatternKeyIsCanonical(
    const ImplPatternKey& pattern, const CheckerIdentityAuthority& identities) {
  auto computed = makeImplPatternKey(*pattern.decoded, identities);
  if (computed == zc::none) return false;
  ZC_IF_SOME(value, computed) { return sameBytes(value.bytes(), pattern.bytes()); }
  return false;
}

bool SignatureFactsCanonicalCodec::implPatternIsPublishable(const ImplPatternKey& patternKey,
                                                            size_t genericParameterCount) noexcept {
  if (genericParameterCount > UINT32_MAX) return false;
  const auto& pattern = *patternKey.decoded;
  const auto& outer = pattern.self.impl->value;
  if (outer.is<PatternTypeParameter>() || outer.is<PatternInterfaceBound>() ||
      outer.is<PatternInterfaceSelf>()) {
    return false;
  }
  if ((outer.is<PatternTuple>() && outer.get<PatternTuple>().elements.size() > UINT32_MAX) ||
      (outer.is<PatternFunction>() &&
       outer.get<PatternFunction>().function.parameters.size() > UINT32_MAX) ||
      (outer.is<PatternUnion>() && outer.get<PatternUnion>().alternatives.size() > UINT32_MAX) ||
      (outer.is<PatternIntersection>() &&
       outer.get<PatternIntersection>().conjuncts.size() > UINT32_MAX)) {
    return false;
  }

  zc::Vector<uint8_t> occurrences(genericParameterCount);
  for (size_t index = 0; index < genericParameterCount; ++index) { occurrences.add(0); }
  const auto check = [&](auto&& self, const TypeKeyPattern& item, bool parameterForbidden) -> bool {
    const auto& value = item.impl->value;
    const auto checkSequence = [&](zc::ArrayPtr<const TypeKeyPattern> values,
                                   bool forbidden = false) {
      for (const auto& child : values) {
        if (!self(self, child, parameterForbidden || forbidden)) return false;
      }
      return true;
    };
    const auto checkInterface = [&](const PatternInterfaceInstantiation& interface) {
      return checkSequence(interface.arguments.asPtr(), false);
    };
    if (value.is<PatternParameter>()) {
      const auto index = value.get<PatternParameter>().index;
      if (parameterForbidden || index >= genericParameterCount) return false;
      occurrences[index] = 1;
      return true;
    }
    if (value.is<PatternTypeParameter>() || value.is<PatternInterfaceSelf>()) return false;
    if (value.is<PatternTuple>()) {
      return checkSequence(value.get<PatternTuple>().elements.asPtr(), false);
    }
    if (value.is<PatternObject>()) {
      for (const auto& field : value.get<PatternObject>().fields) {
        if (!self(self, field.type, parameterForbidden)) return false;
      }
      return true;
    }
    if (value.is<PatternDynamicArray>()) {
      return self(self, value.get<PatternDynamicArray>().element, parameterForbidden);
    }
    if (value.is<PatternSlice>()) {
      return self(self, value.get<PatternSlice>().element, parameterForbidden);
    }
    if (value.is<PatternFixedArray>()) {
      return self(self, value.get<PatternFixedArray>().element, parameterForbidden);
    }
    if (value.is<PatternFunction>()) {
      const auto& function = value.get<PatternFunction>().function;
      if (!checkSequence(function.parameters.asPtr(), false) ||
          !self(self, function.success, parameterForbidden)) {
        return false;
      }
      ZC_IF_SOME(raises, function.raises) { return self(self, raises, parameterForbidden); }
      return true;
    }
    if (value.is<PatternNominal>()) {
      return checkSequence(value.get<PatternNominal>().arguments.asPtr(), false);
    }
    if (value.is<PatternUnion>()) {
      return checkSequence(value.get<PatternUnion>().alternatives.asPtr(), true);
    }
    if (value.is<PatternIntersection>()) {
      return checkSequence(value.get<PatternIntersection>().conjuncts.asPtr(), true);
    }
    if (value.is<PatternReference>()) {
      return self(self, value.get<PatternReference>().referent, parameterForbidden);
    }
    if (value.is<PatternRawPointer>()) {
      return self(self, value.get<PatternRawPointer>().pointee, parameterForbidden);
    }
    if (value.is<PatternExistential>()) {
      const auto& existential = value.get<PatternExistential>().existential;
      bool principalSharesDefinition = false;
      for (const auto& interface : existential.additionalInterfaces) {
        if (interface.definition == existential.principal.definition) {
          principalSharesDefinition = true;
          break;
        }
      }
      if (!checkSequence(existential.principal.arguments.asPtr(), principalSharesDefinition)) {
        return false;
      }
      for (const auto& interface : existential.additionalInterfaces) {
        if (!checkSequence(interface.arguments.asPtr(), true)) return false;
      }
      for (const auto& binding : existential.associatedBindings) {
        if (!self(self, binding.type, parameterForbidden)) return false;
      }
      return true;
    }
    if (value.is<PatternInterfaceBound>()) {
      return checkInterface(value.get<PatternInterfaceBound>().interface);
    }
    return true;
  };
  if (!check(check, pattern.self, false)) return false;
  for (const auto& argument : pattern.interface.arguments) {
    if (!check(check, argument, false)) return false;
  }
  for (const auto occurrence : occurrences) {
    if (occurrence == 0) return false;
  }
  return true;
}

zc::Maybe<bool> SignatureFactsCanonicalCodec::implPatternsOverlap(
    const ImplPatternKey& leftKey, const ImplPatternKey& rightKey,
    const CheckerIdentityAuthority& identities) {
  struct TermNode final {
    bool variable;
    uint64_t variableKey;
    zc::Array<uint8_t> constructor;
    zc::Vector<uint32_t> children;
  };
  struct Equation final {
    uint32_t left;
    uint32_t right;
  };
  struct Binding final {
    uint64_t variable;
    uint32_t term;
  };

  if (!implPatternKeyIsCanonical(leftKey, identities) ||
      !implPatternKeyIsCanonical(rightKey, identities)) {
    return zc::none;
  }
  const auto& left = *leftKey.decoded;
  const auto& right = *rightKey.decoded;

  zc::Vector<TermNode> nodes;
  const auto encodeDefinition = [&](identity::CanonicalEncoder& encoder,
                                    identity::DefId definition) {
    ZC_IF_SOME(entry, identities.definition(definition)) {
      entry.key().encode(encoder);
      return true;
    }
    return false;
  };
  const auto encodeGenericParameter = [&](identity::CanonicalEncoder& encoder,
                                          const identity::GenericParameterKey& parameter) {
    if (identities.genericParameter(parameter) == zc::none) return false;
    parameter.encode(encoder);
    return true;
  };
  const auto publishNode = [&](identity::CanonicalEncoder& constructor,
                               zc::Vector<uint32_t>&& children) {
    const auto index = static_cast<uint32_t>(nodes.size());
    nodes.add(TermNode{false, 0, constructor.finish(), zc::mv(children)});
    return index;
  };
  const auto publishVariable = [&](uint32_t side, uint32_t parameter) {
    const auto index = static_cast<uint32_t>(nodes.size());
    nodes.add(TermNode{true, (static_cast<uint64_t>(side) << 32U) | parameter, zc::Array<uint8_t>(),
                       zc::Vector<uint32_t>()});
    return index;
  };

  const auto flattenPattern = [&](auto&& self, const TypeKeyPattern& pattern,
                                  uint32_t side) -> zc::Maybe<uint32_t> {
    const auto& value = pattern.impl->value;
    identity::CanonicalEncoder constructor;
    zc::Vector<uint32_t> children;
    const auto appendPatterns = [&](zc::ArrayPtr<const TypeKeyPattern> patterns) {
      constructor.encodeSequenceSize(patterns.size());
      for (const auto& child : patterns) {
        auto result = self(self, child, side);
        if (result == zc::none) return false;
        ZC_IF_SOME(index, result) { children.add(index); }
      }
      return true;
    };
    const auto appendInterface = [&](const PatternInterfaceInstantiation& interface) {
      return encodeDefinition(constructor, interface.interface) &&
             appendPatterns(interface.arguments.asPtr());
    };
    if (value.is<PatternParameter>()) {
      return publishVariable(side, value.get<PatternParameter>().index);
    }
    if (value.is<PatternPrimitive>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Primitive));
      constructor.encodeUint8(static_cast<uint8_t>(value.get<PatternPrimitive>().kind));
    } else if (value.is<PatternTuple>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Tuple));
      if (!appendPatterns(value.get<PatternTuple>().elements.asPtr())) return zc::none;
    } else if (value.is<PatternObject>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Object));
      const auto& fields = value.get<PatternObject>().fields;
      constructor.encodeSequenceSize(fields.size());
      for (const auto& field : fields) {
        field.name.encode(constructor);
        constructor.encodeUint8(static_cast<uint8_t>(field.mutability));
        constructor.encodeUint8(static_cast<uint8_t>(field.presence));
        auto child = self(self, field.type, side);
        if (child == zc::none) return zc::none;
        ZC_IF_SOME(index, child) { children.add(index); }
      }
    } else if (value.is<PatternDynamicArray>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::DynamicArray));
      auto child = self(self, value.get<PatternDynamicArray>().element, side);
      if (child == zc::none) return zc::none;
      ZC_IF_SOME(index, child) { children.add(index); }
    } else if (value.is<PatternSlice>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Slice));
      auto child = self(self, value.get<PatternSlice>().element, side);
      if (child == zc::none) return zc::none;
      ZC_IF_SOME(index, child) { children.add(index); }
    } else if (value.is<PatternFixedArray>()) {
      const auto& fixed = value.get<PatternFixedArray>();
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::FixedArray));
      constructor.encodeUint64(fixed.length);
      auto child = self(self, fixed.element, side);
      if (child == zc::none) return zc::none;
      ZC_IF_SOME(index, child) { children.add(index); }
    } else if (value.is<PatternFunction>()) {
      const auto& function = value.get<PatternFunction>().function;
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Function));
      if (!appendPatterns(function.parameters.asPtr())) return zc::none;
      auto success = self(self, function.success, side);
      if (success == zc::none) return zc::none;
      ZC_IF_SOME(index, success) { children.add(index); }
      if (function.raises == zc::none) {
        constructor.encodeNone();
      } else {
        constructor.encodeSome();
        ZC_IF_SOME(raises, function.raises) {
          auto child = self(self, raises, side);
          if (child == zc::none) return zc::none;
          ZC_IF_SOME(index, child) { children.add(index); }
        }
      }
    } else if (value.is<PatternNominal>()) {
      const auto& nominal = value.get<PatternNominal>();
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Nominal));
      if (!encodeDefinition(constructor, nominal.definition) ||
          !appendPatterns(nominal.arguments.asPtr())) {
        return zc::none;
      }
    } else if (value.is<PatternTypeParameter>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::TypeParameter));
      if (!encodeGenericParameter(constructor, value.get<PatternTypeParameter>().parameter)) {
        return zc::none;
      }
    } else if (value.is<PatternUnion>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Union));
      if (!appendPatterns(value.get<PatternUnion>().alternatives.asPtr())) return zc::none;
    } else if (value.is<PatternIntersection>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Intersection));
      if (!appendPatterns(value.get<PatternIntersection>().conjuncts.asPtr())) return zc::none;
    } else if (value.is<PatternReference>()) {
      const auto& reference = value.get<PatternReference>();
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Reference));
      constructor.encodeUint8(static_cast<uint8_t>(reference.mutability));
      auto child = self(self, reference.referent, side);
      if (child == zc::none) return zc::none;
      ZC_IF_SOME(index, child) { children.add(index); }
    } else if (value.is<PatternRawPointer>()) {
      const auto& pointer = value.get<PatternRawPointer>();
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::RawPointer));
      constructor.encodeUint8(static_cast<uint8_t>(pointer.mutability));
      auto child = self(self, pointer.pointee, side);
      if (child == zc::none) return zc::none;
      ZC_IF_SOME(index, child) { children.add(index); }
    } else if (value.is<PatternExistential>()) {
      const auto& existential = value.get<PatternExistential>().existential;
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::Existential));
      if (!encodeDefinition(constructor, existential.principal.definition) ||
          !appendPatterns(existential.principal.arguments.asPtr())) {
        return zc::none;
      }
      constructor.encodeSequenceSize(existential.additionalInterfaces.size());
      for (const auto& interface : existential.additionalInterfaces) {
        if (!encodeDefinition(constructor, interface.definition) ||
            !appendPatterns(interface.arguments.asPtr())) {
          return zc::none;
        }
      }
      constructor.encodeSequenceSize(existential.markers.size());
      for (const auto marker : existential.markers) {
        if (!encodeDefinition(constructor, marker)) return zc::none;
      }
      constructor.encodeSequenceSize(existential.associatedBindings.size());
      for (const auto& binding : existential.associatedBindings) {
        if (!encodeDefinition(constructor, binding.associated)) return zc::none;
        auto child = self(self, binding.type, side);
        if (child == zc::none) return zc::none;
        ZC_IF_SOME(index, child) { children.add(index); }
      }
    } else if (value.is<PatternInterfaceBound>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::InterfaceBound));
      if (!appendInterface(value.get<PatternInterfaceBound>().interface)) return zc::none;
    } else if (value.is<PatternInterfaceSelf>()) {
      constructor.encodeUint8(static_cast<uint8_t>(TypeKeyPatternTag::InterfaceSelf));
      if (!encodeDefinition(constructor, value.get<PatternInterfaceSelf>().interface)) {
        return zc::none;
      }
    } else {
      return zc::none;
    }
    return publishNode(constructor, zc::mv(children));
  };

  const auto flattenImpl = [&](const ImplPattern& pattern, uint32_t side) -> zc::Maybe<uint32_t> {
    identity::CanonicalEncoder constructor;
    constructor.encodeUint8(0x7f);
    if (!encodeDefinition(constructor, pattern.interface.interface)) return zc::none;
    constructor.encodeSequenceSize(pattern.interface.arguments.size());
    zc::Vector<uint32_t> children(pattern.interface.arguments.size() + 1);
    for (const auto& argument : pattern.interface.arguments) {
      auto child = flattenPattern(flattenPattern, argument, side);
      if (child == zc::none) return zc::none;
      ZC_IF_SOME(index, child) { children.add(index); }
    }
    auto self = flattenPattern(flattenPattern, pattern.self, side);
    if (self == zc::none) return zc::none;
    ZC_IF_SOME(index, self) { children.add(index); }
    return publishNode(constructor, zc::mv(children));
  };

  auto leftRoot = flattenImpl(left, 0);
  auto rightRoot = flattenImpl(right, 1);
  if (leftRoot == zc::none || rightRoot == zc::none) return zc::none;

  zc::Vector<Binding> bindings;
  const auto resolve = [&](uint32_t term) {
    uint32_t current = term;
    for (size_t depth = 0; depth <= nodes.size(); ++depth) {
      const auto& node = nodes[current];
      if (!node.variable) return current;
      zc::Maybe<uint32_t> replacement;
      for (const auto& binding : bindings) {
        if (binding.variable == node.variableKey) {
          replacement = binding.term;
          break;
        }
      }
      if (replacement == zc::none) return current;
      ZC_IF_SOME(value, replacement) { current = value; }
    }
    return current;
  };
  const auto occurs = [&](auto&& self, uint64_t variable, uint32_t term) -> bool {
    const uint32_t current = resolve(term);
    const auto& node = nodes[current];
    if (node.variable) return node.variableKey == variable;
    for (const auto child : node.children) {
      if (self(self, variable, child)) return true;
    }
    return false;
  };

  zc::Vector<Equation> pending;
  ZC_IF_SOME(leftValue, leftRoot) {
    ZC_IF_SOME(rightValue, rightRoot) { pending.add(Equation{leftValue, rightValue}); }
  }
  while (!pending.empty()) {
    const auto equation = pending.back();
    pending.removeLast();
    const uint32_t leftTerm = resolve(equation.left);
    const uint32_t rightTerm = resolve(equation.right);
    if (leftTerm == rightTerm) continue;
    const auto& leftNode = nodes[leftTerm];
    const auto& rightNode = nodes[rightTerm];
    if (leftNode.variable) {
      if (occurs(occurs, leftNode.variableKey, rightTerm)) return false;
      bindings.add(Binding{leftNode.variableKey, rightTerm});
      continue;
    }
    if (rightNode.variable) {
      if (occurs(occurs, rightNode.variableKey, leftTerm)) return false;
      bindings.add(Binding{rightNode.variableKey, leftTerm});
      continue;
    }
    if (!sameBytes(leftNode.constructor.asPtr(), rightNode.constructor.asPtr()) ||
        leftNode.children.size() != rightNode.children.size()) {
      return false;
    }
    for (size_t index = 0; index < leftNode.children.size(); ++index) {
      pending.add(Equation{leftNode.children[index], rightNode.children[index]});
    }
  }
  return true;
}

identity::DefId SignatureFactsCanonicalCodec::implPatternInterface(
    const ImplPatternKey& pattern) noexcept {
  return pattern.decoded->interface.interface;
}

zc::Maybe<CanonicalTypeHead> SignatureFactsCanonicalCodec::implPatternHead(
    const ImplPatternKey& pattern) noexcept {
  const auto& value = pattern.decoded->self.impl->value;
  if (value.is<PatternParameter>()) return CanonicalTypeHead(BlanketTypeHead{});
  if (value.is<PatternPrimitive>()) {
    return CanonicalTypeHead(PrimitiveTypeHead{value.get<PatternPrimitive>().kind});
  }
  if (value.is<PatternTuple>()) {
    const auto size = value.get<PatternTuple>().elements.size();
    if (size > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(TupleTypeHead{static_cast<uint32_t>(size)});
  }
  if (value.is<PatternObject>()) return CanonicalTypeHead(ObjectTypeHead{});
  if (value.is<PatternDynamicArray>()) return CanonicalTypeHead(DynamicArrayTypeHead{});
  if (value.is<PatternSlice>()) return CanonicalTypeHead(SliceTypeHead{});
  if (value.is<PatternFixedArray>()) return CanonicalTypeHead(FixedArrayTypeHead{});
  if (value.is<PatternFunction>()) {
    const auto& function = value.get<PatternFunction>().function;
    if (function.parameters.size() > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(FunctionTypeHead{static_cast<uint32_t>(function.parameters.size()),
                                              function.raises != zc::none});
  }
  if (value.is<PatternNominal>()) {
    return CanonicalTypeHead(NominalTypeHead{value.get<PatternNominal>().definition});
  }
  if (value.is<PatternUnion>()) {
    const auto size = value.get<PatternUnion>().alternatives.size();
    if (size > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(UnionTypeHead{static_cast<uint32_t>(size)});
  }
  if (value.is<PatternIntersection>()) {
    const auto size = value.get<PatternIntersection>().conjuncts.size();
    if (size > UINT32_MAX) return zc::none;
    return CanonicalTypeHead(IntersectionTypeHead{static_cast<uint32_t>(size)});
  }
  if (value.is<PatternReference>()) {
    return CanonicalTypeHead(ReferenceTypeHead{value.get<PatternReference>().mutability});
  }
  if (value.is<PatternRawPointer>()) {
    return CanonicalTypeHead(RawPointerTypeHead{value.get<PatternRawPointer>().mutability});
  }
  if (value.is<PatternExistential>()) {
    return CanonicalTypeHead(
        ExistentialTypeHead{value.get<PatternExistential>().existential.principal.definition});
  }
  return zc::none;
}

zc::Maybe<CanonicalTypeHead> SignatureFactsCanonicalCodec::canonicalTypeHead(
    identity::SemanticTypeId type, const type::SemanticTypeStore& semanticTypes) {
  return typeHead(type, semanticTypes);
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
    if (tag <= previousSubject || !isKnownEnum(subject, MarkerStructuralSubject::Tuple,
                                               MarkerStructuralSubject::NominalEnum)) {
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

}  // namespace zomlang::compiler::checker::signature
