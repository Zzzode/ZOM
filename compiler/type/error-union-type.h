// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/common.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::type::semantic {

/// \brief One residual alternative of a canonical error-union shape.
///
/// `tag` is the canonical non-zero tag assigned to `type` (RFC 0006): tags are
/// consecutive from one in unsigned bytewise order of the alternative's
/// canonical `SemanticTypeKey`, independent of source order or local `TypeId`
/// numeric value.
struct ErrorUnionResidual final {
  identity::SemanticTypeId type;
  uint32_t tag;
};

/// \brief Canonical flattened residual alternatives of one error-union shape.
///
/// Tag zero is always the success component; `residuals` lists tags `1..n`.
struct ErrorUnionShape final {
  identity::SemanticTypeId success;
  zc::Vector<ErrorUnionResidual> residuals;

  /// \brief Returns the canonical tag of `alternative`, or none when the type
  /// is not a residual alternative of this shape.
  ZC_NODISCARD zc::Maybe<uint32_t> tagFor(identity::SemanticTypeId alternative) const noexcept;
};

/// \brief Flattens the `raises` component into canonical residual alternatives.
///
/// A union `raises` component contributes each alternative; any other type
/// contributes exactly itself. The result deduplicates by semantic identity and
/// sorts by the canonical key's unsigned bytewise order. Returns none when a
/// component is absent from the store or the residual set is empty.
ZC_NODISCARD zc::Maybe<ErrorUnionShape> flattenErrorUnionShape(const SemanticTypeStore& store,
                                                               identity::SemanticTypeId success,
                                                               identity::SemanticTypeId raises);

/// \brief Returns the canonical error-union shape of `type`.
///
/// `type` must be a union containing `success`; every other alternative is a
/// residual sorted into canonical tag order. Returns none otherwise.
ZC_NODISCARD zc::Maybe<ErrorUnionShape> errorUnionShapeOfType(const SemanticTypeStore& store,
                                                              identity::SemanticTypeId type,
                                                              identity::SemanticTypeId success);

/// \brief Returns the canonical `success | raises` union identity.
///
/// Flattens nested unions, deduplicates, sorts by canonical key, and interns
/// the resulting union into `store`. Returns none when canonicalization or
/// interning fails or fewer than two distinct alternatives remain.
ZC_NODISCARD zc::Maybe<identity::SemanticTypeId> canonicalErrorUnionType(
    SemanticTypeStore& store, identity::SemanticTypeId success, identity::SemanticTypeId raises);

/// \brief Returns true when `type` is exactly `expectation` or a union whose
/// alternatives are all members of `expectation`'s alternative set.
///
/// This validates a shaped return value or operator operand against the
/// enclosing canonical error-union contract without assuming source order.
ZC_NODISCARD bool errorUnionAlternativesContained(const SemanticTypeStore& store,
                                                  identity::SemanticTypeId type,
                                                  identity::SemanticTypeId expectation);

/// \brief Returns true when a residual type is accepted by a raises effect.
///
/// A residual is accepted when it equals `raises`, when it is one alternative
/// of a union `raises`, or when it is itself a union whose every alternative
/// is accepted. The last case permits subset-to-superset `?!` propagation
/// (`E1 | E2` into `E1 | E2 | E3`).
ZC_NODISCARD bool residualAcceptedByRaises(const SemanticTypeStore& store,
                                           identity::SemanticTypeId residual,
                                           identity::SemanticTypeId raises);

}  // namespace zomlang::compiler::type::semantic
