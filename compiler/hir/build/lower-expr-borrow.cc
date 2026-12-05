// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/lower-expr-borrow.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir {
namespace detail {
namespace {

/// \brief Allocates the trailing unsafe-block destination (when the return is
/// wrapped in one admitted unsafe block) and appends its record wrapping the
/// inner return value. Returns the unsafe node id, or none.
zc::Maybe<HirNodeId> lowerTrailingUnsafeBlock(PendingFunctionDeclaration& function,
                                              HirNodeId valueId, HirFnCtx& ctx) {
  if (function.unsafeBlockSpan == zc::none) { return zc::none; }
  const HirNodeId unsafeId = ctx.allocNode(ast::NodeId());
  ctx.add(HirUnsafeBlockExpression{unsafeId, valueId, function.resultType,
                                   ZC_ASSERT_NONNULL(function.unsafeBlockSpan)});
  return unsafeId;
}

}  // namespace

void lowerParameterReborrowReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  HirParameterReborrowExpression reborrow =
      zc::mv(function.shape.get<ParameterReborrowReturn>().parameterReborrow);
  // The pending record carries a default local id for an alias source; the
  // materializer maps it to the sole user local ordinal.
  zc::Maybe<HirLocalId> sourceAlias;
  if (reborrow.sourceAlias != zc::none) { sourceAlias = hirLocalId(1); }

  // Fixed source-preorder stride matching the generic materializer:
  // function F, body F+1, return F+2, reborrow value F+3, and a trailing
  // unsafe block F+4 when the return is wrapped in `unsafe { ... }`.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);
  zc::Maybe<HirNodeId> unsafeBlockId = lowerTrailingUnsafeBlock(function, valueId, ctx);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId,
                                 zc::mv(unsafeBlockId)});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(HirParameterReborrowExpression{valueId, zc::mv(reborrow.parameter), zc::mv(sourceAlias),
                                         reborrow.sourceType, reborrow.type, reborrow.mutability,
                                         reborrow.sourceSpan});
}

void lowerUnsafeScalarReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  checker::checked::CanonicalConstValue literal =
      zc::mv(function.shape.get<UnsafeScalarReturn>().literal);

  // Fixed source-preorder stride matching the generic materializer:
  // function F, body F+1, return F+2, scalar value F+3, trailing unsafe block
  // F+4 whose body is the scalar value.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);
  zc::Maybe<HirNodeId> unsafeBlockId = lowerTrailingUnsafeBlock(function, valueId, ctx);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId,
                                 zc::mv(unsafeBlockId)});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(HirScalarLiteralExpression{valueId, function.resultType, zc::mv(literal),
                                     HirValueCategory::Value, function.valueSpan});
}

void lowerRawDereferenceReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  HirParameterReferenceExpression source =
      zc::mv(function.shape.get<RawDereferenceReturn>().rawDereferenceSource);

  // Fixed source-preorder stride matching the generic materializer:
  // function F, body F+1, return F+2, parameter-reference value F+3, trailing
  // unsafe block F+4 whose body is the parameter reference.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);
  zc::Maybe<HirNodeId> unsafeBlockId = lowerTrailingUnsafeBlock(function, valueId, ctx);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId,
                                 zc::mv(unsafeBlockId)});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(HirParameterReferenceExpression{valueId, zc::mv(source.parameter), source.type,
                                          source.category, source.sourceSpan});
}

void lowerLocalAliasReborrowReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<LocalAliasReborrowReturn>();
  const identity::SemanticTypeId localType = shape.local.type;
  const ir::CompactSpan localSpan = shape.local.sourceSpan;
  const ir::CompactSpan initializerSpan = ZC_ASSERT_NONNULL(shape.local.initializerSpan);
  HirParameterReferenceExpression initializer = zc::mv(shape.parameterReference);
  HirParameterReborrowExpression reborrow = zc::mv(shape.parameterReborrow);
  // The local-alias reborrow always carries the sole user local; the pending
  // default id maps to local ordinal 1.
  zc::Maybe<HirLocalId> sourceAlias;
  if (reborrow.sourceAlias != zc::none) { sourceAlias = hirLocalId(1); }

  // Fixed source-preorder stride matching the generic materializer:
  // function F, body F+1, local F+2, parameter-reference initializer F+3,
  // return F+4, reborrow value F+5, and a trailing unsafe block F+6 when
  // wrapped. The block lists [local, return].
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);
  zc::Maybe<HirNodeId> unsafeBlockId = lowerTrailingUnsafeBlock(function, valueId, ctx);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId,
                                 zc::mv(unsafeBlockId)});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan,
                          initializerSpan});
  ctx.add(HirParameterReferenceExpression{initializerId, zc::mv(initializer.parameter),
                                          initializer.type, initializer.category,
                                          initializer.sourceSpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(HirParameterReborrowExpression{valueId, zc::mv(reborrow.parameter), zc::mv(sourceAlias),
                                         reborrow.sourceType, reborrow.type, reborrow.mutability,
                                         reborrow.sourceSpan});
}

void lowerLocalBorrowReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<LocalBorrowReturn>();
  const identity::SemanticTypeId localType = shape.local.type;
  const ir::CompactSpan localSpan = shape.local.sourceSpan;
  const ir::CompactSpan initializerSpan = ZC_ASSERT_NONNULL(shape.local.initializerSpan);
  HirLocalBorrowExpression borrow = zc::mv(shape.localBorrow);

  // Fixed source-preorder stride matching the generic materializer:
  // function F, body F+1, local F+2, initializer F+3, return F+4, local-borrow
  // value F+5, and a trailing unsafe block F+6 when wrapped. The initializer is
  // a scalar literal or a parameter reference; the block lists [local, return].
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);
  zc::Maybe<HirNodeId> unsafeBlockId = lowerTrailingUnsafeBlock(function, valueId, ctx);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId,
                                 zc::mv(unsafeBlockId)});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan,
                          initializerSpan});
  if (shape.literal != zc::none) {
    ctx.add(HirScalarLiteralExpression{initializerId, localType,
                                       zc::mv(ZC_ASSERT_NONNULL(shape.literal)),
                                       HirValueCategory::Value, initializerSpan});
  } else {
    HirParameterReferenceExpression initializer =
        zc::mv(ZC_ASSERT_NONNULL(shape.parameterReference));
    ctx.add(HirParameterReferenceExpression{initializerId, zc::mv(initializer.parameter),
                                            initializer.type, initializer.category,
                                            initializer.sourceSpan});
  }
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(HirLocalBorrowExpression{valueId, hirLocalId(1), borrow.sourceType, borrow.type,
                                   borrow.mutability, borrow.sourceSpan});
}

}  // namespace detail
}  // namespace zomlang::compiler::hir
