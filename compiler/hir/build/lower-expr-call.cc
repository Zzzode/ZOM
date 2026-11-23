// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/lower-expr-call.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir {
namespace detail {

void lowerDirectCallReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  // Three variants route here: DirectCallReturn, ErrorPropagateCallReturn, and
  // ErrorUnwrapCallReturn. All carry a call; only the unwrap variant carries
  // the tag/bool types and the returnsErrorUnwrapCall flag.
  HirDirectCallExpression call = [&]() {
    if (function.shape.is<ErrorUnwrapCallReturn>()) {
      return zc::mv(function.shape.get<ErrorUnwrapCallReturn>().call);
    } else if (function.shape.is<DirectCallReturn>()) {
      return zc::mv(function.shape.get<DirectCallReturn>().call);
    }
    return zc::mv(function.shape.get<ErrorPropagateCallReturn>().call);
  }();
  bool returnsErrorUnwrapCall = false;
  zc::Maybe<identity::SemanticTypeId> errorUnwrapTagType;
  zc::Maybe<identity::SemanticTypeId> errorUnwrapBoolType;
  if (function.shape.is<ErrorUnwrapCallReturn>()) {
    auto& v = function.shape.get<ErrorUnwrapCallReturn>();
    returnsErrorUnwrapCall = true;
    errorUnwrapTagType = zc::mv(v.errorUnwrapTagType);
    errorUnwrapBoolType = zc::mv(v.errorUnwrapBoolType);
  }

