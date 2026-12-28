// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstddef>
#include <cstdint>

#include "compiler/ast/tree.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/one-of.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::constant_evaluation {

/// \brief Fixed deterministic evaluation budgets pinned for Milestone 2.
inline constexpr uint64_t kMaximumEvaluationSteps = 1048576;
inline constexpr uint32_t kMaximumAggregateNestingDepth = 64;
inline constexpr size_t kMaximumEncodedValueBytes = 1024 * 1024;
inline constexpr uint64_t kMaximumDependencyGraphNodes = 4096;
inline constexpr uint64_t kMaximumDependencyGraphEdges = 262144;
inline constexpr uint64_t kMaximumDependencyClosureEntries = 524288;

struct EvaluationLimits final {
  uint64_t maxSteps = kMaximumEvaluationSteps;
  uint32_t maxAggregateDepth = kMaximumAggregateNestingDepth;
  size_t maxEncodedValueBytes = kMaximumEncodedValueBytes;
  uint64_t maxDependencyGraphNodes = kMaximumDependencyGraphNodes;
  uint64_t maxDependencyGraphEdges = kMaximumDependencyGraphEdges;
  uint64_t maxDependencyClosureEntries = kMaximumDependencyClosureEntries;

  ZC_NODISCARD static EvaluationLimits defaults() noexcept { return EvaluationLimits{}; }
};

/// \brief Resolves source type syntax and visible definitions for evaluation.
class EvaluationProvider {
public:
  virtual ~EvaluationProvider() noexcept(false) = default;

  /// \brief Resolves a source type expression; none leaves caller diagnostics intact.
  ZC_NODISCARD virtual zc::Maybe<identity::SemanticTypeId> resolveSourceType(
      ast::NodeId typeSyntax) = 0;

  /// \brief Finds the visible semantic signature of a definition, if any.
  ZC_NODISCARD virtual zc::Maybe<const signature::SemanticSignature&> lookupSignature(
      identity::DefId definition) = 0;
};

struct EvaluationInput final {
  identity::SemanticContextBrand semanticContext;
  identity::ModuleId module;
  const CheckerBoundModuleView& boundModule;
  const CheckerIdentityAuthority& identities;
  type::SemanticTypeStore& semanticTypes;
  ast::NodeId expression;
  zc::Maybe<identity::SemanticTypeId> expectedType;
  EvaluationProvider& provider;
  EvaluationLimits limits = EvaluationLimits::defaults();
};

enum class FailureKind : uint8_t {
  LimitExceeded,
  ArrayLengthMismatch,
  IndexOutOfBounds,
  LiteralOutOfRange,
  ArithmeticFailure,
  InvalidBinaryOperands,
  InvalidComparisonOperands,
  InvalidUnaryOperands,
  ArrayElementTypeMismatch,
  TypeMismatch,
  UnknownStructField,
  MissingStructField,
  DuplicateStructField,
  MemberNotFound,
  CallArgumentCountMismatch,
  UnsupportedExpression,
  BinarySemanticsUnavailable,
  TypeResolutionFailed
};

struct EvaluationFailure final {
  FailureKind kind;
  ast::NodeId primaryNode;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
};

struct EvaluationInvariant final {
  zc::Vector<signature::CheckerVerificationFailure> failures;
};

struct EvaluatedConstant final {
  signature::CanonicalConstValue value;
  identity::SemanticTypeId type;
  zc::Vector<identity::DefId> directDependencies;
};

using EvaluationResult = zc::OneOf<EvaluatedConstant, EvaluationFailure, EvaluationInvariant>;

/// \brief Evaluates one closed constant initializer under deterministic budgets.
ZC_NODISCARD EvaluationResult evaluate(const EvaluationInput& input);

/// \brief Builds the canonical checked fact for one already emitted scalar literal.
ZC_NODISCARD checked::ConstantFactMap::Entry evaluateScalar(
    identity::DefId definition, ast::NodeId expression, const checked::CheckedLiteralFact& literal);

/// \brief Domain-separated digest of one canonical constant value.
ZC_NODISCARD zc::Maybe<identity::Sha256Digest> valueDigest(
    const signature::CanonicalConstValue& value, identity::ModuleId module,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes);

/// \brief Detects zero divisors in a checked closed integer operation.
bool hasInvalidIntegerDivisor(PrimitiveOperation operation,
                              const checked::CanonicalConstValue& divisor);

}  // namespace zomlang::compiler::checker::constant_evaluation
