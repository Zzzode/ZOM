// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/lower-stmt-control.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir {
namespace detail {

void lowerConditionalReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  PendingConditionalReturn conditional =
      zc::mv(function.shape.get<ConditionalReturn>().conditionalReturn);

  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);

  ZC_IF_SOME(equality, conditional.condition.equality) {
    // Comparison-condition stride (9 + 2K nodes, where K is the count of binary
    // arms): function, body, left operand, right operand, equality comparison,
    // then arm value(s), else arm value(s), conditional, return. A binary arm
    // materializes three nodes (left operand, right operand, binary); a leaf arm
    // materializes one. The conditional takes the equality node as its
    // condition and each arm's value node (the binary node for a binary arm).
    const HirNodeId leftId = ctx.allocNode(equality.left.sourceNode);
    const HirNodeId rightId = ctx.allocNode(equality.right.sourceNode);
    const HirNodeId equalityId = ctx.allocNode(equality.sourceNode);
    const HirNodeId thenValueId = ctx.lowerArmValue(conditional.thenArm);
    const HirNodeId elseValueId = ctx.lowerArmValue(conditional.elseArm);
    const HirNodeId conditionalId = ctx.allocNode(conditional.conditionalNode);
    const HirNodeId returnId = ctx.allocNode(function.returnNode);

    ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                   zc::mv(function.parameters), zc::mv(function.receiver),
                                   function.visibility.clone(), function.linkage,
                                   function.declarationSpan, bodyId, zc::none});
    zc::Vector<HirNodeId> statements;
    statements.add(returnId);
    ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
    ctx.add(HirReturnStatement{returnId, function.resultType, conditionalId, function.returnSpan});
    ctx.lowerArmLeaf(leftId, equality.left);
    ctx.lowerArmLeaf(rightId, equality.right);
    ctx.add(HirPrimitiveBinaryExpression{equalityId, leftId, rightId, equality.operandType,
                                         equality.type, HirValueCategory::Value, equality.operation,
                                         equality.sourceSpan, equality.isUnaryDesugar});
    ctx.add(HirConditionalExpression{conditionalId, equalityId, thenValueId, elseValueId,
                                     function.resultType, HirValueCategory::Value,
                                     conditional.conditionalSpan});
    return;
  }

  ZC_IF_SOME(conjunctive, conditional.condition.conjunctive) {
    // Conjunctive-condition stride (11 + 2K nodes, where K is the count of
    // binary arms): function, body, scrutinee parameter reference, guard left
    // operand, guard right operand, guard comparison, conjunction (BitAnd),
    // then arm value(s), else arm value(s), conditional, return. The
    // conjunction is the conditional's condition; the guard comparison is the
    // conjunction's right operand.
    const HirNodeId conditionId = ctx.allocNode(ast::NodeId());
    const HirNodeId guardLeftId = ctx.allocNode(conjunctive.guard.left.sourceNode);
    const HirNodeId guardRightId = ctx.allocNode(conjunctive.guard.right.sourceNode);
    const HirNodeId guardComparisonId = ctx.allocNode(conjunctive.guard.sourceNode);
    const HirNodeId conjunctionId = ctx.allocNode(ast::NodeId());
    const HirNodeId thenValueId = ctx.lowerArmValue(conditional.thenArm);
    const HirNodeId elseValueId = ctx.lowerArmValue(conditional.elseArm);
    const HirNodeId conditionalId = ctx.allocNode(conditional.conditionalNode);
    const HirNodeId returnId = ctx.allocNode(function.returnNode);

    ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                   zc::mv(function.parameters), zc::mv(function.receiver),
                                   function.visibility.clone(), function.linkage,
                                   function.declarationSpan, bodyId, zc::none});
    zc::Vector<HirNodeId> statements;
    statements.add(returnId);
    ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
    ctx.add(HirReturnStatement{returnId, function.resultType, conditionalId, function.returnSpan});
    ctx.add(HirParameterReferenceExpression{
        conditionId, conjunctive.parameter.parameter.clone(), conjunctive.parameter.type,
        conjunctive.parameter.category, conjunctive.parameter.sourceSpan});
    ctx.lowerArmLeaf(guardLeftId, conjunctive.guard.left);
    ctx.lowerArmLeaf(guardRightId, conjunctive.guard.right);
    ctx.add(HirPrimitiveBinaryExpression{
        guardComparisonId, guardLeftId, guardRightId, conjunctive.guard.operandType,
        conjunctive.guard.type, HirValueCategory::Value, conjunctive.guard.operation,
        conjunctive.guard.sourceSpan, conjunctive.guard.isUnaryDesugar});
    ctx.add(HirPrimitiveBinaryExpression{
        conjunctionId, conditionId, guardComparisonId, conjunctive.parameter.type,
        conjunctive.parameter.type, HirValueCategory::Value,
        checker::PrimitiveOperation::LogicalAnd, conjunctive.sourceSpan, false});
    ctx.add(HirConditionalExpression{conditionalId, conjunctionId, thenValueId, elseValueId,
                                     function.resultType, HirValueCategory::Value,
                                     conditional.conditionalSpan});
    return;
  }

  ZC_IF_SOME(callCondition, conditional.condition.call) {
    // Call-condition stride (7 + 2K nodes, where K is the count of binary
    // arms): function, body, call expression, then arm value(s), else arm
    // value(s), conditional, return. The call expression is the conditional's
    // condition; the MIR builder evaluates it into a temporary before the
    // SwitchInt terminator.
    HirDirectCallExpression callExpression = zc::mv(callCondition.call);
    const HirNodeId callId = ctx.allocNode(callCondition.sourceNode);
    const HirNodeId thenValueId = ctx.lowerArmValue(conditional.thenArm);
    const HirNodeId elseValueId = ctx.lowerArmValue(conditional.elseArm);
    const HirNodeId conditionalId = ctx.allocNode(conditional.conditionalNode);
    const HirNodeId returnId = ctx.allocNode(function.returnNode);

    ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                   zc::mv(function.parameters), zc::mv(function.receiver),
                                   function.visibility.clone(), function.linkage,
                                   function.declarationSpan, bodyId, zc::none});
    zc::Vector<HirNodeId> statements;
    statements.add(returnId);
    ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
    ctx.add(HirReturnStatement{returnId, function.resultType, conditionalId, function.returnSpan});
    ctx.add(HirDirectCallExpression{
        callId, callExpression.callee, callExpression.calleeType, callExpression.resultType,
        zc::mv(callExpression.arguments), zc::Maybe<checker::checked::CanonicalSubstitutionId>(),
        zc::Maybe<checker::checked::WitnessArgumentsId>(), callExpression.sourceSpan});
    ctx.add(HirConditionalExpression{conditionalId, callId, thenValueId, elseValueId,
                                     function.resultType, HirValueCategory::Value,
                                     conditional.conditionalSpan});
    return;
  }

  // Parameter-condition stride (7 + 2K nodes, where K is the count of binary
  // arms): function, body, condition parameter reference, then arm value(s),
  // else arm value(s), conditional, return.
  const HirNodeId conditionId = ctx.allocNode(ast::NodeId());
  const HirNodeId thenValueId = ctx.lowerArmValue(conditional.thenArm);
  const HirNodeId elseValueId = ctx.lowerArmValue(conditional.elseArm);
  const HirNodeId conditionalId = ctx.allocNode(conditional.conditionalNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::mv(function.receiver),
                                 function.visibility.clone(), function.linkage,
                                 function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, conditionalId, function.returnSpan});
  ZC_IF_SOME(parameter, conditional.condition.parameter) {
    ctx.add(HirParameterReferenceExpression{conditionId, parameter.parameter.clone(),
                                            parameter.type, parameter.category,
                                            parameter.sourceSpan});
  }
  ctx.add(HirConditionalExpression{conditionalId, conditionId, thenValueId, elseValueId,
                                   function.resultType, HirValueCategory::Value,
                                   conditional.conditionalSpan});
}

