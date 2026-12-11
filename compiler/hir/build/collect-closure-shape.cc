// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/collect-closure-shape.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

zc::Maybe<PendingFunctionShape> HirBuildContext::ScalarClosureShape::materialize(
    const HirBuildContext& context, const binder::MaterializedClosureDefinitionEntry& closure,
    const checker::signature::CallableSignature& closureCallable,
    zc::Vector<HirParameter>& closureParameters) const {
  const auto& bound = context.bound;
  const auto& closureTree = bound.tree();
  const auto& facts = context.facts;
  const auto& checkedTypes = context.checkedTypes;
  if (parameterClosure) {
    for (const auto& publishedParameter : closureCallable.parameters) {
      closureParameters.add(HirParameter{publishedParameter.parameter.clone(),
                                         publishedParameter.type,
                                         context.compactSpan(closure.source)});
    }
    if (parameterSequentialClosure) {
      // Generalized sequential-local lowering. Each leading binding is a
      // primitive binary whose two identifier operands resolve to either
      // an earlier binding local or a declared parameter; the trailing
      // return binary combines one binding local with a literal or the
      // third parameter. Every call/literal fact is reconciled per node,
      // so any structural or fact mismatch returns none and the
      // definition keeps its capability drain instead of emitting a shape
      // the verifier cannot accept.
      const size_t sequentialBindingCount = closureSequentialProbe.bindings.size();
      const uint32_t sequentialParameterListWord = closureIsFunctionExpression
                                                       ? ast::kFunctionExpressionParamsIdWord
                                                       : ast::kLambdaExpressionParamsIdWord;
      const ast::NodeId fnParameterListId(
          closureTree.node(closure.node).payload.words[sequentialParameterListWord]);
      const ast::NodeList fnParameterNodes{
          closureTree.node(fnParameterListId)
              .payload.words[ast::kFunctionParameterListParamsFirstWord],
          closureTree.node(fnParameterListId)
              .payload.words[ast::kFunctionParameterListParamsSizeWord]};
      auto resolveParameterIndex = [&](ast::NodeId leaf) -> zc::Maybe<size_t> {
        zc::Maybe<size_t> resolved;
        ZC_IF_SOME(parameterBinding, resolvedOwnerLocal(bound.bindings(), leaf)) {
          for (size_t parameterIndex = 0; parameterIndex < closureParameterCount;
               ++parameterIndex) {
            const ast::NodeId parameterNode = closureTree.list(fnParameterNodes)[parameterIndex];
            for (const auto& local : bound.definitions().ownerLocalBindings()) {
              if (local.binding != parameterBinding) { continue; }
              if (local.node == parameterNode &&
                  local.site.value().is<binder::DeclarationDefinitionSite>()) {
                resolved = parameterIndex;
              }
              break;
            }
            if (resolved != zc::none) { break; }
          }
        }
        return resolved;
      };
      const auto& operandType = closureCallable.success;
      // Classify one binary operand at binding `bindingIndex`: an
      // identifier matching an earlier binding pattern lowers to a
      // LocalReference indexed by that binding, otherwise it must resolve
      // to a declared parameter. A self, forward, or outer reference
      // resolves to neither and drains the capability.
      auto resolveBindingOperand =
          [&](ast::NodeId operandNode,
              size_t bindingIndex) -> zc::Maybe<PendingSequentialBinaryOperand> {
        auto operandSpan = context.compactRange(closureTree.node(operandNode).range);
        if (operandSpan == zc::none) { return zc::none; }
        for (size_t earlier = 0; earlier < bindingIndex; ++earlier) {
          if (matchesLocalReference(closureTree, closureSequentialProbe.bindings[earlier].pattern,
                                    operandNode)) {
            return PendingSequentialBinaryOperand{
                SequentialBinaryOperandKind::LocalReference,
                operandType,
                ZC_ASSERT_NONNULL(operandSpan),
                zc::Maybe<checker::checked::CanonicalConstValue>(),
                zc::Maybe<identity::CallableParameterKey>(),
                /*referencedLocal=*/earlier,
                zc::Maybe<checker::PrimitiveOperation>(),
                zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                operandNode};
          }
        }
        auto parameterIndex = resolveParameterIndex(operandNode);
        if (parameterIndex == zc::none) { return zc::none; }
        size_t parameterSlot = 0;
        ZC_IF_SOME(value, parameterIndex) { parameterSlot = value; }
        return PendingSequentialBinaryOperand{
            SequentialBinaryOperandKind::ParameterReference,
            operandType,
            ZC_ASSERT_NONNULL(operandSpan),
            zc::Maybe<checker::checked::CanonicalConstValue>(),
            closureCallable.parameters[parameterSlot].parameter.clone(),
            0,
            zc::Maybe<checker::PrimitiveOperation>(),
            zc::Maybe<PendingSequentialBinaryLeafOperand>(),
            zc::Maybe<PendingSequentialBinaryLeafOperand>(),
            operandNode};
      };
      zc::Vector<PendingSequentialBinding> pendingBindings;
      for (size_t bindingIndex = 0; bindingIndex < sequentialBindingCount; ++bindingIndex) {
        const auto& anchor = closureSequentialProbe.bindings[bindingIndex];
        auto callIndex = facts.calls().indexOf(anchor.initializer);
        if (callIndex == zc::none) { return zc::none; }
        size_t callSlot = 0;
        ZC_IF_SOME(value, callIndex) { callSlot = value; }
        const auto& invocation = facts.calls().entries()[callSlot].value.invocation;
        const auto selected = invocation.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>() ||
            invocation.arguments.size() != 2 ||
            invocation.arguments[0].sourceNode != anchor.bindLeft ||
            invocation.arguments[1].sourceNode != anchor.bindRight ||
            invocation.receiver != zc::none || invocation.substitutions != zc::none ||
            invocation.witnesses != zc::none || invocation.raises != zc::none ||
            invocation.successType != closureCallable.success) {
          return zc::none;
        }
        const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
        if (!isScalarArithmeticOperation(operation)) { return zc::none; }
        auto patternSpan = context.compactRange(closureTree.node(anchor.pattern).range);
        auto initSpan = context.compactRange(closureTree.node(anchor.initializer).range);
        if (patternSpan == zc::none || initSpan == zc::none) { return zc::none; }
        auto leftOperand = resolveBindingOperand(anchor.bindLeft, bindingIndex);
        auto rightOperand = resolveBindingOperand(anchor.bindRight, bindingIndex);
        if (leftOperand == zc::none || rightOperand == zc::none) { return zc::none; }
        pendingBindings.add(
            PendingSequentialBinding{closureCallable.success,
                                     ZC_ASSERT_NONNULL(patternSpan),
                                     ZC_ASSERT_NONNULL(initSpan),
                                     SequentialInitializerKind::PrimitiveBinary,
                                     zc::Maybe<checker::checked::CanonicalConstValue>(),
                                     zc::Maybe<HirNominalAggregateExpression>(),
                                     zc::Maybe<HirDirectCallExpression>(),
                                     zc::Maybe<identity::CallableParameterKey>(),
                                     0,
                                     operation,
                                     operandType,
                                     zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                     zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                                     /*isUnaryDesugar=*/false,
                                     zc::Maybe<identity::CallableParameterKey>(),
                                     /*ternaryConditionIsLocal=*/false,
                                     /*ternaryConditionLocal=*/0,
                                     /*ternaryConditionIsLiteral=*/false,
                                     closureCallable.success,
                                     zc::Maybe<checker::checked::CanonicalConstValue>(),
                                     zc::Maybe<checker::checked::CanonicalConstValue>(),
                                     zc::Maybe<checker::checked::CanonicalConstValue>(),
                                     zc::Maybe<ir::CompactSpan>(),
                                     zc::Maybe<ir::CompactSpan>(),
                                     zc::Maybe<ir::CompactSpan>(),
                                     /*isMatchExpr=*/false,
                                     /*matchHasDefaultArm=*/false,
                                     anchor.declarator,
                                     anchor.initializer});
      }
      // Reconcile the trailing return binary fact.
      auto returnCallIndex = facts.calls().indexOf(closureSequentialProbe.returnValue);
      if (returnCallIndex == zc::none) { return zc::none; }
      size_t returnCallSlot = 0;
      ZC_IF_SOME(value, returnCallIndex) { returnCallSlot = value; }
      const auto& returnInvocation = facts.calls().entries()[returnCallSlot].value.invocation;
      const auto returnSelected = returnInvocation.selected.variant();
      const ast::NodeId returnCallLeft(closureTree.node(closureSequentialProbe.returnValue)
                                           .payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId returnCallRight(closureTree.node(closureSequentialProbe.returnValue)
                                            .payload.words[ast::kBinaryExprRhsWord]);
      if (!returnSelected.is<checker::checked::PrimitiveCallable>() ||
          returnInvocation.arguments.size() != 2 ||
          returnInvocation.arguments[0].sourceNode != returnCallLeft ||
          returnInvocation.arguments[1].sourceNode != returnCallRight ||
          returnInvocation.receiver != zc::none || returnInvocation.substitutions != zc::none ||
          returnInvocation.witnesses != zc::none || returnInvocation.raises != zc::none ||
          returnInvocation.successType != closureCallable.success) {
        return zc::none;
      }
      const auto returnOperation =
          returnSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(returnOperation)) { return zc::none; }
      auto localSpan = context.compactRange(closureTree.node(sequentialReturnLocalNode).range);
      auto otherSpan = context.compactRange(closureTree.node(sequentialReturnOtherNode).range);
      auto returnValueSpanSequential =
          context.compactRange(closureTree.node(closureSequentialProbe.returnValue).range);
      if (localSpan == zc::none || otherSpan == zc::none || returnValueSpanSequential == zc::none) {
        return zc::none;
      }
      auto returnLocalOperand =
          PendingSequentialBinaryOperand{SequentialBinaryOperandKind::LocalReference,
                                         operandType,
                                         ZC_ASSERT_NONNULL(localSpan),
                                         zc::Maybe<checker::checked::CanonicalConstValue>(),
                                         zc::Maybe<identity::CallableParameterKey>(),
                                         /*referencedLocal=*/sequentialReturnLocalBindingIndex,
                                         zc::Maybe<checker::PrimitiveOperation>(),
                                         zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                         zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                         sequentialReturnLocalNode};
      // The non-local trailing operand is the integer literal or the third
      // declared parameter classified at detection.
      auto returnOtherOperand = [&]() -> PendingSequentialBinaryOperand {
        if (sequentialReturnOtherIsParameter) {
          auto otherIndex = resolveParameterIndex(sequentialReturnOtherNode);
          size_t otherSlot = 0;
          ZC_IF_SOME(value, otherIndex) { otherSlot = value; }
          return PendingSequentialBinaryOperand{
              SequentialBinaryOperandKind::ParameterReference,
              operandType,
              ZC_ASSERT_NONNULL(otherSpan),
              zc::Maybe<checker::checked::CanonicalConstValue>(),
              closureCallable.parameters[otherSlot].parameter.clone(),
              0,
              zc::Maybe<checker::PrimitiveOperation>(),
              zc::Maybe<PendingSequentialBinaryLeafOperand>(),
              zc::Maybe<PendingSequentialBinaryLeafOperand>(),
              sequentialReturnOtherNode};
        }
        auto literalIndex = facts.literals().indexOf(sequentialReturnOtherNode);
        size_t literalSlot = 0;
        ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                              operandType,
                                              ZC_ASSERT_NONNULL(otherSpan),
                                              literalFact.literal.clone(),
                                              zc::Maybe<identity::CallableParameterKey>(),
                                              0,
                                              zc::Maybe<checker::PrimitiveOperation>(),
                                              zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                              zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                              sequentialReturnOtherNode};
      }();
      auto trailingLeft =
          sequentialReturnOtherOnLeft ? zc::mv(returnOtherOperand) : zc::mv(returnLocalOperand);
      auto trailingRight =
          sequentialReturnOtherOnLeft ? zc::mv(returnLocalOperand) : zc::mv(returnOtherOperand);
      auto returnBinary =
          PendingSequentialBinding{closureCallable.success,
                                   ZC_ASSERT_NONNULL(returnValueSpanSequential),
                                   ZC_ASSERT_NONNULL(returnValueSpanSequential),
                                   SequentialInitializerKind::PrimitiveBinary,
                                   zc::Maybe<checker::checked::CanonicalConstValue>(),
                                   zc::Maybe<HirNominalAggregateExpression>(),
                                   zc::Maybe<HirDirectCallExpression>(),
                                   zc::Maybe<identity::CallableParameterKey>(),
                                   0,
                                   returnOperation,
                                   operandType,
                                   zc::mv(trailingLeft),
                                   zc::mv(trailingRight),
                                   /*isUnaryDesugar=*/false,
                                   zc::Maybe<identity::CallableParameterKey>(),
                                   /*ternaryConditionIsLocal=*/false,
                                   /*ternaryConditionLocal=*/0,
                                   /*ternaryConditionIsLiteral=*/false,
                                   closureCallable.success,
                                   zc::Maybe<checker::checked::CanonicalConstValue>(),
                                   zc::Maybe<checker::checked::CanonicalConstValue>(),
                                   zc::Maybe<checker::checked::CanonicalConstValue>(),
                                   zc::Maybe<ir::CompactSpan>(),
                                   zc::Maybe<ir::CompactSpan>(),
                                   zc::Maybe<ir::CompactSpan>(),
                                   /*isMatchExpr=*/false,
                                   /*matchHasDefaultArm=*/false,
                                   /*declaratorNode=*/ast::NodeId(),
                                   closureSequentialProbe.returnValue};
      PendingSequentialLocalReturn sequential{
          zc::mv(pendingBindings),
          zc::Vector<PendingSequentialLocalWrite>(),
          zc::Maybe<PendingSequentialBinding>(zc::mv(returnBinary)),
          closureCallable.success,
          zc::Maybe<identity::CallableParameterKey>(),
          /*returnLocal=*/0,
          ZC_ASSERT_NONNULL(returnValueSpanSequential),
          zc::Maybe<checker::checked::CanonicalConstValue>(),
          zc::Vector<SequentialLocalBinding>()};
      return PendingFunctionShape{SequentialLocalReturn{zc::mv(sequential)}};
    }
    if (parameterUnaryClosure) {
      // One declared parameter combined with a synthetic constant in one
      // desugared binary. The unary call fact keys on the unary
      // expression node and carries the one parameter argument; the
      // desugar supplies the equivalent integer binary operation and the
      // synthetic constant (zero for Neg/UnaryPlus, -1 for BitNot), which
      // has no source node or literal fact.
      auto unaryCallIndex = facts.calls().indexOf(parameterUnaryNode);
      if (unaryCallIndex == zc::none) { return zc::none; }
      size_t unaryCallSlot = 0;
      ZC_IF_SOME(value, unaryCallIndex) { unaryCallSlot = value; }
      const auto& unaryInvocation = facts.calls().entries()[unaryCallSlot].value.invocation;
      if (!unaryInvocation.selected.variant().is<checker::checked::PrimitiveCallable>() ||
          unaryInvocation.arguments.size() != 1 ||
          unaryInvocation.arguments[0].sourceNode != parameterUnaryOperandNode ||
          unaryInvocation.receiver != zc::none || unaryInvocation.substitutions != zc::none ||
          unaryInvocation.witnesses != zc::none || unaryInvocation.raises != zc::none ||
          unaryInvocation.successType != closureCallable.success ||
          unaryInvocation.resultType != closureCallable.success) {
        return zc::none;
      }
      const auto unaryOperation =
          unaryInvocation.selected.variant().get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarUnaryOperation(unaryOperation)) { return zc::none; }
      auto unaryKind = primitiveKindOf(checkedTypes, closureCallable.success);
      if (unaryKind == zc::none) { return zc::none; }
      // The closure carrier is integer scalar only. LogicalNot is the
      // sole boolean unary operator and desugars to a boolean equality;
      // bool-typed closures are a separate carrier wall, so it keeps the
      // capability drain instead of entering the integer unary slice.
      if (ZC_ASSERT_NONNULL(unaryKind) == type::semantic::PrimitiveKind::Bool) { return zc::none; }
      auto unaryDesugar = desugarPrimitiveUnary(unaryOperation, ZC_ASSERT_NONNULL(unaryKind));
      if (unaryDesugar == zc::none) { return zc::none; }
      const auto& publishedParameter = closureCallable.parameters[returnedClosureParameter];
      if (publishedParameter.type != closureCallable.success) { return zc::none; }
      auto operandSpan = context.compactRange(closureTree.node(parameterUnaryOperandNode).range);
      if (operandSpan == zc::none) { return zc::none; }
      auto parameterArm = PendingConditionalArm{
          zc::none,
          HirParameterReferenceExpression{HirNodeId(), publishedParameter.parameter.clone(),
                                          closureCallable.success, HirValueCategory::Place,
                                          ZC_ASSERT_NONNULL(operandSpan)},
          zc::none,
          closureCallable.success,
          ZC_ASSERT_NONNULL(operandSpan),
          zc::none,
          parameterUnaryOperandNode};
      auto syntheticArm =
          PendingConditionalArm{ZC_ASSERT_NONNULL(unaryDesugar).syntheticValue.clone(), zc::none,
                                zc::none, closureCallable.success, closureValueSpan};
      if (ZC_ASSERT_NONNULL(unaryDesugar).syntheticOnLeft) {
        return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
            zc::mv(syntheticArm), zc::mv(parameterArm), closureCallable.success,
            closureCallable.success, ZC_ASSERT_NONNULL(unaryDesugar).binaryOperation,
            closureValueSpan, true, parameterUnaryNode}}};
      }
      return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
          zc::mv(parameterArm), zc::mv(syntheticArm), closureCallable.success,
          closureCallable.success, ZC_ASSERT_NONNULL(unaryDesugar).binaryOperation,
          closureValueSpan, true, parameterUnaryNode}}};
    }
    if (parameterNestedClosure) {
      // One-level nested arithmetic: the inner binary combines the two
      // declared parameters and lowers to a nested conditional arm (a
      // body temporary), while the outer binary combines that arm with
      // one integer literal. Both call facts are reconciled here.
      const ast::NodeId innerLeft(
          closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId innerRight(
          closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprRhsWord]);
      const ast::NodeId outerOtherNode(
          closureTree.node(parameterNestedOuterNode)
              .payload.words[parameterNestedInnerOnLeft ? ast::kBinaryExprRhsWord
                                                        : ast::kBinaryExprLhsWord]);
      auto innerCallIndex = facts.calls().indexOf(parameterNestedInnerNode);
      auto outerCallIndex = facts.calls().indexOf(parameterNestedOuterNode);
      auto outerLiteralIndex = facts.literals().indexOf(outerOtherNode);
      if (innerCallIndex == zc::none || outerCallIndex == zc::none ||
          outerLiteralIndex == zc::none) {
        return zc::none;
      }
      size_t innerCallSlot = 0;
      size_t outerCallSlot = 0;
      size_t outerLiteralSlot = 0;
      ZC_IF_SOME(value, innerCallIndex) { innerCallSlot = value; }
      ZC_IF_SOME(value, outerCallIndex) { outerCallSlot = value; }
      ZC_IF_SOME(value, outerLiteralIndex) { outerLiteralSlot = value; }
      const auto& innerInvocation = facts.calls().entries()[innerCallSlot].value.invocation;
      const auto& outerInvocation = facts.calls().entries()[outerCallSlot].value.invocation;
      const auto& outerLiteralFact = facts.literals().entries()[outerLiteralSlot].value;
      const auto innerSelected = innerInvocation.selected.variant();
      const auto outerSelected = outerInvocation.selected.variant();
      if (!innerSelected.is<checker::checked::PrimitiveCallable>() ||
          !outerSelected.is<checker::checked::PrimitiveCallable>() ||
          innerInvocation.arguments.size() != 2 || outerInvocation.arguments.size() != 2 ||
          innerInvocation.arguments[0].sourceNode != innerLeft ||
          innerInvocation.arguments[1].sourceNode != innerRight ||
          outerInvocation.receiver != zc::none || innerInvocation.receiver != zc::none ||
          innerInvocation.substitutions != zc::none || outerInvocation.substitutions != zc::none ||
          innerInvocation.witnesses != zc::none || outerInvocation.witnesses != zc::none ||
          innerInvocation.raises != zc::none || outerInvocation.raises != zc::none ||
          innerInvocation.successType != closureCallable.success ||
          outerInvocation.successType != closureCallable.success ||
          innerInvocation.resultType != closureCallable.success ||
          outerInvocation.resultType != closureCallable.success ||
          outerLiteralFact.node != outerOtherNode ||
          outerLiteralFact.type != closureCallable.success) {
        return zc::none;
      }
      const auto innerOperation =
          innerSelected.get<checker::checked::PrimitiveCallable>().operation;
      const auto outerOperation =
          outerSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(innerOperation) ||
          !isScalarArithmeticOperation(outerOperation)) {
        return zc::none;
      }
      auto buildInnerParameterArm = [&](ast::NodeId leaf,
                                        size_t parameterIndex) -> zc::Maybe<PendingConditionalArm> {
        const auto& published = closureCallable.parameters[parameterIndex];
        if (published.type != closureCallable.success) { return zc::none; }
        auto leafSpan = context.compactRange(closureTree.node(leaf).range);
        if (leafSpan == zc::none) { return zc::none; }
        auto reference = HirParameterReferenceExpression{
            HirNodeId(), published.parameter.clone(), closureCallable.success,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
        return PendingConditionalArm{zc::none,
                                     zc::mv(reference),
                                     zc::none,
                                     closureCallable.success,
                                     ZC_ASSERT_NONNULL(leafSpan),
                                     zc::none,
                                     leaf};
      };
      auto innerLeftArm = buildInnerParameterArm(innerLeft, parameterNestedLeftIndex);
      auto innerRightArm = buildInnerParameterArm(innerRight, parameterNestedRightIndex);
      if (innerLeftArm == zc::none || innerRightArm == zc::none) { return zc::none; }
      auto innerSpan = context.compactRange(closureTree.node(parameterNestedInnerNode).range);
      if (innerSpan == zc::none) { return zc::none; }
      auto innerBinary = PendingConditionalArmBinary{
          zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerLeftArm))),
          zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerRightArm))),
          closureCallable.success, innerOperation, parameterNestedInnerNode};
      auto outerLiteralSpan = context.compactRange(closureTree.node(outerOtherNode).range);
      if (outerLiteralSpan == zc::none) { return zc::none; }
      auto nestedArm = PendingConditionalArm{zc::none,
                                             zc::none,
                                             zc::none,
                                             closureCallable.success,
                                             ZC_ASSERT_NONNULL(innerSpan),
                                             zc::mv(innerBinary),
                                             parameterNestedInnerNode};
      auto literalArm = PendingConditionalArm{
          outerLiteralFact.literal.clone(),    zc::none, zc::none,      closureCallable.success,
          ZC_ASSERT_NONNULL(outerLiteralSpan), zc::none, outerOtherNode};
      if (parameterNestedInnerOnLeft) {
        return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
            zc::mv(nestedArm), zc::mv(literalArm), closureCallable.success, closureCallable.success,
            outerOperation, closureValueSpan, false, parameterNestedOuterNode}}};
      }
      return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
          zc::mv(literalArm), zc::mv(nestedArm), closureCallable.success, closureCallable.success,
          outerOperation, closureValueSpan, false, parameterNestedOuterNode}}};
    }
    if (parameterNestedParameterOuter) {
      // RFC 0059 one-level nested arithmetic over three declared
      // parameters: the inner binary combines two parameters into a body
      // temporary, and the outer binary combines that arm with a third
      // declared parameter identifier. There is no literal fact; both
      // primitive call facts and every parameter leaf are reconciled
      // here. Repeated parameter reads are legal.
      const ast::NodeId innerLeft(
          closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId innerRight(
          closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprRhsWord]);
      const ast::NodeId outerOtherNode(
          closureTree.node(parameterNestedOuterNode)
              .payload.words[parameterNestedInnerOnLeft ? ast::kBinaryExprRhsWord
                                                        : ast::kBinaryExprLhsWord]);
      auto innerCallIndex = facts.calls().indexOf(parameterNestedInnerNode);
      auto outerCallIndex = facts.calls().indexOf(parameterNestedOuterNode);
      if (innerCallIndex == zc::none || outerCallIndex == zc::none) { return zc::none; }
      size_t innerCallSlot = 0;
      size_t outerCallSlot = 0;
      ZC_IF_SOME(value, innerCallIndex) { innerCallSlot = value; }
      ZC_IF_SOME(value, outerCallIndex) { outerCallSlot = value; }
      const auto& innerInvocation = facts.calls().entries()[innerCallSlot].value.invocation;
      const auto& outerInvocation = facts.calls().entries()[outerCallSlot].value.invocation;
      const auto innerSelected = innerInvocation.selected.variant();
      const auto outerSelected = outerInvocation.selected.variant();
      // The outer invocation combines the inner binary node and the outer
      // parameter identifier, one on each side per the orientation.
      const auto outerNamesInnerAndParameter = [&]() {
        if (outerInvocation.arguments.size() != 2) { return false; }
        bool sawInner = false;
        bool sawOuterParameter = false;
        for (const auto& argument : outerInvocation.arguments) {
          if (argument.sourceNode == parameterNestedInnerNode) { sawInner = true; }
          if (argument.sourceNode == outerOtherNode) { sawOuterParameter = true; }
        }
        return sawInner && sawOuterParameter;
      };
      if (!innerSelected.is<checker::checked::PrimitiveCallable>() ||
          !outerSelected.is<checker::checked::PrimitiveCallable>() ||
          innerInvocation.arguments.size() != 2 || outerInvocation.arguments.size() != 2 ||
          innerInvocation.arguments[0].sourceNode != innerLeft ||
          innerInvocation.arguments[1].sourceNode != innerRight || !outerNamesInnerAndParameter() ||
          outerInvocation.receiver != zc::none || innerInvocation.receiver != zc::none ||
          innerInvocation.substitutions != zc::none || outerInvocation.substitutions != zc::none ||
          innerInvocation.witnesses != zc::none || outerInvocation.witnesses != zc::none ||
          innerInvocation.raises != zc::none || outerInvocation.raises != zc::none ||
          innerInvocation.successType != closureCallable.success ||
          outerInvocation.successType != closureCallable.success ||
          innerInvocation.resultType != closureCallable.success ||
          outerInvocation.resultType != closureCallable.success) {
        return zc::none;
      }
      const auto innerOperation =
          innerSelected.get<checker::checked::PrimitiveCallable>().operation;
      const auto outerOperation =
          outerSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(innerOperation) ||
          !isScalarArithmeticOperation(outerOperation)) {
        return zc::none;
      }
      auto buildParameterArm = [&](ast::NodeId leaf,
                                   size_t parameterIndex) -> zc::Maybe<PendingConditionalArm> {
        const auto& published = closureCallable.parameters[parameterIndex];
        if (published.type != closureCallable.success) { return zc::none; }
        auto leafSpan = context.compactRange(closureTree.node(leaf).range);
        if (leafSpan == zc::none) { return zc::none; }
        auto reference = HirParameterReferenceExpression{
            HirNodeId(), published.parameter.clone(), closureCallable.success,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
        return PendingConditionalArm{zc::none,
                                     zc::mv(reference),
                                     zc::none,
                                     closureCallable.success,
                                     ZC_ASSERT_NONNULL(leafSpan),
                                     zc::none,
                                     leaf};
      };
      auto innerLeftArm = buildParameterArm(innerLeft, parameterNestedLeftIndex);
      auto innerRightArm = buildParameterArm(innerRight, parameterNestedRightIndex);
      auto outerArm = buildParameterArm(outerOtherNode, parameterNestedOuterIndex);
      if (innerLeftArm == zc::none || innerRightArm == zc::none || outerArm == zc::none) {
        return zc::none;
      }
      auto innerSpan = context.compactRange(closureTree.node(parameterNestedInnerNode).range);
      if (innerSpan == zc::none) { return zc::none; }
      auto innerBinary = PendingConditionalArmBinary{
          zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerLeftArm))),
          zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerRightArm))),
          closureCallable.success, innerOperation, parameterNestedInnerNode};
      auto nestedArm = PendingConditionalArm{zc::none,
                                             zc::none,
                                             zc::none,
                                             closureCallable.success,
                                             ZC_ASSERT_NONNULL(innerSpan),
                                             zc::mv(innerBinary),
                                             parameterNestedInnerNode};
      if (parameterNestedInnerOnLeft) {
        return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
            zc::mv(nestedArm), zc::mv(ZC_ASSERT_NONNULL(outerArm)), closureCallable.success,
            closureCallable.success, outerOperation, closureValueSpan, false,
            parameterNestedOuterNode}}};
      }
      return PendingFunctionShape{ComparisonReturn{
          PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(outerArm)), zc::mv(nestedArm),
                                   closureCallable.success, closureCallable.success, outerOperation,
                                   closureValueSpan, false, parameterNestedOuterNode}}};
    }
    if (parameterArithmetic) {
      // Two declared parameters combined in one arithmetic or
      // relational binary. Both arms reference a published parameter
      // key; the operation and argument source nodes reconcile with
      // the checker primitive call fact. A relational comparison has
      // integer/boolean operand type but a boolean result type, so the
      // arm carrier is the operand type while the condition result is
      // the closure success type.
      const ast::NodeId binaryLeft(
          closureTree.node(closureValue).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(
          closureTree.node(closureValue).payload.words[ast::kBinaryExprRhsWord]);
      auto parameterBinaryCallIndex = facts.calls().indexOf(closureValue);
      if (parameterBinaryCallIndex == zc::none) { return zc::none; }
      size_t parameterBinaryCallSlot = 0;
      ZC_IF_SOME(value, parameterBinaryCallIndex) { parameterBinaryCallSlot = value; }
      const auto& parameterBinaryInvocation =
          facts.calls().entries()[parameterBinaryCallSlot].value.invocation;
      if (!parameterBinaryInvocation.selected.variant().is<checker::checked::PrimitiveCallable>() ||
          parameterBinaryInvocation.arguments.size() != 2 ||
          parameterBinaryInvocation.arguments[0].sourceNode != binaryLeft ||
          parameterBinaryInvocation.arguments[1].sourceNode != binaryRight ||
          parameterBinaryInvocation.receiver != zc::none ||
          parameterBinaryInvocation.substitutions != zc::none ||
          parameterBinaryInvocation.witnesses != zc::none ||
          parameterBinaryInvocation.raises != zc::none ||
          parameterBinaryInvocation.successType != closureCallable.success ||
          parameterBinaryInvocation.resultType != closureCallable.success) {
        return zc::none;
      }
      const auto parameterBinaryOperation = parameterBinaryInvocation.selected.variant()
                                                .get<checker::checked::PrimitiveCallable>()
                                                .operation;
      if (!isScalarArithmeticOperation(parameterBinaryOperation) &&
          !isScalarComparisonOperation(parameterBinaryOperation)) {
        return zc::none;
      }
      const identity::SemanticTypeId operandType =
          parameterBinaryInvocation.arguments[0].sourceType;
      if (parameterBinaryInvocation.arguments[1].sourceType != operandType) { return zc::none; }
      auto buildParameterArm = [&](size_t parameterIndex,
                                   ast::NodeId leaf) -> zc::Maybe<PendingConditionalArm> {
        const auto& publishedParameter = closureCallable.parameters[parameterIndex];
        if (publishedParameter.type != operandType) { return zc::none; }
        auto leafSpan = context.compactRange(closureTree.node(leaf).range);
        if (leafSpan == zc::none) { return zc::none; }
        auto reference = HirParameterReferenceExpression{
            HirNodeId(), publishedParameter.parameter.clone(), operandType, HirValueCategory::Place,
            ZC_ASSERT_NONNULL(leafSpan)};
        return PendingConditionalArm{zc::none,    zc::mv(reference),           zc::none,
                                     operandType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                                     leaf};
      };
      auto leftArm = buildParameterArm(parameterArithmeticLeftIndex, binaryLeft);
      auto rightArm = buildParameterArm(parameterArithmeticRightIndex, binaryRight);
      if (leftArm == zc::none || rightArm == zc::none) { return zc::none; }
      return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
          zc::mv(ZC_ASSERT_NONNULL(leftArm)), zc::mv(ZC_ASSERT_NONNULL(rightArm)), operandType,
          closureCallable.success, parameterBinaryOperation, closureValueSpan, false,
          closureValue}}};
    }
    if (parameterLiteralArithmetic) {
      // One declared parameter combined with one integer literal in one
      // arithmetic binary. The parameter arm references the sole
      // published parameter key; the other arm is a constant reconciled
      // with a checked literal fact. The arms are emitted in source
      // operand order; the operation and argument nodes reconcile with
      // the checker primitive call fact.
      const ast::NodeId binaryLeft(
          closureTree.node(closureValue).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(
          closureTree.node(closureValue).payload.words[ast::kBinaryExprRhsWord]);
      auto parameterLiteralCallIndex = facts.calls().indexOf(closureValue);
      if (parameterLiteralCallIndex == zc::none) { return zc::none; }
      size_t parameterLiteralCallSlot = 0;
      ZC_IF_SOME(value, parameterLiteralCallIndex) { parameterLiteralCallSlot = value; }
      const auto& parameterLiteralInvocation =
          facts.calls().entries()[parameterLiteralCallSlot].value.invocation;
      if (!parameterLiteralInvocation.selected.variant()
               .is<checker::checked::PrimitiveCallable>() ||
          parameterLiteralInvocation.arguments.size() != 2 ||
          parameterLiteralInvocation.arguments[0].sourceNode != binaryLeft ||
          parameterLiteralInvocation.arguments[1].sourceNode != binaryRight ||
          parameterLiteralInvocation.receiver != zc::none ||
          parameterLiteralInvocation.substitutions != zc::none ||
          parameterLiteralInvocation.witnesses != zc::none ||
          parameterLiteralInvocation.raises != zc::none ||
          parameterLiteralInvocation.successType != closureCallable.success ||
          parameterLiteralInvocation.resultType != closureCallable.success) {
        return zc::none;
      }
      const auto parameterLiteralOperation = parameterLiteralInvocation.selected.variant()
                                                 .get<checker::checked::PrimitiveCallable>()
                                                 .operation;
      if (!isScalarArithmeticOperation(parameterLiteralOperation)) { return zc::none; }
      auto parameterLiteralFactIndex = facts.literals().indexOf(parameterLiteralNode);
      if (parameterLiteralFactIndex == zc::none) { return zc::none; }
      size_t parameterLiteralFactSlot = 0;
      ZC_IF_SOME(value, parameterLiteralFactIndex) { parameterLiteralFactSlot = value; }
      const auto& constantFact = facts.literals().entries()[parameterLiteralFactSlot].value;
      auto constantSpan = context.compactRange(closureTree.node(parameterLiteralNode).range);
      if (constantFact.node != parameterLiteralNode ||
          constantFact.type != closureCallable.success || constantSpan == zc::none ||
          !context.spanMatches(constantFact.sourceSpan, ZC_ASSERT_NONNULL(constantSpan))) {
        return zc::none;
      }
      const auto& publishedParameter = closureCallable.parameters[parameterLiteralParameterIndex];
      if (publishedParameter.type != closureCallable.success) { return zc::none; }
      auto buildParameterLiteralArm = [&](ast::NodeId operand) -> zc::Maybe<PendingConditionalArm> {
        auto operandSpan = context.compactRange(closureTree.node(operand).range);
        if (operandSpan == zc::none) { return zc::none; }
        if (operand == parameterLiteralLeafNode) {
          auto reference = HirParameterReferenceExpression{
              HirNodeId(), publishedParameter.parameter.clone(), closureCallable.success,
              HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)};
          return PendingConditionalArm{zc::none,
                                       zc::mv(reference),
                                       zc::none,
                                       closureCallable.success,
                                       ZC_ASSERT_NONNULL(operandSpan),
                                       zc::none,
                                       operand};
        }
        return PendingConditionalArm{constantFact.literal.clone(),
                                     zc::none,
                                     zc::none,
                                     closureCallable.success,
                                     ZC_ASSERT_NONNULL(constantSpan),
                                     zc::none,
                                     parameterLiteralNode};
      };
      auto parameterLiteralLeftArm = buildParameterLiteralArm(binaryLeft);
      auto parameterLiteralRightArm = buildParameterLiteralArm(binaryRight);
      if (parameterLiteralLeftArm == zc::none || parameterLiteralRightArm == zc::none) {
        return zc::none;
      }
      return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
          zc::mv(ZC_ASSERT_NONNULL(parameterLiteralLeftArm)),
          zc::mv(ZC_ASSERT_NONNULL(parameterLiteralRightArm)), closureCallable.success,
          closureCallable.success, parameterLiteralOperation, closureValueSpan, false,
          closureValue}}};
    }
    const auto& returnedParameter = closureCallable.parameters[returnedClosureParameter];
    // The sole statement returns this parameter, so the checker
    // guarantees its type is the success type; re-check here as defense
    // in depth.
    if (returnedParameter.type != closureCallable.success) { return zc::none; }
    return PendingFunctionShape{ParameterReferenceReturn{HirParameterReferenceExpression{
        HirNodeId(), returnedParameter.parameter.clone(), closureCallable.success,
        HirValueCategory::Place, closureValueSpan}}};
  }
  auto closureLiteralIndex = facts.literals().indexOf(closureValue);
  if (closureLiteralIndex == zc::none) { return zc::none; }
  size_t closureLiteralSlot = 0;
  ZC_IF_SOME(index, closureLiteralIndex) { closureLiteralSlot = index; }
  const auto& closureLiteralFact = facts.literals().entries()[closureLiteralSlot].value;
  if (closureLiteralFact.node != closureValue ||
      closureLiteralFact.type != closureCallable.success ||
      !context.spanMatches(closureLiteralFact.sourceSpan, closureValueSpan)) {
    return zc::none;
  }
  return PendingFunctionShape{ScalarLiteralReturn{closureLiteralFact.literal.clone()}};
}

}  // namespace zomlang::compiler::hir::detail
