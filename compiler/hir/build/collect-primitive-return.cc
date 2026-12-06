// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/hir/build/collect-expression-return-internal.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

SpecializedHirFactCollection HirBuildContext::collectPrimitiveBinaryReturn(
    const CallableSite& site) {
  const auto& definition = site.definition;
  auto& shape = site.shape;
  const auto ordinal = site.ordinal;
  const auto& tree = bound.tree();
  // Comparison-return shape: `return <a CMP b>`. The comparison result is
  // the function's bool return value. This consumes the same checked
  // relational call fact as the equality-conditional condition, but the
  // result flows into the Return terminator rather than a SwitchInt.
  auto nodeTypeIndex = facts.nodeTypes().indexOf(shape.value);
  auto leftTypeIndex = facts.nodeTypes().indexOf(shape.comparisonLeft);
  auto rightTypeIndex = facts.nodeTypes().indexOf(shape.comparisonRight);
  auto callIndex = facts.calls().indexOf(shape.value);
  auto bodySpan = compactRange(tree.node(shape.body).range);
  auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
  auto valueSpan = compactRange(tree.node(shape.value).range);
  auto leftSpan = compactRange(tree.node(shape.comparisonLeft).range);
  auto rightSpan = compactRange(tree.node(shape.comparisonRight).range);
  if (nodeTypeIndex == zc::none || leftTypeIndex == zc::none || rightTypeIndex == zc::none ||
      callIndex == zc::none || bodySpan == zc::none || returnSpan == zc::none ||
      valueSpan == zc::none || leftSpan == zc::none || rightSpan == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  const auto resultType = facts.nodeTypes().entries()[ZC_ASSERT_NONNULL(nodeTypeIndex)].value;
  auto collected = ConditionalReturnState::collectCallable(*this, site, resultType);
  if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
  auto callable = zc::mv(collected).get<ConditionalReturnState::ExpressionCallable>();
  const auto& parameters = callable.parameters;
  size_t leftTypeSlot = 0;
  size_t rightTypeSlot = 0;
  size_t callSlot = 0;
  ZC_IF_SOME(index, leftTypeIndex) { leftTypeSlot = index; }
  ZC_IF_SOME(index, rightTypeIndex) { rightTypeSlot = index; }
  ZC_IF_SOME(index, callIndex) { callSlot = index; }
  const auto operandType = facts.nodeTypes().entries()[leftTypeSlot].value;
  const auto rightType = facts.nodeTypes().entries()[rightTypeSlot].value;
  const auto& callFact = facts.calls().entries()[callSlot].value;
  const auto& call = callFact.invocation;
  const auto& selected = call.selected.variant();
  // The call fact must match the primitive-binary contract exactly for one
  // of the supported operators. A comparison produces the bool return type;
  // an arithmetic/bitwise operator produces the operand type, so for
  // arithmetic the function return type (resultType) equals operandType.
  const auto selectedOperation =
      selected.is<checker::checked::PrimitiveCallable>()
          ? zc::Maybe<checker::PrimitiveOperation>(
                selected.get<checker::checked::PrimitiveCallable>().operation)
          : zc::Maybe<checker::PrimitiveOperation>(zc::none);
  bool operationSupported = false;
  ZC_IF_SOME(op, selectedOperation) {
    operationSupported = isScalarComparisonOperation(op) ||
                         (isScalarArithmeticOperation(op) && resultType == operandType);
  }
  if (operandType != rightType || callFact.node != shape.value || !operationSupported ||
      call.calleeType != operandType || call.receiver != zc::none ||
      call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
      call.arguments.size() != 2 || call.arguments[0].sourceNode != shape.comparisonLeft ||
      call.arguments[0].sourceType != operandType ||
      call.arguments[1].sourceNode != shape.comparisonRight ||
      call.arguments[1].sourceType != operandType || call.successType != resultType ||
      call.resultType != resultType || call.substitutions != zc::none ||
      call.witnesses != zc::none || call.raises != zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  ir::CompactSpan bodySpanValue = compactSpan(definition.source);
  ir::CompactSpan returnSpanValue = compactSpan(definition.source);
  ir::CompactSpan valueSpanValue = compactSpan(definition.source);
  ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
  ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
  ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
  zc::Array<uint8_t> orderingKey = definition.key.encode();
  // Build one comparison operand: a parameter operand resolves to a
  // parameter reference; a literal operand consumes its checked literal
  // fact. Both operands share the derived operand type.
  bool operandRejected = false;
  auto buildOperand = [&](ast::NodeId operandNode, bool isLiteral,
                          const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingConditionalArm> {
    if (!isLiteral) {
      auto parameter = resolvedCallableParameter(bound.bindings(), operandNode);
      if (parameter == zc::none) {
        operandRejected = true;
        return zc::none;
      }
      identity::CallableParameterId handle;
      ZC_IF_SOME(value, parameter) { handle = value; }
      auto authority = registries.callableParameter(handle);
      if (authority == zc::none) {
        operandRejected = true;
        return zc::none;
      }
      zc::Maybe<PendingConditionalArm> built;
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& parameterCandidate : parameters) {
          if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
            matches = true;
          }
        }
        if (!matches) {
          operandRejected = true;
        } else {
          auto reference = HirParameterReferenceExpression{
              HirNodeId(), entry.key().clone(), operandType, HirValueCategory::Place, operandSpan};
          built = PendingConditionalArm{zc::none,    zc::mv(reference), zc::none,   operandType,
                                        operandSpan, zc::none,          operandNode};
        }
      }
      return built;
    }
    auto literalIndex = facts.literals().indexOf(operandNode);
    if (literalIndex == zc::none) {
      operandRejected = true;
      return zc::none;
    }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    return PendingConditionalArm{literalFact.literal.clone(),
                                 zc::none,
                                 zc::none,
                                 operandType,
                                 operandSpan,
                                 zc::none,
                                 operandNode};
  };
  auto leftOperand = buildOperand(shape.comparisonLeft, shape.comparisonLeftIsLiteral,
                                  ZC_ASSERT_NONNULL(leftSpan));
  auto rightOperand = buildOperand(shape.comparisonRight, shape.comparisonRightIsLiteral,
                                   ZC_ASSERT_NONNULL(rightSpan));
  if (operandRejected || leftOperand == zc::none || rightOperand == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  auto comparisonReturn =
      PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                               zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                               operandType,
                               resultType,
                               selected.get<checker::checked::PrimitiveCallable>().operation,
                               ZC_ASSERT_NONNULL(valueSpan),
                               false,
                               shape.condition};
  pendingFunctions.add(PendingFunctionDeclaration{
      definition.definition, definition.node, callable.signature.success,
      zc::mv(callable.parameters), zc::mv(callable.receiver), zc::mv(callable.visibility),
      callable.linkage, compactSpan(definition.source), bodySpanValue, returnSpanValue,
      valueSpanValue, zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
      ComparisonReturn{zc::mv(comparisonReturn)}});
  return CollectedHirFacts{};
}

