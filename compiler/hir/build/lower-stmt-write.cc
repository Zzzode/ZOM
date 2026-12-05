// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/lower-stmt-write.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir {
namespace detail {

void lowerLocalWriteFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  const auto& shape = function.shape.get<LocalWriteReturn>();
  const identity::SemanticTypeId localType = shape.local.type;
  const ir::CompactSpan localSpan = shape.local.sourceSpan;
  const bool initialized = shape.local.initializer != zc::none;
  zc::Maybe<ir::CompactSpan> initializerSpan;
  ZC_IF_SOME(span, shape.local.initializerSpan) { initializerSpan = span; }
  const identity::SemanticTypeId placeType = shape.localReference.type;
  const HirValueCategory placeCategory = shape.localReference.category;
  const ir::CompactSpan placeSpan = shape.localReference.sourceSpan;
  const size_t writeCount = shape.localWrites.size();

  // Source-preorder stride: function, body, local, then the initializer leaf
  // only when the binding has an initializer, then per write (write node,
  // write value node), then return and returned value. A binary write
  // allocates its operand node ids lazily during lowering (a nested binary
  // operand allocates additional child ids). No receiver/unsafe/loop ids in
  // this family.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  zc::Maybe<HirNodeId> initializerId;
  if (initialized) { initializerId = ctx.allocNode(ast::NodeId()); }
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

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  for (const auto writeId : writeIds) { statements.add(writeId); }
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});

  // Initializer leaf: a literal for a literal-initialized binding, a parameter
  // reference for a parameter-initialized binding. An initializer-less binding
  // is initialized by its first write below and has no initializer node.
  ZC_IF_SOME(id, initializerId) {
    ZC_IF_SOME(literal, shape.literal) {
      ctx.add(HirScalarLiteralExpression{id, localType, literal.clone(), HirValueCategory::Value,
                                         ZC_ASSERT_NONNULL(initializerSpan)});
    }
    ZC_IF_SOME(parameter, shape.parameterReference) {
      ctx.add(HirParameterReferenceExpression{id, parameter.parameter.clone(), localType,
                                              parameter.category, parameter.sourceSpan});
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
      const HirNodeId leftId = ctx.allocNode(binary.left.sourceNode);
      const HirNodeId rightId = ctx.allocNode(binary.right.sourceNode);
      ctx.lowerArmLeaf(leftId, binary.left);
      ctx.lowerArmLeaf(rightId, binary.right);
      ctx.add(HirPrimitiveBinaryExpression{
          writeValueIds[index], leftId, rightId, binary.operandType, binary.type,
          HirValueCategory::Value, binary.operation, binary.sourceSpan, false,
          binary.isIncrementDesugar, binary.isCompoundAssignmentDesugar});
    }
    ctx.add(HirLocalWriteStatement{writeIds[index], hirLocalId(1), write.field, write.type,
                                   writeValueIds[index], write.kind, write.sourceSpan,
                                   write.valueSpan});
  }

  zc::Maybe<HirNodeId> boundInitializer;
  ZC_IF_SOME(id, initializerId) { boundInitializer = id; }
  ctx.add(HirLocalBinding{localId, hirLocalId(1), localType, zc::mv(boundInitializer), localSpan,
                          zc::mv(initializerSpan)});
  ctx.add(HirLocalReferenceExpression{valueId, hirLocalId(1), placeType, placeCategory, placeSpan});
}

void lowerLocalFieldWriteFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx) {
  auto& shape = function.shape.get<LocalFieldProjectionReturn>();
  const HirLocalBinding& sourceLocal = shape.local;
  const identity::SemanticTypeId localType = sourceLocal.type;
  const ir::CompactSpan localSpan = sourceLocal.sourceSpan;
  const bool initialized = sourceLocal.initializer != zc::none;
  zc::Maybe<ir::CompactSpan> initializerSpan;
  ZC_IF_SOME(span, sourceLocal.initializerSpan) { initializerSpan = span; }
  const HirLocalFieldProjectionExpression& projection = shape.localFieldProjection;
  const identity::DefId projectionField = projection.field;
  const identity::SemanticTypeId projectionReceiverType = projection.receiverType;
  const identity::SemanticTypeId projectionType = projection.type;
  const HirValueCategory projectionCategory = projection.category;
  const ir::CompactSpan projectionSpan = projection.sourceSpan;
  const size_t writeCount = shape.localWrites.size();

  // Source-preorder stride matching the generic materializer: function, body,
  // local, then the aggregate initializer id only for an initialized local,
  // then per write (write node, write value node), then return and the returned
  // field-projection value. The write values are scalar literals; checker
  // admission makes parameter or binary field-write values unreachable.
  const HirNodeId functionId = ctx.allocNode(function.sourceNode);
  const HirNodeId bodyId = ctx.allocNode(function.bodyNode);
  const HirNodeId localId = ctx.allocNode(ast::NodeId());
  zc::Maybe<HirNodeId> initializerId;
  if (initialized) { initializerId = ctx.allocNode(ast::NodeId()); }
  zc::Vector<HirNodeId> writeIds;
  zc::Vector<HirNodeId> writeValueIds;
  for (size_t index = 0; index < writeCount; ++index) {
    writeIds.add(ctx.allocNode(ast::NodeId()));
    writeValueIds.add(ctx.allocNode(ast::NodeId()));
  }
  const HirNodeId returnId = ctx.allocNode(function.returnNode);
  const HirNodeId valueId = ctx.allocNode(function.returnValueNode);

  ctx.add(HirFunctionDeclaration{functionId, function.definition, function.resultType,
                                 zc::mv(function.parameters), zc::none, function.visibility.clone(),
                                 function.linkage, function.declarationSpan, bodyId, zc::none});
  zc::Vector<HirNodeId> statements;
  statements.add(localId);
  for (const auto writeId : writeIds) { statements.add(writeId); }
  statements.add(returnId);
  ctx.add(HirBlockStatement{bodyId, zc::mv(statements), function.bodySpan});
  ctx.add(HirReturnStatement{returnId, function.resultType, valueId, function.returnSpan});

  ZC_IF_SOME(aggregate, shape.aggregate) {
    HirNodeId aggregateId;
    ZC_IF_SOME(id, initializerId) { aggregateId = id; }
    zc::Vector<HirNominalAggregateElement> elements = zc::mv(aggregate.elements);
    ctx.add(HirNominalAggregateExpression{aggregateId, aggregate.definition, aggregate.type,
                                          zc::mv(elements), aggregate.category,
                                          aggregate.sourceSpan});
  }

  for (size_t index = 0; index < writeCount; ++index) {
    const HirLocalWriteStatement& write = shape.localWrites[index];
    const PendingLocalWriteValue& writeValue = shape.localWriteValues[index];
    ZC_IF_SOME(literal, writeValue.literal) {
      ctx.add(HirScalarLiteralExpression{writeValueIds[index], write.type, literal.clone(),
                                         HirValueCategory::Value, write.valueSpan});
    }
    ctx.add(HirLocalWriteStatement{writeIds[index], hirLocalId(1), write.field, write.type,
                                   writeValueIds[index], write.kind, write.sourceSpan,
                                   write.valueSpan});
  }

  ctx.add(HirLocalBinding{localId, hirLocalId(1), localType, zc::mv(initializerId), localSpan,
                          zc::mv(initializerSpan)});
  ctx.add(HirLocalFieldProjectionExpression{valueId, hirLocalId(1), projectionField,
                                            projectionReceiverType, projectionType,
                                            projectionCategory, projectionSpan});
}

}  // namespace detail
}  // namespace zomlang::compiler::hir
