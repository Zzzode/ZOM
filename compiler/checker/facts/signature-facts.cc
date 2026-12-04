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

#include "compiler/checker/facts/signature-facts.h"

#include <algorithm>

#include "compiler/ast/generated/node-accessors.h"
#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/driver/query/module-graph/materialized-module-graph-query.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/ownership/admission/surface-admission.h"
#include "zc/core/one-of.h"

namespace zomlang::compiler::checker::signature {
namespace {

struct ConstInteger final {
  CanonicalInteger value;
};
struct ConstFloat32 final {
  uint32_t bits;
};
struct ConstFloat64 final {
  uint64_t bits;
};
struct ConstBool final {
  bool value;
};
struct ConstChar final {
  uint32_t scalar;
};
struct ConstString final {
  zc::Array<uint8_t> bytes;
};
struct ConstNull final {};
struct ConstUnit final {};
struct ConstTuple final {
  zc::Vector<CanonicalConstValue> values;
};
struct ConstArray final {
  zc::Vector<CanonicalConstValue> values;
};
struct ConstObject final {
  zc::Vector<ConstObjectField> fields;
};
struct ConstEnum final {
  identity::DefId variant;
  zc::Vector<CanonicalConstValue> payload;
};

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

zc::Maybe<uint32_t> schemaPreorder(const ast::Tree& tree, ast::NodeId target) {
  uint64_t ordinal = 0;
  zc::Maybe<uint32_t> result;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    if (node == target && ordinal <= UINT32_MAX) { result = static_cast<uint32_t>(ordinal); }
    ++ordinal;
  });
  return result;
}

zc::Maybe<SignatureSourceFailureRef> signatureSourceFailure(
    SignatureSourceDiagnostic diagnostic,
    const driver::module_graph_query::CheckerBoundModuleView& input, ast::NodeId owner,
    ast::NodeId primary, uint32_t itemOrdinal = 0) {
  const auto& tree = input.tree();
  if (!tree.contains(owner) || !tree.contains(primary)) return zc::none;
  auto ownerOrdinal = schemaPreorder(tree, owner);
  auto siteOrdinal = schemaPreorder(tree, primary);
  auto span = input.parsedModule().spanFor(tree.node(primary).range);
  if (ownerOrdinal == zc::none || siteOrdinal == zc::none || span == zc::none) return zc::none;
  uint32_t ownerValue = 0;
  uint32_t siteValue = 0;
  ZC_IF_SOME(value, ownerOrdinal) { ownerValue = value; }
  ZC_IF_SOME(value, siteOrdinal) { siteValue = value; }
  ZC_IF_SOME(value, span) {
    return SignatureSourceFailureRef{diagnostic, primary, zc::mv(value),
                                     zc::Vector<SignatureSourceArgument>(),
                                     SignatureEmitterOrdinal{ownerValue, siteValue, itemOrdinal}};
  }
  return zc::none;
}

void encodeRaw(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const uint8_t> bytes) {
  for (const auto byte : bytes) { encoder.encodeUint8(byte); }
}

/// \brief The single edition that admits declaration-level intrinsics. The
/// gate is fail-closed: an absent edition cannot reach this phase because the
/// manifest parser rejects a missing edition key, an unsupported edition is
/// rejected at parse time, and any future edition must be admitted explicitly
/// by changing this exact comparison rather than inheriting admission.
constexpr uint32_t kIntrinsicEditionYear = 2026;

/// \brief True only for the trusted core toolchain crate on the exact
/// intrinsic-admitting edition; the component and edition gate is fail-closed
/// with no default-allow path that a later change could tighten.
bool admitsIntrinsic(const identity::CrateKey& crate) {
  return crate.unit().kind() == identity::CompilationUnitKind::Toolchain &&
         crate.unit().toolchain().component() == identity::ToolchainComponent::Core &&
         crate.semanticOptions().editionYear() == kIntrinsicEditionYear;
}

/// \brief Inverse of the binder producer's +1 canonical offset: canonical
/// tags start at 0x01 while the ast enum keeps a None=0 zero value.
ast::CoreIntrinsicRole astRoleFromCanonical(identity::CoreIntrinsicRole canonical) {
  return static_cast<ast::CoreIntrinsicRole>(static_cast<uint8_t>(canonical));
}

/// \brief True when `type` is the i64 primitive, the single RFC 0066 task
/// carrier width. The check is a direct structural inspection of the interned
/// type, so it needs no pattern-matching engine or expected-type construction.
bool isI64SemanticType(const type::SemanticTypeStore& semanticTypes,
                       identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  return data.is<type::semantic::PrimitiveTypeData>() &&
         data.get<type::semantic::PrimitiveTypeData>().kind == type::semantic::PrimitiveKind::I64;
}

/// \brief Verifies one core intrinsic declaration against the closed contract
/// registered for its role. The two task roles are the only enumerators, and
/// both admit only the i64 carrier:
///   task_join  : (handle: i64) -> i64
///   task_spawn : (entry: fn(i64) -> i64, argument: i64) -> <one-i64-arg nominal>
/// The spawn handle nominal is not pinned by DefId: the role registry already
/// guarantees this single core declaration is the task spawn, so the contract
/// pins its shape (a nominal over one ground i64 argument), which is the
/// width-mismatch bug class ZOM4138 exists to catch. Receiver, raises, ABI,
/// method generics, and non-value parameter modes are all rejected.
bool intrinsicRoleContractMatches(ast::CoreIntrinsicRole role,
                                  zc::ArrayPtr<const ParameterSignature> parameters,
                                  zc::ArrayPtr<const GenericParameterSignature> genericParameters,
                                  const zc::Maybe<ReceiverSignature>& receiver,
                                  identity::SemanticTypeId success,
                                  const zc::Maybe<identity::SemanticTypeId>& raises,
                                  const type::SemanticTypeStore& semanticTypes) {
  if (receiver != zc::none || raises != zc::none || genericParameters.size() != 0) return false;
  for (const auto& parameter : parameters) {
    if (parameter.mode != ParameterMode::Value) return false;
  }
  if (role == ast::CoreIntrinsicRole::TaskJoin) {
    return parameters.size() == 1 && isI64SemanticType(semanticTypes, parameters[0].type) &&
           isI64SemanticType(semanticTypes, success);
  }
  if (role == ast::CoreIntrinsicRole::TaskSpawn) {
    if (parameters.size() != 2 || !isI64SemanticType(semanticTypes, parameters[1].type)) {
      return false;
    }
    auto entryLookup = semanticTypes.get(parameters[0].type);
    if (!entryLookup.is<type::SemanticTypeLookup>()) return false;
    const auto& entryData = entryLookup.get<type::SemanticTypeLookup>().data();
    if (!entryData.is<type::semantic::FunctionTypeData>()) return false;
    const auto& entry = entryData.get<type::semantic::FunctionTypeData>();
    if (entry.raises != zc::none || entry.parameters.size() != 1 ||
        !isI64SemanticType(semanticTypes, entry.parameters[0]) ||
        !isI64SemanticType(semanticTypes, entry.success)) {
      return false;
    }
    auto handleLookup = semanticTypes.get(success);
    if (!handleLookup.is<type::SemanticTypeLookup>()) return false;
    const auto& handleData = handleLookup.get<type::SemanticTypeLookup>().data();
    if (!handleData.is<type::semantic::NominalTypeData>()) return false;
    const auto& handle = handleData.get<type::semantic::NominalTypeData>();
    return handle.arguments.size() == 1 && isI64SemanticType(semanticTypes, handle.arguments[0]);
  }
  return false;
}

void encodeAscii(identity::CanonicalEncoder& encoder, zc::StringPtr value) {
  for (const auto character : value) { encoder.encodeUint8(static_cast<uint8_t>(character)); }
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

identity::IdentityInvariant invalidContextInvariant(uint32_t ordinal) {
  zc::Maybe<zc::Array<uint8_t>> noStructural;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto result = identity::IdentityInvariant::from(
      identity::IdentityInvariantKind::InvalidHandle, identity::IdentityAllocationPhase::Context,
      zc::mv(noStructural), zc::mv(noRange), identity::IdentityApiSite::HandleLookup, ordinal);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_UNREACHABLE
}

struct EncodedSignature final {
  zc::Array<uint8_t> bytes;
};

enum class RecordFailureKind : uint8_t { InvalidFact, CanonicalCodec };
struct RecordFailure final {
  RecordFailureKind kind;
  uint32_t ordinal;
};

using RecordEncodingResult =
    zc::OneOf<EncodedSignature, identity::IdentityInvariant, RecordFailure>;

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

CheckerInvariantFact checkerInvariant(CheckerInvariantKind kind, identity::ModuleId module,
                                      uint32_t ordinal, uint32_t field = 0) {
  zc::Maybe<identity::DefId> noOwner;
  zc::Maybe<ast::NodeId> noNode;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> path;
  if (field != 0) { path.add(field); }
  zc::Maybe<identity::Sha256Digest> noExpected;
  zc::Maybe<identity::Sha256Digest> noActual;
  return CheckerInvariantFact{kind,
                              CheckerInvariantStage::Signature,
                              module,
                              zc::mv(noOwner),
                              zc::mv(noNode),
                              zc::mv(noSpan),
                              zc::mv(path),
                              zc::mv(noExpected),
                              zc::mv(noActual),
                              ordinal};
}

SignatureFactsVerificationResult reject(CheckerInvariantFact&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

SignatureFactsVerificationResult reject(identity::IdentityInvariant&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

SignatureFactsInvariantRejected buildReject(CheckerInvariantFact&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

SignatureFactsInvariantRejected buildReject(identity::IdentityInvariant&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

bool sameSourceKey(const identity::SourceFileKey& left, const identity::SourceFileKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return sameBytes(leftBytes.asPtr(), rightBytes.asPtr());
}

bool sameDefinitionKey(const identity::DefinitionKey& left, const identity::DefinitionKey& right) {
  const auto leftBytes = left.encode();
  const auto rightBytes = right.encode();
  return sameBytes(leftBytes.asPtr(), rightBytes.asPtr());
}

zc::Maybe<const binder::MaterializedDefinitionInventoryEntry&> materializedDefinition(
    const binder::ImmutableDefinitionInventory& definitions, identity::DefId definition) {
  for (const auto& candidate : definitions.definitions()) {
    if (candidate.definition == definition) return candidate;
  }
  return zc::none;
}

// An associated type assignment nested in a standalone impl block is consumed
// by the impl head and gets no standalone definition signature, so the
// signature census and the build loop must exclude it together. An associated
// type declared by an interface is a signature-bearing member and gets its own
// AssociatedTypeSignature.
bool isImplOwnedAssociatedType(const binder::MaterializedDefinitionInventoryEntry& entry) {
  if (entry.record.kind() != identity::DefinitionKind::AssociatedType) return false;
  for (const auto& owner : entry.record.owners()) {
    if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) { return true; }
  }
  return false;
}

zc::Maybe<identity::DefId> enclosingDefinitionOwner(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::ImmutableDefinitionInventory& definitions,
    const CheckerIdentityAuthority& identities) {
  const auto owners = definition.record.owners();
  for (size_t remaining = owners.size(); remaining > 0; --remaining) {
    const auto& owner = owners[remaining - 1];
    if (owner.kind() != identity::EnclosingStableOwnerKind::Definition) { continue; }
    auto ownerKey = owner.definitionKey();
    ZC_IF_SOME(key, ownerKey) {
      for (const auto& candidate : definitions.definitions()) {
        if (sameDefinitionKey(candidate.key, key)) return candidate.definition;
      }
      ZC_IF_SOME(entry, identities.definition(key)) { return entry.handle(); }
    }
    return zc::none;
  }
  return zc::none;
}

bool sameSpan(const identity::SourceSpan& left, const identity::SourceSpan& right) {
  return sameSourceKey(left.source(), right.source()) && left.byteStart() == right.byteStart() &&
         left.byteEnd() == right.byteEnd();
}

bool sameDefinitionSite(const binder::DefinitionSite& left, const binder::DefinitionSite& right) {
  const auto& leftValue = left.value();
  const auto& rightValue = right.value();
  if (leftValue.is<binder::DeclarationDefinitionSite>()) {
    return rightValue.is<binder::DeclarationDefinitionSite>() &&
           leftValue.get<binder::DeclarationDefinitionSite>().node ==
               rightValue.get<binder::DeclarationDefinitionSite>().node;
  }
  if (!rightValue.is<binder::PatternBindingSite>()) { return false; }
  const auto& leftPattern = leftValue.get<binder::PatternBindingSite>();
  const auto& rightPattern = rightValue.get<binder::PatternBindingSite>();
  if (leftPattern.introducer != rightPattern.introducer ||
      leftPattern.patternPath.size() != rightPattern.patternPath.size()) {
    return false;
  }
  for (size_t index = 0; index < leftPattern.patternPath.size(); ++index) {
    if (leftPattern.patternPath[index] != rightPattern.patternPath[index]) { return false; }
  }
  return true;
}

bool bindingInventoryMatches(const driver::module_graph_query::CheckerBoundModuleView& input,
                             const binder::ImmutableBindingMetadata& metadata) {
  const auto frozenDefinitions = input.definitions().definitions();
  const auto boundDefinitions = metadata.definitions();
  if (frozenDefinitions.size() != boundDefinitions.size()) { return false; }
  for (const auto& frozen : frozenDefinitions) {
    zc::Maybe<const binder::DefinitionFact&> match;
    for (const auto& bound : boundDefinitions) {
      if (bound.identity == frozen.definition) {
        if (match != zc::none) { return false; }
        match = bound;
      }
    }
    if (match == zc::none) { return false; }
    ZC_IF_SOME(bound, match) {
      if (bound.kind != frozen.record.kind() || !sameDefinitionSite(bound.site, frozen.site) ||
          !sameSpan(bound.source, frozen.source)) {
        return false;
      }
    }
  }

  const auto frozenImpls = input.definitions().impls();
  const auto boundImpls = metadata.implementations();
  if (frozenImpls.size() != boundImpls.size()) { return false; }
  for (const auto& frozen : frozenImpls) {
    zc::Maybe<const binder::ImplBindingFact&> match;
    for (const auto& bound : boundImpls) {
      if (bound.occurrence == frozen.occurrence) {
        if (match != zc::none) { return false; }
        match = bound;
      }
    }
    if (match == zc::none) { return false; }
    ZC_IF_SOME(bound, match) {
      if (bound.authority != frozen.authority || bound.node != frozen.node ||
          !sameSpan(bound.source, frozen.source)) {
        return false;
      }
    }
  }
  return true;
}

bool isSignatureBearingDefinition(identity::DefinitionKind kind) {
  switch (kind) {
    case identity::DefinitionKind::Function:
    case identity::DefinitionKind::Method:
    case identity::DefinitionKind::Constructor:
    case identity::DefinitionKind::Destructor:
    case identity::DefinitionKind::Class:
    case identity::DefinitionKind::Struct:
    case identity::DefinitionKind::Interface:
    case identity::DefinitionKind::Enum:
    case identity::DefinitionKind::Error:
    case identity::DefinitionKind::TypeAlias:
    case identity::DefinitionKind::AssociatedType:
    case identity::DefinitionKind::Field:
    case identity::DefinitionKind::EnumVariant:
    case identity::DefinitionKind::Constant:
    case identity::DefinitionKind::Static:
      return true;
    // An annotated zero-capture closure publishes the same callable signature
    // as a function from its parameter list and return type. Its admission gate
    // stays in the body checker; a capturing closure is rejected there
    // regardless of its signature. Closure must NOT share a fall-through group
    // with the kinds below: those stay non-signature-bearing.
    case identity::DefinitionKind::Closure:
      return true;
    case identity::DefinitionKind::ModuleAlias:
    case identity::DefinitionKind::Parameter:
    case identity::DefinitionKind::TypeParameter:
    case identity::DefinitionKind::Local:
    case identity::DefinitionKind::PatternBinding:
      return false;
  }
  ZC_UNREACHABLE
}

zc::Maybe<ast::BindingDeclarationKind> declarationKindForDeclarator(const ast::Tree& tree,
                                                                    ast::NodeId declarator) {
  zc::Maybe<ast::BindingDeclarationKind> result;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::LetStmt) return;
    const ast::NodeId declarations(syntax.payload.words[ast::kLetStmtDeclarationsWord]);
    if (!tree.contains(declarations) ||
        tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
      return;
    }
    const auto& list = tree.node(declarations);
    const ast::NodeList values{list.payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
                               list.payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
    if (!tree.contains(values)) return;
    for (const auto value : tree.list(values)) {
      if (value != declarator) continue;
      if (result != zc::none) {
        result = zc::none;
        return;
      }
      result =
          static_cast<ast::BindingDeclarationKind>(syntax.payload.words[ast::kLetStmtKindWord]);
    }
  });
  return result;
}

zc::Maybe<checked::CheckedNodeKey> checkedNodeKey(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule, ast::NodeId target) {
  if (!boundModule.tree().contains(target)) return zc::none;
  zc::Maybe<uint32_t> preorder;
  uint32_t next = 0;
  ast::visitTreePreOrder(boundModule.tree(), boundModule.tree().root(),
                         [&](ast::NodeId node, const ast::Node&) {
                           if (node == target && preorder == zc::none) preorder = next;
                           ++next;
                         });
  auto span = boundModule.parsedModule().spanFor(boundModule.tree().node(target).range);
  if (preorder == zc::none || span == zc::none) return zc::none;
  ZC_IF_SOME(ordinal, preorder) {
    ZC_IF_SOME(sourceSpan, span) {
      return checked::CheckedNodeKey{static_cast<uint32_t>(boundModule.tree().node(target).kind),
                                     ordinal, sourceSpan.clone()};
    }
  }
  return zc::none;
}

zc::Maybe<const binder::DefinitionFact&> findDefinitionFact(
    const binder::ImmutableBindingMetadata& metadata, identity::DefId definition) {
  zc::Maybe<const binder::DefinitionFact&> result;
  for (const auto& fact : metadata.definitions()) {
    if (fact.identity != definition) { continue; }
    if (result != zc::none) { return zc::none; }
    result = fact;
  }
  return result;
}

zc::Maybe<identity::DefId> resolvedDefinitionAtNode(
    const binder::ImmutableBindingMetadata& metadata, ast::NodeId node);

/// \brief Zero-based source index of `variant` among its enum's variants.
///
/// The declaring module owns the variant list, so only it can map a variant to
/// the position that decides an implicit discriminant.
zc::Maybe<uint64_t> enumVariantSourceIndex(const ast::Tree& tree,
                                           const binder::ImmutableDefinitionInventory& definitions,
                                           identity::DefId owner, identity::DefId variant) {
  zc::Maybe<ast::NodeId> ownerNode;
  for (const auto& candidate : definitions.definitions()) {
    if (candidate.definition == owner) {
      ownerNode = candidate.node;
      break;
    }
  }
  if (ownerNode == zc::none) return zc::none;
  ZC_IF_SOME(node, ownerNode) {
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::EnumDeclaration) {
      return zc::none;
    }
    const ast::NodeId variantListId(
        tree.node(node).payload.words[ast::kEnumDeclarationVariantsIdWord]);
    if (!tree.contains(variantListId)) return zc::none;
    const auto& variantList = tree.node(variantListId);
    if (variantList.kind != ast::SyntaxKind::EnumVariantList) return zc::none;
    const ast::NodeList variants{variantList.payload.words[ast::kEnumVariantListVariantsFirstWord],
                                 variantList.payload.words[ast::kEnumVariantListVariantsSizeWord]};
    if (!tree.contains(variants)) return zc::none;
    for (size_t index = 0; index < variants.size; ++index) {
      auto definition = definitions.definitionAt(tree.list(variants)[index]);
      if (definition == zc::none) continue;
      ZC_IF_SOME(value, definition) {
        if (value == variant) return static_cast<uint64_t>(index);
      }
    }
  }
  return zc::none;
}

/// \brief Encode a non-negative integer as a canonical big-endian magnitude.
///
/// Zero is the empty magnitude: the canonical form trims leading zero bytes, so
/// a zero value carries none.
CanonicalInteger canonicalIntegerForIndex(uint64_t value) {
  zc::Vector<uint8_t> littleEndian;
  while (value != 0) {
    littleEndian.add(static_cast<uint8_t>(value & 0xff));
    value >>= 8;
  }
  auto magnitude = zc::heapArray<uint8_t>(littleEndian.size());
  for (size_t index = 0; index < littleEndian.size(); ++index) {
    magnitude[index] = littleEndian[littleEndian.size() - index - 1];
  }
  return CanonicalInteger{IntegerSign::NonNegative, zc::mv(magnitude)};
}

zc::Maybe<const binder::ScopeRecord&> findScope(const binder::ImmutableBindingMetadata& metadata,
                                                binder::ScopeId scope) {
  for (const auto& value : metadata.scopes()) {
    if (value.id == scope) return value;
  }
  return zc::none;
}

zc::Maybe<SignatureScope> implementationSignatureScope(
    const driver::module_graph_query::CheckerBoundModuleView& input,
    binder::ImplOccurrenceId occurrence) {
  for (const auto& impl : input.definitions().impls()) {
    if (impl.occurrence != occurrence || !input.tree().contains(impl.node)) continue;
    const auto& syntax = input.tree().node(impl.node);
    if (syntax.kind != ast::SyntaxKind::StandaloneImplDecl) return zc::none;
    return SignatureScope(ModuleDefinitionSignatureScope{});
  }
  return zc::none;
}

zc::Maybe<binder::ImplOccurrenceId> implementationOccurrence(
    const binder::ImmutableDefinitionInventory& definitions,
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const CheckerIdentityAuthority& identities) {
  const auto owners = definition.record.owners();
  for (size_t remaining = owners.size(); remaining > 0; --remaining) {
    const auto& owner = owners[remaining - 1];
    if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) continue;
    ZC_IF_SOME(key, owner.implKey()) {
      ZC_IF_SOME(entry, identities.implementation(key)) {
        for (const auto& impl : definitions.impls()) {
          if (impl.authority == entry.handle()) return impl.occurrence;
        }
      }
    }
    return zc::none;
  }
  return zc::none;
}

zc::Maybe<SignatureScope> signatureScope(
    const driver::module_graph_query::CheckerBoundModuleView& input,
    const binder::ImmutableBindingMetadata& metadata, const binder::DefinitionFact& definition,
    identity::ModuleId module, const CheckerIdentityAuthority& identities) {
  if (definition.kind == identity::DefinitionKind::Method ||
      definition.kind == identity::DefinitionKind::Field ||
      definition.kind == identity::DefinitionKind::AssociatedType) {
    auto materialized = materializedDefinition(input.definitions(), definition.identity);
    if (materialized == zc::none) return zc::none;
    ZC_IF_SOME(entry, materialized) {
      auto owner = enclosingDefinitionOwner(entry, input.definitions(), identities);
      MemberVisibility visibility = MemberVisibility::Private;
      ZC_IF_SOME(source, definition.memberVisibility) {
        switch (source) {
          case binder::MemberVisibility::Public:
            visibility = MemberVisibility::Public;
            break;
          case binder::MemberVisibility::Protected:
            visibility = MemberVisibility::Protected;
            break;
          case binder::MemberVisibility::Private:
            visibility = MemberVisibility::Private;
            break;
        }
      }
      ZC_IF_SOME(ownerDefinition, owner) {
        return SignatureScope(MemberSignatureScope{ownerDefinition, visibility});
      }
      ZC_IF_SOME(occurrence, implementationOccurrence(input.definitions(), entry, identities)) {
        return implementationSignatureScope(input, occurrence);
      }
    }
  }
  auto scope = findScope(metadata, definition.declaringScope);
  if (scope == zc::none) return zc::none;
  ZC_IF_SOME(value, scope) {
    const auto& owner = value.owner.value();
    if (value.kind == binder::ScopeKind::Module && owner.is<binder::ModuleScopeOwner>() &&
        owner.get<binder::ModuleScopeOwner>().module == module) {
      return SignatureScope(ModuleDefinitionSignatureScope{});
    }
    if (owner.is<binder::DefinitionScopeOwner>()) {
      const auto ownerDefinition = owner.get<binder::DefinitionScopeOwner>().definition;
      return SignatureScope(EnclosedSignatureScope{ownerDefinition});
    }
    if (value.kind == binder::ScopeKind::ImplBody && owner.is<binder::ImplScopeOwner>()) {
      return implementationSignatureScope(input, owner.get<binder::ImplScopeOwner>().occurrence);
    }
  }
  return zc::none;
}

bool isCallableDeclaration(const ast::Tree& tree, ast::NodeId declaration,
                           identity::DefinitionKind definitionKind, ast::NodeId& parameters,
                           ast::NodeId& returnType, ast::NodeId& raisesType) {
  if (!tree.contains(declaration)) { return false; }
  const auto& syntax = tree.node(declaration);
  raisesType = ast::NodeId();
  if (definitionKind == identity::DefinitionKind::Function &&
      syntax.kind == ast::SyntaxKind::FunctionDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kFunctionDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kFunctionDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kFunctionDeclParamsIdWord]);
    returnType = ast::NodeId(syntax.payload.words[ast::kFunctionDeclRetTyWord]);
  } else if (definitionKind == identity::DefinitionKind::Method &&
             syntax.kind == ast::SyntaxKind::MethodDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kMethodDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kMethodDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kMethodDeclParamsIdWord]);
    returnType = ast::NodeId(syntax.payload.words[ast::kMethodDeclRetTyWord]);
  } else if (definitionKind == identity::DefinitionKind::Constructor &&
             syntax.kind == ast::SyntaxKind::ConstructorDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kConstructorDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kConstructorDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kConstructorDeclParamsIdWord]);
  } else if (definitionKind == identity::DefinitionKind::Destructor &&
             syntax.kind == ast::SyntaxKind::DestructorDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kDestructorDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kDestructorDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kDestructorDeclParamsIdWord]);
  } else if (definitionKind == identity::DefinitionKind::Closure &&
             (syntax.kind == ast::SyntaxKind::LambdaExpression ||
              syntax.kind == ast::SyntaxKind::FunctionExpression)) {
    // Both closure spellings bind as DefinitionKind::Closure: the paren-arrow
    // lambda and the `fn` function expression. The function expression also
    // carries type-parameter and capture-clause slots; those are read through
    // their own inventories, not through the parameter/return mapping here.
    const bool isFunctionExpression = syntax.kind == ast::SyntaxKind::FunctionExpression;
    const auto raisesWord = isFunctionExpression ? ast::kFunctionExpressionRaisesTyWord
                                                 : ast::kLambdaExpressionRaisesTyWord;
    const auto paramsWord = isFunctionExpression ? ast::kFunctionExpressionParamsIdWord
                                                 : ast::kLambdaExpressionParamsIdWord;
    const auto returnWord =
        isFunctionExpression ? ast::kFunctionExpressionRetTyWord : ast::kLambdaExpressionRetTyWord;
    if (tree.contains(ast::NodeId(syntax.payload.words[raisesWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[raisesWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[paramsWord]);
    returnType = ast::NodeId(syntax.payload.words[returnWord]);
  } else {
    return false;
  }
  if (!tree.contains(parameters)) { return false; }
  const auto& parameterSyntax = tree.node(parameters);
  if (parameterSyntax.kind != ast::SyntaxKind::FunctionParameterList) { return false; }
  const ast::NodeList parameterList{
      parameterSyntax.payload.words[ast::kFunctionParameterListParamsFirstWord],
      parameterSyntax.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  return tree.contains(parameterList);
}

struct BuiltSourceType final {
  identity::SemanticTypeId type;
  TypeKeyPattern pattern;
};

zc::Maybe<identity::GenericParameterKey> materializedGenericParameterKey(
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedGenericParameterInventoryEntry& parameter) {
  auto materialized = identities.genericParameter(parameter.parameter);
  ZC_IF_SOME(entry, materialized) { return entry.key().clone(); }
  return zc::none;
}

zc::Maybe<identity::CallableParameterKey> materializedCallableParameterKey(
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedCallableParameterInventoryEntry& parameter) {
  auto materialized = identities.callableParameter(parameter.parameter);
  ZC_IF_SOME(entry, materialized) { return entry.key().clone(); }
  return zc::none;
}

/// \brief True when `path` is a single-segment, relative `Self` module path.
bool isBareSelfModulePath(const ast::Tree& tree, ast::NodeId path) {
  if (!tree.contains(path)) return false;
  const auto& syntax = tree.node(path);
  if (syntax.kind != ast::SyntaxKind::ModulePath ||
      syntax.payload.words[ast::kModulePathRootWord] != 0) {
    return false;
  }
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return false;
  return tree.ident(tree.identList(segments)[0]) == "Self"_zc;
}

/// \brief True when a type expression is a bare contextual `Self` reference.
bool isBareSelfTypeExpr(const ast::Tree& tree, ast::NodeId type) {
  if (!tree.contains(type)) return false;
  const auto& syntax = tree.node(type);
  if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) return false;
  return isBareSelfModulePath(tree, ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]));
}

/// \brief True when a parameter declaration carries `#[zom::param::move]`.
bool parameterDeclaresMove(const ast::Tree& tree, ast::NodeId parameterNode) {
  if (!tree.contains(parameterNode) ||
      tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
    return false;
  }
  const ast::NodeId attrs(
      tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclAttrsWord]);
  if (!tree.contains(attrs) || tree.node(attrs).kind != ast::SyntaxKind::AttributeList) {
    return false;
  }
  const ast::NodeList attrNodes{tree.node(attrs).payload.words[ast::kAttributeListAttrsFirstWord],
                                tree.node(attrs).payload.words[ast::kAttributeListAttrsSizeWord]};
  if (!tree.contains(attrNodes)) return false;
  for (const auto attributeNode : tree.list(attrNodes)) {
    if (!tree.contains(attributeNode) ||
        tree.node(attributeNode).kind != ast::SyntaxKind::Attribute) {
      continue;
    }
    const ast::NodeId path(tree.node(attributeNode).payload.words[ast::kAttributePathWord]);
    if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::AttributePath) {
      continue;
    }
    const auto& pathSyntax = tree.node(path);
    if (pathSyntax.payload.words[ast::kAttributePathLeadingWord] != 0) continue;
    const ast::IdentList segments{pathSyntax.payload.words[ast::kAttributePathSegmentsFirstWord],
                                  pathSyntax.payload.words[ast::kAttributePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size != 3) continue;
    const auto names = tree.identList(segments);
    if (tree.ident(names[0]) == "zom"_zc && tree.ident(names[1]) == "param"_zc &&
        tree.ident(names[2]) == "move"_zc) {
      return true;
    }
  }
  return false;
}

/// \brief True when a parameter name word names the `this` receiver parameter.
///
/// The name word stores an ast::IdentId into the tree identifier table (the
/// parser interns the receiver token through internIdent), not a syntax
/// NodeId. Reading it as a NodeId and comparing the node kind against
/// ThisKeyword never matched: ThisKeyword is a lexical token, while node
/// payloads only carry node kinds, so the OS-3 move-self detector was dead.
bool isReceiverName(const ast::Tree& tree, uint32_t nameWord) {
  const ast::IdentId name(nameWord);
  return tree.contains(name) && tree.ident(name) == "this"_zc;
}

class SourceTypeBuilder final {
public:
  SourceTypeBuilder(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                    const CheckerIdentityAuthority& identities,
                    type::SemanticTypeStore& semanticTypes,
                    zc::ArrayPtr<const identity::GenericParameterId> genericParameters,
                    zc::Vector<SignatureSourceFailureRef>& sink,
                    zc::Maybe<identity::DefId> contextualInterface = zc::none,
                    zc::Maybe<identity::SemanticTypeId> taskHandleType = zc::none,
                    const cross_module::ImportedSignatureView* importedSignatures = nullptr,
                    bool lexicalTypeScope = false)
      : boundModule(boundModule),
        identities(identities),
        semanticTypes(semanticTypes),
        genericParameters(genericParameters),
        sink(sink),
        contextualInterface(zc::mv(contextualInterface)),
        taskHandleType(zc::mv(taskHandleType)),
        importedSignatures(importedSignatures),
        lexicalTypeScope(lexicalTypeScope) {}

  zc::Maybe<BuiltSourceType> build(ast::NodeId node) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(node)) return zc::none;
    const auto& syntax = tree.node(node);
    switch (syntax.kind) {
      case ast::SyntaxKind::PredefinedTypeExpr:
        return buildPrimitive(syntax.payload.words[ast::kPredefinedTypeExprKindWord]);
      case ast::SyntaxKind::NamedTypeExpr:
        return buildNamed(node);
      case ast::SyntaxKind::TupleTypeExpr:
        return buildTuple(syntax);
      case ast::SyntaxKind::ArrayTypeExpr:
        return buildArray(syntax);
      case ast::SyntaxKind::FixedArrayTypeExpr:
        return buildFixedArray(syntax.payload.words[ast::kFixedArrayTypeExprElemWord],
                               syntax.payload.words[ast::kFixedArrayTypeExprLenExprWord]);
      case ast::SyntaxKind::SliceArrayTypeExpr:
        return buildUnary(
            ast::NodeId(syntax.payload.words[ast::kSliceArrayTypeExprElemWord]),
            [](identity::SemanticTypeId element) {
              return type::semantic::TypeData(type::semantic::SliceTypeData{element});
            },
            [](TypeKeyPattern&& element) { return TypeKeyPattern::slice(zc::mv(element)); });
      case ast::SyntaxKind::ReferenceTypeExpr:
        return buildReference(syntax, false);
      case ast::SyntaxKind::RawPointerTypeExpr:
        return buildReference(syntax, true);
      case ast::SyntaxKind::FunctionTypeExpr:
        return buildFunction(syntax);
      case ast::SyntaxKind::UnionTypeExpr:
        return buildSet(ast::NodeList{syntax.payload.words[ast::kUnionTypeExprAltsFirstWord],
                                      syntax.payload.words[ast::kUnionTypeExprAltsSizeWord]},
                        true);
      case ast::SyntaxKind::IntersectionTypeExpr:
        return buildSet(ast::NodeList{syntax.payload.words[ast::kIntersectionTypeExprAltsFirstWord],
                                      syntax.payload.words[ast::kIntersectionTypeExprAltsSizeWord]},
                        false);
      case ast::SyntaxKind::ObjectTypeExpr:
        return buildObject(syntax);
      case ast::SyntaxKind::OptionalTypeExpr:
        return buildOptional(syntax);
      case ast::SyntaxKind::DynTypeExpr:
        return buildDyn(node);
      default:
        // The parser accepts type-expression forms the signature stage has no
        // producer for (`typeof x`, a function-type generic bound, ...). Drain
        // the annotation as unsupported so the caller's "declined with no
        // diagnostic" fallthrough never turns it into an invariant.
        ZC_IF_SOME(failure, signatureSourceFailure(
                                SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
                                boundModule, node, node)) {
          sink.add(zc::mv(failure));
        }
        return zc::none;
    }
  }

  zc::Maybe<InterfaceInstantiation> buildInterface(ast::NodeId node) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(node)) return zc::none;
    const auto& syntax = tree.node(node);
    if (syntax.kind == ast::SyntaxKind::DynTypeExpr) {
      // A bound must name an interface; `dyn I` is the existential value type,
      // not an interface, and is equally invalid as a generic bound, a where
      // predicate bound, an associated type bound, or a heritage parent.
      auto failure = signatureSourceFailure(SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
                                            boundModule, node, node);
      if (failure != zc::none) { sink.add(zc::mv(ZC_ASSERT_NONNULL(failure))); }
      return zc::none;
    }
    if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) return zc::none;
    auto definition =
        resolvedDefinition(ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]));
    if (definition == zc::none) return zc::none;
    identity::DefId interface;
    ZC_IF_SOME(value, definition) { interface = value; }
    ZC_IF_SOME(record, identities.definition(interface)) {
      if (record.record().kind() != identity::DefinitionKind::Interface) return zc::none;
    } else {
      return zc::none;
    }
    const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                  syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
    if (!tree.contains(arguments)) return zc::none;
    zc::Vector<identity::SemanticTypeId> argumentTypes(arguments.size);
    for (const auto argument : tree.list(arguments)) {
      auto built = build(argument);
      if (built == zc::none) return zc::none;
      ZC_IF_SOME(value, built) { argumentTypes.add(value.type); }
    }
    return InterfaceInstantiation{interface, zc::mv(argumentTypes)};
  }

  /// \brief Build one interface bound in a generic-parameter position (inline
  /// `T: B` or a `where T: B` predicate). Unlike buildInterface this classifies
  /// every rejected bound as a registered source failure, so a typo, a
  /// primitive type, or a resolved non-interface definition drains with a
  /// ZOM code instead of reaching a MissingRequiredFact invariant.
  zc::Maybe<InterfaceInstantiation> buildGenericBound(ast::NodeId node) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(node)) return zc::none;
    const auto& syntax = tree.node(node);
    if (syntax.kind == ast::SyntaxKind::PredefinedTypeExpr) {
      auto primitive = primitiveKindForWord(syntax.payload.words[ast::kPredefinedTypeExprKindWord]);
      if (primitive != zc::none) {
        auto failure = signatureSourceFailure(
            SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported, boundModule, node, node);
        if (failure != zc::none) {
          ZC_IF_SOME(value, failure) {
            ZC_IF_SOME(kind, primitive) {
              value.arguments.add(SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{kind}));
            }
            sink.add(zc::mv(value));
          }
        }
      }
      return zc::none;
    }
    auto built = buildInterface(node);
    if (built != zc::none) return built;
    if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) {
      // DynTypeExpr records its own failure inside buildInterface. Any other
      // shape (a function-type bound, for example) has no interface meaning at
      // all, so record it here: this function promises every rejected bound is
      // a registered source failure, and a silent zc::none would surface as a
      // MissingRequiredFact invariant in the caller.
      if (syntax.kind != ast::SyntaxKind::DynTypeExpr) {
        ZC_IF_SOME(failure, signatureSourceFailure(
                                SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
                                boundModule, node, node)) {
          sink.add(zc::mv(failure));
        }
      }
      return zc::none;
    }
    const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
    auto definition = resolvedDefinition(path);
    if (definition == zc::none) {
      recordUnresolvedTypeName(node);
      return zc::none;
    }
    ZC_IF_SOME(interface, definition) {
      ZC_IF_SOME(record, identities.definition(interface)) {
        if (record.record().kind() != identity::DefinitionKind::Interface) {
          auto failure = signatureSourceFailure(SignatureSourceDiagnostic::GenericBoundNotInterface,
                                                boundModule, node, node);
          if (failure != zc::none) {
            ZC_IF_SOME(value, failure) {
              value.arguments.add(
                  SignatureSourceArgument(SignatureDefinitionDisplayArg{record.handle()}));
              sink.add(zc::mv(value));
            }
          }
        }
      }
    }
    return zc::none;
  }

  zc::Maybe<PatternInterfaceInstantiation> buildPatternInterface(ast::NodeId node) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(node)) return zc::none;
    const auto& syntax = tree.node(node);
    if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) return zc::none;
    auto definition =
        resolvedDefinition(ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]));
    if (definition == zc::none) return zc::none;
    identity::DefId interface;
    ZC_IF_SOME(value, definition) { interface = value; }
    ZC_IF_SOME(record, identities.definition(interface)) {
      if (record.record().kind() != identity::DefinitionKind::Interface) return zc::none;
    } else {
      return zc::none;
    }
    const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                  syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
    if (!tree.contains(arguments)) return zc::none;
    zc::Vector<TypeKeyPattern> patterns(arguments.size);
    for (const auto argument : tree.list(arguments)) {
      auto built = build(argument);
      if (built == zc::none) return zc::none;
      ZC_IF_SOME(value, built) { patterns.add(zc::mv(value.pattern)); }
    }
    return PatternInterfaceInstantiation{interface, zc::mv(patterns)};
  }

  zc::Maybe<identity::DefId> definitionAtPath(ast::NodeId node) const {
    return resolvedDefinition(node);
  }

  /// \brief Record ZOM4120 for a marker implementation's `AttributePath` that
  /// names no definition.
  ///
  /// `impl !std::marker::Shared for T` writes its trait as an attribute path,
  /// which `resolvedDefinition` never resolves: it reads module paths and
  /// recorded node bindings only, and the binder records no binding for a
  /// marker path. Recording the failure here keeps the marker branch on the
  /// "declined with a diagnostic" contract every other signature type position
  /// honours, instead of surfacing as a MissingRequiredFact invariant.
  void recordUnresolvedMarkerPath(ast::NodeId path) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::AttributePath) { return; }
    const ast::IdentList segments{
        tree.node(path).payload.words[ast::kAttributePathSegmentsFirstWord],
        tree.node(path).payload.words[ast::kAttributePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size == 0) { return; }
    const auto firstName = tree.identList(segments)[0];
    if (!tree.contains(firstName)) { return; }
    auto failure = signatureSourceFailure(SignatureSourceDiagnostic::TypeNameUnresolved,
                                          boundModule, path, path);
    if (failure == zc::none) { return; }
    ZC_IF_SOME(value, failure) {
      auto name = identity::SemanticIdentifier::fromSource(tree.ident(firstName));
      if (name == zc::none) { return; }
      value.arguments.add(
          SignatureSourceArgument(SignatureIdentifierDisplayArg{zc::mv(ZC_ASSERT_NONNULL(name))}));
      sink.add(zc::mv(value));
    }
  }

  /// \brief True when `path` is a single-segment, relative `Self` module path.
  static bool isBareSelfPath(const ast::Tree& tree, ast::NodeId path) {
    if (!tree.contains(path)) return false;
    const auto& syntax = tree.node(path);
    if (syntax.kind != ast::SyntaxKind::ModulePath ||
        syntax.payload.words[ast::kModulePathRootWord] != 0) {
      return false;
    }
    const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                  syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size != 1) return false;
    return tree.ident(tree.identList(segments)[0]) == "Self"_zc;
  }

