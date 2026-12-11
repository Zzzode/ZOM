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

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectParameterFieldReturn() {
  const ast::NodeId object(tree.node(shape.value).payload.words[ast::kMemberExpressionObjectWord]);
  auto objectTypeIndex = context.facts.nodeTypes().indexOf(object);
  auto memberIndex = context.facts.members().indexOf(shape.value);
  auto placeIndex = context.facts.places().indexOf(shape.value);
  if (objectTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none) {
    return missingFact();
  }
  size_t objectTypeSlot = 0;
  size_t memberSlot = 0;
  size_t placeSlot = 0;
  ZC_IF_SOME(index, objectTypeIndex) { objectTypeSlot = index; }
  ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
  ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
  const auto& member = context.facts.members().entries()[memberSlot].value;
  const auto& place = context.facts.places().entries()[placeSlot].value;
  const auto& root = place.root.variant();
  const auto objectType = context.facts.nodeTypes().entries()[objectTypeSlot].value;
  const auto lookup = context.checkedTypes.get(objectType);
  if (context.facts.captures().entries().size() != 0 &&
      root.is<checker::checked::DereferencePlaceRoot>() && lookup.is<type::SemanticTypeLookup>() &&
      lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ReferenceTypeData>()) {
    return unsupportedBody();
  }
  if (member.node != shape.value || member.memberType != valueType ||
      member.adjustment != zc::none || objectType != member.receiverType ||
      place.type != valueType || !place.movable ||
      !root.is<checker::checked::CallableParameterPlaceRoot>() || place.projections.size() != 1 ||
      !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
      place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
          member.member ||
      !typeExists(member.receiverType, context.checkedTypes)) {
    return invalidFact();
  }
  const auto& parameterRoot = root.get<checker::checked::CallableParameterPlaceRoot>();
  auto rootAuthority = context.registries.callableParameter(parameterRoot.parameter);
  if (rootAuthority == zc::none) { return invalidFact(); }
  ZC_IF_SOME(entry, rootAuthority) {
    bool matches = false;
    for (const auto& candidate : parameters) {
      if (candidate.key == entry.key() && candidate.type == member.receiverType) { matches = true; }
    }
    if (!matches) { return invalidFact(); }
    // A by-value struct parameter is a nominal, not a reference.
    auto parameterLookup = context.checkedTypes.get(member.receiverType);
    if (!parameterLookup.is<type::SemanticTypeLookup>() ||
        !parameterLookup.get<type::SemanticTypeLookup>()
             .data()
             .is<type::semantic::NominalTypeData>()) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     context.sourceFiles.expand(valueSpanValue));
    }
    parameterFieldProjection = HirParameterFieldProjectionExpression{
        HirNodeId(), entry.key().clone(),     member.receiverType, member.member,
        valueType,   HirValueCategory::Place, valueSpanValue};
    byValueParameterField = true;
  }
  return zc::none;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectReceiverFieldReturn() {
  const ast::NodeId object(tree.node(shape.value).payload.words[ast::kMemberExpressionObjectWord]);
  auto thisTypeIndex = context.facts.nodeTypes().indexOf(object);
  auto memberIndex = context.facts.members().indexOf(shape.value);
  auto placeIndex = context.facts.places().indexOf(shape.value);
  if (thisTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none ||
      methodReceiver == zc::none) {
    return missingFact();
  }
  size_t thisTypeSlot = 0;
  size_t memberSlot = 0;
  size_t placeSlot = 0;
  ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
  ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
  ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
  const auto& receiver = ZC_ASSERT_NONNULL(methodReceiver);
  const auto& member = context.facts.members().entries()[memberSlot].value;
  const auto& place = context.facts.places().entries()[placeSlot].value;
  const auto& root = place.root.variant();
  if (member.node != shape.value || member.memberType != valueType ||
      member.adjustment != zc::none ||
      context.facts.nodeTypes().entries()[thisTypeSlot].value != receiver.type ||
      place.type != valueType || !place.movable ||
      !root.is<checker::checked::CallableParameterPlaceRoot>() || place.projections.size() != 1 ||
      !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
      place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
          member.member ||
      !typeExists(member.receiverType, context.checkedTypes)) {
    return invalidFact();
  }
  auto rootAuthority = context.registries.callableParameter(
      root.get<checker::checked::CallableParameterPlaceRoot>().parameter);
  if (rootAuthority == zc::none || ZC_ASSERT_NONNULL(rootAuthority).key() != receiver.key) {
    return invalidFact();
  }
  auto receiverLookup = context.checkedTypes.get(receiver.type);
  if (!receiverLookup.is<type::SemanticTypeLookup>()) { return invalidFact(); }
  const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
  // A Move receiver parameter is the by-value self nominal; a borrowed
  // receiver is a reference whose referent is the field's receiver type.
  const bool moveReceiverParam = receiverData.is<type::semantic::NominalTypeData>();
  if (moveReceiverParam) {
    if (receiver.type != member.receiverType) { return invalidFact(); }
  } else if (!receiverData.is<type::semantic::ReferenceTypeData>() ||
             receiverData.get<type::semantic::ReferenceTypeData>().referent !=
                 member.receiverType) {
    return invalidFact();
  }
  parameterFieldProjection = HirParameterFieldProjectionExpression{
      HirNodeId(), receiver.key.clone(),    member.receiverType, member.member,
      valueType,   HirValueCategory::Place, valueSpanValue};
  if (shape.writesReceiverField) {
    if (!moveReceiverParam && (receiverData.get<type::semantic::ReferenceTypeData>().mutability ==
                               type::semantic::Mutability::Mutable) != true) {
      return invalidFact();
    }
    auto writeLiteralIndex = context.facts.literals().indexOf(shape.receiverWriteValue);
    auto writeNodeTypeIndex = context.facts.nodeTypes().indexOf(shape.receiverWriteValue);
    auto writeStatementSpan = context.compactRange(tree.node(shape.receiverWriteStatement).range);
    auto writeValueSpan = context.compactRange(tree.node(shape.receiverWriteValue).range);
    if (writeLiteralIndex == zc::none || writeNodeTypeIndex == zc::none ||
        writeStatementSpan == zc::none || writeValueSpan == zc::none) {
      return missingFact();
    }
    size_t writeLiteralSlot = 0;
    size_t writeTypeSlot = 0;
    ZC_IF_SOME(index, writeLiteralIndex) { writeLiteralSlot = index; }
    ZC_IF_SOME(index, writeNodeTypeIndex) { writeTypeSlot = index; }
    const auto& writeLiteral = context.facts.literals().entries()[writeLiteralSlot].value;
    if (writeLiteral.type != valueType ||
        context.facts.nodeTypes().entries()[writeTypeSlot].value != valueType ||
        !context.spanMatches(writeLiteral.sourceSpan, ZC_ASSERT_NONNULL(writeValueSpan))) {
      return invalidFact();
    }
    parameterFieldWrite = HirParameterFieldWriteStatement{HirNodeId(),
                                                          receiver.key.clone(),
                                                          member.receiverType,
                                                          member.member,
                                                          valueType,
                                                          HirNodeId(),
                                                          ZC_ASSERT_NONNULL(writeStatementSpan),
                                                          ZC_ASSERT_NONNULL(writeValueSpan)};
    parameterFieldWriteLiteral = writeLiteral.literal.clone();
  }
  // A field READ copies the projected value out through the receiver
  // pointer and is sound for both shared and mutable receivers. The write
  // arm above is the only mutability gate on this shape.
  return zc::none;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectReceiverSelfCall() {
  // Shared-receiver self-call: `return this.<method>();` forwards the
  // implicit receiver parameter to a zero-argument method of the same
  // owner. Unlike the owner-local receiver call there is no binding and
  // no aggregate; the receiver is a header parameter and the adjustment
  // is a shared reborrow rather than a fresh borrow temporary.
  const ast::NodeId callNode = shape.value;
  const ast::NodeId calleeNode(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList selfTypeArguments{
      tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsFirstWord],
      tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList selfArguments{
      tree.node(callNode).payload.words[ast::kCallExpressionArgsFirstWord],
      tree.node(callNode).payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(calleeNode) ||
      tree.node(calleeNode).kind != ast::SyntaxKind::MemberExpression ||
      static_cast<ast::MemberAccessKind>(
          tree.node(calleeNode).payload.words[ast::kMemberExpressionAccessWord]) !=
          ast::MemberAccessKind::Dot ||
      !tree.contains(selfTypeArguments) || !selfTypeArguments.empty() ||
      !tree.contains(selfArguments) || !selfArguments.empty()) {
    return invalidFact();
  }
  const ast::NodeId selfNode(tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
  auto thisTypeIndex = context.facts.nodeTypes().indexOf(selfNode);
  auto memberIndex = context.facts.members().indexOf(calleeNode);
  auto checkedCallIndex = context.facts.calls().indexOf(callNode);
  auto callKey = context.checkedNodeKey(tree, callNode);
  auto callSpan = context.compactRange(tree.node(callNode).range);
  auto dispatchIndex =
      callKey == zc::none ? zc::none : context.findDispatchFact(ZC_ASSERT_NONNULL(callKey));
  if (!tree.contains(selfNode) || tree.node(selfNode).kind != ast::SyntaxKind::ThisExpr ||
      thisTypeIndex == zc::none || memberIndex == zc::none || checkedCallIndex == zc::none ||
      callKey == zc::none || dispatchIndex == zc::none || callSpan == zc::none ||
      methodReceiver == zc::none) {
    return missingFact();
  }
  size_t thisTypeSlot = 0;
  size_t memberSlot = 0;
  size_t checkedCallSlot = 0;
  size_t dispatchSlot = 0;
  ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
  ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
  ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
  ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
  const auto& receiver = ZC_ASSERT_NONNULL(methodReceiver);
  const auto& member = context.facts.members().entries()[memberSlot].value;
  const auto& invocation = context.facts.calls().entries()[checkedCallSlot].value.invocation;
  const auto& selected = invocation.selected.variant();
  const auto& dispatch = context.dispatchRows[dispatchSlot];
  const auto& target = dispatch.fact.target.variant();
  const auto& transform = dispatch.fact.resultTransform.variant();
  bool dispatchOwnerMatches = false;
  ZC_IF_SOME(owner, dispatch.owner) { dispatchOwnerMatches = owner == definition.definition; }
  // A self-call resolves to either a concrete method or a devirtualized
  // impl method; both lower through the same direct-call carrier.
  const auto selfSelectedMethod = [&]() -> identity::DefId {
    if (selected.is<checker::checked::ConcreteMethodCallable>()) {
      return selected.get<checker::checked::ConcreteMethodCallable>().method;
    }
    return selected.get<checker::checked::ImplMethodCallable>().method;
  };
  const auto selfTargetMethod = [&]() -> identity::DefId {
    if (target.is<checker::dispatch::ConcreteMethodTarget>()) {
      return target.get<checker::dispatch::ConcreteMethodTarget>().method;
    }
    return target.get<checker::dispatch::ImplMethodTarget>().method;
  };
  if (context.facts.nodeTypes().entries()[thisTypeSlot].value != receiver.type ||
      !(selected.is<checker::checked::ConcreteMethodCallable>() ||
        selected.is<checker::checked::ImplMethodCallable>()) ||
      selfSelectedMethod() != member.member ||
      !(target.is<checker::dispatch::ConcreteMethodTarget>() ||
        target.is<checker::dispatch::ImplMethodTarget>()) ||
      selfTargetMethod() != member.member ||
      !transform.is<checker::dispatch::IdentityResultTransform>() || member.node != calleeNode ||
      member.receiverType != receiver.type || member.memberType != invocation.calleeType ||
      member.adjustment != zc::none || invocation.successType != valueType ||
      invocation.resultType != valueType || invocation.arguments.size() != 0 ||
      invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
      invocation.raises != zc::none || !dispatchOwnerMatches ||
      dispatch.fact.receiver == zc::none || dispatch.fact.arguments.size() != 0 ||
      dispatch.fact.successType != valueType || dispatch.fact.resultType != valueType ||
      dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
      dispatch.fact.raises != zc::none ||
      !context.spanMatches(context.facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                           ZC_ASSERT_NONNULL(callSpan)) ||
      !context.spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
    return invalidFact();
  }
  ZC_IF_SOME(callReceiver, invocation.receiver) {
    ZC_IF_SOME(mode, invocation.receiverMode) {
      ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
        if (callReceiver.sourceNode != selfNode || callReceiver.sourceType != receiver.type ||
            callReceiver.parameterType != receiver.type || callReceiver.adjustment != zc::none ||
            mode != checker::checked::ReceiverMode::Shared || adjustment.source != receiver.type ||
            adjustment.destination != receiver.type || adjustment.steps.size() != 1 ||
            adjustment.steps[0] != checker::checked::ReceiverAdjustmentStep::ReborrowShared) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, context.registries,
              ir::IrFailureKind::UnsupportedSourceConstruct,
              context.sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
        }
        zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
        steps.add(checker::checked::ReceiverAdjustmentStep::ReborrowShared);
        zc::Vector<HirDirectCallArgument> callArguments;
        receiverSelfCall = HirReceiverCallExpression{HirNodeId(),
                                                     HirNodeId(),
                                                     member.member,
                                                     invocation.calleeType,
                                                     receiver.type,
                                                     receiver.type,
                                                     mode,
                                                     zc::mv(steps),
                                                     invocation.resultType,
                                                     zc::mv(callArguments),
                                                     ZC_ASSERT_NONNULL(callSpan),
                                                     zc::Maybe<identity::DefId>()};
      }
    }
  }
  if (receiverSelfCall == zc::none) { return missingFact(); }
  return zc::none;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectReceiverFieldArithmetic() {
  // Receiver-field arithmetic: `return this.<field> OP <literal>;`
  // (or the mirrored operand order). The binary result type is the field
  // type. The field operand reuses the receiver-field projection facts;
  // the literal operand consumes its checked literal fact and the binary
  // its checked primitive-arithmetic call fact. Both shared and mutable
  // receivers are admitted: the body only reads the field, so the
  // receiver mutability does not affect the arithmetic lowering.
  const bool fieldIsLeft = !shape.comparisonLeftIsLiteral;
  const ast::NodeId fieldNode = fieldIsLeft ? shape.comparisonLeft : shape.comparisonRight;
  const ast::NodeId literalNode = fieldIsLeft ? shape.comparisonRight : shape.comparisonLeft;
  const ast::NodeId fieldObject(
      tree.node(fieldNode).payload.words[ast::kMemberExpressionObjectWord]);
  auto thisTypeIndex = context.facts.nodeTypes().indexOf(fieldObject);
  auto memberIndex = context.facts.members().indexOf(fieldNode);
  auto placeIndex = context.facts.places().indexOf(fieldNode);
  auto binaryCallIndex = context.facts.calls().indexOf(shape.value);
  auto literalIndex = context.facts.literals().indexOf(literalNode);
  auto literalTypeIndex = context.facts.nodeTypes().indexOf(literalNode);
  auto fieldSpan = context.compactRange(tree.node(fieldNode).range);
  auto literalSpan = context.compactRange(tree.node(literalNode).range);
  if (thisTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none ||
      binaryCallIndex == zc::none || literalIndex == zc::none || literalTypeIndex == zc::none ||
      fieldSpan == zc::none || literalSpan == zc::none || methodReceiver == zc::none) {
    return missingFact();
  }
  size_t thisTypeSlot = 0;
  size_t memberSlot = 0;
  size_t placeSlot = 0;
  size_t binaryCallSlot = 0;
  size_t literalSlot = 0;
  size_t literalTypeSlot = 0;
  ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
  ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
  ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
  ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
  ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
  ZC_IF_SOME(index, literalTypeIndex) { literalTypeSlot = index; }
  const auto& receiver = ZC_ASSERT_NONNULL(methodReceiver);
  const auto& member = context.facts.members().entries()[memberSlot].value;
  const auto& place = context.facts.places().entries()[placeSlot].value;
  const auto& root = place.root.variant();
  const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
  const auto& binaryCallFact = context.facts.calls().entries()[binaryCallSlot].value;
  const auto& binaryCall = binaryCallFact.invocation;
  const auto& binarySelected = binaryCall.selected.variant();
  const auto operation =
      binarySelected.is<checker::checked::PrimitiveCallable>()
          ? zc::Maybe<checker::PrimitiveOperation>(
                binarySelected.get<checker::checked::PrimitiveCallable>().operation)
          : zc::Maybe<checker::PrimitiveOperation>(zc::none);
  bool operationIsArithmetic = false;
  ZC_IF_SOME(op, operation) {
    if (isScalarComparisonOperation(op)) return unsupportedBody();
    operationIsArithmetic = isScalarArithmeticOperation(op);
  }
  if (member.node != fieldNode || member.memberType != valueType || member.adjustment != zc::none ||
      context.facts.nodeTypes().entries()[thisTypeSlot].value != receiver.type ||
      place.type != valueType || !place.movable ||
      !root.is<checker::checked::CallableParameterPlaceRoot>() || place.projections.size() != 1 ||
      !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
      place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
          member.member ||
      !typeExists(member.receiverType, context.checkedTypes) || literalFact.node != literalNode ||
      literalFact.type != valueType ||
      context.facts.nodeTypes().entries()[literalTypeSlot].value != valueType ||
      binaryCallFact.node != shape.value || !operationIsArithmetic ||
      binaryCall.calleeType != valueType || binaryCall.receiver != zc::none ||
      binaryCall.receiverMode != zc::none || binaryCall.receiverAdjustment != zc::none ||
      binaryCall.arguments.size() != 2 ||
      binaryCall.arguments[0].sourceNode != shape.comparisonLeft ||
      binaryCall.arguments[0].sourceType != valueType ||
      binaryCall.arguments[1].sourceNode != shape.comparisonRight ||
      binaryCall.arguments[1].sourceType != valueType || binaryCall.successType != valueType ||
      binaryCall.resultType != valueType || binaryCall.substitutions != zc::none ||
      binaryCall.witnesses != zc::none || binaryCall.raises != zc::none) {
    return invalidFact();
  }
  auto rootAuthority = context.registries.callableParameter(
      root.get<checker::checked::CallableParameterPlaceRoot>().parameter);
  if (rootAuthority == zc::none || ZC_ASSERT_NONNULL(rootAuthority).key() != receiver.key) {
    return invalidFact();
  }
  auto receiverLookup = context.checkedTypes.get(receiver.type);
  if (!receiverLookup.is<type::SemanticTypeLookup>()) return invalidFact();
  const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
  if (receiverData.is<type::semantic::NominalTypeData>() && receiver.type == member.receiverType) {
    return unsupportedBody();
  }
  if (!receiverData.is<type::semantic::ReferenceTypeData>() ||
      receiverData.get<type::semantic::ReferenceTypeData>().referent != member.receiverType) {
    return invalidFact();
  }
  auto fieldProjection = HirParameterFieldProjectionExpression{
      HirNodeId(), receiver.key.clone(),    member.receiverType,         member.member,
      valueType,   HirValueCategory::Place, ZC_ASSERT_NONNULL(fieldSpan)};
  receiverFieldArithmetic = PendingReceiverFieldArithmetic{zc::mv(fieldProjection),
                                                           literalFact.literal.clone(),
                                                           valueType,
                                                           ZC_ASSERT_NONNULL(operation),
                                                           ZC_ASSERT_NONNULL(literalSpan),
                                                           ZC_ASSERT_NONNULL(fieldSpan),
                                                           valueSpanValue,
                                                           fieldIsLeft,
                                                           fieldNode,
                                                           literalNode,
                                                           shape.value};
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
