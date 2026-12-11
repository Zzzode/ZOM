// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/lower-task-body.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir {
namespace detail {

void lowerTaskJoinInitializerFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<TaskJoinInitializerReturn>();
  HirTaskJoinExpression join = zc::mv(shape.join);
  HirLocalBinding local = zc::mv(shape.local);
  HirLocalReferenceExpression localReference = zc::mv(shape.localReference);
  HirParameterReferenceExpression handle = zc::mv(shape.handle);

  // Fixed source-preorder stride: function F, block F+1, local F+2, join
  // initializer F+3, handle parameter reference F+4, return F+5, returned local
  // reference F+6.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId joinId = ctx.allocNode(ast::NodeId());
  const HirNodeId handleId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::mv(function.receiver),
                                 function.visibility.clone(), function.linkage,
                                 function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirLocalBinding{localId, local.local, local.type, joinId, local.sourceSpan,
                          ZC_ASSERT_NONNULL(local.initializerSpan)});
  ctx.add(HirParameterReferenceExpression{handleId, handle.parameter.clone(), handle.type,
                                          handle.category, handle.sourceSpan});
  ctx.add(HirTaskJoinExpression{joinId, join.callee, handleId, join.resultType, join.sourceSpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(HirLocalReferenceExpression{valueId, localReference.local, localReference.type,
                                      localReference.category, localReference.sourceSpan});
}

void lowerTaskSpawnInitializerFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<TaskSpawnInitializerReturn>();
  HirTaskSpawnExpression spawn = zc::mv(shape.spawn);
  HirLocalBinding local = zc::mv(shape.local);
  ZC_REQUIRE(shape.returnedLiteral != zc::none);
  HirScalarLiteralExpression returnedLiteral = zc::mv(ZC_ASSERT_NONNULL(shape.returnedLiteral));
  const bool isOwnerLocalForm = shape.ownerLocalArgument != zc::none;

  // Seven-node stride (literal or parameter argument): function F, block F+1,
  // task local F+2, spawn F+3, argument F+4, return F+5, returned literal F+6.
  // The owner-local form prepends a seed local plus its literal initializer,
  // giving a nine-node stride: function F, block F+1, seed local F+2, seed
  // literal F+3, task local F+4, spawn F+5, argument local reference F+6,
  // return F+7, returned literal F+8.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);

  HirNodeId seedLocalId;
  HirNodeId seedLiteralId;
  if (isOwnerLocalForm) {
    seedLocalId = ctx.allocNode(ast::NodeId());
    seedLiteralId = ctx.allocNode(ast::NodeId());
  }
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId spawnId = ctx.allocNode(ast::NodeId());
  const HirNodeId argumentId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::mv(function.receiver),
                                 function.visibility.clone(), function.linkage,
                                 function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  if (isOwnerLocalForm) {
    const auto& seedLocal = ZC_ASSERT_NONNULL(shape.ownerLocalSeed);
    const auto& seedLiteral = ZC_ASSERT_NONNULL(shape.ownerLocalSeedLiteral);
    statements.add(seedLocalId);
    ctx.add(HirLocalBinding{seedLocalId, seedLocal.local, seedLocal.type, seedLiteralId,
                            seedLocal.sourceSpan, ZC_ASSERT_NONNULL(seedLocal.initializerSpan)});
    ctx.add(HirScalarLiteralExpression{seedLiteralId, seedLiteral.type, seedLiteral.value.clone(),
                                       seedLiteral.category, seedLiteral.sourceSpan});
  }
  statements.add(localId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirLocalBinding{localId, local.local, local.type, spawnId, local.sourceSpan,
                          ZC_ASSERT_NONNULL(local.initializerSpan)});
  if (isOwnerLocalForm) {
    const auto& argument = ZC_ASSERT_NONNULL(shape.ownerLocalArgument);
    ctx.add(HirLocalReferenceExpression{argumentId, argument.local, argument.type,
                                        argument.category, argument.sourceSpan});
  } else if (shape.parameterArgument != zc::none) {
    const auto& argument = ZC_ASSERT_NONNULL(shape.parameterArgument);
    ctx.add(HirParameterReferenceExpression{argumentId, argument.parameter.clone(), argument.type,
                                            argument.category, argument.sourceSpan});
  } else {
    const auto& argument = ZC_ASSERT_NONNULL(shape.literalArgument);
    ctx.add(HirScalarLiteralExpression{argumentId, argument.type, argument.value.clone(),
                                       argument.category, argument.sourceSpan});
  }
  ctx.add(HirTaskSpawnExpression{spawnId, spawn.callee, spawn.entryCallee, argumentId,
                                 spawn.resultType, spawn.sourceSpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});
  ctx.add(HirScalarLiteralExpression{valueId, returnedLiteral.type, returnedLiteral.value.clone(),
                                     returnedLiteral.category, returnedLiteral.sourceSpan});
}

void lowerCombinedTaskSpawnJoinFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<TaskSpawnInitializerReturn>();
  ZC_REQUIRE(shape.joinPart != zc::none);
  auto& joinPart = ZC_ASSERT_NONNULL(shape.joinPart);
  HirTaskSpawnExpression spawn = zc::mv(shape.spawn);
  HirLocalBinding handleLocal = zc::mv(shape.local);
  zc::Maybe<HirLocalBinding> seedLocal = zc::mv(shape.ownerLocalSeed);
  zc::Maybe<HirScalarLiteralExpression> seedLiteral = zc::mv(shape.ownerLocalSeedLiteral);
  zc::Maybe<HirScalarLiteralExpression> literalArgument = zc::mv(shape.literalArgument);
  zc::Maybe<HirParameterReferenceExpression> parameterArgument = zc::mv(shape.parameterArgument);
  zc::Maybe<HirLocalReferenceExpression> ownerLocalArgument = zc::mv(shape.ownerLocalArgument);
  HirTaskJoinExpression join = zc::mv(joinPart.join);
  HirLocalBinding answerLocal = zc::mv(joinPart.answerLocal);
  HirLocalReferenceExpression joinHandle = zc::mv(joinPart.joinHandle);
  HirLocalReferenceExpression answerReference = zc::mv(joinPart.answerReference);
  ZC_REQUIRE(literalArgument != zc::none || parameterArgument != zc::none ||
             ownerLocalArgument != zc::none);

  // Node order: function F, block F+1, then the owner-local seed (local and
  // literal), the handle local, the spawn, the spawn argument, the answer
  // local, the join, the join handle, the return, and the answer reference.
  // The seed pair is present only for the owner-local argument form, so that
  // form occupies a twelve-node stride and every other form ten.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId blockId = ctx.allocNode(function.bodyNode);
  zc::Maybe<HirNodeId> seedLocalId;
  zc::Maybe<HirNodeId> seedLiteralId;
  if (seedLocal != zc::none) {
    seedLocalId = ctx.allocNode(ast::NodeId());
    seedLiteralId = ctx.allocNode(ast::NodeId());
  }
  const HirNodeId handleLocalId = ctx.allocNode(ast::NodeId());
  const HirNodeId spawnId = ctx.allocNode(ast::NodeId());
  const HirNodeId spawnArgumentId = ctx.allocNode(ast::NodeId());
  const HirNodeId answerLocalId = ctx.allocNode(ast::NodeId());
  const HirNodeId joinId = ctx.allocNode(ast::NodeId());
  const HirNodeId joinHandleId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId answerReferenceId = ctx.allocNode(function.returnValueNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::mv(function.receiver),
                                 function.visibility.clone(), function.linkage,
                                 function.declarationSpan, blockId, zc::none});
  zc::Vector<HirNodeId> statements;
  if (seedLocalId != zc::none) { statements.add(ZC_ASSERT_NONNULL(seedLocalId)); }
  statements.add(handleLocalId);
  statements.add(answerLocalId);
  statements.add(returnId);
  ctx.add(HirBlockStatement{blockId, zc::mv(statements), function.bodySpan});

  // Local 1 for the owner-local form: the seed, initialized from its literal.
  if (seedLocalId != zc::none) {
    const auto& seed = ZC_ASSERT_NONNULL(seedLocal);
    const auto& seedValue = ZC_ASSERT_NONNULL(seedLiteral);
    ctx.add(HirLocalBinding{ZC_ASSERT_NONNULL(seedLocalId), seed.local, seed.type,
                            ZC_ASSERT_NONNULL(seedLiteralId), seed.sourceSpan,
                            ZC_ASSERT_NONNULL(seed.initializerSpan)});
    ctx.add(HirScalarLiteralExpression{ZC_ASSERT_NONNULL(seedLiteralId), seedValue.type,
                                       seedValue.value.clone(), seedValue.category,
                                       seedValue.sourceSpan});
  }

  // The task handle, initialized by the spawn terminator.
  ctx.add(HirLocalBinding{handleLocalId, handleLocal.local, handleLocal.type, spawnId,
                          handleLocal.sourceSpan, ZC_ASSERT_NONNULL(handleLocal.initializerSpan)});
  if (ownerLocalArgument != zc::none) {
    const auto& argument = ZC_ASSERT_NONNULL(ownerLocalArgument);
    ctx.add(HirLocalReferenceExpression{spawnArgumentId, argument.local, argument.type,
                                        argument.category, argument.sourceSpan});
  } else if (parameterArgument != zc::none) {
    const auto& argument = ZC_ASSERT_NONNULL(parameterArgument);
    ctx.add(HirParameterReferenceExpression{spawnArgumentId, argument.parameter.clone(),
                                            argument.type, argument.category, argument.sourceSpan});
  } else {
    const auto& argument = ZC_ASSERT_NONNULL(literalArgument);
    ctx.add(HirScalarLiteralExpression{spawnArgumentId, argument.type, argument.value.clone(),
                                       argument.category, argument.sourceSpan});
  }
  ctx.add(HirTaskSpawnExpression{spawnId, spawn.callee, spawn.entryCallee, spawnArgumentId,
                                 spawn.resultType, spawn.sourceSpan});

  // The join answer, initialized by the join terminator.
  ctx.add(HirLocalBinding{answerLocalId, answerLocal.local, answerLocal.type, joinId,
                          answerLocal.sourceSpan, ZC_ASSERT_NONNULL(answerLocal.initializerSpan)});
  ctx.add(HirLocalReferenceExpression{joinHandleId, joinHandle.local, joinHandle.type,
                                      joinHandle.category, joinHandle.sourceSpan});
  ctx.add(
      HirTaskJoinExpression{joinId, join.callee, joinHandleId, join.resultType, join.sourceSpan});

  // The trailing return reads the answer local.
  ctx.add(
      HirReturnStatement{returnId, function.resultType, answerReferenceId, function.returnSpan});
  ctx.add(HirLocalReferenceExpression{answerReferenceId, answerReference.local,
                                      answerReference.type, answerReference.category,
                                      answerReference.sourceSpan});
}

}  // namespace detail
}  // namespace zomlang::compiler::hir