private:
  /// \brief Record ZOM4120 for a named type whose path resolves to neither a
  /// binding target, a generic parameter, nor a local definition. This is the
  /// single funnel for every signature type position, so none of them fall
  /// through to a MissingRequiredFact invariant.
  void recordUnresolvedTypeName(ast::NodeId node) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::NamedTypeExpr) { return; }
    const ast::NodeId path(tree.node(node).payload.words[ast::kNamedTypeExprPathWord]);
    if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) { return; }
    const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                  tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size == 0) { return; }
    const auto firstName = tree.identList(segments)[0];
    if (!tree.contains(firstName)) { return; }
    if (rejectTaskHandleInSignature(node)) { return; }
    auto failure = signatureSourceFailure(SignatureSourceDiagnostic::TypeNameUnresolved,
                                          boundModule, node, node);
    if (failure == zc::none) { return; }
    ZC_IF_SOME(value, failure) {
      auto name = identity::SemanticIdentifier::fromSource(tree.ident(firstName));
      if (name == zc::none) { return; }
      value.arguments.add(
          SignatureSourceArgument(SignatureIdentifierDisplayArg{zc::mv(ZC_ASSERT_NONNULL(name))}));
      sink.add(zc::mv(value));
    }
  }

  /// \brief Emit ZOM4095 when a signature position names the task handle, and
  /// report whether it did.
  ///
  /// The i64-only task slice admits the handle only in the positions the
  /// spawn/join rail produces, so a signature that spells it must be declined
  /// as unavailable rather than resolved as an ordinary nominal type. Every
  /// position that can reach the name runs this gate before resolution, which
  /// is what keeps an imported `Task<i64>` out of the general import rail
  /// below.
  bool rejectTaskHandleInSignature(ast::NodeId node) {
    if (!namesTaskHandle(node)) { return false; }
    ZC_IF_SOME(failure,
               signatureSourceFailure(SignatureSourceDiagnostic::ConcurrencySemanticsUnavailable,
                                      boundModule, node, node)) {
      sink.add(zc::mv(failure));
    }
    return true;
  }

  /// \brief True when `node` instantiates the task handle the core intrinsic
  /// introduced.
  ///
  /// An imported type annotation has no node-level binding target, so the name
  /// is resolved through this module's recorded import bindings. The
  /// instantiated nominal type is then compared with the spawn intrinsic's
  /// ground handle type; anything that does not resolve to that exact type is
  /// left to the ordinary unresolved-name path. Only the return- and
  /// field-position builders carry a handle type, so every other position is
  /// untouched.
  bool namesTaskHandle(ast::NodeId node) {
    if (taskHandleType == zc::none || importedSignatures == nullptr) return false;
    const auto& tree = boundModule.tree();
    const auto& syntax = tree.node(node);
    const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
    if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath ||
        tree.node(path).payload.words[ast::kModulePathRootWord] != 0) {
      return false;
    }
    const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                  tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size != 1) return false;
    const auto name = tree.ident(tree.identList(segments)[0]);
    zc::Maybe<identity::DefId> imported;
    for (const auto& fact : boundModule.resolvedImports()) {
      if (fact.binding.localNamespace() != identity::DefinitionNamespace::Type ||
          fact.binding.localName().text() != name) {
        continue;
      }
      if (!fact.canonicalTarget.value().is<binder::DefinitionBindingTarget>()) continue;
      // The handle is reachable only through an import the requester's verified
      // imported view authorizes, so an unverified binding cannot name it.
      if (importedSignatures->authorization(
              binder::BindingTarget::semanticImport(fact.binding.clone())) == zc::none) {
        continue;
      }
      // Two definitions under one local name cannot identify the handle.
      if (imported != zc::none) return false;
      imported = fact.canonicalTarget.value().get<binder::DefinitionBindingTarget>().definition;
    }
    if (imported == zc::none) return false;
    identity::DefId definition;
    ZC_IF_SOME(value, imported) { definition = value; }
    const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                  syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
    if (!tree.contains(arguments)) return false;
    auto built = buildNamedDefinition(definition, arguments, node);
    if (built == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(value, built) {
      ZC_IF_SOME(expected, taskHandleType) { matches = value.type == expected; }
    }
    return matches;
  }

  template <typename DataBuilder, typename PatternBuilder>
  zc::Maybe<BuiltSourceType> buildUnary(ast::NodeId child, DataBuilder dataBuilder,
                                        PatternBuilder patternBuilder) {
    auto built = build(child);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(value, built) {
      return intern(dataBuilder(value.type), patternBuilder(zc::mv(value.pattern)));
    }
    return zc::none;
  }

  zc::Maybe<BuiltSourceType> intern(type::semantic::TypeData&& data, TypeKeyPattern&& pattern) {
    auto admitted = semanticTypes.canonicalizeClosed(zc::mv(data));
    if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto interned = semanticTypes.intern(zc::mv(admitted.get<type::semantic::CanonicalTypeData>()));
    if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
    return BuiltSourceType{interned.get<type::SemanticTypeInterned>().id, zc::mv(pattern)};
  }

  static zc::Maybe<PrimitiveKind> primitiveKindForWord(uint32_t kind) {
    switch (kind) {
      case 0:
        return PrimitiveKind::I8;
      case 1:
        return PrimitiveKind::I16;
      case 2:
        return PrimitiveKind::I32;
      case 3:
        return PrimitiveKind::I64;
      case 4:
        return PrimitiveKind::U8;
      case 5:
        return PrimitiveKind::U16;
      case 6:
        return PrimitiveKind::U32;
      case 7:
        return PrimitiveKind::U64;
      case 8:
        return PrimitiveKind::F32;
      case 9:
        return PrimitiveKind::F64;
      case 10:
        return PrimitiveKind::Bool;
      case 11:
        return PrimitiveKind::Str;
      case 12:
        return PrimitiveKind::Char;
      case 13:
        return PrimitiveKind::Null;
      case 14:
        return PrimitiveKind::Unit;
      case 15:
        return PrimitiveKind::Never;
      case 16:
        return PrimitiveKind::Any;
      default:
        return zc::none;
    }
  }

  zc::Maybe<BuiltSourceType> buildPrimitive(uint32_t kind) {
    auto primitive = primitiveKindForWord(kind);
    if (primitive == zc::none) { return zc::none; }
    ZC_IF_SOME(value, primitive) {
      return intern(type::semantic::TypeData(type::semantic::PrimitiveTypeData{value}),
                    TypeKeyPattern::primitive(value));
    }
    return zc::none;
  }

  zc::Maybe<const binder::BindingTargetValue&> resolvedTarget(ast::NodeId node) const {
    zc::Maybe<const binder::BindingTargetValue&> result;
    for (const auto& resolution : boundModule.bindings().nodeBindings()) {
      if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
        continue;
      }
      const auto& target =
          resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
      if (result != zc::none) return zc::none;
      result = target;
    }
    return result;
  }

  zc::Maybe<identity::DefId> resolvedDefinition(ast::NodeId node) const {
    auto target = resolvedTarget(node);
    ZC_IF_SOME(value, target) {
      if (value.is<binder::DefinitionBindingTarget>()) {
        return value.get<binder::DefinitionBindingTarget>().definition;
      }
    }
    const auto& tree = boundModule.tree();
    if (!tree.contains(node)) return zc::none;
    const auto& syntax = tree.node(node);
    if (syntax.kind != ast::SyntaxKind::ModulePath ||
        syntax.payload.words[ast::kModulePathRootWord] != 0) {
      return zc::none;
    }
    const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                  syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size != 1) return zc::none;
    const auto name = tree.ident(tree.identList(segments)[0]);
    zc::Maybe<identity::DefId> result;
    for (const auto& definition : boundModule.bindings().definitions()) {
      const auto kind = definition.kind;
      const bool isNamedType =
          kind == identity::DefinitionKind::Class || kind == identity::DefinitionKind::Struct ||
          kind == identity::DefinitionKind::Enum || kind == identity::DefinitionKind::Error ||
          kind == identity::DefinitionKind::Interface ||
          kind == identity::DefinitionKind::TypeAlias;
      if (!isNamedType || definition.nameSpace != binder::Namespace::Type ||
          definition.name.text() != name || result != zc::none) {
        continue;
      }
      result = definition.identity;
    }
    if (result != zc::none) return result;
    return resolvedImportedDefinition(node);
  }

  /// \brief Resolve a bare relative single-segment type path through this
  /// module's verified import bindings.
  ///
  /// The binder records node bindings only inside detached declaration and
  /// member bodies, so a callable signature header has no node binding for an
  /// imported type name and no local definition to fall back to. The import
  /// binding is then the only authority, and it is consulted under the same
  /// terms the task-handle rail established: the name must be introduced by a
  /// single Type-namespace import, its canonical target must be a definition,
  /// and the requester's verified imported view must authorize that binding.
  /// Anything else stays unresolved and reports ZOM4120 through the caller.
  zc::Maybe<identity::DefId> resolvedImportedDefinition(ast::NodeId node) const {
    if (importedSignatures == nullptr) return zc::none;
    const auto& tree = boundModule.tree();
    const auto& syntax = tree.node(node);
    const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                  syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size != 1) return zc::none;
    const auto name = tree.ident(tree.identList(segments)[0]);
    zc::Maybe<identity::DefId> result;
    for (const auto& fact : boundModule.resolvedImports()) {
      if (fact.binding.localNamespace() != identity::DefinitionNamespace::Type ||
          fact.binding.localName().text() != name) {
        continue;
      }
      if (!fact.canonicalTarget.value().is<binder::DefinitionBindingTarget>()) continue;
      // An import the requester's verified imported view does not authorize
      // cannot name the type, so it is skipped rather than trusted.
      if (importedSignatures->authorization(
              binder::BindingTarget::semanticImport(fact.binding.clone())) == zc::none) {
        continue;
      }
      const auto definition =
          fact.canonicalTarget.value().get<binder::DefinitionBindingTarget>().definition;
      // Two imports cannot share one local name, but a resolved inventory that
      // shows two distinct targets for the name is ambiguous, not a winner.
      ZC_IF_SOME(existing, result) {
        if (existing != definition) return zc::none;
      }
      result = definition;
    }
    return result;
  }

  zc::Maybe<identity::GenericParameterId> resolvedCurrentGenericParameter(ast::NodeId node) const {
    const auto& tree = boundModule.tree();
    if (!tree.contains(node)) return zc::none;
    const auto& syntax = tree.node(node);
    if (syntax.kind != ast::SyntaxKind::ModulePath ||
        syntax.payload.words[ast::kModulePathRootWord] != 0) {
      return zc::none;
    }
    const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                  syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size != 1) return zc::none;
    const auto name = tree.ident(tree.identList(segments)[0]);
    if (lexicalTypeScope) return lexicalGenericParameter(name, syntax.range);
    zc::Maybe<identity::GenericParameterId> result;
    for (const auto& entry : boundModule.definitions().genericParameters()) {
      if (entry.bindingName.text() != name) continue;
      bool current = false;
      for (const auto parameter : genericParameters) {
        if (parameter == entry.parameter) {
          current = true;
          break;
        }
      }
      if (!current) continue;
      if (result != zc::none) return zc::none;
      result = entry.parameter;
    }
    return result;
  }

  zc::Maybe<identity::GenericParameterId> lexicalGenericParameter(zc::StringPtr name,
                                                                  source::SourceRange use) const {
    const auto& definitions = boundModule.definitions();
    const auto& tree = boundModule.tree();
    zc::Maybe<identity::GenericParameterId> result;
    unsigned bestWidth = 0;
    const auto consider = [&](ast::NodeId owner, identity::GenericParameterId parameter) {
      const auto range = tree.node(owner).range;
      if (!range.contains(use.getStart()) || !range.contains(use.getEnd())) return;
      if (result == zc::none || range.getLength() < bestWidth) {
        result = parameter;
        bestWidth = range.getLength();
      }
    };
    for (const auto& entry : definitions.genericParameters()) {
      if (entry.bindingName.text() != name) continue;
      ZC_IF_SOME(key, entry.record.owner().definitionKey()) {
        for (const auto& definition : definitions.definitions()) {
          if (definition.key == key) consider(definition.node, entry.parameter);
        }
      }
      ZC_IF_SOME(key, entry.record.owner().implKey()) {
        for (const auto& implementation : definitions.implAuthorities()) {
          if (implementation.key != key) continue;
          for (const auto& occurrence : definitions.impls()) {
            if (occurrence.authority == implementation.implementation) {
              consider(occurrence.node, entry.parameter);
            }
          }
        }
      }
    }
    return result;
  }

  void recordTypeArgumentCount(ast::NodeId site, size_t expected, size_t actual) {
    ZC_IF_SOME(failure,
               signatureSourceFailure(SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch,
                                      boundModule, site, site)) {
      failure.arguments.add(SignatureSourceArgument(SignatureCountDisplayArg{expected}));
      failure.arguments.add(SignatureSourceArgument(SignatureCountDisplayArg{actual}));
      sink.add(zc::mv(failure));
    }
  }

  zc::Maybe<BuiltSourceType> buildGenericParameter(identity::GenericParameterId parameter,
                                                   const ast::NodeList& arguments,
                                                   ast::NodeId site) {
    if (arguments.size != 0) {
      if (lexicalTypeScope) recordTypeArgumentCount(site, 0, arguments.size);
      return zc::none;
    }
    if (lexicalTypeScope) {
      for (const auto& entry : boundModule.definitions().genericParameters()) {
        if (entry.parameter != parameter) continue;
        auto key = materializedGenericParameterKey(identities, entry);
        ZC_IF_SOME(value, key) {
          return intern(
              type::semantic::TypeData(type::semantic::TypeParameterTypeData{value.clone()}),
              TypeKeyPattern::typeParameter(zc::mv(value)));
        }
      }
      return zc::none;
    }
    for (size_t index = 0; index < genericParameters.size(); ++index) {
      if (genericParameters[index] != parameter) continue;
      zc::Maybe<const binder::MaterializedGenericParameterInventoryEntry&> inventoryEntry;
      for (const auto& entry : boundModule.definitions().genericParameters()) {
        if (entry.parameter != parameter) continue;
        if (inventoryEntry != zc::none) return zc::none;
        inventoryEntry = entry;
      }
      ZC_IF_SOME(entry, inventoryEntry) {
        auto key = materializedGenericParameterKey(identities, entry);
        if (key == zc::none) return zc::none;
        ZC_IF_SOME(value, key) {
          return intern(
              type::semantic::TypeData(type::semantic::TypeParameterTypeData{value.clone()}),
              TypeKeyPattern::parameter(static_cast<uint32_t>(index)));
        }
      }
      return zc::none;
    }
    return zc::none;
  }

  zc::Maybe<BuiltSourceType> buildNamed(ast::NodeId node) {
    const auto& tree = boundModule.tree();
    const auto& syntax = tree.node(node);
    const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                  syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
    if (!tree.contains(arguments)) return zc::none;
    const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
    // Contextual `Self` inside an interface method signature has no ordinary
    // name resolution (the binder suppresses it for interface bodies, which are
    // declarations rather than scoped value bodies). A bare single-segment
    // `Self` path resolves to the interface-Self type; object safety decides
    // whether a bare-Self return is admissible behind `dyn`.
    if (arguments.size == 0 && contextualInterface != zc::none && isBareSelfPath(tree, path)) {
      ZC_IF_SOME(interface, contextualInterface) {
        return intern(type::semantic::TypeData(type::semantic::InterfaceSelfTypeData{interface}),
                      TypeKeyPattern::interfaceSelf(interface));
      }
    }
    // The task-handle capability gate runs before resolution: once an imported
    // name resolves, the handle would otherwise be admitted as an ordinary
    // nominal type instead of being declined as unavailable.
    if (rejectTaskHandleInSignature(node)) return zc::none;
    auto resolved = resolvedTarget(path);
    if (resolved == zc::none) {
      ZC_IF_SOME(parameter, resolvedCurrentGenericParameter(path)) {
        return buildGenericParameter(parameter, arguments, node);
      }
      auto localDefinition = resolvedDefinition(path);
      if (localDefinition == zc::none) {
        recordUnresolvedTypeName(node);
        return zc::none;
      }
      ZC_IF_SOME(value, localDefinition) { return buildNamedDefinition(value, arguments, node); }
      recordUnresolvedTypeName(node);
      return zc::none;
    }
    ZC_IF_SOME(target, resolved) {
      if (target.is<binder::GenericParameterBindingTarget>()) {
        return buildGenericParameter(target.get<binder::GenericParameterBindingTarget>().parameter,
                                     arguments, node);
      }
      if (!target.is<binder::DefinitionBindingTarget>()) {
        if (lexicalTypeScope) {
          ZC_IF_SOME(definition, resolvedImportedDefinition(path)) {
            return buildNamedDefinition(definition, arguments, node);
          }
          recordUnresolvedTypeName(node);
        }
        return zc::none;
      }
      return buildNamedDefinition(target.get<binder::DefinitionBindingTarget>().definition,
                                  arguments, node);
    }
    return zc::none;
  }

  zc::Maybe<BuiltSourceType> buildNamedDefinition(identity::DefId definition,
                                                  const ast::NodeList& arguments,
                                                  ast::NodeId site) {
    const auto& tree = boundModule.tree();
    auto record = identities.definition(definition);
    if (record == zc::none) return zc::none;
    identity::DefinitionKind kind = identity::DefinitionKind::Local;
    ZC_IF_SOME(value, record) { kind = value.record().kind(); }
    if (kind == identity::DefinitionKind::TypeParameter ||
        kind == identity::DefinitionKind::Parameter) {
      return zc::none;
    }
    if (lexicalTypeScope && !checkNamedTypeArgumentCount(definition, arguments.size, site)) {
      return zc::none;
    }
    // Alias expansion currently resolves the target syntax directly. A
    // parameterized target requires substitution before its type can escape
    // the alias declaration's scope.
    if (lexicalTypeScope && kind == identity::DefinitionKind::TypeAlias && arguments.size != 0) {
      recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, site, {});
      return zc::none;
    }
    zc::Vector<identity::SemanticTypeId> argumentTypes(arguments.size);
    zc::Vector<TypeKeyPattern> argumentPatterns(arguments.size);
    for (const auto argument : tree.list(arguments)) {
      auto built = build(argument);
      if (built == zc::none) return zc::none;
      ZC_IF_SOME(value, built) {
        argumentTypes.add(value.type);
        argumentPatterns.add(zc::mv(value.pattern));
      }
    }
    if (kind == identity::DefinitionKind::Interface) {
      InterfaceInstantiation interface{definition, zc::mv(argumentTypes)};
      return intern(
          type::semantic::TypeData(type::semantic::InterfaceBoundTypeData{zc::mv(interface)}),
          TypeKeyPattern::interfaceBound(
              PatternInterfaceInstantiation{definition, zc::mv(argumentPatterns)}));
    }
    if (kind == identity::DefinitionKind::TypeAlias) {
      // Resolve the alias target on demand from the AST. This avoids a
      // dependency on the alias's own signature being built first and
      // supports aliases that reference other aliases. A recursive alias
      // cycle (A = B, B = A) is detected through the visiting stack and
      // reported as ZOM4052.
      auto aliasNode = localDefinitionNode(definition);
      if (aliasNode == zc::none) return zc::none;
      ZC_IF_SOME(node, aliasNode) {
        const auto& aliasTree = boundModule.tree();
        if (!aliasTree.contains(node) || aliasTree.node(node).kind != ast::SyntaxKind::AliasDecl) {
          return zc::none;
        }
        for (const auto visiting : visitingAliases) {
          if (visiting == definition) {
            auto failure = signatureSourceFailure(
                SignatureSourceDiagnostic::RecursiveTypeAliasCycle, boundModule, node, node);
            if (failure != zc::none) { sink.add(zc::mv(ZC_ASSERT_NONNULL(failure))); }
            return zc::none;
          }
        }
        visitingAliases.add(definition);
        const ast::NodeId target(aliasTree.node(node).payload.words[ast::kAliasDeclTargetWord]);
        auto result = build(target);
        visitingAliases.removeLast();
        return result;
      }
      return zc::none;
    }
    if (kind != identity::DefinitionKind::Class && kind != identity::DefinitionKind::Struct &&
        kind != identity::DefinitionKind::Enum && kind != identity::DefinitionKind::Error) {
      return zc::none;
    }
    return intern(type::semantic::TypeData(
                      type::semantic::NominalTypeData{definition, zc::mv(argumentTypes)}),
                  TypeKeyPattern::nominal(definition, zc::mv(argumentPatterns)));
  }

  bool checkNamedTypeArgumentCount(identity::DefId definition, size_t actual, ast::NodeId site) {
    size_t total = 0;
    size_t required = 0;
    bool known = false;
    const auto countParameters = [&](const auto& parameters) {
      known = true;
      total = parameters.size();
      for (const auto& parameter : parameters) {
        if (parameter.defaultType == zc::none) ++required;
      }
    };
    if (importedSignatures != nullptr) {
      ZC_IF_SOME(imported, importedSignatures->lookupDefinition(definition)) {
        const auto& payload = imported.payload.variant();
        if (payload.is<NominalSignature>()) {
          countParameters(payload.get<NominalSignature>().genericParameters);
        } else if (payload.is<InterfaceSignature>()) {
          countParameters(payload.get<InterfaceSignature>().genericParameters);
        } else if (payload.is<TypeAliasSignature>()) {
          countParameters(payload.get<TypeAliasSignature>().genericParameters);
        }
      }
    }
    if (!known) {
      const auto& inventory = boundModule.definitions();
      ZC_IF_SOME(entry, inventory.definition(definition)) {
        const auto& tree = boundModule.tree();
        known = true;
        for (const auto& parameter : inventory.genericParameters()) {
          ZC_IF_SOME(owner, parameter.record.owner().definitionKey()) {
            if (owner != entry.key()) continue;
            ++total;
            if (!tree.contains(
                    ast::NodeId(tree.node(parameter.node)
                                    .payload.words[ast::kGenericTypeParamDefaultTyWord]))) {
              ++required;
            }
          }
        }
      }
    }
    if (!known || actual == total) return true;
    if (actual < required || actual > total) {
      recordTypeArgumentCount(site, actual < required ? required : total, actual);
    } else {
      // An omitted default needs substitution of earlier arguments before
      // the nominal or interface instantiation can be interned.
      recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, site, {});
    }
    return false;
  }

  /// \brief Resolve a local definition to its declaration node, or none when it
  /// is not declared in the bound module (an imported definition).
  zc::Maybe<ast::NodeId> localDefinitionNode(identity::DefId definition) const {
    for (const auto& candidate : boundModule.definitions().definitions()) {
      if (candidate.definition == definition) return candidate.node;
    }
    return zc::none;
  }

  /// \brief Read the direct super-interface instantiations of a local interface.
  zc::Maybe<zc::Vector<InterfaceInstantiation>> directSuperInterfaces(ast::NodeId interfaceNode) {
    const auto& tree = boundModule.tree();
    zc::Vector<InterfaceInstantiation> parents;
    const ast::NodeId parentsNode(
        tree.node(interfaceNode).payload.words[ast::kInterfaceDeclIfacesIdWord]);
    if (!tree.contains(parentsNode)) return zc::mv(parents);
    const auto& parentSyntax = tree.node(parentsNode);
    if (parentSyntax.kind != ast::SyntaxKind::ImplIfaceList) return zc::none;
    const ast::NodeList parentList{parentSyntax.payload.words[ast::kImplIfaceListIfacesFirstWord],
                                   parentSyntax.payload.words[ast::kImplIfaceListIfacesSizeWord]};
    if (!tree.contains(parentList)) return zc::none;
    for (const auto parent : tree.list(parentList)) {
      auto built = buildInterface(parent);
      if (built == zc::none) return zc::none;
      ZC_IF_SOME(value, built) { parents.add(zc::mv(value)); }
    }
    return zc::mv(parents);
  }

  /// \brief Enumerate the associated-type definitions declared directly on a
  /// local interface node (not including inherited types).
  zc::Maybe<zc::Vector<identity::DefId>> directAssociatedDefinitions(ast::NodeId interfaceNode) {
    const auto& tree = boundModule.tree();
    zc::Vector<identity::DefId> result;
    const ast::NodeId membersNode(
        tree.node(interfaceNode).payload.words[ast::kInterfaceDeclMembersIdWord]);
    if (!tree.contains(membersNode)) return zc::mv(result);
    const auto& memberSyntax = tree.node(membersNode);
    if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) return zc::none;
    const ast::NodeList members{memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
                                memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
    if (!tree.contains(members)) return zc::none;
    for (const auto member : tree.list(members)) {
      if (tree.contains(member) && tree.node(member).kind == ast::SyntaxKind::AssociatedTypeDecl) {
        auto def = boundModule.definitions().definitionAt(member);
        if (def == zc::none) return zc::none;
        result.add(ZC_ASSERT_NONNULL(def));
      }
    }
    return zc::mv(result);
  }

  /// \brief Emit one source failure into the owning build's failure sink.
  void recordSourceFailure(SignatureSourceDiagnostic diagnostic, ast::NodeId site,
                           zc::Vector<SignatureSourceArgument>&& arguments) {
    auto failure = signatureSourceFailure(diagnostic, boundModule, site, site);
    if (failure == zc::none) return;
    ZC_IF_SOME(value, failure) {
      for (auto& argument : arguments) { value.arguments.add(zc::mv(argument)); }
      sink.add(zc::mv(value));
    }
  }

  static SignatureSourceArgument definitionArg(identity::DefId definition) {
    return SignatureSourceArgument(SignatureDefinitionDisplayArg{definition});
  }
  static SignatureSourceArgument identifierArg(identity::SemanticIdentifier identifier) {
    return SignatureSourceArgument(SignatureIdentifierDisplayArg{zc::mv(identifier)});
  }
  static SignatureSourceArgument typeArg(identity::SemanticTypeId type) {
    return SignatureSourceArgument(SignatureTypeDisplayArg{type});
  }

  /// \brief Record one two-definition object-safety failure.
  bool emitDynFailure(SignatureSourceDiagnostic diagnostic, ast::NodeId site, identity::DefId first,
                      zc::Maybe<identity::DefId> second = zc::none) {
    zc::Vector<SignatureSourceArgument> arguments;
    arguments.add(definitionArg(first));
    ZC_IF_SOME(value, second) { arguments.add(definitionArg(value)); }
    recordSourceFailure(diagnostic, site, zc::mv(arguments));
    return true;
  }

  /// \brief Select the first intrinsic object-safety cause by RFC 0005 flowchart
  /// priority (OS-1, OS-2, OS-3, OS-5, OS-6; OS-7 is checked separately).
  bool selectIntrinsicCause(ast::NodeId site, identity::DefId interface,
                            zc::ArrayPtr<const ObjectSafetyCause> causes) {
    for (const auto& cause : causes) {
      const auto& value = cause.variant();
      if (value.is<GenericMethodCause>()) {
        return emitDynFailure(SignatureSourceDiagnostic::DynGenericMethod, site, interface,
                              value.get<GenericMethodCause>().method);
      }
    }
    for (const auto& cause : causes) {
      const auto& value = cause.variant();
      if (value.is<ReturnsSelfCause>()) {
        return emitDynFailure(SignatureSourceDiagnostic::DynSelfReturn, site, interface,
                              value.get<ReturnsSelfCause>().method);
      }
    }
    for (const auto& cause : causes) {
      const auto& value = cause.variant();
      if (value.is<MovesSelfCause>()) {
        return emitDynFailure(SignatureSourceDiagnostic::DynMoveSelf, site, interface,
                              value.get<MovesSelfCause>().method);
      }
    }
    for (const auto& cause : causes) {
      const auto& value = cause.variant();
      if (value.is<StaticMethodCause>()) {
        return emitDynFailure(SignatureSourceDiagnostic::DynStaticMethod, site, interface);
      }
    }
    for (const auto& cause : causes) {
      const auto& value = cause.variant();
      if (value.is<GenericAssociatedTypeCause>()) {
        return emitDynFailure(SignatureSourceDiagnostic::DynGatNotAllowed, site, interface,
                              value.get<GenericAssociatedTypeCause>().associated);
      }
    }
    for (const auto& cause : causes) {
      const auto& value = cause.variant();
      if (value.is<UnsizedParameterCause>()) {
        const auto& unsized = value.get<UnsizedParameterCause>();
        zc::Vector<SignatureSourceArgument> arguments;
        arguments.add(definitionArg(interface));
        arguments.add(definitionArg(unsized.method));
        arguments.add(typeArg(unsized.type));
        recordSourceFailure(SignatureSourceDiagnostic::DynUnsizedParameter, site,
                            zc::mv(arguments));
        return true;
      }
    }
    return false;
  }

  /// \brief When a dyn principal type path resolves to a non-interface
  /// definition, record ZOM4110 at the principal node. Returns false for an
  /// unresolvable path (binder owns that error) and true for a definition of
  /// any kind.
  bool recordNonInterfacePrincipal(ast::NodeId principalNode) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(principalNode) ||
        tree.node(principalNode).kind != ast::SyntaxKind::NamedTypeExpr) {
      return false;
    }
    auto definition = resolvedDefinition(
        ast::NodeId(tree.node(principalNode).payload.words[ast::kNamedTypeExprPathWord]));
    if (definition == zc::none) { return false; }
    ZC_IF_SOME(record, identities.definition(ZC_ASSERT_NONNULL(definition))) {
      // Type aliases resolve to their target through buildNamedDefinition,
      // but buildInterface only admits interfaces directly. Leave the alias
      // to the buildInterface none-return path instead of mislabeling the
      // alias target as a non-interface principal.
      if (record.record().kind() == identity::DefinitionKind::Interface ||
          record.record().kind() == identity::DefinitionKind::TypeAlias) {
        return true;
      }
    } else {
      return false;
    }
    zc::Vector<SignatureSourceArgument> arguments;
    arguments.add(definitionArg(ZC_ASSERT_NONNULL(definition)));
    recordSourceFailure(SignatureSourceDiagnostic::DynPrincipalNotInterface, principalNode,
                        zc::mv(arguments));
    return true;
  }

  /// \brief Build an existential `dyn I<...>` type, validating object safety
  /// (OS-0..OS-7) and the head associated-type bindings. On any object-safety
  /// failure the failure is recorded on the builder sink and none is returned.
  zc::Maybe<BuiltSourceType> buildDyn(ast::NodeId node) {
    const auto& tree = boundModule.tree();
    const auto& syntax = tree.node(node);
    const ast::NodeId principalNode(syntax.payload.words[ast::kDynTypeExprPrincipalWord]);
    if (!recordNonInterfacePrincipal(principalNode)) {
      // A non-path principal is structurally impossible; an unresolvable
      // principal path is the same unknown type name as any other type
      // position, so close it with ZOM4120 instead of an invariant.
      recordUnresolvedTypeName(principalNode);
      return zc::none;
    }
    auto principalInterface = buildInterface(principalNode);
    if (principalInterface == zc::none) return zc::none;
    auto principalPattern = buildPatternInterface(principalNode);
    if (principalPattern == zc::none) return zc::none;
    identity::DefId interfaceDef = ZC_ASSERT_NONNULL(principalInterface).interface;
    zc::Vector<identity::SemanticTypeId> interfaceArgs;
    ZC_IF_SOME(value, principalInterface) {
      for (const auto argument : value.arguments) { interfaceArgs.add(argument); }
    }
    zc::Vector<TypeKeyPattern> interfaceArgPatterns;
    ZC_IF_SOME(value, principalPattern) {
      for (auto& argument : value.arguments) { interfaceArgPatterns.add(zc::mv(argument)); }
    }

    auto interfaceNode = localDefinitionNode(interfaceDef);
    if (interfaceNode == zc::none) {
      // Imported principal: object safety cannot be re-analyzed from local
      // syntax in this slice.
      return zc::none;
    }

    // OS-0: the super-interface closure must itself be object safe.
    {
      auto parents = directSuperInterfaces(ZC_ASSERT_NONNULL(interfaceNode));
      if (parents == zc::none) return zc::none;
      ZC_IF_SOME(supers, parents) {
        for (const auto& super : supers) {
          auto superNode = localDefinitionNode(super.interface);
          if (superNode == zc::none) continue;
          auto superCauses =
              analyzeInterfaceObjectSafety(ZC_ASSERT_NONNULL(superNode), genericParameters);
          if (superCauses == zc::none) continue;
          if (ZC_ASSERT_NONNULL(superCauses).size() != 0) {
            zc::Vector<SignatureSourceArgument> arguments;
            arguments.add(definitionArg(interfaceDef));
            arguments.add(definitionArg(super.interface));
            recordSourceFailure(SignatureSourceDiagnostic::DynSuperNotObjectSafe, node,
                                zc::mv(arguments));
            return zc::none;
          }
        }
      }
    }

    auto causes = analyzeInterfaceObjectSafety(ZC_ASSERT_NONNULL(interfaceNode), genericParameters);
    if (causes == zc::none) { return zc::none; }
    if (selectIntrinsicCause(node, interfaceDef, ZC_ASSERT_NONNULL(causes).asPtr())) {
      return zc::none;
    }

    // Collect the principal's associated-type names and validate head bindings.
    zc::Vector<AssociatedBinding> bindings =
        readAssociatedBindings(node, ZC_ASSERT_NONNULL(interfaceNode), interfaceDef);
    if (bindings.size() == 0 && hasAssociatedBindingList(syntax)) {
      return zc::none;  // malformed binding list (reported for unknown/duplicate names)
    }
    // OS-4: every non-generic associated type must be bound in the dyn head.
    {
      auto ownAssociated = directAssociatedDefinitions(ZC_ASSERT_NONNULL(interfaceNode));
      if (ownAssociated == zc::none) return zc::none;
      ZC_IF_SOME(associated, ownAssociated) {
        for (const auto associatedDef : associated) {
          if (isGenericAssociatedType(associatedDef)) continue;  // handled as OS-6 above
          bool bound = false;
          for (const auto& binding : bindings) {
            if (binding.associated == associatedDef) { bound = true; }
          }
          if (!bound) {
            zc::Vector<SignatureSourceArgument> arguments;
            arguments.add(definitionArg(interfaceDef));
            arguments.add(definitionArg(associatedDef));
            recordSourceFailure(SignatureSourceDiagnostic::DynUnassociatedType, node,
                                zc::mv(arguments));
            return zc::none;
          }
        }
      }
    }

    auto interned = internExistential(interfaceDef, zc::mv(interfaceArgs),
                                      zc::mv(interfaceArgPatterns), zc::mv(bindings));
    return interned;
  }

  bool isGenericAssociatedType(identity::DefId associatedDef) {
    ZC_IF_SOME(node, localDefinitionNode(associatedDef)) {
      const auto& tree = boundModule.tree();
      if (tree.contains(node) && tree.node(node).kind == ast::SyntaxKind::AssociatedTypeDecl) {
        return tree.contains(
            ast::NodeId(tree.node(node).payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]));
      }
    }
    return false;
  }

  bool hasAssociatedBindingList(const ast::Node& dynSyntax) const {
    return boundModule.tree().contains(
        ast::NodeId(dynSyntax.payload.words[ast::kDynTypeExprAssocBindingsIdWord]));
  }

  struct AssociatedBinding {
    identity::DefId associated;
    identity::SemanticTypeId type;
    TypeKeyPattern pattern;
  };

  /// \brief Read and resolve the `<Name = T>` bindings of a dyn head, emitting
  /// ZOM4055 for a duplicate. Names must resolve to associated types declared by
  /// the principal interface.
  /// \brief Whether an associated-type name is declared by a super-interface in
  /// the principal's heritage closure. Direct members are resolved separately.
  /// Returns false when a parent cannot be resolved locally; the heritage rail
  /// rejects that malformation on its own. Used to distinguish an inherited
  /// name (4109 unsupported) from a genuinely unknown name (4108).
  bool isInheritedAssociatedName(ast::NodeId principalNode, ast::IdentId nameId) {
    const auto& tree = boundModule.tree();
    zc::Vector<ast::NodeId> pending;
    zc::Vector<ast::NodeId> visited;
    auto enqueue = [&](ast::NodeId node) {
      for (const auto prior : visited) {
        if (prior == node) { return; }
      }
      visited.add(node);
      pending.add(node);
    };
    auto seedParents = directSuperInterfaces(principalNode);
    if (seedParents == zc::none) { return false; }
    ZC_IF_SOME(supers, seedParents) {
      for (const auto& super : supers) {
        auto superNode = localDefinitionNode(super.interface);
        if (superNode != zc::none) { enqueue(ZC_ASSERT_NONNULL(superNode)); }
      }
    }
    for (size_t head = 0; head < pending.size(); ++head) {
      const auto current = pending[head];
      auto associated = directAssociatedDefinitions(current);
      if (associated != zc::none) {
        ZC_IF_SOME(defs, associated) {
          for (const auto def : defs) {
            auto defNode = localDefinitionNode(def);
            if (defNode == zc::none) { continue; }
            const auto candidateName =
                ast::IdentId(tree.node(ZC_ASSERT_NONNULL(defNode))
                                 .payload.words[ast::kAssociatedTypeDeclNameWord]);
            if (tree.ident(candidateName) == tree.ident(nameId)) { return true; }
          }
        }
      }
      auto parents = directSuperInterfaces(current);
      if (parents == zc::none) { continue; }
      ZC_IF_SOME(supers, parents) {
        for (const auto& super : supers) {
          auto superNode = localDefinitionNode(super.interface);
          if (superNode != zc::none) { enqueue(ZC_ASSERT_NONNULL(superNode)); }
        }
      }
    }
    return false;
  }

  zc::Vector<AssociatedBinding> readAssociatedBindings(ast::NodeId dynNode,
                                                       ast::NodeId interfaceNode,
                                                       identity::DefId interfaceDef) {
    const auto& tree = boundModule.tree();
    zc::Vector<AssociatedBinding> bindings;
    const ast::NodeId listNode(
        tree.node(dynNode).payload.words[ast::kDynTypeExprAssocBindingsIdWord]);
    if (!tree.contains(listNode)) return bindings;
    if (tree.node(listNode).kind != ast::SyntaxKind::DynTypeAssocBindingList) return bindings;
    const ast::NodeList bindingNodes{
        tree.node(listNode).payload.words[ast::kDynTypeAssocBindingListBindingsFirstWord],
        tree.node(listNode).payload.words[ast::kDynTypeAssocBindingListBindingsSizeWord]};
    if (!tree.contains(bindingNodes)) return bindings;
    auto ownAssociated = directAssociatedDefinitions(interfaceNode);
    bool listRejected = false;
    for (const auto bindingNode : tree.list(bindingNodes)) {
      if (!tree.contains(bindingNode) ||
          tree.node(bindingNode).kind != ast::SyntaxKind::DynTypeAssocBinding) {
        bindings.clear();
        return bindings;
      }
      const auto& bindingSyntax = tree.node(bindingNode);
      const auto nameId =
          ast::IdentId(bindingSyntax.payload.words[ast::kDynTypeAssocBindingNameWord]);
      const ast::NodeId bindingType(bindingSyntax.payload.words[ast::kDynTypeAssocBindingTyWord]);
      identity::DefId associated;
      bool resolved = false;
      ZC_IF_SOME(candidates, ownAssociated) {
        for (const auto candidate : candidates) {
          auto candidateNode = localDefinitionNode(candidate);
          if (candidateNode == zc::none) continue;
          const auto candidateName =
              ast::IdentId(tree.node(ZC_ASSERT_NONNULL(candidateNode))
                               .payload.words[ast::kAssociatedTypeDeclNameWord]);
          if (tree.ident(candidateName) == tree.ident(nameId)) {
            associated = candidate;
            resolved = true;
            break;
          }
        }
      }
      if (!resolved) {
        // Keep scanning the remaining bindings so a later unknown/duplicate
        // name is reported in the same pass, then fail the whole list.
        listRejected = true;
        auto name = identity::SemanticIdentifier::fromSource(tree.ident(nameId));
        if (name != zc::none) {
          zc::Vector<SignatureSourceArgument> arguments;
          arguments.add(identifierArg(ZC_ASSERT_NONNULL(zc::mv(name))));
          arguments.add(definitionArg(interfaceDef));
          const auto diagnostic =
              isInheritedAssociatedName(interfaceNode, nameId)
                  ? SignatureSourceDiagnostic::DynInheritedAssociatedTypeBindingUnsupported
                  : SignatureSourceDiagnostic::DynUnknownAssociatedTypeBinding;
          recordSourceFailure(diagnostic, bindingNode, zc::mv(arguments));
        }
        continue;
      }
      for (const auto& existing : bindings) {
        if (existing.associated == associated) {
          zc::Vector<SignatureSourceArgument> arguments;
          arguments.add(definitionArg(associated));
          arguments.add(definitionArg(interfaceDef));
          recordSourceFailure(SignatureSourceDiagnostic::DynDuplicateAssociatedTypeBinding,
                              bindingNode, zc::mv(arguments));
          bindings.clear();
          return bindings;
        }
      }
      auto builtType = build(bindingType);
      if (builtType == zc::none) {
        bindings.clear();
        return bindings;
      }
      ZC_IF_SOME(value, builtType) {
        bindings.add(AssociatedBinding{associated, value.type, zc::mv(value.pattern)});
      }
    }
    if (listRejected) {
      bindings.clear();
      return bindings;
    }
    return bindings;
  }

  /// \brief Intern an existential type with the principal argument patterns.
  zc::Maybe<BuiltSourceType> internExistential(identity::DefId interfaceDef,
                                               zc::Vector<identity::SemanticTypeId>&& interfaceArgs,
                                               zc::Vector<TypeKeyPattern>&& interfaceArgPatterns,
                                               zc::Vector<AssociatedBinding>&& bindings) {
    zc::Vector<type::semantic::AssociatedTypeBindingData> dataBindings(bindings.size());
    zc::Vector<PatternAssociatedTypeBinding> patternBindings(bindings.size());
    for (auto& binding : bindings) {
      dataBindings.add(type::semantic::AssociatedTypeBindingData{binding.associated, binding.type});
      patternBindings.add(
          PatternAssociatedTypeBinding{binding.associated, zc::mv(binding.pattern)});
    }
    return intern(type::semantic::TypeData(type::semantic::ExistentialTypeData{
                      type::semantic::ExistentialInterfaceData{interfaceDef, zc::mv(interfaceArgs)},
                      zc::Vector<type::semantic::ExistentialInterfaceData>(),
                      zc::Vector<identity::DefId>(), zc::mv(dataBindings)}),
                  TypeKeyPattern::existential(PatternExistentialType{
                      PatternExistentialInterface{interfaceDef, zc::mv(interfaceArgPatterns)},
                      zc::Vector<PatternExistentialInterface>(), zc::Vector<identity::DefId>(),
                      zc::mv(patternBindings)}));
  }

  zc::Maybe<BuiltSourceType> buildTuple(const ast::Node& syntax) {
    const auto& tree = boundModule.tree();
    const ast::NodeList elements{syntax.payload.words[ast::kTupleTypeExprElemsFirstWord],
                                 syntax.payload.words[ast::kTupleTypeExprElemsSizeWord]};
    if (!tree.contains(elements)) return zc::none;
    zc::Vector<identity::SemanticTypeId> elementTypes(elements.size);
    zc::Vector<TypeKeyPattern> elementPatterns(elements.size);
    for (const auto element : tree.list(elements)) {
      auto built = build(element);
      if (built == zc::none) return zc::none;
      ZC_IF_SOME(value, built) {
        elementTypes.add(value.type);
        elementPatterns.add(zc::mv(value.pattern));
      }
    }
    return intern(type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(elementTypes)}),
                  TypeKeyPattern::tuple(zc::mv(elementPatterns)));
  }

  zc::Maybe<uint64_t> arrayLength(ast::NodeId expression) const {
    const auto& tree = boundModule.tree();
    if (!tree.contains(expression)) return zc::none;
    const auto& syntax = tree.node(expression);
    if (syntax.kind != ast::SyntaxKind::IntLiteral) return zc::none;
    const auto base = syntax.payload.words[ast::kIntLiteralBaseWord];
    if (base != 2 && base != 8 && base != 10 && base != 16) return zc::none;
    const auto text = tree.bigInt(ast::BigIntId(syntax.payload.words[ast::kIntLiteralValueWord]));
    uint64_t value = 0;
    for (const auto character : text) {
      if (character == '_') continue;
      uint8_t digit = 0xff;
      if (character >= '0' && character <= '9') digit = static_cast<uint8_t>(character - '0');
      if (character >= 'a' && character <= 'f') {
        digit = static_cast<uint8_t>(character - 'a' + 10);
      }
      if (character >= 'A' && character <= 'F') {
        digit = static_cast<uint8_t>(character - 'A' + 10);
      }
      if (digit >= base || value > (UINT64_MAX - digit) / base) return zc::none;
      value = value * base + digit;
    }
    return value;
  }

  zc::Maybe<BuiltSourceType> buildFixedArray(uint32_t elementWord, uint32_t lengthWord) {
    auto length = arrayLength(ast::NodeId(lengthWord));
    if (length == zc::none) {
      // A fixed-array length must be an integer literal that fits in a
      // machine word. Every other length form is ordinary user input, so it
      // drains on the source-failure rail instead of falling through to a
      // signature invariant. The binder already reports this for callable
      // headers; field, class-member, and alias positions reach the checker
      // without that gate, so this is their single funnel.
      auto failure =
          signatureSourceFailure(SignatureSourceDiagnostic::ConstantExpressionNotAllowed,
                                 boundModule, ast::NodeId(lengthWord), ast::NodeId(lengthWord));
      if (failure != zc::none) { sink.add(zc::mv(ZC_ASSERT_NONNULL(failure))); }
      return zc::none;
    }
    uint64_t value = 0;
    ZC_IF_SOME(admitted, length) { value = admitted; }
    auto element = build(ast::NodeId(elementWord));
    if (element == zc::none) return zc::none;
    ZC_IF_SOME(built, element) {
      return intern(type::semantic::TypeData(type::semantic::FixedArrayTypeData{built.type, value}),
                    TypeKeyPattern::fixedArray(zc::mv(built.pattern), value));
    }
    return zc::none;
  }

  zc::Maybe<BuiltSourceType> buildArray(const ast::Node& syntax) {
    const ast::NodeId element(syntax.payload.words[ast::kArrayTypeExprElemWord]);
    return buildUnary(
        element,
        [](identity::SemanticTypeId value) {
          return type::semantic::TypeData(type::semantic::DynamicArrayTypeData{value});
        },
        [](TypeKeyPattern&& value) { return TypeKeyPattern::dynamicArray(zc::mv(value)); });
  }

  zc::Maybe<BuiltSourceType> buildReference(const ast::Node& syntax, bool raw) {
    const auto elementWord =
        raw ? ast::kRawPointerTypeExprElemWord : ast::kReferenceTypeExprElemWord;
    const auto mutabilityWord =
        raw ? ast::kRawPointerTypeExprIsMutWord : ast::kReferenceTypeExprIsMutWord;
    const auto mutability =
        syntax.payload.words[mutabilityWord] != 0 ? Mutability::Mutable : Mutability::Const;
    auto element = build(ast::NodeId(syntax.payload.words[elementWord]));
    if (element == zc::none) return zc::none;
    ZC_IF_SOME(value, element) {
      if (raw) {
        return intern(
            type::semantic::TypeData(type::semantic::RawPointerTypeData{mutability, value.type}),
            TypeKeyPattern::rawPointer(mutability, zc::mv(value.pattern)));
      }
      return intern(
          type::semantic::TypeData(type::semantic::ReferenceTypeData{mutability, value.type}),
          TypeKeyPattern::reference(mutability, zc::mv(value.pattern)));
    }
    return zc::none;
  }

  zc::Maybe<BuiltSourceType> buildFunction(const ast::Node& syntax) {
    const auto& tree = boundModule.tree();
    const ast::NodeList parameters{syntax.payload.words[ast::kFunctionTypeExprParamsFirstWord],
                                   syntax.payload.words[ast::kFunctionTypeExprParamsSizeWord]};
    if (!tree.contains(parameters)) return zc::none;
    zc::Vector<identity::SemanticTypeId> parameterTypes(parameters.size);
    zc::Vector<TypeKeyPattern> parameterPatterns(parameters.size);
    for (const auto parameter : tree.list(parameters)) {
      auto built = build(parameter);
      if (built == zc::none) return zc::none;
      ZC_IF_SOME(value, built) {
        parameterTypes.add(value.type);
        parameterPatterns.add(zc::mv(value.pattern));
      }
    }
    auto success = build(ast::NodeId(syntax.payload.words[ast::kFunctionTypeExprRetTyWord]));
    if (success == zc::none) return zc::none;
    zc::Maybe<identity::SemanticTypeId> raisesType;
    zc::Maybe<TypeKeyPattern> raisesPattern;
    const ast::NodeId raisesNode(syntax.payload.words[ast::kFunctionTypeExprRaisesWord]);
    if (tree.contains(raisesNode)) {
      auto raises = build(raisesNode);
      if (raises == zc::none) return zc::none;
      ZC_IF_SOME(value, raises) {
        raisesType = value.type;
        raisesPattern = zc::mv(value.pattern);
      }
    }
    ZC_IF_SOME(successValue, success) {
      return intern(
          type::semantic::TypeData(type::semantic::FunctionTypeData{
              zc::mv(parameterTypes), successValue.type, zc::mv(raisesType)}),
          TypeKeyPattern::function(PatternFunctionType{
              zc::mv(parameterPatterns), zc::mv(successValue.pattern), zc::mv(raisesPattern)}));
    }
    return zc::none;
  }

  // One member of a union or intersection under construction: the built type
  // together with its RFC 0015 impl-matching pattern and canonical type key.
  struct BuiltSetMember final {
    BuiltSourceType value;
    zc::Array<uint8_t> key;
  };

  // Applies RFC 0005 canonical union/intersection member canonicalization to an
  // already-built member set: absorb the identity element (Never in a union,
  // Any in an intersection), collapse to the annihilator (Any in a union, Never
  // in an intersection), sort and deduplicate members by canonical key bytes,
  // and reduce an empty set to Never/Any and a single member to that member.
  //
  // Both keys describe the same members. A nested set must already satisfy the
  // closed semantic type encoder's admissibility rules.
  zc::Maybe<BuiltSourceType> canonicalizeSet(zc::Vector<BuiltSetMember>&& members, bool isUnion) {
    const auto identityKind = isUnion ? PrimitiveKind::Never : PrimitiveKind::Any;
    const auto annihilatorKind = isUnion ? PrimitiveKind::Any : PrimitiveKind::Never;
    zc::Vector<BuiltSetMember> retained(members.size());
    for (auto& member : members) {
      auto lookup = semanticTypes.get(member.value.type);
      if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
      const auto& data = lookup.get<type::SemanticTypeLookup>().data();
      if (data.is<type::semantic::PrimitiveTypeData>()) {
        const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
        // The annihilator swallows the whole set (T | Any is Any, T & Never is
        // Never); the identity element drops out (T | Never is T, T & Any is T).
        if (kind == annihilatorKind) return buildPrimitiveType(annihilatorKind);
        if (kind == identityKind) continue;
      }
      retained.add(zc::mv(member));
    }
    for (size_t index = 1; index < retained.size(); ++index) {
      auto current = zc::mv(retained[index]);
      size_t insertion = index;
      while (insertion > 0 && lessBytes(current.key.asPtr(), retained[insertion - 1].key.asPtr())) {
        retained[insertion] = zc::mv(retained[insertion - 1]);
        --insertion;
      }
      retained[insertion] = zc::mv(current);
    }
    zc::Vector<BuiltSetMember> unique(retained.size());
    for (auto& member : retained) {
      if (unique.size() != 0 && sameBytes(unique.back().key.asPtr(), member.key.asPtr())) {
        continue;
      }
      unique.add(zc::mv(member));
    }
    if (unique.size() == 0) return buildPrimitiveType(identityKind);
    if (unique.size() == 1) return zc::mv(unique[0].value);
    zc::Vector<identity::SemanticTypeId> types(unique.size());
    struct KeyedPattern final {
      TypeKeyPattern pattern;
      TypeKeyPatternKey key;
    };
    zc::Vector<KeyedPattern> orderedPatterns(unique.size());
    for (auto& member : unique) {
      types.add(member.value.type);
      // Pattern keys inline their children and have their own canonical order.
      auto key =
          SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(member.value.pattern, identities);
      if (key == zc::none) return zc::none;
      orderedPatterns.add(
          KeyedPattern{zc::mv(member.value.pattern), zc::mv(ZC_ASSERT_NONNULL(key))});
    }
    // zc provides no comparison sort for a mutable array view.
    std::sort(orderedPatterns.begin(), orderedPatterns.end(),
              [](const auto& left, const auto& right) {
                return lessBytes(left.key.bytes(), right.key.bytes());
              });
    zc::Vector<TypeKeyPattern> patterns(orderedPatterns.size());
    for (auto& entry : orderedPatterns) { patterns.add(zc::mv(entry.pattern)); }
    if (isUnion) {
      return intern(type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(types)}),
                    TypeKeyPattern::unionOf(zc::mv(patterns)));
    }
    return intern(type::semantic::TypeData(type::semantic::IntersectionTypeData{zc::mv(types)}),
                  TypeKeyPattern::intersection(zc::mv(patterns)));
  }

  zc::Maybe<BuiltSourceType> buildPrimitiveType(PrimitiveKind kind) {
    return intern(type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}),
                  TypeKeyPattern::primitive(kind));
  }

  zc::Maybe<BuiltSetMember> wrapMember(BuiltSourceType&& value) {
    auto lookup = semanticTypes.get(value.type);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    return BuiltSetMember{zc::mv(value), zc::heapArray<uint8_t>(
                                             lookup.get<type::SemanticTypeLookup>().key().bytes())};
  }

  zc::Maybe<BuiltSetMember> buildSetMember(ast::NodeId node) {
    auto built = build(node);
    ZC_IF_SOME(value, built) { return wrapMember(zc::mv(value)); }
    return zc::none;
  }

  zc::Maybe<BuiltSourceType> buildSet(ast::NodeList nodes, bool isUnion) {
    const auto& tree = boundModule.tree();
    if (!tree.contains(nodes)) return zc::none;
    zc::Vector<BuiltSetMember> members(nodes.size);
    for (const auto node : tree.list(nodes)) {
      auto member = buildSetMember(node);
      if (member == zc::none) return zc::none;
      ZC_IF_SOME(value, member) { members.add(zc::mv(value)); }
    }
    return canonicalizeSet(zc::mv(members), isUnion);
  }

  zc::Maybe<BuiltSourceType> buildObject(const ast::Node& syntax) {
    const auto& tree = boundModule.tree();
    const ast::NodeList members{syntax.payload.words[ast::kObjectTypeExprMembersFirstWord],
                                syntax.payload.words[ast::kObjectTypeExprMembersSizeWord]};
    if (!tree.contains(members)) return zc::none;
    struct BuiltField final {
      type::semantic::ObjectFieldData data;
      PatternObjectField pattern;
      zc::Array<uint8_t> key;
    };
    zc::Vector<BuiltField> fields(members.size);
    for (const auto member : tree.list(members)) {
      if (!tree.contains(member)) return zc::none;
      const auto& fieldSyntax = tree.node(member);
      if (fieldSyntax.kind != ast::SyntaxKind::ObjectTypeMember) return zc::none;
      auto name = identity::SemanticIdentifier::fromSource(
          tree.ident(ast::IdentId(fieldSyntax.payload.words[ast::kObjectTypeMemberNameWord])));
      auto fieldType = build(ast::NodeId(fieldSyntax.payload.words[ast::kObjectTypeMemberTyWord]));
      if (name == zc::none || fieldType == zc::none) return zc::none;
      const auto mutability = fieldSyntax.payload.words[ast::kObjectTypeMemberIsMutWord] != 0
                                  ? Mutability::Mutable
                                  : Mutability::Const;
      const auto presence = fieldSyntax.payload.words[ast::kObjectTypeMemberIsOptionalWord] != 0
                                ? FieldPresence::Optional
                                : FieldPresence::Required;
      ZC_IF_SOME(identifier, name) {
        ZC_IF_SOME(value, fieldType) {
          identity::CanonicalEncoder encoder;
          identifier.encode(encoder);
          fields.add(BuiltField{
              type::semantic::ObjectFieldData{identifier.clone(), value.type, mutability, presence},
              PatternObjectField{zc::mv(identifier), zc::mv(value.pattern), mutability, presence},
              encoder.finish()});
        }
      }
    }
    for (size_t index = 1; index < fields.size(); ++index) {
      auto current = zc::mv(fields[index]);
      size_t insertion = index;
      while (insertion > 0 && lessBytes(current.key.asPtr(), fields[insertion - 1].key.asPtr())) {
        fields[insertion] = zc::mv(fields[insertion - 1]);
        --insertion;
      }
      fields[insertion] = zc::mv(current);
    }
    for (size_t index = 1; index < fields.size(); ++index) {
      if (sameBytes(fields[index - 1].key.asPtr(), fields[index].key.asPtr())) return zc::none;
    }
    zc::Vector<type::semantic::ObjectFieldData> data(fields.size());
    zc::Vector<PatternObjectField> patterns(fields.size());
    for (auto& field : fields) {
      data.add(zc::mv(field.data));
      patterns.add(zc::mv(field.pattern));
    }
    return intern(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(data)}),
                  TypeKeyPattern::object(zc::mv(patterns)));
  }

  zc::Maybe<BuiltSourceType> buildOptional(const ast::Node& syntax) {
    // `T?` normalizes to the canonical union `T | Null` (RFC 0005). The shared
    // canonicalization path handles the degenerate cases (`Null?` collapses to
    // `Null`, `never?` collapses to `Null`, `any?` collapses to `Any`) and the
    // member ordering, so this builder only assembles the two members.
    auto inner = build(ast::NodeId(syntax.payload.words[ast::kOptionalTypeExprInnerWord]));
    if (inner == zc::none) return zc::none;
    auto nullMember = buildPrimitiveType(PrimitiveKind::Null);
    if (nullMember == zc::none) return zc::none;
    zc::Vector<BuiltSetMember> members(2);
    ZC_IF_SOME(value, inner) {
      auto wrapped = wrapMember(zc::mv(value));
      if (wrapped == zc::none) return zc::none;
      ZC_IF_SOME(member, wrapped) { members.add(zc::mv(member)); }
    }
    ZC_IF_SOME(value, nullMember) {
      auto wrapped = wrapMember(zc::mv(value));
      if (wrapped == zc::none) return zc::none;
      ZC_IF_SOME(member, wrapped) { members.add(zc::mv(member)); }
    }
    return canonicalizeSet(zc::mv(members), /*isUnion=*/true);
  }

  const driver::module_graph_query::CheckerBoundModuleView& boundModule;
  const CheckerIdentityAuthority& identities;
  type::SemanticTypeStore& semanticTypes;
  zc::ArrayPtr<const identity::GenericParameterId> genericParameters;
  zc::Vector<SignatureSourceFailureRef>& sink;
  zc::Maybe<identity::DefId> contextualInterface;
  /// \brief Ground success type of the core task-spawn intrinsic when the caller
  /// has one. Only the return- and field-position builders receive it, so a task
  /// handle reaching either position is reported as a concurrency gap while
  /// every other position keeps the unresolved-name diagnostic.
  zc::Maybe<identity::SemanticTypeId> taskHandleType;
  /// \brief Requester-scoped imported signature view used to authorize the
  /// import binding that names the handle. Null means no cross-module
  /// resolution on this builder.
  const cross_module::ImportedSignatureView* importedSignatures;
  bool lexicalTypeScope;
  // Stack of type alias definitions currently being resolved on this builder,
  // used to detect recursive alias cycles (A = B, B = A).
  zc::Vector<identity::DefId> visitingAliases;

  static zc::Maybe<ast::NodeList> methodParameterList(const ast::Tree& tree,
                                                      ast::NodeId methodNode) {
    if (!tree.contains(methodNode) || tree.node(methodNode).kind != ast::SyntaxKind::MethodDecl) {
      return zc::none;
    }
    const ast::NodeId list(tree.node(methodNode).payload.words[ast::kMethodDeclParamsIdWord]);
    if (!tree.contains(list) || tree.node(list).kind != ast::SyntaxKind::FunctionParameterList) {
      return zc::none;
    }
    return ast::NodeList{tree.node(list).payload.words[ast::kFunctionParameterListParamsFirstWord],
                         tree.node(list).payload.words[ast::kFunctionParameterListParamsSizeWord]};
  }

  static zc::Maybe<ast::NodeId> receiverParameter(const ast::Tree& tree,
                                                  const ast::NodeList& parameters) {
    if (!tree.contains(parameters) || parameters.size == 0) return zc::none;
    const ast::NodeId first = tree.list(parameters)[0];
    if (!tree.contains(first) || tree.node(first).kind != ast::SyntaxKind::FunctionParameterDecl) {
      return zc::none;
    }
    const uint32_t nameWord = tree.node(first).payload.words[ast::kFunctionParameterDeclNameWord];
    if (!isReceiverName(tree, nameWord)) return zc::none;
    return first;
  }

  zc::Maybe<identity::CallableParameterKey> parameterKeyForNode(ast::NodeId parameterNode) {
    for (const auto& entry : boundModule.definitions().callableParameters()) {
      if (entry.node != parameterNode) continue;
      return materializedCallableParameterKey(identities, entry);
    }
    return zc::none;
  }