SpecializedHirFactCollection HirBuildContext::collectPrimitiveUnaryReturn(
    const CallableSite& site) {
  const auto& definition = site.definition;
  auto& shape = site.shape;
  const auto ordinal = site.ordinal;
  const auto& tree = bound.tree();
  // Unary-return shape: `return <op x>`. The unary operation is desugared
  // to an equivalent binary operation with a synthetic constant operand,
  // reusing the comparison-return materialization path:
  //   Neg        -> Sub(0, x)
  //   UnaryPlus  -> Add(x, 0)
  //   BitNot     -> BitXor(x, -1)
  //   LogicalNot -> Eq(x, false)
  // The synthetic operand has no AST node; its constant is constructed
  // from the operand type and the desugared operation. The real operand
  // must be a parameter reference so the MIR builder derives the shared
  // operand type from it.
  auto nodeTypeIndex = facts.nodeTypes().indexOf(shape.value);
  auto operandTypeIndex = facts.nodeTypes().indexOf(shape.unaryOperand);
  auto callIndex = facts.calls().indexOf(shape.value);
  auto bodySpan = compactRange(tree.node(shape.body).range);
  auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
  auto valueSpan = compactRange(tree.node(shape.value).range);
  auto operandSpan = compactRange(tree.node(shape.unaryOperand).range);
  if (nodeTypeIndex == zc::none || operandTypeIndex == zc::none || callIndex == zc::none ||
      bodySpan == zc::none || returnSpan == zc::none || valueSpan == zc::none ||
      operandSpan == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  const auto resultType = facts.nodeTypes().entries()[ZC_ASSERT_NONNULL(nodeTypeIndex)].value;
  auto collected = ConditionalReturnState::collectCallable(*this, site, resultType);
  if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
  auto callable = zc::mv(collected).get<ConditionalReturnState::ExpressionCallable>();
  const auto& parameters = callable.parameters;
  size_t operandTypeSlot = 0;
  size_t callSlot = 0;
  ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
  ZC_IF_SOME(index, callIndex) { callSlot = index; }
  const auto operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
  const auto& callFact = facts.calls().entries()[callSlot].value;
  const auto& call = callFact.invocation;
  const auto& selected = call.selected.variant();
  // The call fact must match the primitive-unary contract exactly: one
  // argument (the operand), a unary primitive callable, and the result
  // type derived from the operation (bool for LogicalNot, operand type
  // otherwise).
  const auto selectedOperation =
      selected.is<checker::checked::PrimitiveCallable>()
          ? zc::Maybe<checker::PrimitiveOperation>(
                selected.get<checker::checked::PrimitiveCallable>().operation)
          : zc::Maybe<checker::PrimitiveOperation>(zc::none);
  bool operationSupported = false;
  ZC_IF_SOME(op, selectedOperation) {
    operationSupported = isScalarUnaryOperation(op) && callable.signature.success == resultType;
  }
  if (callFact.node != shape.value || !operationSupported || call.calleeType != operandType ||
      call.receiver != zc::none || call.receiverMode != zc::none ||
      call.receiverAdjustment != zc::none || call.arguments.size() != 1 ||
      call.arguments[0].sourceNode != shape.unaryOperand ||
      call.arguments[0].sourceType != operandType || call.successType != resultType ||
      call.resultType != resultType || call.substitutions != zc::none ||
      call.witnesses != zc::none || call.raises != zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  // Desugar the unary operation to an equivalent binary operation. The
  // synthetic constant operand is constructed from the operand type.
  const auto unaryOperation = ZC_ASSERT_NONNULL(selectedOperation);
  checker::PrimitiveOperation binaryOperation;
  bool syntheticOnLeft = false;
  switch (unaryOperation) {
    case checker::PrimitiveOperation::Neg:
      // -x == 0 - x: synthetic zero on the left.
      binaryOperation = checker::PrimitiveOperation::Sub;
      syntheticOnLeft = true;
      break;
    case checker::PrimitiveOperation::UnaryPlus:
      // +x == x + 0: synthetic zero on the right.
      binaryOperation = checker::PrimitiveOperation::Add;
      break;
    case checker::PrimitiveOperation::BitNot:
      // ~x == x ^ -1: synthetic -1 on the right.
      binaryOperation = checker::PrimitiveOperation::BitXor;
      break;
    case checker::PrimitiveOperation::LogicalNot:
      // !x == x == false: synthetic false on the right.
      binaryOperation = checker::PrimitiveOperation::Eq;
      break;
    default:
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
  }
  auto operandKind = primitiveKindOf(checkedTypes, operandType);
  if (operandKind == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  const auto kind = ZC_ASSERT_NONNULL(operandKind);
  zc::Maybe<checker::checked::CanonicalConstValue> syntheticValue;
  switch (unaryOperation) {
    case checker::PrimitiveOperation::Neg:
    case checker::PrimitiveOperation::UnaryPlus: {
      // Zero of the operand type: integer zero or float zero.
      if (kind == type::semantic::PrimitiveKind::F32) {
        syntheticValue = checker::checked::CanonicalConstValue::float32(0);
      } else if (kind == type::semantic::PrimitiveKind::F64) {
        syntheticValue = checker::checked::CanonicalConstValue::float64(0);
      } else {
        syntheticValue =
            checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                checker::signature::IntegerSign::NonNegative, zc::Array<uint8_t>{}});
      }
      break;
    }
    case checker::PrimitiveOperation::BitNot: {
      // -1: Negative sign with magnitude {1}.
      auto magnitude = zc::heapArray<uint8_t>(1);
      magnitude[0] = 1;
      syntheticValue =
          checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
              checker::signature::IntegerSign::Negative, zc::mv(magnitude)});
      break;
    }
    case checker::PrimitiveOperation::LogicalNot:
      syntheticValue = checker::checked::CanonicalConstValue::boolean(false);
      break;
    default:
      break;
  }
  if (syntheticValue == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  ir::CompactSpan bodySpanValue = compactSpan(definition.source);
  ir::CompactSpan returnSpanValue = compactSpan(definition.source);
  ir::CompactSpan valueSpanValue = compactSpan(definition.source);
  ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
  ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
  ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
  zc::Array<uint8_t> orderingKey = definition.key.encode();
  zc::Maybe<PendingConditionalArm> realOperand;
  if (shape.unaryOperandIsLiteral) {
    ZC_IF_SOME(literal, facts.literals().entryFor(shape.unaryOperand)) {
      if (literal.value.type == operandType &&
          spanMatches(literal.value.sourceSpan, ZC_ASSERT_NONNULL(operandSpan))) {
        realOperand = PendingConditionalArm{
            literal.value.literal.clone(),  zc::none, zc::none,          operandType,
            ZC_ASSERT_NONNULL(operandSpan), zc::none, shape.unaryOperand};
      }
    }
  } else {
    auto parameter = resolvedCallableParameter(bound.bindings(), shape.unaryOperand);
    if (parameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    identity::CallableParameterId handle;
    ZC_IF_SOME(value, parameter) { handle = value; }
    auto authority = registries.callableParameter(handle);
    if (authority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    ZC_IF_SOME(entry, authority) {
      bool matches = false;
      for (const auto& parameterCandidate : parameters) {
        if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
          matches = true;
        }
      }
      if (!matches) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto reference =
          HirParameterReferenceExpression{HirNodeId(), entry.key().clone(), operandType,
                                          HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)};
      realOperand = PendingConditionalArm{
          zc::none, zc::mv(reference), zc::none, operandType, ZC_ASSERT_NONNULL(operandSpan),
          zc::none, shape.unaryOperand};
    }
  }
  if (realOperand == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  auto syntheticOperand =
      PendingConditionalArm{zc::mv(ZC_ASSERT_NONNULL(syntheticValue)), zc::none, zc::none,
                            operandType, ZC_ASSERT_NONNULL(valueSpan)};
  auto comparisonReturn = syntheticOnLeft
                              ? PendingEqualityCondition{zc::mv(syntheticOperand),
                                                         zc::mv(ZC_ASSERT_NONNULL(realOperand)),
                                                         operandType,
                                                         resultType,
                                                         binaryOperation,
                                                         ZC_ASSERT_NONNULL(valueSpan),
                                                         true}
                              : PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(realOperand)),
                                                         zc::mv(syntheticOperand),
                                                         operandType,
                                                         resultType,
                                                         binaryOperation,
                                                         ZC_ASSERT_NONNULL(valueSpan),
                                                         true};
  pendingFunctions.add(PendingFunctionDeclaration{
      definition.definition, definition.node, callable.signature.success,
      zc::mv(callable.parameters), zc::mv(callable.receiver), zc::mv(callable.visibility),
      callable.linkage, compactSpan(definition.source), bodySpanValue, returnSpanValue,
      valueSpanValue, zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
      ComparisonReturn{zc::mv(comparisonReturn)}});
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