void lowerConditionalLocalWriteReturnFunction(PendingFunctionDeclaration&& function,
                                              HirFnCtx& ctx) {
  auto& shape = function.shape.get<ConditionalLocalWriteReturn>();
  const identity::SemanticTypeId localType = shape.local.type;
  const ir::CompactSpan localSpan = shape.local.sourceSpan;
  const identity::SemanticTypeId placeType = shape.localReference.type;
  const HirValueCategory placeCategory = shape.localReference.category;
  const ir::CompactSpan placeSpan = shape.localReference.sourceSpan;
  const bool isComparisonCondition = shape.conditionComparison != zc::none;
  const bool initialized = shape.local.initializer != zc::none;
  // Both arm writes carry the same kind: per-path Initialize when the binding is
  // late-initialized, per-path Overwrite when the binding already holds a value.
  const HirLocalWriteKind armWriteKind =
      initialized ? HirLocalWriteKind::Overwrite : HirLocalWriteKind::Initialize;

  // Fixed-id layout: function, body, local, the binding's own initializer leaf
  // when it is already initialized, then per present arm its write and value
  // nodes (a missing arm allocates nothing and names the zero node id), then
  // the condition region (one parameter reference, or left operand + right
  // operand + comparison), the conditional node, return, and return value.
  // Stride 12/14 minus two per missing arm.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  zc::Maybe<HirNodeId> initializerId;
  if (initialized) { initializerId = ctx.allocNode(ast::NodeId()); }
  HirNodeId thenWriteId{};
  HirNodeId thenValueId{};
  if (shape.thenArmPresent) {
    thenWriteId = ctx.allocNode(shape.thenAssignmentNode);
    thenValueId = ctx.allocNode(shape.thenValueNode);
  }
  HirNodeId elseWriteId{};
  HirNodeId elseValueId{};
  if (shape.elseArmPresent) {
    elseWriteId = ctx.allocNode(shape.elseAssignmentNode);
    elseValueId = ctx.allocNode(shape.elseValueNode);
  }
  HirNodeId conditionId{};
  HirNodeId comparisonLeftId{};
  HirNodeId comparisonRightId{};
  HirNodeId comparisonId{};
  if (isComparisonCondition) {
    const auto& equality = ZC_ASSERT_NONNULL(shape.conditionComparison);
    comparisonLeftId = ctx.allocNode(equality.left.sourceNode);
    comparisonRightId = ctx.allocNode(equality.right.sourceNode);
    comparisonId = ctx.allocNode(equality.sourceNode);
    conditionId = comparisonId;
  } else {
    conditionId = ctx.allocNode(ast::NodeId());
  }
  const HirNodeId conditionalId = ctx.allocNode(shape.conditionalNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(conditionalId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});

  auto emitArmValue = [&](HirNodeId destination, const zc::Maybe<HirLocalWriteStatement>& write,
                          const zc::Maybe<PendingLocalWriteValue>& value) {
    if (write == zc::none || value == zc::none) return;
    ZC_IF_SOME(literal, ZC_ASSERT_NONNULL(value).literal) {
      ctx.add(HirScalarLiteralExpression{destination, ZC_ASSERT_NONNULL(write).type,
                                         literal.clone(), HirValueCategory::Value,
                                         ZC_ASSERT_NONNULL(write).valueSpan});
    }
    ZC_IF_SOME(parameter, ZC_ASSERT_NONNULL(value).parameter) {
      ctx.add(HirParameterReferenceExpression{destination, parameter.parameter.clone(),
                                              ZC_ASSERT_NONNULL(write).type, parameter.category,
                                              parameter.sourceSpan});
    }
  };
  if (shape.thenArmPresent) {
    emitArmValue(thenValueId, shape.thenWrite, shape.thenValue);
    ctx.add(HirLocalWriteStatement{thenWriteId, hirLocalId(1), zc::none, localType, thenValueId,
                                   armWriteKind, ZC_ASSERT_NONNULL(shape.thenWrite).sourceSpan,
                                   ZC_ASSERT_NONNULL(shape.thenWrite).valueSpan});
  }
  if (shape.elseArmPresent) {
    emitArmValue(elseValueId, shape.elseWrite, shape.elseValue);
    ctx.add(HirLocalWriteStatement{elseWriteId, hirLocalId(1), zc::none, localType, elseValueId,
                                   armWriteKind, ZC_ASSERT_NONNULL(shape.elseWrite).sourceSpan,
                                   ZC_ASSERT_NONNULL(shape.elseWrite).valueSpan});
  }

  if (isComparisonCondition) {
    const auto& equality = ZC_ASSERT_NONNULL(shape.conditionComparison);
    ctx.lowerArmLeaf(comparisonLeftId, equality.left);
    ctx.lowerArmLeaf(comparisonRightId, equality.right);
    ctx.add(HirPrimitiveBinaryExpression{
        comparisonId, comparisonLeftId, comparisonRightId, equality.operandType, equality.type,
        HirValueCategory::Value, equality.operation, equality.sourceSpan, equality.isUnaryDesugar});
  } else {
    ZC_IF_SOME(parameter, shape.conditionParameter) {
      ctx.add(HirParameterReferenceExpression{conditionId, parameter.parameter.clone(),
                                              parameter.type, parameter.category,
                                              parameter.sourceSpan});
    }
  }
  ctx.add(HirConditionalLocalWriteStatement{conditionalId, conditionId, thenWriteId, elseWriteId,
                                            localType, HirValueCategory::Place,
                                            shape.conditionalSpan});

  zc::Maybe<HirNodeId> boundInitializer;
  ZC_IF_SOME(id, initializerId) {
    boundInitializer = id;
    ZC_IF_SOME(literalValue, shape.initializerLiteral) {
      ctx.add(HirScalarLiteralExpression{id, localType, literalValue.clone(),
                                         HirValueCategory::Value,
                                         ZC_ASSERT_NONNULL(shape.local.initializerSpan)});
    }
  }
  ctx.add(HirLocalBinding{
      localId, hirLocalId(1), localType, zc::mv(boundInitializer), localSpan,
      shape.local.initializerSpan != zc::none
          ? zc::Maybe<ir::CompactSpan>(ZC_ASSERT_NONNULL(shape.local.initializerSpan))
          : zc::none});
  ctx.add(HirLocalReferenceExpression{valueId, hirLocalId(1), placeType, placeCategory, placeSpan});
}

void lowerChainedConditionalReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  PendingChainedConditionalReturn chained =
      zc::mv(function.shape.get<ChainedConditionalReturn>().chainedConditionalReturn);

  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const size_t armCount = chained.entries.size();

  // Per-arm node IDs: left operand, right operand, equality, then value.
  zc::Vector<HirNodeId> leftIds;
  zc::Vector<HirNodeId> rightIds;
  zc::Vector<HirNodeId> equalityIds;
  zc::Vector<HirNodeId> thenIds;
  for (size_t i = 0; i < armCount; ++i) {
    leftIds.add(ctx.allocNode(chained.entries[i].condition.left.sourceNode));
    rightIds.add(ctx.allocNode(chained.entries[i].condition.right.sourceNode));
    equalityIds.add(ctx.allocNode(chained.entries[i].condition.sourceNode));
    thenIds.add(ctx.allocNode(chained.entries[i].thenArm.sourceNode));
  }
  const HirNodeId elseId = ctx.allocNode(chained.elseArm.sourceNode);
  // Conditional IDs: innermost first, outermost last.
  zc::Vector<HirNodeId> conditionalIds;
  for (size_t i = armCount; i-- > 0;) { conditionalIds.add(ctx.allocNode(chained.matchNode)); }
  const HirNodeId returnId = ctx.allocNode(function.returnNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::mv(function.receiver),
                                 function.visibility.clone(), function.linkage,
                                 function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, conditionalIds[armCount - 1],
                             function.returnSpan});

  for (size_t i = 0; i < armCount; ++i) {
    const auto& entry = chained.entries[i];
    ctx.lowerArmLeaf(leftIds[i], entry.condition.left);
    ctx.lowerArmLeaf(rightIds[i], entry.condition.right);
    ctx.add(HirPrimitiveBinaryExpression{
        equalityIds[i], leftIds[i], rightIds[i], entry.condition.operandType, entry.condition.type,
        HirValueCategory::Value, entry.condition.operation, entry.condition.sourceSpan,
        entry.condition.isUnaryDesugar});
    ctx.lowerArmLeaf(thenIds[i], entry.thenArm);
  }
  ctx.lowerArmLeaf(elseId, chained.elseArm);

  // Build conditionals from inner to outer. conditionalIds[0] is the
  // innermost (last arm); conditionalIds[armCount-1] is the outermost.
  for (size_t i = 0; i < armCount; ++i) {
    const size_t armIndex = armCount - 1 - i;
    const HirNodeId elseTarget = (i == 0) ? elseId : conditionalIds[i - 1];
    ctx.add(HirConditionalExpression{conditionalIds[i], equalityIds[armIndex], thenIds[armIndex],
                                     elseTarget, function.resultType, HirValueCategory::Value,
                                     chained.matchSpan});
  }
}