public:
  /// \brief Collect intrinsic object-safety causes (OS-1/2/3/5/6/7) of one local
  /// interface from its member declarations.
  zc::Maybe<zc::Vector<ObjectSafetyCause>> analyzeInterfaceObjectSafety(
      ast::NodeId interfaceNode,
      zc::ArrayPtr<const identity::GenericParameterId> interfaceGenerics) {
    const auto& tree = boundModule.tree();
    const ast::NodeId membersNode(
        tree.node(interfaceNode).payload.words[ast::kInterfaceDeclMembersIdWord]);
    zc::Vector<ObjectSafetyCause> causes;
    if (!tree.contains(membersNode)) return zc::mv(causes);
    const auto& memberSyntax = tree.node(membersNode);
    if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) return zc::none;
    const ast::NodeList members{memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
                                memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
    if (!tree.contains(members)) return zc::none;
    for (const auto member : tree.list(members)) {
      if (!tree.contains(member)) return zc::none;
      if (tree.node(member).kind == ast::SyntaxKind::MethodDecl) {
        analyzeMethodObjectSafety(member, interfaceGenerics, causes);
      } else if (tree.node(member).kind == ast::SyntaxKind::AssociatedTypeDecl) {
        auto def = boundModule.definitions().definitionAt(member);
        if (def == zc::none) return zc::none;
        const ast::NodeId typeParams(
            tree.node(member).payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]);
        if (tree.contains(typeParams)) {
          causes.add(ObjectSafetyCause(GenericAssociatedTypeCause{ZC_ASSERT_NONNULL(def)}));
        }
      }
    }
    return zc::mv(causes);
  }

  void analyzeMethodObjectSafety(ast::NodeId methodNode,
                                 zc::ArrayPtr<const identity::GenericParameterId> interfaceGenerics,
                                 zc::Vector<ObjectSafetyCause>& causes) {
    const auto& tree = boundModule.tree();
    auto methodDef = boundModule.definitions().definitionAt(methodNode);
    if (methodDef == zc::none) return;
    identity::DefId method = ZC_ASSERT_NONNULL(methodDef);
    const auto& syntax = tree.node(methodNode);

    // OS-1: a method that introduces its own type parameters.
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kMethodDeclTypeParamsIdWord]))) {
      causes.add(ObjectSafetyCause(GenericMethodCause{method}));
      return;
    }

    const uint8_t mode = syntax.payload.words[ast::kMethodDeclModeWord];
    auto parameters = methodParameterList(tree, methodNode);

    // OS-5: a static method has no dispatch target in the vtable. Interface
    // methods carry an implicit receiver, so absence of `this` does not make a
    // method static; only the declared method mode does.
    if (mode == 1) {
      causes.add(ObjectSafetyCause(StaticMethodCause{method}));
      return;
    }

    ZC_IF_SOME(params, parameters) {
      const auto receiverNode = receiverParameter(tree, params);
      // OS-3: a move-consumed self receiver.
      ZC_IF_SOME(receiver, receiverNode) {
        if (parameterDeclaresMove(tree, receiver)) {
          causes.add(ObjectSafetyCause(MovesSelfCause{method}));
        }
      }
      // OS-7: every explicit ordinary parameter type must be sized.
      const size_t ordinaryStart = receiverNode == zc::none ? 0 : 1;
      for (size_t index = ordinaryStart; index < params.size; ++index) {
        const ast::NodeId parameterNode = tree.list(params)[index];
        if (!tree.contains(parameterNode) ||
            tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
          continue;
        }
        const ast::NodeId type(
            tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclTyWord]);
        if (!tree.contains(type) || tree.node(type).kind != ast::SyntaxKind::SliceArrayTypeExpr) {
          continue;
        }
        auto built = build(type);
        auto key = parameterKeyForNode(parameterNode);
        if (built == zc::none || key == zc::none) continue;
        ZC_IF_SOME(typeValue, built) {
          ZC_IF_SOME(parameterKey, key) {
            causes.add(ObjectSafetyCause(
                UnsizedParameterCause{method, zc::mv(parameterKey), typeValue.type}));
          }
        }
      }
    }

    // OS-2: an instance method returning bare Self (`Self?` stays admissible).
    const ast::NodeId returnType(syntax.payload.words[ast::kMethodDeclRetTyWord]);
    if (tree.contains(returnType) && isBareSelfTypeExpr(tree, returnType)) {
      causes.add(ObjectSafetyCause(ReturnsSelfCause{method}));
    }
  }
};

struct BuiltSourceGenericParameters final {
  zc::Vector<identity::GenericParameterId> identities;
  zc::Vector<GenericParameterSignature> signatures;
};

/// Source-level failure arm for a list (generic/parameter) build: the list is
/// parser-valid but names a malformed dyn type or another source-rejected type.
struct SourceListRejected final {
  zc::Vector<SignatureSourceFailureRef> failures;
};

using SourceGenericParametersBuildResult =
    zc::OneOf<BuiltSourceGenericParameters, SourceListRejected>;

/// \brief Extract the built arm of a list-build result. A rejected arm moves
/// its failures into the build sink and sets `rejected`; a structural none
/// leaves `rejected` false. The caller skips the definition when rejected and
/// keeps its invariant handling on a structural none.
template <typename Built>
zc::Maybe<Built> takeListBuildValue(zc::Maybe<zc::OneOf<Built, SourceListRejected>>& result,
                                    zc::Vector<SignatureSourceFailureRef>& sink, bool& rejected) {
  rejected = false;
  if (result == zc::none) { return zc::none; }
  auto& value = ZC_ASSERT_NONNULL(result);
  if (value.template is<SourceListRejected>()) {
    rejected = true;
    for (auto& failure : value.template get<SourceListRejected>().failures) {
      sink.add(zc::mv(failure));
    }
    return zc::none;
  }
  return zc::mv(value.template get<Built>());
}

zc::Maybe<SourceGenericParametersBuildResult> buildSourceGenericParameters(
    const SignatureFactsBuildInput& input, identity::DefId owner) {
  zc::Maybe<const identity::DefinitionKey&> ownerKey;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != owner) continue;
    if (ownerKey != zc::none) return zc::none;
    ownerKey = definition.key;
  }
  if (ownerKey == zc::none) return zc::none;

  struct ParameterEntry final {
    identity::GenericParameterId parameter;
    identity::GenericParameterKey key;
    ast::NodeId node;
    uint32_t ordinal;
  };
  zc::Vector<ParameterEntry> entries;
  ZC_IF_SOME(expectedOwner, ownerKey) {
    for (const auto& entry : input.boundModule.definitions().genericParameters()) {
      if (entry.record.kind() != identity::GenericParameterKind::Type) return zc::none;
      auto parameterOwner = entry.record.owner().definitionKey();
      if (parameterOwner == zc::none) continue;
      ZC_IF_SOME(actualOwner, parameterOwner) {
        if (!sameDefinitionKey(expectedOwner, actualOwner)) continue;
      }
      auto registeredKey = materializedGenericParameterKey(input.identities, entry);
      if (registeredKey == zc::none) return zc::none;
      ZC_IF_SOME(key, registeredKey) {
        entries.add(
            ParameterEntry{entry.parameter, key.clone(), entry.node, entry.record.ordinal()});
      }
    }
  }
  for (size_t index = 1; index < entries.size(); ++index) {
    auto current = zc::mv(entries[index]);
    size_t insertion = index;
    while (insertion > 0 && current.ordinal < entries[insertion - 1].ordinal) {
      entries[insertion] = zc::mv(entries[insertion - 1]);
      --insertion;
    }
    entries[insertion] = zc::mv(current);
  }
  if (entries.size() > UINT32_MAX) return zc::none;
  for (size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].ordinal != index) return zc::none;
  }

  zc::Vector<identity::GenericParameterId> identities(entries.size());
  for (const auto& entry : entries) { identities.add(entry.parameter); }
  zc::Vector<SignatureSourceFailureRef> listFailures;
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                identities.asPtr(), listFailures);
  zc::Vector<GenericParameterSignature> signatures(entries.size());
  const auto& tree = input.boundModule.tree();
  for (size_t index = 0; index < entries.size(); ++index) {
    const auto& entry = entries[index];
    if (!tree.contains(entry.node) ||
        tree.node(entry.node).kind != ast::SyntaxKind::GenericTypeParam) {
      return zc::none;
    }
    const auto& syntax = tree.node(entry.node);
    zc::Vector<InterfaceInstantiation> bounds;
    zc::Vector<identity::DefId> markerBounds;
    const ast::NodeId boundListNode(syntax.payload.words[ast::kGenericTypeParamBoundsIdWord]);
    if (tree.contains(boundListNode)) {
      const auto& boundListSyntax = tree.node(boundListNode);
      if (boundListSyntax.kind != ast::SyntaxKind::TypeParameterBoundList) return zc::none;
      const ast::NodeList boundNodes{
          boundListSyntax.payload.words[ast::kTypeParameterBoundListBoundsFirstWord],
          boundListSyntax.payload.words[ast::kTypeParameterBoundListBoundsSizeWord]};
      if (!tree.contains(boundNodes) || boundNodes.empty()) return zc::none;
      for (const auto boundNode : tree.list(boundNodes)) {
        auto boundInterface = typeBuilder.buildGenericBound(boundNode);
        if (boundInterface == zc::none) {
          if (!listFailures.empty()) {
            return SourceGenericParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
          }
          return zc::none;
        }
        ZC_IF_SOME(value, boundInterface) {
          auto shape = input.markerShapes.shape(value.interface);
          if (shape == zc::none) return zc::none;
          ZC_IF_SOME(kind, shape) {
            if (kind == InterfaceMarkerShape::ClosedMarker) {
              if (!value.arguments.empty()) return zc::none;
              bool duplicateMarker = false;
              for (const auto existing : markerBounds) {
                if (existing == value.interface) {
                  duplicateMarker = true;
                  break;
                }
              }
              if (duplicateMarker) {
                auto failure =
                    signatureSourceFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound,
                                           input.boundModule, entry.node, boundNode);
                if (failure == zc::none) return zc::none;
                ZC_IF_SOME(duplicate, failure) {
                  duplicate.arguments.add(
                      SignatureSourceArgument(SignatureDefinitionDisplayArg{value.interface}));
                  listFailures.add(zc::mv(duplicate));
                }
                continue;
              }
              markerBounds.add(value.interface);
            } else if (kind == InterfaceMarkerShape::Behavior) {
              bool duplicateBound = false;
              for (const auto& existing : bounds) {
                if (existing.interface == value.interface) {
                  duplicateBound = true;
                  break;
                }
              }
              if (duplicateBound) {
                auto failure =
                    signatureSourceFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound,
                                           input.boundModule, entry.node, boundNode);
                if (failure == zc::none) return zc::none;
                ZC_IF_SOME(duplicate, failure) {
                  duplicate.arguments.add(
                      SignatureSourceArgument(SignatureDefinitionDisplayArg{value.interface}));
                  listFailures.add(zc::mv(duplicate));
                }
                continue;
              }
              bounds.add(zc::mv(value));
            } else {
              return zc::none;
            }
          }
        }
      }
      if (!listFailures.empty()) {
        return SourceGenericParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
      }
    }
    zc::Maybe<identity::SemanticTypeId> defaultType;
    const ast::NodeId defaultNode(syntax.payload.words[ast::kGenericTypeParamDefaultTyWord]);
    if (tree.contains(defaultNode)) {
      auto builtDefault = typeBuilder.build(defaultNode);
      if (builtDefault == zc::none) {
        if (!listFailures.empty()) {
          return SourceGenericParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
        }
        return zc::none;
      }
      ZC_IF_SOME(value, builtDefault) { defaultType = value.type; }
    }
    // Canonical encoding requires the behavior bounds in ascending canonical
    // order; the source `A + B` order is arbitrary. Marker bounds are sorted by
    // their definition key with the same comparator.
    struct SortedParameterBound final {
      InterfaceInstantiation instantiation;
      zc::Array<uint8_t> record;
    };
    zc::Vector<SortedParameterBound> sortedBounds(bounds.size());
    for (auto& bound : bounds) {
      auto record = SignatureFactsCanonicalCodec::encodeInterfaceInstantiation(
          bound, input.boundModule.module(), input.identities, input.semanticTypes);
      if (record == zc::none) { return zc::none; }
      sortedBounds.add(SortedParameterBound{zc::mv(bound), zc::mv(ZC_ASSERT_NONNULL(record))});
    }
    for (size_t boundIndex = 1; boundIndex < sortedBounds.size(); ++boundIndex) {
      auto current = zc::mv(sortedBounds[boundIndex]);
      size_t insertion = boundIndex;
      while (insertion > 0 &&
             lessBytes(current.record.asPtr(), sortedBounds[insertion - 1].record.asPtr())) {
        sortedBounds[insertion] = zc::mv(sortedBounds[insertion - 1]);
        --insertion;
      }
      sortedBounds[insertion] = zc::mv(current);
    }
    bounds = zc::Vector<InterfaceInstantiation>(sortedBounds.size());
    for (auto& bound : sortedBounds) { bounds.add(zc::mv(bound.instantiation)); }
    struct SortedParameterMarker final {
      identity::DefId marker;
      zc::Array<uint8_t> key;
    };
    zc::Vector<SortedParameterMarker> sortedMarkers(markerBounds.size());
    for (const auto marker : markerBounds) {
      auto markerEntry = input.identities.definition(marker);
      if (markerEntry == zc::none) { return zc::none; }
      identity::CanonicalEncoder markerEncoder;
      ZC_ASSERT_NONNULL(markerEntry).key().encode(markerEncoder);
      sortedMarkers.add(SortedParameterMarker{marker, markerEncoder.finish()});
    }
    for (size_t markerIndex = 1; markerIndex < sortedMarkers.size(); ++markerIndex) {
      auto current = zc::mv(sortedMarkers[markerIndex]);
      size_t insertion = markerIndex;
      while (insertion > 0 &&
             lessBytes(current.key.asPtr(), sortedMarkers[insertion - 1].key.asPtr())) {
        sortedMarkers[insertion] = zc::mv(sortedMarkers[insertion - 1]);
        --insertion;
      }
      sortedMarkers[insertion] = zc::mv(current);
    }
    markerBounds = zc::Vector<identity::DefId>(sortedMarkers.size());
    for (const auto& marker : sortedMarkers) { markerBounds.add(marker.marker); }
    signatures.add(GenericParameterSignature{entry.key.clone(), static_cast<uint32_t>(index),
                                             zc::mv(bounds), zc::mv(markerBounds),
                                             zc::mv(defaultType)});
  }
  return SourceGenericParametersBuildResult(
      BuiltSourceGenericParameters{zc::mv(identities), zc::mv(signatures)});
}

using SourceCallableParametersBuildResult =
    zc::OneOf<zc::Vector<ParameterSignature>, SourceListRejected>;