  // Fixed source-preorder stride matching the generic materializer:
  // function F, body F+1, return F+2, call F+3. The call node is the return
  // value destination.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{
      functionId, function.definition, function.resultType, zc::mv(function.parameters),
      zc::mv(function.receiver), function.visibility.clone(), function.linkage,
      function.declarationSpan.clone(), bodyId, zc::none, returnsErrorUnwrapCall,
      zc::mv(errorUnwrapTagType), zc::mv(errorUnwrapBoolType)});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addDirectCall(HirDirectCallExpression{callId, call.callee, call.calleeType, call.resultType,
                                            zc::mv(call.arguments), call.substitution,
                                            call.witnesses, call.sourceSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
}

void lowerClosureValueCallReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<ClosureValueCallReturn>();
  zc::Vector<ClosureValueCallReturn::CapturedLocal> capturedLocals = zc::mv(shape.capturedLocals);
  const size_t capturedCount = capturedLocals.size();
  HirLocalBinding originBinding = zc::mv(shape.originBinding);
  HirClosureAddressExpression closureAddress = zc::mv(shape.closureAddress);
  zc::Vector<ClosureValueCallReturn::AliasLocal> aliases = zc::mv(shape.aliases);
  HirLocalReferenceExpression functionReference = zc::mv(shape.functionReference);
  HirIndirectCallExpression call = zc::mv(shape.call);

  // Fixed source-preorder stride: function F, body F+1, then per captured
  // local one binding and one scalar-literal initializer (2N nodes), then per
  // pointer slot one binding and one initializer node (origin address or copy
  // reference), then return, the indirect call's pointer local reference, and
  // the indirect call. All body nodes except function, body, return, and the
  // call itself are synthetic: the dedicated verifier branch anchors them to
  // the source shape directly.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  struct AllocatedCaptured {
    HirNodeId bindingId;
    HirNodeId initializerId;
  };
  zc::Vector<AllocatedCaptured> allocatedCaptured;
  for (size_t index = 0; index < capturedCount; ++index) {
    allocatedCaptured.add(
        AllocatedCaptured{ctx.allocNode(ast::NodeId()), ctx.allocNode(ast::NodeId())});
  }
  const HirNodeId originBindingId = ctx.allocNode(ast::NodeId());
  const HirNodeId originInitializerId = ctx.allocNode(ast::NodeId());
  zc::Vector<HirNodeId> aliasBindingIds;
  zc::Vector<HirNodeId> aliasInitializerIds;
  for (size_t index = 0; index < aliases.size(); ++index) {
    aliasBindingIds.add(ctx.allocNode(ast::NodeId()));
    aliasInitializerIds.add(ctx.allocNode(ast::NodeId()));
  }
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId functionReferenceId = ctx.allocNode(ast::NodeId());
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  for (const auto& allocated : allocatedCaptured) { statements.add(allocated.bindingId); }
  statements.add(originBindingId);
  for (const auto bindingId : aliasBindingIds) { statements.add(bindingId); }
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});

  // Leading captured locals (slots 1..N), each initialized from a scalar
  // literal and passed by value as an indirect-call environment argument.
  for (size_t index = 0; index < capturedCount; ++index) {
    const auto& captured = capturedLocals[index];
    ctx.addLocal(HirLocalBinding{allocatedCaptured[index].bindingId, hirLocalId(index + 1),
                                 captured.binding.type, allocatedCaptured[index].initializerId,
                                 captured.binding.sourceSpan.clone(),
                                 ZC_ASSERT_NONNULL(captured.binding.initializerSpan).clone()});
    ctx.addExpression(HirScalarLiteralExpression{
        allocatedCaptured[index].initializerId, captured.binding.type, captured.literal.clone(),
        HirValueCategory::Value, ZC_ASSERT_NONNULL(captured.binding.initializerSpan).clone()});
  }
  // Origin pointer slot (local N+1) is initialized from the closure address.
  ctx.addLocal(HirLocalBinding{originBindingId, hirLocalId(capturedCount + 1),
                               closureAddress.functionType, originInitializerId,
                               originBinding.sourceSpan.clone(),
                               ZC_ASSERT_NONNULL(originBinding.initializerSpan).clone()});
  ctx.addClosureAddress(HirClosureAddressExpression{originInitializerId, closureAddress.closure,
                                                    closureAddress.functionType,
                                                    closureAddress.sourceSpan.clone()});
  // Each alias pointer slot initializes from a whole-local reference to the
  // previous pointer slot.
  for (size_t index = 0; index < aliases.size(); ++index) {
    auto& alias = aliases[index];
    ctx.addLocal(HirLocalBinding{aliasBindingIds[index], alias.binding.local, alias.binding.type,
                                 aliasInitializerIds[index], alias.binding.sourceSpan.clone(),
                                 ZC_ASSERT_NONNULL(alias.binding.initializerSpan).clone()});
    ctx.addLocalReference(HirLocalReferenceExpression{
        aliasInitializerIds[index], alias.initializerReference.local,
        alias.initializerReference.type, alias.initializerReference.category,
        alias.initializerReference.sourceSpan.clone()});
  }
  // The indirect call reads the final pointer slot.
  ctx.addLocalReference(HirLocalReferenceExpression{
      functionReferenceId, functionReference.local, functionReference.type,
      functionReference.category, functionReference.sourceSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addIndirectCall(HirIndirectCallExpression{callId, functionReferenceId, call.callee,
                                                call.resultType, zc::mv(call.arguments),
                                                call.sourceSpan.clone()});
}

void lowerDirectCallInitializerFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<DirectCallInitializerReturn>();
  HirDirectCallExpression call = zc::mv(shape.call);
  const identity::SemanticTypeId localType = shape.local.type;
  const identity::SourceSpan localSpan = shape.local.sourceSpan.clone();
  const identity::SourceSpan initializerSpan =
      ZC_ASSERT_NONNULL(shape.local.initializerSpan).clone();
  const identity::SemanticTypeId placeType = shape.localReference.type;
  const HirValueCategory placeCategory = shape.localReference.category;
  const identity::SourceSpan placeSpan = shape.localReference.sourceSpan.clone();

  // Fixed source-preorder stride matching the generic materializer: function F,
  // body F+1, local F+2, call initializer F+3, return F+4, local reference F+5.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addLocal(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan.clone(),
                               initializerSpan.clone()});
  ctx.addDirectCall(HirDirectCallExpression{
      initializerId, call.callee, call.calleeType, call.resultType, zc::mv(call.arguments),
      call.substitution, call.witnesses, call.sourceSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan.clone()});
  ctx.addLocalReference(HirLocalReferenceExpression{valueId, hirLocalId(1), placeType,
                                                    placeCategory, placeSpan.clone()});
}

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

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::mv(function.receiver),
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addLocal(HirLocalBinding{localId, local.local, local.type, joinId, local.sourceSpan.clone(),
                               ZC_ASSERT_NONNULL(local.initializerSpan).clone()});
  ctx.addParameterReference(HirParameterReferenceExpression{
      handleId, handle.parameter.clone(), handle.type, handle.category, handle.sourceSpan.clone()});
  ctx.addTaskJoin(HirTaskJoinExpression{joinId, join.callee, handleId, join.resultType,
                                        join.sourceSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan.clone()});
  ctx.addLocalReference(HirLocalReferenceExpression{valueId, localReference.local,
                                                    localReference.type, localReference.category,
                                                    localReference.sourceSpan.clone()});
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

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::mv(function.receiver),
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  if (isOwnerLocalForm) {
    const auto& seedLocal = ZC_ASSERT_NONNULL(shape.ownerLocalSeed);
    const auto& seedLiteral = ZC_ASSERT_NONNULL(shape.ownerLocalSeedLiteral);
    statements.add(seedLocalId);
    ctx.addLocal(HirLocalBinding{seedLocalId, seedLocal.local, seedLocal.type, seedLiteralId,
                                 seedLocal.sourceSpan.clone(),
                                 ZC_ASSERT_NONNULL(seedLocal.initializerSpan).clone()});
    ctx.addExpression(HirScalarLiteralExpression{seedLiteralId, seedLiteral.type,
                                                 seedLiteral.value.clone(), seedLiteral.category,
                                                 seedLiteral.sourceSpan.clone()});
  }
  statements.add(localId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addLocal(HirLocalBinding{localId, local.local, local.type, spawnId, local.sourceSpan.clone(),
                               ZC_ASSERT_NONNULL(local.initializerSpan).clone()});
  if (isOwnerLocalForm) {
    const auto& argument = ZC_ASSERT_NONNULL(shape.ownerLocalArgument);
    ctx.addLocalReference(HirLocalReferenceExpression{
        argumentId, argument.local, argument.type, argument.category, argument.sourceSpan.clone()});
  } else if (shape.parameterArgument != zc::none) {
    const auto& argument = ZC_ASSERT_NONNULL(shape.parameterArgument);
    ctx.addParameterReference(
        HirParameterReferenceExpression{argumentId, argument.parameter.clone(), argument.type,
                                        argument.category, argument.sourceSpan.clone()});
  } else {
    const auto& argument = ZC_ASSERT_NONNULL(shape.literalArgument);
    ctx.addExpression(HirScalarLiteralExpression{argumentId, argument.type, argument.value.clone(),
                                                 argument.category, argument.sourceSpan.clone()});
  }
  ctx.addTaskSpawn(HirTaskSpawnExpression{spawnId, spawn.callee, spawn.entryCallee, argumentId,
                                          spawn.resultType, spawn.sourceSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan.clone()});
  ctx.addExpression(
      HirScalarLiteralExpression{valueId, returnedLiteral.type, returnedLiteral.value.clone(),
                                 returnedLiteral.category, returnedLiteral.sourceSpan.clone()});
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

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::mv(function.receiver),
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), blockId, zc::none});
  zc::Vector<HirNodeId> statements;
  if (seedLocalId != zc::none) { statements.add(ZC_ASSERT_NONNULL(seedLocalId)); }
  statements.add(handleLocalId);
  statements.add(answerLocalId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{blockId, zc::mv(statements), function.bodySpan.clone()});

  // Local 1 for the owner-local form: the seed, initialized from its literal.
  if (seedLocalId != zc::none) {
    const auto& seed = ZC_ASSERT_NONNULL(seedLocal);
    const auto& seedValue = ZC_ASSERT_NONNULL(seedLiteral);
    ctx.addLocal(HirLocalBinding{ZC_ASSERT_NONNULL(seedLocalId), seed.local, seed.type,
                                 ZC_ASSERT_NONNULL(seedLiteralId), seed.sourceSpan.clone(),
                                 ZC_ASSERT_NONNULL(seed.initializerSpan).clone()});
    ctx.addExpression(HirScalarLiteralExpression{ZC_ASSERT_NONNULL(seedLiteralId), seedValue.type,
                                                 seedValue.value.clone(), seedValue.category,
                                                 seedValue.sourceSpan.clone()});
  }

  // The task handle, initialized by the spawn terminator.
  ctx.addLocal(HirLocalBinding{handleLocalId, handleLocal.local, handleLocal.type, spawnId,
                               handleLocal.sourceSpan.clone(),
                               ZC_ASSERT_NONNULL(handleLocal.initializerSpan).clone()});
  if (ownerLocalArgument != zc::none) {
    const auto& argument = ZC_ASSERT_NONNULL(ownerLocalArgument);
    ctx.addLocalReference(HirLocalReferenceExpression{spawnArgumentId, argument.local,
                                                      argument.type, argument.category,
                                                      argument.sourceSpan.clone()});
  } else if (parameterArgument != zc::none) {
    const auto& argument = ZC_ASSERT_NONNULL(parameterArgument);
    ctx.addParameterReference(
        HirParameterReferenceExpression{spawnArgumentId, argument.parameter.clone(), argument.type,
                                        argument.category, argument.sourceSpan.clone()});
  } else {
    const auto& argument = ZC_ASSERT_NONNULL(literalArgument);
    ctx.addExpression(HirScalarLiteralExpression{spawnArgumentId, argument.type,
                                                 argument.value.clone(), argument.category,
                                                 argument.sourceSpan.clone()});
  }
  ctx.addTaskSpawn(HirTaskSpawnExpression{spawnId, spawn.callee, spawn.entryCallee, spawnArgumentId,
                                          spawn.resultType, spawn.sourceSpan.clone()});

  // The join answer, initialized by the join terminator.
  ctx.addLocal(HirLocalBinding{answerLocalId, answerLocal.local, answerLocal.type, joinId,
                               answerLocal.sourceSpan.clone(),
                               ZC_ASSERT_NONNULL(answerLocal.initializerSpan).clone()});
  ctx.addLocalReference(HirLocalReferenceExpression{joinHandleId, joinHandle.local, joinHandle.type,
                                                    joinHandle.category,
                                                    joinHandle.sourceSpan.clone()});
  ctx.addTaskJoin(HirTaskJoinExpression{joinId, join.callee, joinHandleId, join.resultType,
                                        join.sourceSpan.clone()});

  // The trailing return reads the answer local.
  ctx.addReturn(HirReturnStatement{returnId, function.resultType, answerReferenceId,
                                   function.returnSpan.clone()});
  ctx.addLocalReference(HirLocalReferenceExpression{answerReferenceId, answerReference.local,
                                                    answerReference.type, answerReference.category,
                                                    answerReference.sourceSpan.clone()});
}

void lowerDirectAggregateCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<DirectAggregateCallReturn>();
  HirDirectCallExpression call = zc::mv(shape.call);
  HirNominalAggregateExpression aggregate = zc::mv(shape.aggregate);
  const identity::SemanticTypeId localType = shape.local.type;
  const identity::SourceSpan localSpan = shape.local.sourceSpan.clone();
  const identity::SourceSpan initializerSpan =
      ZC_ASSERT_NONNULL(shape.local.initializerSpan).clone();
  zc::Maybe<HirErasureRecord> localErasure = zc::mv(shape.local.erasure);

  // Fixed source-preorder stride matching the generic materializer: function F,
  // body F+1, local F+2, aggregate initializer F+3, return F+4, direct call
  // F+5. The call is the return value; its sole argument references local 1
  // inline and allocates no extra node.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addLocal(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan.clone(),
                               initializerSpan.clone(), zc::mv(localErasure)});
  ctx.addAggregate(HirNominalAggregateExpression{initializerId, aggregate.definition,
                                                 aggregate.type, zc::mv(aggregate.elements),
                                                 aggregate.category, aggregate.sourceSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addDirectCall(HirDirectCallExpression{callId, call.callee, call.calleeType, call.resultType,
                                            zc::mv(call.arguments), call.substitution,
                                            call.witnesses, call.sourceSpan.clone()});
}

void lowerDirectExistentialCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<DirectExistentialCallReturn>();
  HirDirectCallExpression call = zc::mv(shape.call);
  HirDirectCallExpression initializerCall = zc::mv(shape.initializerCall);
  const identity::SemanticTypeId localType = shape.local.type;
  const identity::SourceSpan localSpan = shape.local.sourceSpan.clone();
  const identity::SourceSpan initializerSpan =
      ZC_ASSERT_NONNULL(shape.local.initializerSpan).clone();

  // Fixed source-preorder stride matching the generic materializer: function F,
  // body F+1, local F+2, direct-call initializer F+3, return F+4, direct call
  // F+5. The initializer call produces the existential fat-pointer carrier
  // directly; the return call, whose sole argument references local 1 inline,
  // is the return value.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addLocal(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan.clone(),
                               initializerSpan.clone()});
  ctx.addDirectCall(HirDirectCallExpression{
      initializerId, initializerCall.callee, initializerCall.calleeType, initializerCall.resultType,
      zc::mv(initializerCall.arguments), initializerCall.substitution, initializerCall.witnesses,
      initializerCall.sourceSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addDirectCall(HirDirectCallExpression{callId, call.callee, call.calleeType, call.resultType,
                                            zc::mv(call.arguments), call.substitution,
                                            call.witnesses, call.sourceSpan.clone()});
}

void lowerDirectScalarLocalCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<DirectScalarLocalCallReturn>();
  HirDirectCallExpression call = zc::mv(shape.call);
  const auto& literal = shape.literal;
  const identity::SemanticTypeId localType = shape.local.type;
  const identity::SourceSpan localSpan = shape.local.sourceSpan.clone();
  const identity::SourceSpan initializerSpan =
      ZC_ASSERT_NONNULL(shape.local.initializerSpan).clone();

  // Fixed source-preorder stride matching the generic materializer: function F,
  // body F+1, local F+2, scalar-literal initializer F+3, return F+4, direct
  // call F+5. The call is the return value; its sole argument references local
  // 1 inline and allocates no extra node.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addLocal(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan.clone(),
                               initializerSpan.clone()});
  ctx.addExpression(HirScalarLiteralExpression{initializerId, localType, literal.clone(),
                                               HirValueCategory::Value, initializerSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addDirectCall(HirDirectCallExpression{callId, call.callee, call.calleeType, call.resultType,
                                            zc::mv(call.arguments), call.substitution,
                                            call.witnesses, call.sourceSpan.clone()});
}

void lowerCapturingClosureAliasCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<CapturingClosureAliasCallReturn>();
  HirDirectCallExpression call = zc::mv(shape.call);
  const size_t captureCount = shape.locals.size();

  // Fixed source-preorder stride: function F, body F+1, then per capture one
  // local and one scalar-literal initializer (local F+2+2i, initializer
  // F+3+2i), then return F+2+2N and direct call F+3+2N. The call is the return
  // value; its N arguments reference locals 1..N inline and allocate no extra
  // nodes.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  struct AllocatedCapture {
    HirNodeId localId;
    HirNodeId initializerId;
  };
  zc::Vector<AllocatedCapture> allocated;
  zc::Vector<HirNodeId> statements;
  for (size_t index = 0; index < captureCount; ++index) {
    const HirNodeId localId = ctx.allocNode(ast::NodeId());
    const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
    allocated.add(AllocatedCapture{localId, initializerId});
    statements.add(localId);
  }
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);
  statements.add(returnId);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  for (size_t index = 0; index < captureCount; ++index) {
    const auto& captured = shape.locals[index];
    const identity::SemanticTypeId localType = captured.binding.type;
    const identity::SourceSpan localSpan = captured.binding.sourceSpan.clone();
    const identity::SourceSpan initializerSpan =
        ZC_ASSERT_NONNULL(captured.binding.initializerSpan).clone();
    ctx.addLocal(HirLocalBinding{allocated[index].localId, hirLocalId(index + 1), localType,
                                 allocated[index].initializerId, localSpan.clone(),
                                 initializerSpan.clone()});
    ctx.addExpression(HirScalarLiteralExpression{allocated[index].initializerId, localType,
                                                 captured.literal.clone(), HirValueCategory::Value,
                                                 initializerSpan.clone()});
  }
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addDirectCall(HirDirectCallExpression{callId, call.callee, call.calleeType, call.resultType,
                                            zc::mv(call.arguments), call.substitution,
                                            call.witnesses, call.sourceSpan.clone()});
}

void lowerReceiverCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<ReceiverCallReturn>();
  HirReceiverCallExpression call = zc::mv(shape.receiverCall);
  const identity::SemanticTypeId localType = shape.local.type;
  const identity::SourceSpan localSpan = shape.local.sourceSpan.clone();
  const identity::SourceSpan initializerSpan =
      ZC_ASSERT_NONNULL(shape.local.initializerSpan).clone();
  const identity::SemanticTypeId receiverType = shape.localReference.type;
  const HirValueCategory receiverCategory = shape.localReference.category;
  const identity::SourceSpan receiverSpan = shape.localReference.sourceSpan.clone();
  // The receiver-call initializer is either a closed nominal aggregate (struct
  // literal) or a scalar literal (enum variant discriminant). The builder
  // populates exactly one.

  // Fixed source-preorder stride matching the generic materializer: function F,
  // body F+1, local F+2, initializer F+3, return F+4, receiver
  // reference F+5, receiver call F+6. The receiver call is the return value.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  const HirNodeId initializerId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId receiverId = ctx.allocNode(ast::NodeId());
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addLocal(HirLocalBinding{localId, hirLocalId(1), localType, initializerId, localSpan.clone(),
                               initializerSpan.clone()});
  if (shape.aggregate != zc::none) {
    auto aggregate = zc::mv(ZC_ASSERT_NONNULL(shape.aggregate));
    ctx.addAggregate(HirNominalAggregateExpression{
        initializerId, aggregate.definition, aggregate.type, zc::mv(aggregate.elements),
        aggregate.category, aggregate.sourceSpan.clone()});
  } else {
    auto literalValue = zc::mv(ZC_ASSERT_NONNULL(shape.literal));
    ctx.addExpression(HirScalarLiteralExpression{initializerId, localType, zc::mv(literalValue),
                                                 HirValueCategory::Value, initializerSpan.clone()});
  }
  ctx.addLocalReference(HirLocalReferenceExpression{receiverId, hirLocalId(1), receiverType,
                                                    receiverCategory, receiverSpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addReceiverCall(HirReceiverCallExpression{
      callId, receiverId, call.callee, call.calleeType, call.receiverSourceType, call.receiverType,
      call.receiverMode, zc::mv(call.receiverAdjustments), call.resultType, zc::mv(call.arguments),
      call.sourceSpan.clone(), zc::mv(call.interface)});
}

void lowerReceiverSelfCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  HirReceiverCallExpression call =
      zc::mv(function.shape.get<ReceiverSelfCallReturn>().receiverSelfCall);

  // Fixed source-preorder stride matching the generic materializer: function F,
  // body F+1, return F+2, self call F+3. The implicit receiver is a function
  // header parameter, so it allocates no body node: the call's receiver slot is
  // unset and MIR forwards the leading receiver parameter local directly.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::mv(function.receiver),
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addReceiverCall(HirReceiverCallExpression{
      callId, HirNodeId(), call.callee, call.calleeType, call.receiverSourceType, call.receiverType,
      call.receiverMode, zc::mv(call.receiverAdjustments), call.resultType, zc::mv(call.arguments),
      call.sourceSpan.clone(), zc::mv(call.interface)});
}

void lowerParameterReceiverCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<ParameterReceiverCallReturn>();
  HirReceiverCallExpression call = zc::mv(shape.receiverCall);
  identity::CallableParameterKey receiverKey = zc::mv(shape.receiverCallParameterKey);
  identity::SourceSpan receiverSpan = zc::mv(shape.receiverCallParameterSpan);

  // Fixed source-preorder stride: function F, body F+1, return F+2, receiver
  // parameter reference F+3, receiver call F+4. The receiver is an explicit
  // dyn-trait parameter, so it allocates a parameter reference node that the
  // receiver call's receiver slot names. MIR looks up the parameter reference
  // to find the receiver local and dispatches indirectly through the vtable.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId receiverId = ctx.allocNode(ast::NodeId());
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});
  ctx.addParameterReference(
      HirParameterReferenceExpression{receiverId, zc::mv(receiverKey), call.receiverSourceType,
                                      HirValueCategory::Place, zc::mv(receiverSpan)});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addReceiverCall(HirReceiverCallExpression{
      callId, receiverId, call.callee, call.calleeType, call.receiverSourceType, call.receiverType,
      call.receiverMode, zc::mv(call.receiverAdjustments), call.resultType, zc::mv(call.arguments),
      call.sourceSpan.clone(), zc::mv(call.interface)});
}

void lowerDynFieldAccessReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto pending = zc::mv(function.shape.get<DynFieldAccessReturn>().dynFieldAccessReturn);
  const identity::SemanticTypeId aggregateType = pending.aggregateLocal.type;
  identity::SourceSpan aggregateLetSpan = pending.aggregateLocal.sourceSpan.clone();
  identity::SourceSpan aggregateInitSpan =
      ZC_ASSERT_NONNULL(pending.aggregateLocal.initializerSpan).clone();
  const identity::DefId aggregateDefinition = pending.aggregate.definition;
  const identity::SemanticTypeId aggregateExprType = pending.aggregate.type;
  const HirValueCategory aggregateCategory = pending.aggregate.category;
  identity::SourceSpan aggregateSpan = pending.aggregate.sourceSpan.clone();
  zc::Vector<HirNominalAggregateElement> aggregateElements = zc::mv(pending.aggregate.elements);
  const identity::SemanticTypeId fieldType = pending.fieldLocal.type;
  identity::SourceSpan fieldLetSpan = pending.fieldLocal.sourceSpan.clone();
  identity::SourceSpan fieldInitSpan =
      ZC_ASSERT_NONNULL(pending.fieldLocal.initializerSpan).clone();
  const identity::DefId projectionField = pending.fieldProjection.field;
  const identity::SemanticTypeId projectionReceiverType = pending.fieldProjection.receiverType;
  const identity::SemanticTypeId projectionType = pending.fieldProjection.type;
  const HirValueCategory projectionCategory = pending.fieldProjection.category;
  identity::SourceSpan projectionSpan = pending.fieldProjection.sourceSpan.clone();
  const identity::SemanticTypeId receiverType = pending.receiverReference.type;
  const HirValueCategory receiverCategory = pending.receiverReference.category;
  identity::SourceSpan receiverSpan = pending.receiverReference.sourceSpan.clone();
  HirReceiverCallExpression call = zc::mv(pending.receiverCall);

  // Fixed source-preorder stride: function F, body F+1, aggregate local F+2,
  // aggregate F+3, field-read local F+4, field projection F+5, return F+6,
  // receiver reference F+7, receiver call F+8. The receiver call is the
  // return value.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId aggregateLocalId = ctx.allocNode(ast::NodeId());
  const HirNodeId aggregateId = ctx.allocNode(ast::NodeId());
  const HirNodeId fieldLocalId = ctx.allocNode(ast::NodeId());
  const HirNodeId projectionId = ctx.allocNode(ast::NodeId());
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId receiverId = ctx.allocNode(ast::NodeId());
  const HirNodeId callId = ctx.allocNode(function.returnValueNode);

  ctx.addFunction(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                         zc::mv(function.parameters), zc::none,
                                         function.visibility.clone(), function.linkage,
                                         function.declarationSpan.clone(), bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(aggregateLocalId);
  statements.add(fieldLocalId);
  statements.add(returnId);
  ctx.addBlock(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan.clone()});

  ctx.addLocal(HirLocalBinding{aggregateLocalId, hirLocalId(1), aggregateType, aggregateId,
                               zc::mv(aggregateLetSpan), zc::mv(aggregateInitSpan)});
  ctx.addAggregate(HirNominalAggregateExpression{aggregateId, aggregateDefinition,
                                                 aggregateExprType, zc::mv(aggregateElements),
                                                 aggregateCategory, zc::mv(aggregateSpan)});
  ctx.addLocal(HirLocalBinding{fieldLocalId, hirLocalId(2), fieldType, projectionId,
                               zc::mv(fieldLetSpan), zc::mv(fieldInitSpan)});
  ctx.addLocalFieldProjection(HirLocalFieldProjectionExpression{
      projectionId, hirLocalId(1), projectionField, projectionReceiverType, projectionType,
      projectionCategory, zc::mv(projectionSpan)});
  ctx.addLocalReference(HirLocalReferenceExpression{receiverId, hirLocalId(2), receiverType,
                                                    receiverCategory, zc::mv(receiverSpan)});
  ctx.addReturn(
      HirReturnStatement{returnId, function.resultType, callId, function.returnSpan.clone()});
  ctx.addReceiverCall(HirReceiverCallExpression{
      callId, receiverId, call.callee, call.calleeType, call.receiverSourceType, call.receiverType,
      call.receiverMode, zc::mv(call.receiverAdjustments), call.resultType, zc::mv(call.arguments),
      call.sourceSpan.clone(), zc::mv(call.interface)});
}

}  // namespace detail
}  // namespace zomlang::compiler::hir
