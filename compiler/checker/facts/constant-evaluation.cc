// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/constant-evaluation.h"

#include <cmath>
#include <cstdint>
#include <cstring>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/facts/constant-evaluation-internal.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/type/semantic-type-data.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::constant_evaluation {

namespace {

using signature::CanonicalConstValue;
using signature::CanonicalInteger;
using signature::IntegerSign;
using type::semantic::FixedArrayTypeData;
using type::semantic::NominalTypeData;
using type::semantic::PrimitiveKind;
using type::semantic::PrimitiveTypeData;

using namespace detail;

EvaluationInvariant invariant(identity::ModuleId module, uint32_t ordinal = 0) {
  zc::Vector<signature::CheckerVerificationFailure> failures;
  failures.add(signature::CheckerVerificationFailure(signature::detail::checkerInvariant(
      signature::CheckerInvariantKind::InvalidFact, module, ordinal)));
  return EvaluationInvariant{zc::mv(failures)};
}

EvaluationResult failure(FailureKind kind, ast::NodeId node,
                         zc::Vector<checked::CheckerDisplayArgument>&& arguments = {}) {
  return EvaluationFailure{kind, node, zc::mv(arguments)};
}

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

struct StructField final {
  identity::DefId definition;
  identity::SemanticIdentifier name;
  identity::SemanticTypeId type;
};

EvaluatedConstant scratchConstant() {
  return EvaluatedConstant{CanonicalConstValue::unit(), identity::SemanticTypeId(),
                           zc::Vector<identity::DefId>()};
}

struct Evaluator final {
  const EvaluationInput& input;
  const ast::Tree& tree;
  uint64_t steps = 0;
  zc::Vector<identity::DefId> dependencies;

  explicit Evaluator(const EvaluationInput& input) : input(input), tree(input.boundModule.tree()) {}

  void recordDependency(identity::DefId definition) {
    for (const auto existing : dependencies) {
      if (existing == definition) return;
    }
    dependencies.add(definition);
  }

  zc::Maybe<identity::SemanticTypeId> primitiveType(PrimitiveKind kind) {
    auto canonical =
        input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(PrimitiveTypeData{kind}));
    if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto interned =
        input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
    return interned.get<type::SemanticTypeInterned>().id;
  }