zc::Maybe<SourceCallableParametersBuildResult> buildCallableParameters(
    const SignatureFactsBuildInput& input, identity::DefId owner, ast::NodeId parameterListNode,
    zc::ArrayPtr<const identity::GenericParameterId> genericParameters,
    zc::Maybe<identity::DefId> contextualInterface = zc::none) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(parameterListNode) ||
      tree.node(parameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
    return zc::none;
  }
  const auto& parameterListSyntax = tree.node(parameterListNode);
  const ast::NodeList parameterNodes{
      parameterListSyntax.payload.words[ast::kFunctionParameterListParamsFirstWord],
      parameterListSyntax.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  if (!tree.contains(parameterNodes) || parameterNodes.size > UINT32_MAX) return zc::none;

  zc::Maybe<const identity::DefinitionKey&> ownerKey;
  zc::Maybe<ast::NodeId> ownerNode;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != owner) continue;
    if (ownerKey != zc::none) return zc::none;
    ownerKey = definition.key;
    ownerNode = definition.node;
  }
  if (ownerKey == zc::none) return zc::none;

  struct ParameterEntry final {
    identity::CallableParameterKey key;
    ast::NodeId node;
    uint32_t ordinal;
  };
  zc::Vector<ParameterEntry> entries;
  ZC_IF_SOME(expectedOwner, ownerKey) {
    for (const auto& entry : input.boundModule.definitions().callableParameters()) {
      if (entry.record.position().kind() != identity::CallableParameterPositionKind::Ordinary ||
          entry.record.owner() != expectedOwner) {
        continue;
      }
      auto key = materializedCallableParameterKey(input.identities, entry);
      auto ordinal = entry.record.position().ordinal();
      if (key == zc::none || ordinal == zc::none) return zc::none;
      ZC_IF_SOME(value, key) {
        ZC_IF_SOME(position, ordinal) {
          entries.add(ParameterEntry{zc::mv(value), entry.node, position});
        }
      }
    }
  }
  if (entries.size() > parameterNodes.size || parameterNodes.size - entries.size() > 1) {
    return zc::none;
  }
  const size_t receiverCount = parameterNodes.size - entries.size();
  for (size_t index = 1; index < entries.size(); ++index) {
    auto current = zc::mv(entries[index]);
    size_t insertion = index;
    while (insertion > 0 && current.ordinal < entries[insertion - 1].ordinal) {
      entries[insertion] = zc::mv(entries[insertion - 1]);
      --insertion;
    }
    entries[insertion] = zc::mv(current);
  }
  for (size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].ordinal != index ||
        entries[index].node != tree.list(parameterNodes)[receiverCount + index]) {
      return zc::none;
    }
  }

  zc::Vector<SignatureSourceFailureRef> listFailures;
  // The task handle is a capability gate in every signature position, not only
  // in returns and fields: the i64-only task slice admits the handle only where
  // the spawn/join rail produces it, so a parameter that names it must be
  // declined as a concurrency gap rather than admitted as an ordinary nominal.
  zc::Maybe<identity::SemanticTypeId> parameterTaskHandleType;
  if (input.intrinsicRoleRegistry != nullptr) {
    parameterTaskHandleType =
        input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
  }
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                genericParameters, listFailures, contextualInterface,
                                parameterTaskHandleType, input.importedSignatures);
  zc::Vector<ParameterSignature> parameters(entries.size());
  for (const auto& entry : entries) {
    if (!tree.contains(entry.node) ||
        tree.node(entry.node).kind != ast::SyntaxKind::FunctionParameterDecl) {
      return zc::none;
    }
    const auto& syntax = tree.node(entry.node);
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kFunctionParameterDeclDefaultWord]))) {
      // Default argument values are grammar the signature layer accepts but the
      // lowered surface does not implement yet. Drain the owning callable as
      // ZOM4099 on the defaulted parameter instead of returning a structural
      // none that becomes a MissingRequiredFact invariant.
      ZC_IF_SOME(owner, ownerNode) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::FunctionBodySemanticsUnavailable,
                                   input.boundModule, owner, entry.node);
        if (failure == zc::none) return zc::none;
        ZC_IF_SOME(value, failure) { listFailures.add(zc::mv(value)); }
      }
      return SourceCallableParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
    }
    auto label = identity::SemanticIdentifier::fromCanonical(
        tree.ident(ast::IdentId(syntax.payload.words[ast::kFunctionParameterDeclNameWord])));
    auto type =
        typeBuilder.build(ast::NodeId(syntax.payload.words[ast::kFunctionParameterDeclTyWord]));
    if (label == zc::none || type == zc::none) {
      if (!listFailures.empty()) {
        return SourceCallableParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
      }
      return zc::none;
    }
    ZC_IF_SOME(labelValue, label) {
      ZC_IF_SOME(typeValue, type) {
        ParameterMode mode = ParameterMode::Value;
        auto typeData = input.semanticTypes.get(typeValue.type);
        if (!typeData.is<type::SemanticTypeLookup>()) return zc::none;
        const auto& semanticType = typeData.get<type::SemanticTypeLookup>().data();
        if (semanticType.is<type::semantic::ReferenceTypeData>()) {
          mode = semanticType.get<type::semantic::ReferenceTypeData>().mutability ==
                         type::semantic::Mutability::Mutable
                     ? ParameterMode::MutableReference
                     : ParameterMode::SharedReference;
        }
        parameters.add(
            ParameterSignature{entry.key.clone(), zc::mv(labelValue), typeValue.type, mode, false});
      }
    }
  }
  return SourceCallableParametersBuildResult(zc::mv(parameters));
}

zc::Maybe<ReceiverSignature> buildCallableReceiver(const SignatureFactsBuildInput& input,
                                                   identity::DefId owner) {
  auto authority = input.identities.definitionAuthority(owner);
  if (authority == zc::none) return zc::none;
  ZC_IF_SOME(value, authority) {
    if (!value.verify()) return zc::none;
    auto overload = value.overloadHeaderAuthority();
    if (overload == zc::none || !ZC_ASSERT_NONNULL(overload).verify()) return zc::none;
    auto receiverShape = ZC_ASSERT_NONNULL(overload).header().receiver();

    zc::Maybe<const identity::DefinitionKey&> ownerKey;
    for (const auto& definition : input.boundModule.definitions().definitions()) {
      if (definition.definition != owner) continue;
      if (ownerKey != zc::none) return zc::none;
      ownerKey = definition.key;
    }
    if (ownerKey == zc::none) return zc::none;

    zc::Maybe<identity::CallableParameterKey> receiver;
    ZC_IF_SOME(expectedOwner, ownerKey) {
      for (const auto& parameter : input.boundModule.definitions().callableParameters()) {
        if (parameter.record.owner() != expectedOwner ||
            parameter.record.position().kind() !=
                identity::CallableParameterPositionKind::Receiver) {
          continue;
        }
        if (receiver != zc::none) return zc::none;
        receiver = materializedCallableParameterKey(input.identities, parameter);
        if (receiver == zc::none) return zc::none;
      }
    }
    if (receiverShape == zc::none) {
      if (receiver != zc::none) return zc::none;
      return zc::none;
    }
    if (receiver == zc::none) return zc::none;

    ZC_IF_SOME(shape, receiverShape) {
      ZC_IF_SOME(parameter, receiver) {
        switch (shape) {
          case identity::ReceiverShape::Shared:
            return ReceiverSignature{zc::mv(parameter), ReceiverMode::Shared};
          case identity::ReceiverShape::Mutable:
            return ReceiverSignature{zc::mv(parameter), ReceiverMode::Mutable};
          case identity::ReceiverShape::Move:
            return ReceiverSignature{zc::mv(parameter), ReceiverMode::Move};
        }
      }
    }
  }
  ZC_UNREACHABLE
}

bool sortUniqueDefinitionIds(zc::Vector<identity::DefId>& definitions,
                             const binder::ImmutableDefinitionInventory& inventory) {
  for (size_t index = 1; index < definitions.size(); ++index) {
    const auto current = definitions[index];
    auto currentEntry = materializedDefinition(inventory, current);
    if (currentEntry == zc::none) return false;
    size_t insertion = index;
    while (insertion > 0) {
      auto previousEntry = materializedDefinition(inventory, definitions[insertion - 1]);
      if (previousEntry == zc::none) return false;
      bool currentBeforePrevious = false;
      ZC_IF_SOME(left, currentEntry) {
        ZC_IF_SOME(right, previousEntry) {
          currentBeforePrevious = lessBytes(left.key.encode().asPtr(), right.key.encode().asPtr());
        }
      }
      if (!currentBeforePrevious) break;
      definitions[insertion] = definitions[insertion - 1];
      --insertion;
    }
    definitions[insertion] = current;
  }
  for (size_t index = 1; index < definitions.size(); ++index) {
    auto previousEntry = materializedDefinition(inventory, definitions[index - 1]);
    auto currentEntry = materializedDefinition(inventory, definitions[index]);
    if (previousEntry == zc::none || currentEntry == zc::none) return false;
    bool duplicate = false;
    ZC_IF_SOME(previous, previousEntry) {
      ZC_IF_SOME(current, currentEntry) {
        duplicate = sameDefinitionKey(previous.key, current.key);
      }
    }
    if (duplicate) return false;
  }
  return true;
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

zc::Maybe<identity::DefId> resolvedDefinitionAtNode(
    const binder::ImmutableBindingMetadata& metadata, ast::NodeId node) {
  zc::Maybe<identity::DefId> result;
  for (const auto& resolution : metadata.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::DefinitionBindingTarget>() || result != zc::none) return zc::none;
    result = target.get<binder::DefinitionBindingTarget>().definition;
  }
  return result;
}

/// \brief Resolve a bare relative single-segment type path to a unique local
/// named-type definition.
///
/// The binder resolves names only inside detached declaration and member
/// bodies, so an interface heritage header (`interface Child : Base`) never
/// gets a node binding for the parent path. This mirrors the fallback the
/// expression type builder uses: a relative one-segment path names a unique
/// Class/Struct/Enum/Error/Interface definition in the type namespace. It
/// returns none on ambiguity, on any qualified/rooted path, or when the node
/// is not a single-segment ModulePath.
zc::Maybe<identity::DefId> resolveLocalTypePath(const ast::Tree& tree,
                                                const binder::ImmutableBindingMetadata& metadata,
                                                ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::ModulePath ||
      tree.node(node).payload.words[ast::kModulePathRootWord] != 0) {
    return zc::none;
  }
  const ast::IdentList segments{tree.node(node).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(node).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return zc::none;
  const auto name = tree.ident(tree.identList(segments)[0]);
  zc::Maybe<identity::DefId> result;
  for (const auto& definition : metadata.definitions()) {
    const auto kind = definition.kind;
    const bool isNamedType =
        kind == identity::DefinitionKind::Class || kind == identity::DefinitionKind::Struct ||
        kind == identity::DefinitionKind::Enum || kind == identity::DefinitionKind::Error ||
        kind == identity::DefinitionKind::Interface;
    if (!isNamedType || definition.nameSpace != binder::Namespace::Type ||
        definition.name.text() != name) {
      continue;
    }
    // A name shared by two type definitions is ambiguous; fail closed rather
    // than silently keeping the first definition in inventory order.
    if (result != zc::none) { return zc::none; }
    result = definition.identity;
  }
  return result;
}

/// \brief Resolve a heritage parent type expression to its definition.
///
/// Prefer the binder's node binding; fall back to the local type-path scan for
/// interface heritage headers, which the binder does not resolve. A non-path
/// principal stays unresolved.
zc::Maybe<identity::DefId> resolveHeritageParent(const ast::Tree& tree,
                                                 const binder::ImmutableBindingMetadata& metadata,
                                                 ast::NodeId parentTypeNode) {
  if (!tree.contains(parentTypeNode) ||
      tree.node(parentTypeNode).kind != ast::SyntaxKind::NamedTypeExpr) {
    return zc::none;
  }
  const ast::NodeId path(tree.node(parentTypeNode).payload.words[ast::kNamedTypeExprPathWord]);
  auto resolved = resolvedDefinitionAtNode(metadata, path);
  if (resolved != zc::none) return resolved;
  return resolveLocalTypePath(tree, metadata, path);
}

struct DirectInterfaceShape final {
  identity::DefId interface;
  identity::ModuleId module;
  ast::NodeId declaration;
  bool hasGenerics;
  bool hasBehavior;
  zc::Vector<identity::DefId> parents;
};

zc::Maybe<identity::DefId> authorityDefinitionId(
    const binder::ImmutableDefinitionInventory& definitions,
    const CheckerIdentityAuthority& identities, identity::DefId definition) {
  zc::Maybe<identity::DefId> result;
  for (const auto& candidate : definitions.definitions()) {
    if (candidate.definition != definition) continue;
    auto entry = identities.definition(candidate.key);
    if (entry == zc::none || result != zc::none) return zc::none;
    ZC_IF_SOME(value, entry) { result = value.handle(); }
  }
  if (result != zc::none) return result;
  auto entry = identities.definition(definition);
  ZC_IF_SOME(value, entry) { return value.handle(); }
  return zc::none;
}

zc::Maybe<DirectInterfaceShape> inspectDirectInterface(
    const ast::Tree& tree, const binder::ImmutableBindingMetadata& metadata,
    const binder::ImmutableDefinitionInventory& definitions,
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedDefinitionInventoryEntry& definition, identity::ModuleId module) {
  if (!tree.contains(definition.node)) { return zc::none; }
  const auto& syntax = tree.node(definition.node);
  if (syntax.kind != ast::SyntaxKind::InterfaceDecl) { return zc::none; }

  bool hasGenerics = false;
  const ast::NodeId generics(syntax.payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
  if (tree.contains(generics)) {
    const auto& genericSyntax = tree.node(generics);
    if (genericSyntax.kind != ast::SyntaxKind::GenericParams) { return zc::none; }
    const ast::NodeList parameters{genericSyntax.payload.words[ast::kGenericParamsParamsFirstWord],
                                   genericSyntax.payload.words[ast::kGenericParamsParamsSizeWord]};
    if (!tree.contains(parameters)) { return zc::none; }
    hasGenerics = !parameters.empty();
  }

  bool hasBehavior = false;
  const ast::NodeId members(syntax.payload.words[ast::kInterfaceDeclMembersIdWord]);
  if (tree.contains(members)) {
    const auto& memberSyntax = tree.node(members);
    if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) { return zc::none; }
    const ast::NodeList memberList{
        memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
        memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
    if (!tree.contains(memberList)) { return zc::none; }
    hasBehavior = !memberList.empty();
  }

  zc::Vector<identity::DefId> parentDefinitions;
  const ast::NodeId parentNode(syntax.payload.words[ast::kInterfaceDeclIfacesIdWord]);
  if (tree.contains(parentNode)) {
    const auto& parentSyntax = tree.node(parentNode);
    if (parentSyntax.kind != ast::SyntaxKind::ImplIfaceList) { return zc::none; }
    const ast::NodeList parentList{parentSyntax.payload.words[ast::kImplIfaceListIfacesFirstWord],
                                   parentSyntax.payload.words[ast::kImplIfaceListIfacesSizeWord]};
    if (!tree.contains(parentList)) { return zc::none; }
    for (const auto parent : tree.list(parentList)) {
      if (!tree.contains(parent)) return zc::none;
      const auto& parentType = tree.node(parent);
      if (parentType.kind != ast::SyntaxKind::NamedTypeExpr) return zc::none;
      auto resolved = resolveHeritageParent(tree, metadata, parent);
      if (resolved == zc::none) return zc::none;
      ZC_IF_SOME(value, resolved) {
        auto canonical = authorityDefinitionId(definitions, identities, value);
        if (canonical == zc::none) return zc::none;
        auto entry = identities.definition(ZC_ASSERT_NONNULL(canonical));
        if (entry == zc::none) return zc::none;
        ZC_IF_SOME(definitionEntry, entry) {
          if (definitionEntry.record().kind() != identity::DefinitionKind::Interface) {
            return zc::none;
          }
        }
        for (const auto previous : parentDefinitions) {
          if (previous == ZC_ASSERT_NONNULL(canonical)) return zc::none;
        }
        parentDefinitions.add(ZC_ASSERT_NONNULL(canonical));
      }
    }
  }
  return DirectInterfaceShape{definition.definition, module,      definition.node,
                              hasGenerics,           hasBehavior, zc::mv(parentDefinitions)};
}

/// \brief Whether a single-segment heritage path names a generic parameter of
/// the interface being declared.
bool heritageParentIsGenericParameter(const ast::Tree& tree, ast::NodeId interfaceNode,
                                      ast::NodeId parentNode) {
  if (!tree.contains(parentNode) || tree.node(parentNode).kind != ast::SyntaxKind::NamedTypeExpr) {
    return false;
  }
  const ast::NodeId path(tree.node(parentNode).payload.words[ast::kNamedTypeExprPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath ||
      tree.node(path).payload.words[ast::kModulePathRootWord] != 0) {
    return false;
  }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) { return false; }
  const auto name = tree.ident(tree.identList(segments)[0]);
  const ast::NodeId generics(
      tree.node(interfaceNode).payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
  if (!tree.contains(generics) || tree.node(generics).kind != ast::SyntaxKind::GenericParams) {
    return false;
  }
  const ast::NodeList parameters{
      tree.node(generics).payload.words[ast::kGenericParamsParamsFirstWord],
      tree.node(generics).payload.words[ast::kGenericParamsParamsSizeWord]};
  if (!tree.contains(parameters)) { return false; }
  for (const auto parameter : tree.list(parameters)) {
    if (!tree.contains(parameter) ||
        tree.node(parameter).kind != ast::SyntaxKind::GenericTypeParam) {
      continue;
    }
    const auto parameterName =
        ast::IdentId(tree.node(parameter).payload.words[ast::kGenericTypeParamNameWord]);
    if (tree.contains(parameterName) && tree.ident(parameterName) == name) { return true; }
  }
  return false;
}

}  // namespace

zc::OneOf<ValidatedInterfaceHeritage, SignatureFactsInvariantRejected>
InterfaceHeritageValidator::validate(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities) {
  const auto& tree = boundModule.tree();
  const auto& metadata = boundModule.bindings();
  const auto& definitions = boundModule.definitions();
  zc::Vector<SignatureSourceFailureRef> failures;
  zc::Vector<ast::NodeId> failedDeclarations;

  struct InterfaceHeritage final {
    identity::DefId interface;
    ast::NodeId declaration;
    zc::Vector<ast::NodeId> parentNodes;
    zc::Vector<identity::DefId> parents;
  };
  zc::Vector<InterfaceHeritage> interfaces;

  for (const auto& definition : definitions.definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Interface) { continue; }
    if (!tree.contains(definition.node) ||
        tree.node(definition.node).kind != ast::SyntaxKind::InterfaceDecl) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, boundModule.module(),
                                          definition.node.value));
    }
    InterfaceHeritage heritage;
    heritage.interface = definition.definition;
    heritage.declaration = definition.node;
    bool declarationFailed = false;
    const ast::NodeId parentsNode(
        tree.node(definition.node).payload.words[ast::kInterfaceDeclIfacesIdWord]);
    if (tree.contains(parentsNode)) {
      if (tree.node(parentsNode).kind != ast::SyntaxKind::ImplIfaceList) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, boundModule.module(),
                                            parentsNode.value));
      }
      const ast::NodeList parentList{
          tree.node(parentsNode).payload.words[ast::kImplIfaceListIfacesFirstWord],
          tree.node(parentsNode).payload.words[ast::kImplIfaceListIfacesSizeWord]};
      if (!tree.contains(parentList)) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, boundModule.module(),
                                            parentsNode.value));
      }
      for (const auto parent : tree.list(parentList)) {
        if (!tree.contains(parent)) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                              boundModule.module(), parent.value));
        }
        heritage.parentNodes.add(parent);
        if (tree.node(parent).kind != ast::SyntaxKind::NamedTypeExpr) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                              boundModule.module(), parent.value));
        }
        if (heritageParentIsGenericParameter(tree, definition.node, parent)) {
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentIsTypeParameter,
                                     boundModule, definition.node, parent);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                boundModule.module(), parent.value));
          }
          failures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
          declarationFailed = true;
          continue;
        }
        auto resolved = resolveHeritageParent(tree, metadata, parent);
        if (resolved == zc::none) {
          auto failure = signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentNotFound,
                                                boundModule, definition.node, parent);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                boundModule.module(), parent.value));
          }
          failures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
          declarationFailed = true;
          continue;
        }
        auto canonical =
            authorityDefinitionId(definitions, identities, ZC_ASSERT_NONNULL(resolved));
        if (canonical == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              boundModule.module(), parent.value));
        }
        ZC_IF_SOME(entry, identities.definition(ZC_ASSERT_NONNULL(canonical))) {
          if (entry.record().kind() != identity::DefinitionKind::Interface) {
            auto failure =
                signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentNotInterface,
                                       boundModule, definition.node, parent);
            if (failure == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                  boundModule.module(), parent.value));
            }
            ZC_IF_SOME(value, failure) {
              value.arguments.add(
                  SignatureSourceArgument(SignatureDefinitionDisplayArg{entry.handle()}));
              failures.add(zc::mv(value));
            }
            declarationFailed = true;
            continue;
          }
        } else {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              boundModule.module(), parent.value));
        }
        bool duplicate = false;
        for (const auto previous : heritage.parents) {
          if (previous == ZC_ASSERT_NONNULL(canonical)) { duplicate = true; }
        }
        if (duplicate) {
          auto failure = signatureSourceFailure(SignatureSourceDiagnostic::HeritageDuplicateParent,
                                                boundModule, definition.node, parent);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                boundModule.module(), parent.value));
          }
          ZC_IF_SOME(value, failure) {
            value.arguments.add(SignatureSourceArgument(
                SignatureDefinitionDisplayArg{ZC_ASSERT_NONNULL(canonical)}));
            failures.add(zc::mv(value));
          }
          declarationFailed = true;
          continue;
        }
        heritage.parents.add(ZC_ASSERT_NONNULL(canonical));
      }
    }
    if (declarationFailed) { failedDeclarations.add(definition.node); }
    interfaces.add(zc::mv(heritage));
  }

  // Cycle detection over the locally resolved parent graph. Heritage
  // resolution is local-only, so every parent is in this same module; a parent
  // absent from the graph was source-rejected above and must not abort the
  // traversal into an invariant.
  const auto parentIndex = [&](identity::DefId parent) -> size_t {
    for (size_t candidate = 0; candidate < interfaces.size(); ++candidate) {
      if (interfaces[candidate].interface == parent) { return candidate; }
    }
    return interfaces.size();
  };
  zc::Vector<bool> reached(interfaces.size());
  zc::Vector<bool> onStack(interfaces.size());
  zc::Vector<bool> cycleReported(interfaces.size());
  for (size_t i = 0; i < interfaces.size(); ++i) {
    reached.add(false);
    onStack.add(false);
    cycleReported.add(false);
  }
  struct CycleFrame final {
    size_t node;
    size_t nextParent;
  };
  for (size_t root = 0; root < interfaces.size(); ++root) {
    if (reached[root]) { continue; }
    zc::Vector<CycleFrame> stack;
    reached[root] = true;
    onStack[root] = true;
    stack.add(CycleFrame{root, 0});
    while (stack.size() > 0) {
      CycleFrame& frame = stack[stack.size() - 1];
      if (frame.nextParent >= interfaces[frame.node].parents.size()) {
        onStack[frame.node] = false;
        stack.resize(stack.size() - 1);
        continue;
      }
      const identity::DefId parent = interfaces[frame.node].parents[frame.nextParent];
      ++frame.nextParent;
      const size_t next = parentIndex(parent);
      if (next == interfaces.size()) {
        // Every parent in this graph was resolved locally during the clause
        // walk above, so an absent graph node is an internal inconsistency,
        // not a source malformation.
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                            boundModule.module(),
                                            interfaces[frame.node].declaration.value));
      }
      if (onStack[next] && !cycleReported[frame.node]) {
        auto failure = signatureSourceFailure(SignatureSourceDiagnostic::HeritageCycle, boundModule,
                                              interfaces[frame.node].declaration,
                                              interfaces[frame.node].declaration);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                              boundModule.module(),
                                              interfaces[frame.node].declaration.value));
        }
        failures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
        failedDeclarations.add(interfaces[frame.node].declaration);
        cycleReported[frame.node] = true;
        // Keep traversing this frame's remaining parents: a second, distinct
        // cycle reachable through a later edge must not be hidden. The
        // per-node guard keeps one report per cycle-participating interface.
        continue;
      }
      if (!reached[next]) {
        reached[next] = true;
        onStack[next] = true;
        stack.add(CycleFrame{next, 0});
      }
    }
  }

  return zc::OneOf<ValidatedInterfaceHeritage, SignatureFactsInvariantRejected>(
      ValidatedInterfaceHeritage{zc::mv(failures), zc::mv(failedDeclarations)});
}

namespace {
bool encodeSortedRecordBytes(identity::CanonicalEncoder& encoder,
                             zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> records) {
  zc::Vector<zc::ArrayPtr<const uint8_t>> sorted(records.size());
  for (const auto record : records) { sorted.add(record); }
  for (size_t index = 1; index < sorted.size(); ++index) {
    auto current = sorted[index];
    size_t insertion = index;
    while (insertion > 0 && lessBytes(current, sorted[insertion - 1])) {
      sorted[insertion] = sorted[insertion - 1];
      --insertion;
    }
    sorted[insertion] = current;
  }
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

SourceTypeResolution resolveSourceType(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    ast::NodeId typeSyntax, const cross_module::ImportedSignatureView* importedSignatures) {
  SourceTypeResolution result;
  SourceTypeBuilder builder(boundModule, identities, semanticTypes, {}, result.failures, zc::none,
                            zc::none, importedSignatures, true);
  auto built = builder.build(typeSyntax);
  ZC_IF_SOME(value, built) { result.type = value.type; }
  if (result.type == zc::none && result.failures.empty()) {
    ZC_IF_SOME(failure,
               signatureSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
                                      boundModule, typeSyntax, typeSyntax)) {
      result.failures.add(zc::mv(failure));
    }
  }
  return result;
}

struct CanonicalConstValue::Impl final {
  explicit Impl(ConstInteger&& value) : value(zc::mv(value)) {}
  explicit Impl(ConstFloat32 value) : value(value) {}
  explicit Impl(ConstFloat64 value) : value(value) {}
  explicit Impl(ConstBool value) : value(value) {}
  explicit Impl(ConstChar value) : value(value) {}
  explicit Impl(ConstString&& value) : value(zc::mv(value)) {}
  explicit Impl(ConstNull value) : value(value) {}
  explicit Impl(ConstUnit value) : value(value) {}
  explicit Impl(ConstTuple&& value) : value(zc::mv(value)) {}
  explicit Impl(ConstArray&& value) : value(zc::mv(value)) {}
  explicit Impl(ConstObject&& value) : value(zc::mv(value)) {}
  explicit Impl(ConstEnum&& value) : value(zc::mv(value)) {}

  zc::OneOf<ConstInteger, ConstFloat32, ConstFloat64, ConstBool, ConstChar, ConstString, ConstNull,
            ConstUnit, ConstTuple, ConstArray, ConstObject, ConstEnum>
      value;
};

CanonicalConstValue::CanonicalConstValue(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
CanonicalConstValue::~CanonicalConstValue() noexcept(false) = default;
CanonicalConstValue::CanonicalConstValue(CanonicalConstValue&&) noexcept = default;
CanonicalConstValue& CanonicalConstValue::operator=(CanonicalConstValue&&) noexcept = default;

CanonicalConstValue CanonicalConstValue::integer(CanonicalInteger&& value) {
  return CanonicalConstValue(zc::heap<Impl>(ConstInteger{zc::mv(value)}));
}
CanonicalConstValue CanonicalConstValue::float32(uint32_t bits) {
  return CanonicalConstValue(zc::heap<Impl>(ConstFloat32{bits}));
}
CanonicalConstValue CanonicalConstValue::float64(uint64_t bits) {
  return CanonicalConstValue(zc::heap<Impl>(ConstFloat64{bits}));
}
CanonicalConstValue CanonicalConstValue::boolean(bool value) {
  return CanonicalConstValue(zc::heap<Impl>(ConstBool{value}));
}
CanonicalConstValue CanonicalConstValue::character(uint32_t scalar) {
  return CanonicalConstValue(zc::heap<Impl>(ConstChar{scalar}));
}
CanonicalConstValue CanonicalConstValue::string(zc::Array<uint8_t>&& bytes) {
  return CanonicalConstValue(zc::heap<Impl>(ConstString{zc::mv(bytes)}));
}
CanonicalConstValue CanonicalConstValue::null() {
  return CanonicalConstValue(zc::heap<Impl>(ConstNull{}));
}
CanonicalConstValue CanonicalConstValue::unit() {
  return CanonicalConstValue(zc::heap<Impl>(ConstUnit{}));
}
CanonicalConstValue CanonicalConstValue::tuple(zc::Vector<CanonicalConstValue>&& values) {
  return CanonicalConstValue(zc::heap<Impl>(ConstTuple{zc::mv(values)}));
}
CanonicalConstValue CanonicalConstValue::array(zc::Vector<CanonicalConstValue>&& values) {
  return CanonicalConstValue(zc::heap<Impl>(ConstArray{zc::mv(values)}));
}
CanonicalConstValue CanonicalConstValue::object(zc::Vector<ConstObjectField>&& fields) {
  return CanonicalConstValue(zc::heap<Impl>(ConstObject{zc::mv(fields)}));
}
CanonicalConstValue CanonicalConstValue::enumeration(identity::DefId variant,
                                                     zc::Vector<CanonicalConstValue>&& payload) {
  return CanonicalConstValue(zc::heap<Impl>(ConstEnum{variant, zc::mv(payload)}));
}

CanonicalConstValueTag CanonicalConstValue::tag() const noexcept {
  if (impl->value.is<ConstInteger>()) return CanonicalConstValueTag::Integer;
  if (impl->value.is<ConstFloat32>() || impl->value.is<ConstFloat64>()) {
    return CanonicalConstValueTag::Float;
  }
  if (impl->value.is<ConstBool>()) return CanonicalConstValueTag::Bool;
  if (impl->value.is<ConstChar>()) return CanonicalConstValueTag::Char;
  if (impl->value.is<ConstString>()) return CanonicalConstValueTag::String;
  if (impl->value.is<ConstNull>()) return CanonicalConstValueTag::Null;
  if (impl->value.is<ConstUnit>()) return CanonicalConstValueTag::Unit;
  if (impl->value.is<ConstTuple>()) return CanonicalConstValueTag::Tuple;
  if (impl->value.is<ConstArray>()) return CanonicalConstValueTag::Array;
  if (impl->value.is<ConstObject>()) return CanonicalConstValueTag::Object;
  return CanonicalConstValueTag::Enum;
}

zc::Maybe<const CanonicalInteger&> CanonicalConstValue::integerValue() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstInteger>()) { return value.value; }
  return zc::none;
}

zc::Maybe<CanonicalFloat> CanonicalConstValue::floatValue() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstFloat32>()) {
    return CanonicalFloat{CanonicalFloatWidth::Bits32, value.bits};
  }
  ZC_IF_SOME(value, impl->value.tryGet<ConstFloat64>()) {
    return CanonicalFloat{CanonicalFloatWidth::Bits64, value.bits};
  }
  return zc::none;
}

zc::Maybe<bool> CanonicalConstValue::booleanValue() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstBool>()) { return value.value; }
  return zc::none;
}

zc::Maybe<uint32_t> CanonicalConstValue::characterValue() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstChar>()) { return value.scalar; }
  return zc::none;
}

zc::Maybe<zc::ArrayPtr<const uint8_t>> CanonicalConstValue::stringValue() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstString>()) { return value.bytes.asPtr(); }
  return zc::none;
}

zc::Maybe<zc::ArrayPtr<const CanonicalConstValue>> CanonicalConstValue::elements() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstTuple>()) { return value.values.asPtr(); }
  ZC_IF_SOME(value, impl->value.tryGet<ConstArray>()) { return value.values.asPtr(); }
  return zc::none;
}

zc::Maybe<zc::ArrayPtr<const ConstObjectField>> CanonicalConstValue::objectFields() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstObject>()) { return value.fields.asPtr(); }
  return zc::none;
}

