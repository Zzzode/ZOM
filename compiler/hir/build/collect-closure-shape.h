// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/build/hir-build-context.h"

namespace zomlang::compiler::hir::detail {

struct ClosureSequentialBindingAnchor {
  ast::NodeId declarator;
  ast::NodeId pattern;
  ast::NodeId initializer;
  ast::NodeId bindLeft;
  ast::NodeId bindRight;
};

/// Structural nodes of a sequential-local block: one or more leading let
/// bindings, each with a binary identifier initializer, followed by a binary
/// return. Closure-local only, so the shared functionReturnShape classifier
/// stays unchanged; both the block-body function expression and the block-body
/// lambda reach it through their own body word. Every field stays defaulted
/// when the layout does not match, and the `matched` flag tells the caller to
/// ignore the result.
struct ClosureSequentialProbe {
  bool matched = false;
  ast::NodeId body;
  ast::NodeId returnStatement;
  ast::NodeId returnValue;
  zc::Vector<ClosureSequentialBindingAnchor> bindings;
};

struct HirBuildContext::ScalarClosureShape final {
  ScalarClosureShape(bool hasParameters, bool isFunctionExpression, size_t count)
      : parameterClosure(hasParameters),
        closureIsFunctionExpression(isFunctionExpression),
        closureParameterCount(count) {}

  const bool parameterClosure;
  const bool closureIsFunctionExpression;
  const size_t closureParameterCount;
  bool parameterArithmetic = false;
  size_t parameterArithmeticLeftIndex = 0;
  size_t parameterArithmeticRightIndex = 0;
  bool parameterLiteralArithmetic = false;
  ast::NodeId parameterLiteralNode;
  ast::NodeId parameterLiteralLeafNode;
  size_t parameterLiteralParameterIndex = 0;
  bool parameterUnaryClosure = false;
  ast::NodeId parameterUnaryNode;
  ast::NodeId parameterUnaryOperandNode;
  bool parameterNestedClosure = false;
  ast::NodeId parameterNestedOuterNode;
  ast::NodeId parameterNestedInnerNode;
  bool parameterNestedInnerOnLeft = false;
  size_t parameterNestedLeftIndex = 0;
  size_t parameterNestedRightIndex = 0;
  bool parameterNestedParameterOuter = false;
  size_t parameterNestedOuterIndex = 0;
  bool parameterSequentialClosure = false;
  ClosureSequentialProbe closureSequentialProbe;
  size_t sequentialReturnLocalBindingIndex = 0;
  ast::NodeId sequentialReturnLocalNode;
  bool sequentialReturnOtherIsParameter = false;
  ast::NodeId sequentialReturnOtherNode;
  bool sequentialReturnOtherOnLeft = false;
  ast::NodeId closureValue;
  size_t returnedClosureParameter = 0;
  ir::CompactSpan closureValueSpan{};

  zc::Maybe<PendingFunctionShape> materialize(
      const HirBuildContext& context, const binder::MaterializedClosureDefinitionEntry& closure,
      const checker::signature::CallableSignature& closureCallable,
      zc::Vector<HirParameter>& closureParameters) const;
};

}  // namespace zomlang::compiler::hir::detail
