// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/checker/facts/constant-evaluation.h"
#include "zc/core/array.h"
#include "zc/core/common.h"

namespace zomlang::compiler::checker::constant_evaluation {

namespace detail {
struct IntValue;
}  // namespace detail

checked::CheckerDisplayArgument typeArgument(identity::SemanticTypeId type);
checked::CheckerDisplayArgument countArgument(uint64_t count);
checked::CheckerDisplayArgument operatorArgument(PrimitiveOperation operation);
checked::CheckerDisplayArgument definitionArgument(identity::DefId definition);
checked::CheckerDisplayArgument identifierArgument(identity::SemanticIdentifier identifier);
bool sameType(identity::SemanticTypeId left, identity::SemanticTypeId right) noexcept;
bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept;

struct StructField final {
  identity::DefId definition;
  identity::SemanticIdentifier name;
  identity::SemanticTypeId type;
};

EvaluatedConstant scratchConstant();

EvaluatedConstant makeSymbolicConstant(identity::SemanticTypeId type, uint32_t slot,
                                       zc::Maybe<signature::CanonicalConstValue> mirror = zc::none);

/// \brief Explicit tri-state result of folding a runtime constant mirror.
///
/// Arithmetic failures never collapse into Unknown: Unknown only means that
/// one operand lacks a known mirror and no statically provable trap fired.
enum class ConstantMirrorStatus : uint8_t { KnownValue, Unknown, ArithmeticFailure };

/// \brief Tri-state result of folding a unary runtime constant mirror.
struct UnaryConstantMirror final {
  ConstantMirrorStatus status = ConstantMirrorStatus::Unknown;
  zc::Maybe<signature::CanonicalConstValue> mirror;
};

/// \brief Folds a unary operation, preserving arithmetic failures explicitly.
UnaryConstantMirror constantUnaryMirror(PrimitiveOperation operation,
                                        const EvaluatedConstant& operand,
                                        type::semantic::PrimitiveKind kind);

/// \brief Evaluates one integer operation, rejecting traps and overflow.
EvaluationResult evaluateIntegerArithmetic(PrimitiveOperation operation, detail::IntValue left,
                                           detail::IntValue right,
                                           type::semantic::PrimitiveKind kind, ast::NodeId node);

/// \brief Tri-state result of folding a binary runtime constant mirror.
struct BinaryConstantMirror final {
  ConstantMirrorStatus status = ConstantMirrorStatus::Unknown;
  zc::Maybe<signature::CanonicalConstValue> mirror;
};

/// \brief Folds a binary operation, preserving arithmetic failures explicitly.
BinaryConstantMirror binaryConstantMirror(PrimitiveOperation operation,
                                          const EvaluatedConstant& left,
                                          const EvaluatedConstant& right,
                                          type::semantic::PrimitiveKind kind, ast::NodeId node);

/// \brief Detects positive or negative floating-point zero divisors.
bool hasInvalidFloatDivisor(PrimitiveOperation operation,
                            const checked::CanonicalConstValue& divisor);

/// \brief True when a value is constant or carries a known runtime mirror.
bool constantKnown(const EvaluatedConstant& value) noexcept;

/// \brief Builds a checked constant mirror for a symbolic array aggregate.
zc::Maybe<signature::CanonicalConstValue> arrayConstantMirror(
    zc::ArrayPtr<const EvaluatedConstant> elements, const EvaluationInput& input);

/// \brief Builds a checked constant mirror for a symbolic struct aggregate.
zc::Maybe<signature::CanonicalConstValue> structConstantMirror(
    zc::ArrayPtr<const StructField> fields,
    zc::ArrayPtr<const zc::Maybe<EvaluatedConstant>> fieldValues, const EvaluationInput& input);

/// \brief Builds a checked constant mirror for a symbolic enum payload.
zc::Maybe<signature::CanonicalConstValue> enumVariantConstantMirror(
    identity::DefId variant, zc::ArrayPtr<const EvaluatedConstant> payload,
    const EvaluationInput& input);

zc::Maybe<identity::SemanticTypeId> internPrimitiveType(type::SemanticTypeStore& semanticTypes,
                                                        type::semantic::PrimitiveKind kind);

zc::Maybe<identity::SemanticTypeId> internFixedArrayType(type::SemanticTypeStore& semanticTypes,
                                                         identity::SemanticTypeId element,
                                                         uint64_t length);

zc::Maybe<identity::SemanticTypeId> internNominalType(type::SemanticTypeStore& semanticTypes,
                                                      identity::DefId definition);

}  // namespace zomlang::compiler::checker::constant_evaluation

namespace zomlang::compiler::checker::constant_evaluation::detail {

using signature::CanonicalConstValue;
using signature::CanonicalInteger;
using signature::IntegerSign;
using PrimitiveKind = type::semantic::PrimitiveKind;

struct IntValue final {
  bool negative = false;
  uint64_t magnitude = 0;
};

struct FloatValue final {
  bool is32 = false;
  uint64_t bits = 0;
};

bool isIntegerKind(PrimitiveKind kind) noexcept;
bool isSignedKind(PrimitiveKind kind) noexcept;
bool isFloatKind(PrimitiveKind kind) noexcept;
unsigned integerWidth(PrimitiveKind kind) noexcept;
IntValue normalized(IntValue value) noexcept;
zc::Maybe<IntValue> decodeInteger(const CanonicalConstValue& value);
bool fitsInteger(IntValue value, PrimitiveKind kind) noexcept;
CanonicalConstValue encodeInteger(IntValue value);
uint64_t widthMask(unsigned width) noexcept;
uint64_t toBits(IntValue value, unsigned width) noexcept;
IntValue fromBits(uint64_t bits, unsigned width, bool signedKind) noexcept;
bool addMagnitude(uint64_t left, uint64_t right, uint64_t& result) noexcept;
bool mulMagnitude(uint64_t left, uint64_t right, uint64_t& result) noexcept;
bool addIntegers(IntValue left, IntValue right, IntValue& result) noexcept;
bool multiplyIntegers(IntValue left, IntValue right, IntValue& result) noexcept;
bool compareIntegers(IntValue left, IntValue right) noexcept;
bool equalIntegers(IntValue left, IntValue right) noexcept;
bool isFiniteFloat(bool is32, uint64_t bits) noexcept;
double floatToDouble(bool is32, uint64_t bits) noexcept;
zc::Maybe<FloatValue> doubleToFloat(bool is32, double value);

}  // namespace zomlang::compiler::checker::constant_evaluation::detail