zc::Maybe<CanonicalEnumerationView> CanonicalConstValue::enumerationValue() const noexcept {
  ZC_IF_SOME(value, impl->value.tryGet<ConstEnum>()) {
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

template <typename T>
zc::Vector<T> clonePlainVector(zc::ArrayPtr<const T> values) {
  zc::Vector<T> result(values.size());
  for (const auto& value : values) { result.add(value); }
  return result;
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
  const auto& value = impl->value;
  if (value.is<ConstInteger>()) {
    const auto& integerValue = value.get<ConstInteger>().value;
    return integer(CanonicalInteger{integerValue.sign,
                                    zc::heapArray<uint8_t>(integerValue.magnitude.asPtr())});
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
  const auto& value = impl->value;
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

class SignatureFactsCanonicalEncoder final {
public:
  SignatureFactsCanonicalEncoder(const CheckerIdentityAuthority& identities,
                                 const type::SemanticTypeStore& semanticTypes,
                                 const identity::ModuleKey& moduleKey,
                                 const identity::SourceFileKey& sourceKey)
      : identities(identities),
        semanticTypes(semanticTypes),
        moduleKey(moduleKey),
        sourceKey(sourceKey) {}

  SignatureFactsCanonicalEncoder(const CheckerIdentityAuthority& identities,
                                 const type::SemanticTypeStore& semanticTypes,
                                 const identity::ModuleKey& moduleKey)
      : identities(identities), semanticTypes(semanticTypes), moduleKey(moduleKey) {}

  SignatureFactsCanonicalEncoder(const CheckerIdentityAuthority& identities,
                                 const identity::ModuleKey& moduleKey,
                                 const identity::SourceFileKey& sourceKey)
      : identities(identities), moduleKey(moduleKey), sourceKey(sourceKey) {}

  RecordEncodingResult encodeCanonicalConstValue(const CanonicalConstValue& value,
                                                 uint32_t ordinal) {
    identity::CanonicalEncoder encoder;
    if (!encodeConst(encoder, value, ordinal)) { return failedRecord(ordinal); }
    return EncodedSignature{encoder.finish()};
  }

  RecordEncodingResult encode(const SemanticSignature& signature, uint32_t ordinal) {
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
          invalidFact ? RecordFailureKind::InvalidFact : RecordFailureKind::CanonicalCodec,
          ordinal};
    }
    return EncodedSignature{encoder.finish()};
  }

  RecordEncodingResult encode(const ImplHead& head, uint32_t ordinal) {
    identity::CanonicalEncoder encoder;
    constexpr zc::StringPtr patternDomain = "zom.impl-pattern\0"_zcc;
    auto patternHead = SignatureFactsCanonicalCodec::implPatternHead(head.pattern);
    if (semanticTypes == zc::none) {
      return RecordFailure{RecordFailureKind::InvalidFact, ordinal};
    }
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

  RecordEncodingResult encode(const MarkerFact& fact, uint32_t ordinal) {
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

  RecordEncodingResult encodeCanonicalConstraint(const CanonicalConstraint& constraint,
                                                 uint32_t ordinal) {
    identity::CanonicalEncoder encoder;
    if (!encodeConstraint(encoder, constraint, ordinal)) { return failedRecord(ordinal); }
    return EncodedSignature{encoder.finish()};
  }

  RecordEncodingResult encodeInterfaceInstantiation(const InterfaceInstantiation& interface,
                                                    uint32_t ordinal) {
    identity::CanonicalEncoder encoder;
    if (!encodeInterface(encoder, interface, ordinal)) { return failedRecord(ordinal); }
    return EncodedSignature{encoder.finish()};
  }

private:
  RecordEncodingResult failedRecord(uint32_t ordinal) {
    if (identityFailure != zc::none) {
      ZC_IF_SOME(value, identityFailure) { return zc::mv(value); }
    }
    return RecordFailure{
        invalidFact ? RecordFailureKind::InvalidFact : RecordFailureKind::CanonicalCodec, ordinal};
  }

  bool encodeImpl(identity::CanonicalEncoder& encoder, identity::ImplId implementation,
                  uint32_t ordinal) {
    ZC_IF_SOME(entry, identities.implementation(implementation)) {
      entry.key().encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeMarkerKey(identity::CanonicalEncoder& encoder, const MarkerFactKey& key,
                       uint32_t ordinal) {
    return encodeDefinition(encoder, key.marker, ordinal) &&
           encodeType(encoder, key.subject, ordinal);
  }

  bool encodeConstraint(identity::CanonicalEncoder& encoder, const CanonicalConstraint& constraint,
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

  bool encodeTypeHead(identity::CanonicalEncoder& encoder, const CanonicalTypeHead& head,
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

  bool encodeMarkerComponentStep(identity::CanonicalEncoder& encoder,
                                 const MarkerComponentStep& step, uint32_t ordinal) {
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

  bool encodeMarkerComponent(identity::CanonicalEncoder& encoder,
                             const MarkerComponentEvidence& component, uint32_t ordinal) {
    if (component.path.size() == 0) return false;
    encoder.encodeSequenceSize(component.path.size());
    for (const auto& step : component.path) {
      if (!encodeMarkerComponentStep(encoder, step, ordinal)) return false;
    }
    return encodeType(encoder, component.componentType, ordinal) &&
           encodeMarkerKey(encoder, component.supportingFact, ordinal);
  }

  bool encodeDefinition(identity::CanonicalEncoder& encoder, identity::DefId definition,
                        uint32_t ordinal) {
    ZC_IF_SOME(entry, identities.definition(definition)) {
      entry.key().encode(encoder);
      return true;
    }
    return false;
  }

  bool encodeType(identity::CanonicalEncoder& encoder, identity::SemanticTypeId type, uint32_t) {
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

  bool encodeSpan(identity::CanonicalEncoder& encoder, const identity::SourceSpan& span) {
    if (!spanBelongsToSource(span)) {
      invalidFact = true;
      return false;
    }
    span.encode(encoder);
    return true;
  }

  bool encodeDefinitionKind(identity::CanonicalEncoder& encoder, identity::DefinitionKind kind) {
    if (!identity::isDefinitionKindValue(kind)) { return false; }
    encoder.encodeUint8(static_cast<uint8_t>(kind));
    return true;
  }

  bool encodeScope(identity::CanonicalEncoder& encoder, const SignatureScope& scope,
                   uint32_t ordinal) {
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

  bool encodeModifiers(identity::CanonicalEncoder& encoder,
                       zc::ArrayPtr<const SignatureModifier> modifiers) {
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
  bool encodeSorted(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const T> values,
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

  bool encodeAttributes(identity::CanonicalEncoder& encoder,
                        zc::ArrayPtr<const NormalizedAttributeFact> attributes, uint32_t ordinal) {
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

  bool encodeInterface(identity::CanonicalEncoder& encoder, const InterfaceInstantiation& interface,
                       uint32_t ordinal) {
    if (!encodeDefinition(encoder, interface.interface, ordinal)) { return false; }
    encoder.encodeSequenceSize(interface.arguments.size());
    for (const auto argument : interface.arguments) {
      if (!encodeType(encoder, argument, ordinal)) return false;
    }
    return true;
  }

  bool encodeGenericParameterKey(identity::CanonicalEncoder& encoder,
                                 const identity::GenericParameterKey& key, identity::DefId owner,
                                 uint32_t index) {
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

  bool encodeImplGenericParameterKey(identity::CanonicalEncoder& encoder,
                                     const identity::GenericParameterKey& key,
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

  bool encodeCallableParameterKey(identity::CanonicalEncoder& encoder,
                                  const identity::CallableParameterKey& key, identity::DefId owner,
                                  identity::CallableParameterPositionKind positionKind,
                                  const zc::Maybe<uint32_t>& positionOrdinal,
                                  bool requireExactOrdinal) {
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

  bool callableHeaderMatches(identity::DefId definition, const CallableSignature& signature) const {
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

  bool encodeGenericParameter(identity::CanonicalEncoder& encoder,
                              const GenericParameterSignature& parameter, identity::DefId owner,
                              uint32_t ordinal) {
    if (!encodeGenericParameterKey(encoder, parameter.parameter, owner, parameter.index)) {
      return false;
    }
    encoder.encodeUint32(parameter.index);
    if (!encodeSorted(
            encoder, parameter.bounds.asPtr(),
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

  bool encodeGenericParameters(identity::CanonicalEncoder& encoder,
                               zc::ArrayPtr<const GenericParameterSignature> parameters,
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

  bool encodeTypeSequence(identity::CanonicalEncoder& encoder,
                          zc::ArrayPtr<const identity::SemanticTypeId> values, uint32_t ordinal) {
    encoder.encodeSequenceSize(values.size());
    for (const auto value : values) {
      if (!encodeType(encoder, value, ordinal)) return false;
    }
    return true;
  }

  bool encodeOptionalType(identity::CanonicalEncoder& encoder,
                          const zc::Maybe<identity::SemanticTypeId>& value, uint32_t ordinal) {
    if (value == zc::none) {
      encoder.encodeNone();
      return true;
    }
    encoder.encodeSome();
    ZC_IF_SOME(type, value) { return encodeType(encoder, type, ordinal); }
    return false;
  }

  template <typename T>
  bool encodeOptionalEnum(identity::CanonicalEncoder& encoder, const zc::Maybe<T>& value, T first,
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

  bool encodeInteger(identity::CanonicalEncoder& encoder, const CanonicalInteger& value) {
    if (!isKnownEnum(value.sign, IntegerSign::NonNegative, IntegerSign::Negative)) return false;
    if (value.magnitude.size() == 0 && value.sign == IntegerSign::Negative) return false;
    if (value.magnitude.size() != 0 && value.magnitude[0] == 0) return false;
    encoder.encodeUint8(static_cast<uint8_t>(value.sign));
    encoder.encodeByteString(value.magnitude.asPtr());
    return true;
  }

  bool encodeConst(identity::CanonicalEncoder& encoder, const CanonicalConstValue& value,
                   uint32_t ordinal) {
    encoder.encodeUint8(static_cast<uint8_t>(value.tag()));
    const auto& variant = value.impl->value;
    if (variant.is<ConstInteger>()) {
      return encodeInteger(encoder, variant.get<ConstInteger>().value);
    }
    if (variant.is<ConstFloat32>()) {
      encoder.encodeUint8(0x01);
      encoder.encodeUint32(variant.get<ConstFloat32>().bits);
      return true;
    }
    if (variant.is<ConstFloat64>()) {
      encoder.encodeUint8(0x02);
      encoder.encodeUint64(variant.get<ConstFloat64>().bits);
      return true;
    }
    if (variant.is<ConstBool>()) {
      encoder.encodeBool(variant.get<ConstBool>().value);
      return true;
    }
    if (variant.is<ConstChar>()) {
      const auto scalar = variant.get<ConstChar>().scalar;
      if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return false;
      encoder.encodeUint32(scalar);
      return true;
    }
    if (variant.is<ConstString>()) {
      encoder.encodeByteString(variant.get<ConstString>().bytes.asPtr());
      return true;
    }
    if (variant.is<ConstNull>() || variant.is<ConstUnit>()) return true;
    if (variant.is<ConstTuple>()) {
      const auto& values = variant.get<ConstTuple>().values;
      encoder.encodeSequenceSize(values.size());
      for (const auto& item : values) {
        if (!encodeConst(encoder, item, ordinal)) return false;
      }
      return true;
    }
    if (variant.is<ConstArray>()) {
      const auto& values = variant.get<ConstArray>().values;
      encoder.encodeSequenceSize(values.size());
      for (const auto& item : values) {
        if (!encodeConst(encoder, item, ordinal)) return false;
      }
      return true;
    }
    if (variant.is<ConstObject>()) {
      const auto& fields = variant.get<ConstObject>().fields;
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
    const auto& enumeration = variant.get<ConstEnum>();
    if (!encodeDefinition(encoder, enumeration.variant, ordinal)) return false;
    encoder.encodeSequenceSize(enumeration.payload.size());
    for (const auto& item : enumeration.payload) {
      if (!encodeConst(encoder, item, ordinal)) return false;
    }
    return true;
  }

  bool encodeObjectSafetyCause(identity::CanonicalEncoder& encoder, const ObjectSafetyCause& cause,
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

  bool encodePayload(identity::CanonicalEncoder& encoder, const SemanticSignaturePayload& payload,
                     identity::DefId definition, identity::DefinitionKind definitionKind,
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
                 encoder, callable.intrinsic.map([](const IntrinsicDeclaration& value) {
                   return value.role;
                 }),
                 ast::CoreIntrinsicRole::TaskSpawn, ast::CoreIntrinsicRole::TaskJoin);
    }
    if (value.is<NominalSignature>()) {
      const auto& nominal = value.get<NominalSignature>();
      encoder.encodeUint8(0x02);
      if (!encodeGenericParameters(encoder, nominal.genericParameters.asPtr(), definition,
                                   ordinal) ||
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
          !encodeSorted(
              encoder, interface.parents.asPtr(),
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
      return encodeGenericParameters(encoder, alias.genericParameters.asPtr(), definition,
                                     ordinal) &&
             encodeType(encoder, alias.target, ordinal);
    }
    if (value.is<AssociatedTypeSignature>()) {
      const auto& associated = value.get<AssociatedTypeSignature>();
      encoder.encodeUint8(0x05);
      return encodeGenericParameters(encoder, associated.genericParameters.asPtr(), definition,
                                     ordinal) &&
             encodeSorted(
                 encoder, associated.bounds.asPtr(),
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

  zc::Maybe<const identity::DefinitionIdentityRecord&> lookupDefinitionRecord(
      identity::DefId definition) const {
    ZC_IF_SOME(entry, identities.definition(definition)) { return entry.record(); }
    return zc::none;
  }

  zc::Maybe<const identity::DefinitionKey&> lookupDefinitionKey(identity::DefId definition) const {
    ZC_IF_SOME(entry, identities.definition(definition)) { return entry.key(); }
    return zc::none;
  }

  zc::Maybe<const identity::ImplKey&> lookupImplementationKey(
      identity::ImplId implementation) const {
    ZC_IF_SOME(entry, identities.implementation(implementation)) { return entry.key(); }
    return zc::none;
  }

  const CheckerIdentityAuthority& identities;
  zc::Maybe<const type::SemanticTypeStore&> semanticTypes;
  const identity::ModuleKey& moduleKey;
  zc::Maybe<const identity::SourceFileKey&> sourceKey;

  bool spanBelongsToSource(const identity::SourceSpan& span) const {
    ZC_IF_SOME(source, sourceKey) { return span.belongsTo(source); }
    return false;
  }
  zc::Maybe<identity::IdentityInvariant> identityFailure;
  bool invalidFact = false;
};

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
    const auto& variant = current.impl->value;
    if (variant.is<ConstInteger>())
      return encodeInteger(encoder, variant.get<ConstInteger>().value);
    if (variant.is<ConstFloat32>()) {
      encoder.encodeUint8(0x01);
      encoder.encodeUint32(variant.get<ConstFloat32>().bits);
      return true;
    }
    if (variant.is<ConstFloat64>()) {
      encoder.encodeUint8(0x02);
      encoder.encodeUint64(variant.get<ConstFloat64>().bits);
      return true;
    }
    if (variant.is<ConstBool>()) {
      encoder.encodeBool(variant.get<ConstBool>().value);
      return true;
    }
    if (variant.is<ConstChar>()) {
      const auto scalar = variant.get<ConstChar>().scalar;
      if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return false;
      encoder.encodeUint32(scalar);
      return true;
    }
    if (variant.is<ConstString>()) {
      encoder.encodeByteString(variant.get<ConstString>().bytes.asPtr());
      return true;
    }
    if (variant.is<ConstNull>() || variant.is<ConstUnit>()) return true;
    if (variant.is<ConstTuple>()) {
      const auto& values = variant.get<ConstTuple>().values;
      encoder.encodeSequenceSize(values.size());
      for (const auto& item : values) {
        if (!self(self, encoder, item)) return false;
      }
      return true;
    }
    if (variant.is<ConstArray>()) {
      const auto& values = variant.get<ConstArray>().values;
      encoder.encodeSequenceSize(values.size());
      for (const auto& item : values) {
        if (!self(self, encoder, item)) return false;
      }
      return true;
    }
    if (variant.is<ConstObject>()) {
      const auto& fields = variant.get<ConstObject>().fields;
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
    const auto& enumeration = variant.get<ConstEnum>();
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

namespace {

bool scopeGraphIsValid(zc::ArrayPtr<const SemanticSignature> signatures) {
  const auto find = [&](identity::DefId id) -> zc::Maybe<const SemanticSignature&> {
    for (const auto& signature : signatures) {
      if (signature.definition == id) return signature;
    }
    return zc::none;
  };

  for (const auto& signature : signatures) {
    identity::DefId current = signature.definition;
    for (size_t depth = 0; depth <= signatures.size(); ++depth) {
      auto found = find(current);
      if (found == zc::none) return false;
      bool complete = false;
      ZC_IF_SOME(value, found) {
        const auto& scope = value.scope.variant();
        if (scope.is<ModuleDefinitionSignatureScope>()) {
          complete = true;
        } else if (scope.is<MemberSignatureScope>()) {
          const auto owner = scope.get<MemberSignatureScope>().owner;
          auto ownerSignature = find(owner);
          if (ownerSignature == zc::none) return false;
          ZC_IF_SOME(ownerValue, ownerSignature) {
            const auto& ownerPayload = ownerValue.payload.variant();
            if (!ownerPayload.is<NominalSignature>() && !ownerPayload.is<InterfaceSignature>()) {
              return false;
            }
          }
          current = owner;
        } else {
          current = scope.get<EnclosedSignatureScope>().owner;
        }
      }
      if (complete) break;
      if (depth == signatures.size()) return false;
    }
  }
  return true;
}

/// \brief True when an enum variant's published discriminant is the one its
/// declaration implies.
///
/// The producer derives the value from source: a written `= N` literal, or the
/// variant's zero-based position among the enum's variants. The verifier
/// re-derives it instead of trusting the record, so a record that carries a
/// different value (or claims the wrong origin) is rejected rather than
/// published and later used to compare against the wrong constant.
bool variantDiscriminantAgreesWithSource(const SemanticSignature& signature,
                                         const SignatureFactsVerificationInput& input) {
  if (!signature.payload.variant().is<EnumVariantSignature>()) return true;
  if (input.syntax == nullptr || input.definitions == nullptr) return true;
  const auto& published = signature.payload.variant().get<EnumVariantSignature>().discriminant;
  const auto& definitions = *input.definitions;
  const auto& tree = *input.syntax;
  // Locate the variant's declaration and its owning enum.
  ast::NodeId variantNode;
  identity::DefId owner;
  bool resolved = false;
  for (const auto& definition : definitions.definitions()) {
    if (definition.definition != signature.definition) continue;
    variantNode = definition.node;
    auto ownerOf = enclosingDefinitionOwner(definition, definitions, input.identities);
    if (ownerOf == zc::none) return false;
    ZC_IF_SOME(value, ownerOf) { owner = value; }
    resolved = true;
    break;
  }
  if (!resolved) return false;
  auto sourceIndex = enumVariantSourceIndex(tree, definitions, owner, signature.definition);
  if (sourceIndex == zc::none) return false;
  if (!tree.contains(variantNode)) return false;
  // The value the source implies.
  CanonicalInteger expected = canonicalIntegerForIndex(ZC_ASSERT_NONNULL(sourceIndex));
  bool expectedExplicit = false;
  const auto& syntax = tree.node(variantNode);
  ast::NodeId discriminantNode;
  if (syntax.kind == ast::SyntaxKind::UnitVariant) {
    discriminantNode = ast::NodeId(syntax.payload.words[ast::kUnitVariantDiscriminantWord]);
  } else if (syntax.kind == ast::SyntaxKind::TupleVariant) {
    discriminantNode = ast::NodeId(syntax.payload.words[ast::kTupleVariantDiscriminantWord]);
  } else {
    return false;
  }
  if (tree.contains(discriminantNode)) {
    auto written = scalar_literal::integerLiteralNodeValue(tree, discriminantNode);
    if (written == zc::none) return false;
    ZC_IF_SOME(value, written) {
      expected = CanonicalInteger{value.sign, zc::heapArray<uint8_t>(value.magnitude.asPtr())};
    }
    expectedExplicit = true;
  }
  if (published.explicitValue != expectedExplicit) return false;
  if (published.value.sign != expected.sign) return false;
  const auto& left = published.value.magnitude;
  const auto& right = expected.magnitude;
  if (left.size() != right.size()) return false;
  for (size_t index = 0; index < left.size(); ++index) {
    if (left[index] != right[index]) return false;
  }
  return true;
}

bool attributesAgreeWithPayload(const SemanticSignature& signature) {
  if (signature.attributes.empty()) return true;
  const auto& payload = signature.payload.variant();
  if (!payload.is<CallableSignature>()) return false;
  const auto& callable = payload.get<CallableSignature>();
  for (const auto& attribute : signature.attributes) {
    if (attribute.attribute != NormalizedAttribute::MoveReceiver) return false;
    if (callable.receiver == zc::none) return false;
    ZC_IF_SOME(receiver, callable.receiver) {
      if (receiver.mode != ReceiverMode::Move) return false;
    }
  }
  return true;
}

// A nominal signature's non-canonical `declaredFields` must be a permutation of
// its canonical `fields`: the same set, each field present exactly once, with no
// duplicate. This is checked explicitly because the canonical re-encode path is
// structurally blind to `declaredFields` (the encoder never reads it).
bool declaredFieldsAgreeWithFields(const SemanticSignature& signature) {
  const auto& payload = signature.payload.variant();
  if (!payload.is<NominalSignature>()) return true;
  const auto& nominal = payload.get<NominalSignature>();
  const auto fields = nominal.fields.asPtr();
  const auto declared = nominal.declaredFields.asPtr();
  if (fields.size() != declared.size()) return false;
  // Each declared field must occur in `fields`, and appear exactly once among the
  // declared fields (no duplicate).
  for (size_t i = 0; i < declared.size(); ++i) {
    bool inFields = false;
    for (const auto field : fields) {
      if (field == declared[i]) {
        inFields = true;
        break;
      }
    }
    if (!inFields) return false;
    for (size_t j = i + 1; j < declared.size(); ++j) {
      if (declared[j] == declared[i]) return false;
    }
  }
  return true;
}

bool containsRequirement(zc::ArrayPtr<const SignatureDefinitionRequirement> requirements,
                         identity::DefId definition, identity::DefinitionKind kind) {
  for (const auto& requirement : requirements) {
    if (requirement.definition == definition && requirement.definitionKind == kind) return true;
  }
  return false;
}

bool containsSignature(zc::ArrayPtr<const SemanticSignature> signatures,
                       const SignatureDefinitionRequirement& requirement) {
  for (const auto& signature : signatures) {
    if (signature.definition == requirement.definition &&
        signature.definitionKind == requirement.definitionKind) {
      return true;
    }
  }
  return false;
}

bool sameMarkerKey(const MarkerFactKey& left, const MarkerFactKey& right) {
  return left.marker == right.marker && left.subject == right.subject;
}

bool containsImplRequirement(zc::ArrayPtr<const ImplHeadRequirement> requirements,
                             identity::ImplId implementation) {
  for (const auto& requirement : requirements) {
    if (requirement.implementation == implementation) return true;
  }
  return false;
}

bool containsImplHead(zc::ArrayPtr<const ImplHead> heads, const ImplHeadRequirement& requirement) {
  for (const auto& head : heads) {
    if (head.impl == requirement.implementation) return true;
  }
  return false;
}

bool containsMarkerRequirement(zc::ArrayPtr<const MarkerFactRequirement> requirements,
                               const MarkerFactKey& key) {
  for (const auto& requirement : requirements) {
    if (sameMarkerKey(requirement.key, key)) return true;
  }
  return false;
}

bool containsMarkerFact(zc::ArrayPtr<const MarkerFact> facts,
                        const MarkerFactRequirement& requirement) {
  for (const auto& fact : facts) {
    if (sameMarkerKey(fact.key, requirement.key)) return true;
  }
  return false;
}

}  // namespace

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

struct VerifiedMarkerShapeInventory::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint, MarkerShapeInventoryRevision&& revision,
       zc::Vector<InterfaceMarkerShapeFact>&& shapes)
      : semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        revision(zc::mv(revision)),
        shapes(zc::mv(shapes)) {}

  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  MarkerShapeInventoryRevision revision;
  zc::Vector<InterfaceMarkerShapeFact> shapes;
};

VerifiedMarkerShapeInventory::VerifiedMarkerShapeInventory(zc::Own<Impl>&& input) noexcept
    : impl(zc::mv(input)) {}
VerifiedMarkerShapeInventory::~VerifiedMarkerShapeInventory() noexcept(false) = default;
VerifiedMarkerShapeInventory::VerifiedMarkerShapeInventory(
    VerifiedMarkerShapeInventory&&) noexcept = default;
VerifiedMarkerShapeInventory& VerifiedMarkerShapeInventory::operator=(
    VerifiedMarkerShapeInventory&&) noexcept = default;

identity::SemanticContextBrand VerifiedMarkerShapeInventory::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedMarkerShapeInventory::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
const MarkerShapeInventoryRevision& VerifiedMarkerShapeInventory::revision() const noexcept {
  return impl->revision;
}
zc::ArrayPtr<const InterfaceMarkerShapeFact> VerifiedMarkerShapeInventory::shapes() const noexcept {
  return impl->shapes.asPtr();
}
zc::Maybe<InterfaceMarkerShape> VerifiedMarkerShapeInventory::shape(
    identity::DefId interface) const noexcept {
  for (const auto& fact : impl->shapes) {
    if (fact.interface == interface) { return fact.shape; }
  }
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

namespace {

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

}  // namespace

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
    auto record = encodePolicyConfigurationEntry(entry);
    if (record == zc::none) return zc::none;
    ZC_IF_SOME(value, record) { encoded.add(EncodedEntry{zc::mv(entry), zc::mv(value)}); }
  }
  for (size_t index = 1; index < encoded.size(); ++index) {
    auto current = zc::mv(encoded[index]);
    size_t insertion = index;
    while (insertion > 0 &&
           lessBytes(current.record.asPtr(), encoded[insertion - 1].record.asPtr())) {
      encoded[insertion] = zc::mv(encoded[insertion - 1]);
      --insertion;
    }
    encoded[insertion] = zc::mv(current);
  }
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

struct VerifiedMarkerPolicyRegistry::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint,
       const identity::Sha256Digest& configurationRevision,
       const MarkerShapeInventoryRevision& shapeInventoryRevision,
       MarkerPolicyRegistryRevision&& revision, zc::Vector<MarkerPolicyEntry>&& entries)
      : semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        configurationRevision(configurationRevision),
        shapeInventoryRevision(shapeInventoryRevision),
        revision(zc::mv(revision)),
        entries(zc::mv(entries)) {}

  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::Sha256Digest configurationRevision;
  MarkerShapeInventoryRevision shapeInventoryRevision;
  MarkerPolicyRegistryRevision revision;
  zc::Vector<MarkerPolicyEntry> entries;
};

VerifiedMarkerPolicyRegistry::VerifiedMarkerPolicyRegistry(zc::Own<Impl>&& input) noexcept
    : impl(zc::mv(input)) {}
VerifiedMarkerPolicyRegistry::~VerifiedMarkerPolicyRegistry() noexcept(false) = default;
VerifiedMarkerPolicyRegistry::VerifiedMarkerPolicyRegistry(
    VerifiedMarkerPolicyRegistry&&) noexcept = default;
VerifiedMarkerPolicyRegistry& VerifiedMarkerPolicyRegistry::operator=(
    VerifiedMarkerPolicyRegistry&&) noexcept = default;

identity::SemanticContextBrand VerifiedMarkerPolicyRegistry::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedMarkerPolicyRegistry::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
const identity::Sha256Digest& VerifiedMarkerPolicyRegistry::configurationRevision() const noexcept {
  return impl->configurationRevision;
}
const MarkerShapeInventoryRevision& VerifiedMarkerPolicyRegistry::shapeInventoryRevision()
    const noexcept {
  return impl->shapeInventoryRevision;
}
const MarkerPolicyRegistryRevision& VerifiedMarkerPolicyRegistry::revision() const noexcept {
  return impl->revision;
}
zc::ArrayPtr<const MarkerPolicyEntry> VerifiedMarkerPolicyRegistry::entries() const noexcept {
  return impl->entries.asPtr();
}
zc::Maybe<const MarkerPolicy&> VerifiedMarkerPolicyRegistry::policy(
    identity::DefId marker) const noexcept {
  for (const auto& entry : impl->entries) {
    if (entry.marker == marker) return entry.policy;
  }
  return zc::none;
}

MarkerShapeInventoryBuildResult MarkerShapeInventoryBuilder::build(
    identity::SemanticContextBrand semanticContext,
    const identity::ContextFingerprint& contextFingerprint, identity::ModuleId diagnosticModule,
    zc::ArrayPtr<const MarkerShapeModuleInput> modules,
    const CheckerIdentityAuthority& identities) {
  if (!semanticContext.isValid()) { return buildReject(invalidContextInvariant(0)); }
  if (identities.module(diagnosticModule) == zc::none ||
      identities.semanticContext() != semanticContext ||
      modules.size() != identities.modules().size()) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, diagnosticModule, 0));
  }

  for (size_t slot = 0; slot < identities.modules().size(); ++slot) {
    const auto expected = identities.modules()[slot].module();
    size_t occurrences = 0;
    for (const auto& module : modules) {
      if (module.boundModule.module() == expected) { ++occurrences; }
    }
    if (occurrences != 1) {
      return buildReject(checkerInvariant(occurrences == 0
                                              ? CheckerInvariantKind::MissingRequiredFact
                                              : CheckerInvariantKind::AdditionalFact,
                                          diagnosticModule, static_cast<uint32_t>(slot)));
    }
  }

  struct EncodedShape final {
    InterfaceMarkerShapeFact fact;
    zc::Array<uint8_t> bytes;
  };
  zc::Vector<DirectInterfaceShape> directShapes;
  for (const auto& moduleInput : modules) {
    const auto module = moduleInput.boundModule.module();
    if (identities.module(module) == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
    }
    if (moduleInput.boundModule.semanticContext() != semanticContext ||
        moduleInput.boundModule.semanticFingerprint().digest() != contextFingerprint.digest() ||
        moduleInput.boundModule.bindings().semanticContext() != semanticContext ||
        moduleInput.boundModule.bindingSurface().sourceModule() != module ||
        !bindingInventoryMatches(moduleInput.boundModule, moduleInput.boundModule.bindings())) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
    }
    for (const auto& definition : moduleInput.boundModule.definitions().definitions()) {
      if (definition.record.kind() != identity::DefinitionKind::Interface) { continue; }
      auto authorityDefinition = identities.definition(definition.key);
      if (authorityDefinition == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      auto shape = inspectDirectInterface(
          moduleInput.boundModule.tree(), moduleInput.boundModule.bindings(),
          moduleInput.boundModule.definitions(), identities, definition, module);
      if (shape == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      ZC_IF_SOME(value, shape) {
        ZC_IF_SOME(entry, authorityDefinition) { value.interface = entry.handle(); }
        directShapes.add(zc::mv(value));
      }
    }
  }

  size_t expectedInterfaces = 0;
  for (const auto& module : identities.modules()) {
    for (const auto& definition : module.definitions().definitions()) {
      if (definition.record.kind() == identity::DefinitionKind::Interface) { ++expectedInterfaces; }
    }
  }
  if (directShapes.size() != expectedInterfaces) {
    return buildReject(checkerInvariant(directShapes.size() < expectedInterfaces
                                            ? CheckerInvariantKind::MissingRequiredFact
                                            : CheckerInvariantKind::AdditionalFact,
                                        diagnosticModule, 0));
  }

  // Reject an interface-parent cycle before classification. The readiness
  // fixpoint below only iterates interfaces that still need classification; an
  // interface that carries a member is pre-classified as Behavior and skipped,
  // so a cycle containing such an interface would never reach the fixpoint's
  // progressed==false guard and would be published. Check the parent graph
  // explicitly for a back edge so self inheritance and behavior-bearing cycles
  // fail closed exactly like marker-only cycles.
  auto parentIndex = [&](identity::DefId parent) -> size_t {
    for (size_t candidate = 0; candidate < directShapes.size(); ++candidate) {
      if (directShapes[candidate].interface == parent) { return candidate; }
    }
    return directShapes.size();
  };
  zc::Vector<bool> reached(directShapes.size());
  zc::Vector<bool> onStack(directShapes.size());
  for (size_t i = 0; i < directShapes.size(); ++i) {
    reached.add(false);
    onStack.add(false);
  }
  struct CycleFrame {
    size_t node;
    size_t nextParent;
  };
  for (size_t root = 0; root < directShapes.size(); ++root) {
    if (reached[root]) { continue; }
    zc::Vector<CycleFrame> stack;
    reached[root] = true;
    onStack[root] = true;
    stack.add(CycleFrame{root, 0});
    while (stack.size() > 0) {
      CycleFrame& frame = stack[stack.size() - 1];
      if (frame.nextParent >= directShapes[frame.node].parents.size()) {
        onStack[frame.node] = false;
        stack.resize(stack.size() - 1);
        continue;
      }
      const identity::DefId parent = directShapes[frame.node].parents[frame.nextParent];
      ++frame.nextParent;
      const size_t next = parentIndex(parent);
      if (next == directShapes.size()) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                            directShapes[frame.node].module,
                                            directShapes[frame.node].declaration.value));
      }
      if (onStack[next]) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                            directShapes[frame.node].module,
                                            directShapes[frame.node].declaration.value));
      }
      if (!reached[next]) {
        reached[next] = true;
        onStack[next] = true;
        stack.add(CycleFrame{next, 0});
      }
    }
  }

  zc::Vector<zc::Maybe<InterfaceMarkerShape>> classified(directShapes.size());
  for (size_t index = 0; index < directShapes.size(); ++index) {
    classified.add(directShapes[index].hasBehavior
                       ? zc::Maybe<InterfaceMarkerShape>(InterfaceMarkerShape::Behavior)
                       : zc::Maybe<InterfaceMarkerShape>());
  }
  size_t remaining = 0;
  for (const auto& shape : classified) {
    if (shape == zc::none) ++remaining;
  }
  while (remaining != 0) {
    bool progressed = false;
    for (size_t index = 0; index < directShapes.size(); ++index) {
      if (classified[index] != zc::none) continue;
      bool parentsReady = true;
      bool inheritedBehavior = false;
      for (const auto parent : directShapes[index].parents) {
        size_t parentIndex = directShapes.size();
        for (size_t candidate = 0; candidate < directShapes.size(); ++candidate) {
          if (directShapes[candidate].interface == parent) {
            parentIndex = candidate;
            break;
          }
        }
        if (parentIndex == directShapes.size()) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              directShapes[index].module,
                                              directShapes[index].declaration.value));
        }
        if (classified[parentIndex] == zc::none) {
          parentsReady = false;
          break;
        }
        ZC_IF_SOME(parentShape, classified[parentIndex]) {
          inheritedBehavior = inheritedBehavior || parentShape == InterfaceMarkerShape::Behavior;
        }
      }
      if (!parentsReady) continue;
      classified[index] = inheritedBehavior ? InterfaceMarkerShape::Behavior
                          : directShapes[index].hasGenerics
                              ? InterfaceMarkerShape::GenericMarkerShape
                              : InterfaceMarkerShape::ClosedMarker;
      --remaining;
      progressed = true;
    }
    if (!progressed) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, diagnosticModule, 0));
    }
  }

  zc::Vector<EncodedShape> encodedShapes(directShapes.size());
  for (size_t index = 0; index < directShapes.size(); ++index) {
    auto definition = identities.definition(directShapes[index].interface);
    if (definition == zc::none || classified[index] == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                          directShapes[index].module,
                                          directShapes[index].declaration.value));
    }
    ZC_IF_SOME(definitionEntry, definition) {
      ZC_IF_SOME(shape, classified[index]) {
        identity::CanonicalEncoder encoder;
        definitionEntry.key().encode(encoder);
        encoder.encodeUint8(static_cast<uint8_t>(shape));
        encodedShapes.add(EncodedShape{
            InterfaceMarkerShapeFact{directShapes[index].interface, shape}, encoder.finish()});
      }
    }
  }

  for (size_t index = 1; index < encodedShapes.size(); ++index) {
    auto current = zc::mv(encodedShapes[index]);
    size_t insertion = index;
    while (insertion > 0 &&
           lessBytes(current.bytes.asPtr(), encodedShapes[insertion - 1].bytes.asPtr())) {
      encodedShapes[insertion] = zc::mv(encodedShapes[insertion - 1]);
      --insertion;
    }
    encodedShapes[insertion] = zc::mv(current);
  }
  for (size_t index = 1; index < encodedShapes.size(); ++index) {
    if (sameBytes(encodedShapes[index - 1].bytes.asPtr(), encodedShapes[index].bytes.asPtr())) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
  }
  zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(encodedShapes.size());
  zc::Vector<InterfaceMarkerShapeFact> shapeFacts(encodedShapes.size());
  for (auto& shape : encodedShapes) {
    recordViews.add(shape.bytes.asPtr());
    shapeFacts.add(shape.fact);
  }
  auto revision =
      MarkerShapeInventoryRevision::computeFramed(contextFingerprint.digest(), recordViews.asPtr());
  if (revision == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, diagnosticModule, 0));
  }
  ZC_IF_SOME(value, revision) {
    return VerifiedMarkerShapeInventory(zc::heap<VerifiedMarkerShapeInventory::Impl>(
        semanticContext, contextFingerprint.clone(), zc::mv(value), zc::mv(shapeFacts)));
  }
  ZC_UNREACHABLE
}

MarkerPolicyRegistryBuildResult MarkerPolicyRegistryBuilder::build(
    identity::ModuleId diagnosticModule, const MarkerPolicyConfiguration& configuration,
    const VerifiedMarkerShapeInventory& shapeInventory,
    zc::ArrayPtr<const identity::ModuleId> authorizedPreludeModules,
    const CheckerIdentityAuthority& identities) {
  if (identities.module(diagnosticModule) == zc::none ||
      identities.semanticContext() != shapeInventory.semanticContext()) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, diagnosticModule, 0));
  }
  for (size_t index = 0; index < authorizedPreludeModules.size(); ++index) {
    if (identities.module(authorizedPreludeModules[index]) == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
    for (size_t previous = 0; previous < index; ++previous) {
      if (authorizedPreludeModules[previous] == authorizedPreludeModules[index]) {
        return buildReject(checkerInvariant(CheckerInvariantKind::AdditionalFact, diagnosticModule,
                                            static_cast<uint32_t>(index)));
      }
    }
  }
  const auto isPreludeOwned = [&](const identity::DefinitionKey& key) {
    auto definition = identities.definition(key);
    if (definition == zc::none) return false;
    ZC_IF_SOME(entry, definition) {
      for (const auto authorized : authorizedPreludeModules) {
        auto module = identities.module(authorized);
        if (module == zc::none) continue;
        ZC_IF_SOME(owner, module) {
          const auto recordedKey = entry.record().module().encode();
          const auto authorizedKey = owner.key().encode();
          if (sameBytes(recordedKey.asPtr(), authorizedKey.asPtr())) return true;
        }
      }
    }
    return false;
  };
  zc::Vector<MarkerPolicyEntry> entries(configuration.entries().size());
  zc::Vector<zc::Array<uint8_t>> records(configuration.entries().size());
  for (size_t index = 0; index < configuration.entries().size(); ++index) {
    const auto& configured = configuration.entries()[index];
    auto marker = identities.definition(configured.marker);
    if (marker == zc::none || !isPreludeOwned(configured.marker)) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
    identity::DefId markerId;
    ZC_IF_SOME(value, marker) { markerId = value.handle(); }
    auto shape = shapeInventory.shape(markerId);
    if (shape == zc::none || shape != InterfaceMarkerShape::ClosedMarker) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, diagnosticModule,
                                          static_cast<uint32_t>(index)));
    }
    zc::Vector<MarkerPolicyReferenceRequirement> references(
        configured.referenceRequirements.size());
    for (const auto& reference : configured.referenceRequirements) {
      zc::Maybe<identity::DefId> requiredId;
      ZC_IF_SOME(requiredMarker, reference.requiredMarker) {
        auto required = identities.definition(requiredMarker);
        if (required == zc::none || !isPreludeOwned(requiredMarker)) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              diagnosticModule, static_cast<uint32_t>(index)));
        }
        ZC_IF_SOME(value, required) { requiredId = value.handle(); }
        ZC_IF_SOME(value, requiredId) {
          auto requiredShape = shapeInventory.shape(value);
          if (requiredShape == zc::none || requiredShape != InterfaceMarkerShape::ClosedMarker) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, diagnosticModule,
                                                static_cast<uint32_t>(index)));
          }
        }
      }
      references.add(MarkerPolicyReferenceRequirement{reference.mutability, zc::mv(requiredId)});
    }
    entries.add(MarkerPolicyEntry{
        markerId,
        MarkerPolicy{clonePlainVector(configured.structuralSubjects.asPtr()),
                     clonePlainVector(configured.builtinPrimitives.asPtr()), zc::mv(references),
                     clonePlainVector(configured.rawPointerMutabilities.asPtr())}});
    auto record = encodePolicyConfigurationEntry(configured);
    if (record == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
    ZC_IF_SOME(value, record) { records.add(zc::mv(value)); }
  }
  zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(records.size());
  for (const auto& record : records) { recordViews.add(record.asPtr()); }
  auto revision = MarkerPolicyRegistryRevision::computeFramed(
      shapeInventory.contextFingerprint().digest(), configuration.revision(),
      shapeInventory.revision(), recordViews.asPtr());
  if (revision == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, diagnosticModule, 0));
  }
  ZC_IF_SOME(value, revision) {
    return VerifiedMarkerPolicyRegistry(zc::heap<VerifiedMarkerPolicyRegistry::Impl>(
        shapeInventory.semanticContext(), shapeInventory.contextFingerprint().clone(),
        configuration.revision(), shapeInventory.revision(), zc::mv(value), zc::mv(entries)));
  }
  ZC_UNREACHABLE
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
    for (size_t index = 1; index < sorted.size(); ++index) {
      auto current = sorted[index];
      size_t insertion = index;
      while (insertion > 0 && lessBytes(current, sorted[insertion - 1])) {
        sorted[insertion] = sorted[insertion - 1];
        --insertion;
      }
      sorted[insertion] = current;
    }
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

struct VerifiedSignatureFacts::Impl final {
  Impl(SignatureFactsCandidate&& candidate, SignatureFactsRevision&& revision)
      : revision(zc::mv(revision)),
        semanticContext(candidate.semanticContext),
        contextFingerprint(zc::mv(candidate.contextFingerprint)),
        module(candidate.module),
        sourceContentDigest(candidate.sourceContentDigest),
        parsedModuleReceipt(candidate.parsedModuleReceipt),
        bindingSurfaceRevision(candidate.bindingSurfaceRevision),
        markerPolicyRegistryRevision(candidate.markerPolicyRegistryRevision),
        signatures(zc::mv(candidate.signatures)),
        implHeads(zc::mv(candidate.implHeads)),
        markerFacts(zc::mv(candidate.markerFacts)) {}

  SignatureFactsRevision revision;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  identity::Sha256Digest sourceContentDigest;
  binder::ParsedModuleReceipt parsedModuleReceipt;
  binder::ExportSurfaceRevision bindingSurfaceRevision;
  MarkerPolicyRegistryRevision markerPolicyRegistryRevision;
  zc::Vector<SemanticSignature> signatures;
  zc::Vector<ImplHead> implHeads;
  zc::Vector<MarkerFact> markerFacts;
};