  zc::Maybe<identity::SemanticTypeId> internArray(identity::SemanticTypeId element,
                                                  uint64_t length) {
    auto canonical = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(FixedArrayTypeData{element, length}));
    if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto interned =
        input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
    return interned.get<type::SemanticTypeInterned>().id;
  }

  zc::Maybe<identity::SemanticTypeId> internNominal(identity::DefId definition) {
    zc::Vector<identity::SemanticTypeId> arguments;
    auto canonical = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(NominalTypeData{definition, zc::mv(arguments)}));
    if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto interned =
        input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
    return interned.get<type::SemanticTypeInterned>().id;
  }

  zc::Maybe<PrimitiveKind> primitiveKind(identity::SemanticTypeId type) const {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<PrimitiveTypeData>()) return zc::none;
    return data.get<PrimitiveTypeData>().kind;
  }

  zc::Maybe<identity::DefId> resolvedDefinition(ast::NodeId node, bool preferValue) const;
  zc::Maybe<identity::SemanticTypeId> resolveSourceType(ast::NodeId typeSyntax) {
    return input.provider.resolveSourceType(typeSyntax);
  }
  zc::Maybe<const signature::SemanticSignature&> lookupSignature(identity::DefId definition) {
    return input.provider.lookupSignature(definition);
  }

  zc::Maybe<const signature::ValueSignature&> signatureOf(identity::DefId definition) {
    ZC_IF_SOME(signature, lookupSignature(definition)) {
      if (!signature.payload.variant().is<signature::ValueSignature>()) return zc::none;
      return signature.payload.variant().get<signature::ValueSignature>();
    }
    return zc::none;
  }

  zc::Maybe<const signature::NominalSignature&> nominalOf(identity::DefId definition) {
    ZC_IF_SOME(signature, lookupSignature(definition)) {
      if (!signature.payload.variant().is<signature::NominalSignature>()) return zc::none;
      return signature.payload.variant().get<signature::NominalSignature>();
    }
    return zc::none;
  }

  zc::Maybe<const signature::EnumVariantSignature&> variantOf(identity::DefId definition) {
    ZC_IF_SOME(signature, lookupSignature(definition)) {
      if (!signature.payload.variant().is<signature::EnumVariantSignature>()) return zc::none;
      return signature.payload.variant().get<signature::EnumVariantSignature>();
    }
    return zc::none;
  }

  EvaluationResult checkValueSize(const CanonicalConstValue& value, ast::NodeId node) {
    auto encoded = signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
        value, input.module, input.identities, input.semanticTypes);
    if (encoded == zc::none) return invariant(input.module, node.value);
    ZC_IF_SOME(bytes, encoded) {
      if (bytes.size() > input.limits.maxEncodedValueBytes) {
        return failure(FailureKind::LimitExceeded, node);
      }
      return EvaluatedConstant{value.clone(), identity::SemanticTypeId(), {}};
    }
    ZC_UNREACHABLE
  }

  EvaluationResult checkExpected(EvaluatedConstant&& result,
                                 zc::Maybe<identity::SemanticTypeId> expected, ast::NodeId node) {
    ZC_IF_SOME(declared, expected) {
      if (!sameType(declared, result.type)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(typeArgument(declared));
        arguments.add(typeArgument(result.type));
        return failure(FailureKind::TypeMismatch, node, zc::mv(arguments));
      }
    }
    return zc::mv(result);
  }

  EvaluationResult evaluateScalarLiteral(ast::NodeId node,
                                         zc::Maybe<identity::SemanticTypeId> expectedType) {
    const auto& syntax = tree.node(node);
    if (syntax.kind == ast::SyntaxKind::NullLiteral) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    auto preorder = tree.schemaPreorder(node);
    auto span = input.boundModule.parsedModule().spanFor(syntax.range);
    if (preorder == zc::none || span == zc::none) return invariant(input.module, node.value);
    ZC_IF_SOME(ordinal, preorder) {
      ZC_IF_SOME(sourceSpan, span) {
        const checked::CheckedNodeKey key{static_cast<uint32_t>(syntax.kind), ordinal,
                                          zc::mv(sourceSpan)};
        auto emitted = scalar_literal::FactEmitter::emit(
            scalar_literal::FactEmissionInput{input.semanticContext, input.module, tree, node, key,
                                              input.boundModule.parsedModule().source(),
                                              input.identities, input.semanticTypes, expectedType});
        if (emitted.is<checked::CheckedFactsInvariantRejected>()) {
          auto rejected = zc::mv(emitted).get<checked::CheckedFactsInvariantRejected>();
          return EvaluationInvariant{zc::mv(rejected.failures)};
        }
        if (emitted.is<checked::CheckedFactsSourceRejected>()) {
          auto rejected = zc::mv(emitted).get<checked::CheckedFactsSourceRejected>();
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          if (rejected.failures.size() != 0) {
            for (auto& argument : rejected.failures[0].arguments) {
              arguments.add(zc::mv(argument));
            }
          }
          return failure(FailureKind::LiteralOutOfRange, node, zc::mv(arguments));
        }
        auto facts = zc::mv(emitted).get<scalar_literal::EmittedFacts>();
        EvaluatedConstant result{facts.literal.value.literal.clone(), facts.nodeType.value,
                                 zc::Vector<identity::DefId>()};
        auto sized = checkValueSize(result.value, node);
        if (!sized.is<EvaluatedConstant>()) return sized;
        result.value = zc::mv(sized).get<EvaluatedConstant>().value;
        return result;
      }
    }
    ZC_UNREACHABLE
  }

  EvaluationResult evaluateIdentifier(ast::NodeId node) {
    auto definition = resolvedDefinition(node, true);
    if (definition == zc::none) return failure(FailureKind::UnsupportedExpression, node);
    const auto definitionId = ZC_ASSERT_NONNULL(definition);
    auto record = input.identities.definition(definitionId);
    if (record == zc::none) return invariant(input.module, node.value);
    bool isValue = false;
    ZC_IF_SOME(entry, record) {
      isValue = entry.record().kind() == identity::DefinitionKind::Constant ||
                entry.record().kind() == identity::DefinitionKind::Static;
    }
    if (!isValue) return failure(FailureKind::UnsupportedExpression, node);
    auto valueSignature = signatureOf(definitionId);
    if (valueSignature == zc::none) { return failure(FailureKind::UnsupportedExpression, node); }
    const auto& sig = ZC_ASSERT_NONNULL(valueSignature);
    if (sig.mutability != signature::Mutability::Const || sig.constantValue == zc::none) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    recordDependency(definitionId);
    ZC_IF_SOME(constant, sig.constantValue) {
      return EvaluatedConstant{constant.clone(), sig.type, {}};
    }
    return failure(FailureKind::UnsupportedExpression, node);
  }

  EvaluationResult evaluateUnary(ast::NodeId node, zc::Maybe<identity::SemanticTypeId> expectedType,
                                 uint32_t aggregateDepth) {
    const auto& syntax = tree.node(node);
    const auto syntaxOp =
        static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
    const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
    if (!tree.contains(operand)) return invariant(input.module, node.value);
    auto kind = OperatorKind::fromUnary(syntaxOp);
    if (kind == zc::none || !ZC_ASSERT_NONNULL(kind).variant().is<PrimitiveOperation>()) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    const auto operation = ZC_ASSERT_NONNULL(kind).variant().get<PrimitiveOperation>();
    if (operation == PrimitiveOperation::Dereference ||
        operation == PrimitiveOperation::BorrowShared ||
        operation == PrimitiveOperation::BorrowMutable ||
        operation == PrimitiveOperation::PreIncrement ||
        operation == PrimitiveOperation::PreDecrement) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    zc::Maybe<identity::SemanticTypeId> operandHint;
    if (operation == PrimitiveOperation::UnaryPlus || operation == PrimitiveOperation::Neg ||
        operation == PrimitiveOperation::BitNot) {
      operandHint = expectedType;
    }
    auto operandResult = evalExpr(operand, operandHint, aggregateDepth);
    if (!operandResult.is<EvaluatedConstant>()) return operandResult;
    auto operandValue = zc::mv(operandResult).get<EvaluatedConstant>();
    auto operandKind = primitiveKind(operandValue.type);
    if (operandKind == zc::none ||
        !primitiveUnaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(operatorArgument(operation));
      arguments.add(typeArgument(operandValue.type));
      return failure(FailureKind::InvalidUnaryOperands, node, zc::mv(arguments));
    }
    const auto kindValue = ZC_ASSERT_NONNULL(operandKind);
    EvaluatedConstant result = scratchConstant();
    result.type = operandValue.type;
    if (operation == PrimitiveOperation::UnaryPlus) {
      result.value = operandValue.value.clone();
    } else if (operation == PrimitiveOperation::Neg) {
      if (isFloatKind(kindValue)) {
        ZC_IF_SOME(floatValue, operandValue.value.floatValue()) {
          const bool is32 = floatValue.width == signature::CanonicalFloatWidth::Bits32;
          const uint64_t bits = is32 ? static_cast<uint32_t>(floatValue.bits) ^ 0x80000000U
                                     : floatValue.bits ^ 0x8000000000000000ULL;
          result.value = is32 ? CanonicalConstValue::float32(static_cast<uint32_t>(bits))
                              : CanonicalConstValue::float64(bits);
        } else {
          return invariant(input.module, node.value);
        }
      } else if (isIntegerKind(kindValue)) {
        auto integer = decodeInteger(operandValue.value);
        if (integer == zc::none) return invariant(input.module, node.value);
        auto value = ZC_ASSERT_NONNULL(integer);
        value = normalized(IntValue{!value.negative, value.magnitude});
        if (!fitsInteger(value, kindValue)) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
        result.value = encodeInteger(value);
      } else {
        return failure(FailureKind::UnsupportedExpression, node);
      }
    } else if (operation == PrimitiveOperation::LogicalNot) {
      ZC_IF_SOME(boolean, operandValue.value.booleanValue()) {
        result.value = CanonicalConstValue::boolean(!boolean);
      } else {
        return invariant(input.module, node.value);
      }
    } else if (operation == PrimitiveOperation::BitNot) {
      auto integer = decodeInteger(operandValue.value);
      if (integer == zc::none) return invariant(input.module, node.value);
      const unsigned width = integerWidth(kindValue);
      const uint64_t bits = ~toBits(ZC_ASSERT_NONNULL(integer), width) & widthMask(width);
      result.value = encodeInteger(fromBits(bits, width, isSignedKind(kindValue)));
    } else {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    auto sized = checkValueSize(result.value, node);
    if (!sized.is<EvaluatedConstant>()) return sized;
    result.value = zc::mv(sized).get<EvaluatedConstant>().value;
    return checkExpected(zc::mv(result), expectedType, node);
  }

  EvaluationResult evaluateArithmetic(PrimitiveOperation operation, IntValue left, IntValue right,
                                      PrimitiveKind kind, ast::NodeId node) {
    const bool signedKind = isSignedKind(kind);
    const unsigned width = integerWidth(kind);
    IntValue result;
    switch (operation) {
      case PrimitiveOperation::Add: {
        if (!addIntegers(left, right, result) || !fitsInteger(result, kind)) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
        return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
      }
      case PrimitiveOperation::Sub: {
        const IntValue negated = normalized(IntValue{!right.negative, right.magnitude});
        if (!addIntegers(left, negated, result) || !fitsInteger(result, kind)) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
        return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
      }
      case PrimitiveOperation::Mul: {
        if (!multiplyIntegers(left, right, result) || !fitsInteger(result, kind)) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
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
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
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
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
        return EvaluatedConstant{encodeInteger(result), identity::SemanticTypeId(), {}};
      }
      case PrimitiveOperation::Pow: {
        right = normalized(right);
        if (right.negative || right.magnitude > UINT64_MAX) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(operatorArgument(operation));
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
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
            return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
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
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
        }
        const unsigned shift = static_cast<unsigned>(right.magnitude);
        if (operation == PrimitiveOperation::Shl) {
          uint64_t magnitude = 0;
          if (shift != 0 && left.magnitude > (UINT64_MAX >> shift)) {
            zc::Vector<checked::CheckerDisplayArgument> arguments;
            arguments.add(operatorArgument(operation));
            return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
          }
          magnitude = left.magnitude << shift;
          result = normalized(IntValue{left.negative, magnitude});
          if (!fitsInteger(result, kind)) {
            zc::Vector<checked::CheckerDisplayArgument> arguments;
            arguments.add(operatorArgument(operation));
            return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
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
          return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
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
        return failure(FailureKind::UnsupportedExpression, node);
    }
  }

  EvaluationResult evaluateBinary(ast::NodeId node,
                                  zc::Maybe<identity::SemanticTypeId> expectedType,
                                  uint32_t aggregateDepth) {
    const auto& syntax = tree.node(node);
    const auto syntaxOp =
        static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
    const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(left) || !tree.contains(right)) return invariant(input.module, node.value);
    auto kind = OperatorKind::fromBinary(syntaxOp);
    if (kind == zc::none || !ZC_ASSERT_NONNULL(kind).variant().is<PrimitiveOperation>()) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    const auto operation = ZC_ASSERT_NONNULL(kind).variant().get<PrimitiveOperation>();
    const bool comparison =
        operation == PrimitiveOperation::Eq || operation == PrimitiveOperation::Ne ||
        operation == PrimitiveOperation::Lt || operation == PrimitiveOperation::Le ||
        operation == PrimitiveOperation::Gt || operation == PrimitiveOperation::Ge;
    const bool logical =
        operation == PrimitiveOperation::LogicalAnd || operation == PrimitiveOperation::LogicalOr;
    if (!comparison && !logical && operation != PrimitiveOperation::Add &&
        operation != PrimitiveOperation::Sub && operation != PrimitiveOperation::Mul &&
        operation != PrimitiveOperation::Div && operation != PrimitiveOperation::Rem &&
        operation != PrimitiveOperation::Pow && operation != PrimitiveOperation::Shl &&
        operation != PrimitiveOperation::Shr && operation != PrimitiveOperation::UShr &&
        operation != PrimitiveOperation::BitAnd && operation != PrimitiveOperation::BitOr &&
        operation != PrimitiveOperation::BitXor) {
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(operatorArgument(operation));
      return failure(FailureKind::BinarySemanticsUnavailable, node, zc::mv(arguments));
    }
    if (operation == PrimitiveOperation::StrictEq || operation == PrimitiveOperation::StrictNe ||
        operation == PrimitiveOperation::NullCoalesce ||
        operation == PrimitiveOperation::Contains) {
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(operatorArgument(operation));
      return failure(FailureKind::BinarySemanticsUnavailable, node, zc::mv(arguments));
    }
    const bool leftIsLiteral = scalar_literal::isEmittableScalarLiteral(tree.node(left).kind) ||
                               scalar_literal::isUnitValueLiteral(tree.node(left));
    const bool rightIsLiteral = scalar_literal::isEmittableScalarLiteral(tree.node(right).kind) ||
                                scalar_literal::isUnitValueLiteral(tree.node(right));
    zc::Maybe<identity::SemanticTypeId> operandHint;
    if (!comparison && !logical) {
      ZC_IF_SOME(expected, expectedType) {
        ZC_IF_SOME(expectedKind, primitiveKind(expected)) {
          if (primitiveBinaryOperationAdmits(operation, expectedKind)) { operandHint = expected; }
        }
      }
    }
    EvaluationResult leftResult;
    EvaluationResult rightResult;
    if (!comparison && !logical && leftIsLiteral && !rightIsLiteral) {
      rightResult = evalExpr(right, zc::none, aggregateDepth);
      if (!rightResult.is<EvaluatedConstant>()) return rightResult;
      operandHint = rightResult.get<EvaluatedConstant>().type;
      leftResult = evalExpr(left, operandHint, aggregateDepth);
    } else {
      leftResult = evalExpr(left, operandHint, aggregateDepth);
      if (!leftResult.is<EvaluatedConstant>()) return leftResult;
      operandHint = leftResult.get<EvaluatedConstant>().type;
      rightResult = evalExpr(right, operandHint, aggregateDepth);
    }
    if (!rightResult.is<EvaluatedConstant>()) return rightResult;
    auto leftValue = zc::mv(leftResult).get<EvaluatedConstant>();
    auto rightValue = zc::mv(rightResult).get<EvaluatedConstant>();
    const auto leftKind = primitiveKind(leftValue.type);
    const auto rightKind = primitiveKind(rightValue.type);
    const bool operandsEqual = sameType(leftValue.type, rightValue.type);
    const bool admits = operandsEqual && leftKind != zc::none &&
                        primitiveBinaryOperationAdmits(operation, ZC_ASSERT_NONNULL(leftKind));
    if (!admits) {
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(operatorArgument(operation));
      arguments.add(typeArgument(leftValue.type));
      arguments.add(typeArgument(rightValue.type));
      return failure(
          comparison ? FailureKind::InvalidComparisonOperands : FailureKind::InvalidBinaryOperands,
          node, zc::mv(arguments));
    }
    const auto kindValue = ZC_ASSERT_NONNULL(leftKind);
    bool isStrAdd = false;
    if (operation == PrimitiveOperation::Add && kindValue == PrimitiveKind::Str) {
      isStrAdd =
          leftValue.value.stringValue() != zc::none && rightValue.value.stringValue() != zc::none;
    }
    if (comparison) {
      bool resultBool = false;
      if (isIntegerKind(kindValue)) {
        auto leftInt = decodeInteger(leftValue.value);
        auto rightInt = decodeInteger(rightValue.value);
        if (leftInt == zc::none || rightInt == zc::none) return invariant(input.module, node.value);
        const auto l = ZC_ASSERT_NONNULL(leftInt);
        const auto r = ZC_ASSERT_NONNULL(rightInt);
        if (operation == PrimitiveOperation::Eq)
          resultBool = equalIntegers(l, r);
        else if (operation == PrimitiveOperation::Ne)
          resultBool = !equalIntegers(l, r);
        else if (operation == PrimitiveOperation::Lt)
          resultBool = compareIntegers(l, r);
        else if (operation == PrimitiveOperation::Le) {
          resultBool = compareIntegers(l, r) || equalIntegers(l, r);
        } else if (operation == PrimitiveOperation::Gt)
          resultBool = compareIntegers(r, l);
        else
          resultBool = compareIntegers(r, l) || equalIntegers(l, r);
      } else if (isFloatKind(kindValue)) {
        ZC_IF_SOME(leftFloat, leftValue.value.floatValue()) {
          ZC_IF_SOME(rightFloat, rightValue.value.floatValue()) {
            const bool is32 = leftFloat.width == signature::CanonicalFloatWidth::Bits32;
            const double l = floatToDouble(is32, leftFloat.bits);
            const double r = floatToDouble(is32, rightFloat.bits);
            if (operation == PrimitiveOperation::Eq)
              resultBool = l == r;
            else if (operation == PrimitiveOperation::Ne)
              resultBool = l != r;
            else if (operation == PrimitiveOperation::Lt)
              resultBool = l < r;
            else if (operation == PrimitiveOperation::Le)
              resultBool = l <= r;
            else if (operation == PrimitiveOperation::Gt)
              resultBool = l > r;
            else
              resultBool = l >= r;
          }
        }
      } else if (kindValue == PrimitiveKind::Bool) {
        ZC_IF_SOME(leftBool, leftValue.value.booleanValue()) {
          ZC_IF_SOME(rightBool, rightValue.value.booleanValue()) {
            if (operation == PrimitiveOperation::Eq)
              resultBool = leftBool == rightBool;
            else if (operation == PrimitiveOperation::Ne)
              resultBool = leftBool != rightBool;
            else
              return failure(FailureKind::InvalidComparisonOperands, node, [&] {
                zc::Vector<checked::CheckerDisplayArgument> arguments;
                arguments.add(operatorArgument(operation));
                arguments.add(typeArgument(leftValue.type));
                arguments.add(typeArgument(rightValue.type));
                return arguments;
              }());
          }
        }
      } else if (kindValue == PrimitiveKind::Char) {
        ZC_IF_SOME(leftChar, leftValue.value.characterValue()) {
          ZC_IF_SOME(rightChar, rightValue.value.characterValue()) {
            if (operation == PrimitiveOperation::Eq)
              resultBool = leftChar == rightChar;
            else if (operation == PrimitiveOperation::Ne)
              resultBool = leftChar != rightChar;
            else if (operation == PrimitiveOperation::Lt)
              resultBool = leftChar < rightChar;
            else if (operation == PrimitiveOperation::Le)
              resultBool = leftChar <= rightChar;
            else if (operation == PrimitiveOperation::Gt)
              resultBool = leftChar > rightChar;
            else
              resultBool = leftChar >= rightChar;
          }
        }
      } else if (kindValue == PrimitiveKind::Str) {
        ZC_IF_SOME(leftStr, leftValue.value.stringValue()) {
          ZC_IF_SOME(rightStr, rightValue.value.stringValue()) {
            const bool equal = leftStr.size() == rightStr.size() &&
                               (leftStr.size() == 0 ||
                                memcmp(leftStr.begin(), rightStr.begin(), leftStr.size()) == 0);
            if (operation == PrimitiveOperation::Eq)
              resultBool = equal;
            else if (operation == PrimitiveOperation::Ne)
              resultBool = !equal;
          }
        }
      }
      auto boolType = primitiveType(PrimitiveKind::Bool);
      if (boolType == zc::none) return invariant(input.module, node.value);
      EvaluatedConstant result{
          CanonicalConstValue::boolean(resultBool), ZC_ASSERT_NONNULL(boolType), {}};
      return checkExpected(zc::mv(result), expectedType, node);
    }
    if (operation == PrimitiveOperation::LogicalAnd || operation == PrimitiveOperation::LogicalOr ||
        (kindValue == PrimitiveKind::Bool &&
         (operation == PrimitiveOperation::BitAnd || operation == PrimitiveOperation::BitOr ||
          operation == PrimitiveOperation::BitXor))) {
      ZC_IF_SOME(leftBool, leftValue.value.booleanValue()) {
        ZC_IF_SOME(rightBool, rightValue.value.booleanValue()) {
          bool resultBool = false;
          if (operation == PrimitiveOperation::LogicalAnd ||
              operation == PrimitiveOperation::BitAnd)
            resultBool = leftBool && rightBool;
          else if (operation == PrimitiveOperation::LogicalOr ||
                   operation == PrimitiveOperation::BitOr)
            resultBool = leftBool || rightBool;
          else
            resultBool = leftBool != rightBool;
          EvaluatedConstant result{CanonicalConstValue::boolean(resultBool), leftValue.type, {}};
          return checkExpected(zc::mv(result), expectedType, node);
        }
      }
      return invariant(input.module, node.value);
    }
    if (isStrAdd) {
      ZC_IF_SOME(leftStr, leftValue.value.stringValue()) {
        ZC_IF_SOME(rightStr, rightValue.value.stringValue()) {
          auto bytes = zc::heapArray<uint8_t>(leftStr.size() + rightStr.size());
          for (size_t index = 0; index < leftStr.size(); ++index) { bytes[index] = leftStr[index]; }
          for (size_t index = 0; index < rightStr.size(); ++index) {
            bytes[leftStr.size() + index] = rightStr[index];
          }
          EvaluatedConstant result{CanonicalConstValue::string(zc::mv(bytes)), leftValue.type, {}};
          auto sized = checkValueSize(result.value, node);
          if (!sized.is<EvaluatedConstant>()) return sized;
          result.value = zc::mv(sized).get<EvaluatedConstant>().value;
          return checkExpected(zc::mv(result), expectedType, node);
        }
      }
      return invariant(input.module, node.value);
    }
    if (operation == PrimitiveOperation::Add && kindValue == PrimitiveKind::Str) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    if (isFloatKind(kindValue)) {
      ZC_IF_SOME(leftFloat, leftValue.value.floatValue()) {
        ZC_IF_SOME(rightFloat, rightValue.value.floatValue()) {
          const bool is32 = leftFloat.width == signature::CanonicalFloatWidth::Bits32;
          const double l = floatToDouble(is32, leftFloat.bits);
          const double r = floatToDouble(is32, rightFloat.bits);
          double computed = 0.0;
          if (operation == PrimitiveOperation::Add)
            computed = l + r;
          else if (operation == PrimitiveOperation::Sub)
            computed = l - r;
          else if (operation == PrimitiveOperation::Mul)
            computed = l * r;
          else if (operation == PrimitiveOperation::Div)
            computed = l / r;
          else if (operation == PrimitiveOperation::Rem)
            computed = std::fmod(l, r);
          else {
            zc::Vector<checked::CheckerDisplayArgument> arguments;
            arguments.add(operatorArgument(operation));
            return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
          }
          auto converted = doubleToFloat(is32, computed);
          if (converted == zc::none) {
            zc::Vector<checked::CheckerDisplayArgument> arguments;
            arguments.add(operatorArgument(operation));
            return failure(FailureKind::ArithmeticFailure, node, zc::mv(arguments));
          }
          const auto floatResult = ZC_ASSERT_NONNULL(converted);
          EvaluatedConstant result{
              is32 ? CanonicalConstValue::float32(static_cast<uint32_t>(floatResult.bits))
                   : CanonicalConstValue::float64(floatResult.bits),
              leftValue.type,
              {}};
          return checkExpected(zc::mv(result), expectedType, node);
        }
      }
      return invariant(input.module, node.value);
    }
    if (!isIntegerKind(kindValue)) return invariant(input.module, node.value);
    auto leftInt = decodeInteger(leftValue.value);
    auto rightInt = decodeInteger(rightValue.value);
    if (leftInt == zc::none || rightInt == zc::none) return invariant(input.module, node.value);
    auto result = evaluateArithmetic(operation, ZC_ASSERT_NONNULL(leftInt),
                                     ZC_ASSERT_NONNULL(rightInt), kindValue, node);
    if (!result.is<EvaluatedConstant>()) return result;
    auto computed = zc::mv(result).get<EvaluatedConstant>();
    computed.type = leftValue.type;
    auto sized = checkValueSize(computed.value, node);
    if (!sized.is<EvaluatedConstant>()) return sized;
    computed.value = zc::mv(sized).get<EvaluatedConstant>().value;
    return checkExpected(zc::mv(computed), expectedType, node);
  }

  EvaluationResult evaluateArray(ast::NodeId node, zc::Maybe<identity::SemanticTypeId> expectedType,
                                 uint32_t aggregateDepth) {
    const auto nextDepth = aggregateDepth + 1;
    if (nextDepth > input.limits.maxAggregateDepth) {
      return failure(FailureKind::LimitExceeded, node);
    }
    const auto& syntax = tree.node(node);
    const ast::NodeList elements{syntax.payload.words[ast::kArrayLiteralElemsFirstWord],
                                 syntax.payload.words[ast::kArrayLiteralElemsSizeWord]};
    if (!tree.contains(elements)) return invariant(input.module, node.value);
    zc::Maybe<FixedArrayTypeData> expectedArray;
    bool unsupportedCollection = false;
    ZC_IF_SOME(expected, expectedType) {
      auto lookup = input.semanticTypes.get(expected);
      if (lookup.is<type::SemanticTypeLookup>()) {
        const auto& data = lookup.get<type::SemanticTypeLookup>().data();
        if (data.is<type::semantic::SliceTypeData>() ||
            data.is<type::semantic::DynamicArrayTypeData>()) {
          unsupportedCollection = true;
        } else if (data.is<FixedArrayTypeData>()) {
          expectedArray = data.get<FixedArrayTypeData>();
        }
      }
    }
    if (unsupportedCollection) return failure(FailureKind::UnsupportedExpression, node);
    const auto elementNodes = tree.list(elements);
    if (elementNodes.size() == 0 && expectedArray == zc::none) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    zc::Vector<CanonicalConstValue> values;
    zc::Maybe<identity::SemanticTypeId> elementType;
    if (expectedArray != zc::none) elementType = ZC_ASSERT_NONNULL(expectedArray).element;
    for (size_t index = 0; index < elementNodes.size(); ++index) {
      const auto element = elementNodes[index];
      if (!tree.contains(element)) return invariant(input.module, node.value);
      const auto kind = tree.node(element).kind;
      if (kind == ast::SyntaxKind::NullLiteral) {
        return failure(FailureKind::UnsupportedExpression, element);
      }
      auto elementExpected = expectedArray != zc::none ? elementType : zc::none;
      auto elementResult = evalExpr(element, elementExpected, nextDepth);
      if (!elementResult.is<EvaluatedConstant>()) return elementResult;
      auto value = zc::mv(elementResult).get<EvaluatedConstant>();
      if (elementType == zc::none) {
        elementType = value.type;
      } else if (!sameType(ZC_ASSERT_NONNULL(elementType), value.type)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(typeArgument(ZC_ASSERT_NONNULL(elementType)));
        arguments.add(typeArgument(value.type));
        return failure(FailureKind::ArrayElementTypeMismatch, element, zc::mv(arguments));
      }
      values.add(zc::mv(value.value));
    }
    ZC_IF_SOME(fixed, expectedArray) {
      if (values.size() != fixed.length) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(countArgument(fixed.length));
        arguments.add(countArgument(values.size()));
        return failure(FailureKind::ArrayLengthMismatch, node, zc::mv(arguments));
      }
      if (elementType == zc::none) elementType = fixed.element;
      EvaluatedConstant result{
          CanonicalConstValue::array(zc::mv(values)), ZC_ASSERT_NONNULL(expectedType), {}};
      auto sized = checkValueSize(result.value, node);
      if (!sized.is<EvaluatedConstant>()) return sized;
      result.value = zc::mv(sized).get<EvaluatedConstant>().value;
      return result;
    }
    if (elementType == zc::none) return failure(FailureKind::UnsupportedExpression, node);
    auto arrayType = internArray(ZC_ASSERT_NONNULL(elementType), values.size());
    if (arrayType == zc::none) return invariant(input.module, node.value);
    EvaluatedConstant result{
        CanonicalConstValue::array(zc::mv(values)), ZC_ASSERT_NONNULL(arrayType), {}};
    auto sized = checkValueSize(result.value, node);
    if (!sized.is<EvaluatedConstant>()) return sized;
    result.value = zc::mv(sized).get<EvaluatedConstant>().value;
    return result;
  }

  EvaluationResult evaluateStruct(ast::NodeId node,
                                  zc::Maybe<identity::SemanticTypeId> expectedType,
                                  uint32_t aggregateDepth) {
    const auto nextDepth = aggregateDepth + 1;
    if (nextDepth > input.limits.maxAggregateDepth) {
      return failure(FailureKind::LimitExceeded, node);
    }
    const auto& syntax = tree.node(node);
    const ast::NodeId typeSyntax(syntax.payload.words[ast::kStructLiteralExprTyWord]);
    const ast::NodeList properties{syntax.payload.words[ast::kStructLiteralExprPropertiesFirstWord],
                                   syntax.payload.words[ast::kStructLiteralExprPropertiesSizeWord]};
    if (!tree.contains(typeSyntax) || !tree.contains(properties)) {
      return invariant(input.module, node.value);
    }
    auto resolved = resolveSourceType(typeSyntax);
    if (resolved == zc::none) { return failure(FailureKind::TypeResolutionFailed, typeSyntax); }
    const auto type = ZC_ASSERT_NONNULL(resolved);
    identity::DefId nominalDefinition;
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) return invariant(input.module, node.value);
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<NominalTypeData>()) return failure(FailureKind::UnsupportedExpression, node);
    const auto& nominal = data.get<NominalTypeData>();
    nominalDefinition = nominal.definition;
    if (!nominal.arguments.empty()) { return failure(FailureKind::UnsupportedExpression, node); }
    auto nominalRecord = input.identities.definition(nominalDefinition);
    if (nominalRecord == zc::none) return invariant(input.module, node.value);
    bool isEnum = false;
    ZC_IF_SOME(entry, nominalRecord) {
      isEnum = entry.record().kind() == identity::DefinitionKind::Enum;
    }
    if (isEnum) {
      auto unitType = primitiveType(PrimitiveKind::Unit);
      if (unitType == zc::none) return invariant(input.module, node.value);
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(typeArgument(type));
      arguments.add(typeArgument(ZC_ASSERT_NONNULL(unitType)));
      return failure(FailureKind::TypeMismatch, node, zc::mv(arguments));
    }
    auto nominalSignature = nominalOf(nominalDefinition);
    if (nominalSignature == zc::none) return failure(FailureKind::UnsupportedExpression, node);
    const auto& nominalSig = ZC_ASSERT_NONNULL(nominalSignature);
    if (!nominalSig.genericParameters.empty()) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    const auto& declaredFields = nominalSig.declaredFields.size() == nominalSig.fields.size()
                                     ? nominalSig.declaredFields
                                     : nominalSig.fields;
    zc::Vector<StructField> fields;
    for (const auto fieldDefinition : declaredFields) {
      auto record = input.identities.definition(fieldDefinition);
      auto signature = signatureOf(fieldDefinition);
      if (record == zc::none || signature == zc::none) return invariant(input.module, node.value);
      bool nameOk = false;
      ZC_IF_SOME(entry, record) {
        if (entry.record().kind() == identity::DefinitionKind::Field) {
          auto name = identity::SemanticIdentifier::fromSource(entry.record().name());
          ZC_IF_SOME(nameValue, name) {
            fields.add(
                StructField{fieldDefinition, zc::mv(nameValue), ZC_ASSERT_NONNULL(signature).type});
            nameOk = true;
          }
        }
      }
      if (!nameOk) return invariant(input.module, node.value);
    }
    zc::Vector<uint8_t> initialized;
    for (size_t index = 0; index < fields.size(); ++index) initialized.add(0);
    zc::Vector<signature::ConstObjectField> objectFields;
    for (const auto property : tree.list(properties)) {
      if (!tree.contains(property) || tree.node(property).kind != ast::SyntaxKind::ObjectProperty) {
        return invariant(input.module, property.value);
      }
      const auto& propertySyntax = tree.node(property);
      if (propertySyntax.payload.words[ast::kObjectPropertyShortFormWord] != 0) {
        return failure(FailureKind::UnsupportedExpression, property);
      }
      const auto propertyName =
          tree.ident(ast::IdentId(propertySyntax.payload.words[ast::kObjectPropertyNameWord]));
      const ast::NodeId valueNode(propertySyntax.payload.words[ast::kObjectPropertyValueWord]);
      if (!tree.contains(valueNode)) return invariant(input.module, property.value);
      size_t fieldIndex = fields.size();
      for (size_t index = 0; index < fields.size(); ++index) {
        if (fields[index].name.text() == propertyName) {
          fieldIndex = index;
          break;
        }
      }
      if (fieldIndex == fields.size()) {
        auto identifier = identity::SemanticIdentifier::fromSource(propertyName);
        if (identifier == zc::none) return invariant(input.module, property.value);
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(identifierArgument(zc::mv(ZC_ASSERT_NONNULL(identifier))));
        return failure(FailureKind::UnknownStructField, property, zc::mv(arguments));
      }
      if (initialized[fieldIndex] != 0) {
        auto identifier = identity::SemanticIdentifier::fromSource(propertyName);
        if (identifier == zc::none) return invariant(input.module, property.value);
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(identifierArgument(zc::mv(ZC_ASSERT_NONNULL(identifier))));
        return failure(FailureKind::DuplicateStructField, property, zc::mv(arguments));
      }
      initialized[fieldIndex] = 1;
      const auto& field = fields[fieldIndex];
      auto valueResult = evalExpr(valueNode, field.type, nextDepth);
      if (!valueResult.is<EvaluatedConstant>()) return valueResult;
      auto value = zc::mv(valueResult).get<EvaluatedConstant>();
      if (!sameType(field.type, value.type)) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(typeArgument(field.type));
        arguments.add(typeArgument(value.type));
        return failure(FailureKind::TypeMismatch, valueNode, zc::mv(arguments));
      }
      objectFields.add(signature::ConstObjectField{field.name.clone(), zc::mv(value.value)});
    }
    for (size_t index = 0; index < fields.size(); ++index) {
      if (initialized[index] == 0) {
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(definitionArgument(fields[index].definition));
        return failure(FailureKind::MissingStructField, node, zc::mv(arguments));
      }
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
    EvaluatedConstant result{CanonicalConstValue::object(zc::mv(objectFields)), type, {}};
    auto sized = checkValueSize(result.value, node);
    if (!sized.is<EvaluatedConstant>()) return sized;
    result.value = zc::mv(sized).get<EvaluatedConstant>().value;
    return result;
  }

  struct VariantLookup final {
    identity::DefId enumDefinition;
    identity::DefId variantDefinition;
    identity::SemanticTypeId enumType;
    zc::Maybe<const signature::EnumVariantSignature*> variant;
  };

  zc::OneOf<VariantLookup, EvaluationFailure, EvaluationInvariant> lookupVariant(
      ast::NodeId memberNode) {
    const auto& member = tree.node(memberNode);
    const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
    if (member.kind != ast::SyntaxKind::MemberExpression ||
        static_cast<ast::MemberAccessKind>(
            member.payload.words[ast::kMemberExpressionAccessWord]) !=
            ast::MemberAccessKind::Qualified ||
        !tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
      return EvaluationFailure{FailureKind::UnsupportedExpression, memberNode, {}};
    }
    auto base = resolvedDefinition(object, false);
    if (base == zc::none) {
      return EvaluationFailure{FailureKind::UnsupportedExpression, memberNode, {}};
    }
    const auto enumDefinition = ZC_ASSERT_NONNULL(base);
    auto record = input.identities.definition(enumDefinition);
    if (record == zc::none) return invariant(input.module, memberNode.value);
    bool isEnum = false;
    ZC_IF_SOME(entry, record) { isEnum = entry.record().kind() == identity::DefinitionKind::Enum; }
    if (!isEnum) return EvaluationFailure{FailureKind::UnsupportedExpression, memberNode, {}};
    auto enumType = internNominal(enumDefinition);
    if (enumType == zc::none) return invariant(input.module, memberNode.value);
    const auto enumTypeValue = ZC_ASSERT_NONNULL(enumType);
    auto nominalSignature = nominalOf(enumDefinition);
    if (nominalSignature == zc::none) return invariant(input.module, memberNode.value);
    if (!ZC_ASSERT_NONNULL(nominalSignature).genericParameters.empty()) {
      return EvaluationFailure{FailureKind::UnsupportedExpression, memberNode, {}};
    }
    const auto propertyName =
        tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
    auto identifier = identity::SemanticIdentifier::fromSource(propertyName);
    if (identifier == zc::none) return invariant(input.module, memberNode.value);
    auto notFound = [&]() -> EvaluationFailure {
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(identifierArgument(ZC_ASSERT_NONNULL(identifier).clone()));
      arguments.add(typeArgument(enumTypeValue));
      return EvaluationFailure{FailureKind::MemberNotFound, memberNode, zc::mv(arguments)};
    };
    zc::Maybe<identity::DefId> variantDefinition;
    for (const auto variant : ZC_ASSERT_NONNULL(nominalSignature).variants) {
      auto variantRecord = input.identities.definition(variant);
      if (variantRecord == zc::none) return invariant(input.module, memberNode.value);
      bool matches = false;
      ZC_IF_SOME(entry, variantRecord) {
        matches = entry.record().kind() == identity::DefinitionKind::EnumVariant &&
                  entry.record().name() == propertyName;
      }
      if (!matches) continue;
      if (variantDefinition != zc::none) { return notFound(); }
      variantDefinition = variant;
    }
    if (variantDefinition == zc::none) { return notFound(); }
    auto variantSignature = variantOf(ZC_ASSERT_NONNULL(variantDefinition));
    if (variantSignature == zc::none) return invariant(input.module, memberNode.value);
    return VariantLookup{enumDefinition, ZC_ASSERT_NONNULL(variantDefinition), enumTypeValue,
                         &ZC_ASSERT_NONNULL(variantSignature)};
  }

  EvaluationResult evaluateMember(ast::NodeId node,
                                  zc::Maybe<identity::SemanticTypeId> expectedType,
                                  uint32_t aggregateDepth) {
    const auto& member = tree.node(node);
    if (static_cast<ast::MemberAccessKind>(
            member.payload.words[ast::kMemberExpressionAccessWord]) == ast::MemberAccessKind::Dot) {
      const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
      if (!tree.contains(object)) return invariant(input.module, node.value);
      auto objectResult = evalExpr(object, zc::none, aggregateDepth);
      if (!objectResult.is<EvaluatedConstant>()) return objectResult;
      auto objectValue = zc::mv(objectResult).get<EvaluatedConstant>();
      auto lookup = input.semanticTypes.get(objectValue.type);
      if (!lookup.is<type::SemanticTypeLookup>()) return invariant(input.module, node.value);
      const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
      if (!typeData.is<NominalTypeData>()) {
        return failure(FailureKind::UnsupportedExpression, node);
      }
      const auto& nominal = typeData.get<NominalTypeData>();
      const auto propertyName =
          tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
      auto nominalSignature = nominalOf(nominal.definition);
      if (nominalSignature == zc::none) return invariant(input.module, node.value);
      zc::Maybe<identity::DefId> fieldDefinition;
      for (const auto candidate : ZC_ASSERT_NONNULL(nominalSignature).fields) {
        auto record = input.identities.definition(candidate);
        if (record == zc::none) return invariant(input.module, node.value);
        bool matches = false;
        ZC_IF_SOME(entry, record) {
          matches = entry.record().kind() == identity::DefinitionKind::Field &&
                    entry.record().name() == propertyName;
        }
        if (matches) {
          if (fieldDefinition != zc::none) return invariant(input.module, node.value);
          fieldDefinition = candidate;
        }
      }
      if (fieldDefinition == zc::none) {
        auto identifier = identity::SemanticIdentifier::fromSource(propertyName);
        if (identifier == zc::none) return invariant(input.module, node.value);
        zc::Vector<checked::CheckerDisplayArgument> arguments;
        arguments.add(identifierArgument(zc::mv(ZC_ASSERT_NONNULL(identifier))));
        arguments.add(typeArgument(objectValue.type));
        return failure(FailureKind::MemberNotFound, node, zc::mv(arguments));
      }
      auto fieldSignature = signatureOf(ZC_ASSERT_NONNULL(fieldDefinition));
      if (fieldSignature == zc::none) return invariant(input.module, node.value);
      auto fields = objectValue.value.objectFields();
      if (fields == zc::none) return invariant(input.module, node.value);
      for (const auto& field : ZC_ASSERT_NONNULL(fields)) {
        if (field.name.text() == propertyName) {
          EvaluatedConstant result{field.value.clone(), ZC_ASSERT_NONNULL(fieldSignature).type, {}};
          return checkExpected(zc::mv(result), expectedType, node);
        }
      }
      return invariant(input.module, node.value);
    }
    auto lookup = lookupVariant(node);
    if (lookup.is<EvaluationFailure>()) { return zc::mv(lookup).get<EvaluationFailure>(); }
    if (lookup.is<EvaluationInvariant>()) { return zc::mv(lookup).get<EvaluationInvariant>(); }
    auto found = zc::mv(lookup).get<VariantLookup>();
    if (!ZC_ASSERT_NONNULL(found.variant)->payload.empty()) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    EvaluatedConstant result{
        CanonicalConstValue::enumeration(found.variantDefinition, {}), found.enumType, {}};
    auto sized = checkValueSize(result.value, node);
    if (!sized.is<EvaluatedConstant>()) return sized;
    result.value = zc::mv(sized).get<EvaluatedConstant>().value;
    return checkExpected(zc::mv(result), expectedType, node);
  }

  EvaluationResult evaluateVariantCall(ast::NodeId node, ast::NodeId memberNode,
                                       zc::Maybe<identity::SemanticTypeId> expectedType,
                                       uint32_t aggregateDepth) {
    const auto nextDepth = aggregateDepth + 1;
    if (nextDepth > input.limits.maxAggregateDepth) {
      return failure(FailureKind::LimitExceeded, node);
    }
    auto lookup = lookupVariant(memberNode);
    if (lookup.is<EvaluationFailure>()) return zc::mv(lookup).get<EvaluationFailure>();
    if (lookup.is<EvaluationInvariant>()) return zc::mv(lookup).get<EvaluationInvariant>();
    auto found = zc::mv(lookup).get<VariantLookup>();
    const auto& payload = ZC_ASSERT_NONNULL(found.variant)->payload;
    const auto& call = tree.node(node);
    const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                  call.payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(arguments)) return invariant(input.module, node.value);
    const auto nodes = tree.list(arguments);
    if (nodes.size() != payload.size()) {
      zc::Vector<checked::CheckerDisplayArgument> argumentsValue;
      argumentsValue.add(countArgument(payload.size()));
      argumentsValue.add(countArgument(nodes.size()));
      return failure(FailureKind::CallArgumentCountMismatch, node, zc::mv(argumentsValue));
    }
    zc::Vector<CanonicalConstValue> payloadValues;
    for (size_t index = 0; index < nodes.size(); ++index) {
      const auto argument = nodes[index];
      if (!tree.contains(argument)) return invariant(input.module, node.value);
      auto argumentResult = evalExpr(argument, payload[index], nextDepth);
      if (!argumentResult.is<EvaluatedConstant>()) return argumentResult;
      auto value = zc::mv(argumentResult).get<EvaluatedConstant>();
      if (!sameType(payload[index], value.type)) {
        zc::Vector<checked::CheckerDisplayArgument> argumentsValue;
        argumentsValue.add(typeArgument(payload[index]));
        argumentsValue.add(typeArgument(value.type));
        return failure(FailureKind::TypeMismatch, argument, zc::mv(argumentsValue));
      }
      payloadValues.add(zc::mv(value.value));
    }
    EvaluatedConstant result{
        CanonicalConstValue::enumeration(found.variantDefinition, zc::mv(payloadValues)),
        found.enumType,
        {}};
    auto sized = checkValueSize(result.value, node);
    if (!sized.is<EvaluatedConstant>()) return sized;
    result.value = zc::mv(sized).get<EvaluatedConstant>().value;
    return checkExpected(zc::mv(result), expectedType, node);
  }

  EvaluationResult evaluateIndex(ast::NodeId node, zc::Maybe<identity::SemanticTypeId> expectedType,
                                 uint32_t aggregateDepth) {
    const auto& syntax = tree.node(node);
    const ast::NodeId object(syntax.payload.words[ast::kIndexExpressionObjectWord]);
    const ast::NodeId index(syntax.payload.words[ast::kIndexExpressionIndexWord]);
    if (!tree.contains(object) || !tree.contains(index)) {
      return invariant(input.module, node.value);
    }
    auto objectResult = evalExpr(object, zc::none, aggregateDepth);
    if (!objectResult.is<EvaluatedConstant>()) return objectResult;
    auto objectValue = zc::mv(objectResult).get<EvaluatedConstant>();
    auto lookup = input.semanticTypes.get(objectValue.type);
    if (!lookup.is<type::SemanticTypeLookup>()) return invariant(input.module, node.value);
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<FixedArrayTypeData>()) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    const auto& arrayType = data.get<FixedArrayTypeData>();
    auto indexResult = evalExpr(index, zc::none, aggregateDepth);
    if (!indexResult.is<EvaluatedConstant>()) return indexResult;
    auto indexValue = zc::mv(indexResult).get<EvaluatedConstant>();
    auto indexKind = primitiveKind(indexValue.type);
    if (indexKind == zc::none || !isIntegerKind(ZC_ASSERT_NONNULL(indexKind))) {
      return failure(FailureKind::UnsupportedExpression, node);
    }
    auto integer = decodeInteger(indexValue.value);
    if (integer == zc::none) return invariant(input.module, node.value);
    const auto position = ZC_ASSERT_NONNULL(integer);
    if (position.negative || position.magnitude >= arrayType.length) {
      return failure(FailureKind::IndexOutOfBounds, node);
    }
    auto elements = objectValue.value.elements();
    if (elements == zc::none) return invariant(input.module, node.value);
    const auto values = ZC_ASSERT_NONNULL(elements);
    if (position.magnitude >= values.size()) return invariant(input.module, node.value);
    EvaluatedConstant result{values[position.magnitude].clone(), arrayType.element, {}};
    return checkExpected(zc::mv(result), expectedType, node);
  }

  EvaluationResult evalExprInner(ast::NodeId node, zc::Maybe<identity::SemanticTypeId> expectedType,
                                 uint32_t aggregateDepth);

  EvaluationResult evalExpr(ast::NodeId node, zc::Maybe<identity::SemanticTypeId> expectedType,
                            uint32_t aggregateDepth) {
    if (steps >= input.limits.maxSteps) { return failure(FailureKind::LimitExceeded, node); }
    ++steps;
    return evalExprInner(node, expectedType, aggregateDepth);
  }
};

