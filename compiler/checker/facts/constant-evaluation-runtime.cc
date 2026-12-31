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
// See the License for the specific language governing permissions and
// limitations under the License.

#include <cmath>

#include "compiler/basic/sort.h"
#include "compiler/checker/facts/constant-evaluation-internal.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/type/semantic-type-data.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::constant_evaluation {

using signature::CanonicalConstValue;

namespace {

EvaluationResult evaluationFailure(FailureKind kind, ast::NodeId node,
                                   zc::Vector<checked::CheckerDisplayArgument>&& arguments = {}) {
  return EvaluationFailure{kind, node, zc::mv(arguments)};
}

}  // namespace

checked::CheckerDisplayArgument typeArgument(identity::SemanticTypeId type) {
  zc::Maybe<identity::SemanticIdentifier> noAlias;
  return checked::CheckerDisplayArgument(checked::TypeDisplayArg{type, zc::mv(noAlias)});
}

checked::CheckerDisplayArgument countArgument(uint64_t count) {
  return checked::CheckerDisplayArgument(checked::CountDisplayArg{count});
}

checked::CheckerDisplayArgument operatorArgument(PrimitiveOperation operation) {
  return checked::CheckerDisplayArgument(checked::OperatorDisplayArg{OperatorKind(operation)});
}

checked::CheckerDisplayArgument definitionArgument(identity::DefId definition) {
  return checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{definition});
}

checked::CheckerDisplayArgument identifierArgument(identity::SemanticIdentifier identifier) {
  return checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{zc::mv(identifier)});
}

bool sameType(identity::SemanticTypeId left, identity::SemanticTypeId right) noexcept {
  return left == right;
}

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

EvaluatedConstant scratchConstant() {
  return EvaluatedConstant{CanonicalConstValue::unit(), identity::SemanticTypeId(),
                           zc::Vector<identity::DefId>()};
}

zc::Maybe<identity::Sha256Digest> valueDigest(const signature::CanonicalConstValue& value,
                                              identity::ModuleId module,
                                              const CheckerIdentityAuthority& identities,
                                              const type::SemanticTypeStore& semanticTypes) {
  auto bytes = signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
      value, module, identities, semanticTypes);
  if (bytes == zc::none) return zc::none;
  ZC_IF_SOME(encoded, bytes) {
    identity::CanonicalEncoder encoder;
    signature::detail::encodeAscii(encoder, "zom.constant-value"_zcc);
    encoder.encodeUint8(0);
    encoder.encodeByteString(encoded.asPtr());
    return identity::sha256(encoder.finish().asPtr());
  }
  return zc::none;
}

checked::ConstantFactMap::Entry evaluateScalar(identity::DefId definition, ast::NodeId expression,
                                               const checked::CheckedLiteralFact& literal) {
  using DependencyMap = checked::ImmutableFactMap<identity::DefId, identity::Sha256Digest>;
  return checked::ConstantFactMap::Entry{
      definition,
      checked::ConstantEvaluationFact{definition,
                                      expression,
                                      literal.literal.clone(),
                                      literal.type,
                                      DependencyMap::fromEntries({}),
                                      {}},
      {}};
}

bool hasInvalidIntegerDivisor(PrimitiveOperation operation,
                              const checked::CanonicalConstValue& divisor) {
  if (operation != PrimitiveOperation::Div && operation != PrimitiveOperation::Rem) return false;
  ZC_IF_SOME(integer, divisor.integerValue()) { return integer.magnitude.size() == 0; }
  return false;
}

bool hasInvalidFloatDivisor(PrimitiveOperation operation,
                            const checked::CanonicalConstValue& divisor) {
  if (operation != PrimitiveOperation::Div && operation != PrimitiveOperation::Rem) return false;
  ZC_IF_SOME(floatValue, divisor.floatValue()) {
    const uint64_t mask = floatValue.width == signature::CanonicalFloatWidth::Bits32
                              ? 0x7fffffffULL
                              : 0x7fffffffffffffffULL;
    return (floatValue.bits & mask) == 0;
  }
  return false;
}

