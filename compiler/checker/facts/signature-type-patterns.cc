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
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "zc/core/one-of.h"

namespace zomlang::compiler::checker::signature {

using detail::clonePlainVector;
using detail::encodeAscii;
using detail::encodeRaw;
using detail::isKnownEnum;
using detail::lessBytes;
using detail::sameBytes;

namespace {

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

}  // namespace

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

}  // namespace zomlang::compiler::checker::signature
