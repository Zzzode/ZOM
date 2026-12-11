// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/tree.h"

namespace zomlang::compiler::ast {

/// \brief Returns the syntactic decimal selector of a dot projection.
///
/// A dot projection ends at its selector; a bracket access includes the
/// closing bracket after its index expression. The parser gives each form
/// these source boundaries when constructing IndexExpression.
inline NodeId tupleProjectionIndex(const Tree& tree, NodeId node) noexcept {
  if (!tree.contains(node)) return {};
  const auto& expression = tree.node(node);
  if (expression.kind != SyntaxKind::IndexExpression || !expression.range.isValid()) return {};
  const NodeId index(expression.payload.words[kIndexExpressionIndexWord]);
  if (!tree.contains(index)) return {};
  const auto& selector = tree.node(index);
  if (selector.kind != SyntaxKind::IntLiteral ||
      selector.range.getEnd() != expression.range.getEnd()) {
    return {};
  }
  return index;
}

}  // namespace zomlang::compiler::ast