bool hasInvalidShiftCount(PrimitiveOperation operation, const checked::CanonicalConstValue& count,
                          type::semantic::PrimitiveKind kind) {
  if (operation != PrimitiveOperation::Shl && operation != PrimitiveOperation::Shr &&
      operation != PrimitiveOperation::UShr) {
    return false;
  }
  if (!detail::isIntegerKind(kind)) return false;
  auto integer = detail::decodeInteger(count);
  if (integer == zc::none) return true;
  const auto shift = detail::normalized(ZC_ASSERT_NONNULL(integer));
  return shift.negative || shift.magnitude >= detail::integerWidth(kind);
}

EvaluatedConstant makeSymbolicConstant(identity::SemanticTypeId type, uint32_t slot,
                                       zc::Maybe<CanonicalConstValue> mirror) {
  EvaluatedConstant result{CanonicalConstValue::unit(), type, {}, true, slot, false};
  ZC_IF_SOME(value, mirror) {
    result.value = value.clone();
    result.runtimeConstantKnown = true;
  }
  return result;
}

UnaryConstantMirror constantUnaryMirror(PrimitiveOperation operation,
                                        const EvaluatedConstant& operand,
                                        type::semantic::PrimitiveKind kind) {
  UnaryConstantMirror result;
  if (!constantKnown(operand)) return result;
  if (operation == PrimitiveOperation::UnaryPlus) {
    if (detail::isFloatKind(kind)) {
      auto floatValue = operand.value.floatValue();
      if (floatValue == zc::none) return result;
      const auto& value = ZC_ASSERT_NONNULL(floatValue);
      if (!detail::isFiniteFloat(value.width == signature::CanonicalFloatWidth::Bits32,
                                 value.bits)) {
        result.status = ConstantMirrorStatus::ArithmeticFailure;
        return result;
      }
    }
    result.status = ConstantMirrorStatus::KnownValue;
    result.mirror = operand.value.clone();
    return result;
  }
  if (operation == PrimitiveOperation::Neg) {
    if (detail::isFloatKind(kind)) {
      auto floatValue = operand.value.floatValue();
      if (floatValue == zc::none) return result;
      const auto& value = ZC_ASSERT_NONNULL(floatValue);
      const bool is32 = value.width == signature::CanonicalFloatWidth::Bits32;
      if (!detail::isFiniteFloat(is32, value.bits)) {
        result.status = ConstantMirrorStatus::ArithmeticFailure;
        return result;
      }
      const uint64_t bits = is32 ? static_cast<uint32_t>(value.bits) ^ 0x80000000U
                                 : value.bits ^ 0x8000000000000000ULL;
      result.status = ConstantMirrorStatus::KnownValue;
      result.mirror = is32 ? CanonicalConstValue::float32(static_cast<uint32_t>(bits))
                           : CanonicalConstValue::float64(bits);
      return result;
    }
    if (!detail::isIntegerKind(kind)) return result;
    auto integer = detail::decodeInteger(operand.value);
    if (integer == zc::none) return result;
    auto value = ZC_ASSERT_NONNULL(integer);
    value = detail::normalized(detail::IntValue{!value.negative, value.magnitude});
    if (!detail::fitsInteger(value, kind)) {
      result.status = ConstantMirrorStatus::ArithmeticFailure;
      return result;
    }
    result.status = ConstantMirrorStatus::KnownValue;
    result.mirror = detail::encodeInteger(value);
    return result;
  }
  if (operation == PrimitiveOperation::LogicalNot) {
    auto boolean = operand.value.booleanValue();
    if (boolean == zc::none) return result;
    result.status = ConstantMirrorStatus::KnownValue;
    result.mirror = CanonicalConstValue::boolean(!ZC_ASSERT_NONNULL(boolean));
    return result;
  }
  if (operation == PrimitiveOperation::BitNot) {
    if (!detail::isIntegerKind(kind)) return result;
    auto integer = detail::decodeInteger(operand.value);
    if (integer == zc::none) return result;
    const unsigned width = detail::integerWidth(kind);
    const uint64_t bits =
        ~detail::toBits(ZC_ASSERT_NONNULL(integer), width) & detail::widthMask(width);
    result.status = ConstantMirrorStatus::KnownValue;
    result.mirror =
        detail::encodeInteger(detail::fromBits(bits, width, detail::isSignedKind(kind)));
    return result;
  }
  return result;
}