VerifiedSignatureFacts::VerifiedSignatureFacts(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedSignatureFacts::~VerifiedSignatureFacts() noexcept(false) = default;
VerifiedSignatureFacts::VerifiedSignatureFacts(VerifiedSignatureFacts&&) noexcept = default;
VerifiedSignatureFacts& VerifiedSignatureFacts::operator=(VerifiedSignatureFacts&&) noexcept =
    default;

const SignatureFactsRevision& VerifiedSignatureFacts::revision() const noexcept {
  return impl->revision;
}
const MarkerPolicyRegistryRevision& VerifiedSignatureFacts::markerPolicyRegistryRevision()
    const noexcept {
  return impl->markerPolicyRegistryRevision;
}
identity::SemanticContextBrand VerifiedSignatureFacts::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedSignatureFacts::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedSignatureFacts::module() const noexcept { return impl->module; }
const identity::Sha256Digest& VerifiedSignatureFacts::sourceContentDigest() const noexcept {
  return impl->sourceContentDigest;
}
const binder::ParsedModuleReceipt& VerifiedSignatureFacts::parsedModuleReceipt() const noexcept {
  return impl->parsedModuleReceipt;
}
const binder::ExportSurfaceRevision& VerifiedSignatureFacts::bindingSurfaceRevision()
    const noexcept {
  return impl->bindingSurfaceRevision;
}
zc::ArrayPtr<const SemanticSignature> VerifiedSignatureFacts::signatures() const noexcept {
  return impl->signatures.asPtr();
}
zc::ArrayPtr<const ImplHead> VerifiedSignatureFacts::implHeads() const noexcept {
  return impl->implHeads.asPtr();
}
zc::ArrayPtr<const MarkerFact> VerifiedSignatureFacts::markerFacts() const noexcept {
  return impl->markerFacts.asPtr();
}

SignatureFactsVerificationResult SignatureFactsVerifier::verify(
    SignatureFactsCandidate&& candidate, const SignatureFactsVerificationInput& input) {
  if (!candidate.semanticContext.isValid()) { return reject(invalidContextInvariant(0)); }
  const auto& authority = input.identities;
  if (authority.module(candidate.module) == zc::none ||
      authority.sourceFile(input.source) == zc::none) {
    return reject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
  }
  for (size_t index = 0; index < candidate.signatures.size(); ++index) {
    if (authority.definition(candidate.signatures[index].definition) == zc::none) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                     static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < candidate.implHeads.size(); ++index) {
    if (authority.implementation(candidate.implHeads[index].impl) == zc::none) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                     static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
    if (authority.definition(candidate.markerFacts[index].key.marker) == zc::none) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                     static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
    auto subject = input.semanticTypes.get(candidate.markerFacts[index].key.subject);
    if (subject.is<identity::IdentityInvariant>()) {
      return reject(zc::mv(subject.get<identity::IdentityInvariant>()));
    }
  }

  if (candidate.semanticContext != input.semanticContext || candidate.module != input.module ||
      candidate.contextFingerprint.digest() != input.contextFingerprint.digest() ||
      candidate.sourceContentDigest != input.sourceContentDigest ||
      candidate.parsedModuleReceipt.digest() != input.parsedModuleReceipt.digest() ||
      candidate.bindingSurfaceRevision.digest() != input.bindingSurfaceRevision.digest() ||
      candidate.markerPolicyRegistryRevision.digest() !=
          input.markerPolicyRegistryRevision.digest()) {
    return reject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
  }

  auto materializedModule = authority.module(candidate.module);
  auto materializedSource = authority.sourceFile(input.source);
  if (materializedModule == zc::none || materializedSource == zc::none) {
    return reject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
  }
  zc::Maybe<const identity::ModuleKey&> moduleKey;
  ZC_IF_SOME(entry, materializedModule) { moduleKey = entry.key(); }
  if (moduleKey == zc::none) {
    return reject(identityInvariant(identity::IdentityInvariantKind::InvalidHandle,
                                    identity::IdentityAllocationPhase::Module, 0));
  }

  zc::Vector<zc::Array<uint8_t>> records(candidate.signatures.size());
  zc::Vector<zc::Array<uint8_t>> implRecords(candidate.implHeads.size());
  zc::Vector<zc::Array<uint8_t>> markerRecords(candidate.markerFacts.size());
  ZC_IF_SOME(owningModule, moduleKey) {
    if (!input.source.belongsTo(owningModule.crate())) {
      return reject(
          checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
    }
    SignatureFactsCanonicalEncoder encoder(authority, input.semanticTypes, owningModule,
                                           input.source);
    for (size_t index = 0; index < candidate.signatures.size(); ++index) {
      if (!attributesAgreeWithPayload(candidate.signatures[index])) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      if (!variantDiscriminantAgreesWithSource(candidate.signatures[index], input)) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      if (!declaredFieldsAgreeWithFields(candidate.signatures[index])) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      auto result = encoder.encode(candidate.signatures[index], static_cast<uint32_t>(index));
      if (result.is<identity::IdentityInvariant>()) {
        return reject(zc::mv(result.get<identity::IdentityInvariant>()));
      }
      if (result.is<RecordFailure>()) {
        const auto failure = result.get<RecordFailure>();
        return reject(checkerInvariant(failure.kind == RecordFailureKind::CanonicalCodec
                                           ? CheckerInvariantKind::CanonicalCodecMismatch
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, failure.ordinal));
      }
      records.add(zc::mv(result.get<EncodedSignature>().bytes));
    }
    for (size_t index = 0; index < candidate.implHeads.size(); ++index) {
      auto result = encoder.encode(candidate.implHeads[index], static_cast<uint32_t>(index));
      if (result.is<identity::IdentityInvariant>()) {
        return reject(zc::mv(result.get<identity::IdentityInvariant>()));
      }
      if (result.is<RecordFailure>()) {
        const auto failure = result.get<RecordFailure>();
        return reject(checkerInvariant(failure.kind == RecordFailureKind::CanonicalCodec
                                           ? CheckerInvariantKind::CanonicalCodecMismatch
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, failure.ordinal));
      }
      implRecords.add(zc::mv(result.get<EncodedSignature>().bytes));
    }
    for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
      const auto& fact = candidate.markerFacts[index];
      if (!fact.evidence.variant().is<ExplicitMarkerEvidence>() ||
          fact.declarationSpan == zc::none) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      auto result = encoder.encode(fact, static_cast<uint32_t>(index));
      if (result.is<identity::IdentityInvariant>()) {
        return reject(zc::mv(result.get<identity::IdentityInvariant>()));
      }
      if (result.is<RecordFailure>()) {
        const auto failure = result.get<RecordFailure>();
        return reject(checkerInvariant(failure.kind == RecordFailureKind::CanonicalCodec
                                           ? CheckerInvariantKind::CanonicalCodecMismatch
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, failure.ordinal));
      }
      markerRecords.add(zc::mv(result.get<EncodedSignature>().bytes));
    }

    const auto recordsAreStrictlySorted = [](zc::ArrayPtr<const zc::Array<uint8_t>> values) {
      for (size_t index = 1; index < values.size(); ++index) {
        if (!lessBytes(values[index - 1].asPtr(), values[index].asPtr())) return false;
      }
      return true;
    };
    if (!recordsAreStrictlySorted(records.asPtr()) ||
        !recordsAreStrictlySorted(implRecords.asPtr()) ||
        !recordsAreStrictlySorted(markerRecords.asPtr())) {
      return reject(
          checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, candidate.module, 0));
    }

    const auto requiredRecordsAreStrictlySorted = [](const auto& requirements) {
      for (size_t index = 1; index < requirements.size(); ++index) {
        if (!lessBytes(requirements[index - 1].canonicalRecord.asPtr(),
                       requirements[index].canonicalRecord.asPtr())) {
          return false;
        }
      }
      return true;
    };
    if (!requiredRecordsAreStrictlySorted(input.requiredSignatures) ||
        !requiredRecordsAreStrictlySorted(input.requiredImplHeads) ||
        !requiredRecordsAreStrictlySorted(input.requiredMarkerFacts)) {
      return reject(
          checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, candidate.module, 0));
    }
    if (records.size() < input.requiredSignatures.size() ||
        implRecords.size() < input.requiredImplHeads.size() ||
        markerRecords.size() < input.requiredMarkerFacts.size()) {
      return reject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
    }
    if (records.size() > input.requiredSignatures.size() ||
        implRecords.size() > input.requiredImplHeads.size() ||
        markerRecords.size() > input.requiredMarkerFacts.size()) {
      return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
    }
    for (size_t index = 0; index < records.size(); ++index) {
      if (!sameBytes(records[index].asPtr(),
                     input.requiredSignatures[index].canonicalRecord.asPtr())) {
        return reject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                       candidate.module, static_cast<uint32_t>(index)));
      }
    }
    for (size_t index = 0; index < implRecords.size(); ++index) {
      if (!sameBytes(implRecords[index].asPtr(),
                     input.requiredImplHeads[index].canonicalRecord.asPtr())) {
        return reject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                       candidate.module, static_cast<uint32_t>(index)));
      }
    }
    for (size_t index = 0; index < markerRecords.size(); ++index) {
      if (!sameBytes(markerRecords[index].asPtr(),
                     input.requiredMarkerFacts[index].canonicalRecord.asPtr())) {
        return reject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                       candidate.module, static_cast<uint32_t>(index)));
      }
    }

    for (size_t index = 0; index < candidate.signatures.size(); ++index) {
      for (size_t previous = 0; previous < index; ++previous) {
        if (candidate.signatures[previous].definition == candidate.signatures[index].definition) {
          return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module,
                                         static_cast<uint32_t>(index)));
        }
      }
    }
    for (size_t index = 0; index < candidate.implHeads.size(); ++index) {
      for (size_t previous = 0; previous < index; ++previous) {
        if (candidate.implHeads[previous].impl == candidate.implHeads[index].impl) {
          return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module,
                                         static_cast<uint32_t>(index)));
        }
      }
    }
    for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
      for (size_t previous = 0; previous < index; ++previous) {
        if (sameMarkerKey(candidate.markerFacts[previous].key, candidate.markerFacts[index].key)) {
          return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module,
                                         static_cast<uint32_t>(index)));
        }
      }
    }

    if (candidate.signatures.size() < input.sourceSignatureCensus.size() ||
        candidate.implHeads.size() + candidate.markerFacts.size() < input.sourceImplCensus.size()) {
      return reject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
    }
    if (candidate.signatures.size() > input.sourceSignatureCensus.size() ||
        candidate.implHeads.size() + candidate.markerFacts.size() > input.sourceImplCensus.size()) {
      return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
    }
    for (const auto& expected : input.sourceSignatureCensus) {
      size_t matches = 0;
      for (const auto& signature : candidate.signatures) {
        if (signature.definition == expected.definition &&
            signature.definitionKind == expected.definitionKind) {
          ++matches;
        }
      }
      if (matches != 1) {
        return reject(checkerInvariant(matches == 0 ? CheckerInvariantKind::MissingRequiredFact
                                                    : CheckerInvariantKind::AdditionalFact,
                                       candidate.module, 0));
      }
    }
    for (const auto& signature : candidate.signatures) {
      bool found = false;
      for (const auto& expected : input.sourceSignatureCensus) {
        if (signature.definition == expected.definition &&
            signature.definitionKind == expected.definitionKind) {
          found = true;
          break;
        }
      }
      if (!found) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    for (const auto& expected : input.sourceImplCensus) {
      size_t behaviorMatches = 0;
      size_t markerMatches = 0;
      for (const auto& head : candidate.implHeads) {
        if (head.impl == expected.implementation) ++behaviorMatches;
      }
      for (const auto& fact : candidate.markerFacts) {
        if (fact.evidence.variant().get<ExplicitMarkerEvidence>().impl == expected.implementation) {
          ++markerMatches;
        }
      }
      const bool exactBehavior = expected.kind == ImplAuthorityKind::Behavior &&
                                 behaviorMatches == 1 && markerMatches == 0;
      const bool exactMarker =
          expected.kind == ImplAuthorityKind::Marker && behaviorMatches == 0 && markerMatches == 1;
      if (!exactBehavior && !exactMarker) {
        return reject(checkerInvariant(behaviorMatches + markerMatches == 0
                                           ? CheckerInvariantKind::MissingRequiredFact
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, 0));
      }
    }
    for (const auto& head : candidate.implHeads) {
      bool found = false;
      for (const auto& expected : input.sourceImplCensus) {
        if (expected.implementation == head.impl && expected.kind == ImplAuthorityKind::Behavior) {
          found = true;
          break;
        }
      }
      if (!found) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    for (const auto& fact : candidate.markerFacts) {
      const auto implementation = fact.evidence.variant().get<ExplicitMarkerEvidence>().impl;
      bool found = false;
      for (const auto& expected : input.sourceImplCensus) {
        if (expected.implementation == implementation &&
            expected.kind == ImplAuthorityKind::Marker) {
          found = true;
          break;
        }
      }
      if (!found) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }

    for (const auto& requirement : input.requiredSignatures) {
      if (!containsSignature(candidate.signatures.asPtr(), requirement)) {
        return reject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
      }
    }
    for (const auto& signature : candidate.signatures) {
      if (!containsRequirement(input.requiredSignatures, signature.definition,
                               signature.definitionKind)) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    for (const auto& requirement : input.requiredImplHeads) {
      if (!containsImplHead(candidate.implHeads.asPtr(), requirement)) {
        return reject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
      }
    }
    for (const auto& head : candidate.implHeads) {
      if (!containsImplRequirement(input.requiredImplHeads, head.impl)) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    for (const auto& requirement : input.requiredMarkerFacts) {
      if (!containsMarkerFact(candidate.markerFacts.asPtr(), requirement)) {
        return reject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
      }
    }
    for (const auto& fact : candidate.markerFacts) {
      if (!containsMarkerRequirement(input.requiredMarkerFacts, fact.key)) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    if (!scopeGraphIsValid(candidate.signatures.asPtr())) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module, 0));
    }

    zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(records.size());
    for (const auto& record : records) { recordViews.add(record.asPtr()); }
    zc::Vector<zc::ArrayPtr<const uint8_t>> implRecordViews(implRecords.size());
    for (const auto& record : implRecords) { implRecordViews.add(record.asPtr()); }
    zc::Vector<zc::ArrayPtr<const uint8_t>> markerRecordViews(markerRecords.size());
    for (const auto& record : markerRecords) { markerRecordViews.add(record.asPtr()); }
    auto revision = SignatureFactsRevision::computeFramed(
        candidate.contextFingerprint.digest(), owningModule.encode().asPtr(),
        candidate.sourceContentDigest, candidate.bindingSurfaceRevision.digest(),
        candidate.markerPolicyRegistryRevision.digest(), recordViews.asPtr(),
        implRecordViews.asPtr(), markerRecordViews.asPtr());
    if (revision == zc::none) {
      return reject(
          checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, candidate.module, 0));
    }
    ZC_IF_SOME(value, revision) {
      return VerifiedSignatureFacts(
          zc::heap<VerifiedSignatureFacts::Impl>(zc::mv(candidate), zc::mv(value)));
    }
  }
  ZC_UNREACHABLE
}

