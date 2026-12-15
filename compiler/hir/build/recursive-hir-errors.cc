// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/type/error-union-type.h"

namespace zomlang::compiler::hir::detail {

bool sameErrorUnionResiduals(const type::semantic::ErrorUnionShape& left,
                             const type::semantic::ErrorUnionShape& right) {
  if (left.residuals.size() != right.residuals.size()) return false;
  for (const auto& residual : left.residuals) {
    const auto tag = right.tagFor(residual.type);
    if (tag == zc::none || ZC_ASSERT_NONNULL(tag) != residual.tag) return false;
  }
  return true;
}

bool HirBuildContext::RecursiveBodyBuilder::raising() const {
  return function.successType != zc::none && function.raisesType != zc::none;
}

identity::SemanticTypeId HirBuildContext::RecursiveBodyBuilder::successComponent() const {
  if (function.successType == zc::none) return {};
  return ZC_ASSERT_NONNULL(function.successType);
}

identity::SemanticTypeId HirBuildContext::RecursiveBodyBuilder::raisesComponent() const {
  if (function.raisesType == zc::none) return {};
  return ZC_ASSERT_NONNULL(function.raisesType);
}

zc::Maybe<type::semantic::ErrorUnionShape> HirBuildContext::RecursiveBodyBuilder::enclosingShape()
    const {
  if (!raising()) return zc::none;
  return type::semantic::flattenErrorUnionShape(context.checkedTypes, successComponent(),
                                                raisesComponent());
}

bool HirBuildContext::RecursiveBodyBuilder::acceptableReturnValue(
    ast::NodeId valueSource, identity::SemanticTypeId valueType) const {
  if (!valueType.isValid()) return false;
  if (!raising()) return valueType == function.resultType;
  if (valueType == successComponent()) return true;
  const auto shape = enclosingShape();
  if (shape == zc::none) return false;
  // A single residual alternative is a direct component of the carrier.
  if (ZC_ASSERT_NONNULL(shape).tagFor(valueType) != zc::none) return true;
  // Every other union-typed value must carry a verified error-union role whose
  // success component matches this callable and whose residual set fits the
  // enclosing raises effect. This rejects ordinary unions even when their
  // alternatives equal a carrier that appears elsewhere in the module.
  ZC_IF_SOME(entry, checked.errorUnionShapes().entryFor(valueSource)) {
    const auto& fact = entry.value;
    if (fact.valueType != valueType || fact.successType != successComponent()) return false;
    const auto valueShape = type::semantic::flattenErrorUnionShape(
        context.checkedTypes, fact.successType, fact.residualType);
    if (valueShape == zc::none) return false;
    for (const auto& residual : ZC_ASSERT_NONNULL(valueShape).residuals) {
      if (ZC_ASSERT_NONNULL(shape).tagFor(residual.type) == zc::none) return false;
    }
    return true;
  }
  return false;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::lowerReturnValue(ast::NodeId anchor,
                                                                  ast::NodeId valueSource) {
  const auto valueType = nodeType(valueSource);
  if (!raising()) {
    if (valueType != function.resultType) return {};
    return expression(valueSource);
  }
  if (!acceptableReturnValue(valueSource, valueType)) return {};
  if (valueType == function.resultType) return expression(valueSource);
  // Allocate the construction before its value so every HIR edge points
  // forward in node order.
  const auto tagType = primitive(type::semantic::PrimitiveKind::I32);
  const auto predicateType = primitive(type::semantic::PrimitiveKind::Bool);
  if (!tagType.isValid() || !predicateType.isValid()) return {};
  const auto construction = output.allocNode(anchor);
  const auto value = expression(valueSource);
  if (!value.isValid()) return {};
  output.add(HirErrorUnionConstructionExpression{construction, value, function.resultType,
                                                 valueType, successComponent(), raisesComponent(),
                                                 tagType, predicateType, span(valueSource)});
  return construction;
}

ast::NodeId HirBuildContext::RecursiveBodyBuilder::tailReturnExpression(ast::NodeId block) const {
  if (!raising()) return {};
  // Only a genuine semicolon-less block tail is a return value; the parser
  // admits this form in expression blocks, never as a discarded statement.
  const auto value = tree.blockTailExpression(block);
  if (!value) return {};
  if (!acceptableReturnValue(value, nodeType(value))) return {};
  return value;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::tailReturn(ast::NodeId item,
                                                            ast::NodeId valueSource) {
  const auto ret = output.allocNode(item);
  const auto value = lowerReturnValue(item, valueSource);
  if (!value.isValid()) return {};
  output.add(HirReturnStatement{ret, function.resultType, value, span(valueSource)});
  return ret;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::errorOperator(ast::NodeId source,
                                                               identity::SemanticTypeId type) {
  const auto entry = checked.errorOperators().entryFor(source);
  if (entry == zc::none) return {};
  const auto& fact = ZC_ASSERT_NONNULL(entry).value;
  if (fact.node != source || fact.successType != type) return {};
  const auto operandSource = child(source, ast::kPostfixExpressionOperandWord);
  if (!tree.contains(operandSource) || nodeType(operandSource) != fact.operandType) return {};
  const auto sourceShape = type::semantic::errorUnionShapeOfType(
      context.checkedTypes, fact.operandType, fact.successType);
  const auto declaredShape = type::semantic::flattenErrorUnionShape(
      context.checkedTypes, fact.successType, fact.residualType);
  if (sourceShape == zc::none || declaredShape == zc::none ||
      !sameErrorUnionResiduals(ZC_ASSERT_NONNULL(sourceShape), ZC_ASSERT_NONNULL(declaredShape))) {
    return {};
  }
  if (fact.kind == checker::checked::ErrorOperatorKind::Propagate) {
    // `?!` is legal only when the enclosing callable declares the raises
    // effect the checker accepted the residual against. A residual union is
    // accepted when every alternative fits the enclosing raises set.
    if (!raising() || fact.enclosingRaises == zc::none ||
        ZC_ASSERT_NONNULL(fact.enclosingRaises) != raisesComponent() ||
        !type::semantic::residualAcceptedByRaises(context.checkedTypes, fact.residualType,
                                                  raisesComponent())) {
      return {};
    }
  } else if (fact.kind != checker::checked::ErrorOperatorKind::ForcedUnwrap) {
    return {};
  }
  const auto tagType = primitive(type::semantic::PrimitiveKind::I32);
  const auto predicateType = primitive(type::semantic::PrimitiveKind::Bool);
  if (!tagType.isValid() || !predicateType.isValid()) return {};
  const auto node = output.allocNode(source);
  const auto operand = expression(operandSource);
  if (!operand.isValid()) return {};
  output.add(HirErrorOperatorExpression{node, operand, fact.kind, type, fact.operandType,
                                        fact.residualType, tagType, predicateType, span(source)});
  return node;
}

}  // namespace zomlang::compiler::hir::detail