zc::Maybe<identity::SemanticTypeId> internPrimitiveType(type::SemanticTypeStore& semanticTypes,
                                                        type::semantic::PrimitiveKind kind) {
  auto canonical = semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<identity::SemanticTypeId> internFixedArrayType(type::SemanticTypeStore& semanticTypes,
                                                         identity::SemanticTypeId element,
                                                         uint64_t length) {
  auto canonical = semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FixedArrayTypeData{element, length}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<identity::SemanticTypeId> internNominalType(type::SemanticTypeStore& semanticTypes,
                                                      identity::DefId definition) {
  zc::Vector<identity::SemanticTypeId> arguments;
  auto canonical = semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::NominalTypeData{definition, zc::mv(arguments)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

bool constantKnown(const EvaluatedConstant& value) noexcept {
  return !value.runtimeSymbolic || value.runtimeConstantKnown;
}

zc::Maybe<CanonicalConstValue> checkedConstantMirror(CanonicalConstValue&& candidate,
                                                     const EvaluationInput& input) {
  auto encoded = signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
      candidate, input.module, input.identities, input.semanticTypes);
  if (encoded == zc::none) return zc::none;
  ZC_IF_SOME(bytes, encoded) {
    if (bytes.size() > input.limits.maxEncodedValueBytes) return zc::none;
    return candidate.clone();
  }
  ZC_UNREACHABLE
}

zc::Maybe<CanonicalConstValue> arrayConstantMirror(zc::ArrayPtr<const EvaluatedConstant> elements,
                                                   const EvaluationInput& input) {
  zc::Vector<CanonicalConstValue> values;
  for (const auto& element : elements) {
    if (!constantKnown(element)) return zc::none;
    values.add(element.value.clone());
  }
  return checkedConstantMirror(CanonicalConstValue::array(zc::mv(values)), input);
}

zc::Maybe<CanonicalConstValue> structConstantMirror(
    zc::ArrayPtr<const StructField> fields,
    zc::ArrayPtr<const zc::Maybe<EvaluatedConstant>> fieldValues, const EvaluationInput& input) {
  if (fields.size() != fieldValues.size()) return zc::none;
  zc::Vector<signature::ConstObjectField> objectFields;
  for (size_t index = 0; index < fields.size(); ++index) {
    const auto& fieldValue = ZC_ASSERT_NONNULL(fieldValues[index]);
    if (!constantKnown(fieldValue)) return zc::none;
    objectFields.add(
        signature::ConstObjectField{fields[index].name.clone(), fieldValue.value.clone()});
  }
  basic::stableSort(objectFields.asPtr(), [](const auto& left, const auto& right) {
    identity::CanonicalEncoder leftEncoder;
    left.name.encode(leftEncoder);
    auto leftBytes = leftEncoder.finish();
    identity::CanonicalEncoder rightEncoder;
    right.name.encode(rightEncoder);
    auto rightBytes = rightEncoder.finish();
    return lessBytes(leftBytes.asPtr(), rightBytes.asPtr());
  });
  return checkedConstantMirror(CanonicalConstValue::object(zc::mv(objectFields)), input);
}

zc::Maybe<CanonicalConstValue> enumVariantConstantMirror(
    identity::DefId variant, zc::ArrayPtr<const EvaluatedConstant> payload,
    const EvaluationInput& input) {
  zc::Vector<CanonicalConstValue> payloadValues;
  for (const auto& element : payload) {
    if (!constantKnown(element)) return zc::none;
    payloadValues.add(element.value.clone());
  }
  return checkedConstantMirror(CanonicalConstValue::enumeration(variant, zc::mv(payloadValues)),
                               input);
}

BinaryConstantMirror binaryConstantMirror(PrimitiveOperation operation,
                                          const EvaluatedConstant& left,
                                          const EvaluatedConstant& right,
                                          type::semantic::PrimitiveKind kind, ast::NodeId node) {
  BinaryConstantMirror result;
  const bool leftKnown = constantKnown(left);
  const bool rightKnown = constantKnown(right);
  if (detail::isFloatKind(kind)) {
    if (operation != PrimitiveOperation::Add && operation != PrimitiveOperation::Sub &&
        operation != PrimitiveOperation::Mul && operation != PrimitiveOperation::Div &&
        operation != PrimitiveOperation::Rem) {
      return result;
    }
    if (rightKnown && hasInvalidFloatDivisor(operation, right.value)) {
      result.status = ConstantMirrorStatus::ArithmeticFailure;
      return result;
    }
    if (!leftKnown || !rightKnown) return result;
    auto leftFloat = left.value.floatValue();
    auto rightFloat = right.value.floatValue();
    if (leftFloat == zc::none || rightFloat == zc::none) return result;
    const bool is32 = ZC_ASSERT_NONNULL(leftFloat).width == signature::CanonicalFloatWidth::Bits32;
    if ((ZC_ASSERT_NONNULL(rightFloat).width == signature::CanonicalFloatWidth::Bits32) != is32) {
      return result;
    }
    const double l = detail::floatToDouble(is32, ZC_ASSERT_NONNULL(leftFloat).bits);
    const double r = detail::floatToDouble(is32, ZC_ASSERT_NONNULL(rightFloat).bits);
    double computed = 0.0;
    if (operation == PrimitiveOperation::Add) {
      computed = l + r;
    } else if (operation == PrimitiveOperation::Sub) {
      computed = l - r;
    } else if (operation == PrimitiveOperation::Mul) {
      computed = l * r;
    } else if (operation == PrimitiveOperation::Div) {
      computed = l / r;
    } else {
      computed = std::fmod(l, r);
    }
    auto converted = detail::doubleToFloat(is32, computed);
    if (converted == zc::none) {
      result.status = ConstantMirrorStatus::ArithmeticFailure;
      return result;
    }
    const auto floatResult = ZC_ASSERT_NONNULL(converted);
    result.status = ConstantMirrorStatus::KnownValue;
    result.mirror = is32 ? CanonicalConstValue::float32(static_cast<uint32_t>(floatResult.bits))
                         : CanonicalConstValue::float64(floatResult.bits);
    return result;
  }
  if (!detail::isIntegerKind(kind)) return result;
  if (!leftKnown || !rightKnown) return result;
  auto leftInt = detail::decodeInteger(left.value);
  auto rightInt = detail::decodeInteger(right.value);
  if (leftInt == zc::none || rightInt == zc::none) return result;
  auto folded = evaluateIntegerArithmetic(operation, ZC_ASSERT_NONNULL(leftInt),
                                          ZC_ASSERT_NONNULL(rightInt), kind, node);
  if (folded.is<EvaluatedConstant>()) {
    result.status = ConstantMirrorStatus::KnownValue;
    result.mirror = zc::mv(folded).get<EvaluatedConstant>().value.clone();
    return result;
  }
  if (folded.is<EvaluationFailure>() &&
      folded.get<EvaluationFailure>().kind == FailureKind::ArithmeticFailure) {
    result.status = ConstantMirrorStatus::ArithmeticFailure;
  }
  return result;
}

EvaluationResult evaluateIntegerArithmetic(PrimitiveOperation operation, detail::IntValue left,
                                           detail::IntValue right, detail::PrimitiveKind kind,
                                           ast::NodeId node) {
  using namespace detail;
  const bool signedKind = isSignedKind(kind);
  const unsigned width = integerWidth(kind);
  IntValue result;
  switch (operation) {
    case PrimitiveOperation::Add: {
      if (!addIntegers(left, right, result) || !fitsInteger(result, kind)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
    }
    case PrimitiveOperation::Sub: {
      const IntValue negated = normalized(IntValue{!right.negative, right.magnitude});
      if (!addIntegers(left, negated, result) || !fitsInteger(result, kind)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
    }
    case PrimitiveOperation::Mul: {
      if (!multiplyIntegers(left, right, result) || !fitsInteger(result, kind)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
    }
    case PrimitiveOperation::Div:
    case PrimitiveOperation::Rem: {
      left = normalized(left);
      right = normalized(right);
      if (right.magnitude == 0) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      // Signed minimum divided by -1 traps on hosted integer division even
      // for remainder, because the quotient is not representable.
      const uint64_t signedMinimum = uint64_t{1} << (width - 1);
      if (signedKind && left.negative && right.negative && right.magnitude == 1 &&
          left.magnitude == signedMinimum) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      const uint64_t quotient = left.magnitude / right.magnitude;
      const uint64_t remainder = left.magnitude % right.magnitude;
      if (operation == PrimitiveOperation::Div) {
        result = normalized(IntValue{left.negative != right.negative, quotient});
      } else {
        result = normalized(IntValue{left.negative, remainder});
      }
      if (!fitsInteger(result, kind)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
    }
    case PrimitiveOperation::Pow: {
      right = normalized(right);
      if (right.negative || right.magnitude > UINT64_MAX) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      left = normalized(left);
      if (right.magnitude == 0) {
        result = normalized(IntValue{false, 1});
      } else {
        uint64_t base = left.magnitude;
        uint64_t exponent = right.magnitude;
        uint64_t accumulator = 1;
        bool overflow = false;
        while (exponent != 0 && !overflow) {
          if ((exponent & 1) != 0) {
            if (!mulMagnitude(accumulator, base, accumulator)) overflow = true;
          }
          exponent >>= 1;
          if (exponent != 0 && !mulMagnitude(base, base, base)) overflow = true;
        }
        const bool negative = left.negative && (right.magnitude & 1) != 0;
        result = normalized(IntValue{negative, accumulator});
        if (overflow || !fitsInteger(result, kind)) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
      }
      return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
    }
    case PrimitiveOperation::Shl:
    case PrimitiveOperation::Shr:
    case PrimitiveOperation::UShr: {
      left = normalized(left);
      right = normalized(right);
      if (right.negative || right.magnitude >= width) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      const unsigned shift = static_cast<unsigned>(right.magnitude);
      if (operation == PrimitiveOperation::Shl) {
        uint64_t magnitude = 0;
        if (shift != 0 && left.magnitude > (UINT64_MAX >> shift)) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
        magnitude = left.magnitude << shift;
        result = normalized(IntValue{left.negative, magnitude});
        if (!fitsInteger(result, kind)) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
        return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
      }
      const uint64_t mask = widthMask(width);
      uint64_t bits = toBits(left, width);
      if (operation == PrimitiveOperation::Shr && signedKind) {
        if (left.negative) {
          const uint64_t signFill =
              shift == 0 ? 0
                         : (width == 64 ? (UINT64_MAX << (64 - shift))
                                        : (((uint64_t{1} << shift) - 1) << (width - shift)));
          bits = ((bits >> shift) | signFill) & mask;
        } else {
          bits = (bits >> shift) & mask;
        }
      } else {
        bits = (bits >> shift) & mask;
      }
      result = fromBits(bits, width, signedKind);
      if (!fitsInteger(result, kind)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(operatorArgument(operation));
        return evaluationFailure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
      }
      return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
    }
    case PrimitiveOperation::BitAnd:
    case PrimitiveOperation::BitOr:
    case PrimitiveOperation::BitXor: {
      const uint64_t mask = widthMask(width);
      const uint64_t leftBits = toBits(left, width);
      const uint64_t rightBits = toBits(right, width);
      uint64_t bits = 0;
      if (operation == PrimitiveOperation::BitAnd) bits = leftBits & rightBits;
      if (operation == PrimitiveOperation::BitOr) bits = leftBits | rightBits;
      if (operation == PrimitiveOperation::BitXor) bits = leftBits ^ rightBits;
      bits &= mask;
      result = fromBits(bits, width, signedKind);
      return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
    }
    default:
      return evaluationFailure(FailureKind::UnsupportedExpression, node);
  }
}

}  // namespace zomlang::compiler::checker::constant_evaluation
