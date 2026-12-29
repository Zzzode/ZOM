// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/tuple-projection.h"
#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

namespace {

using ast::SyntaxKind;
using checker::PrimitiveOperation;
using checker::checked::CanonicalConstValue;
using type::semantic::PrimitiveKind;

bool identityDispatch(const checker::dispatch::DispatchFact& plan, identity::SemanticTypeId type) {
  return plan.successType == type && plan.resultType == type && plan.raises == zc::none &&
         plan.resultTransform.variant().is<checker::dispatch::IdentityResultTransform>();
}

zc::Maybe<PrimitiveOperation> primitiveOperation(const checker::dispatch::DispatchFact& plan,
                                                 identity::SemanticTypeId type, size_t arguments) {
  const auto& target = plan.target.variant();
  if (!identityDispatch(plan, type) || plan.receiver != zc::none ||
      plan.substitutions != zc::none || plan.witnesses != zc::none ||
      plan.arguments.size() != arguments || !target.is<checker::dispatch::PrimitiveTarget>()) {
    return zc::none;
  }
  return target.get<checker::dispatch::PrimitiveTarget>().operation;
}

}  // namespace

zc::Maybe<const checker::dispatch::DispatchFact&> HirBuildContext::RecursiveBodyBuilder::dispatch(
    ast::NodeId source) const {
  ZC_IF_SOME(key, context.checkedNodeKey(tree, source)) {
    ZC_IF_SOME(index, context.findDispatchFact(key)) {
      const auto& row = context.dispatchRows[index];
      if (row.owner == function.definition ||
          (closureDispatchOwner != zc::none && row.owner == closureDispatchOwner)) {
        return row.fact;
      }
    }
  }
  return zc::none;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::expression(ast::NodeId source) {
  if (!tree.contains(source)) return {};
  const auto kind = tree.node(source).kind;
  const auto type = nodeType(source);
  if (kind == SyntaxKind::IndexExpression) {
    if (ast::tupleProjectionIndex(tree, source)) return tupleProjection(source, type);
    ZC_IF_SOME(reference, place(source)) { return readPlace(source, reference); }
    ZC_IF_SOME(value, projectedConstant(source, type)) {
      return constant(source, type, zc::mv(value), span(source));
    }
    const auto object = child(source, ast::kIndexExpressionObjectWord);
    ZC_IF_SOME(parameterId, resolvedCallableParameter(bindingsMetadata, object)) {
      if (parameter(parameterId) != zc::none &&
          context.bound.definitions().closureDefinition(function.definition) == zc::none) {
        const auto element = checked.places().entryFor(source);
        if (element == zc::none || !ZC_ASSERT_NONNULL(element).value.movable) return {};
      }
    }
    return projectedPlace(source, type);
  }
  if (kind == SyntaxKind::IdentExpr &&
      hirType<type::semantic::FunctionTypeData>(context.checkedTypes, type) != zc::none &&
      resolvedDefinition(bindingsMetadata, source) != zc::none) {
    return functionAddress(source, type);
  }
  if (kind == SyntaxKind::MemberExpression) {
    const auto access = static_cast<ast::MemberAccessKind>(
        tree.node(source).payload.words[ast::kMemberExpressionAccessWord]);
    if (access == ast::MemberAccessKind::Qualified) return enumValue(source, type);
    if (checked.members().entryFor(source) == zc::none) {
      const auto length = staticLength(source, type);
      if (length.isValid()) return length;
    }
    ZC_IF_SOME(value, projectedConstant(source, type)) {
      return constant(source, type, zc::mv(value), span(source));
    }
  }
  if (kind == SyntaxKind::IdentExpr) {
    ZC_IF_SOME(binding, moduleBindingAt(source)) {
      if (binding.kind == identity::DefinitionKind::Constant) {
        if (binding.type != type || binding.constant == zc::none) return {};
        return constant(source, type, ZC_ASSERT_NONNULL(binding.constant).clone(), span(source));
      }
    }
  }
  if (kind == SyntaxKind::IdentExpr || kind == SyntaxKind::ThisExpr ||
      kind == SyntaxKind::MemberExpression) {
    return placeExpression(source);
  }
  if (!supportsValueType(type, source)) return {};
  if (isScalarLiteral(kind) || checker::scalar_literal::isUnitValueLiteral(tree.node(source))) {
    return literal(source, type);
  }
  switch (kind) {
    case SyntaxKind::FunctionExpression:
    case SyntaxKind::LambdaExpression:
      return closureAddress(source, type);
    case SyntaxKind::BinaryExpr:
      return binary(source, type);
    case SyntaxKind::UnaryExpression:
      return unary(source, type);
    case SyntaxKind::PostfixExpression:
      if (checked.errorOperators().entryFor(source) != zc::none) {
        return errorOperator(source, type);
      }
      return updateValue(source, type);
    case SyntaxKind::CastExpression: {
      const auto entry = checked.casts().entryFor(source);
      if (entry == zc::none) return {};
      const auto& conversion = ZC_ASSERT_NONNULL(entry).value;
      if (conversion.mode != checker::checked::CastMode::Guaranteed || conversion.result != type ||
          conversion.target != type) {
        return {};
      }
      using checker::checked::CastKind;
      const auto input = child(source, ast::kCastExpressionExprWord);
      if ((conversion.kind == CastKind::IntegerWiden ||
           conversion.kind == CastKind::PointerIdentity) &&
          conversion.source == type) {
        return expression(input);
      }
      if (conversion.kind == CastKind::RawMutToConst ||
          conversion.kind == CastKind::ReferenceToRawConst ||
          conversion.kind == CastKind::ReferenceToRawMutable ||
          conversion.kind == CastKind::RawPointerReinterpret) {
        const auto node = output.allocNode(source);
        ZC_IF_SOME(middle, conversion.mutableRawIntermediate) {
          const auto first = output.allocNode({});
          const auto operand = expression(input);
          if (!operand.isValid()) return {};
          output.add(HirPointerCastExpression{first, operand, conversion.source, middle,
                                              CastKind::ReferenceToRawMutable, span(source)});
          output.add(HirPointerCastExpression{node, first, middle, type, CastKind::RawMutToConst,
                                              span(source)});
          return node;
        }
        const auto operand = expression(input);
        if (!operand.isValid()) return {};
        output.add(HirPointerCastExpression{node, operand, conversion.source, type, conversion.kind,
                                            span(source)});
        return node;
      }
      ZC_IF_SOME(value, context.lowerLiteralFloatCast(source, type)) {
        return constant(source, type, zc::mv(value), span(source));
      }
      return {};
    }
    case SyntaxKind::ConditionalExpr:
      return conditional(source, type);
    case SyntaxKind::MatchExpr:
      return match(source, type);
    case SyntaxKind::StructLiteralExpr:
    case SyntaxKind::ArrayLiteral:
      return aggregate(source, type);
    case SyntaxKind::TupleLiteral:
      return tupleAggregate(source, type);
    case SyntaxKind::CallExpression:
      return call(source, type);
    case SyntaxKind::ScopeExpression:
    case SyntaxKind::UnsafeBlockExpr:
      return scopeExpression(source, type, kind == SyntaxKind::UnsafeBlockExpr);
    default:
      return {};
  }
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::constant(ast::NodeId source,
                                                          identity::SemanticTypeId type,
                                                          CanonicalConstValue value,
                                                          ir::CompactSpan valueSpan) {
  const auto node = output.allocNode(source);
  output.add(
      HirScalarLiteralExpression{node, type, zc::mv(value), HirValueCategory::Value, valueSpan});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::literal(ast::NodeId source,
                                                         identity::SemanticTypeId type) {
  ZC_IF_SOME(entry, checked.literals().entryFor(source)) {
    if (entry.value.type == type) {
      return constant(source, type, entry.value.literal.clone(), span(source));
    }
  }
  return {};
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::staticLength(ast::NodeId source,
                                                              identity::SemanticTypeId type) {
  const auto object = child(source, ast::kMemberExpressionObjectWord);
  const auto binding = resolvedOwnerLocal(bindingsMetadata, object);
  if (binding == zc::none) return {};
  const auto value = local(ZC_ASSERT_NONNULL(binding));
  if (value == zc::none || !ZC_ASSERT_NONNULL(value).declarator) return {};
  const auto declaration = ZC_ASSERT_NONNULL(value).declarator;
  const auto pattern = child(declaration, ast::kVariableDeclaratorPatternWord);
  const auto initializer = child(declaration, ast::kVariableDeclaratorInitWord);
  ZC_IF_SOME(length, context.lowerStaticLength(source, pattern, initializer, type)) {
    return constant(source, type, zc::mv(length), span(source));
  }
  return {};
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::binary(ast::NodeId source,
                                                        identity::SemanticTypeId type) {
  const auto leftSource = child(source, ast::kBinaryExprLhsWord);
  const auto rightSource = child(source, ast::kBinaryExprRhsWord);
  const auto operandType = nodeType(leftSource);
  const auto plan = dispatch(source);
  if (plan == zc::none || !operandType.isValid() || nodeType(rightSource) != operandType) {
    return {};
  }
  if (primitiveKindOf(context.checkedTypes, operandType) == PrimitiveKind::Str) {
    ZC_IF_SOME(value, context.lowerLiteralConcatenation(source, type)) {
      return constant(source, type, zc::mv(value), span(source));
    }
    return {};
  }
  const auto operation = primitiveOperation(ZC_ASSERT_NONNULL(plan), type, 2);
  if (operation == zc::none) return {};
  const auto op = ZC_ASSERT_NONNULL(operation);
  if ((!isScalarComparisonOperation(op) && !isScalarArithmeticOperation(op)) ||
      (isScalarComparisonOperation(op) ? !isBoolSemanticType(context.checkedTypes, type)
                                       : type != operandType)) {
    return {};
  }
  const auto node = output.allocNode(source);
  const auto left = expression(leftSource);
  if (!left.isValid()) return {};
  const auto right = expression(rightSource);
  if (!right.isValid()) return {};
  output.add(HirPrimitiveBinaryExpression{node, left, right, operandType, type,
                                          HirValueCategory::Value, op, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::unary(ast::NodeId source,
                                                       identity::SemanticTypeId type) {
  const auto operandSource = child(source, ast::kUnaryExpressionOperandWord);
  switch (static_cast<ast::UnaryOperatorKind>(
      tree.node(source).payload.words[ast::kUnaryExpressionOpWord])) {
    case ast::UnaryOperatorKind::PreIncrement:
    case ast::UnaryOperatorKind::PreDecrement:
      return updateValue(source, type);
    case ast::UnaryOperatorKind::Deref:
      return dereference(source, operandSource, type);
    case ast::UnaryOperatorKind::Ref:
      return borrow(source, type, type::semantic::Mutability::Const);
    case ast::UnaryOperatorKind::RefMut:
      return borrow(source, type, type::semantic::Mutability::Mutable);
    default:
      break;
  }
  const auto plan = dispatch(source);
  if (plan == zc::none) return {};
  const auto operation = primitiveOperation(ZC_ASSERT_NONNULL(plan), type, 1);
  const auto kind = primitiveKindOf(context.checkedTypes, type);
  if (kind == zc::none || operation == zc::none) return {};
  auto expansion = desugarPrimitiveUnary(ZC_ASSERT_NONNULL(operation), ZC_ASSERT_NONNULL(kind));
  if (expansion == zc::none || nodeType(operandSource) != type) return {};

  // Unary plus forwards the operand exactly, including the sign of floating zero.
  if (ZC_ASSERT_NONNULL(operation) == PrimitiveOperation::UnaryPlus) {
    return expression(operandSource);
  }
  const auto node = output.allocNode(source);
  const auto operand = expression(operandSource);
  if (!operand.isValid()) return {};
  auto& unary = ZC_ASSERT_NONNULL(expansion);
  if (ZC_ASSERT_NONNULL(operation) == PrimitiveOperation::Neg) {
    // Subtracting from negative zero also preserves the sign when x is zero.
    if (ZC_ASSERT_NONNULL(kind) == PrimitiveKind::F32) {
      unary.syntheticValue = CanonicalConstValue::float32(0x80000000);
    } else if (ZC_ASSERT_NONNULL(kind) == PrimitiveKind::F64) {
      unary.syntheticValue = CanonicalConstValue::float64(0x8000000000000000);
    }
  }
  const auto synthetic = constant({}, type, zc::mv(unary.syntheticValue), span(source));
  output.add(HirPrimitiveBinaryExpression{node, unary.syntheticOnLeft ? synthetic : operand,
                                          unary.syntheticOnLeft ? operand : synthetic, type, type,
                                          HirValueCategory::Value, unary.binaryOperation,
                                          span(source), true});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::conditional(ast::NodeId source,
                                                             identity::SemanticTypeId type) {
  const auto condSource = child(source, ast::kConditionalExprCondWord);
  const auto thenSource = child(source, ast::kConditionalExprThenExprWord);
  const auto elseSource = child(source, ast::kConditionalExprElseExprWord);
  if (!isBoolSemanticType(context.checkedTypes, nodeType(condSource)) ||
      nodeType(thenSource) != type || nodeType(elseSource) != type) {
    return {};
  }
  const auto node = output.allocNode(source);
  const auto condition = expression(condSource);
  if (!condition.isValid()) return {};
  const auto thenValue = expression(thenSource);
  if (!thenValue.isValid()) return {};
  const auto elseValue = expression(elseSource);
  if (!elseValue.isValid()) return {};
  output.add(HirConditionalExpression{node, condition, thenValue, elseValue, type,
                                      HirValueCategory::Value, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::aggregate(ast::NodeId source,
                                                           identity::SemanticTypeId type) {
  const auto entry = checked.aggregates().entryFor(source);
  if (entry == zc::none || ZC_ASSERT_NONNULL(entry).value.resultType != type) { return {}; }
  const auto& aggregate = ZC_ASSERT_NONNULL(entry).value;
  const auto& kind = aggregate.kind.variant();
  if (kind.is<checker::checked::ArrayAggregate>()) return arrayAggregate(source, aggregate);
  if (!kind.is<checker::checked::NominalAggregate>()) return {};
  const auto definition = kind.get<checker::checked::NominalAggregate>().definition;
  if (!hasDefinitionKind(definition, identity::DefinitionKind::Struct) &&
      !hasDefinitionKind(definition, identity::DefinitionKind::Class) &&
      !hasDefinitionKind(definition, identity::DefinitionKind::Error)) {
    return {};
  }

  const auto node = output.allocNode(source);
  zc::Vector<HirEvaluatedAggregateElement> elements;
  for (const auto& element : aggregate.elements) {
    if (element.field == zc::none || element.sourceType != element.destinationType ||
        element.adjustment != zc::none || nodeType(element.sourceNode) != element.destinationType) {
      return {};
    }
    const auto value = expression(element.sourceNode);
    if (!value.isValid()) return {};
    elements.add(HirEvaluatedAggregateElement{ZC_ASSERT_NONNULL(element.field),
                                              element.destinationType, value,
                                              span(element.sourceNode)});
  }
  output.add(HirNominalAggregateExpression{
      node, definition, type, {}, HirValueCategory::Value, span(source), zc::mv(elements)});
  return node;
}

bool HirBuildContext::RecursiveBodyBuilder::appendArguments(
    const checker::checked::CheckedCallEnvelope& invocation,
    const checker::dispatch::DispatchFact& plan, zc::Vector<HirDirectCallArgument>& arguments) {
  if (invocation.arguments.size() != plan.arguments.size()) return false;
  for (size_t index = 0; index < invocation.arguments.size(); ++index) {
    const auto& argument = invocation.arguments[index];
    const auto& planned = plan.arguments[index];
    const auto key = context.checkedNodeKey(tree, argument.sourceNode);
    if (key == zc::none || !context.sameNodeKey(planned.sourceNode, ZC_ASSERT_NONNULL(key)) ||
        argument.adjustment != zc::none || planned.adjustment != zc::none ||
        argument.sourceType != argument.parameterType ||
        argument.parameterType != planned.parameterType ||
        argument.sourceType != planned.sourceType ||
        nodeType(argument.sourceNode) != argument.sourceType) {
      return false;
    }
    const auto value = expression(argument.sourceNode);
    if (!value.isValid()) return false;
    arguments.add(HirDirectCallArgument{argument.parameterType,
                                        zc::none,
                                        zc::none,
                                        zc::none,
                                        zc::none,
                                        zc::none,
                                        span(argument.sourceNode),
                                        {},
                                        value});
  }
  return true;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::call(ast::NodeId source,
                                                      identity::SemanticTypeId type) {
  if (checked.aggregates().entryFor(source) != zc::none) return enumConstruction(source, type);
  const auto typed = checked.calls().entryFor(source);
  const auto dispatched = dispatch(source);
  if (typed == zc::none || dispatched == zc::none || !supportsValueType(type, source)) return {};
  const auto& invocation = ZC_ASSERT_NONNULL(typed).value.invocation;
  const auto& plan = ZC_ASSERT_NONNULL(dispatched);
  const bool raisingCall = invocation.raises != zc::none;
  // Only a raising call produces a union result. A non-raising call whose
  // result happens to equal the enclosing canonical carrier is still an
  // ordinary union value and must not enter HIR.
  if (!raisingCall && isUnionSemanticType(context.checkedTypes, type)) return {};
  if (raisingCall) {
    // A raising call produces its canonical error-union carrier; verify that
    // the dispatch envelope and the produced type agree on the same shape.
    if (plan.raises != invocation.raises || plan.resultType != invocation.resultType ||
        plan.successType != invocation.successType || invocation.resultType != type ||
        !plan.resultTransform.variant().is<checker::dispatch::IdentityResultTransform>()) {
      return {};
    }
    const auto sourceShape =
        type::semantic::errorUnionShapeOfType(context.checkedTypes, type, invocation.successType);
    const auto declaredShape = type::semantic::flattenErrorUnionShape(
        context.checkedTypes, invocation.successType, ZC_ASSERT_NONNULL(invocation.raises));
    if (sourceShape == zc::none || declaredShape == zc::none ||
        !sameErrorUnionResiduals(ZC_ASSERT_NONNULL(sourceShape),
                                 ZC_ASSERT_NONNULL(declaredShape))) {
      return {};
    }
  } else if (!identityDispatch(plan, type)) {
    return {};
  }
  if (!raisingCall &&
      (invocation.successType != type || invocation.resultType != type ||
       invocation.substitutions != plan.substitutions || invocation.witnesses != plan.witnesses ||
       (invocation.substitutions == zc::none) != (invocation.witnesses == zc::none))) {
    return {};
  }
  if (raisingCall &&
      (invocation.substitutions != plan.substitutions || invocation.witnesses != plan.witnesses ||
       (invocation.substitutions == zc::none) != (invocation.witnesses == zc::none))) {
    return {};
  }
  const auto& selected = invocation.selected.variant();
  const auto& target = plan.target.variant();
  if (target.is<checker::dispatch::IndirectTarget>() &&
      selected.is<checker::checked::IndirectCallable>()) {
    return functionValueCall(source, invocation, plan);
  }
  if (target.is<checker::dispatch::DirectTarget>() &&
      selected.is<checker::checked::DirectCallable>()) {
    const auto callee = target.get<checker::dispatch::DirectTarget>().callee;
    if (callee != selected.get<checker::checked::DirectCallable>().callee ||
        invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
        invocation.receiverAdjustment != zc::none || plan.receiver != zc::none) {
      return {};
    }
    if (context.bound.definitions().closureDefinition(callee) != zc::none) {
      // A raising closure has no verified closure carrier.
      if (raisingCall || invocation.substitutions != zc::none) return {};
      return closureCall(source, callee, invocation, plan);
    }
    const auto node = output.allocNode(source);
    zc::Vector<HirDirectCallArgument> arguments;
    if (!appendArguments(invocation, plan, arguments)) return {};
    auto callLinkage = HirLinkage::Internal;
    ZC_IF_SOME(signature, context.lookupSignature(callee)) {
      const auto callable =
          signature.payload.variant().tryGet<checker::signature::CallableSignature>();
      if (callable == zc::none || ZC_ASSERT_NONNULL(callable).intrinsic != zc::none) return {};
      ZC_IF_SOME(abi, ZC_ASSERT_NONNULL(callable).abi) {
        // A C ABI boundary cannot carry a compiler error-union carrier.
        if (abi != checker::signature::ExternAbi::Cdecl || raisingCall ||
            invocation.substitutions != zc::none) {
          return {};
        }
        callLinkage = HirLinkage::ExternalCdecl;
      }
    }
    output.add(HirDirectCallExpression{node, callee, invocation.calleeType, type, zc::mv(arguments),
                                       invocation.substitutions, invocation.witnesses, span(source),
                                       callLinkage});
    return node;
  }

  // Phase E4: a generic concrete/impl method call carries substitution and
  // witness handles and lowers through the receiver path to an Instance edge.
  // Dyn and non-generic calls have both handles absent; the target checks
  // below still reject any non-concrete/impl selection.
  const auto node = output.allocNode(source);
  zc::Vector<HirDirectCallArgument> arguments;
  identity::DefId callee;
  if (target.is<checker::dispatch::ConcreteMethodTarget>() &&
      selected.is<checker::checked::ConcreteMethodCallable>()) {
    callee = target.get<checker::dispatch::ConcreteMethodTarget>().method;
    if (callee != selected.get<checker::checked::ConcreteMethodCallable>().method) { return {}; }
  } else if (target.is<checker::dispatch::ImplMethodTarget>() &&
             selected.is<checker::checked::ImplMethodCallable>()) {
    const auto& method = target.get<checker::dispatch::ImplMethodTarget>();
    const auto& checked = selected.get<checker::checked::ImplMethodCallable>();
    if (method.impl != checked.impl || method.method != checked.method) return {};
    callee = method.method;
  } else {
    return {};
  }
  if (invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
      invocation.receiverAdjustment == zc::none || plan.receiver == zc::none) {
    return {};
  }
  const auto& receiver = ZC_ASSERT_NONNULL(invocation.receiver);
  const auto& planned = ZC_ASSERT_NONNULL(plan.receiver);
  const auto mode = ZC_ASSERT_NONNULL(invocation.receiverMode);
  const auto& adjustment = ZC_ASSERT_NONNULL(invocation.receiverAdjustment);
  const auto key = context.checkedNodeKey(tree, receiver.sourceNode);
  if (key == zc::none || !context.sameNodeKey(planned.value.sourceNode, ZC_ASSERT_NONNULL(key)) ||
      mode != planned.passing || receiver.sourceType != planned.value.sourceType ||
      receiver.parameterType != planned.value.parameterType ||
      nodeType(receiver.sourceNode) != receiver.sourceType || receiver.adjustment != zc::none ||
      planned.value.adjustment != zc::none) {
    return {};
  }

  const auto value = expression(receiver.sourceNode);
  if (!value.isValid() || !appendArguments(invocation, plan, arguments)) { return {}; }
  auto steps = zc::heapArray(adjustment.steps.asPtr());
  zc::Vector<checker::checked::ReceiverAdjustmentStep> receiverSteps(zc::mv(steps));
  output.add(HirReceiverCallExpression{node, value, callee, invocation.calleeType,
                                       receiver.sourceType, receiver.parameterType, mode,
                                       zc::mv(receiverSteps), type, zc::mv(arguments), span(source),
                                       zc::none, invocation.substitutions, invocation.witnesses});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::scopeExpression(ast::NodeId source,
                                                                 identity::SemanticTypeId type,
                                                                 bool isUnsafe) {
  const auto body =
      child(source, isUnsafe ? ast::kUnsafeBlockExprBodyWord : ast::kScopeExpressionBodyWord);
  if (!tree.contains(body) || tree.node(body).kind != SyntaxKind::BlockStmt) { return {}; }
  const auto items = blockItems(body);
  ast::NodeId tail;
  if (isUnsafe) {
    tail = tree.blockTailExpression(body);
  } else if (items.size() != 0) {
    const auto last = unwrapStatement(items.back());
    if (tree.contains(last) && tree.node(last).kind == SyntaxKind::ExpressionStatement) {
      const auto expression = child(last, ast::kExpressionStatementExpressionWord);
      if (tree.contains(expression) && tree.node(expression).kind != SyntaxKind::AssignmentExpr) {
        tail = expression;
      }
    }
  }
  if (tail ? nodeType(tail) != type
           : primitiveKindOf(context.checkedTypes, type) != PrimitiveKind::Unit) {
    return {};
  }
  const auto node = output.allocNode(source);
  StatementList statements;
  const auto statementCount = items.size() - unsigned(static_cast<bool>(tail));
  for (size_t index = 0; index < statementCount; ++index) {
    if (!appendStatement(items[index], statements)) return {};
  }
  HirNodeId value;
  if (isUnsafe && statementCount == 0 && tail &&
      tree.node(tail).kind == SyntaxKind::UnaryExpression &&
      static_cast<ast::UnaryOperatorKind>(
          tree.node(tail).payload.words[ast::kUnaryExpressionOpWord]) ==
          ast::UnaryOperatorKind::Deref) {
    // The single-tail raw parameter carrier represents the whole access,
    // including the dereference operator in its diagnostic span.
    const auto operand = child(tail, ast::kUnaryExpressionOperandWord);
    ZC_IF_SOME(indirect, hirIndirection(context.checkedTypes, nodeType(operand))) {
      ZC_IF_SOME(reference, place(operand)) {
        if (indirect.isRawPointer && reference.parameter != zc::none && reference.field == zc::none)
          value = readPlace(tail, reference);
      }
    }
  }
  if (tail && !value.isValid()) {
    value = expression(tail);
    if (!value.isValid()) return {};
  }
  if (isUnsafe) {
    output.add(HirUnsafeBlockExpression{node, value, type, span(source), zc::mv(statements)});
  } else {
    if (!value.isValid()) value = constant({}, type, CanonicalConstValue::unit(), span(source));
    output.add(HirScopeExpression{node, zc::mv(statements), value, type, span(source)});
  }
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::unsafeStatement(ast::NodeId source) {
  const auto body = child(source, ast::kUnsafeBlockExprBodyWord);
  if (!tree.contains(body) || tree.node(body).kind != SyntaxKind::BlockStmt) return {};
  const auto node = output.allocNode(source);
  StatementList statements;
  for (auto item : blockItems(body)) {
    if (!appendStatement(item, statements)) return {};
  }
  output.add(HirUnsafeStatement{node, zc::mv(statements), span(source)});
  return node;
}

}  // namespace zomlang::compiler::hir::detail