EvaluationResult Evaluator::evalExprInner(ast::NodeId node,
                                          zc::Maybe<identity::SemanticTypeId> expectedType,
                                          uint32_t aggregateDepth) {
  if (!tree.contains(node)) return invariant(input.module, node.value);
  const auto& syntax = tree.node(node);
  if (scalar_literal::isEmittableScalarLiteral(syntax.kind) ||
      scalar_literal::isUnitValueLiteral(syntax)) {
    return evaluateScalarLiteral(node, expectedType);
  }
  switch (syntax.kind) {
    case ast::SyntaxKind::IdentExpr:
      return evaluateIdentifier(node);
    case ast::SyntaxKind::UnaryExpression:
      return evaluateUnary(node, expectedType, aggregateDepth);
    case ast::SyntaxKind::BinaryExpr:
      return evaluateBinary(node, expectedType, aggregateDepth);
    case ast::SyntaxKind::ArrayLiteral:
      return evaluateArray(node, expectedType, aggregateDepth);
    case ast::SyntaxKind::StructLiteralExpr:
      return evaluateStruct(node, expectedType, aggregateDepth);
    case ast::SyntaxKind::MemberExpression:
      return evaluateMember(node, expectedType, aggregateDepth);
    case ast::SyntaxKind::CallExpression: {
      const ast::NodeId callee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
      if (tree.contains(callee) && tree.node(callee).kind == ast::SyntaxKind::MemberExpression) {
        return evaluateVariantCall(node, callee, expectedType, aggregateDepth);
      }
      return failure(FailureKind::UnsupportedExpression, node);
    }
    case ast::SyntaxKind::IndexExpression:
      return evaluateIndex(node, expectedType, aggregateDepth);
    default:
      return failure(FailureKind::UnsupportedExpression, node);
  }
}