void lowerLeadingLocalConditionalReturnFunction(PendingFunctionDeclaration&& function,
                                                HirFnCtx& ctx) {
  PendingLeadingLocalConditionalReturn leading =
      zc::mv(function.shape.get<LeadingLocalConditionalReturn>().leadingLocalConditionalReturn);
  const size_t bindingCount = leading.bindings.size();

  // Source-preorder layout: function, body, per binding (local, initializer),
  // then left operand, right operand, comparison, then arm value(s), else arm
  // value(s), conditional, return. A binary arm materializes three nodes
  // (left operand, right operand, binary); a leaf arm materializes one.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  zc::Vector<HirNodeId> localIds;
  zc::Vector<HirNodeId> initializerIds;
  zc::Vector<HirNodeId> arithLeftIds;
  zc::Vector<HirNodeId> arithRightIds;
  for (size_t index = 0; index < bindingCount; ++index) {
    localIds.add(ctx.allocNode(leading.bindings[index].declaratorNode));
    initializerIds.add(ctx.allocNode(leading.bindings[index].initializerNode));
    if (leading.bindings[index].kind == SequentialInitializerKind::PrimitiveBinary) {
      arithLeftIds.add(
          ctx.allocNode(ZC_ASSERT_NONNULL(leading.bindings[index].arithmeticLeft).sourceNode));
      arithRightIds.add(
          ctx.allocNode(ZC_ASSERT_NONNULL(leading.bindings[index].arithmeticRight).sourceNode));
    }
  }
  const HirNodeId leftId = ctx.allocNode(leading.left.sourceNode);
  const HirNodeId rightId = ctx.allocNode(leading.right.sourceNode);
  const HirNodeId equalityId = ctx.allocNode(ast::NodeId());
  // Arm nodes must be allocated before conditional and return to match the
  // verifier's fixed-id layout: equality, then arm(s), else arm(s),
  // conditional, return.
  const HirNodeId thenValueId = ctx.lowerArmValue(leading.thenArm);
  const HirNodeId elseValueId = ctx.lowerArmValue(leading.elseArm);
  const HirNodeId conditionalId = ctx.allocNode(leading.conditionalNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::mv(function.receiver),
                                 function.visibility.clone(), function.linkage,
                                 function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  for (const auto localId : localIds) { statements.add(localId); }
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, conditionalId, function.returnSpan});

  for (size_t index = 0; index < bindingCount; ++index) {
    const auto& binding = leading.bindings[index];
    size_t arithIndex = 0;
    switch (binding.kind) {
      case SequentialInitializerKind::Literal:
      case SequentialInitializerKind::EnumVariant:
      case SequentialInitializerKind::FoldedStringLength:
      case SequentialInitializerKind::FoldedLiteralUnary:
        ZC_IF_SOME(literal, binding.literal) {
          ctx.add(HirScalarLiteralExpression{initializerIds[index], binding.type, literal.clone(),
                                             HirValueCategory::Value, binding.initializerSpan});
        }
        break;
      case SequentialInitializerKind::ParameterReference:
        ZC_IF_SOME(parameter, binding.parameter) {
          ctx.add(HirParameterReferenceExpression{initializerIds[index], parameter.clone(),
                                                  binding.type, HirValueCategory::Place,
                                                  binding.initializerSpan});
        }
        break;
      case SequentialInitializerKind::LocalReference:
        ctx.add(HirLocalReferenceExpression{
            initializerIds[index], hirLocalId(static_cast<uint32_t>(binding.referencedLocal + 1)),
            binding.type, HirValueCategory::Place, binding.initializerSpan});
        break;
      case SequentialInitializerKind::PrimitiveBinary: {
        // Count how many arithmetic bindings preceded this one to index the
        // pre-allocated leaf operand nodes.
        for (size_t earlier = 0; earlier < index; ++earlier) {
          if (leading.bindings[earlier].kind == SequentialInitializerKind::PrimitiveBinary) {
            ++arithIndex;
          }
        }
        const auto& leftLeaf = ZC_ASSERT_NONNULL(binding.arithmeticLeft);
        const auto& rightLeaf = ZC_ASSERT_NONNULL(binding.arithmeticRight);
        ZC_IF_SOME(literal, leftLeaf.literal) {
          ctx.add(HirScalarLiteralExpression{arithLeftIds[arithIndex], binding.type,
                                             literal.clone(), HirValueCategory::Value,
                                             binding.initializerSpan});
        } else ZC_IF_SOME(parameter, leftLeaf.parameter) {
          ctx.add(HirParameterReferenceExpression{arithLeftIds[arithIndex], parameter.clone(),
                                                  binding.type, HirValueCategory::Place,
                                                  binding.initializerSpan});
        } else if (leftLeaf.isLocal) {
          ctx.add(HirLocalReferenceExpression{
              arithLeftIds[arithIndex],
              hirLocalId(static_cast<uint32_t>(leftLeaf.referencedLocal + 1)), binding.type,
              HirValueCategory::Place, binding.initializerSpan});
        }
        ZC_IF_SOME(literal, rightLeaf.literal) {
          ctx.add(HirScalarLiteralExpression{arithRightIds[arithIndex], binding.type,
                                             literal.clone(), HirValueCategory::Value,
                                             binding.initializerSpan});
        } else ZC_IF_SOME(parameter, rightLeaf.parameter) {
          ctx.add(HirParameterReferenceExpression{arithRightIds[arithIndex], parameter.clone(),
                                                  binding.type, HirValueCategory::Place,
                                                  binding.initializerSpan});
        } else if (rightLeaf.isLocal) {
          ctx.add(HirLocalReferenceExpression{
              arithRightIds[arithIndex],
              hirLocalId(static_cast<uint32_t>(rightLeaf.referencedLocal + 1)), binding.type,
              HirValueCategory::Place, binding.initializerSpan});
        }
        ctx.add(HirPrimitiveBinaryExpression{
            initializerIds[index], arithLeftIds[arithIndex], arithRightIds[arithIndex],
            binding.type, binding.type, HirValueCategory::Value,
            ZC_ASSERT_NONNULL(binding.arithmeticOperation), binding.initializerSpan});
        break;
      }
      case SequentialInitializerKind::Aggregate:
      case SequentialInitializerKind::PrimitiveUnary:
      case SequentialInitializerKind::Increment:
      case SequentialInitializerKind::PostfixIncrement:
      case SequentialInitializerKind::Cast:
      case SequentialInitializerKind::Ternary:
      case SequentialInitializerKind::EnumVariantConstruction:
      case SequentialInitializerKind::FoldedStringConcat:
      case SequentialInitializerKind::FoldedLiteralArithmetic:
      case SequentialInitializerKind::DirectCall:
        break;
    }
    ctx.add(HirLocalBinding{localIds[index], hirLocalId(static_cast<uint32_t>(index + 1)),
                            binding.type, initializerIds[index], binding.patternSpan,
                            binding.initializerSpan});
  }

  auto lowerConditionOperand = [&](HirNodeId destination,
                                   const PendingLeadingConditionOperand& operand) {
    ZC_IF_SOME(literal, operand.literal) {
      ctx.add(HirScalarLiteralExpression{destination, operand.type, literal.clone(),
                                         HirValueCategory::Value, operand.sourceSpan});
      return;
    }
    if (operand.isLocal) {
      ctx.add(HirLocalReferenceExpression{
          destination, hirLocalId(static_cast<uint32_t>(operand.referencedLocal + 1)), operand.type,
          HirValueCategory::Place, operand.sourceSpan});
      return;
    }
    ZC_IF_SOME(parameter, operand.parameter) {
      ctx.add(HirParameterReferenceExpression{destination, parameter.clone(), operand.type,
                                              HirValueCategory::Place, operand.sourceSpan});
    }
  };
  lowerConditionOperand(leftId, leading.left);
  lowerConditionOperand(rightId, leading.right);
  ctx.add(HirPrimitiveBinaryExpression{equalityId, leftId, rightId, leading.operandType,
                                       leading.conditionType, HirValueCategory::Value,
                                       leading.operation, leading.conditionSpan});
  ctx.add(HirConditionalExpression{conditionalId, equalityId, thenValueId, elseValueId,
                                   leading.resultType, HirValueCategory::Value,
                                   leading.returnSpan});
}

void lowerLoopBodyReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<LoopBodyReturn>();
  PendingLoopBodyReturn loopBody = zc::mv(shape.loopBodyReturn);
  const identity::SemanticTypeId localType = shape.local.type;
  const ir::CompactSpan localSpan = shape.local.sourceSpan;
  const ir::CompactSpan initializerSpan = ZC_ASSERT_NONNULL(shape.local.initializerSpan);
  const identity::SemanticTypeId placeType = shape.localReference.type;
  const HirValueCategory placeCategory = shape.localReference.category;
  const ir::CompactSpan placeSpan = shape.localReference.sourceSpan;
  const size_t writeCount = shape.localWrites.size();

  // Fixed-id layout: function, body, local, initializer, per-write
  // (write node, write value node), return, value, condition, loop, then
  // per-binary left+right. The body block lists [local, loop, return]; the
  // loop statement carries the write node ids as its body.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  zc::Vector<HirNodeId> writeIds;
  zc::Vector<HirNodeId> writeValueIds;
  for (size_t index = 0; index < writeCount; ++index) {
    ast::NodeId writeSource;
    ZC_IF_SOME(binary, shape.localWriteValues[index].binary) { writeSource = binary.sourceNode; }
    writeIds.add(ctx.allocNode(writeSource));
    writeValueIds.add(ctx.allocNode(writeSource));
  }
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);
  const HirNodeId loopConditionId = ctx.allocNode(ast::NodeId());
  const HirNodeId loopId = ctx.allocNode(loopBody.loopNode);
  // Binary operand nodes trail after the loop node, matching the verifier's
  // fixed-id layout (function, body, local, initializer, per-write write+value,
  // return, value, condition, loop, then per-binary left+right).
  zc::Vector<zc::Maybe<HirNodeId>> binaryLeftIds;
  zc::Vector<zc::Maybe<HirNodeId>> binaryRightIds;
  for (const auto& writeValue : shape.localWriteValues) {
    zc::Maybe<HirNodeId> leftId;
    zc::Maybe<HirNodeId> rightId;
    if (writeValue.binary != zc::none) {
      leftId = ctx.allocNode(ZC_ASSERT_NONNULL(writeValue.binary).left.sourceNode);
      rightId = ctx.allocNode(ZC_ASSERT_NONNULL(writeValue.binary).right.sourceNode);
    }
    binaryLeftIds.add(zc::mv(leftId));
    binaryRightIds.add(zc::mv(rightId));
  }

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(loopId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirParameterReferenceExpression{loopConditionId, loopBody.condition.parameter.clone(),
                                          loopBody.condition.type, loopBody.condition.category,
                                          loopBody.condition.sourceSpan});
  zc::Vector<HirNodeId> loopStatements;
  for (const auto writeId : writeIds) { loopStatements.add(writeId); }
  ctx.add(HirLoopStatement{loopId, loopConditionId, zc::mv(loopStatements), loopBody.condition.type,
                           HirValueCategory::Place, zc::mv(loopBody.loopSpan),
                           zc::mv(loopBody.breakSpan), zc::mv(loopBody.continueSpan)});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});

  // Initializer leaf (literal or parameter) at the initializer node, matching
  // the flat mut-local write arm.
  if (shape.literal != zc::none) {
    ZC_IF_SOME(literal, shape.literal) {
      ctx.add(HirScalarLiteralExpression{initializerId, localType, literal.clone(),
                                         HirValueCategory::Value, initializerSpan});
    }
  } else {
    ZC_IF_SOME(reference, shape.parameterReference) {
      ctx.add(HirParameterReferenceExpression{initializerId, reference.parameter.clone(),
                                              reference.type, reference.category,
                                              reference.sourceSpan});
    }
  }

  for (size_t index = 0; index < writeCount; ++index) {
    const HirLocalWriteStatement& write = shape.localWrites[index];
    const PendingLocalWriteValue& writeValue = shape.localWriteValues[index];
    ZC_IF_SOME(literal, writeValue.literal) {
      ctx.add(HirScalarLiteralExpression{writeValueIds[index], write.type, literal.clone(),
                                         HirValueCategory::Value, write.valueSpan});
    }
    ZC_IF_SOME(parameter, writeValue.parameter) {
      ctx.add(HirParameterReferenceExpression{writeValueIds[index], parameter.parameter.clone(),
                                              write.type, parameter.category,
                                              parameter.sourceSpan});
    }
    ZC_IF_SOME(binary, writeValue.binary) {
      HirNodeId leftId;
      HirNodeId rightId;
      ZC_IF_SOME(id, binaryLeftIds[index]) { leftId = id; }
      ZC_IF_SOME(id, binaryRightIds[index]) { rightId = id; }
      ctx.lowerArmLeaf(leftId, binary.left);
      ctx.lowerArmLeaf(rightId, binary.right);
      ctx.add(HirPrimitiveBinaryExpression{writeValueIds[index], leftId, rightId,
                                           binary.operandType, binary.type, HirValueCategory::Value,
                                           binary.operation, binary.sourceSpan});
    }
    ctx.add(HirLocalWriteStatement{writeIds[index], hirLocalId(1), write.field, write.type,
                                   writeValueIds[index], write.kind, write.sourceSpan,
                                   write.valueSpan});
  }

  ctx.add(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan,
                          initializerSpan});
  ctx.add(HirLocalReferenceExpression{valueId, hirLocalId(1), placeType, placeCategory, placeSpan});
}

void lowerComparisonLoopBodyReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<ComparisonLoopBodyReturn>();
  PendingComparisonLoopBodyReturn doWhile = zc::mv(shape.comparisonLoopBodyReturn);
  const identity::SemanticTypeId localType = shape.local.type;
  const ir::CompactSpan localSpan = shape.local.sourceSpan;
  const ir::CompactSpan initializerSpan = ZC_ASSERT_NONNULL(shape.local.initializerSpan);
  const identity::SemanticTypeId placeType = shape.localReference.type;
  const HirValueCategory placeCategory = shape.localReference.category;
  const ir::CompactSpan placeSpan = shape.localReference.sourceSpan;
  const size_t writeCount = shape.localWrites.size();

  // Fixed-id layout: function, body, local, initializer, per-write
  // (write node, write value node), comparison left, comparison right,
  // comparison condition, loop, return, return value, then per-binary
  // left+right. The body block lists [local, loop, return]; the loop
  // statement carries the write node ids as its body.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  zc::Vector<HirNodeId> writeIds;
  zc::Vector<HirNodeId> writeValueIds;
  for (size_t index = 0; index < writeCount; ++index) {
    ast::NodeId writeSource;
    ZC_IF_SOME(binary, shape.localWriteValues[index].binary) { writeSource = binary.sourceNode; }
    writeIds.add(ctx.allocNode(writeSource));
    writeValueIds.add(ctx.allocNode(writeSource));
  }
  const HirNodeId comparisonLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId comparisonRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId conditionId = ctx.allocNode(ast::NodeId());
  const HirNodeId loopId = ctx.allocNode(doWhile.loopNode);
  const HirNodeId returnId = ctx.allocNode(doWhile.returnNode);
  const HirNodeId returnValueId = ctx.allocNode(function.returnValueNode);
  // Binary operand nodes trail after the return value, matching the
  // verifier's fixed-id layout.
  zc::Vector<zc::Maybe<HirNodeId>> binaryLeftIds;
  zc::Vector<zc::Maybe<HirNodeId>> binaryRightIds;
  for (const auto& writeValue : shape.localWriteValues) {
    zc::Maybe<HirNodeId> leftId;
    zc::Maybe<HirNodeId> rightId;
    if (writeValue.binary != zc::none) {
      leftId = ctx.allocNode(ZC_ASSERT_NONNULL(writeValue.binary).left.sourceNode);
      rightId = ctx.allocNode(ZC_ASSERT_NONNULL(writeValue.binary).right.sourceNode);
    }
    binaryLeftIds.add(zc::mv(leftId));
    binaryRightIds.add(zc::mv(rightId));
  }

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(loopId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});

  // Comparison condition: `<local> <cmp> <literal>`. The bool result drives
  // the condition block's SwitchInt terminator in the MIR builder.
  ctx.add(HirLocalReferenceExpression{comparisonLeftId, doWhile.conditionLeft.local,
                                      doWhile.conditionLeft.type, doWhile.conditionLeft.category,
                                      doWhile.conditionLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{
      comparisonRightId, doWhile.conditionRight.type, zc::mv(doWhile.conditionRight.value),
      doWhile.conditionRight.category, doWhile.conditionRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{conditionId, comparisonLeftId, comparisonRightId,
                                       doWhile.condition.operandType, doWhile.condition.type,
                                       doWhile.condition.category, doWhile.condition.operation,
                                       doWhile.condition.sourceSpan});

  zc::Vector<HirNodeId> loopStatements;
  for (const auto writeId : writeIds) { loopStatements.add(writeId); }
  ctx.add(HirLoopStatement{loopId, conditionId, zc::mv(loopStatements), doWhile.condition.type,
                           HirValueCategory::Place, zc::mv(doWhile.loopSpan),
                           zc::mv(doWhile.breakSpan), zc::mv(doWhile.continueSpan), HirNodeId{},
                           false, false, doWhile.isDoWhile});
  ctx.add(HirReturnStatement{returnId, function.resultType, returnValueId, function.returnSpan});

  // Initializer leaf (literal or parameter) at the initializer node, matching
  // the flat mut-local write arm.
  if (shape.literal != zc::none) {
    ZC_IF_SOME(literal, shape.literal) {
      ctx.add(HirScalarLiteralExpression{initializerId, localType, literal.clone(),
                                         HirValueCategory::Value, initializerSpan});
    }
  } else {
    ZC_IF_SOME(reference, shape.parameterReference) {
      ctx.add(HirParameterReferenceExpression{initializerId, reference.parameter.clone(),
                                              reference.type, reference.category,
                                              reference.sourceSpan});
    }
  }

  for (size_t index = 0; index < writeCount; ++index) {
    const HirLocalWriteStatement& write = shape.localWrites[index];
    const PendingLocalWriteValue& writeValue = shape.localWriteValues[index];
    ZC_IF_SOME(literal, writeValue.literal) {
      ctx.add(HirScalarLiteralExpression{writeValueIds[index], write.type, literal.clone(),
                                         HirValueCategory::Value, write.valueSpan});
    }
    ZC_IF_SOME(parameter, writeValue.parameter) {
      ctx.add(HirParameterReferenceExpression{writeValueIds[index], parameter.parameter.clone(),
                                              write.type, parameter.category,
                                              parameter.sourceSpan});
    }
    ZC_IF_SOME(binary, writeValue.binary) {
      HirNodeId leftId;
      HirNodeId rightId;
      ZC_IF_SOME(id, binaryLeftIds[index]) { leftId = id; }
      ZC_IF_SOME(id, binaryRightIds[index]) { rightId = id; }
      ctx.lowerArmLeaf(leftId, binary.left);
      ctx.lowerArmLeaf(rightId, binary.right);
      ctx.add(HirPrimitiveBinaryExpression{writeValueIds[index], leftId, rightId,
                                           binary.operandType, binary.type, HirValueCategory::Value,
                                           binary.operation, binary.sourceSpan});
    }
    ctx.add(HirLocalWriteStatement{writeIds[index], hirLocalId(1), write.field, write.type,
                                   writeValueIds[index], write.kind, write.sourceSpan,
                                   write.valueSpan});
  }

  ctx.add(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan,
                          initializerSpan});
  ctx.add(HirLocalReferenceExpression{returnValueId, hirLocalId(1), placeType, placeCategory,
                                      placeSpan});
}

void lowerForLoopReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<ForLoopReturn>();
  PendingForLoopReturn forLoop = zc::mv(shape.forLoopReturn);

  // Fixed-id layout: function, body, local, initializer, comparison left,
  // comparison right, comparison condition, arithmetic left, arithmetic right,
  // arithmetic write value, write, loop, return, return value. The body block
  // lists [local, loop, return]; the loop statement carries the write node id
  // as its body.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId comparisonLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId comparisonRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId conditionId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeValueLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeValueRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeValueId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeId = ctx.allocNode(ast::NodeId());
  const HirNodeId loopId = ctx.allocNode(forLoop.loopNode);
  const HirNodeId returnId = ctx.allocNode(forLoop.returnNode);
  const HirNodeId returnValueId = ctx.allocNode(function.returnValueNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(loopId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, returnValueId, function.returnSpan});

  // Init local binding: `let i = 0` with its scalar literal initializer.
  ctx.add(HirScalarLiteralExpression{initializerId, forLoop.initLiteral.type,
                                     zc::mv(forLoop.initLiteral.value),
                                     forLoop.initLiteral.category, forLoop.initLiteral.sourceSpan});
  ctx.add(HirLocalBinding{localId, forLoop.local.local, forLoop.local.type, initializerId,
                          forLoop.local.sourceSpan,
                          ZC_ASSERT_NONNULL(forLoop.local.initializerSpan)});

  // Loop condition: `i < 10`, a comparison of the init local against a scalar
  // literal. The bool result drives the loop header's SwitchInt terminator.
  ctx.add(HirLocalReferenceExpression{comparisonLeftId, forLoop.conditionLeft.local,
                                      forLoop.conditionLeft.type, forLoop.conditionLeft.category,
                                      forLoop.conditionLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{
      comparisonRightId, forLoop.conditionRight.type, zc::mv(forLoop.conditionRight.value),
      forLoop.conditionRight.category, forLoop.conditionRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{conditionId, comparisonLeftId, comparisonRightId,
                                       forLoop.condition.operandType, forLoop.condition.type,
                                       forLoop.condition.category, forLoop.condition.operation,
                                       forLoop.condition.sourceSpan});

  // Update write: `i = i + 1`, an arithmetic binary over the init local and a
  // scalar literal, materialized as the loop body's sole statement.
  ctx.add(HirLocalReferenceExpression{writeValueLeftId, forLoop.writeValueLeft.local,
                                      forLoop.writeValueLeft.type, forLoop.writeValueLeft.category,
                                      forLoop.writeValueLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{
      writeValueRightId, forLoop.writeValueRight.type, zc::mv(forLoop.writeValueRight.value),
      forLoop.writeValueRight.category, forLoop.writeValueRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{writeValueId, writeValueLeftId, writeValueRightId,
                                       forLoop.writeValue.operandType, forLoop.writeValue.type,
                                       forLoop.writeValue.category, forLoop.writeValue.operation,
                                       forLoop.writeValue.sourceSpan});
  ctx.add(HirLocalWriteStatement{writeId, forLoop.write.local, forLoop.write.field,
                                 forLoop.write.type, writeValueId, forLoop.write.kind,
                                 forLoop.write.sourceSpan, forLoop.write.valueSpan});

  zc::Vector<HirNodeId> loopStatements;
  loopStatements.add(writeId);
  ctx.add(HirLoopStatement{loopId, conditionId, zc::mv(loopStatements), forLoop.condition.type,
                           HirValueCategory::Place, zc::mv(forLoop.loopSpan),
                           zc::mv(forLoop.breakSpan), zc::mv(forLoop.continueSpan)});
  ctx.add(HirScalarLiteralExpression{returnValueId, function.resultType, shape.literal.clone(),
                                     HirValueCategory::Value, function.valueSpan});
}

void lowerForLoopAccumulatorReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  PendingForLoopAccumulatorReturn forLoop =
      zc::mv(function.shape.get<ForLoopAccumulatorReturn>().forLoopAccumulatorReturn);
  const size_t accumulatorCount = forLoop.accumulators.size();

  // Fixed-id layout: function, body, then per accumulator (local binding, init
  // literal), then loop-init (local binding, init literal), comparison (left,
  // right, condition), then per accumulator body write (left, right, value,
  // write), then update (left, right, value, write), loop, return, return
  // value reference. Total: 14 + 6N nodes. The body block lists [accumulator
  // locals..., loop-init local, loop, return]; the loop statement carries the
  // body-write and update-write node ids as its body.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});

  zc::Vector<HirNodeId> bodyStatements;
  zc::Vector<HirNodeId> loopStatements;

  // Accumulator local bindings: `mut x = 0` with scalar literal initializers.
  for (size_t k = 0; k < accumulatorCount; ++k) {
    auto& acc = forLoop.accumulators[k];
    const HirNodeId accLocalId = ctx.allocNode(acc.bindingNode);
    const HirNodeId accInitId = ctx.allocNode(ast::NodeId());
    ctx.add(HirScalarLiteralExpression{accInitId, acc.initLiteral.type,
                                       zc::mv(acc.initLiteral.value), acc.initLiteral.category,
                                       acc.initLiteral.sourceSpan});
    ctx.add(HirLocalBinding{accLocalId, acc.local.local, acc.local.type, accInitId,
                            acc.local.sourceSpan, ZC_ASSERT_NONNULL(acc.local.initializerSpan)});
    bodyStatements.add(accLocalId);
  }

  // Loop-init local binding: `let i = 0` with its scalar literal initializer.
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  ctx.add(HirScalarLiteralExpression{initializerId, forLoop.initLiteral.type,
                                     zc::mv(forLoop.initLiteral.value),
                                     forLoop.initLiteral.category, forLoop.initLiteral.sourceSpan});
  ctx.add(HirLocalBinding{localId, forLoop.local.local, forLoop.local.type, initializerId,
                          forLoop.local.sourceSpan,
                          ZC_ASSERT_NONNULL(forLoop.local.initializerSpan)});
  bodyStatements.add(localId);

  // Loop condition: `i < 10`, a comparison of the init local against a scalar
  // literal. The bool result drives the loop header's SwitchInt terminator.
  const HirNodeId comparisonLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId comparisonRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId conditionId = ctx.allocNode(ast::NodeId());
  ctx.add(HirLocalReferenceExpression{comparisonLeftId, forLoop.conditionLeft.local,
                                      forLoop.conditionLeft.type, forLoop.conditionLeft.category,
                                      forLoop.conditionLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{
      comparisonRightId, forLoop.conditionRight.type, zc::mv(forLoop.conditionRight.value),
      forLoop.conditionRight.category, forLoop.conditionRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{conditionId, comparisonLeftId, comparisonRightId,
                                       forLoop.condition.operandType, forLoop.condition.type,
                                       forLoop.condition.category, forLoop.condition.operation,
                                       forLoop.condition.sourceSpan});

  // Body writes: `x = x + i` or `x = x + 1`, arithmetic binaries over each
  // accumulator and the loop init local or a scalar literal.
  for (size_t k = 0; k < accumulatorCount; ++k) {
    auto& acc = forLoop.accumulators[k];
    const HirNodeId bodyWriteLeftId = ctx.allocNode(ast::NodeId());
    const HirNodeId bodyWriteRightId = ctx.allocNode(ast::NodeId());
    const HirNodeId bodyWriteValueId = ctx.allocNode(ast::NodeId());
    const HirNodeId bodyWriteId = ctx.allocNode(acc.writeNode);
    ctx.add(HirLocalReferenceExpression{bodyWriteLeftId, acc.bodyWriteLeft.local,
                                        acc.bodyWriteLeft.type, acc.bodyWriteLeft.category,
                                        acc.bodyWriteLeft.sourceSpan});
    if (acc.bodyWriteRightIsLiteral) {
      const auto& lit = ZC_ASSERT_NONNULL(acc.bodyWriteRightLiteral);
      ctx.add(HirScalarLiteralExpression{bodyWriteRightId, lit.type, lit.value.clone(),
                                         lit.category, lit.sourceSpan});
    } else {
      const auto& ref = ZC_ASSERT_NONNULL(acc.bodyWriteRight);
      ctx.add(HirLocalReferenceExpression{bodyWriteRightId, ref.local, ref.type, ref.category,
                                          ref.sourceSpan});
    }
    ctx.add(HirPrimitiveBinaryExpression{bodyWriteValueId, bodyWriteLeftId, bodyWriteRightId,
                                         acc.bodyWriteValue.operandType, acc.bodyWriteValue.type,
                                         acc.bodyWriteValue.category, acc.bodyWriteValue.operation,
                                         acc.bodyWriteValue.sourceSpan});
    ctx.add(HirLocalWriteStatement{bodyWriteId, acc.bodyWrite.local, acc.bodyWrite.field,
                                   acc.bodyWrite.type, bodyWriteValueId, acc.bodyWrite.kind,
                                   acc.bodyWrite.sourceSpan, acc.bodyWrite.valueSpan});
    loopStatements.add(bodyWriteId);
  }

  // Update write: `i = i + 1`, an arithmetic binary over the init local and a
  // scalar literal, materialized as the loop body's last statement.
  const HirNodeId writeValueLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeValueRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeValueId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeId = ctx.allocNode(ast::NodeId());
  ctx.add(HirLocalReferenceExpression{writeValueLeftId, forLoop.writeValueLeft.local,
                                      forLoop.writeValueLeft.type, forLoop.writeValueLeft.category,
                                      forLoop.writeValueLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{
      writeValueRightId, forLoop.writeValueRight.type, zc::mv(forLoop.writeValueRight.value),
      forLoop.writeValueRight.category, forLoop.writeValueRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{writeValueId, writeValueLeftId, writeValueRightId,
                                       forLoop.writeValue.operandType, forLoop.writeValue.type,
                                       forLoop.writeValue.category, forLoop.writeValue.operation,
                                       forLoop.writeValue.sourceSpan});
  ctx.add(HirLocalWriteStatement{writeId, forLoop.write.local, forLoop.write.field,
                                 forLoop.write.type, writeValueId, forLoop.write.kind,
                                 forLoop.write.sourceSpan, forLoop.write.valueSpan});
  loopStatements.add(writeId);

  // If-guarded break condition: `if (i == <lit>) { break; }`. Materialize the
  // comparison (left local-ref, right literal, binary) and wire the binary node
  // id to the loop statement's breakCondition field. The MIR builder lowers a
  // guard block that evaluates this comparison before the accumulator writes.
  HirNodeId breakConditionId{};
  if (forLoop.breakCondition != zc::none) {
    const HirNodeId breakCondLeftId = ctx.allocNode(ast::NodeId());
    const HirNodeId breakCondRightId = ctx.allocNode(ast::NodeId());
    breakConditionId = ctx.allocNode(ast::NodeId());
    const auto& breakCondLeft = ZC_ASSERT_NONNULL(forLoop.breakConditionLeft);
    const auto& breakCondRight = ZC_ASSERT_NONNULL(forLoop.breakConditionRight);
    const auto& breakCond = ZC_ASSERT_NONNULL(forLoop.breakCondition);
    ctx.add(HirLocalReferenceExpression{breakCondLeftId, breakCondLeft.local, breakCondLeft.type,
                                        breakCondLeft.category, breakCondLeft.sourceSpan});
    ctx.add(HirScalarLiteralExpression{breakCondRightId, breakCondRight.type,
                                       breakCondRight.value.clone(), breakCondRight.category,
                                       breakCondRight.sourceSpan});
    ctx.add(HirPrimitiveBinaryExpression{breakConditionId, breakCondLeftId, breakCondRightId,
                                         breakCond.operandType, breakCond.type, breakCond.category,
                                         breakCond.operation, breakCond.sourceSpan});
  }

  const HirNodeId loopId = ctx.allocNode(forLoop.loopNode);
  const HirNodeId returnId = ctx.allocNode(forLoop.returnNode);
  const HirNodeId returnValueId = ctx.allocNode(function.returnValueNode);
  bodyStatements.add(loopId);
  bodyStatements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(bodyStatements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, returnValueId, function.returnSpan});
  ctx.add(HirLoopStatement{loopId, conditionId, zc::mv(loopStatements), forLoop.condition.type,
                           HirValueCategory::Place, zc::mv(forLoop.loopSpan),
                           zc::mv(forLoop.breakSpan), zc::mv(forLoop.continueSpan),
                           breakConditionId});
  // The return value is a place reference to the first accumulator local.
  ctx.add(HirLocalReferenceExpression{
      returnValueId, forLoop.returnReference.local, forLoop.returnReference.type,
      forLoop.returnReference.category, forLoop.returnReference.sourceSpan});
}

void lowerForInLoopAccumulatorReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  PendingForInLoopAccumulatorReturn forIn =
      zc::mv(function.shape.get<ForInLoopAccumulatorReturn>().forInLoopAccumulatorReturn);
  const size_t accumulatorCount = forIn.accumulators.size();
  const size_t elementCount = forIn.elements.size();

  // Fixed-id layout: function, body, then per accumulator (local binding, init
  // literal), then per element per accumulator (left ref, right literal, binary,
  // write), then return, return value reference. Total: 4 + 2N + 4NM nodes.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});

  zc::Vector<HirNodeId> bodyStatements;

  // Accumulator local bindings: `mut x = 0` with scalar literal initializers.
  for (size_t k = 0; k < accumulatorCount; ++k) {
    auto& acc = forIn.accumulators[k];
    const HirNodeId accLocalId = ctx.allocNode(acc.bindingNode);
    const HirNodeId accInitId = ctx.allocNode(ast::NodeId());
    ctx.add(HirScalarLiteralExpression{accInitId, acc.initLiteral.type,
                                       zc::mv(acc.initLiteral.value), acc.initLiteral.category,
                                       acc.initLiteral.sourceSpan});
    ctx.add(HirLocalBinding{accLocalId, acc.local.local, acc.local.type, accInitId,
                            acc.local.sourceSpan, ZC_ASSERT_NONNULL(acc.local.initializerSpan)});
    bodyStatements.add(accLocalId);
  }

  // Unrolled body writes: for each array element, for each accumulator,
  // materialize `<acc> = <acc> <bin> <element>;`. The for-in binding is
  // substituted with the element literal at compile time.
  for (size_t e = 0; e < elementCount; ++e) {
    auto& element = forIn.elements[e];
    for (size_t k = 0; k < accumulatorCount; ++k) {
      auto& acc = forIn.accumulators[k];
      const HirNodeId writeLeftId = ctx.allocNode(ast::NodeId());
      const HirNodeId writeRightId = ctx.allocNode(ast::NodeId());
      const HirNodeId writeValueId = ctx.allocNode(ast::NodeId());
      const HirNodeId writeId = ctx.allocNode(forIn.bodyWriteNodes[k]);
      ctx.add(HirLocalReferenceExpression{writeLeftId, acc.local.local, acc.local.type,
                                          HirValueCategory::Place, forIn.leftSpan});
      ctx.add(HirScalarLiteralExpression{writeRightId, element.type, element.value.clone(),
                                         element.category, element.sourceSpan});
      ctx.add(HirPrimitiveBinaryExpression{
          writeValueId, writeLeftId, writeRightId, forIn.operandType, forIn.resultType,
          HirValueCategory::Value, forIn.operation, forIn.valueSpan});
      ctx.add(HirLocalWriteStatement{writeId, acc.local.local, zc::none, forIn.resultType,
                                     writeValueId, HirLocalWriteKind::Overwrite, forIn.writeSpan,
                                     forIn.valueSpan});
      bodyStatements.add(writeId);
    }
  }

  const HirNodeId returnId = ctx.allocNode(forIn.returnNode);
  const HirNodeId returnValueId = ctx.allocNode(function.returnValueNode);
  bodyStatements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(bodyStatements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, returnValueId, function.returnSpan});
  // The return value is a place reference to the first accumulator local.
  ctx.add(HirLocalReferenceExpression{returnValueId, forIn.returnReference.local,
                                      forIn.returnReference.type, forIn.returnReference.category,
                                      forIn.returnReference.sourceSpan});
}

void lowerNestedForLoopAccumulatorReturnFunction(PendingFunctionDeclaration&& function,
                                                 HirFnCtx& ctx) {
  PendingNestedForLoopAccumulatorReturn nested =
      zc::mv(function.shape.get<NestedForLoopAccumulatorReturn>().nestedForLoopAccumulatorReturn);
  const size_t accumulatorCount = nested.accumulators.size();

  // Fixed-id layout: function, body, then per accumulator (local binding, init
  // literal), then outer-init (local binding, init literal), outer comparison
  // (left, right, condition), then inner-init (local binding, init literal),
  // inner comparison (left, right, condition), then per accumulator body write
  // (left, right, value, write), then inner update (left, right, value, write),
  // inner loop, then outer update (left, right, value, write), outer loop,
  // return, return value reference. Total: 24 + 6N nodes.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});

  zc::Vector<HirNodeId> bodyStatements;
  zc::Vector<HirNodeId> outerLoopStatements;
  zc::Vector<HirNodeId> innerLoopStatements;

  // Accumulator local bindings: `mut x = 0` with scalar literal initializers.
  for (size_t k = 0; k < accumulatorCount; ++k) {
    auto& acc = nested.accumulators[k];
    const HirNodeId accLocalId = ctx.allocNode(acc.bindingNode);
    const HirNodeId accInitId = ctx.allocNode(ast::NodeId());
    ctx.add(HirScalarLiteralExpression{accInitId, acc.initLiteral.type,
                                       zc::mv(acc.initLiteral.value), acc.initLiteral.category,
                                       acc.initLiteral.sourceSpan});
    ctx.add(HirLocalBinding{accLocalId, acc.local.local, acc.local.type, accInitId,
                            acc.local.sourceSpan, ZC_ASSERT_NONNULL(acc.local.initializerSpan)});
    bodyStatements.add(accLocalId);
  }

  // Outer loop-init local binding: `let i = 0` with scalar literal initializer.
  const HirNodeId outerLocalId = ctx.allocNode(ast::NodeId());
  const HirNodeId outerInitializerId = ctx.allocNode(ast::NodeId());
  ctx.add(HirScalarLiteralExpression{
      outerInitializerId, nested.outerInitLiteral.type, zc::mv(nested.outerInitLiteral.value),
      nested.outerInitLiteral.category, nested.outerInitLiteral.sourceSpan});
  ctx.add(HirLocalBinding{outerLocalId, nested.outerLocal.local, nested.outerLocal.type,
                          outerInitializerId, nested.outerLocal.sourceSpan,
                          ZC_ASSERT_NONNULL(nested.outerLocal.initializerSpan)});
  bodyStatements.add(outerLocalId);

  // Outer loop condition: `i < 3`, a comparison of the outer init local
  // against a scalar literal.
  const HirNodeId outerCmpLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId outerCmpRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId outerConditionId = ctx.allocNode(ast::NodeId());
  ctx.add(HirLocalReferenceExpression{
      outerCmpLeftId, nested.outerConditionLeft.local, nested.outerConditionLeft.type,
      nested.outerConditionLeft.category, nested.outerConditionLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{
      outerCmpRightId, nested.outerConditionRight.type, zc::mv(nested.outerConditionRight.value),
      nested.outerConditionRight.category, nested.outerConditionRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{
      outerConditionId, outerCmpLeftId, outerCmpRightId, nested.outerCondition.operandType,
      nested.outerCondition.type, nested.outerCondition.category, nested.outerCondition.operation,
      nested.outerCondition.sourceSpan});

  // Inner loop-init local binding: `let j = 0` with scalar literal initializer.
  const HirNodeId innerLocalId = ctx.allocNode(ast::NodeId());
  const HirNodeId innerInitializerId = ctx.allocNode(ast::NodeId());
  ctx.add(HirScalarLiteralExpression{
      innerInitializerId, nested.innerInitLiteral.type, zc::mv(nested.innerInitLiteral.value),
      nested.innerInitLiteral.category, nested.innerInitLiteral.sourceSpan});
  ctx.add(HirLocalBinding{innerLocalId, nested.innerLocal.local, nested.innerLocal.type,
                          innerInitializerId, nested.innerLocal.sourceSpan,
                          ZC_ASSERT_NONNULL(nested.innerLocal.initializerSpan)});

  // Inner loop condition: `j < 3`, a comparison of the inner init local
  // against a scalar literal.
  const HirNodeId innerCmpLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId innerCmpRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId innerConditionId = ctx.allocNode(ast::NodeId());
  ctx.add(HirLocalReferenceExpression{
      innerCmpLeftId, nested.innerConditionLeft.local, nested.innerConditionLeft.type,
      nested.innerConditionLeft.category, nested.innerConditionLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{
      innerCmpRightId, nested.innerConditionRight.type, zc::mv(nested.innerConditionRight.value),
      nested.innerConditionRight.category, nested.innerConditionRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{
      innerConditionId, innerCmpLeftId, innerCmpRightId, nested.innerCondition.operandType,
      nested.innerCondition.type, nested.innerCondition.category, nested.innerCondition.operation,
      nested.innerCondition.sourceSpan});

  // Accumulator body writes: `sum = sum + 1`, arithmetic binaries over each
  // accumulator and the inner init local or a scalar literal. These live in
  // the inner loop body.
  for (size_t k = 0; k < accumulatorCount; ++k) {
    auto& acc = nested.accumulators[k];
    const HirNodeId bodyWriteLeftId = ctx.allocNode(ast::NodeId());
    const HirNodeId bodyWriteRightId = ctx.allocNode(ast::NodeId());
    const HirNodeId bodyWriteValueId = ctx.allocNode(ast::NodeId());
    const HirNodeId bodyWriteId = ctx.allocNode(acc.writeNode);
    ctx.add(HirLocalReferenceExpression{bodyWriteLeftId, acc.bodyWriteLeft.local,
                                        acc.bodyWriteLeft.type, acc.bodyWriteLeft.category,
                                        acc.bodyWriteLeft.sourceSpan});
    if (acc.bodyWriteRightIsLiteral) {
      const auto& lit = ZC_ASSERT_NONNULL(acc.bodyWriteRightLiteral);
      ctx.add(HirScalarLiteralExpression{bodyWriteRightId, lit.type, lit.value.clone(),
                                         lit.category, lit.sourceSpan});
    } else {
      const auto& ref = ZC_ASSERT_NONNULL(acc.bodyWriteRight);
      ctx.add(HirLocalReferenceExpression{bodyWriteRightId, ref.local, ref.type, ref.category,
                                          ref.sourceSpan});
    }
    ctx.add(HirPrimitiveBinaryExpression{bodyWriteValueId, bodyWriteLeftId, bodyWriteRightId,
                                         acc.bodyWriteValue.operandType, acc.bodyWriteValue.type,
                                         acc.bodyWriteValue.category, acc.bodyWriteValue.operation,
                                         acc.bodyWriteValue.sourceSpan});
    ctx.add(HirLocalWriteStatement{bodyWriteId, acc.bodyWrite.local, acc.bodyWrite.field,
                                   acc.bodyWrite.type, bodyWriteValueId, acc.bodyWrite.kind,
                                   acc.bodyWrite.sourceSpan, acc.bodyWrite.valueSpan});
    innerLoopStatements.add(bodyWriteId);
  }

  // Inner loop update write: `j = j + 1`, an arithmetic binary over the inner
  // init local and a scalar literal. This is the inner loop body's last
  // statement.
  const HirNodeId innerWriteLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId innerWriteRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId innerWriteValueId = ctx.allocNode(ast::NodeId());
  const HirNodeId innerWriteId = ctx.allocNode(ast::NodeId());
  ctx.add(HirLocalReferenceExpression{
      innerWriteLeftId, nested.innerWriteValueLeft.local, nested.innerWriteValueLeft.type,
      nested.innerWriteValueLeft.category, nested.innerWriteValueLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{innerWriteRightId, nested.innerWriteValueRight.type,
                                     zc::mv(nested.innerWriteValueRight.value),
                                     nested.innerWriteValueRight.category,
                                     nested.innerWriteValueRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{
      innerWriteValueId, innerWriteLeftId, innerWriteRightId, nested.innerWriteValue.operandType,
      nested.innerWriteValue.type, nested.innerWriteValue.category,
      nested.innerWriteValue.operation, nested.innerWriteValue.sourceSpan});
  ctx.add(HirLocalWriteStatement{innerWriteId, nested.innerWrite.local, nested.innerWrite.field,
                                 nested.innerWrite.type, innerWriteValueId, nested.innerWrite.kind,
                                 nested.innerWrite.sourceSpan, nested.innerWrite.valueSpan});
  innerLoopStatements.add(innerWriteId);

  // Inner loop statement. A labeled break/continue in the inner body targets
  // the outer loop; the flags tell the MIR builder which terminator to emit.
  const HirNodeId innerLoopId = ctx.allocNode(nested.innerLoopNode);
  ctx.add(HirLoopStatement{
      innerLoopId, innerConditionId, zc::mv(innerLoopStatements), nested.innerCondition.type,
      HirValueCategory::Place, zc::mv(nested.innerLoopSpan), zc::mv(nested.innerBreakSpan),
      zc::mv(nested.innerContinueSpan), HirNodeId{}, nested.innerBreakTargetsEnclosing,
      nested.innerContinueTargetsEnclosing});
  outerLoopStatements.add(innerLocalId);
  outerLoopStatements.add(innerLoopId);

  // Outer loop update write: `i = i + 1`, an arithmetic binary over the outer
  // init local and a scalar literal. This is the outer loop body's last
  // statement, after the inner loop.
  const HirNodeId outerWriteLeftId = ctx.allocNode(ast::NodeId());
  const HirNodeId outerWriteRightId = ctx.allocNode(ast::NodeId());
  const HirNodeId outerWriteValueId = ctx.allocNode(ast::NodeId());
  const HirNodeId outerWriteId = ctx.allocNode(ast::NodeId());
  ctx.add(HirLocalReferenceExpression{
      outerWriteLeftId, nested.outerWriteValueLeft.local, nested.outerWriteValueLeft.type,
      nested.outerWriteValueLeft.category, nested.outerWriteValueLeft.sourceSpan});
  ctx.add(HirScalarLiteralExpression{outerWriteRightId, nested.outerWriteValueRight.type,
                                     zc::mv(nested.outerWriteValueRight.value),
                                     nested.outerWriteValueRight.category,
                                     nested.outerWriteValueRight.sourceSpan});
  ctx.add(HirPrimitiveBinaryExpression{
      outerWriteValueId, outerWriteLeftId, outerWriteRightId, nested.outerWriteValue.operandType,
      nested.outerWriteValue.type, nested.outerWriteValue.category,
      nested.outerWriteValue.operation, nested.outerWriteValue.sourceSpan});
  ctx.add(HirLocalWriteStatement{outerWriteId, nested.outerWrite.local, nested.outerWrite.field,
                                 nested.outerWrite.type, outerWriteValueId, nested.outerWrite.kind,
                                 nested.outerWrite.sourceSpan, nested.outerWrite.valueSpan});
  outerLoopStatements.add(outerWriteId);

  // Outer loop statement.
  const HirNodeId outerLoopId = ctx.allocNode(nested.outerLoopNode);
  const HirNodeId returnId = ctx.allocNode(nested.returnNode);
  const HirNodeId returnValueId = ctx.allocNode(function.returnValueNode);
  bodyStatements.add(outerLoopId);
  bodyStatements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(bodyStatements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, returnValueId, function.returnSpan});
  ctx.add(HirLoopStatement{outerLoopId, outerConditionId, zc::mv(outerLoopStatements),
                           nested.outerCondition.type, HirValueCategory::Place,
                           zc::mv(nested.outerLoopSpan), zc::none, zc::none});
  // The return value is a place reference to the first accumulator local.
  ctx.add(HirLocalReferenceExpression{returnValueId, nested.returnReference.local,
                                      nested.returnReference.type, nested.returnReference.category,
                                      nested.returnReference.sourceSpan});
}

}  // namespace detail
}  // namespace zomlang::compiler::hir
