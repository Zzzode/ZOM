// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/hir/build/collect-callable-body-internal.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::checkLocalReceiver() {
  // A mutable receiver without an admitted receiver-field write is
  // well-formed source the current lowering does not emit; drain the
  // owning definition with the capability code rather than an invariant.
  if (methodReceiver != zc::none) {
    const auto& methodReceiverValue = ZC_ASSERT_NONNULL(methodReceiver);
    auto receiverTypeLookup = context.checkedTypes.get(methodReceiverValue.type);
    if (!receiverTypeLookup.is<type::SemanticTypeLookup>() ||
        !receiverTypeLookup.get<type::SemanticTypeLookup>()
             .data()
             .is<type::semantic::ReferenceTypeData>() ||
        receiverTypeLookup.get<type::SemanticTypeLookup>()
                .data()
                .get<type::semantic::ReferenceTypeData>()
                .mutability != type::semantic::Mutability::Const) {
      return unsupportedBody();
    }
  }
  return zc::none;
}

HirFactCollection HirBuildContext::CallableBodyCollector::collectLocalFieldBinary() {
  auto localBinding =
      ownerLocalBindingForPattern(context.bound.definitions(), shape.localPattern, tree);
  auto patternSpan = context.compactRange(tree.node(shape.localPattern).range);
  ast::NodeId initializer;
  ZC_IF_SOME(value, shape.localInitializer) { initializer = value; }
  auto initializerTypeIndex = context.facts.nodeTypes().indexOf(initializer);
  auto aggregateIndex = context.facts.aggregates().indexOf(initializer);
  auto binaryCallIndex = context.facts.calls().indexOf(shape.value);
  auto initializerSpan = context.compactRange(tree.node(initializer).range);
  if (localBinding == zc::none || patternSpan == zc::none || initializerTypeIndex == zc::none ||
      aggregateIndex == zc::none || binaryCallIndex == zc::none || initializerSpan == zc::none ||
      !ownerLocalMatches(context.bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
                         shape.localPattern, tree)) {
    return missingFact();
  }
  size_t initializerTypeSlot = 0;
  size_t aggregateSlot = 0;
  size_t binaryCallSlot = 0;
  ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
  ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
  ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
  const auto aggregateType = context.facts.nodeTypes().entries()[initializerTypeSlot].value;
  const auto& sourceAggregate = context.facts.aggregates().entries()[aggregateSlot].value;
  const auto& binaryCallFact = context.facts.calls().entries()[binaryCallSlot].value;
  const auto& binaryCall = binaryCallFact.invocation;
  const auto& binarySelected = binaryCall.selected.variant();
  const auto selectedOperation =
      binarySelected.is<checker::checked::PrimitiveCallable>()
          ? zc::Maybe<checker::PrimitiveOperation>(
                binarySelected.get<checker::checked::PrimitiveCallable>().operation)
          : zc::Maybe<checker::PrimitiveOperation>(zc::none);
  if (sourceAggregate.node != initializer ||
      !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
      sourceAggregate.resultType != aggregateType ||
      !context.spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
      !typeExists(aggregateType, context.checkedTypes) || selectedOperation == zc::none ||
      (!isScalarArithmeticOperation(ZC_ASSERT_NONNULL(selectedOperation)) &&
       !isScalarComparisonOperation(ZC_ASSERT_NONNULL(selectedOperation))) ||
      binaryCallFact.node != shape.value || binaryCall.arguments.size() != 2 ||
      binaryCall.arguments[0].sourceNode != shape.localFieldBinaryLeft ||
      binaryCall.arguments[1].sourceNode != shape.localFieldBinaryRight ||
      binaryCall.arguments[0].sourceType != binaryCall.arguments[1].sourceType ||
      binaryCall.receiver != zc::none || binaryCall.receiverMode != zc::none ||
      binaryCall.receiverAdjustment != zc::none || binaryCall.resultType != valueType ||
      binaryCall.substitutions != zc::none || binaryCall.witnesses != zc::none ||
      binaryCall.raises != zc::none) {
    return invalidFact();
  }
  const identity::SemanticTypeId operandType = binaryCall.arguments[0].sourceType;
  if ((isScalarArithmeticOperation(ZC_ASSERT_NONNULL(selectedOperation)) &&
       binaryCall.resultType != operandType) ||
      (isScalarComparisonOperation(ZC_ASSERT_NONNULL(selectedOperation)) &&
       !isBoolSemanticType(context.checkedTypes, binaryCall.resultType))) {
    return invalidFact();
  }
  // The struct-literal elements are constants of their field types.
  zc::Vector<HirNominalAggregateElement> elements;
  for (const auto& sourceElement : sourceAggregate.elements) {
    auto elementLiteral = context.facts.literals().indexOf(sourceElement.sourceNode);
    auto elementSpan = context.compactRange(tree.node(sourceElement.sourceNode).range);
    if (sourceElement.field == zc::none ||
        sourceElement.sourceType != sourceElement.destinationType ||
        sourceElement.adjustment != zc::none || elementLiteral == zc::none ||
        elementSpan == zc::none) {
      return missingFact();
    }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
    const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
    if (literalFact.type != sourceElement.destinationType ||
        !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
      return invalidFact();
    }
    ZC_IF_SOME(field, sourceElement.field) {
      elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                              literalFact.literal.clone(),
                                              ZC_ASSERT_NONNULL(elementSpan)});
    }
  }
  // Resolve one field operand: its member fact and its place fact must
  // both read the named field of the single aggregate local.
  auto resolveField = [&](ast::NodeId fieldNode,
                          zc::Maybe<HirLocalFieldProjectionExpression>& projection) -> bool {
    auto memberIndex = context.facts.members().indexOf(fieldNode);
    auto placeIndex = context.facts.places().indexOf(fieldNode);
    auto fieldSpan = context.compactRange(tree.node(fieldNode).range);
    if (memberIndex == zc::none || placeIndex == zc::none || fieldSpan == zc::none) {
      return false;
    }
    size_t memberSlot = 0;
    size_t placeSlot = 0;
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
    const auto& member = context.facts.members().entries()[memberSlot].value;
    const auto& place = context.facts.places().entries()[placeSlot].value;
    const auto& root = place.root.variant();
    if (member.node != fieldNode || member.receiverType != aggregateType ||
        member.memberType != operandType || member.adjustment != zc::none ||
        !root.is<checker::checked::OwnerLocalPlaceRoot>() ||
        root.get<checker::checked::OwnerLocalPlaceRoot>().binding !=
            ZC_ASSERT_NONNULL(localBinding) ||
        place.projections.size() != 1 ||
        !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
        place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
            member.member ||
        place.type != operandType || !place.movable) {
      return false;
    }
    projection = HirLocalFieldProjectionExpression{HirNodeId(),
                                                   hirLocalId(1),
                                                   member.member,
                                                   aggregateType,
                                                   operandType,
                                                   HirValueCategory::Place,
                                                   ZC_ASSERT_NONNULL(fieldSpan)};
    return true;
  };
  zc::Maybe<HirLocalFieldProjectionExpression> leftProjection;
  zc::Maybe<HirLocalFieldProjectionExpression> rightProjection;
  if (!resolveField(shape.localFieldBinaryLeft, leftProjection) ||
      !resolveField(shape.localFieldBinaryRight, rightProjection)) {
    return invalidFact();
  }
  auto binarySpan = context.compactRange(tree.node(shape.value).range);
  if (binarySpan == zc::none) { return missingFact(); }
  return publish(LocalFieldBinaryReturn{
      HirNominalAggregateExpression{
          HirNodeId(),
          sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
          aggregateType, zc::mv(elements), HirValueCategory::Value,
          ZC_ASSERT_NONNULL(initializerSpan)},
      HirLocalBinding{HirNodeId(), HirLocalId(), aggregateType, HirNodeId(),
                      ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan)},
      zc::mv(ZC_ASSERT_NONNULL(leftProjection)), zc::mv(ZC_ASSERT_NONNULL(rightProjection)),
      operandType, valueType, ZC_ASSERT_NONNULL(selectedOperation), ZC_ASSERT_NONNULL(binarySpan),
      shape.localFieldBinaryLeft, shape.localFieldBinaryRight, shape.value});
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectSingleLocal() {
  auto localBinding = resolvedOwnerLocal(context.bound.bindings(), shape.localReference);
  auto patternSpan = context.compactRange(tree.node(shape.localPattern).range);
  if (localBinding == zc::none || patternSpan == zc::none ||
      !ownerLocalMatches(context.bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
                         shape.localPattern, tree)) {
    return missingFact();
  }
  identity::SemanticTypeId localType = valueType;
  if (shape.returnsLocalBorrow) {
    auto borrowTypeLookup = context.checkedTypes.get(valueType);
    if (!borrowTypeLookup.is<type::SemanticTypeLookup>() ||
        !borrowTypeLookup.get<type::SemanticTypeLookup>()
             .data()
             .is<type::semantic::ReferenceTypeData>()) {
      return invalidFact();
    }
    localType = borrowTypeLookup.get<type::SemanticTypeLookup>()
                    .data()
                    .get<type::semantic::ReferenceTypeData>()
                    .referent;
  }
  if (shape.returnsLocalField) {
    // A field projection on a call-initialized local
    // (`let q: P = make(); return q.x;`) is legal source no shape lowers:
    // the projection needs a place root, and the only roots this slice
    // builds are places already materialized by an aggregate or a
    // parameter. Drain it as the function-body capability code rather
    // than assembling a call record whose result type is the field type.
    if (shape.localInitializer != zc::none &&
        tree.node(ZC_ASSERT_NONNULL(shape.localInitializer)).kind ==
            ast::SyntaxKind::CallExpression) {
      auto initializerSpan =
          context.compactRange(tree.node(ZC_ASSERT_NONNULL(shape.localInitializer)).range);
      ir::CompactSpan failureSpan = initializerSpan != zc::none
                                        ? ZC_ASSERT_NONNULL(initializerSpan)
                                        : context.compactSpan(definition.source);
      return rejectHirCapability<HirModuleCandidate>(
          definition.definition, context.registries, ir::IrFailureKind::UnsupportedSourceConstruct,
          context.sourceFiles.expand(zc::mv(failureSpan)));
    }
    auto memberIndex = context.facts.members().indexOf(shape.value);
    if (memberIndex == zc::none) { return missingFact(); }
    size_t memberSlot = 0;
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    const auto& member = context.facts.members().entries()[memberSlot].value;
    if (member.node != shape.value || member.memberType != valueType ||
        member.adjustment != zc::none || !typeExists(member.receiverType, context.checkedTypes)) {
      return invalidFact();
    }
    localType = member.receiverType;
  }
  zc::Maybe<HirNodeId> noInitializer;
  zc::Maybe<ir::CompactSpan> noInitializerSpan;
  local = HirLocalBinding{HirNodeId(),
                          HirLocalId(),
                          localType,
                          zc::mv(noInitializer),
                          ZC_ASSERT_NONNULL(patternSpan),
                          zc::mv(noInitializerSpan)};
  if (!shape.returnsLocalField && !shape.returnsLocalReborrow && !shape.returnsLocalBorrow &&
      !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
      !shape.returnsDirectExistentialCall && !shape.returnsStaticLength &&
      !shape.returnsPrimitiveUnary && !shape.returnsPrimitiveBinary) {
    localReference = HirLocalReferenceExpression{HirNodeId(), HirLocalId(), valueType,
                                                 HirValueCategory::Place, valueSpanValue};
  }

  ZC_IF_SOME(initializer, shape.localInitializer) {
    ZC_IF_SOME(failure,
               collectLocalInitializer(initializer, ZC_ASSERT_NONNULL(patternSpan), localType)) {
      return zc::mv(failure);
    }
  }
  if (shape.returnsLocalField) {
    auto memberIndex = context.facts.members().indexOf(shape.value);
    auto placeIndex = context.facts.places().indexOf(shape.value);
    if (memberIndex == zc::none || placeIndex == zc::none || local == zc::none) {
      return missingFact();
    }
    size_t memberSlot = 0;
    size_t placeSlot = 0;
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
    const auto& member = context.facts.members().entries()[memberSlot].value;
    const auto& place = context.facts.places().entries()[placeSlot].value;
    const auto& root = place.root.variant();
    if (member.node != shape.value || member.receiverType != ZC_ASSERT_NONNULL(local).type ||
        member.memberType != valueType || member.adjustment != zc::none ||
        !root.is<checker::checked::OwnerLocalPlaceRoot>() ||
        root.get<checker::checked::OwnerLocalPlaceRoot>().binding !=
            ZC_ASSERT_NONNULL(localBinding) ||
        place.projections.size() != 1 ||
        !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
        place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
            member.member ||
        place.type != valueType || !place.movable) {
      return invalidFact();
    }
    localFieldProjection = HirLocalFieldProjectionExpression{
        HirNodeId(),         HirLocalId(),      member.member,
        member.receiverType, member.memberType, HirValueCategory::Place,
        valueSpanValue};
  }

  ZC_IF_SOME(failure, collectLocalWrites()) { return zc::mv(failure); }
  return collectLocalReturnOperation();
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectLocalInitializer(
    ast::NodeId initializer, ir::CompactSpan patternSpan, identity::SemanticTypeId localType) {
  auto initializerTypeIndex = context.facts.nodeTypes().indexOf(initializer);
  auto initializerSpan = context.compactRange(tree.node(initializer).range);
  if (initializerTypeIndex == zc::none || initializerSpan == zc::none) { return missingFact(); }
  size_t initializerTypeSlot = 0;
  ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
  const auto& initializerType = context.facts.nodeTypes().entries()[initializerTypeSlot].value;
  if ((!shape.returnsLocalField && !shape.returnsReceiverCall &&
       !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
       !shape.returnsDirectExistentialCall && !shape.returnsLocalBorrow &&
       !shape.returnsStaticLength && !shape.returnsPrimitiveUnary &&
       !shape.returnsPrimitiveBinary && initializerType != valueType) ||
      (!shape.returnsLocalField && !shape.returnsReceiverCall &&
       !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
       !shape.returnsDirectExistentialCall && !shape.returnsLocalBorrow &&
       !shape.returnsStaticLength && !shape.returnsPrimitiveUnary &&
       !shape.returnsPrimitiveBinary && initializerType != resultType) ||
      (shape.returnsLocalBorrow && initializerType != localType)) {
    return invalidFact();
  }
  zc::Maybe<HirNodeId> initializerNode;
  initializerNode = HirNodeId();
  zc::Maybe<ir::CompactSpan> initializerSource;
  ZC_IF_SOME(value, initializerSpan) { initializerSource = value; }
  // A materialized erasure initializer carries a single DynErase
  // coercion: the binding stores the existential (destination) type
  // while the aggregate expression keeps the concrete (source) type.
  identity::SemanticTypeId bindingType = initializerType;
  zc::Maybe<HirErasureRecord> erasure;
  for (const auto& erased : context.materializedEraseInitializers) {
    if (erased != initializer) continue;
    auto coercionIndex = context.facts.coercions().indexOf(initializer);
    if (coercionIndex == zc::none) { return missingFact(); }
    const auto& coercion =
        context.facts.coercions().entries()[ZC_ASSERT_NONNULL(coercionIndex)].value;
    if (!isSingleDynEraseAdjustment(coercion) || coercion.source != initializerType) {
      return invalidFact();
    }
    const auto& eraseStep = coercion.steps[0].variant().get<checker::checked::DynEraseStep>();
    bindingType = coercion.destination;
    erasure = HirErasureRecord{coercion.source, coercion.destination, eraseStep.impl,
                               eraseStep.interface.interface};
    break;
  }
  local = HirLocalBinding{HirNodeId(),    HirLocalId(),
                          bindingType,    zc::mv(initializerNode),
                          patternSpan,    zc::mv(initializerSource),
                          zc::mv(erasure)};
  if (!shape.returnsLocalField && !shape.returnsLocalReborrow && !shape.returnsLocalBorrow &&
      !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
      !shape.returnsDirectExistentialCall && !shape.returnsStaticLength &&
      !shape.returnsPrimitiveUnary && !shape.returnsPrimitiveBinary) {
    ir::CompactSpan referenceSpan = valueSpanValue;
    if (shape.returnsReceiverCall) {
      const auto& sourceCall = tree.node(shape.value);
      const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeId receiverNode(
          tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
      auto receiverSpan = context.compactRange(tree.node(receiverNode).range);
      if (receiverSpan == zc::none) { return missingFact(); }
      referenceSpan = ZC_ASSERT_NONNULL(receiverSpan);
    }
    localReference = HirLocalReferenceExpression{HirNodeId(), HirLocalId(), bindingType,
                                                 HirValueCategory::Place, zc::mv(referenceSpan)};
  }
  if (isScalarLiteral(tree.node(initializer).kind)) {
    auto literalIndex = context.facts.literals().indexOf(initializer);
    if (literalIndex == zc::none) { return missingFact(); }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& sourceLiteral = context.facts.literals().entries()[literalSlot].value;
    if (sourceLiteral.type != initializerType ||
        !context.spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
      return invalidFact();
    }
    literal = sourceLiteral.literal.clone();
  } else if (tree.node(initializer).kind == ast::SyntaxKind::MemberExpression &&
             static_cast<ast::MemberAccessKind>(
                 tree.node(initializer).payload.words[ast::kMemberExpressionAccessWord]) ==
                 ast::MemberAccessKind::Qualified) {
    // A qualified enum variant access (`Color::Red`) produces a scalar
    // literal fact (the discriminant) in the body checker, so the
    // receiver-call path lowers it exactly like a scalar literal.
    auto literalIndex = context.facts.literals().indexOf(initializer);
    if (literalIndex == zc::none) { return missingFact(); }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& sourceLiteral = context.facts.literals().entries()[literalSlot].value;
    if (sourceLiteral.type != initializerType ||
        !context.spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
      return invalidFact();
    }
    literal = sourceLiteral.literal.clone();
  } else if (tree.node(initializer).kind == ast::SyntaxKind::ArrayLiteral) {
    // Array literal initializer: the body checker produces an
    // ArrayAggregate fact. Validate the fact and the element literals;
    // the aggregate itself is not lowered to a HIR expression because
    // the return value is a folded constant index read.
    auto aggregateIndex = context.facts.aggregates().indexOf(initializer);
    if (aggregateIndex == zc::none) { return missingFact(); }
    size_t aggregateSlot = 0;
    ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
    const auto& sourceAggregate = context.facts.aggregates().entries()[aggregateSlot].value;
    if (sourceAggregate.node != initializer ||
        !sourceAggregate.kind.variant().is<checker::checked::ArrayAggregate>() ||
        sourceAggregate.resultType != initializerType ||
        !context.spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
      return invalidFact();
    }
    for (const auto& sourceElement : sourceAggregate.elements) {
      if (sourceElement.field != zc::none ||
          sourceElement.sourceType != sourceElement.destinationType ||
          sourceElement.adjustment != zc::none) {
        return invalidFact();
      }
      auto elementLiteral = context.facts.literals().indexOf(sourceElement.sourceNode);
      if (elementLiteral == zc::none) { return missingFact(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
      const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
      if (literalFact.type != sourceElement.destinationType) { return invalidFact(); }
    }
  } else if (tree.node(initializer).kind == ast::SyntaxKind::StructLiteralExpr ||
             isEnumConstructionCall(tree, initializer)) {
    auto aggregateIndex = context.facts.aggregates().indexOf(initializer);
    if (aggregateIndex == zc::none) { return missingFact(); }
    size_t aggregateSlot = 0;
    ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
    const auto& sourceAggregate = context.facts.aggregates().entries()[aggregateSlot].value;
    if (sourceAggregate.node != initializer ||
        !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
        sourceAggregate.resultType != initializerType ||
        !context.spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
      return invalidFact();
    }
    // The pure aggregate field-return and by-value aggregate-call
    // native slices admit i32 and i64 stored fields; every other
    // element type keeps the owning definition on the per-definition
    // capability drain (ZOM4099). The whole-aggregate return and the
    // field-overwrite arms accept a mixed-type aggregate through their
    // own construction and are not restricted here.
    if ((shape.returnsLocalField && shape.localWrites.size == 0) ||
        shape.returnsDirectAggregateCall) {
      for (const auto& sourceElement : sourceAggregate.elements) {
        if (!isI32SemanticType(context.checkedTypes, sourceElement.destinationType) &&
            !isI64SemanticType(context.checkedTypes, sourceElement.destinationType)) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, context.registries,
              ir::IrFailureKind::UnsupportedSourceConstruct,
              context.sourceFiles.expand(ZC_ASSERT_NONNULL(initializerSpan)));
        }
      }
    }
    zc::Vector<HirNominalAggregateElement> elements;
    for (const auto& sourceElement : sourceAggregate.elements) {
      if (sourceElement.field == zc::none ||
          sourceElement.sourceType != sourceElement.destinationType ||
          sourceElement.adjustment != zc::none) {
        return invalidFact();
      }
      auto elementLiteral = context.facts.literals().indexOf(sourceElement.sourceNode);
      auto elementSpan = context.compactRange(tree.node(sourceElement.sourceNode).range);
      if (elementLiteral == zc::none || elementSpan == zc::none) { return missingFact(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
      const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
      if (literalFact.type != sourceElement.destinationType ||
          !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
        return invalidFact();
      }
      ZC_IF_SOME(field, sourceElement.field) {
        elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                                literalFact.literal.clone(),
                                                ZC_ASSERT_NONNULL(elementSpan)});
      }
    }
    aggregate = HirNominalAggregateExpression{
        HirNodeId(),
        sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
        initializerType,
        zc::mv(elements),
        HirValueCategory::Value,
        ZC_ASSERT_NONNULL(initializerSpan)};
    aggregateIsEnumConstruction = isEnumConstructionCall(tree, initializer);
  } else if (shape.returnsDirectExistentialCall &&
             tree.node(initializer).kind == ast::SyntaxKind::CallExpression) {
    if (ZC_ASSERT_NONNULL(local).erasure != zc::none) return unsupportedBody();
    // The existential-call initializer is a direct call returning the
    // existential type. The call already produces the fat-pointer
    // carrier, so no erasure coercion is needed.
    const auto& initCallNode = tree.node(initializer);
    const ast::NodeId initCalleeNode(initCallNode.payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList initTypeArguments{
        initCallNode.payload.words[ast::kCallExpressionTypeArgsFirstWord],
        initCallNode.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList initArguments{initCallNode.payload.words[ast::kCallExpressionArgsFirstWord],
                                      initCallNode.payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(initCalleeNode) ||
        tree.node(initCalleeNode).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(initTypeArguments) || !initTypeArguments.empty() ||
        !tree.contains(initArguments) || tree.list(initArguments).size() != 0) {
      return invalidFact();
    }
    auto initCallIndex = context.facts.calls().indexOf(initializer);
    auto initCalleeTypeIndex = context.facts.nodeTypes().indexOf(initCalleeNode);
    auto initCallKey = context.checkedNodeKey(tree, initializer);
    if (initCallIndex == zc::none || initCalleeTypeIndex == zc::none || initCallKey == zc::none) {
      return missingFact();
    }
    auto initDispatchIndex = context.findDispatchFact(ZC_ASSERT_NONNULL(initCallKey));
    auto initCallee = resolvedDefinition(context.bound.bindings(), initCalleeNode);
    if (initDispatchIndex == zc::none || initCallee == zc::none) { return missingFact(); }
    size_t initCallSlot = 0;
    size_t initCalleeTypeSlot = 0;
    size_t initDispatchSlot = 0;
    ZC_IF_SOME(index, initCallIndex) { initCallSlot = index; }
    ZC_IF_SOME(index, initCalleeTypeIndex) { initCalleeTypeSlot = index; }
    ZC_IF_SOME(index, initDispatchIndex) { initDispatchSlot = index; }
    const auto& initCheckedCall = context.facts.calls().entries()[initCallSlot].value;
    const auto& initInvocation = initCheckedCall.invocation;
    const auto& initSelected = initInvocation.selected.variant();
    const auto& initDispatch = context.dispatchRows[initDispatchSlot];
    const auto& initTarget = initDispatch.fact.target.variant();
    const auto& initTransform = initDispatch.fact.resultTransform.variant();
    if (!initSelected.is<checker::checked::DirectCallable>() ||
        initSelected.get<checker::checked::DirectCallable>().callee !=
            ZC_ASSERT_NONNULL(initCallee) ||
        initInvocation.calleeType !=
            context.facts.nodeTypes().entries()[initCalleeTypeSlot].value ||
        initInvocation.resultType != initializerType || initInvocation.receiver != zc::none ||
        initInvocation.receiverMode != zc::none || initInvocation.receiverAdjustment != zc::none ||
        initInvocation.arguments.size() != 0 || initInvocation.substitutions != zc::none ||
        initInvocation.witnesses != zc::none || initInvocation.raises != zc::none ||
        !context.spanMatches(initCheckedCall.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
        !initTarget.is<checker::dispatch::DirectTarget>() ||
        initTarget.get<checker::dispatch::DirectTarget>().callee != ZC_ASSERT_NONNULL(initCallee) ||
        !initTransform.is<checker::dispatch::IdentityResultTransform>() ||
        initDispatch.fact.receiver != zc::none || initDispatch.fact.arguments.size() != 0 ||
        initDispatch.fact.substitutions != zc::none || initDispatch.fact.witnesses != zc::none ||
        initDispatch.fact.raises != zc::none ||
        !context.spanMatches(initDispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
        !isExistentialSemanticType(context.checkedTypes, initializerType)) {
      return invalidFact();
    }
    zc::Vector<HirDirectCallArgument> noArgs;
    initializerCall = HirDirectCallExpression{HirNodeId(),
                                              ZC_ASSERT_NONNULL(initCallee),
                                              initInvocation.calleeType,
                                              initializerType,
                                              zc::mv(noArgs),
                                              zc::none,
                                              zc::none,
                                              ZC_ASSERT_NONNULL(initializerSpan)};
  } else if (tree.node(initializer).kind == ast::SyntaxKind::IdentExpr) {
    auto parameter = resolvedCallableParameter(context.bound.bindings(), initializer);
    if (parameter == zc::none) { return missingFact(); }
    ZC_IF_SOME(handle, parameter) {
      auto authority = context.registries.callableParameter(handle);
      if (authority == zc::none) { return missingFact(); }
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key() && candidate.type == initializerType) { matches = true; }
        }
        if (!matches) { return invalidFact(); }
        parameterReference = HirParameterReferenceExpression{
            HirNodeId(), entry.key().clone(), initializerType, HirValueCategory::Place,
            ZC_ASSERT_NONNULL(initializerSpan)};
      }
    }
  }
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
