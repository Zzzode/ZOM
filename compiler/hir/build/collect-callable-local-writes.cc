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

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectLocalWrites() {
  for (size_t writeIndex = 0; writeIndex < shape.localWrites.size; ++writeIndex) {
    auto writeStatement = statementItem(tree, tree.list(shape.localWrites)[writeIndex]);
    if (writeStatement == zc::none) { return missingFact(); }
    ast::NodeId writeStatementNode;
    ZC_IF_SOME(value, writeStatement) { writeStatementNode = value; }
    const ast::NodeId write(
        tree.node(writeStatementNode).payload.words[ast::kExpressionStatementExpressionWord]);
    // A postfix increment/decrement (`x++` / `x--`) desugars to a binary
    // write (`x = x + 1` / `x = x - 1`). The PostfixExpression node
    // carries the call fact; the binary and its literal operand are
    // synthetic, so the write contributes two node-type facts (the
    // postfix node and its operand) instead of five and no literal fact.
    if (tree.node(write).kind == ast::SyntaxKind::PostfixExpression) {
      const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
          tree.node(write).payload.words[ast::kPostfixExpressionOpWord]);
      if (postfixOp != ast::PostfixOperatorKind::Increment &&
          postfixOp != ast::PostfixOperatorKind::Decrement) {
        return invalidFact();
      }
      const ast::NodeId postfixTarget(
          tree.node(write).payload.words[ast::kPostfixExpressionOperandWord]);
      auto postfixTypeIndex = context.facts.nodeTypes().indexOf(write);
      auto postfixTargetTypeIndex = context.facts.nodeTypes().indexOf(postfixTarget);
      auto postfixCallIndex = context.facts.calls().indexOf(write);
      auto postfixSpan = context.compactRange(tree.node(write).range);
      auto postfixTargetBinding = resolvedOwnerLocal(context.bound.bindings(), postfixTarget);
      auto postfixReturnBinding =
          resolvedOwnerLocal(context.bound.bindings(), shape.localReference);
      if (postfixTypeIndex == zc::none || postfixTargetTypeIndex == zc::none ||
          postfixCallIndex == zc::none || postfixSpan == zc::none ||
          postfixTargetBinding == zc::none || postfixReturnBinding == zc::none ||
          postfixTargetBinding != postfixReturnBinding) {
        return missingFact();
      }
      size_t postfixTypeSlot = 0;
      size_t postfixTargetSlot = 0;
      ZC_IF_SOME(index, postfixTypeIndex) { postfixTypeSlot = index; }
      ZC_IF_SOME(index, postfixTargetTypeIndex) { postfixTargetSlot = index; }
      const auto& postfixType = context.facts.nodeTypes().entries()[postfixTypeSlot].value;
      const auto& postfixTargetType = context.facts.nodeTypes().entries()[postfixTargetSlot].value;
      if (local == zc::none || postfixType != postfixTargetType) { return invalidFact(); }
      size_t postfixCallSlot = 0;
      ZC_IF_SOME(index, postfixCallIndex) { postfixCallSlot = index; }
      const auto& postfixCallFact = context.facts.calls().entries()[postfixCallSlot].value;
      const auto& postfixCall = postfixCallFact.invocation;
      const auto& postfixSelected = postfixCall.selected.variant();
      if (!postfixSelected.is<checker::checked::PrimitiveCallable>() ||
          postfixCallFact.node != write || postfixCall.calleeType != postfixTargetType ||
          postfixCall.receiver != zc::none || postfixCall.receiverMode != zc::none ||
          postfixCall.receiverAdjustment != zc::none || postfixCall.arguments.size() != 1 ||
          postfixCall.arguments[0].sourceNode != postfixTarget ||
          postfixCall.arguments[0].sourceType != postfixTargetType ||
          postfixCall.successType != postfixTargetType ||
          postfixCall.resultType != postfixTargetType || postfixCall.substitutions != zc::none ||
          postfixCall.witnesses != zc::none || postfixCall.raises != zc::none) {
        return invalidFact();
      }
      const auto postfixOperation =
          postfixSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (postfixOperation != checker::PrimitiveOperation::PostIncrement &&
          postfixOperation != checker::PrimitiveOperation::PostDecrement) {
        return invalidFact();
      }
      const auto binaryOperation = postfixOperation == checker::PrimitiveOperation::PostIncrement
                                       ? checker::PrimitiveOperation::Add
                                       : checker::PrimitiveOperation::Sub;
      // The synthetic literal 1 of the operand's integer type. It has no
      // AST node and therefore no checked literal fact.
      auto unitMagnitude = zc::heapArray<uint8_t>(1);
      unitMagnitude[0] = 1;
      auto syntheticOne =
          checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
              checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
      auto postfixTargetSpan = context.compactRange(tree.node(postfixTarget).range);
      if (postfixTargetSpan == zc::none) { return missingFact(); }
      auto leftReference = HirLocalReferenceExpression{HirNodeId(), hirLocalId(1),
                                                       postfixTargetType, HirValueCategory::Place,
                                                       ZC_ASSERT_NONNULL(postfixTargetSpan)};
      auto leftArm = PendingConditionalArm{zc::none,
                                           zc::none,
                                           zc::mv(leftReference),
                                           postfixTargetType,
                                           ZC_ASSERT_NONNULL(postfixTargetSpan),
                                           zc::none,
                                           postfixTarget};
      auto rightArm = PendingConditionalArm{zc::mv(syntheticOne), zc::none, zc::none,
                                            postfixTargetType, ZC_ASSERT_NONNULL(postfixSpan)};
      PendingLocalWriteValue postfixWriteValue;
      postfixWriteValue.binary = PendingLocalWriteBinary{zc::mv(leftArm),
                                                         zc::mv(rightArm),
                                                         postfixTargetType,
                                                         postfixTargetType,
                                                         binaryOperation,
                                                         ZC_ASSERT_NONNULL(postfixSpan),
                                                         false,
                                                         false,
                                                         write};
      ZC_ASSERT_NONNULL(postfixWriteValue.binary).isIncrementDesugar = true;
      localWrites.add(HirLocalWriteStatement{HirNodeId(), HirLocalId(), zc::none, postfixTargetType,
                                             HirNodeId(), HirLocalWriteKind::Overwrite,
                                             ZC_ASSERT_NONNULL(postfixSpan),
                                             ZC_ASSERT_NONNULL(postfixSpan)});
      localWriteValues.add(zc::mv(postfixWriteValue));
      continue;
    }
    // A prefix increment/decrement (`++x` / `--x`) desugars to a binary
    // write (`x = x + 1` / `x = x - 1`), the same as the postfix form.
    // The UnaryExpression node carries the call fact; the binary and its
    // literal operand are synthetic, so the write contributes two
    // node-type facts (the unary node and its operand) instead of five
    // and no literal fact.
    if (tree.node(write).kind == ast::SyntaxKind::UnaryExpression) {
      const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
          tree.node(write).payload.words[ast::kUnaryExpressionOpWord]);
      if (unaryOp != ast::UnaryOperatorKind::PreIncrement &&
          unaryOp != ast::UnaryOperatorKind::PreDecrement) {
        return invalidFact();
      }
      const ast::NodeId unaryTarget(
          tree.node(write).payload.words[ast::kUnaryExpressionOperandWord]);
      auto unaryTypeIndex = context.facts.nodeTypes().indexOf(write);
      auto unaryTargetTypeIndex = context.facts.nodeTypes().indexOf(unaryTarget);
      auto unaryCallIndex = context.facts.calls().indexOf(write);
      auto unarySpan = context.compactRange(tree.node(write).range);
      auto unaryTargetBinding = resolvedOwnerLocal(context.bound.bindings(), unaryTarget);
      auto unaryReturnBinding = resolvedOwnerLocal(context.bound.bindings(), shape.localReference);
      if (unaryTypeIndex == zc::none || unaryTargetTypeIndex == zc::none ||
          unaryCallIndex == zc::none || unarySpan == zc::none || unaryTargetBinding == zc::none ||
          unaryReturnBinding == zc::none || unaryTargetBinding != unaryReturnBinding) {
        return missingFact();
      }
      size_t unaryTypeSlot = 0;
      size_t unaryTargetSlot = 0;
      ZC_IF_SOME(index, unaryTypeIndex) { unaryTypeSlot = index; }
      ZC_IF_SOME(index, unaryTargetTypeIndex) { unaryTargetSlot = index; }
      const auto& unaryType = context.facts.nodeTypes().entries()[unaryTypeSlot].value;
      const auto& unaryTargetType = context.facts.nodeTypes().entries()[unaryTargetSlot].value;
      if (local == zc::none || unaryType != unaryTargetType) { return invalidFact(); }
      size_t unaryCallSlot = 0;
      ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
      const auto& unaryCallFact = context.facts.calls().entries()[unaryCallSlot].value;
      const auto& unaryCall = unaryCallFact.invocation;
      const auto& unarySelected = unaryCall.selected.variant();
      if (!unarySelected.is<checker::checked::PrimitiveCallable>() || unaryCallFact.node != write ||
          unaryCall.calleeType != unaryTargetType || unaryCall.receiver != zc::none ||
          unaryCall.receiverMode != zc::none || unaryCall.receiverAdjustment != zc::none ||
          unaryCall.arguments.size() != 1 || unaryCall.arguments[0].sourceNode != unaryTarget ||
          unaryCall.arguments[0].sourceType != unaryTargetType ||
          unaryCall.successType != unaryTargetType || unaryCall.resultType != unaryTargetType ||
          unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
          unaryCall.raises != zc::none) {
        return invalidFact();
      }
      const auto unaryOperation =
          unarySelected.get<checker::checked::PrimitiveCallable>().operation;
      if (unaryOperation != checker::PrimitiveOperation::PreIncrement &&
          unaryOperation != checker::PrimitiveOperation::PreDecrement) {
        return invalidFact();
      }
      const auto binaryOperation = unaryOperation == checker::PrimitiveOperation::PreIncrement
                                       ? checker::PrimitiveOperation::Add
                                       : checker::PrimitiveOperation::Sub;
      // The synthetic literal 1 of the operand's integer type. It has no
      // AST node and therefore no checked literal fact.
      auto unitMagnitude = zc::heapArray<uint8_t>(1);
      unitMagnitude[0] = 1;
      auto syntheticOne =
          checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
              checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
      auto unaryTargetSpan = context.compactRange(tree.node(unaryTarget).range);
      if (unaryTargetSpan == zc::none) { return missingFact(); }
      auto leftReference =
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), unaryTargetType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(unaryTargetSpan)};
      auto leftArm = PendingConditionalArm{zc::none,
                                           zc::none,
                                           zc::mv(leftReference),
                                           unaryTargetType,
                                           ZC_ASSERT_NONNULL(unaryTargetSpan),
                                           zc::none,
                                           unaryTarget};
      auto rightArm = PendingConditionalArm{zc::mv(syntheticOne), zc::none, zc::none,
                                            unaryTargetType, ZC_ASSERT_NONNULL(unarySpan)};
      PendingLocalWriteValue unaryWriteValue;
      unaryWriteValue.binary = PendingLocalWriteBinary{zc::mv(leftArm),
                                                       zc::mv(rightArm),
                                                       unaryTargetType,
                                                       unaryTargetType,
                                                       binaryOperation,
                                                       ZC_ASSERT_NONNULL(unarySpan),
                                                       false,
                                                       false,
                                                       write};
      ZC_ASSERT_NONNULL(unaryWriteValue.binary).isIncrementDesugar = true;
      localWrites.add(HirLocalWriteStatement{HirNodeId(), HirLocalId(), zc::none, unaryTargetType,
                                             HirNodeId(), HirLocalWriteKind::Overwrite,
                                             ZC_ASSERT_NONNULL(unarySpan),
                                             ZC_ASSERT_NONNULL(unarySpan)});
      localWriteValues.add(zc::mv(unaryWriteValue));
      continue;
    }
    ast::NodeId target;
    ast::NodeId writeValue;
    target = ast::NodeId(tree.node(write).payload.words[ast::kAssignmentExprLhsWord]);
    writeValue = ast::NodeId(tree.node(write).payload.words[ast::kAssignmentExprRhsWord]);
    auto assignmentTypeIndex = context.facts.nodeTypes().indexOf(write);
    auto targetTypeIndex = context.facts.nodeTypes().indexOf(target);
    auto valueTypeIndex = context.facts.nodeTypes().indexOf(writeValue);
    auto assignmentSpan = context.compactRange(tree.node(write).range);
    auto valueSpan = context.compactRange(tree.node(writeValue).range);
    // A write value is a scalar literal, an identifier reference (a
    // parameter, resolved below), or a primitive binary operation. Only a
    // literal write consumes a checked literal fact; a reference or binary
    // write consumes none.
    const bool referenceValue = tree.node(writeValue).kind == ast::SyntaxKind::IdentExpr;
    const bool binaryWriteValue = tree.node(writeValue).kind == ast::SyntaxKind::BinaryExpr;
    auto literalIndex = (referenceValue || binaryWriteValue)
                            ? zc::none
                            : context.facts.literals().indexOf(writeValue);
    ast::NodeId targetReference = target;
    if (tree.node(target).kind == ast::SyntaxKind::MemberExpression) {
      targetReference =
          ast::NodeId(tree.node(target).payload.words[ast::kMemberExpressionObjectWord]);
    }
    auto targetBinding = resolvedOwnerLocal(context.bound.bindings(), targetReference);
    auto returnBinding = resolvedOwnerLocal(context.bound.bindings(), shape.localReference);
    if (assignmentTypeIndex == zc::none || targetTypeIndex == zc::none ||
        valueTypeIndex == zc::none ||
        (!referenceValue && !binaryWriteValue && literalIndex == zc::none) ||
        assignmentSpan == zc::none || valueSpan == zc::none || targetBinding == zc::none ||
        returnBinding == zc::none || targetBinding != returnBinding) {
      return missingFact();
    }
    size_t assignmentSlot = 0;
    size_t targetSlot = 0;
    size_t valueSlot = 0;
    ZC_IF_SOME(index, assignmentTypeIndex) { assignmentSlot = index; }
    ZC_IF_SOME(index, targetTypeIndex) { targetSlot = index; }
    ZC_IF_SOME(index, valueTypeIndex) { valueSlot = index; }
    const auto& assignmentType = context.facts.nodeTypes().entries()[assignmentSlot].value;
    const auto& targetType = context.facts.nodeTypes().entries()[targetSlot].value;
    const auto& valueType = context.facts.nodeTypes().entries()[valueSlot].value;
    identity::SemanticTypeId writeType = targetType;
    zc::Maybe<identity::DefId> field;
    if (tree.node(target).kind == ast::SyntaxKind::MemberExpression) {
      auto memberIndex = context.facts.members().indexOf(target);
      auto placeIndex = context.facts.places().indexOf(target);
      if (memberIndex == zc::none || placeIndex == zc::none) { return missingFact(); }
      size_t memberSlot = 0;
      size_t placeSlot = 0;
      ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
      ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
      const auto& member = context.facts.members().entries()[memberSlot].value;
      const auto& place = context.facts.places().entries()[placeSlot].value;
      if (member.node != target || member.memberType != targetType || place.node != target ||
          place.type != targetType || !place.mutablePlace || place.projections.size() != 1 ||
          !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
          place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
              member.member) {
        return invalidFact();
      }
      field = member.member;
    }
    if (local == zc::none || assignmentType != writeType || targetType != writeType ||
        valueType != writeType) {
      return invalidFact();
    }
    // A compound assignment (`x += 1`) desugars to a binary write
    // (`x = x + 1`). The AssignmentExpr node carries the target and value
    // node-type facts (three instead of five) and the binary operation
    // has no checked call fact, so the digest equations subtract two
    // node-type facts and one call fact per desugared write.
    const auto writeOp = static_cast<ast::AssignmentOperatorKind>(
        tree.node(write).payload.words[ast::kAssignmentExprOpWord]);
    auto compoundOperation = compoundAssignmentBinaryOperation(writeOp);
    // Build the per-write value: a scalar literal consumes its checked
    // literal fact; a parameter reference resolves the parameter and
    // matches its type; a primitive binary validates its own checked call
    // fact (keyed on the write value node) and builds its two operands,
    // exactly like the primitive-binary initializer path.
    PendingLocalWriteValue writeValueRecord;
    if (compoundOperation != zc::none) {
      if (field != zc::none) { return invalidFact(); }
      auto targetSpan = context.compactRange(tree.node(target).range);
      if (targetSpan == zc::none) { return missingFact(); }
      auto leftReference =
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), writeType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(targetSpan)};
      auto leftArm = PendingConditionalArm{
          zc::none, zc::none, zc::mv(leftReference), writeType, ZC_ASSERT_NONNULL(targetSpan),
          zc::none, target};
      zc::Maybe<PendingConditionalArm> rightArm;
      if (referenceValue) {
        auto parameter = resolvedCallableParameter(context.bound.bindings(), writeValue);
        if (parameter == zc::none) { return missingFact(); }
        ZC_IF_SOME(handle, parameter) {
          auto authority = context.registries.callableParameter(handle);
          if (authority == zc::none) { return missingFact(); }
          ZC_IF_SOME(entry, authority) {
            bool matches = false;
            for (const auto& candidate : parameters) {
              if (candidate.key == entry.key() && candidate.type == writeType) { matches = true; }
            }
            if (!matches) { return invalidFact(); }
            auto reference = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                             writeType, HirValueCategory::Place,
                                                             ZC_ASSERT_NONNULL(valueSpan)};
            rightArm = PendingConditionalArm{
                zc::none, zc::mv(reference), zc::none, writeType, ZC_ASSERT_NONNULL(valueSpan),
                zc::none, writeValue};
          }
        }
      } else {
        if (literalIndex == zc::none) { return missingFact(); }
        size_t rhsLiteralSlot = 0;
        ZC_IF_SOME(index, literalIndex) { rhsLiteralSlot = index; }
        const auto& rhsLiteral = context.facts.literals().entries()[rhsLiteralSlot].value;
        if (rhsLiteral.type != writeType) { return invalidFact(); }
        rightArm =
            PendingConditionalArm{rhsLiteral.literal.clone(),   zc::none, zc::none,  writeType,
                                  ZC_ASSERT_NONNULL(valueSpan), zc::none, writeValue};
      }
      if (rightArm == zc::none) { return missingFact(); }
      writeValueRecord.binary = PendingLocalWriteBinary{zc::mv(leftArm),
                                                        zc::mv(ZC_ASSERT_NONNULL(rightArm)),
                                                        writeType,
                                                        writeType,
                                                        ZC_ASSERT_NONNULL(compoundOperation),
                                                        ZC_ASSERT_NONNULL(assignmentSpan),
                                                        false,
                                                        false,
                                                        write};
      ZC_ASSERT_NONNULL(writeValueRecord.binary).isCompoundAssignmentDesugar = true;
    } else if (binaryWriteValue) {
      if (field != zc::none) { return invalidFact(); }
      const ast::NodeId binaryLeft(tree.node(writeValue).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(writeValue).payload.words[ast::kBinaryExprRhsWord]);
      auto callIndex = context.facts.calls().indexOf(writeValue);
      auto leftSpan = context.compactRange(tree.node(binaryLeft).range);
      auto rightSpan = context.compactRange(tree.node(binaryRight).range);
      if (callIndex == zc::none || leftSpan == zc::none || rightSpan == zc::none ||
          !tree.contains(binaryLeft) || !tree.contains(binaryRight)) {
        return missingFact();
      }
      size_t callSlot = 0;
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      const auto& callFact = context.facts.calls().entries()[callSlot].value;
      const auto& call = callFact.invocation;
      const auto& selected = call.selected.variant();
      if (!selected.is<checker::checked::PrimitiveCallable>()) { return invalidFact(); }
      const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
      const bool comparison = isScalarComparisonOperation(operation);
      const bool arithmetic = isScalarArithmeticOperation(operation);
      // The operand type is the shared argument type; a comparison yields
      // the (bool) result while an arithmetic operator yields the operand
      // type. The write type is the target local type, so an arithmetic
      // write requires operandType == writeType.
      const auto binaryOperandType =
          call.arguments.size() == 2 ? call.arguments[0].sourceType : writeType;
      const bool operationSupported = comparison || (arithmetic && writeType == binaryOperandType);
      if (!operationSupported || callFact.node != writeValue ||
          call.calleeType != binaryOperandType || call.receiver != zc::none ||
          call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
          call.arguments.size() != 2 || call.arguments[0].sourceNode != binaryLeft ||
          call.arguments[0].sourceType != binaryOperandType ||
          call.arguments[1].sourceNode != binaryRight ||
          call.arguments[1].sourceType != binaryOperandType || call.successType != writeType ||
          call.resultType != writeType || call.substitutions != zc::none ||
          call.witnesses != zc::none || call.raises != zc::none) {
        return invalidFact();
      }
      // Build one binary operand recursively. A leaf operand is a scalar
      // literal, a resolved parameter, or the written user local
      // (`x = x + 1`). A nested binary operand (`x = (a + b) * c`)
      // validates its own call fact and recurses into its children,
      // producing a PendingConditionalArmBinary. Both operands share the
      // derived operand type; at least one is a non-literal (a
      // literal-vs-literal binary is rejected at admission).
      bool operandRejected = false;
      auto buildWriteOperandImpl =
          [&](auto&& self, ast::NodeId operandNode,
              const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingConditionalArm> {
        const bool operandIsLiteral = isScalarLiteral(tree.node(operandNode).kind);
        if (!operandIsLiteral) {
          // A nested binary operand: validate its call fact and recurse
          // into its operands.
          if (tree.node(operandNode).kind == ast::SyntaxKind::BinaryExpr) {
            auto nestedCallIndex = context.facts.calls().indexOf(operandNode);
            if (nestedCallIndex == zc::none) {
              operandRejected = true;
              return zc::none;
            }
            size_t nestedCallSlot = 0;
            ZC_IF_SOME(index, nestedCallIndex) { nestedCallSlot = index; }
            const auto& nestedCallFact = context.facts.calls().entries()[nestedCallSlot].value;
            const auto& nestedCall = nestedCallFact.invocation;
            const auto& nestedSelected = nestedCall.selected.variant();
            if (!nestedSelected.is<checker::checked::PrimitiveCallable>()) {
              operandRejected = true;
              return zc::none;
            }
            const auto nestedOperation =
                nestedSelected.get<checker::checked::PrimitiveCallable>().operation;
            const bool nestedComparison = isScalarComparisonOperation(nestedOperation);
            const bool nestedArithmetic = isScalarArithmeticOperation(nestedOperation);
            if (!nestedComparison && !nestedArithmetic) {
              operandRejected = true;
              return zc::none;
            }
            const auto nestedOperandType = nestedCall.arguments.size() == 2
                                               ? nestedCall.arguments[0].sourceType
                                               : binaryOperandType;
            const bool nestedOperationSupported =
                nestedComparison || (nestedArithmetic && binaryOperandType == nestedOperandType);
            if (!nestedOperationSupported || nestedCallFact.node != operandNode ||
                nestedCall.calleeType != nestedOperandType || nestedCall.receiver != zc::none ||
                nestedCall.receiverMode != zc::none || nestedCall.receiverAdjustment != zc::none ||
                nestedCall.arguments.size() != 2 ||
                nestedCall.arguments[0].sourceType != nestedOperandType ||
                nestedCall.arguments[1].sourceType != nestedOperandType ||
                nestedCall.successType != binaryOperandType ||
                nestedCall.resultType != binaryOperandType ||
                nestedCall.substitutions != zc::none || nestedCall.witnesses != zc::none ||
                nestedCall.raises != zc::none) {
              operandRejected = true;
              return zc::none;
            }
            const ast::NodeId nestedLeft(
                tree.node(operandNode).payload.words[ast::kBinaryExprLhsWord]);
            const ast::NodeId nestedRight(
                tree.node(operandNode).payload.words[ast::kBinaryExprRhsWord]);
            auto nestedLeftSpan = context.compactRange(tree.node(nestedLeft).range);
            auto nestedRightSpan = context.compactRange(tree.node(nestedRight).range);
            if (nestedLeftSpan == zc::none || nestedRightSpan == zc::none ||
                !tree.contains(nestedLeft) || !tree.contains(nestedRight)) {
              operandRejected = true;
              return zc::none;
            }
            auto nestedLeftArm = self(self, nestedLeft, ZC_ASSERT_NONNULL(nestedLeftSpan));
            auto nestedRightArm = self(self, nestedRight, ZC_ASSERT_NONNULL(nestedRightSpan));
            if (operandRejected || nestedLeftArm == zc::none || nestedRightArm == zc::none) {
              operandRejected = true;
              return zc::none;
            }
            auto nestedBinary = PendingConditionalArmBinary{
                zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(nestedLeftArm))),
                zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(nestedRightArm))),
                nestedOperandType, nestedOperation};
            return PendingConditionalArm{zc::none,          zc::none,    zc::none,
                                         binaryOperandType, operandSpan, zc::mv(nestedBinary),
                                         operandNode};
          }
          auto parameter = resolvedCallableParameter(context.bound.bindings(), operandNode);
          if (parameter != zc::none) {
            identity::CallableParameterId handle;
            ZC_IF_SOME(value, parameter) { handle = value; }
            auto authority = context.registries.callableParameter(handle);
            if (authority == zc::none) {
              operandRejected = true;
              return zc::none;
            }
            zc::Maybe<PendingConditionalArm> built;
            ZC_IF_SOME(entry, authority) {
              bool matches = false;
              for (const auto& parameterCandidate : parameters) {
                if (parameterCandidate.key == entry.key() &&
                    parameterCandidate.type == binaryOperandType) {
                  matches = true;
                }
              }
              if (!matches) {
                operandRejected = true;
              } else {
                auto reference = HirParameterReferenceExpression{
                    HirNodeId(), entry.key().clone(), binaryOperandType, HirValueCategory::Place,
                    operandSpan};
                built = PendingConditionalArm{zc::none,          zc::mv(reference), zc::none,
                                              binaryOperandType, operandSpan,       zc::none,
                                              operandNode};
              }
            }
            return built;
          }
          // A non-literal, non-parameter, non-binary operand resolves to
          // the written user local (`x = x + 1`): build a local-reference
          // arm.
          auto ownerBinding = resolvedOwnerLocal(context.bound.bindings(), operandNode);
          if (ownerBinding != zc::none &&
              ZC_ASSERT_NONNULL(ownerBinding) == ZC_ASSERT_NONNULL(targetBinding)) {
            auto reference =
                HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), binaryOperandType,
                                            HirValueCategory::Place, operandSpan};
            return PendingConditionalArm{zc::none,          zc::none,    zc::mv(reference),
                                         binaryOperandType, operandSpan, zc::none,
                                         operandNode};
          }
          operandRejected = true;
          return zc::none;
        }
        auto operandLiteralIndex = context.facts.literals().indexOf(operandNode);
        if (operandLiteralIndex == zc::none) {
          operandRejected = true;
          return zc::none;
        }
        size_t operandLiteralSlot = 0;
        ZC_IF_SOME(index, operandLiteralIndex) { operandLiteralSlot = index; }
        const auto& literalFact = context.facts.literals().entries()[operandLiteralSlot].value;
        if (literalFact.type != binaryOperandType) {
          operandRejected = true;
          return zc::none;
        }
        return PendingConditionalArm{literalFact.literal.clone(),
                                     zc::none,
                                     zc::none,
                                     binaryOperandType,
                                     operandSpan,
                                     zc::none,
                                     operandNode};
      };
      auto buildWriteOperand = [&](ast::NodeId node, const ir::CompactSpan& span) {
        return buildWriteOperandImpl(buildWriteOperandImpl, node, span);
      };
      auto leftOperand = buildWriteOperand(binaryLeft, ZC_ASSERT_NONNULL(leftSpan));
      auto rightOperand = buildWriteOperand(binaryRight, ZC_ASSERT_NONNULL(rightSpan));
      if (operandRejected || leftOperand == zc::none || rightOperand == zc::none) {
        return invalidFact();
      }
      writeValueRecord.binary = PendingLocalWriteBinary{zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                                        zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                                                        binaryOperandType,
                                                        writeType,
                                                        operation,
                                                        ZC_ASSERT_NONNULL(valueSpan),
                                                        false,
                                                        false,
                                                        writeValue};
    } else if (referenceValue) {
      auto parameter = resolvedCallableParameter(context.bound.bindings(), writeValue);
      if (parameter == zc::none) { return missingFact(); }
      ZC_IF_SOME(handle, parameter) {
        auto authority = context.registries.callableParameter(handle);
        if (authority == zc::none) { return missingFact(); }
        ZC_IF_SOME(entry, authority) {
          bool matches = false;
          for (const auto& candidate : parameters) {
            if (candidate.key == entry.key() && candidate.type == writeType) { matches = true; }
          }
          if (!matches) { return invalidFact(); }
          writeValueRecord.parameter = HirParameterReferenceExpression{
              HirNodeId(), entry.key().clone(), writeType, HirValueCategory::Place,
              ZC_ASSERT_NONNULL(valueSpan)};
        }
      }
    } else {
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& sourceLiteral = context.facts.literals().entries()[literalSlot].value;
      if (sourceLiteral.type != writeType ||
          !context.spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(valueSpan))) {
        return invalidFact();
      }
      writeValueRecord.literal = sourceLiteral.literal.clone();
    }
    bool firstFieldWrite = false;
    ZC_IF_SOME(currentField, field) {
      firstFieldWrite = true;
      for (const auto& previous : localWrites) {
        ZC_IF_SOME(previousField, previous.field) {
          if (previousField == currentField) {
            firstFieldWrite = false;
            break;
          }
        }
      }
    }
    const auto kind = shape.localInitializer == zc::none
                          ? (field != zc::none ? (firstFieldWrite ? HirLocalWriteKind::Initialize
                                                                  : HirLocalWriteKind::Overwrite)
                                               : (writeIndex == 0 ? HirLocalWriteKind::Initialize
                                                                  : HirLocalWriteKind::Overwrite))
                          : HirLocalWriteKind::Overwrite;
    localWrites.add(HirLocalWriteStatement{HirNodeId(), HirLocalId(), zc::mv(field), writeType,
                                           HirNodeId(), kind, ZC_ASSERT_NONNULL(assignmentSpan),
                                           ZC_ASSERT_NONNULL(valueSpan)});
    localWriteValues.add(zc::mv(writeValueRecord));
  }
  return zc::none;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectLocalReturnOperation() {
  // A prefix increment/decrement in return position (`return ++x;`)
  // desugars to a binary write (`x = x +/- 1`) followed by a local
  // reference return. The UnaryExpression node carries the call fact;
  // the binary and its literal operand are synthetic, so the write
  // pools into the same increment-write digest as the
  // expression-statement form.
  if (shape.returnsLocalIncrement) {
    const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
        tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]);
    if (unaryOp != ast::UnaryOperatorKind::PreIncrement &&
        unaryOp != ast::UnaryOperatorKind::PreDecrement) {
      return invalidFact();
    }
    const ast::NodeId unaryTarget(
        tree.node(shape.value).payload.words[ast::kUnaryExpressionOperandWord]);
    auto unaryTypeIndex = context.facts.nodeTypes().indexOf(shape.value);
    auto unaryTargetTypeIndex = context.facts.nodeTypes().indexOf(unaryTarget);
    auto unaryCallIndex = context.facts.calls().indexOf(shape.value);
    auto unarySpan = context.compactRange(tree.node(shape.value).range);
    auto unaryTargetBinding = resolvedOwnerLocal(context.bound.bindings(), unaryTarget);
    auto unaryReturnBinding = resolvedOwnerLocal(context.bound.bindings(), shape.localReference);
    if (unaryTypeIndex == zc::none || unaryTargetTypeIndex == zc::none ||
        unaryCallIndex == zc::none || unarySpan == zc::none || unaryTargetBinding == zc::none ||
        unaryReturnBinding == zc::none || unaryTargetBinding != unaryReturnBinding) {
      return missingFact();
    }
    size_t unaryTypeSlot = 0;
    size_t unaryTargetSlot = 0;
    ZC_IF_SOME(index, unaryTypeIndex) { unaryTypeSlot = index; }
    ZC_IF_SOME(index, unaryTargetTypeIndex) { unaryTargetSlot = index; }
    const auto& unaryType = context.facts.nodeTypes().entries()[unaryTypeSlot].value;
    const auto& unaryTargetType = context.facts.nodeTypes().entries()[unaryTargetSlot].value;
    if (local == zc::none || unaryType != unaryTargetType) { return invalidFact(); }
    size_t unaryCallSlot = 0;
    ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
    const auto& unaryCallFact = context.facts.calls().entries()[unaryCallSlot].value;
    const auto& unaryCall = unaryCallFact.invocation;
    const auto& unarySelected = unaryCall.selected.variant();
    if (!unarySelected.is<checker::checked::PrimitiveCallable>() ||
        unaryCallFact.node != shape.value || unaryCall.calleeType != unaryTargetType ||
        unaryCall.receiver != zc::none || unaryCall.receiverMode != zc::none ||
        unaryCall.receiverAdjustment != zc::none || unaryCall.arguments.size() != 1 ||
        unaryCall.arguments[0].sourceNode != unaryTarget ||
        unaryCall.arguments[0].sourceType != unaryTargetType ||
        unaryCall.successType != unaryTargetType || unaryCall.resultType != unaryTargetType ||
        unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
        unaryCall.raises != zc::none) {
      return invalidFact();
    }
    const auto unaryOperation = unarySelected.get<checker::checked::PrimitiveCallable>().operation;
    if (unaryOperation != checker::PrimitiveOperation::PreIncrement &&
        unaryOperation != checker::PrimitiveOperation::PreDecrement) {
      return invalidFact();
    }
    const auto binaryOperation = unaryOperation == checker::PrimitiveOperation::PreIncrement
                                     ? checker::PrimitiveOperation::Add
                                     : checker::PrimitiveOperation::Sub;
    auto unitMagnitude = zc::heapArray<uint8_t>(1);
    unitMagnitude[0] = 1;
    auto syntheticOne =
        checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
            checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
    auto unaryTargetSpan = context.compactRange(tree.node(unaryTarget).range);
    if (unaryTargetSpan == zc::none) { return missingFact(); }
    auto leftReference =
        HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), unaryTargetType,
                                    HirValueCategory::Place, ZC_ASSERT_NONNULL(unaryTargetSpan)};
    auto leftArm = PendingConditionalArm{zc::none,
                                         zc::none,
                                         zc::mv(leftReference),
                                         unaryTargetType,
                                         ZC_ASSERT_NONNULL(unaryTargetSpan),
                                         zc::none,
                                         unaryTarget};
    auto rightArm = PendingConditionalArm{zc::mv(syntheticOne), zc::none, zc::none, unaryTargetType,
                                          ZC_ASSERT_NONNULL(unarySpan)};
    PendingLocalWriteValue unaryWriteValue;
    unaryWriteValue.binary = PendingLocalWriteBinary{zc::mv(leftArm), zc::mv(rightArm),
                                                     unaryTargetType, unaryTargetType,
                                                     binaryOperation, ZC_ASSERT_NONNULL(unarySpan),
                                                     false,           false,
                                                     shape.value};
    ZC_ASSERT_NONNULL(unaryWriteValue.binary).isIncrementDesugar = true;
    localWrites.add(HirLocalWriteStatement{
        HirNodeId(), HirLocalId(), zc::none, unaryTargetType, HirNodeId(),
        HirLocalWriteKind::Overwrite, ZC_ASSERT_NONNULL(unarySpan), ZC_ASSERT_NONNULL(unarySpan)});
    localWriteValues.add(zc::mv(unaryWriteValue));
  }
  // A postfix increment/decrement in return position (`return x++;`)
  // returns the old value. The increment write is dead (the local is
  // destroyed after return) and elides to a local reference return. The
  // PostfixExpression node carries the call fact; validate it without
  // emitting a write.
  if (shape.returnsLocalPostfixIncrement) {
    const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
        tree.node(shape.value).payload.words[ast::kPostfixExpressionOpWord]);
    if (postfixOp != ast::PostfixOperatorKind::Increment &&
        postfixOp != ast::PostfixOperatorKind::Decrement) {
      return invalidFact();
    }
    const ast::NodeId postfixTarget(
        tree.node(shape.value).payload.words[ast::kPostfixExpressionOperandWord]);
    auto postfixTypeIndex = context.facts.nodeTypes().indexOf(shape.value);
    auto postfixTargetTypeIndex = context.facts.nodeTypes().indexOf(postfixTarget);
    auto postfixCallIndex = context.facts.calls().indexOf(shape.value);
    auto postfixSpan = context.compactRange(tree.node(shape.value).range);
    auto postfixTargetBinding = resolvedOwnerLocal(context.bound.bindings(), postfixTarget);
    auto postfixReturnBinding = resolvedOwnerLocal(context.bound.bindings(), shape.localReference);
    if (postfixTypeIndex == zc::none || postfixTargetTypeIndex == zc::none ||
        postfixCallIndex == zc::none || postfixSpan == zc::none ||
        postfixTargetBinding == zc::none || postfixReturnBinding == zc::none ||
        postfixTargetBinding != postfixReturnBinding) {
      return missingFact();
    }
    size_t postfixTypeSlot = 0;
    size_t postfixTargetSlot = 0;
    ZC_IF_SOME(index, postfixTypeIndex) { postfixTypeSlot = index; }
    ZC_IF_SOME(index, postfixTargetTypeIndex) { postfixTargetSlot = index; }
    const auto& postfixType = context.facts.nodeTypes().entries()[postfixTypeSlot].value;
    const auto& postfixTargetType = context.facts.nodeTypes().entries()[postfixTargetSlot].value;
    if (local == zc::none || postfixType != postfixTargetType) { return invalidFact(); }
    size_t postfixCallSlot = 0;
    ZC_IF_SOME(index, postfixCallIndex) { postfixCallSlot = index; }
    const auto& postfixCallFact = context.facts.calls().entries()[postfixCallSlot].value;
    const auto& postfixCall = postfixCallFact.invocation;
    const auto& postfixSelected = postfixCall.selected.variant();
    if (!postfixSelected.is<checker::checked::PrimitiveCallable>() ||
        postfixCallFact.node != shape.value || postfixCall.calleeType != postfixTargetType ||
        postfixCall.receiver != zc::none || postfixCall.receiverMode != zc::none ||
        postfixCall.receiverAdjustment != zc::none || postfixCall.arguments.size() != 1 ||
        postfixCall.arguments[0].sourceNode != postfixTarget ||
        postfixCall.arguments[0].sourceType != postfixTargetType ||
        postfixCall.successType != postfixTargetType ||
        postfixCall.resultType != postfixTargetType || postfixCall.substitutions != zc::none ||
        postfixCall.witnesses != zc::none || postfixCall.raises != zc::none) {
      return invalidFact();
    }
    const auto postfixOperation =
        postfixSelected.get<checker::checked::PrimitiveCallable>().operation;
    if (postfixOperation != checker::PrimitiveOperation::PostIncrement &&
        postfixOperation != checker::PrimitiveOperation::PostDecrement) {
      return invalidFact();
    }
  }
  // A primitive unary return (`return !x;` / `return +x;` / etc.)
  // desugars to an equivalent binary with a synthetic constant operand
  // (e.g. `!x` -> `x == false`). The UnaryExpression node carries the
  // call fact; the binary and its synthetic operand have no AST nodes.
  // The return value is the desugared binary, not a local reference.
  if (shape.returnsPrimitiveUnary) {
    auto unaryTypeIndex = context.facts.nodeTypes().indexOf(shape.value);
    auto unaryCallIndex = context.facts.calls().indexOf(shape.value);
    auto unarySpan = context.compactRange(tree.node(shape.value).range);
    if (unaryTypeIndex == zc::none || unaryCallIndex == zc::none || unarySpan == zc::none) {
      return missingFact();
    }
    size_t unaryTypeSlot = 0;
    ZC_IF_SOME(index, unaryTypeIndex) { unaryTypeSlot = index; }
    const auto& unaryType = context.facts.nodeTypes().entries()[unaryTypeSlot].value;
    size_t unaryCallSlot = 0;
    ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
    const auto& unaryCallFact = context.facts.calls().entries()[unaryCallSlot].value;
    const auto& unaryCall = unaryCallFact.invocation;
    const auto& unarySelected = unaryCall.selected.variant();
    if (!unarySelected.is<checker::checked::PrimitiveCallable>() ||
        unaryCallFact.node != shape.value || unaryCall.receiver != zc::none ||
        unaryCall.receiverMode != zc::none || unaryCall.receiverAdjustment != zc::none ||
        unaryCall.arguments.size() != 1 ||
        unaryCall.arguments[0].sourceNode != shape.localReference ||
        unaryCall.successType != unaryType || unaryCall.resultType != unaryType ||
        unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
        unaryCall.raises != zc::none) {
      return invalidFact();
    }
    const auto unaryOperation = unarySelected.get<checker::checked::PrimitiveCallable>().operation;
    if (!isScalarUnaryOperation(unaryOperation)) { return invalidFact(); }
    auto operandKind = primitiveKindOf(context.checkedTypes, unaryType);
    if (operandKind == zc::none) { return invalidFact(); }
    auto desugar = desugarPrimitiveUnary(unaryOperation, ZC_ASSERT_NONNULL(operandKind));
    if (desugar == zc::none) { return invalidFact(); }
    auto operandSpan = context.compactRange(tree.node(shape.localReference).range);
    if (operandSpan == zc::none) { return missingFact(); }
    auto localArm = PendingConditionalArm{
        zc::none,
        zc::none,
        HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), unaryType, HirValueCategory::Place,
                                    ZC_ASSERT_NONNULL(operandSpan)},
        unaryType,
        ZC_ASSERT_NONNULL(operandSpan),
        zc::none,
        shape.localReference};
    auto syntheticArm =
        PendingConditionalArm{ZC_ASSERT_NONNULL(desugar).syntheticValue.clone(), zc::none, zc::none,
                              unaryType, ZC_ASSERT_NONNULL(unarySpan)};
    if (ZC_ASSERT_NONNULL(desugar).syntheticOnLeft) {
      comparisonReturn = PendingEqualityCondition{zc::mv(syntheticArm),
                                                  zc::mv(localArm),
                                                  unaryType,
                                                  unaryType,
                                                  ZC_ASSERT_NONNULL(desugar).binaryOperation,
                                                  ZC_ASSERT_NONNULL(unarySpan),
                                                  true,
                                                  ast::NodeId()};
    } else {
      comparisonReturn = PendingEqualityCondition{zc::mv(localArm),
                                                  zc::mv(syntheticArm),
                                                  unaryType,
                                                  unaryType,
                                                  ZC_ASSERT_NONNULL(desugar).binaryOperation,
                                                  ZC_ASSERT_NONNULL(unarySpan),
                                                  true,
                                                  ast::NodeId()};
    }
  }
  if (shape.returnsPrimitiveBinary) {
    // Explicit primitive binary return: `let x: T = <lit>;
    // return x <op> <operand>;`. The two operands are real AST nodes, so
    // both carry checker-produced node-type facts. The operation comes
    // from the binary's own checked call fact, the same source the unary
    // desugar uses, but no synthetic operand is fabricated here.
    auto binaryTypeIndex = context.facts.nodeTypes().indexOf(shape.value);
    auto binaryCallIndex = context.facts.calls().indexOf(shape.value);
    auto binarySpan = context.compactRange(tree.node(shape.value).range);
    if (binaryTypeIndex == zc::none || binaryCallIndex == zc::none || binarySpan == zc::none) {
      return missingFact();
    }
    size_t binaryTypeSlot = 0;
    ZC_IF_SOME(index, binaryTypeIndex) { binaryTypeSlot = index; }
    const auto& binaryType = context.facts.nodeTypes().entries()[binaryTypeSlot].value;
    size_t binaryCallSlot = 0;
    ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
    const auto& binaryCallFact = context.facts.calls().entries()[binaryCallSlot].value;
    const auto& binaryCall = binaryCallFact.invocation;
    const auto& binarySelected = binaryCall.selected.variant();
    if (!binarySelected.is<checker::checked::PrimitiveCallable>() ||
        binaryCallFact.node != shape.value || binaryCall.receiver != zc::none ||
        binaryCall.receiverMode != zc::none || binaryCall.receiverAdjustment != zc::none ||
        binaryCall.arguments.size() != 2 ||
        binaryCall.arguments[0].sourceNode != shape.primitiveBinaryLeft ||
        binaryCall.arguments[1].sourceNode != shape.primitiveBinaryRight ||
        binaryCall.successType != binaryType || binaryCall.resultType != binaryType ||
        binaryCall.substitutions != zc::none || binaryCall.witnesses != zc::none ||
        binaryCall.raises != zc::none) {
      return invalidFact();
    }
    const auto binaryOperation =
        binarySelected.get<checker::checked::PrimitiveCallable>().operation;
    if (!isScalarArithmeticOperation(binaryOperation)) { return invalidFact(); }
    // Classifies one operand leaf as a scalar literal or the declared
    // local; the shape layer already settled that every identifier
    // operand names the local.
    const auto classifyOperand = [&](ast::NodeId operandNode) -> zc::Maybe<PendingConditionalArm> {
      auto operandSpan = context.compactRange(tree.node(operandNode).range);
      auto operandTypeIndex = context.facts.nodeTypes().indexOf(operandNode);
      if (operandSpan == zc::none || operandTypeIndex == zc::none) { return zc::none; }
      size_t operandTypeSlot = 0;
      ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
      const auto& operandType = context.facts.nodeTypes().entries()[operandTypeSlot].value;
      if (isScalarLiteral(tree.node(operandNode).kind)) {
        auto literalIndex = context.facts.literals().indexOf(operandNode);
        if (literalIndex == zc::none) { return zc::none; }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
        if (literalFact.type != operandType ||
            !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(operandSpan))) {
          return zc::none;
        }
        return PendingConditionalArm{
            literalFact.literal.clone(),    zc::none, zc::none,   operandType,
            ZC_ASSERT_NONNULL(operandSpan), zc::none, operandNode};
      }
      if (tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) { return zc::none; }
      if (shape.localPattern == ast::NodeId() ||
          !matchesLocalReference(tree, shape.localPattern, operandNode)) {
        return zc::none;
      }
      return PendingConditionalArm{
          zc::none,
          zc::none,
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), operandType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)},
          operandType,
          ZC_ASSERT_NONNULL(operandSpan),
          zc::none,
          operandNode};
    };
    auto leftArm = classifyOperand(shape.primitiveBinaryLeft);
    auto rightArm = classifyOperand(shape.primitiveBinaryRight);
    if (leftArm == zc::none || rightArm == zc::none) { return missingFact(); }
    // Every admitted operator returns its operand type, so the callee's
    // parameter type and the binary's checked type agree here.
    const auto binaryOperandType = binaryCall.calleeType;
    ZC_IF_SOME(left, leftArm) {
      ZC_IF_SOME(right, rightArm) {
        comparisonReturn =
            PendingEqualityCondition{zc::mv(left), zc::mv(right),   binaryOperandType,
                                     binaryType,   binaryOperation, ZC_ASSERT_NONNULL(binarySpan),
                                     false,        shape.value};
        ZC_IREQUIRE(binaryOperandType == binaryType,
                    "an admitted primitive arithmetic operator returns its operand type");
      }
    }
  }
  if (shape.returnsStaticLength) {
    ZC_IF_SOME(initializer, shape.localInitializer) {
      literal = context.lowerStaticLength(shape.value, shape.localPattern, initializer, valueType);
    }
    if (literal == zc::none) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     context.sourceFiles.expand(valueSpanValue));
    }
    returnsStaticLength = true;
  }
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