SignatureFactsBuildResult SignatureFactsBuilder::build(const SignatureFactsBuildInput& input) {
  const auto context = input.identities.semanticContext();
  const auto module = input.boundModule.module();
  if (!context.isValid()) { return buildReject(invalidContextInvariant(0)); }

  if (input.identities.compilationUnit(input.boundModule.compilationUnit()) == zc::none ||
      input.identities.crate(input.boundModule.crate()) == zc::none ||
      input.identities.module(module) == zc::none ||
      input.identities.sourceFile(input.boundModule.sourceFile()) == zc::none) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }
  for (size_t index = 0; index < input.boundModule.bindings().definitions().size(); ++index) {
    if (input.identities.definition(input.boundModule.bindings().definitions()[index].identity) ==
        zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < input.boundModule.bindings().implementations().size(); ++index) {
    if (input.identities.implementation(
            input.boundModule.bindings().implementations()[index].authority) == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          static_cast<uint32_t>(index)));
    }
  }

  if (input.boundModule.semanticContext() != context ||
      input.boundModule.bindings().semanticContext() != context ||
      input.semanticTypes.context() != context ||
      input.boundModule.bindingSurface().sourceModule() != module ||
      input.boundModule.bindingSurface().sourceCompilationUnit() !=
          input.boundModule.compilationUnit()) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }

  auto moduleEntry = input.identities.module(module);
  auto sourceEntry = input.identities.sourceFile(input.boundModule.sourceFile());
  if (moduleEntry == zc::none || sourceEntry == zc::none) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }
  const auto& moduleKey = ZC_ASSERT_NONNULL(moduleEntry).key();
  ZC_IF_SOME(moduleValue, moduleEntry) {
    ZC_IF_SOME(sourceValue, sourceEntry) {
      const auto& owner = moduleValue.key();
      const auto& source = sourceValue.key();
      if (!sameSourceKey(input.boundModule.parsedModule().source(), source) ||
          !source.belongsTo(owner.crate()) ||
          !input.boundModule.parsedModule().rootSpan().belongsTo(source)) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
      }
    }
  }

  if (!bindingInventoryMatches(input.boundModule, input.boundModule.bindings())) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }

  if (input.markerShapes.semanticContext() != context ||
      input.markerShapes.contextFingerprint().digest() !=
          input.boundModule.semanticFingerprint().digest() ||
      input.markerPolicies.semanticContext() != context ||
      input.markerPolicies.contextFingerprint().digest() !=
          input.boundModule.semanticFingerprint().digest() ||
      input.markerPolicies.shapeInventoryRevision().digest() !=
          input.markerShapes.revision().digest()) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }

  zc::Maybe<identity::SemanticTypeId> unitType;
  zc::Vector<SignatureSourceFailureRef> sourceFailures;
  zc::Vector<SignatureAdvisoryRef> advisories;
  zc::Vector<identity::DefId> failedInterfaces;

  // Validate interface heritage once for the module on the source rail. The
  // production session runs the same validator as a pre-gate; doing it here
  // too keeps direct SignatureFactsBuilder callers (ztests) off the invariant
  // rail for malformed heritage.
  auto heritageResult = InterfaceHeritageValidator::validate(input.boundModule, input.identities);
  if (heritageResult.is<SignatureFactsInvariantRejected>()) {
    return zc::mv(heritageResult.get<SignatureFactsInvariantRejected>());
  }
  zc::Vector<ast::NodeId> failedHeritageDeclarations;
  {
    auto& heritage = heritageResult.get<ValidatedInterfaceHeritage>();
    for (auto& failure : heritage.failures) { sourceFailures.add(zc::mv(failure)); }
    for (const auto node : heritage.failedDeclarations) { failedHeritageDeclarations.add(node); }
  }
  const auto isFailedHeritage = [&](ast::NodeId node) {
    for (const auto failed : failedHeritageDeclarations) {
      if (failed == node) { return true; }
    }
    return false;
  };
  const auto isLocalDefinition =
      [&](const binder::MaterializedDefinitionInventoryEntry& definition) {
        return definition.record.module().encode().asPtr() == moduleKey.encode().asPtr();
      };
  struct BuiltSignature final {
    SemanticSignature signature;
    SignatureDefinitionRequirement requirement;
    zc::Array<uint8_t> definitionKey;
  };
  zc::Vector<BuiltSignature> built;
  const auto& tree = input.boundModule.tree();
  // RFC 0066 D281 conflict detection: one role may be occupied by at most one
  // declaration across the whole session. The session owns a shared registry
  // so the second occupant in another module is still a source-level
  // IntrinsicRoleConflict. Standalone callers get a builder-local table, which
  // preserves the per-module conflict contract.
  IntrinsicRoleRegistry localRoleRegistry;
  IntrinsicRoleRegistry& roleRegistry =
      input.intrinsicRoleRegistry != nullptr ? *input.intrinsicRoleRegistry : localRoleRegistry;
  // Module scope admits declarations, import/export/module items, and
  // `let`/`const` binding statements, all of which have a producer. An
  // executable statement kind (an assignment, `if`/`while`/`return`, a bare
  // call, ...) has no constant-evaluation producer, so the body fact inventory
  // would register requirements nothing satisfies and report an internal
  // compiler error. Walk the module's top-level items and refuse any executable
  // statement on the source rail.
  {
    const ast::NodeId root = tree.root();
    if (tree.contains(root) && tree.node(root).kind == ast::SyntaxKind::SourceFile) {
      const auto& rootNode = tree.node(root);
      const ast::NodeList moduleStatements{
          rootNode.payload.words[ast::kSourceFileStatementsFirstWord],
          rootNode.payload.words[ast::kSourceFileStatementsSizeWord]};
      if (tree.contains(moduleStatements)) {
        for (const ast::NodeId item : tree.list(moduleStatements)) {
          if (!tree.contains(item) || tree.node(item).kind != ast::SyntaxKind::StatementListItem) {
            continue;
          }
          const ast::NodeId entry(tree.node(item).payload.words[ast::kStatementListItemItemWord]);
          // A module item is a declaration, an import/export/module node, or a
          // `let`/`const` binding statement; those all have a producer. An
          // executable statement kind (an assignment, `if`/`while`/`return`, a
          // bare call, ...) -- anything in the statement range other than a
          // binding `let` -- has none.
          if (!tree.contains(entry) || tree.node(entry).kind == ast::SyntaxKind::LetStmt ||
              !ast::isStatementKind(tree.node(entry).kind)) {
            continue;
          }
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::ModuleStatementSemanticsUnavailable,
                                     input.boundModule, root, entry);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, entry.value));
          }
          ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        }
      }
    }
  }
  struct BuiltSignatureCensusEntry final {
    SignatureDefinitionCensusEntry entry;
    zc::Array<uint8_t> key;
  };
  zc::Vector<BuiltSignatureCensusEntry> builtSignatureCensus;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (isLocalDefinition(definition) && isSignatureBearingDefinition(definition.record.kind()) &&
        !isImplOwnedAssociatedType(definition)) {
      builtSignatureCensus.add(BuiltSignatureCensusEntry{
          SignatureDefinitionCensusEntry{definition.definition, definition.record.kind()},
          definition.key.encode()});
    }
  }
  for (size_t index = 1; index < builtSignatureCensus.size(); ++index) {
    auto current = zc::mv(builtSignatureCensus[index]);
    size_t insertion = index;
    while (insertion > 0 &&
           lessBytes(current.key.asPtr(), builtSignatureCensus[insertion - 1].key.asPtr())) {
      builtSignatureCensus[insertion] = zc::mv(builtSignatureCensus[insertion - 1]);
      --insertion;
    }
    builtSignatureCensus[insertion] = zc::mv(current);
  }
  zc::Vector<SignatureDefinitionCensusEntry> sourceSignatureCensus(builtSignatureCensus.size());
  for (auto& value : builtSignatureCensus) { sourceSignatureCensus.add(zc::mv(value.entry)); }
  const auto definitionInventory = binder::DefinitionInventory::collect(tree);

  struct BuiltImplCensusEntry final {
    ImplAuthorityCensusEntry entry;
    zc::Array<uint8_t> key;
  };
  zc::Vector<BuiltImplCensusEntry> builtImplCensus;
  for (const auto& authority : input.boundModule.definitions().implAuthorities()) {
    zc::Maybe<ImplAuthorityKind> expectedKind;
    for (const auto& occurrence : input.boundModule.definitions().impls()) {
      if (occurrence.authority != authority.implementation) continue;
      if (!tree.contains(occurrence.node)) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, occurrence.node.value));
      }
      const auto syntaxKind = tree.node(occurrence.node).kind;
      zc::Maybe<ImplAuthorityKind> occurrenceKind;
      if (syntaxKind == ast::SyntaxKind::StandaloneImplDecl) {
        occurrenceKind = ImplAuthorityKind::Behavior;
      } else if (syntaxKind == ast::SyntaxKind::MarkerImpl) {
        occurrenceKind = ImplAuthorityKind::Marker;
      } else {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, occurrence.node.value));
      }
      ZC_IF_SOME(value, occurrenceKind) {
        if (expectedKind != zc::none) {
          ZC_IF_SOME(expected, expectedKind) {
            if (expected != value) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                  occurrence.node.value));
            }
          }
        } else {
          expectedKind = value;
        }
      }
    }
    if (expectedKind == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, 0));
    }
    ZC_IF_SOME(kind, expectedKind) {
      builtImplCensus.add(BuiltImplCensusEntry{
          ImplAuthorityCensusEntry{authority.implementation, kind}, authority.key.encode()});
    }
  }
  for (size_t index = 1; index < builtImplCensus.size(); ++index) {
    auto current = zc::mv(builtImplCensus[index]);
    size_t insertion = index;
    while (insertion > 0 &&
           lessBytes(current.key.asPtr(), builtImplCensus[insertion - 1].key.asPtr())) {
      builtImplCensus[insertion] = zc::mv(builtImplCensus[insertion - 1]);
      --insertion;
    }
    builtImplCensus[insertion] = zc::mv(current);
  }
  zc::Vector<ImplAuthorityCensusEntry> sourceImplCensus(builtImplCensus.size());
  for (auto& value : builtImplCensus) { sourceImplCensus.add(zc::mv(value.entry)); }

  // One destructuring declarator introduces several leaf definitions. Report
  // the declaration once rather than once per leaf.
  zc::Vector<ast::NodeId> reportedDestructuringIntroducers;

  for (const auto& definition : input.boundModule.definitions().definitions()) {
    const auto definitionKind = definition.record.kind();
    if (!isLocalDefinition(definition) || !isSignatureBearingDefinition(definitionKind)) {
      continue;
    }
    auto fact = findDefinitionFact(input.boundModule.bindings(), definition.definition);
    if (fact == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          definition.node.value));
    }
    ZC_IF_SOME(bound, fact) {
      auto scope = signatureScope(input.boundModule, input.boundModule.bindings(), bound, module,
                                  input.identities);
      if (scope == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      if (definitionKind == identity::DefinitionKind::Constant ||
          definitionKind == identity::DefinitionKind::Static) {
        // An extern-block variable is grammar the parser and binder accept, but
        // the FFI surface (RFC 0006) is not implemented yet. Drain the foreign
        // declaration itself as ZOM4127 instead of applying the module-binding
        // declarator contract and reaching an invariant.
        if (tree.contains(definition.node) &&
            tree.node(definition.node).kind == ast::SyntaxKind::ExternVarDecl) {
          auto failure = signatureSourceFailure(
              SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable, input.boundModule,
              definition.node, definition.node);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                definition.node.value));
          }
          ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
          continue;
        }
        auto definitionSite = definition.site.clone();
        if (!definitionSite.value().is<binder::PatternBindingSite>()) {
          bool found = false;
          for (const auto& candidate : definitionInventory.definitions()) {
            if (candidate.node != definition.node || candidate.kind != definitionKind) { continue; }
            if (found) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                  definition.node.value));
            }
            definitionSite = candidate.site.clone();
            found = true;
          }
        }
        const auto& site = definitionSite.value();
        if (!site.is<binder::PatternBindingSite>()) {
          // A module-scope `let`/`mut`/`const` always publishes a pattern site
          // (binder `visitLet` collects its declarator pattern). A declaration
          // site therefore names a member-scoped `const`, which is grammar the
          // parser and binder accept but which has no compile-time constant
          // producer at the signature stage. Drain the declaration itself as
          // ZOM4134 rather than applying the module-binding declarator contract
          // and reaching an invariant.
          if (tree.contains(definition.node) &&
              tree.node(definition.node).kind == ast::SyntaxKind::ClassConstDecl) {
            auto failure = signatureSourceFailure(
                SignatureSourceDiagnostic::MemberConstantSemanticsUnavailable, input.boundModule,
                definition.node, definition.node);
            if (failure == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                  module, definition.node.value));
            }
            ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
            continue;
          }
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        const auto& patternSite = site.get<binder::PatternBindingSite>();
        if (!tree.contains(patternSite.introducer) ||
            tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator ||
            !tree.contains(definition.node)) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        if (patternSite.patternPath.size() != 0 ||
            tree.node(definition.node).kind != ast::SyntaxKind::IdentifierPattern) {
          // A destructuring binding (`let [a, b] = ...`, `let x @ (a, b) = ...`)
          // carries a non-empty pattern path and a non-identifier leaf. The
          // lowering has no producer for it yet, so drain the declaration as
          // ZOM4135 instead of reporting an invariant violation. Every leaf of
          // one pattern is a separate definition, so report the declaration
          // once and anchor it at the declarator.
          bool alreadyReported = false;
          for (const auto reported : reportedDestructuringIntroducers) {
            if (reported == patternSite.introducer) {
              alreadyReported = true;
              break;
            }
          }
          if (!alreadyReported) {
            reportedDestructuringIntroducers.add(patternSite.introducer);
            auto failure = signatureSourceFailure(
                SignatureSourceDiagnostic::DestructuringBindingSemanticsUnavailable,
                input.boundModule, patternSite.introducer, patternSite.introducer);
            if (failure == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                  module, patternSite.introducer.value));
            }
            ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
          }
          continue;
        }
        auto declarationKind = declarationKindForDeclarator(tree, patternSite.introducer);
        if (declarationKind == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              patternSite.introducer.value));
        }
        ast::BindingDeclarationKind bindingKind = ast::BindingDeclarationKind::Let;
        ZC_IF_SOME(value, declarationKind) { bindingKind = value; }
        if ((definitionKind == identity::DefinitionKind::Constant) !=
            (bindingKind == ast::BindingDeclarationKind::Const)) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              patternSite.introducer.value));
        }

        const auto& declarator = tree.node(patternSite.introducer);
        const ast::NodeId annotation(declarator.payload.words[ast::kVariableDeclaratorTyWord]);
        const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
        zc::Maybe<identity::SemanticTypeId> valueType;
        zc::Maybe<CanonicalConstValue> constantValue;
        if (tree.contains(annotation)) {
          zc::Vector<identity::GenericParameterId> noGenerics;
          SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                        noGenerics.asPtr(), sourceFailures);
          auto builtType = typeBuilder.build(annotation);
          if (builtType == zc::none) {
            if (!sourceFailures.empty()) { continue; }
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                annotation.value));
          }
          ZC_IF_SOME(value, builtType) { valueType = value.type; }
        }
        // A module-scope `let`/`mut` binding with no initializer is refused on
        // the source rail, after the annotation has been analyzed so an
        // ill-formed annotation type still reports the diagnostic it owns. The
        // binding may legally omit the initializer only under the
        // definite-assignment rule, which is specified but not implemented, so
        // refusing it here keeps an unimplemented HIR shape from surfacing as a
        // compiler invariant. A `const` without an initializer is already
        // rejected by the parser.
        if (!tree.contains(initializer)) {
          if (definitionKind != identity::DefinitionKind::Static) {
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                patternSite.introducer.value));
          }
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::ModuleBindingInitializerRequired,
                                     input.boundModule, definition.node, patternSite.introducer);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                patternSite.introducer.value));
          }
          ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
          continue;
        }
        if (tree.contains(initializer)) {
          auto key = checkedNodeKey(input.boundModule, initializer);
          if (key == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                initializer.value));
          }
          ZC_IF_SOME(checkedNode, key) {
            // Classify a module-scope initializer the signature stage cannot
            // evaluate. It obeys the same expression contract as a function
            // body, so a binary of two scalar literals follows the body's type
            // rule first:
            //   - an operator with no admitted semantic contract (the logical
            //     `&&` / `||`, strict identity, `??`) reports ZOM4103;
            //   - operands the operator is not defined for (different types, or
            //     a type the operator rejects, such as `bool + bool` or
            //     `bool < bool`) report ZOM4028/ZOM4029;
            //   - a well-typed form with no constant-folding producer, or any
            //     other expression shape the checker has no contract for, falls
            //     through to ZOM4104.
            const auto& initializerSyntax = tree.node(initializer);
            zc::Maybe<SignatureSourceDiagnostic> initializerDiagnostic;
            zc::Vector<SignatureSourceArgument> initializerArguments;
            auto diagnosticNode = initializer;
            if (initializerSyntax.kind == ast::SyntaxKind::BinaryExpr) {
              const ast::NodeId binLeft(initializerSyntax.payload.words[ast::kBinaryExprLhsWord]);
              const ast::NodeId binRight(initializerSyntax.payload.words[ast::kBinaryExprRhsWord]);
              auto leftKind =
                  tree.contains(binLeft)
                      ? scalar_literal::scalarLiteralPrimitiveKind(tree.node(binLeft).kind)
                      : zc::none;
              auto rightKind =
                  tree.contains(binRight)
                      ? scalar_literal::scalarLiteralPrimitiveKind(tree.node(binRight).kind)
                      : zc::none;
              if (leftKind != zc::none && rightKind != zc::none) {
                const auto binaryOperator = static_cast<ast::BinaryOperatorKind>(
                    initializerSyntax.payload.words[ast::kBinaryExprOpWord]);
                ZC_IF_SOME(operatorKind, checker::OperatorKind::fromBinary(binaryOperator)) {
                  if (operatorKind.variant().is<checker::PrimitiveOperation>()) {
                    const auto operation =
                        operatorKind.variant().get<checker::PrimitiveOperation>();
                    const bool isComparison = operation == PrimitiveOperation::Eq ||
                                              operation == PrimitiveOperation::Ne ||
                                              operation == PrimitiveOperation::Lt ||
                                              operation == PrimitiveOperation::Le ||
                                              operation == PrimitiveOperation::Gt ||
                                              operation == PrimitiveOperation::Ge;
                    // Every comparison and arithmetic/bitwise/shift operator is
                    // admitted for integers, while the logical, strict-identity,
                    // and null-coalescing operators admit no primitive type, so
                    // this is the precise "has a scalar type rule" test.
                    const bool hasScalarTypeRule =
                        primitiveBinaryOperationAdmits(operation, PrimitiveKind::I32);
                    const PrimitiveKind leftValue = ZC_ASSERT_NONNULL(leftKind);
                    const PrimitiveKind rightValue = ZC_ASSERT_NONNULL(rightKind);
                    if (!isComparison && !hasScalarTypeRule) {
                      // `&&`, `||`, `===`, `!==`, `??` are specified syntax the
                      // checker has no semantic contract for yet.
                      initializerDiagnostic =
                          SignatureSourceDiagnostic::BinaryOperatorSemanticsUnavailable;
                      initializerArguments.add(
                          SignatureSourceArgument(SignatureOperatorDisplayArg{operation}));
                    } else {
                      const bool illTyped = leftValue != rightValue ||
                                            !primitiveBinaryOperationAdmits(operation, leftValue);
                      if (illTyped) {
                        initializerDiagnostic =
                            isComparison ? SignatureSourceDiagnostic::InvalidComparisonOperands
                                         : SignatureSourceDiagnostic::InvalidBinaryOperands;
                        initializerArguments.add(
                            SignatureSourceArgument(SignatureOperatorDisplayArg{operation}));
                        initializerArguments.add(
                            SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{leftValue}));
                        initializerArguments.add(
                            SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{rightValue}));
                      }
                    }
                  }
                }
              }
            } else if (initializerSyntax.kind == ast::SyntaxKind::ArrayLiteral &&
                       valueType == zc::none) {
              const ast::NodeList elements{
                  initializerSyntax.payload.words[ast::kArrayLiteralElemsFirstWord],
                  initializerSyntax.payload.words[ast::kArrayLiteralElemsSizeWord]};
              if (tree.contains(elements)) {
                zc::Maybe<identity::SemanticTypeId> firstType;
                zc::Vector<ast::SyntaxKind> seenKinds;
                for (const auto element : tree.list(elements)) {
                  if (!tree.contains(element)) break;
                  const auto kind = tree.node(element).kind;
                  if (!scalar_literal::isEmittableScalarLiteral(kind) ||
                      kind == ast::SyntaxKind::NullLiteral) {
                    break;
                  }
                  bool seen = false;
                  for (const auto previous : seenKinds) {
                    if (previous == kind) seen = true;
                  }
                  if (seen) continue;
                  seenKinds.add(kind);
                  auto elementKey = checkedNodeKey(input.boundModule, element);
                  if (elementKey == zc::none) break;
                  auto emitted =
                      scalar_literal::FactEmitter::emit(scalar_literal::FactEmissionInput{
                          context, module, tree, element, ZC_ASSERT_NONNULL(elementKey),
                          input.boundModule.parsedModule().source(), input.identities,
                          input.semanticTypes, zc::none});
                  if (!emitted.is<scalar_literal::EmittedFacts>()) break;
                  const auto elementType =
                      emitted.get<scalar_literal::EmittedFacts>().nodeType.value;
                  if (firstType != zc::none && ZC_ASSERT_NONNULL(firstType) != elementType) {
                    initializerDiagnostic = SignatureSourceDiagnostic::ArrayElementTypeMismatch;
                    initializerArguments.add(SignatureSourceArgument(
                        SignatureTypeDisplayArg{ZC_ASSERT_NONNULL(firstType)}));
                    initializerArguments.add(
                        SignatureSourceArgument(SignatureTypeDisplayArg{elementType}));
                    diagnosticNode = element;
                    break;
                  }
                  firstType = elementType;
                }
              }
            }
            if (initializerDiagnostic == zc::none &&
                !scalar_literal::isEmittableScalarLiteral(initializerSyntax.kind)) {
              initializerDiagnostic =
                  SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable;
            }
            ZC_IF_SOME(diagnostic, initializerDiagnostic) {
              auto failure = signatureSourceFailure(diagnostic, input.boundModule, definition.node,
                                                    diagnosticNode);
              if (failure == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                    module, initializer.value));
              }
              ZC_IF_SOME(value, failure) {
                for (auto& argument : initializerArguments) {
                  value.arguments.add(zc::mv(argument));
                }
                sourceFailures.add(zc::mv(value));
              }
              continue;
            }
            auto emitted = scalar_literal::FactEmitter::emit(scalar_literal::FactEmissionInput{
                context, module, tree, initializer, checkedNode,
                input.boundModule.parsedModule().source(), input.identities, input.semanticTypes,
                valueType});
            if (emitted.is<checked::CheckedFactsInvariantRejected>()) {
              auto rejected = zc::mv(emitted).get<checked::CheckedFactsInvariantRejected>();
              return SignatureFactsInvariantRejected{zc::mv(rejected.failures)};
            }
            if (emitted.is<checked::CheckedFactsSourceRejected>()) {
              const auto& rejected = emitted.get<checked::CheckedFactsSourceRejected>();
              if (rejected.failures.size() != 1 ||
                  !(rejected.failures[0].diagnostic ==
                    checked::CheckerErrorId::BodyLiteralOutOfRange()) ||
                  rejected.failures[0].arguments.size() != 2 ||
                  !rejected.failures[0].arguments[0].variant().is<checked::LiteralDisplayArg>() ||
                  !rejected.failures[0]
                       .arguments[1]
                       .variant()
                       .is<checked::PrimitiveTypeDisplayArg>()) {
                return buildReject(
                    checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
              }
              zc::Vector<SignatureSourceArgument> arguments;
              arguments.add(SignatureSourceArgument(
                  SignatureLiteralDisplayArg{rejected.failures[0]
                                                 .arguments[0]
                                                 .variant()
                                                 .get<checked::LiteralDisplayArg>()
                                                 .literal.clone()}));
              arguments.add(SignatureSourceArgument(
                  SignaturePrimitiveTypeDisplayArg{rejected.failures[0]
                                                       .arguments[1]
                                                       .variant()
                                                       .get<checked::PrimitiveTypeDisplayArg>()
                                                       .kind}));
              sourceFailures.add(SignatureSourceFailureRef{
                  SignatureSourceDiagnostic::BodyLiteralOutOfRange,
                  rejected.failures[0].primaryNode, rejected.failures[0].primarySpan.clone(),
                  zc::mv(arguments),
                  SignatureEmitterOrdinal{rejected.failures[0].emitterOrdinal.ownerSchemaPreorder,
                                          rejected.failures[0].emitterOrdinal.siteSchemaPreorder,
                                          rejected.failures[0].emitterOrdinal.itemOrdinal}});
              continue;
            } else {
              auto literal = zc::mv(emitted).get<scalar_literal::EmittedFacts>();
              if (valueType == zc::none) valueType = literal.nodeType.value;
              if (definitionKind == identity::DefinitionKind::Constant) {
                constantValue = literal.literal.value.literal.clone();
              }
            }
          }
        }
        if (valueType == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        const auto mutability = bindingKind == ast::BindingDeclarationKind::Mut
                                    ? Mutability::Mutable
                                    : Mutability::Const;
        zc::Maybe<ExternAbi> noAbi;
        ZC_IF_SOME(typeValue, valueType) {
          ZC_IF_SOME(signatureScopeValue, scope) {
            built.add(BuiltSignature{
                SemanticSignature{definition.definition, definitionKind,
                                  zc::mv(signatureScopeValue), zc::Vector<SignatureModifier>(),
                                  zc::Vector<NormalizedAttributeFact>(),
                                  SemanticSignaturePayload(ValueSignature{
                                      typeValue, mutability, tree.contains(initializer),
                                      zc::mv(constantValue), zc::mv(noAbi)}),
                                  bound.source.clone()},
                SignatureDefinitionRequirement{definition.definition, definitionKind,
                                               zc::Array<uint8_t>()},
                definition.key.encode()});
          }
        }
        continue;
      }
      // Type aliases resolve their target type through SourceTypeBuilder,
      // which handles every admitted type expression (predefined, named,
      // tuple, array, function, union/intersection, object, optional, dyn,
      // and reference/pointer types). A target that cannot be resolved to a
      // semantic type and produced no more specific diagnostic is reported
      // as ZOM4106 on the source failure rail rather than producing a
      // signature fact.
      if (definitionKind == identity::DefinitionKind::TypeAlias) {
        if (!tree.contains(definition.node) ||
            tree.node(definition.node).kind != ast::SyntaxKind::AliasDecl) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        const auto& aliasSyntax = tree.node(definition.node);
        const ast::NodeId target(aliasSyntax.payload.words[ast::kAliasDeclTargetWord]);
        if (!tree.contains(target)) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        // The parser does not parse generic parameters for type aliases yet,
        // so the alias carries no generic parameters to resolve.
        zc::Vector<identity::GenericParameterId> noGenerics;
        SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                      noGenerics.asPtr(), sourceFailures);
        auto builtType = typeBuilder.build(target);
        if (builtType == zc::none) {
          if (!sourceFailures.empty()) { continue; }
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::TypeAliasTargetUnsupported,
                                     input.boundModule, definition.node, definition.node);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                definition.node.value));
          }
          ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
          continue;
        }
        ZC_IF_SOME(value, builtType) {
          ZC_IF_SOME(signatureScopeValue, scope) {
            built.add(BuiltSignature{
                SemanticSignature{definition.definition, definitionKind,
                                  zc::mv(signatureScopeValue), zc::Vector<SignatureModifier>(),
                                  zc::Vector<NormalizedAttributeFact>(),
                                  SemanticSignaturePayload(TypeAliasSignature{
                                      zc::Vector<GenericParameterSignature>(), value.type}),
                                  bound.source.clone()},
                SignatureDefinitionRequirement{definition.definition, definitionKind,
                                               zc::Array<uint8_t>()},
                definition.key.encode()});
          }
        }
        continue;
      }
      // Associated type members (`type Item;`) nested in an interface are
      // enumerated by the enclosing interface signature and need no standalone
      // definition signature. An associated type assignment in a standalone
      // impl block (`type Item = T;`) is consumed by the impl-head build
      // below. Skip both; a free-standing associated type outside either
      // owner is rejected on the source rail.
      if (definitionKind == identity::DefinitionKind::AssociatedType) {
        // An associated type assignment in a standalone impl block is consumed
        // by that impl head (and excluded from the signature census); the
        // interface-declared associated type is itself a signature-bearing
        // member and gets an AssociatedTypeSignature here.
        auto ownedEntry =
            materializedDefinition(input.boundModule.definitions(), definition.definition);
        bool implOwned = false;
        ZC_IF_SOME(entry, ownedEntry) { implOwned = isImplOwnedAssociatedType(entry); }
        if (implOwned) { continue; }
        if (!tree.contains(definition.node) ||
            tree.node(definition.node).kind != ast::SyntaxKind::AssociatedTypeDecl) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        const auto& associatedSyntax = tree.node(definition.node);
        auto associatedGenerics = buildSourceGenericParameters(input, definition.definition);
        bool associatedGenericsRejected = false;
        auto associatedGenericValues =
            takeListBuildValue(associatedGenerics, sourceFailures, associatedGenericsRejected);
        if (associatedGenericValues == zc::none) {
          if (associatedGenericsRejected) { continue; }
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        zc::Vector<identity::GenericParameterId> associatedGenericIds =
            zc::mv(ZC_ASSERT_NONNULL(associatedGenericValues).identities);
        zc::Vector<GenericParameterSignature> associatedGenericParameters =
            zc::mv(ZC_ASSERT_NONNULL(associatedGenericValues).signatures);
        SourceTypeBuilder associatedTypeBuilder(input.boundModule, input.identities,
                                                input.semanticTypes, associatedGenericIds.asPtr(),
                                                sourceFailures);
        zc::Vector<InterfaceInstantiation> associatedBounds;
        zc::Vector<identity::DefId> associatedMarkerBounds;
        const ast::NodeId associatedBoundList(
            associatedSyntax.payload.words[ast::kAssociatedTypeDeclBoundsIdWord]);
        if (tree.contains(associatedBoundList)) {
          if (tree.node(associatedBoundList).kind != ast::SyntaxKind::AssociatedTypeBoundList) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                associatedBoundList.value));
          }
          const ast::NodeList associatedBoundNodes{
              tree.node(associatedBoundList)
                  .payload.words[ast::kAssociatedTypeBoundListBoundsFirstWord],
              tree.node(associatedBoundList)
                  .payload.words[ast::kAssociatedTypeBoundListBoundsSizeWord]};
          if (!tree.contains(associatedBoundNodes)) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                associatedBoundList.value));
          }
          for (const auto boundNode : tree.list(associatedBoundNodes)) {
            if (!tree.contains(boundNode)) {
              auto failure =
                  signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
                                         input.boundModule, definition.node, boundNode);
              if (failure == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                    module, boundNode.value));
              }
              sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
              continue;
            }
            if (tree.node(boundNode).kind == ast::SyntaxKind::DynTypeExpr) {
              auto failure =
                  signatureSourceFailure(SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
                                         input.boundModule, definition.node, boundNode);
              if (failure == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                    module, boundNode.value));
              }
              sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
              continue;
            }
            if (tree.node(boundNode).kind != ast::SyntaxKind::NamedTypeExpr) {
              auto failure =
                  signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
                                         input.boundModule, definition.node, boundNode);
              if (failure == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                    module, boundNode.value));
              }
              sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
              continue;
            }
            auto resolvedBound =
                resolveHeritageParent(tree, input.boundModule.bindings(), boundNode);
            if (resolvedBound == zc::none) {
              auto failure =
                  signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
                                         input.boundModule, definition.node, boundNode);
              if (failure == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                    module, boundNode.value));
              }
              sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
              continue;
            }
            auto canonicalBound =
                authorityDefinitionId(input.boundModule.definitions(), input.identities,
                                      ZC_ASSERT_NONNULL(resolvedBound));
            if (canonicalBound == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  boundNode.value));
            }
            auto boundRecord = input.identities.definition(ZC_ASSERT_NONNULL(canonicalBound));
            if (boundRecord == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  boundNode.value));
            }
            if (ZC_ASSERT_NONNULL(boundRecord).record().kind() !=
                identity::DefinitionKind::Interface) {
              auto failure =
                  signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotInterface,
                                         input.boundModule, definition.node, boundNode);
              if (failure == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                    module, boundNode.value));
              }
              ZC_IF_SOME(value, failure) {
                value.arguments.add(SignatureSourceArgument(
                    SignatureDefinitionDisplayArg{ZC_ASSERT_NONNULL(canonicalBound)}));
                sourceFailures.add(zc::mv(value));
              }
              continue;
            }
            auto boundInterface = associatedTypeBuilder.buildInterface(boundNode);
            if (boundInterface == zc::none) {
              if (!sourceFailures.empty()) { continue; }
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  boundNode.value));
            }
            ZC_IF_SOME(value, boundInterface) {
              auto shape = input.markerShapes.shape(value.interface);
              if (shape == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                                    module, boundNode.value));
              }
              ZC_IF_SOME(kind, shape) {
                const auto recordDuplicateBound = [&]() {
                  auto failure =
                      signatureSourceFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound,
                                             input.boundModule, definition.node, boundNode);
                  if (failure != zc::none) {
                    ZC_IF_SOME(duplicate, failure) {
                      duplicate.arguments.add(
                          SignatureSourceArgument(SignatureDefinitionDisplayArg{value.interface}));
                      sourceFailures.add(zc::mv(duplicate));
                    }
                  }
                };
                if (kind == InterfaceMarkerShape::ClosedMarker) {
                  bool duplicateMarker = false;
                  for (const auto existing : associatedMarkerBounds) {
                    if (existing == value.interface) {
                      duplicateMarker = true;
                      break;
                    }
                  }
                  if (duplicateMarker) {
                    recordDuplicateBound();
                    continue;
                  }
                  associatedMarkerBounds.add(value.interface);
                } else if (kind == InterfaceMarkerShape::Behavior) {
                  bool duplicateBound = false;
                  for (const auto& existing : associatedBounds) {
                    if (existing.interface == value.interface) {
                      duplicateBound = true;
                      break;
                    }
                  }
                  if (duplicateBound) {
                    recordDuplicateBound();
                    continue;
                  }
                  associatedBounds.add(zc::mv(value));
                } else {
                  return buildReject(
                      checkerInvariant(CheckerInvariantKind::InvalidFact, module, boundNode.value));
                }
              }
            }
          }
        }
        if (!sourceFailures.empty()) { continue; }
        zc::Maybe<identity::SemanticTypeId> associatedDefault;
        const ast::NodeId associatedDefaultNode(
            associatedSyntax.payload.words[ast::kAssociatedTypeDeclDefaultTyWord]);
        if (tree.contains(associatedDefaultNode)) {
          auto builtDefault = associatedTypeBuilder.build(associatedDefaultNode);
          if (builtDefault == zc::none) {
            if (!sourceFailures.empty()) { continue; }
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                associatedDefaultNode.value));
          }
          ZC_IF_SOME(value, builtDefault) { associatedDefault = value.type; }
        }
        // Canonical signature encoding requires bounds and marker bounds in
        // ascending canonical order with no duplicates, matching the ordering
        // enforced for interface heritage parents and generic parameters.
        struct SortedAssociatedBound final {
          InterfaceInstantiation instantiation;
          zc::Array<uint8_t> record;
        };
        zc::Vector<SortedAssociatedBound> sortedBounds(associatedBounds.size());
        for (auto& bound : associatedBounds) {
          auto record = SignatureFactsCanonicalCodec::encodeInterfaceInstantiation(
              bound, module, input.identities, input.semanticTypes);
          if (record == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                                module, definition.node.value));
          }
          sortedBounds.add(SortedAssociatedBound{zc::mv(bound), zc::mv(ZC_ASSERT_NONNULL(record))});
        }
        for (size_t index = 1; index < sortedBounds.size(); ++index) {
          auto current = zc::mv(sortedBounds[index]);
          size_t insertion = index;
          while (insertion > 0 &&
                 lessBytes(current.record.asPtr(), sortedBounds[insertion - 1].record.asPtr())) {
            sortedBounds[insertion] = zc::mv(sortedBounds[insertion - 1]);
            --insertion;
          }
          sortedBounds[insertion] = zc::mv(current);
        }
        for (size_t index = 1; index < sortedBounds.size(); ++index) {
          if (sameBytes(sortedBounds[index - 1].record.asPtr(),
                        sortedBounds[index].record.asPtr())) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
          }
        }
        associatedBounds = zc::Vector<InterfaceInstantiation>(sortedBounds.size());
        for (auto& bound : sortedBounds) { associatedBounds.add(zc::mv(bound.instantiation)); }
        struct SortedAssociatedMarker final {
          identity::DefId marker;
          zc::Array<uint8_t> key;
        };
        zc::Vector<SortedAssociatedMarker> sortedMarkers(associatedMarkerBounds.size());
        for (const auto marker : associatedMarkerBounds) {
          ZC_IF_SOME(entry, input.identities.definition(marker)) {
            identity::CanonicalEncoder encoder;
            entry.key().encode(encoder);
            sortedMarkers.add(SortedAssociatedMarker{marker, encoder.finish()});
          } else {
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                definition.node.value));
          }
        }
        for (size_t index = 1; index < sortedMarkers.size(); ++index) {
          auto current = zc::mv(sortedMarkers[index]);
          size_t insertion = index;
          while (insertion > 0 &&
                 lessBytes(current.key.asPtr(), sortedMarkers[insertion - 1].key.asPtr())) {
            sortedMarkers[insertion] = zc::mv(sortedMarkers[insertion - 1]);
            --insertion;
          }
          sortedMarkers[insertion] = zc::mv(current);
        }
        for (size_t index = 1; index < sortedMarkers.size(); ++index) {
          if (sameBytes(sortedMarkers[index - 1].key.asPtr(), sortedMarkers[index].key.asPtr())) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
          }
        }
        associatedMarkerBounds = zc::Vector<identity::DefId>(sortedMarkers.size());
        for (const auto& marker : sortedMarkers) { associatedMarkerBounds.add(marker.marker); }
        ZC_IF_SOME(signatureScopeValue, scope) {
          built.add(BuiltSignature{
              SemanticSignature{definition.definition, definitionKind, zc::mv(signatureScopeValue),
                                zc::Vector<SignatureModifier>(),
                                zc::Vector<NormalizedAttributeFact>(),
                                SemanticSignaturePayload(AssociatedTypeSignature{
                                    zc::mv(associatedGenericParameters), zc::mv(associatedBounds),
                                    zc::mv(associatedMarkerBounds), zc::mv(associatedDefault)}),
                                bound.source.clone()},
              SignatureDefinitionRequirement{definition.definition, definitionKind,
                                             zc::Array<uint8_t>()},
              definition.key.encode()});
        }
        continue;
      }
      if (isNominalDefinition(definitionKind)) {
        if (!tree.contains(definition.node)) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        const auto& syntax = tree.node(definition.node);
        ast::NodeId baseNode;
        ast::NodeId contentsNode;
        ast::SyntaxKind contentsKind = ast::SyntaxKind::ClassMemberList;
        switch (definitionKind) {
          case identity::DefinitionKind::Class:
            if (syntax.kind != ast::SyntaxKind::ClassDecl) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                  definition.node.value));
            }
            baseNode = ast::NodeId(syntax.payload.words[ast::kClassDeclBaseTyWord]);
            contentsNode = ast::NodeId(syntax.payload.words[ast::kClassDeclMembersIdWord]);
            break;
          case identity::DefinitionKind::Struct:
            if (syntax.kind != ast::SyntaxKind::StructDecl) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                  definition.node.value));
            }
            contentsNode = ast::NodeId(syntax.payload.words[ast::kStructDeclMembersIdWord]);
            break;
          case identity::DefinitionKind::Enum:
            if (syntax.kind != ast::SyntaxKind::EnumDeclaration) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                  definition.node.value));
            }
            contentsNode = ast::NodeId(syntax.payload.words[ast::kEnumDeclarationVariantsIdWord]);
            contentsKind = ast::SyntaxKind::EnumVariantList;
            break;
          case identity::DefinitionKind::Error:
            if (syntax.kind != ast::SyntaxKind::ErrorDecl) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                  definition.node.value));
            }
            contentsNode = ast::NodeId(syntax.payload.words[ast::kErrorDeclMembersIdWord]);
            break;
          default:
            ZC_UNREACHABLE
        }

        auto builtGenerics = buildSourceGenericParameters(input, definition.definition);
        bool listRejected = false;
        auto builtGenericValues = takeListBuildValue(builtGenerics, sourceFailures, listRejected);
        if (builtGenericValues == zc::none) {
          if (listRejected) { continue; }
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        zc::Vector<identity::GenericParameterId> genericParameterIds =
            zc::mv(ZC_ASSERT_NONNULL(builtGenericValues).identities);
        zc::Vector<GenericParameterSignature> genericParameters =
            zc::mv(ZC_ASSERT_NONNULL(builtGenericValues).signatures);
        SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                      genericParameterIds.asPtr(), sourceFailures);
        zc::Maybe<identity::SemanticTypeId> base;
        if (tree.contains(baseNode)) {
          auto builtBase = typeBuilder.build(baseNode);
          if (builtBase == zc::none) {
            if (!sourceFailures.empty()) { continue; }
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                baseNode.value));
          }
          ZC_IF_SOME(value, builtBase) { base = value.type; }
        }

        if (!tree.contains(contentsNode) || tree.node(contentsNode).kind != contentsKind) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, contentsNode.value));
        }
        const auto& contents = tree.node(contentsNode);
        ast::NodeList contentNodes;
        if (contentsKind == ast::SyntaxKind::EnumVariantList) {
          contentNodes =
              ast::NodeList{contents.payload.words[ast::kEnumVariantListVariantsFirstWord],
                            contents.payload.words[ast::kEnumVariantListVariantsSizeWord]};
        } else {
          contentNodes =
              ast::NodeList{contents.payload.words[ast::kClassMemberListMembersFirstWord],
                            contents.payload.words[ast::kClassMemberListMembersSizeWord]};
        }
        if (!tree.contains(contentNodes)) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, contentsNode.value));
        }
        zc::Vector<identity::DefId> fields;
        zc::Vector<identity::DefId> variants;
        zc::Vector<identity::DefId> members;
        for (const auto contentNode : tree.list(contentNodes)) {
          auto memberDefinition = input.boundModule.definitions().definitionAt(contentNode);
          if (memberDefinition == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                contentNode.value));
          }
          ZC_IF_SOME(value, memberDefinition) {
            auto member = materializedDefinition(input.boundModule.definitions(), value);
            if (member == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  contentNode.value));
            }
            ZC_IF_SOME(entry, member) {
              if (entry.record.kind() == identity::DefinitionKind::Field) {
                fields.add(value);
              } else if (entry.record.kind() == identity::DefinitionKind::EnumVariant) {
                variants.add(value);
              } else {
                members.add(value);
              }
            }
          }
        }
        // Capture the stored fields in source declaration order before the
        // canonical digest sort below reorders `fields`. This is a permutation of
        // `fields` carried as non-canonical metadata (the encoder never reads it).
        zc::Vector<identity::DefId> declaredFields =
            clonePlainVector<identity::DefId>(fields.asPtr());
        if (!sortUniqueDefinitionIds(fields, input.boundModule.definitions()) ||
            !sortUniqueDefinitionIds(variants, input.boundModule.definitions()) ||
            !sortUniqueDefinitionIds(members, input.boundModule.definitions())) {
          return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module,
                                              definition.node.value));
        }
        ZC_IF_SOME(signatureScopeValue, scope) {
          built.add(BuiltSignature{
              SemanticSignature{
                  definition.definition, definitionKind, zc::mv(signatureScopeValue),
                  zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
                  SemanticSignaturePayload(NominalSignature{
                      zc::mv(genericParameters), zc::mv(base), zc::Vector<InterfaceInstantiation>(),
                      zc::mv(fields), zc::mv(declaredFields), zc::mv(variants), zc::mv(members)}),
                  bound.source.clone()},
              SignatureDefinitionRequirement{definition.definition, definitionKind,
                                             zc::Array<uint8_t>()},
              definition.key.encode()});
        }
        continue;
      }
      if (definitionKind == identity::DefinitionKind::Field) {
        auto owner =
            enclosingDefinitionOwner(definition, input.boundModule.definitions(), input.identities);
        if (!tree.contains(definition.node) ||
            tree.node(definition.node).kind != ast::SyntaxKind::FieldDecl || owner == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        const auto& syntax = tree.node(definition.node);
        identity::DefId ownerDefinition;
        ZC_IF_SOME(value, owner) { ownerDefinition = value; }
        auto ownerGenerics = buildSourceGenericParameters(input, ownerDefinition);
        bool ownerGenericsRejected = false;
        auto ownerGenericValues =
            takeListBuildValue(ownerGenerics, sourceFailures, ownerGenericsRejected);
        if (ownerGenericValues == zc::none) {
          if (ownerGenericsRejected) { continue; }
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        zc::Vector<identity::GenericParameterId> genericParameterIds =
            zc::mv(ZC_ASSERT_NONNULL(ownerGenericValues).identities);
        zc::Maybe<identity::SemanticTypeId> fieldTaskHandleType;
        if (input.intrinsicRoleRegistry != nullptr) {
          fieldTaskHandleType =
              input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
        }
        SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                      genericParameterIds.asPtr(), sourceFailures, zc::none,
                                      fieldTaskHandleType, input.importedSignatures);
        const ast::NodeId typeNode(syntax.payload.words[ast::kFieldDeclTyWord]);
        auto builtType = typeBuilder.build(typeNode);
        if (builtType == zc::none) {
          if (!sourceFailures.empty()) { continue; }
          return buildReject(
              checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, typeNode.value));
        }
        identity::SemanticTypeId fieldType;
        ZC_IF_SOME(value, builtType) { fieldType = value.type; }
        zc::Vector<SignatureModifier> modifiers;
        if (syntax.payload.words[ast::kFieldDeclIsStaticWord] != 0) {
          modifiers.add(SignatureModifier::Static);
        }
        zc::Maybe<CanonicalConstValue> noConstant;
        zc::Maybe<ExternAbi> noAbi;
        if (bound.memberVisibility == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        MemberVisibility visibility = MemberVisibility::Private;
        ZC_IF_SOME(value, bound.memberVisibility) {
          switch (value) {
            case binder::MemberVisibility::Public:
              visibility = MemberVisibility::Public;
              break;
            case binder::MemberVisibility::Protected:
              visibility = MemberVisibility::Protected;
              break;
            case binder::MemberVisibility::Private:
              visibility = MemberVisibility::Private;
              break;
          }
        }
        SignatureScope fieldScope(MemberSignatureScope{ownerDefinition, visibility});
        built.add(BuiltSignature{
            SemanticSignature{
                definition.definition, definitionKind, zc::mv(fieldScope), zc::mv(modifiers),
                zc::Vector<NormalizedAttributeFact>(),
                SemanticSignaturePayload(ValueSignature{
                    fieldType,
                    syntax.payload.words[ast::kFieldDeclIsMutWord] != 0 ? Mutability::Mutable
                                                                        : Mutability::Const,
                    tree.contains(ast::NodeId(syntax.payload.words[ast::kFieldDeclInitWord])),
                    zc::mv(noConstant), zc::mv(noAbi)}),
                bound.source.clone()},
            SignatureDefinitionRequirement{definition.definition, definitionKind,
                                           zc::Array<uint8_t>()},
            definition.key.encode()});
        continue;
      }
      if (definitionKind == identity::DefinitionKind::EnumVariant) {
        auto owner =
            enclosingDefinitionOwner(definition, input.boundModule.definitions(), input.identities);
        if (!tree.contains(definition.node) || owner == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        identity::DefId ownerDefinition;
        ZC_IF_SOME(value, owner) { ownerDefinition = value; }
        auto ownerGenerics = buildSourceGenericParameters(input, ownerDefinition);
        bool ownerGenericsRejected = false;
        auto ownerGenericValues =
            takeListBuildValue(ownerGenerics, sourceFailures, ownerGenericsRejected);
        if (ownerGenericValues == zc::none) {
          if (ownerGenericsRejected) { continue; }
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        zc::Vector<identity::GenericParameterId> genericParameterIds =
            zc::mv(ZC_ASSERT_NONNULL(ownerGenericValues).identities);
        SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                      genericParameterIds.asPtr(), sourceFailures);
        const auto& syntax = tree.node(definition.node);
        zc::Vector<identity::SemanticTypeId> payload;
        ast::NodeId discriminantNode;
        bool variantTypeRejected = false;
        if (syntax.kind == ast::SyntaxKind::UnitVariant) {
          discriminantNode = ast::NodeId(syntax.payload.words[ast::kUnitVariantDiscriminantWord]);
        } else if (syntax.kind == ast::SyntaxKind::TupleVariant) {
          const ast::NodeList typeNodes{syntax.payload.words[ast::kTupleVariantTysFirstWord],
                                        syntax.payload.words[ast::kTupleVariantTysSizeWord]};
          if (!tree.contains(typeNodes)) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
          }
          for (const auto typeNode : tree.list(typeNodes)) {
            auto builtType = typeBuilder.build(typeNode);
            if (builtType == zc::none) {
              if (!sourceFailures.empty()) {
                variantTypeRejected = true;
                break;
              }
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  typeNode.value));
            }
            ZC_IF_SOME(value, builtType) { payload.add(value.type); }
          }
          discriminantNode = ast::NodeId(syntax.payload.words[ast::kTupleVariantDiscriminantWord]);
        } else {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        if (variantTypeRejected) { continue; }
        zc::Maybe<CanonicalInteger> writtenDiscriminant;
        if (tree.contains(discriminantNode)) {
          // Only integer-literal discriminants (`A = 10`) are admitted; a
          // general const expression keeps the ZOM4128 drain until the enum
          // surface evaluates them.
          writtenDiscriminant = scalar_literal::integerLiteralNodeValue(tree, discriminantNode);
          if (writtenDiscriminant == zc::none) {
            auto failure = signatureSourceFailure(
                SignatureSourceDiagnostic::EnumDiscriminantSemanticsUnavailable, input.boundModule,
                definition.node, definition.node);
            if (failure == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                  module, definition.node.value));
            }
            ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
            continue;
          }
        }
        // The variant's resolved discriminant travels with the signature: a
        // written value where the source has one, otherwise its zero-based
        // source order. An importer cannot re-derive either, because the
        // canonical variant list is sorted by identity digest.
        auto sourceIndex = enumVariantSourceIndex(tree, input.boundModule.definitions(),
                                                  ownerDefinition, definition.definition);
        if (sourceIndex == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        EnumVariantDiscriminant resolvedDiscriminant = EnumVariantDiscriminant{
            canonicalIntegerForIndex(ZC_ASSERT_NONNULL(sourceIndex)), false};
        if (writtenDiscriminant != zc::none) {
          ZC_IF_SOME(value, writtenDiscriminant) {
            resolvedDiscriminant = EnumVariantDiscriminant{
                CanonicalInteger{value.sign, zc::heapArray<uint8_t>(value.magnitude.asPtr())},
                true};
          }
        }
        SignatureScope variantScope(EnclosedSignatureScope{ownerDefinition});
        built.add(
            BuiltSignature{SemanticSignature{definition.definition, definitionKind,
                                             zc::mv(variantScope), zc::Vector<SignatureModifier>(),
                                             zc::Vector<NormalizedAttributeFact>(),
                                             SemanticSignaturePayload(EnumVariantSignature{
                                                 zc::mv(payload), zc::mv(resolvedDiscriminant)}),
                                             bound.source.clone()},
                           SignatureDefinitionRequirement{definition.definition, definitionKind,
                                                          zc::Array<uint8_t>()},
                           definition.key.encode()});
        continue;
      }
      if (definitionKind == identity::DefinitionKind::Interface) {
        if (isFailedHeritage(definition.node)) {
          failedInterfaces.add(definition.definition);
          continue;
        }
        auto shape = input.markerShapes.shape(definition.definition);
        if (shape == zc::none || !tree.contains(definition.node)) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        const auto& syntax = tree.node(definition.node);
        if (syntax.kind != ast::SyntaxKind::InterfaceDecl) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        const ast::NodeId generics(syntax.payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
        InterfaceMarkerShape interfaceShape = InterfaceMarkerShape::Behavior;
        ZC_IF_SOME(value, shape) { interfaceShape = value; }
        if (interfaceShape == InterfaceMarkerShape::GenericMarkerShape) {
          if (!tree.contains(generics) ||
              tree.node(generics).kind != ast::SyntaxKind::GenericParams) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
          }
          const auto& genericSyntax = tree.node(generics);
          const ast::NodeList parameters{
              genericSyntax.payload.words[ast::kGenericParamsParamsFirstWord],
              genericSyntax.payload.words[ast::kGenericParamsParamsSizeWord]};
          if (!tree.contains(parameters) || parameters.empty()) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
          }
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::GenericMarkerInterfaceNotAllowed,
                                     input.boundModule, definition.node, tree.list(parameters)[0]);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
          }
          ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
          failedInterfaces.add(definition.definition);
          continue;
        }

        auto builtGenerics = buildSourceGenericParameters(input, definition.definition);
        bool builtGenericsRejected = false;
        auto builtGenericParams =
            takeListBuildValue(builtGenerics, sourceFailures, builtGenericsRejected);
        if (builtGenericParams == zc::none) {
          if (builtGenericsRejected) {
            failedInterfaces.add(definition.definition);
            continue;
          }
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              definition.node.value));
        }
        zc::Vector<identity::GenericParameterId> genericParameterIds =
            zc::mv(ZC_ASSERT_NONNULL(builtGenericParams).identities);
        zc::Vector<GenericParameterSignature> genericParameters =
            zc::mv(ZC_ASSERT_NONNULL(builtGenericParams).signatures);
        SourceTypeBuilder interfaceTypeBuilder(input.boundModule, input.identities,
                                               input.semanticTypes, genericParameterIds.asPtr(),
                                               sourceFailures, definition.definition);

        struct BuiltInterface final {
          InterfaceInstantiation interface;
          zc::Array<uint8_t> record;
        };
        zc::Vector<BuiltInterface> builtParents;
        bool parentRejected = false;
        const ast::NodeId parentsNode(syntax.payload.words[ast::kInterfaceDeclIfacesIdWord]);
        if (tree.contains(parentsNode)) {
          const auto& parentSyntax = tree.node(parentsNode);
          if (parentSyntax.kind != ast::SyntaxKind::ImplIfaceList) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, parentsNode.value));
          }
          const ast::NodeList parents{
              parentSyntax.payload.words[ast::kImplIfaceListIfacesFirstWord],
              parentSyntax.payload.words[ast::kImplIfaceListIfacesSizeWord]};
          if (!tree.contains(parents)) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, parentsNode.value));
          }
          for (const auto parent : tree.list(parents)) {
            auto parentInterface = interfaceTypeBuilder.buildInterface(parent);
            if (parentInterface == zc::none) {
              if (!sourceFailures.empty()) {
                failedInterfaces.add(definition.definition);
                parentRejected = true;
                break;
              }
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  parent.value));
            }
            ZC_IF_SOME(value, parentInterface) {
              auto record = SignatureFactsCanonicalCodec::encodeInterfaceInstantiation(
                  value, input.boundModule.module(), input.identities, input.semanticTypes);
              if (record == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                                    module, parent.value));
              }
              ZC_IF_SOME(bytes, record) {
                builtParents.add(BuiltInterface{zc::mv(value), zc::mv(bytes)});
              }
            }
          }
        }
        if (parentRejected) { continue; }
        for (size_t index = 1; index < builtParents.size(); ++index) {
          auto current = zc::mv(builtParents[index]);
          size_t insertion = index;
          while (insertion > 0 &&
                 lessBytes(current.record.asPtr(), builtParents[insertion - 1].record.asPtr())) {
            builtParents[insertion] = zc::mv(builtParents[insertion - 1]);
            --insertion;
          }
          builtParents[insertion] = zc::mv(current);
        }
        for (size_t index = 1; index < builtParents.size(); ++index) {
          if (sameBytes(builtParents[index - 1].record.asPtr(),
                        builtParents[index].record.asPtr())) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, parentsNode.value));
          }
        }
        zc::Vector<InterfaceInstantiation> parents(builtParents.size());
        for (auto& parent : builtParents) { parents.add(zc::mv(parent.interface)); }

        struct BuiltDefinitionRef final {
          identity::DefId definition;
          zc::Array<uint8_t> key;
        };
        zc::Vector<BuiltDefinitionRef> memberRefs;
        zc::Vector<BuiltDefinitionRef> associatedRefs;
        const ast::NodeId membersNode(syntax.payload.words[ast::kInterfaceDeclMembersIdWord]);
        if (tree.contains(membersNode)) {
          const auto& memberSyntax = tree.node(membersNode);
          if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, membersNode.value));
          }
          const ast::NodeList members{
              memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
              memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
          if (!tree.contains(members)) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, membersNode.value));
          }
          for (const auto member : tree.list(members)) {
            auto memberDefinition = input.boundModule.definitions().definitionAt(member);
            if (memberDefinition == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  member.value));
            }
            ZC_IF_SOME(value, memberDefinition) {
              auto entry = materializedDefinition(input.boundModule.definitions(), value);
              if (entry == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                                    module, member.value));
              }
              ZC_IF_SOME(definition, entry) {
                identity::CanonicalEncoder encoder;
                definition.key.encode(encoder);
                BuiltDefinitionRef reference{value, encoder.finish()};
                if (tree.contains(member) &&
                    tree.node(member).kind == ast::SyntaxKind::AssociatedTypeDecl) {
                  associatedRefs.add(zc::mv(reference));
                } else {
                  memberRefs.add(zc::mv(reference));
                }
              }
            }
          }
        }
        const auto sortDefinitionRefs = [](zc::Vector<BuiltDefinitionRef>& values) {
          for (size_t index = 1; index < values.size(); ++index) {
            auto current = zc::mv(values[index]);
            size_t insertion = index;
            while (insertion > 0 &&
                   lessBytes(current.key.asPtr(), values[insertion - 1].key.asPtr())) {
              values[insertion] = zc::mv(values[insertion - 1]);
              --insertion;
            }
            values[insertion] = zc::mv(current);
          }
        };
        sortDefinitionRefs(memberRefs);
        sortDefinitionRefs(associatedRefs);
        zc::Vector<identity::DefId> members(memberRefs.size());
        zc::Vector<identity::DefId> associatedTypes(associatedRefs.size());
        for (const auto& member : memberRefs) { members.add(member.definition); }
        for (const auto& associated : associatedRefs) {
          associatedTypes.add(associated.definition);
        }
        auto analyzedCauses = interfaceTypeBuilder.analyzeInterfaceObjectSafety(
            definition.node, genericParameterIds.asPtr());
        if (analyzedCauses == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
        }
        zc::Vector<ObjectSafetyCause> objectSafetyCauses;
        ZC_IF_SOME(causes, analyzedCauses) { objectSafetyCauses = zc::mv(causes); }
        ZC_IF_SOME(signatureScopeValue, scope) {
          built.add(BuiltSignature{
              SemanticSignature{
                  definition.definition, definitionKind, zc::mv(signatureScopeValue),
                  zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
                  SemanticSignaturePayload(InterfaceSignature{
                      zc::mv(genericParameters), zc::mv(parents), zc::mv(members),
                      zc::mv(associatedTypes), interfaceShape == InterfaceMarkerShape::ClosedMarker,
                      zc::mv(objectSafetyCauses)}),
                  bound.source.clone()},
              SignatureDefinitionRequirement{definition.definition, definitionKind,
                                             zc::Array<uint8_t>()},
              definition.key.encode()});
        }
        continue;
      }
      ast::NodeId parameters;
      ast::NodeId returnType;
      ast::NodeId raisesType;
      if (tree.node(definition.node).kind == ast::SyntaxKind::ExternDecl) {
        // An `extern "abi" { fn ... }` member is grammar the parser and binder
        // accept, but the FFI call ABI (RFC 0006) is not implemented yet. The
        // companion `variable` declaration binds as a Static and drains in the
        // Constant/Static branch above. Drain the foreign function itself as
        // ZOM4127 instead of a MissingRequiredFact invariant.
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable,
                                   input.boundModule, definition.node, definition.node);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              definition.node.value));
        }
        ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        continue;
      }
      if ((definitionKind != identity::DefinitionKind::Function &&
           definitionKind != identity::DefinitionKind::Method &&
           definitionKind != identity::DefinitionKind::Constructor &&
           definitionKind != identity::DefinitionKind::Destructor) ||
          !isCallableDeclaration(tree, definition.node, definitionKind, parameters, returnType,
                                 raisesType)) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      // A concrete method supplied by a standalone `impl` block ALWAYS publishes its
      // signature here, even when its body is outside the lowered surface. Coherence
      // (orphan/conflicting-impl detection) is a signature-level fact and must observe the
      // complete impl, including receiverless trait methods (`impl I for T { fn act() ... }`)
      // and receiver-bearing ones. An unsupported BODY is drained later (ZOM4099) by the
      // checker body / HIR stage; suppressing the signature here would hide those impls from
      // coherence.
      auto callableGenerics = buildSourceGenericParameters(input, definition.definition);
      bool callableGenericsRejected = false;
      auto callableGenericParams =
          takeListBuildValue(callableGenerics, sourceFailures, callableGenericsRejected);
      if (callableGenericParams == zc::none) {
        if (callableGenericsRejected) { continue; }
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      zc::Vector<identity::GenericParameterId> genericParameterIds =
          zc::mv(ZC_ASSERT_NONNULL(callableGenericParams).identities);
      zc::Vector<GenericParameterSignature> genericParameterSignatures =
          zc::mv(ZC_ASSERT_NONNULL(callableGenericParams).signatures);
      // RFC 0066 G1: a callable that is a member of a generic nominal sees the
      // owner's type parameters in its own signature types, the same visibility
      // the field and enum-variant paths already provide. The published
      // generic-parameter list stays method-only; owner parameters only extend
      // the local type-builder visibility set. Semantic type identity is
      // canonical, so a type that does not mention an owner parameter interns
      // to the same id and every pre-existing signature stays byte-identical.
      zc::Vector<identity::GenericParameterId> visibleGenericParameterIds;
      for (const auto& parameter : genericParameterIds) {
        visibleGenericParameterIds.add(parameter);
      }
      {
        auto owner =
            enclosingDefinitionOwner(definition, input.boundModule.definitions(), input.identities);
        if (owner != zc::none) {
          auto ownerRecord = input.identities.definition(ZC_ASSERT_NONNULL(owner));
          if (ownerRecord != zc::none) {
            const auto ownerKind = ZC_ASSERT_NONNULL(ownerRecord).record().kind();
            const bool ownerIsGenericNominal = ownerKind == identity::DefinitionKind::Class ||
                                               ownerKind == identity::DefinitionKind::Struct ||
                                               ownerKind == identity::DefinitionKind::Interface ||
                                               ownerKind == identity::DefinitionKind::Enum ||
                                               ownerKind == identity::DefinitionKind::Error;
            if (ownerIsGenericNominal) {
              auto ownerGenerics = buildSourceGenericParameters(input, ZC_ASSERT_NONNULL(owner));
              bool ownerGenericsRejected = false;
              auto ownerGenericValues =
                  takeListBuildValue(ownerGenerics, sourceFailures, ownerGenericsRejected);
              if (ownerGenericValues == zc::none) {
                if (ownerGenericsRejected) { continue; }
                return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                                    module, definition.node.value));
              }
              zc::Vector<identity::GenericParameterId> combined;
              for (const auto& parameter : ZC_ASSERT_NONNULL(ownerGenericValues).identities) {
                combined.add(parameter);
              }
              for (const auto& parameter : genericParameterIds) { combined.add(parameter); }
              visibleGenericParameterIds = zc::mv(combined);
            }
          }
        }
      }
      zc::ArrayPtr<const identity::GenericParameterId> visibleGenericParameters =
          visibleGenericParameterIds.asPtr();
      // An interface method may mention contextual `Self`; thread the owning
      // interface into the source type builder so bare `Self` resolves.
      zc::Maybe<identity::DefId> contextualInterface;
      if (definitionKind == identity::DefinitionKind::Method) {
        auto ownerEntry =
            materializedDefinition(input.boundModule.definitions(), definition.definition);
        if (ownerEntry != zc::none) {
          auto owner = enclosingDefinitionOwner(ZC_ASSERT_NONNULL(ownerEntry),
                                                input.boundModule.definitions(), input.identities);
          if (owner != zc::none) {
            auto ownerRecord = input.identities.definition(ZC_ASSERT_NONNULL(owner));
            if (ownerRecord != zc::none && ZC_ASSERT_NONNULL(ownerRecord).record().kind() ==
                                               identity::DefinitionKind::Interface) {
              contextualInterface = owner;
            }
          }
        }
      }
      auto callableParameters = buildCallableParameters(
          input, definition.definition, parameters, visibleGenericParameters, contextualInterface);
      bool callableParametersRejected = false;
      auto callableParameterValues =
          takeListBuildValue(callableParameters, sourceFailures, callableParametersRejected);
      if (callableParameterValues == zc::none) {
        if (callableParametersRejected) { continue; }
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      zc::Vector<ParameterSignature> callableParameterSignatures =
          zc::mv(ZC_ASSERT_NONNULL(callableParameterValues));
      zc::Maybe<identity::SemanticTypeId> returnSemanticType;
      if (tree.contains(returnType)) {
        zc::Maybe<identity::SemanticTypeId> taskHandleType;
        if (input.intrinsicRoleRegistry != nullptr) {
          taskHandleType =
              input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
        }
        SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                      visibleGenericParameters, sourceFailures, contextualInterface,
                                      taskHandleType, input.importedSignatures);
        auto builtReturn = typeBuilder.build(returnType);
        if (builtReturn == zc::none) {
          if (!sourceFailures.empty()) { continue; }
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              returnType.value));
        }
        ZC_IF_SOME(value, builtReturn) { returnSemanticType = value.type; }
      } else {
        if (unitType == zc::none) {
          auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
              type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Unit}));
          if (admitted.is<identity::IdentityInvariant>()) {
            return buildReject(zc::mv(admitted.get<identity::IdentityInvariant>()));
          }
          auto interned =
              input.semanticTypes.intern(zc::mv(admitted.get<type::semantic::CanonicalTypeData>()));
          if (interned.is<identity::IdentityInvariant>()) {
            return buildReject(zc::mv(interned.get<identity::IdentityInvariant>()));
          }
          unitType = interned.get<type::SemanticTypeInterned>().id;
        }
        ZC_IF_SOME(value, unitType) { returnSemanticType = value; }
      }
      ZC_IF_SOME(success, returnSemanticType) {
        ZC_IF_SOME(signatureScopeValue, scope) {
          auto receiver = buildCallableReceiver(input, definition.definition);
          zc::Maybe<identity::SemanticTypeId> raisesSemanticType;
          if (tree.contains(raisesType)) {
            SourceTypeBuilder raisesTypeBuilder(input.boundModule, input.identities,
                                                input.semanticTypes, visibleGenericParameters,
                                                sourceFailures, contextualInterface);
            auto builtRaises = raisesTypeBuilder.build(raisesType);
            if (builtRaises == zc::none) {
              if (!sourceFailures.empty()) { continue; }
              return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                  raisesType.value));
            }
            ZC_IF_SOME(value, builtRaises) { raisesSemanticType = value.type; }
          }
          zc::Maybe<ExternAbi> noAbi;
          // RFC 0066: read the binder-normalized intrinsic role, enforce the
          // fail-closed core component gate, and project it into the
          // checker-side declaration. A rejection here is a source diagnostic,
          // never an invariant, and skips publication of this definition.
          zc::Maybe<IntrinsicDeclaration> intrinsicDeclaration;
          {
            auto authority = input.identities.definitionAuthority(definition.definition);
            if (authority != zc::none && ZC_ASSERT_NONNULL(authority).verify()) {
              auto overload = ZC_ASSERT_NONNULL(authority).overloadHeaderAuthority();
              if (overload != zc::none) {
                auto canonicalRole = ZC_ASSERT_NONNULL(overload).header().intrinsicRole();
                if (canonicalRole != zc::none) {
                  auto definitionEntry = input.identities.definition(definition.definition);
                  if (definitionEntry == zc::none ||
                      !admitsIntrinsic(
                          ZC_ASSERT_NONNULL(definitionEntry).record().module().crate())) {
                    ZC_IF_SOME(failure,
                               signatureSourceFailure(
                                   SignatureSourceDiagnostic::IntrinsicDeclarationOutsideCore,
                                   input.boundModule, definition.node, definition.node)) {
                      sourceFailures.add(zc::mv(failure));
                    }
                    continue;
                  }
                  const auto range = tree.node(definition.node).range;
                  const auto astRole = astRoleFromCanonical(ZC_ASSERT_NONNULL(canonicalRole));
                  auto priorOwner = roleRegistry.occupy(astRole, definition.definition, success);
                  if (priorOwner != zc::none) {
                    ZC_IF_SOME(failure, signatureSourceFailure(
                                            SignatureSourceDiagnostic::IntrinsicRoleConflict,
                                            input.boundModule, definition.node, definition.node)) {
                      sourceFailures.add(zc::mv(failure));
                    }
                    continue;
                  }
                  // RFC 0066 G3: verify the declaration against the role's
                  // closed structural contract before trusting it. A width,
                  // mode, receiver, raises, or handle-shape mismatch is a
                  // source failure on the signature rail, never an invariant.
                  if (!intrinsicRoleContractMatches(astRole, callableParameterSignatures.asPtr(),
                                                    genericParameterSignatures.asPtr(), receiver,
                                                    success, raisesSemanticType,
                                                    input.semanticTypes)) {
                    ZC_IF_SOME(failure,
                               signatureSourceFailure(
                                   SignatureSourceDiagnostic::IntrinsicRoleSignatureMismatch,
                                   input.boundModule, definition.node, definition.node)) {
                      sourceFailures.add(zc::mv(failure));
                    }
                    continue;
                  }
                  intrinsicDeclaration = IntrinsicDeclaration{astRole, range};
                }
              }
            }
          }
          zc::Vector<ParameterSignature> parameterSignatures = zc::mv(callableParameterSignatures);
          built.add(BuiltSignature{
              SemanticSignature{
                  definition.definition, definitionKind, zc::mv(signatureScopeValue),
                  zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
                  SemanticSignaturePayload(CallableSignature{
                      zc::mv(genericParameterSignatures), zc::mv(receiver),
                      zc::mv(parameterSignatures), success, zc::mv(raisesSemanticType),
                      zc::mv(noAbi), zc::mv(intrinsicDeclaration)}),
                  bound.source.clone()},
              SignatureDefinitionRequirement{definition.definition, definitionKind,
                                             zc::Array<uint8_t>()},
              definition.key.encode()});
        }
      }
    }
  }

  // RFC 0058 Part B0-2: publish the callable signature for each admitted
  // closure on the separate closure-definition rail. Closures are not
  // skeleton declarations, so they have no DefinitionFact and no
  // materialized callable-parameter identities; parameter keys are
  // synthesized from the closure DefinitionKey (RFC 0057 slice 1b). The
  // admitted forms are annotated, non-generic, non-raising, and take only
  // scalar value parameters. Anything else publishes no signature here and
  // keeps the existing body-stage drain.
  zc::Vector<BuiltSignatureCensusEntry> closureCensus;
  for (const auto& closure : input.boundModule.definitions().closureDefinitions()) {
    if (!tree.contains(closure.node)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, closure.node.value));
    }
    const auto& closureSyntax = tree.node(closure.node);
    const bool isFunctionExpression = closureSyntax.kind == ast::SyntaxKind::FunctionExpression;
    if (closureSyntax.kind != ast::SyntaxKind::LambdaExpression && !isFunctionExpression) {
      continue;
    }
    if (isFunctionExpression &&
        (tree.contains(
             ast::NodeId(closureSyntax.payload.words[ast::kFunctionExpressionTypeParamsIdWord])) ||
         tree.contains(
             ast::NodeId(closureSyntax.payload.words[ast::kFunctionExpressionCapturesIdWord])))) {
      continue;
    }
    const auto raisesWord = isFunctionExpression ? ast::kFunctionExpressionRaisesTyWord
                                                 : ast::kLambdaExpressionRaisesTyWord;
    const auto paramsWord = isFunctionExpression ? ast::kFunctionExpressionParamsIdWord
                                                 : ast::kLambdaExpressionParamsIdWord;
    const auto returnWord =
        isFunctionExpression ? ast::kFunctionExpressionRetTyWord : ast::kLambdaExpressionRetTyWord;
    if (tree.contains(ast::NodeId(closureSyntax.payload.words[raisesWord]))) { continue; }
    const ast::NodeId parameterList(closureSyntax.payload.words[paramsWord]);
    if (!tree.contains(parameterList) ||
        tree.node(parameterList).kind != ast::SyntaxKind::FunctionParameterList) {
      continue;
    }
    // RFC 0058/0057: a closure has no skeleton callable parameters, so its
    // ordinary parameter identities are synthesized content-addressed from
    // the closure DefinitionKey at each ordinary position. Zero parameters is
    // the B0-3 form; one or more scalar value parameters is the RFC 0057
    // slice-1b function-pointer-value form. Reference/mode parameters and
    // defaults stay outside the slice and publish nothing here.
    const ast::NodeList parameterNodes{
        tree.node(parameterList).payload.words[ast::kFunctionParameterListParamsFirstWord],
        tree.node(parameterList).payload.words[ast::kFunctionParameterListParamsSizeWord]};
    if (!tree.contains(parameterNodes)) { continue; }
    zc::Vector<ParameterSignature> closureParameters;
    bool closureParametersAdmitted = true;
    for (size_t parameterIndex = 0; parameterIndex < parameterNodes.size; ++parameterIndex) {
      const ast::NodeId parameterNode = tree.list(parameterNodes)[parameterIndex];
      if (!tree.contains(parameterNode) ||
          tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
        closureParametersAdmitted = false;
        break;
      }
      const auto& parameterSyntax = tree.node(parameterNode);
      if (tree.contains(
              ast::NodeId(parameterSyntax.payload.words[ast::kFunctionParameterDeclDefaultWord]))) {
        closureParametersAdmitted = false;
        break;
      }
      auto label = identity::SemanticIdentifier::fromCanonical(tree.ident(
          ast::IdentId(parameterSyntax.payload.words[ast::kFunctionParameterDeclNameWord])));
      SourceTypeBuilder parameterTypeBuilder(
          input.boundModule, input.identities, input.semanticTypes,
          zc::ArrayPtr<const identity::GenericParameterId>{}, sourceFailures, zc::none);
      auto builtParameterType = parameterTypeBuilder.build(
          ast::NodeId(parameterSyntax.payload.words[ast::kFunctionParameterDeclTyWord]));
      if (label == zc::none || builtParameterType == zc::none) {
        closureParametersAdmitted = false;
        break;
      }
      const auto parameterType = ZC_ASSERT_NONNULL(builtParameterType).type;
      auto parameterTypeLookup = input.semanticTypes.get(parameterType);
      if (!parameterTypeLookup.is<type::SemanticTypeLookup>()) {
        closureParametersAdmitted = false;
        break;
      }
      ParameterMode parameterMode = ParameterMode::Value;
      const auto& parameterTypeData = parameterTypeLookup.get<type::SemanticTypeLookup>().data();
      // Slice 1b rides the scalar integer call ladder (the same I8..Usize
      // carrier set the body checker admits for scalar locals): only value-
      // mode integer-primitive parameters are admitted. References need the
      // reference-call ABI, and floats/bool/aggregate/function-typed
      // parameters need their own carrier slices; keeping those closures
      // unpublished makes them drain cleanly at the body stage with no
      // checker/HIR admission gap.
      if (parameterTypeData.is<type::semantic::ReferenceTypeData>() ||
          !parameterTypeData.is<type::semantic::PrimitiveTypeData>()) {
        closureParametersAdmitted = false;
        break;
      }
      const auto parameterKind = parameterTypeData.get<type::semantic::PrimitiveTypeData>().kind;
      if (parameterKind < type::semantic::PrimitiveKind::I8 ||
          parameterKind > type::semantic::PrimitiveKind::Usize) {
        closureParametersAdmitted = false;
        break;
      }
      auto parameterRecord = identity::CallableParameterIdentityRecord::from(
          closure.key.clone(), identity::CallableParameterPosition::ordinary(parameterIndex));
      identity::CallableParameterKey parameterKey =
          identity::CallableParameterKey::compute(parameterRecord);
      closureParameters.add(ParameterSignature{zc::mv(parameterKey),
                                               zc::mv(ZC_ASSERT_NONNULL(label)), parameterType,
                                               parameterMode, false});
    }
    if (!closureParametersAdmitted) { continue; }
    const ast::NodeId returnType(closureSyntax.payload.words[returnWord]);
    if (!tree.contains(returnType)) { continue; }
    SourceTypeBuilder closureTypeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                         zc::ArrayPtr<const identity::GenericParameterId>{},
                                         sourceFailures, zc::none);
    auto closureReturn = closureTypeBuilder.build(returnType);
    if (closureReturn == zc::none) {
      if (sourceFailures.empty()) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, returnType.value));
      }
      continue;
    }
    zc::Maybe<identity::SemanticTypeId> closureReturnType;
    ZC_IF_SOME(builtReturnType, closureReturn) { closureReturnType = builtReturnType.type; }
    if (closureReturnType == zc::none) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, returnType.value));
    }
    SignatureScope closureScope(ModuleDefinitionSignatureScope{});
    if (closure.record.owners().size() != 0) {
      const auto& enclosing = closure.record.owners()[closure.record.owners().size() - 1];
      if (enclosing.kind() != identity::EnclosingStableOwnerKind::Definition ||
          enclosing.definitionKey() == zc::none) {
        continue;
      }
      auto ownerEntry = input.identities.definition(ZC_ASSERT_NONNULL(enclosing.definitionKey()));
      if (ownerEntry == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            closure.node.value));
      }
      closureScope = SignatureScope(EnclosedSignatureScope{ZC_ASSERT_NONNULL(ownerEntry).handle()});
    }
    zc::Maybe<ExternAbi> noAbi;
    zc::Maybe<IntrinsicDeclaration> noIntrinsic;
    built.add(BuiltSignature{
        SemanticSignature{
            closure.definition, identity::DefinitionKind::Closure, zc::mv(closureScope),
            zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
            SemanticSignaturePayload(CallableSignature{
                zc::Vector<GenericParameterSignature>(), zc::Maybe<ReceiverSignature>{},
                zc::mv(closureParameters), ZC_ASSERT_NONNULL(closureReturnType),
                zc::Maybe<identity::SemanticTypeId>{}, zc::mv(noAbi), zc::mv(noIntrinsic)}),
            closure.source.clone()},
        SignatureDefinitionRequirement{closure.definition, identity::DefinitionKind::Closure,
                                       zc::Array<uint8_t>()},
        closure.key.encode()});
    closureCensus.add(BuiltSignatureCensusEntry{
        SignatureDefinitionCensusEntry{closure.definition, identity::DefinitionKind::Closure},
        closure.key.encode()});
  }

  // Fold admitted closures into the signature census so the verifier's
  // published-vs-expected signature-set comparison accounts for the closure
  // rows appended on the closure rail. Both census and signature rows are
  // content-addressed and are sorted by key below.
  for (auto& entry : closureCensus) { builtSignatureCensus.add(zc::mv(entry)); }
  for (size_t index = 1; index < builtSignatureCensus.size(); ++index) {
    auto current = zc::mv(builtSignatureCensus[index]);
    size_t insertion = index;
    while (insertion > 0 &&
           lessBytes(current.key.asPtr(), builtSignatureCensus[insertion - 1].key.asPtr())) {
      builtSignatureCensus[insertion] = zc::mv(builtSignatureCensus[insertion - 1]);
      --insertion;
    }
    builtSignatureCensus[insertion] = zc::mv(current);
  }
  sourceSignatureCensus = zc::Vector<SignatureDefinitionCensusEntry>(builtSignatureCensus.size());
  for (auto& value : builtSignatureCensus) { sourceSignatureCensus.add(zc::mv(value.entry)); }

  for (size_t index = 1; index < built.size(); ++index) {
    auto current = zc::mv(built[index]);
    size_t insertion = index;
    while (insertion > 0 &&
           lessBytes(current.definitionKey.asPtr(), built[insertion - 1].definitionKey.asPtr())) {
      built[insertion] = zc::mv(built[insertion - 1]);
      --insertion;
    }
    built[insertion] = zc::mv(current);
  }

  zc::Vector<SemanticSignature> signatures(built.size());
  zc::Vector<SignatureDefinitionRequirement> requirements(built.size());
  for (auto& value : built) {
    auto record = SignatureFactsCanonicalCodec::encodeSignature(
        value.signature, module, input.identities, input.semanticTypes);
    if (record == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module, 0));
    }
    ZC_IF_SOME(bytes, record) { value.requirement.canonicalRecord = zc::mv(bytes); }
    signatures.add(zc::mv(value.signature));
    requirements.add(zc::mv(value.requirement));
  }

  struct BuiltImplHead final {
    ImplHead head;
    zc::Array<uint8_t> record;
  };
  struct BuiltMarkerFact final {
    MarkerFact fact;
    zc::Array<uint8_t> record;
  };
  zc::Vector<BuiltImplHead> builtImplHeads;
  zc::Vector<BuiltMarkerFact> builtMarkerFacts;
  for (const auto& implementation : input.boundModule.definitions().impls()) {
    if (!tree.contains(implementation.node)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
    }
    const auto& syntax = tree.node(implementation.node);
    if (syntax.kind == ast::SyntaxKind::StandaloneImplDecl) {
      zc::Vector<identity::GenericParameterId> genericParameterIds;
      const ast::NodeId genericNode(syntax.payload.words[ast::kStandaloneImplDeclTypeParamsIdWord]);
      if (tree.contains(genericNode)) {
        const auto& generics = tree.node(genericNode);
        if (generics.kind != ast::SyntaxKind::GenericParams) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        const ast::NodeList parameters{generics.payload.words[ast::kGenericParamsParamsFirstWord],
                                       generics.payload.words[ast::kGenericParamsParamsSizeWord]};
        if (!tree.contains(parameters) || parameters.size > UINT32_MAX) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        for (const auto parameter : tree.list(parameters)) {
          auto identity = input.boundModule.definitions().genericParameterAt(parameter);
          if (identity == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                parameter.value));
          }
          ZC_IF_SOME(value, identity) { genericParameterIds.add(value); }
        }
      }
      SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                    genericParameterIds.asPtr(), sourceFailures);
      struct BuiltConstraint final {
        CanonicalConstraint constraint;
        zc::Array<uint8_t> record;
      };
      zc::Vector<BuiltConstraint> builtConstraints;
      bool predicateRejected = false;
      const ast::NodeId whereClause(syntax.payload.words[ast::kStandaloneImplDeclWhereWord]);
      if (tree.contains(whereClause)) {
        const auto& whereSyntax = tree.node(whereClause);
        if (whereSyntax.kind != ast::SyntaxKind::WhereClause) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, whereClause.value));
        }
        const ast::NodeList predicates{whereSyntax.payload.words[ast::kWhereClausePredsFirstWord],
                                       whereSyntax.payload.words[ast::kWhereClausePredsSizeWord]};
        if (!tree.contains(predicates)) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, whereClause.value));
        }
        for (const auto predicate : tree.list(predicates)) {
          if (!tree.contains(predicate)) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
          }
          const auto& predicateSyntax = tree.node(predicate);
          if (predicateSyntax.kind != ast::SyntaxKind::WherePred ||
              static_cast<ast::WhereBoundKind>(
                  predicateSyntax.payload.words[ast::kWherePredKindWord]) !=
                  ast::WhereBoundKind::Implements) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
          }
          auto subject =
              typeBuilder.build(ast::NodeId(predicateSyntax.payload.words[ast::kWherePredTyWord]));
          auto bound = typeBuilder.buildGenericBound(
              ast::NodeId(predicateSyntax.payload.words[ast::kWherePredBoundWord]));
          if (subject == zc::none || bound == zc::none) {
            if (!sourceFailures.empty()) {
              predicateRejected = true;
              break;
            }
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                predicate.value));
          }
          identity::SemanticTypeId subjectType;
          InterfaceInstantiation interface{identity::DefId(),
                                           zc::Vector<identity::SemanticTypeId>()};
          ZC_IF_SOME(value, subject) { subjectType = value.type; }
          ZC_IF_SOME(value, bound) { interface = zc::mv(value); }
          auto shape = input.markerShapes.shape(interface.interface);
          if (shape == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                predicate.value));
          }
          zc::Maybe<CanonicalConstraint> constraint;
          ZC_IF_SOME(value, shape) {
            if (value == InterfaceMarkerShape::GenericMarkerShape) {
              return buildReject(
                  checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
            }
            if (value == InterfaceMarkerShape::ClosedMarker) {
              if (!interface.arguments.empty()) {
                return buildReject(
                    checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
              }
              constraint = CanonicalConstraint(
                  MarkerConstraint{subjectType, interface.interface, Polarity::Positive});
            } else {
              constraint =
                  CanonicalConstraint(ImplementsConstraint{subjectType, zc::mv(interface)});
            }
          }
          ZC_IF_SOME(value, constraint) {
            auto record = SignatureFactsCanonicalCodec::encodeConstraint(
                value, input.boundModule.module(), input.identities, input.semanticTypes);
            if (record == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                                  module, predicate.value));
            }
            ZC_IF_SOME(bytes, record) {
              builtConstraints.add(BuiltConstraint{zc::mv(value), zc::mv(bytes)});
            }
          }
        }
      }
      if (predicateRejected) { continue; }
      for (size_t index = 1; index < builtConstraints.size(); ++index) {
        auto current = zc::mv(builtConstraints[index]);
        size_t insertion = index;
        while (insertion > 0 &&
               lessBytes(current.record.asPtr(), builtConstraints[insertion - 1].record.asPtr())) {
          builtConstraints[insertion] = zc::mv(builtConstraints[insertion - 1]);
          --insertion;
        }
        builtConstraints[insertion] = zc::mv(current);
      }
      for (size_t index = 1; index < builtConstraints.size(); ++index) {
        if (sameBytes(builtConstraints[index - 1].record.asPtr(),
                      builtConstraints[index].record.asPtr())) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, whereClause.value));
        }
      }
      zc::Vector<CanonicalConstraint> whereConstraints(builtConstraints.size());
      for (auto& constraint : builtConstraints) {
        whereConstraints.add(zc::mv(constraint.constraint));
      }
      const ast::NodeId interfaceNode(syntax.payload.words[ast::kStandaloneImplDeclInterfaceWord]);
      auto interfacePattern = typeBuilder.buildPatternInterface(interfaceNode);
      auto interfaceValue = typeBuilder.buildInterface(interfaceNode);
      auto self =
          typeBuilder.build(ast::NodeId(syntax.payload.words[ast::kStandaloneImplDeclForTyWord]));
      if (interfacePattern == zc::none || interfaceValue == zc::none || self == zc::none) {
        if (!sourceFailures.empty()) { continue; }
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            implementation.node.value));
      }
      identity::DefId interfaceDefinition;
      ZC_IF_SOME(value, interfaceValue) { interfaceDefinition = value.interface; }
      bool interfaceSuppressed = false;
      for (const auto failed : failedInterfaces) {
        if (failed == interfaceDefinition) {
          interfaceSuppressed = true;
          break;
        }
      }
      if (interfaceSuppressed) continue;
      auto markerShape = input.markerShapes.shape(interfaceDefinition);
      if (markerShape == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            implementation.node.value));
      }
      bool markerOnlyTarget = false;
      ZC_IF_SOME(shape, markerShape) {
        if (shape == InterfaceMarkerShape::GenericMarkerShape) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        markerOnlyTarget = shape == InterfaceMarkerShape::ClosedMarker;
      }
      if (markerOnlyTarget) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::MarkerInterfaceRequiresBodylessImpl,
                                   input.boundModule, implementation.node, interfaceNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        continue;
      }
      struct BuiltAssociatedBinding final {
        AssociatedTypeBindingData binding;
        zc::Array<uint8_t> key;
      };
      zc::Vector<BuiltAssociatedBinding> builtAssociatedBindings;
      const ast::NodeId membersNode(syntax.payload.words[ast::kStandaloneImplDeclMembersIdWord]);
      if (!tree.contains(membersNode) ||
          tree.node(membersNode).kind != ast::SyntaxKind::ClassMemberList) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      const auto& membersSyntax = tree.node(membersNode);
      const ast::NodeList members{
          membersSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
          membersSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
      if (!tree.contains(members)) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, membersNode.value));
      }
      struct InterfaceAssociatedMember final {
        identity::DefId definition;
        identity::SemanticIdentifier name;
        bool isGeneric;
      };
      zc::Vector<InterfaceAssociatedMember> interfaceAssociatedMembers;
      {
        // The impl head names the interface by a NamedTypeExpr; resolve it to
        // the InterfaceDecl declaration node and enumerate its directly
        // declared associated types. The interface is usually local, but a
        // coherence cross-module case implements an imported interface, whose
        // AST lives in the owning module's retained bound view. Impl
        // assignments are absent from binding metadata, so a metadata scope
        // walk cannot find them.
        const driver::module_graph_query::CheckerBoundModuleView* interfaceModule = nullptr;
        zc::Maybe<ast::NodeId> interfaceDeclNode;
        for (const auto& candidateModule : input.identities.modules()) {
          for (const auto& candidate : candidateModule.definitions().definitions()) {
            if (candidate.definition != interfaceDefinition ||
                !candidateModule.tree().contains(candidate.node) ||
                candidateModule.tree().node(candidate.node).kind !=
                    ast::SyntaxKind::InterfaceDecl) {
              continue;
            }
            if (interfaceModule != nullptr) {
              return buildReject(checkerInvariant(CheckerInvariantKind::AdditionalFact, module,
                                                  implementation.node.value));
            }
            interfaceModule = &candidateModule;
            interfaceDeclNode = candidate.node;
          }
        }
        if (interfaceModule == nullptr || interfaceDeclNode == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              implementation.node.value));
        }
        const ast::Tree& interfaceTree = interfaceModule->tree();
        const ast::NodeId interfaceMembers(interfaceTree.node(ZC_ASSERT_NONNULL(interfaceDeclNode))
                                               .payload.words[ast::kInterfaceDeclMembersIdWord]);
        if (interfaceTree.contains(interfaceMembers) &&
            interfaceTree.node(interfaceMembers).kind == ast::SyntaxKind::ClassMemberList) {
          const ast::NodeList interfaceMemberList{
              interfaceTree.node(interfaceMembers)
                  .payload.words[ast::kClassMemberListMembersFirstWord],
              interfaceTree.node(interfaceMembers)
                  .payload.words[ast::kClassMemberListMembersSizeWord]};
          if (interfaceTree.contains(interfaceMemberList)) {
            for (const auto interfaceMember : interfaceTree.list(interfaceMemberList)) {
              if (!interfaceTree.contains(interfaceMember) ||
                  interfaceTree.node(interfaceMember).kind != ast::SyntaxKind::AssociatedTypeDecl) {
                continue;
              }
              const auto& associatedNode = interfaceTree.node(interfaceMember);
              auto associatedDefinition =
                  interfaceModule->definitions().definitionAt(interfaceMember);
              const auto associatedNameId =
                  ast::IdentId(associatedNode.payload.words[ast::kAssociatedTypeDeclNameWord]);
              auto associatedName =
                  identity::SemanticIdentifier::fromSource(interfaceTree.ident(associatedNameId));
              if (associatedDefinition == zc::none || associatedName == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                                    module, interfaceMember.value));
              }
              const ast::NodeId associatedTypeParams(
                  associatedNode.payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]);
              interfaceAssociatedMembers.add(
                  InterfaceAssociatedMember{ZC_ASSERT_NONNULL(associatedDefinition),
                                            zc::mv(ZC_ASSERT_NONNULL(associatedName)),
                                            interfaceTree.contains(associatedTypeParams)});
            }
          }
        }
      }
      for (const auto member : tree.list(members)) {
        if (!tree.contains(member)) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, member.value));
        }
        const auto& memberSyntax = tree.node(member);
        if (memberSyntax.kind != ast::SyntaxKind::AssociatedTypeDecl) continue;
        const auto assignedName =
            ast::IdentId(memberSyntax.payload.words[ast::kAssociatedTypeDeclNameWord]);
        auto assignedIdentifier =
            identity::SemanticIdentifier::fromSource(tree.ident(assignedName));
        if (assignedIdentifier == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, member.value));
        }
        const auto& assignedIdentifierValue = ZC_ASSERT_NONNULL(assignedIdentifier);
        const InterfaceAssociatedMember* matched = nullptr;
        for (const auto& interfaceAssociated : interfaceAssociatedMembers) {
          if (interfaceAssociated.name == assignedIdentifierValue) {
            matched = &interfaceAssociated;
            break;
          }
        }
        if (matched == nullptr) {
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::ImplAssociatedTypeNotMember,
                                     input.boundModule, implementation.node, member);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, member.value));
          }
          ZC_IF_SOME(value, failure) {
            value.arguments.add(SignatureSourceArgument(
                SignatureIdentifierDisplayArg{zc::mv(ZC_ASSERT_NONNULL(assignedIdentifier))}));
            value.arguments.add(
                SignatureSourceArgument(SignatureDefinitionDisplayArg{interfaceDefinition}));
            sourceFailures.add(zc::mv(value));
          }
          continue;
        }
        if (matched->isGeneric) {
          // Generic associated type (GAT) assignments are a later contract;
          // close the grammatically admitted form on the source rail rather
          // than aborting with an invariant.
          auto failure = signatureSourceFailure(
              SignatureSourceDiagnostic::ImplGenericAssociatedTypeUnsupported, input.boundModule,
              implementation.node, member);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, member.value));
          }
          sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
          continue;
        }
        const ast::NodeId target(memberSyntax.payload.words[ast::kAssociatedTypeDeclDefaultTyWord]);
        auto targetType = typeBuilder.build(target);
        if (targetType == zc::none) {
          if (!sourceFailures.empty()) { continue; }
          return buildReject(
              checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, member.value));
        }
        identity::SemanticTypeId type;
        ZC_IF_SOME(value, targetType) { type = value.type; }
        auto associatedEntry = input.identities.definition(matched->definition);
        if (associatedEntry == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, member.value));
        }
        ZC_IF_SOME(value, associatedEntry) {
          identity::CanonicalEncoder encoder;
          value.key().encode(encoder);
          builtAssociatedBindings.add(BuiltAssociatedBinding{
              AssociatedTypeBindingData{matched->definition, type}, encoder.finish()});
        }
      }
      if (!sourceFailures.empty()) { continue; }
      for (const auto& required : interfaceAssociatedMembers) {
        if (required.isGeneric) { continue; }
        bool assigned = false;
        for (const auto& binding : builtAssociatedBindings) {
          if (binding.binding.associated == required.definition) {
            assigned = true;
            break;
          }
        }
        if (!assigned) {
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::ImplMissingAssociatedType,
                                     input.boundModule, implementation.node, implementation.node);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                implementation.node.value));
          }
          ZC_IF_SOME(value, failure) {
            value.arguments.add(
                SignatureSourceArgument(SignatureDefinitionDisplayArg{required.definition}));
            value.arguments.add(
                SignatureSourceArgument(SignatureDefinitionDisplayArg{interfaceDefinition}));
            sourceFailures.add(zc::mv(value));
          }
        }
      }
      if (!sourceFailures.empty()) { continue; }
      for (size_t index = 1; index < builtAssociatedBindings.size(); ++index) {
        auto current = zc::mv(builtAssociatedBindings[index]);
        size_t insertion = index;
        while (insertion > 0 &&
               lessBytes(current.key.asPtr(), builtAssociatedBindings[insertion - 1].key.asPtr())) {
          builtAssociatedBindings[insertion] = zc::mv(builtAssociatedBindings[insertion - 1]);
          --insertion;
        }
        builtAssociatedBindings[insertion] = zc::mv(current);
      }
      for (size_t index = 1; index < builtAssociatedBindings.size(); ++index) {
        if (sameBytes(builtAssociatedBindings[index - 1].key.asPtr(),
                      builtAssociatedBindings[index].key.asPtr())) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
      }
      zc::Vector<AssociatedTypeBindingData> associatedBindings(builtAssociatedBindings.size());
      for (auto& binding : builtAssociatedBindings) { associatedBindings.add(binding.binding); }
      PatternInterfaceInstantiation patternInterface{interfaceDefinition,
                                                     zc::Vector<TypeKeyPattern>()};
      ZC_IF_SOME(value, interfacePattern) { patternInterface = zc::mv(value); }
      BuiltSourceType selfValue{identity::SemanticTypeId(),
                                TypeKeyPattern::primitive(PrimitiveKind::Unit)};
      ZC_IF_SOME(value, self) { selfValue = zc::mv(value); }
      ImplPattern completePattern{zc::mv(patternInterface), selfValue.pattern.clone()};
      auto patternKey =
          SignatureFactsCanonicalCodec::makeImplPatternKey(completePattern, input.identities);
      auto head = typeHead(selfValue.type, input.semanticTypes);
      if (patternKey == zc::none || head == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module,
                                            implementation.node.value));
      }
      zc::Maybe<ImplPatternKey> retainedPattern;
      ZC_IF_SOME(value, patternKey) { retainedPattern = zc::mv(value); }
      zc::Maybe<CanonicalTypeHead> retainedHead;
      ZC_IF_SOME(value, head) { retainedHead = zc::mv(value); }
      zc::Vector<identity::GenericParameterKey> genericParameterKeys(genericParameterIds.size());
      for (const auto parameter : genericParameterIds) {
        auto entry = input.identities.genericParameter(parameter);
        if (entry == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              implementation.node.value));
        }
        ZC_IF_SOME(value, entry) { genericParameterKeys.add(value.key().clone()); }
      }
      ZC_IF_SOME(patternValue, retainedPattern) {
        ZC_IF_SOME(headValue, retainedHead) {
          ImplHead implHead{implementation.authority,
                            zc::mv(patternValue),
                            selfValue.type,
                            zc::mv(headValue),
                            zc::mv(genericParameterKeys),
                            zc::mv(whereConstraints),
                            syntax.payload.words[ast::kStandaloneImplDeclIsUnsafeWord] != 0
                                ? ImplSafety::UnsafeAssertion
                                : ImplSafety::Safe,
                            zc::mv(associatedBindings),
                            implementation.source.clone()};
          auto record = SignatureFactsCanonicalCodec::encodeImplHead(implHead, input.identities,
                                                                     input.semanticTypes);
          if (record == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                                module, implementation.node.value));
          }
          ZC_IF_SOME(value, record) {
            builtImplHeads.add(BuiltImplHead{zc::mv(implHead), zc::mv(value)});
          }
        }
      }
      continue;
    }
    if (syntax.kind != ast::SyntaxKind::MarkerImpl) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
    }
    SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                  zc::ArrayPtr<const identity::GenericParameterId>(),
                                  sourceFailures);
    const ast::NodeId markerPath(syntax.payload.words[ast::kMarkerImplMarkerPathWord]);
    auto markerDefinition = typeBuilder.definitionAtPath(markerPath);
    auto self = typeBuilder.build(ast::NodeId(syntax.payload.words[ast::kMarkerImplForTyWord]));
    if (markerDefinition == zc::none && sourceFailures.empty()) {
      typeBuilder.recordUnresolvedMarkerPath(markerPath);
    }
    if (markerDefinition == zc::none || self == zc::none) {
      if (!sourceFailures.empty()) { continue; }
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          implementation.node.value));
    }
    identity::DefId marker;
    ZC_IF_SOME(value, markerDefinition) { marker = value; }
    bool interfaceSuppressed = false;
    for (const auto failed : failedInterfaces) {
      if (failed == marker) {
        interfaceSuppressed = true;
        break;
      }
    }
    if (interfaceSuppressed) continue;
    auto markerShape = input.markerShapes.shape(marker);
    if (markerShape == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          implementation.node.value));
    }
    bool behaviorTarget = false;
    ZC_IF_SOME(shape, markerShape) {
      if (shape == InterfaceMarkerShape::GenericMarkerShape) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      behaviorTarget = shape == InterfaceMarkerShape::Behavior;
    }
    if (behaviorTarget) {
      auto failure =
          signatureSourceFailure(SignatureSourceDiagnostic::BehaviorInterfaceRequiresImplBody,
                                 input.boundModule, implementation.node, markerPath);
      if (failure == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
      continue;
    }
    const bool negated = syntax.payload.words[ast::kMarkerImplIsNegatedWord] != 0;
    const bool unsafe = syntax.payload.words[ast::kMarkerImplIsUnsafeWord] != 0;
    if (!negated && !unsafe) {
      auto failure =
          signatureSourceFailure(SignatureSourceDiagnostic::PositiveMarkerImplRequiresUnsafe,
                                 input.boundModule, implementation.node, implementation.node);
      if (failure == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
      continue;
    }
    if (negated && unsafe) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
    }
    identity::SemanticTypeId subject;
    ZC_IF_SOME(value, self) { subject = value.type; }
    bool builtinConflict = false;
    auto subjectLookup = input.semanticTypes.get(subject);
    if (subjectLookup.is<identity::IdentityInvariant>()) {
      return buildReject(zc::mv(subjectLookup.get<identity::IdentityInvariant>()));
    }
    ZC_IF_SOME(policy, input.markerPolicies.policy(marker)) {
      const auto& subjectData = subjectLookup.get<type::SemanticTypeLookup>().data();
      if (subjectData.is<type::semantic::PrimitiveTypeData>()) {
        const auto primitive = subjectData.get<type::semantic::PrimitiveTypeData>().kind;
        for (const auto authorized : policy.builtinPrimitives) {
          if (authorized == primitive) {
            builtinConflict = true;
            break;
          }
        }
      }
    }
    if (builtinConflict) {
      auto failure =
          signatureSourceFailure(SignatureSourceDiagnostic::ExplicitImplConflictsWithBuiltinMarker,
                                 input.boundModule, implementation.node, implementation.node);
      if (failure == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
      continue;
    }
    zc::Maybe<identity::SourceSpan> declarationSpan = implementation.source.clone();
    MarkerFact markerFact{
        MarkerFactKey{marker, subject}, negated ? Polarity::Negative : Polarity::Positive,
        MarkerEvidence(ExplicitMarkerEvidence{implementation.authority}), zc::mv(declarationSpan)};
    auto record = SignatureFactsCanonicalCodec::encodeMarkerFact(markerFact, input.identities,
                                                                 input.semanticTypes);
    if (record == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module,
                                          implementation.node.value));
    }
    ZC_IF_SOME(value, record) {
      builtMarkerFacts.add(BuiltMarkerFact{zc::mv(markerFact), zc::mv(value)});
    }
  }

  for (size_t index = 1; index < sourceFailures.size(); ++index) {
    auto current = zc::mv(sourceFailures[index]);
    size_t insertion = index;
    const auto lessFailure = [](const SignatureSourceFailureRef& left,
                                const SignatureSourceFailureRef& right) {
      if (left.emitterOrdinal.ownerSchemaPreorder != right.emitterOrdinal.ownerSchemaPreorder) {
        return left.emitterOrdinal.ownerSchemaPreorder < right.emitterOrdinal.ownerSchemaPreorder;
      }
      if (left.emitterOrdinal.siteSchemaPreorder != right.emitterOrdinal.siteSchemaPreorder) {
        return left.emitterOrdinal.siteSchemaPreorder < right.emitterOrdinal.siteSchemaPreorder;
      }
      if (left.emitterOrdinal.itemOrdinal != right.emitterOrdinal.itemOrdinal) {
        return left.emitterOrdinal.itemOrdinal < right.emitterOrdinal.itemOrdinal;
      }
      return static_cast<uint16_t>(left.diagnostic) < static_cast<uint16_t>(right.diagnostic);
    };
    while (insertion > 0 && lessFailure(current, sourceFailures[insertion - 1])) {
      sourceFailures[insertion] = zc::mv(sourceFailures[insertion - 1]);
      --insertion;
    }
    sourceFailures[insertion] = zc::mv(current);
  }
  if (!sourceFailures.empty()) {
    return SignatureFactsSourceRejected{zc::mv(sourceFailures), zc::mv(advisories)};
  }

  const auto sortImpls = [&]() {
    for (size_t index = 1; index < builtImplHeads.size(); ++index) {
      auto current = zc::mv(builtImplHeads[index]);
      size_t insertion = index;
      while (insertion > 0 &&
             lessBytes(current.record.asPtr(), builtImplHeads[insertion - 1].record.asPtr())) {
        builtImplHeads[insertion] = zc::mv(builtImplHeads[insertion - 1]);
        --insertion;
      }
      builtImplHeads[insertion] = zc::mv(current);
    }
  };
  const auto sortMarkers = [&]() {
    for (size_t index = 1; index < builtMarkerFacts.size(); ++index) {
      auto current = zc::mv(builtMarkerFacts[index]);
      size_t insertion = index;
      while (insertion > 0 &&
             lessBytes(current.record.asPtr(), builtMarkerFacts[insertion - 1].record.asPtr())) {
        builtMarkerFacts[insertion] = zc::mv(builtMarkerFacts[insertion - 1]);
        --insertion;
      }
      builtMarkerFacts[insertion] = zc::mv(current);
    }
  };
  sortImpls();
  sortMarkers();
  zc::Vector<ImplHead> implHeads(builtImplHeads.size());
  zc::Vector<ImplHeadRequirement> implRequirements(builtImplHeads.size());
  for (auto& value : builtImplHeads) {
    implRequirements.add(ImplHeadRequirement{value.head.impl, zc::heapArray(value.record.asPtr())});
    implHeads.add(zc::mv(value.head));
  }
  zc::Vector<MarkerFact> markerFacts(builtMarkerFacts.size());
  zc::Vector<MarkerFactRequirement> markerRequirements(builtMarkerFacts.size());
  for (auto& value : builtMarkerFacts) {
    markerRequirements.add(
        MarkerFactRequirement{value.fact.key, zc::heapArray(value.record.asPtr())});
    markerFacts.add(zc::mv(value.fact));
  }
  auto candidate = SignatureFactsCandidate{context,
                                           input.boundModule.semanticFingerprint().clone(),
                                           module,
                                           input.boundModule.parsedModule().contentDigest(),
                                           input.boundModule.parsedModule().receipt(),
                                           input.boundModule.bindingSurface().revision(),
                                           input.markerPolicies.revision(),
                                           zc::mv(signatures),
                                           zc::mv(implHeads),
                                           zc::mv(markerFacts)};
  return SignatureFactsVerifier::verify(
      zc::mv(candidate),
      SignatureFactsVerificationInput{
          context, input.boundModule.semanticFingerprint(), module,
          input.boundModule.parsedModule().source(),
          input.boundModule.parsedModule().contentDigest(),
          input.boundModule.parsedModule().receipt(), input.boundModule.bindingSurface().revision(),
          input.markerPolicies.revision(), sourceSignatureCensus.asPtr(), sourceImplCensus.asPtr(),
          requirements.asPtr(), implRequirements.asPtr(), markerRequirements.asPtr(),
          input.semanticTypes, input.identities, &input.boundModule.tree(),
          &input.boundModule.definitions()});
}

}  // namespace zomlang::compiler::checker::signature