zc::Maybe<identity::DefId> Evaluator::resolvedDefinition(ast::NodeId node, bool preferValue) const {
  bool ambiguous = false;
  zc::Maybe<identity::DefId> result;
  for (const auto& resolution : input.boundModule.bindings().nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) continue;
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::DefinitionBindingTarget>()) continue;
    if (result != zc::none) {
      ambiguous = true;
      continue;
    }
    result = target.get<binder::DefinitionBindingTarget>().definition;
  }
  if (ambiguous) return zc::none;
  if (result != zc::none) return result;
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind != ast::SyntaxKind::IdentExpr) return zc::none;
  const auto name = tree.ident(ast::IdentId(syntax.payload.words[ast::kIdentExprNameWord]));
  for (const auto& entry : input.boundModule.definitions().definitions()) {
    if (entry.record.name() != name) continue;
    bool matches = false;
    if (preferValue) {
      matches = entry.record.kind() == identity::DefinitionKind::Constant ||
                entry.record.kind() == identity::DefinitionKind::Static;
    } else {
      matches = entry.record.kind() == identity::DefinitionKind::Enum;
    }
    if (!matches) continue;
    if (result != zc::none) return zc::none;
    result = entry.definition;
  }
  return result;
}

}  // namespace

EvaluationResult evaluate(const EvaluationInput& input) {
  if (!input.semanticContext.isValid() ||
      input.identities.semanticContext() != input.semanticContext ||
      input.semanticTypes.context() != input.semanticContext ||
      input.boundModule.semanticContext() != input.semanticContext ||
      input.boundModule.module() != input.module ||
      !input.boundModule.tree().contains(input.expression)) {
    zc::Vector<signature::CheckerVerificationFailure> failures;
    failures.add(signature::CheckerVerificationFailure(signature::detail::checkerInvariant(
        signature::CheckerInvariantKind::InputReceiptMismatch, input.module, 0)));
    return EvaluationInvariant{zc::mv(failures)};
  }
  Evaluator evaluator(input);
  auto result = evaluator.evalExpr(input.expression, input.expectedType, 0);
  if (!result.is<EvaluatedConstant>()) return result;
  auto evaluated = zc::mv(result).get<EvaluatedConstant>();
  ZC_IF_SOME(expected, input.expectedType) {
    if (!sameType(expected, evaluated.type)) {
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(typeArgument(expected));
      arguments.add(typeArgument(evaluated.type));
      return failure(FailureKind::TypeMismatch, input.expression, zc::mv(arguments));
    }
  }
  evaluated.directDependencies = zc::mv(evaluator.dependencies);
  return evaluated;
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

}  // namespace zomlang::compiler::checker::constant_evaluation
