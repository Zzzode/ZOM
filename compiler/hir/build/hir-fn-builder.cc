// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/hir-fn-builder.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir {
namespace detail {

void HirFnCtx::pushLoopContext(LoopContext context) { loopContexts.push(zc::mv(context)); }

void HirFnCtx::popLoopContext() noexcept { loopContexts.pop(); }

zc::Maybe<const LoopContext&> HirFnCtx::resolveLoopTarget(
    zc::Maybe<ast::IdentId> label) const noexcept {
  return loopContexts.resolveTarget(label);
}

void HirFnCtx::lowerArmLeaf(HirNodeId destination, const PendingConditionalArm& leaf) {
  ZC_IF_SOME(reference, leaf.parameter) {
    add(HirParameterReferenceExpression{destination, reference.parameter.clone(), leaf.type,
                                        HirValueCategory::Place, leaf.sourceSpan});
    return;
  }
  ZC_IF_SOME(local, leaf.local) {
    add(HirLocalReferenceExpression{destination, local.local, local.type, local.category,
                                    local.sourceSpan});
    return;
  }
  ZC_IF_SOME(projection, leaf.fieldProjection) {
    add(HirLocalFieldProjectionExpression{destination, projection.local, projection.field,
                                          projection.receiverType, leaf.type,
                                          HirValueCategory::Value, leaf.sourceSpan});
    return;
  }
  ZC_IF_SOME(projection, leaf.parameterFieldProjection) {
    add(HirParameterFieldProjectionExpression{
        destination, projection.parameter.clone(), projection.receiverType, projection.field,
        projection.type, HirValueCategory::Place, leaf.sourceSpan, projection.fieldIndex});
    return;
  }
  ZC_IF_SOME(binary, leaf.binary) {
    // A nested binary arm: allocate child ids and recursively lower them. The
    // desugar flags are false for nested binaries; only the top-level write
    // binary carries them.
    const HirNodeId leftId = allocNode(binary.left->sourceNode);
    const HirNodeId rightId = allocNode(binary.right->sourceNode);
    lowerArmLeaf(leftId, *binary.left);
    lowerArmLeaf(rightId, *binary.right);
    add(HirPrimitiveBinaryExpression{destination, leftId, rightId, binary.operandType, leaf.type,
                                     HirValueCategory::Value, binary.operation, leaf.sourceSpan});
    return;
  }
  ZC_IF_SOME(literal, leaf.literal) {
    add(HirScalarLiteralExpression{destination, leaf.type, literal.clone(), HirValueCategory::Value,
                                   leaf.sourceSpan});
  }
}

HirNodeId HirFnCtx::lowerArmValue(const PendingConditionalArm& arm) {
  ZC_IF_SOME(binary, arm.binary) {
    const HirNodeId leftId = allocNode(binary.left->sourceNode);
    const HirNodeId rightId = allocNode(binary.right->sourceNode);
    const HirNodeId binaryId = allocNode(arm.sourceNode);
    lowerArmLeaf(leftId, *binary.left);
    lowerArmLeaf(rightId, *binary.right);
    add(HirPrimitiveBinaryExpression{binaryId, leftId, rightId, binary.operandType, arm.type,
                                     HirValueCategory::Value, binary.operation, arm.sourceSpan});
    return binaryId;
  }
  const HirNodeId valueId = allocNode(arm.sourceNode);
  lowerArmLeaf(valueId, arm);
  return valueId;
}

namespace {

/// \brief Emits the shared function header record, consuming its parameters and
/// the optional inherent-method receiver.
HirFunctionDeclaration lowerFunctionHeader(HirNodeId functionId, HirNodeId bodyId,
                                           PendingFunctionDeclaration& function) {
  return HirFunctionDeclaration{functionId,
                                function.definition,
                                function.resultType,
                                zc::mv(function.parameters),
                                zc::mv(function.receiver),
                                function.visibility.clone(),
                                function.linkage,
                                function.declarationSpan,
                                bodyId,
                                zc::none};
}

}  // namespace

void lowerDynCarrierFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  auto& body = function.shape.get<DynCarrierBody>();
  auto declaration = lowerFunctionHeader(functionId, bodyId, function);
  declaration.returnErasure = zc::mv(body.returnErasure);
  ctx.add(zc::mv(declaration));
  const auto lowerWrite = [&](PendingDynWrite& pending) {
    const auto node = ctx.allocNode(pending.anchor);
    pending.write.node = node;
    pending.write.value = ctx.lowerDynExpression(pending.value);
    ctx.add(zc::mv(pending.write));
    return node;
  };
  zc::Vector<HirNodeId> statements;
  for (auto& statement : body.statements) {
    ZC_SWITCH_ONEOF(statement) {
      ZC_CASE_ONEOF(index, size_t) {
        auto& local = body.locals[index];
        statements.add(ctx.allocNode(local.declarator));
        local.binding.node = statements.back();
        local.binding.initializer = ctx.lowerDynExpression(local.initializer);
        ctx.add(zc::mv(local.binding));
      }
      ZC_CASE_ONEOF(write, PendingDynWrite) { statements.add(lowerWrite(write)); }
      ZC_CASE_ONEOF(conditional, PendingDynConditionalWrite) {
        const auto node = ctx.allocNode(conditional.anchor);
        const auto condition = ctx.lowerDynExpression(conditional.condition);
        const auto thenWrite = lowerWrite(conditional.thenWrite);
        HirNodeId elseWrite;
        ZC_IF_SOME(write, conditional.elseWrite) { elseWrite = lowerWrite(write); }
        ctx.add(HirConditionalLocalWriteStatement{node, condition, thenWrite, elseWrite,
                                                  conditional.condition.type,
                                                  HirValueCategory::Value, conditional.sourceSpan});
        statements.add(node);
      }
      ZC_CASE_ONEOF(call, PendingDynExpression) { statements.add(ctx.lowerDynExpression(call)); }
    }
  }
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId result = ctx.lowerDynExpression(body.result);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, result, function.returnSpan});
}

void lowerScalarReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(lowerFunctionHeader(functionId, bodyId, function));
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  if (function.shape.is<ScalarLiteralReturn>()) {
    ctx.add(HirScalarLiteralExpression{valueId, function.resultType,
                                       zc::mv(function.shape.get<ScalarLiteralReturn>().literal),
                                       HirValueCategory::Value, function.valueSpan});
  } else {
    const auto& ref = function.shape.get<ParameterReferenceReturn>().parameterReference;
    ctx.add(HirParameterReferenceExpression{valueId, ref.parameter.clone(), ref.type, ref.category,
                                            ref.sourceSpan});
  }
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
}

void lowerLocalReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const bool isLengthFold = function.shape.is<StaticLengthReturn>();
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = isLengthFold ? HirNodeId() : ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(lowerFunctionHeader(functionId, bodyId, function));
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});

  if (isLengthFold) {
    const auto& foldLocal = function.shape.get<StaticLengthReturn>().local;
    ctx.add(HirLocalBinding{localId, hirLocalId(1), foldLocal.type, zc::none, foldLocal.sourceSpan,
                            ZC_ASSERT_NONNULL(foldLocal.initializerSpan)});
    ctx.add(HirScalarLiteralExpression{valueId, function.resultType,
                                       zc::mv(function.shape.get<StaticLengthReturn>().literal),
                                       HirValueCategory::Value, function.valueSpan});
  } else {
    const auto& shape = function.shape.get<LocalReturn>();
    const identity::SemanticTypeId localType = shape.local.type;
    const ir::CompactSpan localSpan = shape.local.sourceSpan;
    const ir::CompactSpan initializerSpan = ZC_ASSERT_NONNULL(shape.local.initializerSpan);
    const identity::SemanticTypeId placeType = shape.localReference.type;
    const HirValueCategory placeCategory = shape.localReference.category;
    const ir::CompactSpan placeSpan = shape.localReference.sourceSpan;
    ctx.add(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan,
                            initializerSpan});
    if (shape.literal != zc::none) {
      ctx.add(HirScalarLiteralExpression{initializerId, localType,
                                         ZC_ASSERT_NONNULL(shape.literal).clone(),
                                         HirValueCategory::Value, initializerSpan});
    } else {
      const auto& ref = ZC_ASSERT_NONNULL(shape.parameterReference);
      ctx.add(HirParameterReferenceExpression{initializerId, ref.parameter.clone(), ref.type,
                                              ref.category, ref.sourceSpan});
    }
    ctx.add(
        HirLocalReferenceExpression{valueId, hirLocalId(1), placeType, placeCategory, placeSpan});
  }
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
}

void lowerUninitializedLocalReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const auto& shape = function.shape.get<UninitializedLocalReturn>();
  // The uninitialized binding does not emit an initializer node.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(lowerFunctionHeader(functionId, bodyId, function));
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});

  ctx.add(HirLocalBinding{localId, hirLocalId(1), shape.local.type, zc::none,
                          shape.local.sourceSpan, zc::none});
  ctx.add(HirLocalReferenceExpression{valueId, hirLocalId(1), shape.localReference.type,
                                      shape.localReference.category,
                                      shape.localReference.sourceSpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
}

void lowerSequentialLocalReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  PendingSequentialLocalReturn sequential =
      zc::mv(function.shape.get<SequentialLocalReturn>().sequentialLocalReturn);
  const size_t bindingCount = sequential.bindings.size();

  // Reserve node ids in source preorder before emitting any record, matching
  // the generic materializer's two-pass allocation: function, body, then for
  // each binding its local and initializer plus a binary binding's two operand
  // nodes and each nested operand's two leaf nodes, then return and value.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  zc::Vector<HirNodeId> localNodeIds;
  zc::Vector<HirNodeId> initializerNodeIds;
  zc::Vector<zc::Maybe<HirNodeId>> leftOperandIds;
  zc::Vector<zc::Maybe<HirNodeId>> rightOperandIds;
  zc::Vector<zc::Maybe<HirNodeId>> leftNestedLeafLeftIds;
  zc::Vector<zc::Maybe<HirNodeId>> leftNestedLeafRightIds;
  zc::Vector<zc::Maybe<HirNodeId>> rightNestedLeafLeftIds;
  zc::Vector<zc::Maybe<HirNodeId>> rightNestedLeafRightIds;
  zc::Vector<zc::Maybe<HirNodeId>> ternaryConditionIds;
  zc::Vector<zc::Maybe<HirNodeId>> ternaryThenIds;
  zc::Vector<zc::Maybe<HirNodeId>> ternaryElseIds;
  // Prefix increment bindings allocate a write and a binary node (the write's
  // value) before the local/initializer pair to preserve source preorder.
  // Postfix increment bindings allocate them after the pair (the binding reads
  // the old value first, then the write fires). The binary's left/right
  // operands reuse the leftOperandIds/rightOperandIds vectors below.
  zc::Vector<zc::Maybe<HirNodeId>> incrementWriteIds;
  zc::Vector<zc::Maybe<HirNodeId>> incrementBinaryIds;
  for (size_t index = 0; index < bindingCount; ++index) {
    const bool isPrefixIncrement =
        sequential.bindings[index].kind == SequentialInitializerKind::Increment;
    const bool isPostfixIncrement =
        sequential.bindings[index].kind == SequentialInitializerKind::PostfixIncrement;
    if (isPrefixIncrement) {
      incrementWriteIds.add(ctx.allocNode(ast::NodeId()));
      incrementBinaryIds.add(ctx.allocNode(ast::NodeId()));
    } else {
      incrementWriteIds.add(zc::none);
      incrementBinaryIds.add(zc::none);
    }
    localNodeIds.add(ctx.allocNode(sequential.bindings[index].declaratorNode));
    initializerNodeIds.add(ctx.allocNode(sequential.bindings[index].initializerNode));
    if (isPostfixIncrement) {
      incrementWriteIds[index] = ctx.allocNode(ast::NodeId());
      incrementBinaryIds[index] = ctx.allocNode(ast::NodeId());
    }
    zc::Maybe<HirNodeId> leftOperandId;
    zc::Maybe<HirNodeId> rightOperandId;
    zc::Maybe<HirNodeId> leftNestedLeafLeftId;
    zc::Maybe<HirNodeId> leftNestedLeafRightId;
    zc::Maybe<HirNodeId> rightNestedLeafLeftId;
    zc::Maybe<HirNodeId> rightNestedLeafRightId;
    if (sequential.bindings[index].kind == SequentialInitializerKind::PrimitiveBinary ||
        sequential.bindings[index].kind == SequentialInitializerKind::PrimitiveUnary ||
        sequential.bindings[index].kind == SequentialInitializerKind::Increment ||
        isPostfixIncrement) {
      leftOperandId =
          ctx.allocNode(ZC_ASSERT_NONNULL(sequential.bindings[index].leftOperand).sourceNode);
      rightOperandId =
          ctx.allocNode(ZC_ASSERT_NONNULL(sequential.bindings[index].rightOperand).sourceNode);
      ZC_IF_SOME(left, sequential.bindings[index].leftOperand) {
        if (left.kind == SequentialBinaryOperandKind::NestedBinary) {
          leftNestedLeafLeftId = ctx.allocNode(ZC_ASSERT_NONNULL(left.nestedLeft).sourceNode);
          leftNestedLeafRightId = ctx.allocNode(ZC_ASSERT_NONNULL(left.nestedRight).sourceNode);
        }
      }
      ZC_IF_SOME(right, sequential.bindings[index].rightOperand) {
        if (right.kind == SequentialBinaryOperandKind::NestedBinary) {
          rightNestedLeafLeftId = ctx.allocNode(ZC_ASSERT_NONNULL(right.nestedLeft).sourceNode);
          rightNestedLeafRightId = ctx.allocNode(ZC_ASSERT_NONNULL(right.nestedRight).sourceNode);
        }
      }
    }
    zc::Maybe<HirNodeId> ternaryConditionId;
    zc::Maybe<HirNodeId> ternaryThenId;
    zc::Maybe<HirNodeId> ternaryElseId;
    if (sequential.bindings[index].kind == SequentialInitializerKind::Ternary) {
      ternaryConditionId = ctx.allocNode(ast::NodeId());
      ternaryThenId = ctx.allocNode(ast::NodeId());
      ternaryElseId = ctx.allocNode(ast::NodeId());
    }
    leftOperandIds.add(zc::mv(leftOperandId));
    rightOperandIds.add(zc::mv(rightOperandId));
    leftNestedLeafLeftIds.add(zc::mv(leftNestedLeafLeftId));
    leftNestedLeafRightIds.add(zc::mv(leftNestedLeafRightId));
    rightNestedLeafLeftIds.add(zc::mv(rightNestedLeafLeftId));
    rightNestedLeafRightIds.add(zc::mv(rightNestedLeafRightId));
    ternaryConditionIds.add(zc::mv(ternaryConditionId));
    ternaryThenIds.add(zc::mv(ternaryThenId));
    ternaryElseIds.add(zc::mv(ternaryElseId));
  }
  // A write between the bindings and the return allocates its statement node and
  // its value node, in source order, before the return.
  zc::Vector<HirNodeId> trailingWriteIds;
  zc::Vector<HirNodeId> trailingWriteValueIds;
  for (size_t index = 0; index < sequential.localWrites.size(); ++index) {
    trailingWriteIds.add(ctx.allocNode(ast::NodeId()));
    trailingWriteValueIds.add(ctx.allocNode(ast::NodeId()));
  }
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId returnValueId = ctx.allocNode(function.returnValueNode);
  // A trailing binary return allocates its two operand nodes after the value
  // node, mirroring how a binary binding initializer allocates its operands. A
  // nested operand additionally allocates its two inner leaf nodes in the same
  // two slots the binding rail reserves, so one window serves both positions.
  zc::Maybe<HirNodeId> returnLeftOperandId;
  zc::Maybe<HirNodeId> returnRightOperandId;
  zc::Maybe<HirNodeId> returnNestedLeafLeftId;
  zc::Maybe<HirNodeId> returnNestedLeafRightId;
  ZC_IF_SOME(binary, sequential.returnBinary) {
    ZC_IF_SOME(left, binary.leftOperand) { returnLeftOperandId = ctx.allocNode(left.sourceNode); }
    ZC_IF_SOME(right, binary.rightOperand) {
      returnRightOperandId = ctx.allocNode(right.sourceNode);
    }
    // A nested operand's two inner leaf nodes come after both operand ids, in
    // one shared window in the same order as the binding operands.
    ZC_IF_SOME(left, binary.leftOperand) {
      if (left.kind == SequentialBinaryOperandKind::NestedBinary) {
        returnNestedLeafLeftId = ctx.allocNode(ZC_ASSERT_NONNULL(left.nestedLeft).sourceNode);
        returnNestedLeafRightId = ctx.allocNode(ZC_ASSERT_NONNULL(left.nestedRight).sourceNode);
      }
    }
    ZC_IF_SOME(right, binary.rightOperand) {
      if (right.kind == SequentialBinaryOperandKind::NestedBinary) {
        returnNestedLeafLeftId = ctx.allocNode(ZC_ASSERT_NONNULL(right.nestedLeft).sourceNode);
        returnNestedLeafRightId = ctx.allocNode(ZC_ASSERT_NONNULL(right.nestedRight).sourceNode);
      }
    }
  }
  zc::Maybe<HirNodeId> unsafeBlockId;
  if (function.unsafeBlockSpan != zc::none) {
    unsafeBlockId = ctx.allocNode(ast::NodeId());
    ctx.add(HirUnsafeBlockExpression{ZC_ASSERT_NONNULL(unsafeBlockId), returnValueId,
                                     function.resultType,
                                     ZC_ASSERT_NONNULL(function.unsafeBlockSpan)});
  }

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId,
                                 zc::mv(unsafeBlockId)});
  const auto appendBindingStatements = [&](size_t index, zc::Vector<HirNodeId>& statements) {
    // Prefix writes precede the binding (write first, then read the new value);
    // postfix writes follow it (read the old value first, then write).
    if (sequential.bindings[index].kind == SequentialInitializerKind::Increment) {
      ZC_IF_SOME(writeId, incrementWriteIds[index]) { statements.add(writeId); }
    }
    statements.add(localNodeIds[index]);
    if (sequential.bindings[index].kind == SequentialInitializerKind::PostfixIncrement) {
      ZC_IF_SOME(writeId, incrementWriteIds[index]) { statements.add(writeId); }
    }
  };
  zc::Vector<HirNodeId> statements;
  auto& scopedBody = sequential.scopedBody;
  zc::Vector<HirNodeId> scopeNodes;
  zc::Vector<zc::Maybe<size_t>> initializerScopes;
  if (scopedBody.scopes.empty()) {
    for (size_t index = 0; index < bindingCount; ++index) {
      appendBindingStatements(index, statements);
    }
    for (const auto id : trailingWriteIds) statements.add(id);
  } else {
    initializerScopes.resize(bindingCount);
    for (const auto& scope : scopedBody.scopes) scopeNodes.add(ctx.allocNode(scope.node));
    const auto appendStatements = [&](zc::ArrayPtr<const PendingScopedStatement> entries,
                                      zc::Vector<HirNodeId>& destination) {
      for (const auto entry : entries) {
        switch (entry.kind) {
          case SequentialStatementKind::Binding:
            appendBindingStatements(entry.index, destination);
            break;
          case SequentialStatementKind::Write:
            destination.add(trailingWriteIds[entry.index]);
            break;
          case SequentialStatementKind::Scope:
            destination.add(scopeNodes[entry.index]);
            break;
        }
      }
    };
    appendStatements(scopedBody.statements.asPtr(), statements);
    for (size_t index = 0; index < scopedBody.scopes.size(); ++index) {
      const auto& scope = scopedBody.scopes[index];
      zc::Vector<HirNodeId> nested;
      appendStatements(scope.statements.asPtr(), nested);
      ZC_IF_SOME(binding, scope.resultBinding) {
        initializerScopes[binding] = index;
        ctx.add(HirScopeExpression{scopeNodes[index], zc::mv(nested), initializerNodeIds[binding],
                                   sequential.bindings[binding].type, scope.sourceSpan});
      } else {
        ctx.add(HirScopeStatement{scopeNodes[index], zc::mv(nested), scope.sourceSpan});
      }
    }
  }
  for (size_t index = 0; index < sequential.localWrites.size(); ++index) {
    const auto& write = sequential.localWrites[index];
    const auto& targetBinding = sequential.bindings[write.targetBinding];
    const HirLocalId target = hirLocalId(static_cast<uint32_t>(write.targetBinding) + 1);
    const identity::SemanticTypeId writeType = targetBinding.type;
    switch (write.valueKind) {
      case SequentialInitializerKind::Literal: {
        ZC_IF_SOME(literal, write.literal) {
          ctx.add(HirScalarLiteralExpression{trailingWriteValueIds[index], writeType,
                                             literal.clone(), HirValueCategory::Value,
                                             targetBinding.initializerSpan});
        }
        break;
      }
      case SequentialInitializerKind::ParameterReference: {
        ZC_IF_SOME(key, write.parameter) {
          ctx.add(HirParameterReferenceExpression{trailingWriteValueIds[index], key.clone(),
                                                  writeType, HirValueCategory::Place,
                                                  targetBinding.initializerSpan});
        }
        break;
      }
      case SequentialInitializerKind::LocalReference: {
        ctx.add(HirLocalReferenceExpression{
            trailingWriteValueIds[index],
            hirLocalId(static_cast<uint32_t>(write.referencedBinding) + 1), writeType,
            HirValueCategory::Place, targetBinding.initializerSpan});
        break;
      }
      default:
        break;
    }
    ctx.add(HirLocalWriteStatement{trailingWriteIds[index], target, zc::none, writeType,
                                   trailingWriteValueIds[index], HirLocalWriteKind::Overwrite,
                                   targetBinding.patternSpan, targetBinding.initializerSpan});
  }
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, returnValueId, function.returnSpan});

  // Lowers one binary leaf (never itself a nested binary) into its destination.
  auto lowerBinaryLeaf = [&](HirNodeId leafId, const PendingSequentialBinaryLeafOperand& leaf) {
    switch (leaf.kind) {
      case SequentialBinaryOperandKind::Literal:
        ZC_IF_SOME(literal, leaf.literal) {
          ctx.add(HirScalarLiteralExpression{leafId, leaf.type, literal.clone(),
                                             HirValueCategory::Value, leaf.sourceSpan});
        }
        break;
      case SequentialBinaryOperandKind::ParameterReference:
        ZC_IF_SOME(parameter, leaf.parameter) {
          ctx.add(HirParameterReferenceExpression{leafId, parameter.clone(), leaf.type,
                                                  HirValueCategory::Place, leaf.sourceSpan});
        }
        break;
      case SequentialBinaryOperandKind::LocalReference:
        ctx.add(HirLocalReferenceExpression{
            leafId, hirLocalId(static_cast<uint32_t>(leaf.referencedLocal + 1)), leaf.type,
            HirValueCategory::Place, leaf.sourceSpan});
        break;
      case SequentialBinaryOperandKind::NestedBinary:
        break;
    }
  };
  auto lowerBinaryOperand = [&](HirNodeId operandId, const PendingSequentialBinaryOperand& operand,
                                zc::Maybe<HirNodeId> nestedLeafLeftId,
                                zc::Maybe<HirNodeId> nestedLeafRightId) {
    switch (operand.kind) {
      case SequentialBinaryOperandKind::Literal:
        ZC_IF_SOME(literal, operand.literal) {
          ctx.add(HirScalarLiteralExpression{operandId, operand.type, literal.clone(),
                                             HirValueCategory::Value, operand.sourceSpan});
        }
        break;
      case SequentialBinaryOperandKind::ParameterReference:
        ZC_IF_SOME(parameter, operand.parameter) {
          ctx.add(HirParameterReferenceExpression{operandId, parameter.clone(), operand.type,
                                                  HirValueCategory::Place, operand.sourceSpan});
        }
        break;
      case SequentialBinaryOperandKind::LocalReference:
        ctx.add(HirLocalReferenceExpression{
            operandId, hirLocalId(static_cast<uint32_t>(operand.referencedLocal + 1)), operand.type,
            HirValueCategory::Place, operand.sourceSpan});
        break;
      case SequentialBinaryOperandKind::NestedBinary: {
        HirNodeId leafLeftId;
        HirNodeId leafRightId;
        ZC_IF_SOME(id, nestedLeafLeftId) { leafLeftId = id; }
        ZC_IF_SOME(id, nestedLeafRightId) { leafRightId = id; }
        ZC_IF_SOME(leaf, operand.nestedLeft) { lowerBinaryLeaf(leafLeftId, leaf); }
        ZC_IF_SOME(leaf, operand.nestedRight) { lowerBinaryLeaf(leafRightId, leaf); }
        ZC_IF_SOME(operation, operand.nestedOperation) {
          ctx.add(HirPrimitiveBinaryExpression{operandId, leafLeftId, leafRightId, operand.type,
                                               operand.type, HirValueCategory::Value, operation,
                                               operand.sourceSpan});
        }
        break;
      }
    }
  };

  for (size_t index = 0; index < bindingCount; ++index) {
    PendingSequentialBinding& binding = sequential.bindings[index];
    const HirNodeId localNodeId = localNodeIds[index];
    const HirNodeId initializerNodeId = initializerNodeIds[index];
    switch (binding.kind) {
      case SequentialInitializerKind::Literal:
      case SequentialInitializerKind::EnumVariant:
      case SequentialInitializerKind::StaticStringLength:
      case SequentialInitializerKind::LiteralStringConcat:
      case SequentialInitializerKind::LiteralBooleanNot:
        ZC_IF_SOME(literal, binding.literal) {
          ctx.add(HirScalarLiteralExpression{initializerNodeId, binding.type, literal.clone(),
                                             HirValueCategory::Value, binding.initializerSpan});
        }
        break;
      case SequentialInitializerKind::Aggregate:
        ZC_IF_SOME(aggregate, binding.aggregate) {
          ctx.add(HirNominalAggregateExpression{initializerNodeId, aggregate.definition,
                                                aggregate.type, zc::mv(aggregate.elements),
                                                aggregate.category, aggregate.sourceSpan});
        }
        break;
      case SequentialInitializerKind::LocalReference:
        ctx.add(HirLocalReferenceExpression{
            initializerNodeId, hirLocalId(static_cast<uint32_t>(binding.referencedLocal + 1)),
            binding.type, HirValueCategory::Place, binding.initializerSpan});
        break;
      case SequentialInitializerKind::ParameterReference:
        ZC_IF_SOME(parameter, binding.parameter) {
          ctx.add(HirParameterReferenceExpression{initializerNodeId, parameter.clone(),
                                                  binding.type, HirValueCategory::Place,
                                                  binding.initializerSpan});
        }
        break;
      case SequentialInitializerKind::PrimitiveBinary: {
        HirNodeId leftOperandId;
        HirNodeId rightOperandId;
        ZC_IF_SOME(id, leftOperandIds[index]) { leftOperandId = id; }
        ZC_IF_SOME(id, rightOperandIds[index]) { rightOperandId = id; }
        ZC_IF_SOME(left, binding.leftOperand) {
          lowerBinaryOperand(leftOperandId, left, leftNestedLeafLeftIds[index],
                             leftNestedLeafRightIds[index]);
        }
        ZC_IF_SOME(right, binding.rightOperand) {
          lowerBinaryOperand(rightOperandId, right, rightNestedLeafLeftIds[index],
                             rightNestedLeafRightIds[index]);
        }
        ZC_IF_SOME(operation, binding.operation) {
          ctx.add(HirPrimitiveBinaryExpression{
              initializerNodeId, leftOperandId, rightOperandId, binding.operandType, binding.type,
              HirValueCategory::Value, operation, binding.initializerSpan});
        }
        break;
      }
      case SequentialInitializerKind::PrimitiveUnary: {
        // A unary binding is a desugared binary; the builder already arranged
        // the real and synthetic operands into left/right. Mark the operation
        // as a unary desugar so the digest subtracts the synthetic literal.
        HirNodeId leftOperandId;
        HirNodeId rightOperandId;
        ZC_IF_SOME(id, leftOperandIds[index]) { leftOperandId = id; }
        ZC_IF_SOME(id, rightOperandIds[index]) { rightOperandId = id; }
        ZC_IF_SOME(left, binding.leftOperand) {
          lowerBinaryOperand(leftOperandId, left, leftNestedLeafLeftIds[index],
                             leftNestedLeafRightIds[index]);
        }
        ZC_IF_SOME(right, binding.rightOperand) {
          lowerBinaryOperand(rightOperandId, right, rightNestedLeafLeftIds[index],
                             rightNestedLeafRightIds[index]);
        }
        ZC_IF_SOME(operation, binding.operation) {
          ctx.add(HirPrimitiveBinaryExpression{
              initializerNodeId, leftOperandId, rightOperandId, binding.operandType, binding.type,
              HirValueCategory::Value, operation, binding.initializerSpan, binding.isUnaryDesugar});
        }
        break;
      }
      case SequentialInitializerKind::PostfixIncrement:
        // A postfix increment/decrement binding desugars to a local-reference
        // initializer (reading the old value) followed by a binary write
        // (`x = x +/- 1`). The node content is identical to the prefix case;
        // only the allocation and statement order differ (handled above).
        [[fallthrough]];
      case SequentialInitializerKind::Increment: {
        // A prefix increment/decrement binding desugars to a binary write
        // (`x = x +/- 1`) followed by a local-reference initializer. The
        // write and binary nodes were allocated before the local/initializer
        // pair; the binary's operands reuse the left/right operand slots.
        HirNodeId leftOperandId;
        HirNodeId rightOperandId;
        ZC_IF_SOME(id, leftOperandIds[index]) { leftOperandId = id; }
        ZC_IF_SOME(id, rightOperandIds[index]) { rightOperandId = id; }
        ZC_IF_SOME(left, binding.leftOperand) {
          lowerBinaryOperand(leftOperandId, left, leftNestedLeafLeftIds[index],
                             leftNestedLeafRightIds[index]);
        }
        ZC_IF_SOME(right, binding.rightOperand) {
          lowerBinaryOperand(rightOperandId, right, rightNestedLeafLeftIds[index],
                             rightNestedLeafRightIds[index]);
        }
        HirNodeId binaryId;
        HirNodeId writeId;
        ZC_IF_SOME(id, incrementBinaryIds[index]) { binaryId = id; }
        ZC_IF_SOME(id, incrementWriteIds[index]) { writeId = id; }
        ZC_IF_SOME(operation, binding.operation) {
          ctx.add(HirPrimitiveBinaryExpression{
              binaryId, leftOperandId, rightOperandId, binding.operandType, binding.type,
              HirValueCategory::Value, operation, binding.initializerSpan, false, true});
        }
        ctx.add(HirLocalWriteStatement{
            writeId, hirLocalId(static_cast<uint32_t>(binding.referencedLocal + 1)), zc::none,
            binding.operandType, binaryId, HirLocalWriteKind::Overwrite, binding.initializerSpan,
            binding.initializerSpan});
        // The binding's initializer is a local reference to the incremented
        // local (the write's new value is read back through the reference).
        ctx.add(HirLocalReferenceExpression{
            initializerNodeId, hirLocalId(static_cast<uint32_t>(binding.referencedLocal + 1)),
            binding.type, HirValueCategory::Place, binding.initializerSpan});
        break;
      }
      case SequentialInitializerKind::Cast:
        // An integer `as` cast. A scalar-literal inner folds to its constant;
        // an identifier inner is an identity conversion that copies the
        // parameter or earlier binding verbatim and pools no expression record.
        ZC_IF_SOME(literal, binding.literal) {
          ctx.add(HirScalarLiteralExpression{initializerNodeId, binding.type, literal.clone(),
                                             HirValueCategory::Value, binding.initializerSpan});
        } else if (binding.castInnerIsLocal) {
          ctx.add(HirLocalReferenceExpression{
              initializerNodeId, hirLocalId(static_cast<uint32_t>(binding.referencedLocal + 1)),
              binding.type, HirValueCategory::Place, binding.initializerSpan});
        } else {
          ZC_IF_SOME(parameter, binding.parameter) {
            ctx.add(HirParameterReferenceExpression{initializerNodeId, parameter.clone(),
                                                    binding.type, HirValueCategory::Place,
                                                    binding.initializerSpan});
          }
        }
        break;
      case SequentialInitializerKind::Ternary: {
        // A ternary conditional expression. The condition is a bool parameter
        // or local reference; both branches are scalar literals. The
        // initializer node is the HirConditionalExpression that selects the
        // branch value.
        HirNodeId conditionId;
        HirNodeId thenId;
        HirNodeId elseId;
        ZC_IF_SOME(id, ternaryConditionIds[index]) { conditionId = id; }
        ZC_IF_SOME(id, ternaryThenIds[index]) { thenId = id; }
        ZC_IF_SOME(id, ternaryElseIds[index]) { elseId = id; }
        if (binding.ternaryConditionIsLiteral) {
          ZC_IF_SOME(literal, binding.ternaryConditionLiteral) {
            ctx.add(HirScalarLiteralExpression{conditionId, binding.ternaryConditionType,
                                               literal.clone(), HirValueCategory::Value,
                                               ZC_ASSERT_NONNULL(binding.ternaryConditionSpan)});
          }
        } else if (binding.ternaryConditionIsLocal) {
          ctx.add(HirLocalReferenceExpression{
              conditionId, hirLocalId(static_cast<uint32_t>(binding.ternaryConditionLocal + 1)),
              binding.ternaryConditionType, HirValueCategory::Place,
              ZC_ASSERT_NONNULL(binding.ternaryConditionSpan)});
        } else {
          ZC_IF_SOME(parameter, binding.ternaryConditionParameter) {
            ctx.add(HirParameterReferenceExpression{
                conditionId, parameter.clone(), binding.ternaryConditionType,
                HirValueCategory::Place, ZC_ASSERT_NONNULL(binding.ternaryConditionSpan)});
          }
        }
        ZC_IF_SOME(literal, binding.ternaryThenLiteral) {
          ctx.add(HirScalarLiteralExpression{thenId, binding.type, literal.clone(),
                                             HirValueCategory::Value,
                                             ZC_ASSERT_NONNULL(binding.ternaryThenSpan)});
        }
        ZC_IF_SOME(literal, binding.ternaryElseLiteral) {
          ctx.add(HirScalarLiteralExpression{elseId, binding.type, literal.clone(),
                                             HirValueCategory::Value,
                                             ZC_ASSERT_NONNULL(binding.ternaryElseSpan)});
        }
        ctx.add(HirConditionalExpression{initializerNodeId, conditionId, thenId, elseId,
                                         binding.type, HirValueCategory::Value,
                                         binding.initializerSpan});
        break;
      }
      case SequentialInitializerKind::EnumVariantConstruction:
        // A construction binding is dead-erased before lowering; the builder
        // filters it out of the sequential shape. The case is listed for
        // switch exhaustiveness only.
        break;
      case SequentialInitializerKind::DirectCall:
        // A zero-argument direct-call initializer (`let x = callee();`). The
        // call is the binding's initializer node, so the statement it
        // contributes is exactly the local node emitted after this switch.
        ZC_IF_SOME(call, binding.call) {
          ctx.add(HirDirectCallExpression{
              initializerNodeId, call.callee, call.calleeType, call.resultType,
              zc::mv(call.arguments), zc::Maybe<checker::checked::CanonicalSubstitutionId>(),
              zc::Maybe<checker::checked::WitnessArgumentsId>(), call.sourceSpan});
        }
        break;
    }
    const auto scope = initializerScopes.empty() ? zc::none : initializerScopes[index];
    const auto scopeInitializer =
        scope != zc::none ? scopeNodes[ZC_ASSERT_NONNULL(scope)] : initializerNodeId;
    const auto span = scope != zc::none ? scopedBody.scopes[ZC_ASSERT_NONNULL(scope)].sourceSpan
                                        : binding.initializerSpan;
    ctx.add(HirLocalBinding{localNodeId, hirLocalId(static_cast<uint32_t>(index + 1)), binding.type,
                            scopeInitializer, binding.patternSpan, span});
  }

  if (sequential.returnBinary != zc::none) {
    const auto& binary = ZC_ASSERT_NONNULL(sequential.returnBinary);
    HirNodeId leftOperandId;
    HirNodeId rightOperandId;
    HirNodeId nestedLeafLeftId;
    HirNodeId nestedLeafRightId;
    ZC_IF_SOME(id, returnLeftOperandId) { leftOperandId = id; }
    ZC_IF_SOME(id, returnRightOperandId) { rightOperandId = id; }
    ZC_IF_SOME(id, returnNestedLeafLeftId) { nestedLeafLeftId = id; }
    ZC_IF_SOME(id, returnNestedLeafRightId) { nestedLeafRightId = id; }
    auto emitLeaf = [&](HirNodeId nodeId, const PendingSequentialBinaryLeafOperand& leaf) {
      switch (leaf.kind) {
        case SequentialBinaryOperandKind::Literal:
          ZC_IF_SOME(literal, leaf.literal) {
            ctx.add(HirScalarLiteralExpression{nodeId, leaf.type, literal.clone(),
                                               HirValueCategory::Value, leaf.sourceSpan});
          }
          break;
        case SequentialBinaryOperandKind::ParameterReference:
          ZC_IF_SOME(parameter, leaf.parameter) {
            ctx.add(HirParameterReferenceExpression{nodeId, parameter.clone(), leaf.type,
                                                    HirValueCategory::Place, leaf.sourceSpan});
          }
          break;
        case SequentialBinaryOperandKind::LocalReference:
          ctx.add(HirLocalReferenceExpression{
              nodeId, hirLocalId(static_cast<uint32_t>(leaf.referencedLocal + 1)), leaf.type,
              HirValueCategory::Place, leaf.sourceSpan});
          break;
        case SequentialBinaryOperandKind::NestedBinary:
          break;
      }
    };
    auto emitOperand = [&](HirNodeId operandId, const PendingSequentialBinaryOperand& operand) {
      switch (operand.kind) {
        case SequentialBinaryOperandKind::Literal:
          ZC_IF_SOME(literal, operand.literal) {
            ctx.add(HirScalarLiteralExpression{operandId, operand.type, literal.clone(),
                                               HirValueCategory::Value, operand.sourceSpan});
          }
          break;
        case SequentialBinaryOperandKind::ParameterReference:
          ZC_IF_SOME(parameter, operand.parameter) {
            ctx.add(HirParameterReferenceExpression{operandId, parameter.clone(), operand.type,
                                                    HirValueCategory::Place, operand.sourceSpan});
          }
          break;
        case SequentialBinaryOperandKind::LocalReference:
          ctx.add(HirLocalReferenceExpression{
              operandId, hirLocalId(static_cast<uint32_t>(operand.referencedLocal + 1)),
              operand.type, HirValueCategory::Place, operand.sourceSpan});
          break;
        case SequentialBinaryOperandKind::NestedBinary:
          // The nested operand owns its own HirPrimitiveBinaryExpression at
          // operandId over the two inner leaf nodes, mirroring the binding rail.
          ZC_IF_SOME(leaf, operand.nestedLeft) { emitLeaf(nestedLeafLeftId, leaf); }
          ZC_IF_SOME(leaf, operand.nestedRight) { emitLeaf(nestedLeafRightId, leaf); }
          ZC_IF_SOME(operation, operand.nestedOperation) {
            ctx.add(HirPrimitiveBinaryExpression{
                operandId, nestedLeafLeftId, nestedLeafRightId, operand.type, operand.type,
                HirValueCategory::Value, operation, operand.sourceSpan});
          }
          break;
      }
    };
    ZC_IF_SOME(left, binary.leftOperand) { emitOperand(leftOperandId, left); }
    ZC_IF_SOME(right, binary.rightOperand) { emitOperand(rightOperandId, right); }
    ZC_IF_SOME(operation, binary.operation) {
      ctx.add(HirPrimitiveBinaryExpression{returnValueId, leftOperandId, rightOperandId,
                                           binary.operandType, binary.type, HirValueCategory::Value,
                                           operation, sequential.returnValueSpan});
    }
    return;
  }
  ZC_IF_SOME(literal, sequential.returnLiteral) {
    ctx.add(HirScalarLiteralExpression{returnValueId, sequential.type, literal.clone(),
                                       HirValueCategory::Value, sequential.returnValueSpan});
  }
  ZC_IF_SOME(parameter, sequential.returnParameter) {
    ctx.add(HirParameterReferenceExpression{returnValueId, parameter.clone(), sequential.type,
                                            HirValueCategory::Place, sequential.returnValueSpan});
  }
  if (sequential.returnParameter == zc::none && sequential.returnLiteral == zc::none) {
    ctx.add(HirLocalReferenceExpression{
        returnValueId, hirLocalId(static_cast<uint32_t>(sequential.returnLocal + 1)),
        sequential.type, HirValueCategory::Place, sequential.returnValueSpan});
  }
}

void lowerReceiverFieldReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  // Both ReceiverFieldReturn and ByValueParameterFieldReturn carry the
  // parameterFieldProjection field.
  const HirParameterFieldProjectionExpression* projectionPtr;
  if (function.shape.is<ReceiverFieldReturn>()) {
    projectionPtr = &function.shape.get<ReceiverFieldReturn>().parameterFieldProjection;
  } else {
    projectionPtr = &function.shape.get<ByValueParameterFieldReturn>().parameterFieldProjection;
  }
  const auto& projection = *projectionPtr;
  const identity::SemanticTypeId receiverType = projection.receiverType;
  const identity::DefId field = projection.field;
  const identity::SemanticTypeId resultType = projection.type;
  const HirValueCategory category = projection.category;

  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(lowerFunctionHeader(functionId, bodyId, function));
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirParameterFieldProjectionExpression{valueId, projection.parameter.clone(), receiverType,
                                                field, resultType, category,
                                                projection.sourceSpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
}

void lowerReceiverFieldWriteReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const auto& shape = function.shape.get<ReceiverFieldWriteReturn>();
  const auto& projection = shape.parameterFieldProjection;
  const auto& write = shape.parameterFieldWrite;
  const identity::SemanticTypeId receiverType = projection.receiverType;
  const identity::DefId field = projection.field;
  const identity::SemanticTypeId resultType = projection.type;
  const auto& literal = shape.parameterFieldWriteLiteral;

  // Source preorder: function, body, write statement, write value literal,
  // return, returned parameter field projection. The block lists the write
  // before the return; the write names the literal node as its value.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId writeId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeValueId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(lowerFunctionHeader(functionId, bodyId, function));
  zc::Vector<HirNodeId> statements;
  statements.add(writeId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirParameterFieldWriteStatement{writeId, write.parameter.clone(), receiverType, field,
                                          resultType, writeValueId, write.sourceSpan,
                                          write.valueSpan});
  ctx.add(HirScalarLiteralExpression{writeValueId, resultType, literal.clone(),
                                     HirValueCategory::Value, write.valueSpan});
  ctx.add(HirParameterFieldProjectionExpression{valueId, projection.parameter.clone(), receiverType,
                                                field, resultType, HirValueCategory::Place,
                                                projection.sourceSpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
}

void lowerRawPointerWriteReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const auto& shape = function.shape.get<RawPointerWriteReturn>();
  const auto& write = shape.rawDereferenceWrite;
  const auto& source = shape.rawDereferenceSource;
  const auto& literal = shape.rawDereferenceWriteLiteral;
  const identity::SemanticTypeId pointeeType = write.type;

  // Source preorder: function, body, write statement, write value literal,
  // return, parameter reference, write unsafe block, return unsafe block.
  // The block lists the write before the return; each unsafe block is a
  // trailing allocation wrapping its inner node (the write statement and
  // the parameter reference respectively).
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId writeId = ctx.allocNode(ast::NodeId());
  const HirNodeId writeValueId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);
  const HirNodeId writeUnsafeId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnUnsafeId = ctx.allocNode(ast::NodeId());

  auto declaration = HirFunctionDeclaration{functionId,
                                            function.definition,
                                            function.resultType,
                                            zc::mv(function.parameters),
                                            zc::none,
                                            function.visibility.clone(),
                                            function.linkage,
                                            function.declarationSpan,
                                            bodyId,
                                            returnUnsafeId};
  declaration.writeUnsafeBlock = writeUnsafeId;
  ctx.add(zc::mv(declaration));
  zc::Vector<HirNodeId> statements;
  statements.add(writeId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirRawPointerWriteStatement{writeId, write.parameter.clone(), write.pointerType,
                                      pointeeType, writeValueId, write.sourceSpan,
                                      write.valueSpan});
  ctx.add(HirScalarLiteralExpression{writeValueId, pointeeType, literal.clone(),
                                     HirValueCategory::Value, write.valueSpan});
  ctx.add(HirParameterReferenceExpression{valueId, source.parameter.clone(), source.type,
                                          source.category, source.sourceSpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(
      HirUnsafeBlockExpression{writeUnsafeId, writeId, pointeeType, shape.writeUnsafeBlockSpan});
  ctx.add(HirUnsafeBlockExpression{returnUnsafeId, valueId, function.resultType,
                                   ZC_ASSERT_NONNULL(function.unsafeBlockSpan)});
}

}  // namespace detail
}  // namespace zomlang::compiler::hir
