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

HirFactCollection HirBuildContext::CallableBodyCollector::collectDynamicFieldCall() {
  zc::Maybe<PendingDynFieldAccessReturn> dynFieldAccessReturn;
  // Three-statement dyn field-access shape:
  // `let zoo = Zoo { animal: Dog { .. } }; let a: dyn I = zoo.animal;
  //  return a.m();`
  // The aggregate carries a concrete-to-existential erasure on its
  // dyn-typed field; the field read copies the fat-pointer carrier into
  // the second local; the method call dispatches indirectly through the
  // vtable.
  const auto& block = tree.node(shape.body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size != 3) { return missingFact(); }
  const ast::NodeId aggregateLetStmt = tree.list(statements)[0];
  const ast::NodeId fieldReadLetStmt = tree.list(statements)[1];
  auto aggregateDeclarator = localDeclarator(tree, aggregateLetStmt);
  auto fieldReadDeclarator = localDeclarator(tree, fieldReadLetStmt);
  if (aggregateDeclarator == zc::none || fieldReadDeclarator == zc::none) { return missingFact(); }
  ast::NodeId aggregateDecl;
  ZC_IF_SOME(v, aggregateDeclarator) { aggregateDecl = v; }
  ast::NodeId fieldReadDecl;
  ZC_IF_SOME(v, fieldReadDeclarator) { fieldReadDecl = v; }
  const ast::NodeId aggregatePattern(
      tree.node(aggregateDecl).payload.words[ast::kVariableDeclaratorPatternWord]);
  const ast::NodeId aggregateInit(
      tree.node(aggregateDecl).payload.words[ast::kVariableDeclaratorInitWord]);
  const ast::NodeId fieldReadPattern(
      tree.node(fieldReadDecl).payload.words[ast::kVariableDeclaratorPatternWord]);
  const ast::NodeId fieldReadInit(
      tree.node(fieldReadDecl).payload.words[ast::kVariableDeclaratorInitWord]);
  auto aggregateBinding =
      ownerLocalBindingForPattern(context.bound.definitions(), aggregatePattern, tree);
  auto fieldReadBinding =
      ownerLocalBindingForPattern(context.bound.definitions(), fieldReadPattern, tree);
  if (aggregateBinding == zc::none || fieldReadBinding == zc::none) { return missingFact(); }
  auto aggregateLetSpan = context.compactRange(tree.node(aggregateLetStmt).range);
  auto aggregateInitSpan = context.compactRange(tree.node(aggregateInit).range);
  auto fieldReadLetSpan = context.compactRange(tree.node(fieldReadLetStmt).range);
  auto fieldReadInitSpan = context.compactRange(tree.node(fieldReadInit).range);
  if (aggregateLetSpan == zc::none || aggregateInitSpan == zc::none ||
      fieldReadLetSpan == zc::none || fieldReadInitSpan == zc::none) {
    return missingFact();
  }
  auto aggregateTypeIndex = context.facts.nodeTypes().indexOf(aggregateInit);
  auto fieldReadTypeIndex = context.facts.nodeTypes().indexOf(fieldReadInit);
  if (aggregateTypeIndex == zc::none || fieldReadTypeIndex == zc::none) { return missingFact(); }
  size_t aggregateTypeSlot = 0;
  size_t fieldReadTypeSlot = 0;
  ZC_IF_SOME(index, aggregateTypeIndex) { aggregateTypeSlot = index; }
  ZC_IF_SOME(index, fieldReadTypeIndex) { fieldReadTypeSlot = index; }
  const auto aggregateType = context.facts.nodeTypes().entries()[aggregateTypeSlot].value;
  const auto fieldReadType = context.facts.nodeTypes().entries()[fieldReadTypeSlot].value;
  if (!typeExists(aggregateType, context.checkedTypes) ||
      !typeExists(fieldReadType, context.checkedTypes)) {
    return invalidFact();
  }
  // Build the aggregate with per-field erasure.
  auto aggregateIndex = context.facts.aggregates().indexOf(aggregateInit);
  if (aggregateIndex == zc::none) { return missingFact(); }
  size_t aggregateSlot = 0;
  ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
  const auto& sourceAggregate = context.facts.aggregates().entries()[aggregateSlot].value;
  if (sourceAggregate.node != aggregateInit ||
      !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
      sourceAggregate.resultType != aggregateType ||
      !context.spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(aggregateInitSpan))) {
    return invalidFact();
  }
  zc::Vector<HirNominalAggregateElement> elements;
  for (const auto& sourceElement : sourceAggregate.elements) {
    if (sourceElement.field == zc::none) { return invalidFact(); }
    auto elementSpan = context.compactRange(tree.node(sourceElement.sourceNode).range);
    if (elementSpan == zc::none) { return missingFact(); }
    zc::Maybe<HirErasureRecord> elementErasure;
    zc::Vector<HirConcreteAggregateElement> concreteElements;
    zc::Maybe<checker::checked::CanonicalConstValue> elementValue;
    if (sourceElement.sourceType != sourceElement.destinationType) {
      if (sourceElement.adjustment == zc::none ||
          !isSingleDynEraseAdjustment(ZC_ASSERT_NONNULL(sourceElement.adjustment))) {
        return invalidFact();
      }
      const auto& adj = ZC_ASSERT_NONNULL(sourceElement.adjustment);
      if (adj.site != checker::checked::CoercionSite::AggregateField ||
          adj.source != sourceElement.sourceType ||
          adj.destination != sourceElement.destinationType) {
        return invalidFact();
      }
      const auto& eraseStep = adj.steps[0].variant().get<checker::checked::DynEraseStep>();
      auto innerIdx = context.facts.aggregates().indexOf(sourceElement.sourceNode);
      if (innerIdx == zc::none) { return missingFact(); }
      size_t innerSlot = 0;
      ZC_IF_SOME(index, innerIdx) { innerSlot = index; }
      const auto& inner = context.facts.aggregates().entries()[innerSlot].value;
      if (!inner.kind.variant().is<checker::checked::NominalAggregate>()) { return invalidFact(); }
      const auto& innerNominal = inner.kind.variant().get<checker::checked::NominalAggregate>();
      elementErasure = HirErasureRecord{adj.source, adj.destination, eraseStep.impl,
                                        eraseStep.interface.interface, innerNominal.definition};
      for (const auto& ie : inner.elements) {
        auto litIdx = context.facts.literals().indexOf(ie.sourceNode);
        if (litIdx == zc::none) { return missingFact(); }
        size_t litSlot = 0;
        ZC_IF_SOME(index, litIdx) { litSlot = index; }
        const auto& lit = context.facts.literals().entries()[litSlot].value;
        ZC_IF_SOME(f, ie.field) {
          concreteElements.add(HirConcreteAggregateElement{f, lit.type, lit.literal.clone()});
        }
      }
      elementValue = checker::checked::CanonicalConstValue::null();
    } else {
      if (sourceElement.adjustment != zc::none) { return invalidFact(); }
      auto elementLiteral = context.facts.literals().indexOf(sourceElement.sourceNode);
      if (elementLiteral == zc::none) { return missingFact(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
      const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
      if (literalFact.type != sourceElement.destinationType ||
          !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
        return invalidFact();
      }
      elementValue = literalFact.literal.clone();
    }
    ZC_IF_SOME(field, sourceElement.field) {
      elements.add(HirNominalAggregateElement{
          field, sourceElement.destinationType, zc::mv(ZC_ASSERT_NONNULL(elementValue)),
          ZC_ASSERT_NONNULL(elementSpan), zc::mv(elementErasure), zc::mv(concreteElements)});
    }
  }
  HirNominalAggregateExpression aggregateExpr{
      HirNodeId(),
      sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
      aggregateType,
      zc::mv(elements),
      HirValueCategory::Value,
      ZC_ASSERT_NONNULL(aggregateInitSpan)};
  // Build the field projection (zoo.animal).
  auto memberIndex = context.facts.members().indexOf(fieldReadInit);
  auto placeIndex = context.facts.places().indexOf(fieldReadInit);
  if (memberIndex == zc::none || placeIndex == zc::none) { return missingFact(); }
  size_t memberSlot = 0;
  size_t placeSlot = 0;
  ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
  ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
  const auto& projMember = context.facts.members().entries()[memberSlot].value;
  const auto& projPlace = context.facts.places().entries()[placeSlot].value;
  const auto& projRoot = projPlace.root.variant();
  if (projMember.node != fieldReadInit || projMember.receiverType != aggregateType ||
      projMember.memberType != fieldReadType || projMember.adjustment != zc::none ||
      !projRoot.is<checker::checked::OwnerLocalPlaceRoot>() ||
      projRoot.get<checker::checked::OwnerLocalPlaceRoot>().binding !=
          ZC_ASSERT_NONNULL(aggregateBinding) ||
      projPlace.projections.size() != 1 ||
      !projPlace.projections[0].variant().is<checker::checked::FieldProjection>() ||
      projPlace.projections[0].variant().get<checker::checked::FieldProjection>().field !=
          projMember.member ||
      projPlace.type != fieldReadType || !projPlace.movable) {
    return invalidFact();
  }
  HirLocalFieldProjectionExpression fieldProjection{HirNodeId(),
                                                    HirLocalId(),
                                                    projMember.member,
                                                    projMember.receiverType,
                                                    projMember.memberType,
                                                    HirValueCategory::Place,
                                                    ZC_ASSERT_NONNULL(fieldReadInitSpan)};
  // Build the receiver call (a.speak()).
  const ast::NodeId callNode = shape.value;
  const auto& sourceCall = tree.node(callNode);
  auto callSpan = context.compactRange(sourceCall.range);
  const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{sourceCall.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    sourceCall.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{sourceCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                sourceCall.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(calleeNode) ||
      tree.node(calleeNode).kind != ast::SyntaxKind::MemberExpression ||
      static_cast<ast::MemberAccessKind>(
          tree.node(calleeNode).payload.words[ast::kMemberExpressionAccessWord]) !=
          ast::MemberAccessKind::Dot ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments) ||
      callSpan == zc::none) {
    return missingFact();
  }
  const ast::NodeId receiverNode(
      tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
  auto receiverTypeIndex = context.facts.nodeTypes().indexOf(receiverNode);
  auto calleeMemberIndex = context.facts.members().indexOf(calleeNode);
  auto calleeTypeIndex = context.facts.nodeTypes().indexOf(calleeNode);
  auto checkedCallIndex = context.facts.calls().indexOf(callNode);
  auto callKey = context.checkedNodeKey(tree, callNode);
  auto dispatchIndex =
      callKey == zc::none ? zc::none : context.findDispatchFact(ZC_ASSERT_NONNULL(callKey));
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      receiverTypeIndex == zc::none || calleeMemberIndex == zc::none ||
      calleeTypeIndex == zc::none || checkedCallIndex == zc::none || callKey == zc::none ||
      dispatchIndex == zc::none || callSpan == zc::none) {
    return missingFact();
  }
  size_t receiverTypeSlot = 0;
  size_t calleeMemberSlot = 0;
  size_t calleeTypeSlot = 0;
  size_t checkedCallSlot = 0;
  size_t dispatchSlot = 0;
  ZC_IF_SOME(index, receiverTypeIndex) { receiverTypeSlot = index; }
  ZC_IF_SOME(index, calleeMemberIndex) { calleeMemberSlot = index; }
  ZC_IF_SOME(index, calleeTypeIndex) { calleeTypeSlot = index; }
  ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
  ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
  const auto& calleeMember = context.facts.members().entries()[calleeMemberSlot].value;
  const auto& invocation = context.facts.calls().entries()[checkedCallSlot].value.invocation;
  const auto& selected = invocation.selected.variant();
  const auto& dispatch = context.dispatchRows[dispatchSlot];
  const auto& target = dispatch.fact.target.variant();
  const auto& transform = dispatch.fact.resultTransform.variant();
  if (!selected.is<checker::checked::DynMethodCallable>() ||
      !target.is<checker::dispatch::DynMethodTarget>() ||
      !transform.is<checker::dispatch::IdentityResultTransform>() ||
      selected.get<checker::checked::DynMethodCallable>().method != calleeMember.member ||
      target.get<checker::dispatch::DynMethodTarget>().method != calleeMember.member ||
      calleeMember.node != calleeNode ||
      calleeMember.memberType != context.facts.nodeTypes().entries()[calleeTypeSlot].value ||
      calleeMember.adjustment != zc::none || invocation.calleeType != calleeMember.memberType ||
      invocation.successType != valueType || invocation.resultType != valueType ||
      invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
      invocation.receiverAdjustment == zc::none || invocation.arguments.size() != arguments.size ||
      invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
      invocation.raises != zc::none || dispatch.fact.receiver == zc::none ||
      dispatch.fact.arguments.size() != arguments.size || dispatch.fact.successType != valueType ||
      dispatch.fact.resultType != valueType || dispatch.fact.substitutions != zc::none ||
      dispatch.fact.witnesses != zc::none || dispatch.fact.raises != zc::none ||
      !context.spanMatches(context.facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                           ZC_ASSERT_NONNULL(callSpan)) ||
      !context.spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
    return invalidFact();
  }
  ZC_IF_SOME(receiver, invocation.receiver) {
    ZC_IF_SOME(mode, invocation.receiverMode) {
      ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
        const bool sharedCall = mode == checker::checked::ReceiverMode::Shared;
        const auto expectedMutability =
            sharedCall ? type::semantic::Mutability::Const : type::semantic::Mutability::Mutable;
        const auto expectedMode = sharedCall ? checker::checked::ReceiverMode::Shared
                                             : checker::checked::ReceiverMode::Mutable;
        const auto expectedStep = sharedCall
                                      ? checker::checked::ReceiverAdjustmentStep::BorrowShared
                                      : checker::checked::ReceiverAdjustmentStep::BorrowMutable;
        if (mode != checker::checked::ReceiverMode::Shared &&
            mode != checker::checked::ReceiverMode::Mutable) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, context.registries,
              ir::IrFailureKind::UnsupportedSourceConstruct,
              context.sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
        }
        auto receiverParameter = context.checkedTypes.get(receiver.parameterType);
        if (!receiverParameter.is<type::SemanticTypeLookup>() ||
            !receiverParameter.get<type::SemanticTypeLookup>()
                 .data()
                 .is<type::semantic::ReferenceTypeData>() ||
            receiverParameter.get<type::SemanticTypeLookup>()
                    .data()
                    .get<type::semantic::ReferenceTypeData>()
                    .mutability != expectedMutability ||
            receiverParameter.get<type::SemanticTypeLookup>()
                    .data()
                    .get<type::semantic::ReferenceTypeData>()
                    .referent != receiver.sourceType) {
          return invalidFact();
        }
        if (receiver.sourceNode != receiverNode ||
            receiver.sourceType != context.facts.nodeTypes().entries()[receiverTypeSlot].value ||
            receiver.adjustment != zc::none || mode != expectedMode ||
            adjustment.source != receiver.sourceType ||
            adjustment.destination != receiver.parameterType || adjustment.steps.size() != 1 ||
            adjustment.steps[0] != expectedStep) {
          return invalidFact();
        }
        auto receiverSpan = context.compactRange(tree.node(receiverNode).range);
        if (receiverSpan == zc::none) { return missingFact(); }
        zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
        steps.add(expectedStep);
        zc::Vector<HirDirectCallArgument> callArguments;
        const auto argumentNodes = tree.list(arguments);
        for (size_t index = 0; index < argumentNodes.size(); ++index) {
          ZC_IF_SOME(failure, appendDynCallArgument(argumentNodes[index],
                                                    invocation.arguments[index], callArguments)) {
            return zc::mv(failure);
          }
        }
        HirLocalReferenceExpression receiverReference{HirNodeId(), HirLocalId(), fieldReadType,
                                                      HirValueCategory::Place,
                                                      ZC_ASSERT_NONNULL(receiverSpan)};
        HirReceiverCallExpression receiverCall{
            HirNodeId(),
            HirNodeId(),
            calleeMember.member,
            invocation.calleeType,
            receiver.sourceType,
            receiver.parameterType,
            mode,
            zc::mv(steps),
            invocation.resultType,
            zc::mv(callArguments),
            ZC_ASSERT_NONNULL(callSpan),
            zc::Maybe<identity::DefId>(
                selected.get<checker::checked::DynMethodCallable>().interface)};
        dynFieldAccessReturn = PendingDynFieldAccessReturn{
            HirLocalBinding{HirNodeId(), HirLocalId(), aggregateType, HirNodeId(),
                            ZC_ASSERT_NONNULL(aggregateLetSpan),
                            ZC_ASSERT_NONNULL(aggregateInitSpan)},
            zc::mv(aggregateExpr),
            HirLocalBinding{HirNodeId(), HirLocalId(), fieldReadType, HirNodeId(),
                            ZC_ASSERT_NONNULL(fieldReadLetSpan),
                            ZC_ASSERT_NONNULL(fieldReadInitSpan)},
            zc::mv(fieldProjection),
            zc::mv(receiverReference),
            zc::mv(receiverCall)};
      }
    }
  }
  if (dynFieldAccessReturn == zc::none) { return missingFact(); }
  return publish(DynFieldAccessReturn{zc::mv(ZC_ASSERT_NONNULL(dynFieldAccessReturn))});
}

}  // namespace zomlang::compiler::hir::detail
