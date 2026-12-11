// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/ast/tree.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/common.h"
#include "zc/core/one-of.h"

namespace zomlang::compiler::checker::scalar_literal {

/// \brief Complete input for canonical scalar-literal fact production.
struct FactEmissionInput final {
  identity::SemanticContextBrand semanticContext;
  identity::ModuleId module;
  const ast::Tree& tree;
  ast::NodeId node;
  const checked::CheckedNodeKey& checkedNode;
  const identity::SourceFileKey& source;
  const CheckerIdentityAuthority& identities;
  type::SemanticTypeStore& semanticTypes;
  /// \brief Closed target type the literal unifies with at its coercion site.
  ///
  /// A numeric literal is polymorphic until a site supplies a closed integer or
  /// float target: an annotated initializer, a return type, a typed binary
  /// operand, a call parameter, or an assignment storage type. A fixed-width
  /// hint range-checks the magnitude and types the literal as that primitive;
  /// an out-of-range literal is rejected with ZOM4077. No hint (or a hint of a
  /// different primitive class) keeps the default i32/f64 typing. The hint is
  /// only a literal-typing input, never a value coercion: a non-literal value
  /// still gets ZOM4009.
  zc::Maybe<identity::SemanticTypeId> expectedType;
};

/// \brief The orthogonal node-type and literal facts for one accepted scalar literal.
struct EmittedFacts final {
  checked::NodeTypeMap::Entry nodeType;
  checked::LiteralFactMap::Entry literal;
};

using FactEmissionResult = zc::OneOf<EmittedFacts, checked::CheckedFactsSourceRejected,
                                     checked::CheckedFactsInvariantRejected>;

/// \brief Whether `kind` is a scalar literal the emitter below can produce facts for.
///
/// Callers must gate on this before calling `FactEmitter::emit`: the emitter treats an
/// unaccepted kind as a compiler invariant, which is the wrong rail for source the
/// checker simply has no semantic contract for yet.
ZC_NODISCARD bool isEmittableScalarLiteral(ast::SyntaxKind kind) noexcept;

/// \brief Whether the expression spells the Unit value.
ZC_NODISCARD bool isUnitValueLiteral(const ast::Node& syntax) noexcept;

/// \brief The primitive kind a scalar literal contributes as a binary operand,
/// or none for literals that do not name a primitive operand type (string,
/// unit, null).
///
/// Integer literals default to `i32` when no annotation context narrows them;
/// that default is the sound choice for an ill-typed-operator classification,
/// since `true + 1` and friends are ill-typed regardless of the exact integer
/// width.
ZC_NODISCARD zc::Maybe<type::semantic::PrimitiveKind> scalarLiteralPrimitiveKind(
    ast::SyntaxKind kind) noexcept;

/// \brief Parses the integer value of an integer-literal AST node.
///
/// Returns the canonical integer value when `node` is an `IntLiteral` whose
/// text parses and whose magnitude fits the fixed-width integer range the
/// literal parser admits (up to u64); returns none for a non-integer node, a
/// malformed literal, or an out-of-range magnitude. Callers that need a
/// source diagnostic on none keep their own fail-closed drain.
ZC_NODISCARD zc::Maybe<signature::CanonicalInteger> integerLiteralNodeValue(const ast::Tree& tree,
                                                                            ast::NodeId node);

/// \brief Produces canonical scalar-literal facts for signature and body checking.
class FactEmitter final {
public:
  ZC_NODISCARD static FactEmissionResult emit(const FactEmissionInput& input);
};

}  // namespace zomlang::compiler::checker::scalar_literal
