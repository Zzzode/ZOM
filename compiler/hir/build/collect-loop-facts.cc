// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

zc::OneOf<LoopFacts, HirBuildResult> HirBuildContext::collectLoopFacts(
    const CallableSite& site, identity::SemanticTypeId resultType,
    zc::ArrayPtr<const HirParameter> parameters) {
  const auto& shape = site.shape;
  const auto ordinal = site.ordinal;
  const auto& tree = bound.tree();
  LoopFacts loops;
  if (shape.isLoopBody && tree.contains(shape.loopCondition) &&
      tree.node(shape.loopCondition).kind == ast::SyntaxKind::BinaryExpr) {
    const auto conditionType = facts.nodeTypes().entryFor(shape.loopCondition);
    const auto accumulator =
        ownerLocalBindingForPattern(bound.definitions(), shape.localPattern, tree);
    const auto loopSpan = compactRange(tree.node(shape.loopStatement).range);
    zc::Maybe<ir::CompactSpan> breakSpan;
    zc::Maybe<ir::CompactSpan> continueSpan;
    if (shape.loopBodyBreak) breakSpan = compactRange(tree.node(shape.loopBodyBreak).range);
    if (shape.loopBodyContinue)
      continueSpan = compactRange(tree.node(shape.loopBodyContinue).range);
    const auto invariant = [&](ir::IrFailureKind kind) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction, kind, module,
                                           registries, ordinal + 2);
    };
    if (conditionType == zc::none || accumulator == zc::none || loopSpan == zc::none ||
        (shape.loopBodyBreak && breakSpan == zc::none) ||
        (shape.loopBodyContinue && continueSpan == zc::none)) {
      return invariant(ir::IrFailureKind::MissingRequiredFact);
    }
    const auto conditionResultType = ZC_ASSERT_NONNULL(conditionType).value;
    if (!isBoolSemanticType(checkedTypes, conditionResultType)) {
      return invariant(ir::IrFailureKind::InvalidFact);
    }

    using ConditionResult = zc::OneOf<PendingConditionalArm, ir::IrFailureKind>;
    const auto collectCondition = [&](auto&& collect, ast::NodeId source,
                                      identity::SemanticTypeId expected) -> ConditionResult {
      if (!tree.contains(source)) return ir::IrFailureKind::InvalidFact;
      const auto& syntax = tree.node(source);
      const auto type = facts.nodeTypes().entryFor(source);
      const auto span = compactRange(syntax.range);
      if (type == zc::none || span == zc::none) return ir::IrFailureKind::MissingRequiredFact;
      if (ZC_ASSERT_NONNULL(type).value != expected) return ir::IrFailureKind::InvalidFact;
      const auto sourceSpan = ZC_ASSERT_NONNULL(span);
      PendingConditionalArm operand{zc::none, zc::none, zc::none, expected, sourceSpan};
      operand.sourceNode = source;
      if (syntax.kind == ast::SyntaxKind::IdentExpr) {
        if (resolvedOwnerLocal(bound.bindings(), source) == accumulator) {
          operand.local = HirLocalReferenceExpression{HirNodeId{}, hirLocalId(1), expected,
                                                      HirValueCategory::Place, sourceSpan};
          return operand;
        }
        ZC_IF_SOME(handle, resolvedCallableParameter(bound.bindings(), source)) {
          ZC_IF_SOME(entry, registries.callableParameter(handle)) {
            for (const auto& parameter : parameters) {
              if (parameter.key == entry.key() && parameter.type == expected) {
                operand.parameter =
                    HirParameterReferenceExpression{HirNodeId{}, entry.key().clone(), expected,
                                                    HirValueCategory::Place, sourceSpan};
                return operand;
              }
            }
          }
        }
        return ir::IrFailureKind::UnsupportedSourceConstruct;
      }
      if (isScalarLiteral(syntax.kind)) {
        const auto literal = facts.literals().entryFor(source);
        if (literal == zc::none) return ir::IrFailureKind::MissingRequiredFact;
        const auto& fact = ZC_ASSERT_NONNULL(literal).value;
        if (fact.node != source || fact.type != expected ||
            !spanMatches(fact.sourceSpan, sourceSpan)) {
          return ir::IrFailureKind::InvalidFact;
        }
        operand.literal = fact.literal.clone();
        return operand;
      }
      if (syntax.kind != ast::SyntaxKind::BinaryExpr) {
        return ir::IrFailureKind::UnsupportedSourceConstruct;
      }
      const auto checkedCall = facts.calls().entryFor(source);
      if (checkedCall == zc::none) return ir::IrFailureKind::MissingRequiredFact;
      const auto& call = ZC_ASSERT_NONNULL(checkedCall).value.invocation;
      const auto& selected = call.selected.variant();
      if (!selected.is<checker::checked::PrimitiveCallable>()) {
        return ir::IrFailureKind::UnsupportedSourceConstruct;
      }
      const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
      const bool comparison = source == shape.loopCondition;
      if (comparison ? !isScalarComparisonOperation(operation)
                     : !isScalarArithmeticOperation(operation)) {
        return ir::IrFailureKind::UnsupportedSourceConstruct;
      }
      const ast::NodeId leftNode(syntax.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId rightNode(syntax.payload.words[ast::kBinaryExprRhsWord]);
      const auto operandType = call.calleeType;
      if (call.arguments.size() != 2 || call.successType != expected ||
          call.resultType != expected || (!comparison && operandType != expected) ||
          call.receiver != zc::none || call.receiverMode != zc::none ||
          call.receiverAdjustment != zc::none || call.raises != zc::none ||
          call.substitutions != zc::none || call.witnesses != zc::none) {
        return ir::IrFailureKind::InvalidFact;
      }
      const auto matchesArgument = [&](const auto& argument, ast::NodeId node) {
        return argument.sourceNode == node && argument.sourceType == operandType &&
               argument.parameterType == operandType && argument.adjustment == zc::none;
      };
      if (!matchesArgument(call.arguments[0], leftNode) ||
          !matchesArgument(call.arguments[1], rightNode)) {
        return ir::IrFailureKind::InvalidFact;
      }
      auto left = collect(collect, leftNode, operandType);
      if (left.template is<ir::IrFailureKind>()) return left.template get<ir::IrFailureKind>();
      auto right = collect(collect, rightNode, operandType);
      if (right.template is<ir::IrFailureKind>()) return right.template get<ir::IrFailureKind>();
      operand.binary = PendingConditionalArmBinary{
          zc::heap<PendingConditionalArm>(zc::mv(left).template get<PendingConditionalArm>()),
          zc::heap<PendingConditionalArm>(zc::mv(right).template get<PendingConditionalArm>()),
          operandType, operation, source};
      return operand;
    };
    auto condition = collectCondition(collectCondition, shape.loopCondition, conditionResultType);
    if (condition.is<ir::IrFailureKind>()) {
      const auto failure = condition.get<ir::IrFailureKind>();
      if (failure == ir::IrFailureKind::UnsupportedSourceConstruct) {
        return rejectHirCapability<HirModuleCandidate>(
            site.definition.definition, registries, failure,
            sourceFiles.expand(
                ZC_ASSERT_NONNULL(compactRange(tree.node(shape.loopCondition).range))));
      }
      return invariant(failure);
    }
    loops.comparisonLoopBodyReturn =
        PendingComparisonLoopBodyReturn{zc::mv(condition).get<PendingConditionalArm>(),
                                        ZC_ASSERT_NONNULL(loopSpan),
                                        zc::mv(breakSpan),
                                        zc::mv(continueSpan),
                                        shape.isDoWhileLoopBody,
                                        shape.loopStatement,
                                        shape.returnStatement};
  } else if (shape.isLoopBody && !shape.isDoWhileLoopBody) {
    auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.loopCondition);
    auto conditionTypeIndex = facts.nodeTypes().indexOf(shape.loopCondition);
    auto conditionSpan = compactRange(tree.node(shape.loopCondition).range);
    auto loopSpan = compactRange(tree.node(shape.loopStatement).range);
    if (conditionParameter == zc::none || conditionTypeIndex == zc::none ||
        conditionSpan == zc::none || loopSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    identity::CallableParameterId conditionHandle;
    ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
    auto conditionAuthority = registries.callableParameter(conditionHandle);
    if (conditionAuthority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t conditionTypeSlot = 0;
    ZC_IF_SOME(index, conditionTypeIndex) { conditionTypeSlot = index; }
    const auto conditionType = facts.nodeTypes().entries()[conditionTypeSlot].value;
    zc::Maybe<ir::CompactSpan> breakSpan;
    zc::Maybe<ir::CompactSpan> continueSpan;
    if (shape.loopBodyBreak) {
      breakSpan = compactRange(tree.node(shape.loopBodyBreak).range);
      if (breakSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
    }
    if (shape.loopBodyContinue) {
      continueSpan = compactRange(tree.node(shape.loopBodyContinue).range);
      if (continueSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
    }
    ZC_IF_SOME(entry, conditionAuthority) {
      auto conditionRef = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                          conditionType, HirValueCategory::Place,
                                                          ZC_ASSERT_NONNULL(conditionSpan)};
      loops.loopBodyReturn =
          PendingLoopBodyReturn{zc::mv(conditionRef), ZC_ASSERT_NONNULL(loopSpan),
                                zc::mv(breakSpan), zc::mv(continueSpan), shape.loopStatement};
    }
    if (loops.loopBodyReturn == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
  }
  // For-loop shape: `for (let id = <lit>; <ident> <cmp> <lit>;
  // <ident> = <binary>) {}` followed by a scalar return. The for-loop
  // desugars to a leading local binding plus a loop whose condition is the
  // comparison and whose body is the update write. Resolve the init local,
  // the comparison condition, and the update write into a self-contained
  // pending carrier; the lowering function allocates the node ids.
  if (shape.isForLoop) {
    // Init: let declaration with one identifier-pattern declarator and a
    // scalar literal initializer. The pattern resolves to the loop local.
    const auto& letNode = tree.node(shape.forLoopInit);
    const ast::NodeId declarations(letNode.payload.words[ast::kLetStmtDeclarationsWord]);
    const ast::NodeList declarators{
        tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
        tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
    if (!tree.contains(declarations) ||
        tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList ||
        !tree.contains(declarators) || declarators.size != 1) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto declarator = tree.list(declarators)[0];
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
        !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto initBinding = ownerLocalBindingForPattern(bound.definitions(), pattern, tree);
    auto initTypeIndex = facts.nodeTypes().indexOf(initializer);
    auto initLiteralIndex = facts.literals().indexOf(initializer);
    auto patternSpan = compactRange(tree.node(pattern).range);
    auto initializerSpan = compactRange(tree.node(initializer).range);
    // Cond: binary comparison with an identifier left operand (the loop
    // local) and a scalar literal right operand.
    const auto& condNode = tree.node(shape.forLoopCond);
    const ast::NodeId condLhs(condNode.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId condRhs(condNode.payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(condLhs) || tree.node(condLhs).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(condRhs) || !isScalarLiteral(tree.node(condRhs).kind)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto condResultTypeIndex = facts.nodeTypes().indexOf(shape.forLoopCond);
    auto condCallIndex = facts.calls().indexOf(shape.forLoopCond);
    auto condLhsTypeIndex = facts.nodeTypes().indexOf(condLhs);
    auto condRhsTypeIndex = facts.nodeTypes().indexOf(condRhs);
    auto condLhsBinding = resolvedOwnerLocal(bound.bindings(), condLhs);
    auto condRhsLiteralIndex = facts.literals().indexOf(condRhs);
    auto condSpan = compactRange(condNode.range);
    auto condLhsSpan = compactRange(tree.node(condLhs).range);
    auto condRhsSpan = compactRange(tree.node(condRhs).range);
    // Update: assignment of an arithmetic binary to the loop local. The
    // binary's left operand is the loop local and its right operand is a
    // scalar literal.
    const auto& updateNode = tree.node(shape.forLoopUpdate);
    const ast::NodeId updateTarget(updateNode.payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId updateValueNode(updateNode.payload.words[ast::kAssignmentExprRhsWord]);
    if (!tree.contains(updateTarget) ||
        tree.node(updateTarget).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(updateValueNode) ||
        tree.node(updateValueNode).kind != ast::SyntaxKind::BinaryExpr) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& updateValueBin = tree.node(updateValueNode);
    const ast::NodeId updateLhs(updateValueBin.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId updateRhs(updateValueBin.payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(updateLhs) || tree.node(updateLhs).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(updateRhs) || !isScalarLiteral(tree.node(updateRhs).kind)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto updateTargetBinding = resolvedOwnerLocal(bound.bindings(), updateTarget);
    auto updateValueTypeIndex = facts.nodeTypes().indexOf(updateValueNode);
    auto updateCallIndex = facts.calls().indexOf(updateValueNode);
    auto updateLhsTypeIndex = facts.nodeTypes().indexOf(updateLhs);
    auto updateRhsTypeIndex = facts.nodeTypes().indexOf(updateRhs);
    auto updateLhsBinding = resolvedOwnerLocal(bound.bindings(), updateLhs);
    auto updateRhsLiteralIndex = facts.literals().indexOf(updateRhs);
    auto updateSpan = compactRange(updateNode.range);
    auto updateValueSpan = compactRange(updateValueBin.range);
    auto updateLhsSpan = compactRange(tree.node(updateLhs).range);
    auto updateRhsSpan = compactRange(tree.node(updateRhs).range);
    auto loopSpan = compactRange(tree.node(shape.forLoopStatement).range);
    zc::Maybe<ir::CompactSpan> breakSpan;
    zc::Maybe<ir::CompactSpan> continueSpan;
    if (shape.forLoopBodyBreak) {
      breakSpan = compactRange(tree.node(shape.forLoopBodyBreak).range);
      if (breakSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
    }
    if (shape.forLoopBodyContinue) {
      continueSpan = compactRange(tree.node(shape.forLoopBodyContinue).range);
      if (continueSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
    }
    if (initBinding == zc::none || initTypeIndex == zc::none || initLiteralIndex == zc::none ||
        patternSpan == zc::none || initializerSpan == zc::none || condResultTypeIndex == zc::none ||
        condCallIndex == zc::none || condLhsTypeIndex == zc::none || condRhsTypeIndex == zc::none ||
        condLhsBinding == zc::none || condRhsLiteralIndex == zc::none || condSpan == zc::none ||
        condLhsSpan == zc::none || condRhsSpan == zc::none || updateTargetBinding == zc::none ||
        updateValueTypeIndex == zc::none || updateCallIndex == zc::none ||
        updateLhsTypeIndex == zc::none || updateRhsTypeIndex == zc::none ||
        updateLhsBinding == zc::none || updateRhsLiteralIndex == zc::none ||
        updateSpan == zc::none || updateValueSpan == zc::none || updateLhsSpan == zc::none ||
        updateRhsSpan == zc::none || loopSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    // Every identifier operand must resolve to the same owner local (the
    // init loop local); a parameter or a different local has no lowering.
    if (ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(condLhsBinding) ||
        ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(updateTargetBinding) ||
        ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(updateLhsBinding)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    size_t initTypeSlot = 0;
    size_t initLiteralSlot = 0;
    size_t condResultTypeSlot = 0;
    size_t condCallSlot = 0;
    size_t condLhsTypeSlot = 0;
    size_t condRhsTypeSlot = 0;
    size_t condRhsLiteralSlot = 0;
    size_t updateValueTypeSlot = 0;
    size_t updateCallSlot = 0;
    size_t updateLhsTypeSlot = 0;
    size_t updateRhsTypeSlot = 0;
    size_t updateRhsLiteralSlot = 0;
    ZC_IF_SOME(index, initTypeIndex) { initTypeSlot = index; }
    ZC_IF_SOME(index, initLiteralIndex) { initLiteralSlot = index; }
    ZC_IF_SOME(index, condResultTypeIndex) { condResultTypeSlot = index; }
    ZC_IF_SOME(index, condCallIndex) { condCallSlot = index; }
    ZC_IF_SOME(index, condLhsTypeIndex) { condLhsTypeSlot = index; }
    ZC_IF_SOME(index, condRhsTypeIndex) { condRhsTypeSlot = index; }
    ZC_IF_SOME(index, condRhsLiteralIndex) { condRhsLiteralSlot = index; }
    ZC_IF_SOME(index, updateValueTypeIndex) { updateValueTypeSlot = index; }
    ZC_IF_SOME(index, updateCallIndex) { updateCallSlot = index; }
    ZC_IF_SOME(index, updateLhsTypeIndex) { updateLhsTypeSlot = index; }
    ZC_IF_SOME(index, updateRhsTypeIndex) { updateRhsTypeSlot = index; }
    ZC_IF_SOME(index, updateRhsLiteralIndex) { updateRhsLiteralSlot = index; }
    const auto initType = facts.nodeTypes().entries()[initTypeSlot].value;
    const auto& initLiteralFact = facts.literals().entries()[initLiteralSlot].value;
    const auto condResultType = facts.nodeTypes().entries()[condResultTypeSlot].value;
    const auto condLhsType = facts.nodeTypes().entries()[condLhsTypeSlot].value;
    const auto condRhsType = facts.nodeTypes().entries()[condRhsTypeSlot].value;
    const auto& condRhsLiteralFact = facts.literals().entries()[condRhsLiteralSlot].value;
    const auto updateValueType = facts.nodeTypes().entries()[updateValueTypeSlot].value;
    const auto updateLhsType = facts.nodeTypes().entries()[updateLhsTypeSlot].value;
    const auto updateRhsType = facts.nodeTypes().entries()[updateRhsTypeSlot].value;
    const auto& updateRhsLiteralFact = facts.literals().entries()[updateRhsLiteralSlot].value;
    // The comparison call fact must select a primitive relational operator
    // producing bool; the arithmetic call fact must select a primitive
    // arithmetic operator producing the operand type.
    const auto& condCallFact = facts.calls().entries()[condCallSlot].value;
    const auto& condSelected = condCallFact.invocation.selected.variant();
    const auto& updateCallFact = facts.calls().entries()[updateCallSlot].value;
    const auto& updateSelected = updateCallFact.invocation.selected.variant();
    if (!condSelected.is<checker::checked::PrimitiveCallable>() ||
        !updateSelected.is<checker::checked::PrimitiveCallable>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto condOperation = condSelected.get<checker::checked::PrimitiveCallable>().operation;
    const auto updateOperation =
        updateSelected.get<checker::checked::PrimitiveCallable>().operation;
    if (!isScalarComparisonOperation(condOperation) ||
        !isScalarArithmeticOperation(updateOperation) ||
        !isBoolSemanticType(checkedTypes, condResultType) || condLhsType != condRhsType ||
        condLhsType != initType || updateLhsType != updateRhsType || updateLhsType != initType ||
        updateValueType != updateLhsType || initLiteralFact.type != initType ||
        condRhsLiteralFact.type != condRhsType || updateRhsLiteralFact.type != updateRhsType) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    loops.forLoopReturn = PendingForLoopReturn{
        HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), condLhsType,
                                     condResultType, HirValueCategory::Value, condOperation,
                                     ZC_ASSERT_NONNULL(condSpan)},
        HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), condLhsType,
                                    HirValueCategory::Place, ZC_ASSERT_NONNULL(condLhsSpan)},
        HirScalarLiteralExpression{HirNodeId(), condRhsType, condRhsLiteralFact.literal.clone(),
                                   HirValueCategory::Value, ZC_ASSERT_NONNULL(condRhsSpan)},
        ZC_ASSERT_NONNULL(loopSpan),
        HirLocalBinding{HirNodeId(), hirLocalId(1), initType, zc::none,
                        ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan)},
        HirScalarLiteralExpression{HirNodeId(), initType, initLiteralFact.literal.clone(),
                                   HirValueCategory::Value, ZC_ASSERT_NONNULL(initializerSpan)},
        HirLocalWriteStatement{HirNodeId(), hirLocalId(1), zc::none, updateValueType, HirNodeId(),
                               HirLocalWriteKind::Overwrite, ZC_ASSERT_NONNULL(updateSpan),
                               ZC_ASSERT_NONNULL(updateValueSpan)},
        HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), updateLhsType,
                                     updateValueType, HirValueCategory::Value, updateOperation,
                                     ZC_ASSERT_NONNULL(updateValueSpan)},
        HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), updateLhsType,
                                    HirValueCategory::Place, ZC_ASSERT_NONNULL(updateLhsSpan)},
        HirScalarLiteralExpression{HirNodeId(), updateRhsType, updateRhsLiteralFact.literal.clone(),
                                   HirValueCategory::Value, ZC_ASSERT_NONNULL(updateRhsSpan)},
        zc::mv(breakSpan),
        zc::mv(continueSpan),
        shape.forLoopStatement,
        shape.returnStatement};
  }
  // For-loop accumulator shape: N leading scalar `mut` accumulator locals,
  // a `for (let id = <lit>; <ident> <cmp> <lit>; <ident> = <binary>) {
  // <accumulator> = <accumulator> <bin> <ident|lit>; ... }` loop, and a
  // trailing `return <accumulator-local>;`. Accumulator k is
  // hirLocalId(1+k); the loop init local is hirLocalId(1+N). Resolve the
  // for-loop init/cond/update, the N accumulator body writes, and the
  // return reference into a self-contained pending carrier; the lowering
  // function allocates the node ids.
  if (shape.isForLoopAccumulator) {
    const size_t accumulatorCount = shape.forLoopAccumulatorPatterns.size();
    // Init: let declaration with one identifier-pattern declarator and a
    // scalar literal initializer. The pattern resolves to the loop local
    // (hirLocalId(1+N)).
    const auto& letNode = tree.node(shape.forLoopInit);
    const ast::NodeId declarations(letNode.payload.words[ast::kLetStmtDeclarationsWord]);
    const ast::NodeList declarators{
        tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
        tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
    if (!tree.contains(declarations) ||
        tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList ||
        !tree.contains(declarators) || declarators.size != 1) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto declarator = tree.list(declarators)[0];
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
        !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto initBinding = ownerLocalBindingForPattern(bound.definitions(), pattern, tree);
    auto initTypeIndex = facts.nodeTypes().indexOf(initializer);
    auto initLiteralIndex = facts.literals().indexOf(initializer);
    auto patternSpan = compactRange(tree.node(pattern).range);
    auto initializerSpan = compactRange(tree.node(initializer).range);
    // Cond: binary comparison with an identifier left operand (the loop
    // local) and a scalar literal right operand.
    const auto& condNode = tree.node(shape.forLoopCond);
    const ast::NodeId condLhs(condNode.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId condRhs(condNode.payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(condLhs) || tree.node(condLhs).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(condRhs) || !isScalarLiteral(tree.node(condRhs).kind)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto condResultTypeIndex = facts.nodeTypes().indexOf(shape.forLoopCond);
    auto condCallIndex = facts.calls().indexOf(shape.forLoopCond);
    auto condLhsTypeIndex = facts.nodeTypes().indexOf(condLhs);
    auto condRhsTypeIndex = facts.nodeTypes().indexOf(condRhs);
    auto condLhsBinding = resolvedOwnerLocal(bound.bindings(), condLhs);
    auto condRhsLiteralIndex = facts.literals().indexOf(condRhs);
    auto condSpan = compactRange(condNode.range);
    auto condLhsSpan = compactRange(tree.node(condLhs).range);
    auto condRhsSpan = compactRange(tree.node(condRhs).range);
    // Update: assignment of an arithmetic binary to the loop local. The
    // binary's left operand is the loop local and its right operand is a
    // scalar literal.
    const auto& updateNode = tree.node(shape.forLoopUpdate);
    const ast::NodeId updateTarget(updateNode.payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId updateValueNode(updateNode.payload.words[ast::kAssignmentExprRhsWord]);
    if (!tree.contains(updateTarget) ||
        tree.node(updateTarget).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(updateValueNode) ||
        tree.node(updateValueNode).kind != ast::SyntaxKind::BinaryExpr) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& updateValueBin = tree.node(updateValueNode);
    const ast::NodeId updateLhs(updateValueBin.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId updateRhs(updateValueBin.payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(updateLhs) || tree.node(updateLhs).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(updateRhs) || !isScalarLiteral(tree.node(updateRhs).kind)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto updateTargetBinding = resolvedOwnerLocal(bound.bindings(), updateTarget);
    auto updateValueTypeIndex = facts.nodeTypes().indexOf(updateValueNode);
    auto updateCallIndex = facts.calls().indexOf(updateValueNode);
    auto updateLhsTypeIndex = facts.nodeTypes().indexOf(updateLhs);
    auto updateRhsTypeIndex = facts.nodeTypes().indexOf(updateRhs);
    auto updateLhsBinding = resolvedOwnerLocal(bound.bindings(), updateLhs);
    auto updateRhsLiteralIndex = facts.literals().indexOf(updateRhs);
    auto updateSpan = compactRange(updateNode.range);
    auto updateValueSpan = compactRange(updateValueBin.range);
    auto updateLhsSpan = compactRange(tree.node(updateLhs).range);
    auto updateRhsSpan = compactRange(tree.node(updateRhs).range);
    auto loopSpan = compactRange(tree.node(shape.forLoopStatement).range);
    zc::Maybe<ir::CompactSpan> breakSpan;
    zc::Maybe<ir::CompactSpan> continueSpan;
    if (shape.forLoopBodyBreak) {
      breakSpan = compactRange(tree.node(shape.forLoopBodyBreak).range);
      if (breakSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
    }
    if (shape.forLoopBodyContinue) {
      continueSpan = compactRange(tree.node(shape.forLoopBodyContinue).range);
      if (continueSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
    }
    // Resolve the if-guarded break condition (`if (i == <lit>) { break; }`):
    // a binary comparison whose left operand is the loop init local and
    // whose right operand is a scalar literal. The guard block evaluates
    // this comparison before the accumulator writes and exits the loop on
    // true.
    zc::Maybe<size_t> breakCondResultTypeIndex;
    zc::Maybe<size_t> breakCondCallIndex;
    zc::Maybe<size_t> breakCondLhsTypeIndex;
    zc::Maybe<size_t> breakCondRhsTypeIndex;
    zc::Maybe<binder::OwnerLocalBindingId> breakCondLhsBinding;
    zc::Maybe<size_t> breakCondRhsLiteralIndex;
    zc::Maybe<ir::CompactSpan> breakCondSpan;
    zc::Maybe<ir::CompactSpan> breakCondLhsSpan;
    zc::Maybe<ir::CompactSpan> breakCondRhsSpan;
    if (shape.forLoopBodyBreakCondition) {
      const auto& breakCondNode = tree.node(shape.forLoopBodyBreakCondition);
      if (breakCondNode.kind != ast::SyntaxKind::BinaryExpr) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const ast::NodeId breakCondLhs(breakCondNode.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId breakCondRhs(breakCondNode.payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(breakCondLhs) ||
          tree.node(breakCondLhs).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(breakCondRhs) || !isScalarLiteral(tree.node(breakCondRhs).kind)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      breakCondResultTypeIndex = facts.nodeTypes().indexOf(shape.forLoopBodyBreakCondition);
      breakCondCallIndex = facts.calls().indexOf(shape.forLoopBodyBreakCondition);
      breakCondLhsTypeIndex = facts.nodeTypes().indexOf(breakCondLhs);
      breakCondRhsTypeIndex = facts.nodeTypes().indexOf(breakCondRhs);
      breakCondLhsBinding = resolvedOwnerLocal(bound.bindings(), breakCondLhs);
      breakCondRhsLiteralIndex = facts.literals().indexOf(breakCondRhs);
      breakCondSpan = compactRange(breakCondNode.range);
      breakCondLhsSpan = compactRange(tree.node(breakCondLhs).range);
      breakCondRhsSpan = compactRange(tree.node(breakCondRhs).range);
    }
    // Resolve each accumulator: its pattern/initializer, body write, and
    // facts. The body write right operand is either the loop init local
    // (IdentExpr) or a scalar literal.
    zc::Vector<PendingForLoopAccumulator> accumulators;
    bool accumulatorOk = true;
    for (size_t accIndex = 0; accIndex < accumulatorCount; ++accIndex) {
      const ast::NodeId accPattern = shape.forLoopAccumulatorPatterns[accIndex];
      const ast::NodeId accInitializer = shape.forLoopAccumulatorInitializers[accIndex];
      auto accBinding = ownerLocalBindingForPattern(bound.definitions(), accPattern, tree);
      auto accTypeIndex = facts.nodeTypes().indexOf(accInitializer);
      auto accLiteralIndex = facts.literals().indexOf(accInitializer);
      auto accPatternSpan = compactRange(tree.node(accPattern).range);
      auto accInitializerSpan = compactRange(tree.node(accInitializer).range);
      // Body write: `<accumulator> = <accumulator> <bin> <ident|lit>;`.
      const ast::NodeId bodyWriteStmt = shape.forLoopBodyWrites[accIndex];
      auto bodyWriteItem = statementItem(tree, bodyWriteStmt);
      if (bodyWriteItem == zc::none) {
        accumulatorOk = false;
        break;
      }
      ast::NodeId bodyWriteStmtNode;
      ZC_IF_SOME(item, bodyWriteItem) { bodyWriteStmtNode = item; }
      const ast::NodeId bodyWriteExpr(
          tree.node(bodyWriteStmtNode).payload.words[ast::kExpressionStatementExpressionWord]);
      const ast::NodeId bodyWriteTarget(
          tree.node(bodyWriteExpr).payload.words[ast::kAssignmentExprLhsWord]);
      const ast::NodeId bodyWriteValueNode(
          tree.node(bodyWriteExpr).payload.words[ast::kAssignmentExprRhsWord]);
      if (!tree.contains(bodyWriteExpr) ||
          tree.node(bodyWriteExpr).kind != ast::SyntaxKind::AssignmentExpr ||
          !tree.contains(bodyWriteTarget) ||
          tree.node(bodyWriteTarget).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(bodyWriteValueNode) ||
          tree.node(bodyWriteValueNode).kind != ast::SyntaxKind::BinaryExpr) {
        accumulatorOk = false;
        break;
      }
      const auto& bodyWriteBin = tree.node(bodyWriteValueNode);
      const ast::NodeId bodyWriteLhs(bodyWriteBin.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId bodyWriteRhs(bodyWriteBin.payload.words[ast::kBinaryExprRhsWord]);
      const bool rhsIsLiteral = isScalarLiteral(tree.node(bodyWriteRhs).kind);
      if (!tree.contains(bodyWriteLhs) ||
          tree.node(bodyWriteLhs).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(bodyWriteRhs) ||
          (tree.node(bodyWriteRhs).kind != ast::SyntaxKind::IdentExpr && !rhsIsLiteral)) {
        accumulatorOk = false;
        break;
      }
      auto bodyWriteTargetBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteTarget);
      auto bodyWriteResultTypeIndex = facts.nodeTypes().indexOf(bodyWriteValueNode);
      auto bodyWriteCallIndex = facts.calls().indexOf(bodyWriteValueNode);
      auto bodyWriteLhsTypeIndex = facts.nodeTypes().indexOf(bodyWriteLhs);
      auto bodyWriteRhsTypeIndex = facts.nodeTypes().indexOf(bodyWriteRhs);
      auto bodyWriteLhsBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteLhs);
      zc::Maybe<binder::OwnerLocalBindingId> bodyWriteRhsBinding;
      zc::Maybe<size_t> bodyWriteRhsLiteralIndex;
      if (!rhsIsLiteral) {
        bodyWriteRhsBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteRhs);
      } else {
        bodyWriteRhsLiteralIndex = facts.literals().indexOf(bodyWriteRhs);
      }
      auto bodyWriteSpan = compactRange(tree.node(bodyWriteExpr).range);
      auto bodyWriteValueSpan = compactRange(bodyWriteBin.range);
      auto bodyWriteLhsSpan = compactRange(tree.node(bodyWriteLhs).range);
      auto bodyWriteRhsSpan = compactRange(tree.node(bodyWriteRhs).range);
      if (accBinding == zc::none || accTypeIndex == zc::none || accLiteralIndex == zc::none ||
          accPatternSpan == zc::none || accInitializerSpan == zc::none ||
          bodyWriteTargetBinding == zc::none || bodyWriteResultTypeIndex == zc::none ||
          bodyWriteCallIndex == zc::none || bodyWriteLhsTypeIndex == zc::none ||
          bodyWriteRhsTypeIndex == zc::none || bodyWriteLhsBinding == zc::none ||
          bodyWriteSpan == zc::none || bodyWriteValueSpan == zc::none ||
          bodyWriteLhsSpan == zc::none || bodyWriteRhsSpan == zc::none ||
          (!rhsIsLiteral && bodyWriteRhsBinding == zc::none) ||
          (rhsIsLiteral && bodyWriteRhsLiteralIndex == zc::none)) {
        accumulatorOk = false;
        break;
      }
      // The accumulator and the loop init local are distinct owner
      // locals. The body write target and left operand resolve to the
      // accumulator; the body write right operand resolves to the loop
      // init local (IdentExpr) or is a scalar literal.
      if (ZC_ASSERT_NONNULL(accBinding) == ZC_ASSERT_NONNULL(initBinding) ||
          ZC_ASSERT_NONNULL(accBinding) != ZC_ASSERT_NONNULL(bodyWriteTargetBinding) ||
          ZC_ASSERT_NONNULL(accBinding) != ZC_ASSERT_NONNULL(bodyWriteLhsBinding) ||
          (!rhsIsLiteral &&
           ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(bodyWriteRhsBinding))) {
        accumulatorOk = false;
        break;
      }
      size_t accTypeSlot = 0;
      size_t accLiteralSlot = 0;
      size_t bodyWriteResultTypeSlot = 0;
      size_t bodyWriteCallSlot = 0;
      size_t bodyWriteLhsTypeSlot = 0;
      size_t bodyWriteRhsTypeSlot = 0;
      ZC_IF_SOME(index, accTypeIndex) { accTypeSlot = index; }
      ZC_IF_SOME(index, accLiteralIndex) { accLiteralSlot = index; }
      ZC_IF_SOME(index, bodyWriteResultTypeIndex) { bodyWriteResultTypeSlot = index; }
      ZC_IF_SOME(index, bodyWriteCallIndex) { bodyWriteCallSlot = index; }
      ZC_IF_SOME(index, bodyWriteLhsTypeIndex) { bodyWriteLhsTypeSlot = index; }
      ZC_IF_SOME(index, bodyWriteRhsTypeIndex) { bodyWriteRhsTypeSlot = index; }
      const auto accType = facts.nodeTypes().entries()[accTypeSlot].value;
      const auto& accLiteralFact = facts.literals().entries()[accLiteralSlot].value;
      const auto bodyWriteResultType = facts.nodeTypes().entries()[bodyWriteResultTypeSlot].value;
      const auto bodyWriteLhsType = facts.nodeTypes().entries()[bodyWriteLhsTypeSlot].value;
      const auto bodyWriteRhsType = facts.nodeTypes().entries()[bodyWriteRhsTypeSlot].value;
      const auto& bodyWriteCallFact = facts.calls().entries()[bodyWriteCallSlot].value;
      const auto& bodyWriteSelected = bodyWriteCallFact.invocation.selected.variant();
      if (!bodyWriteSelected.is<checker::checked::PrimitiveCallable>()) {
        accumulatorOk = false;
        break;
      }
      const auto bodyWriteOperation =
          bodyWriteSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(bodyWriteOperation) || bodyWriteLhsType != accType ||
          bodyWriteRhsType != accType || bodyWriteResultType != accType ||
          accLiteralFact.type != accType) {
        accumulatorOk = false;
        break;
      }
      if (rhsIsLiteral) {
        size_t bodyWriteRhsLiteralSlot = 0;
        ZC_IF_SOME(index, bodyWriteRhsLiteralIndex) { bodyWriteRhsLiteralSlot = index; }
        const auto& bodyWriteRhsLiteralFact =
            facts.literals().entries()[bodyWriteRhsLiteralSlot].value;
        if (bodyWriteRhsLiteralFact.type != bodyWriteRhsType) {
          accumulatorOk = false;
          break;
        }
        accumulators.add(PendingForLoopAccumulator{
            HirLocalBinding{HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)), accType,
                            zc::none, ZC_ASSERT_NONNULL(accPatternSpan),
                            ZC_ASSERT_NONNULL(accInitializerSpan)},
            HirScalarLiteralExpression{HirNodeId(), accType, accLiteralFact.literal.clone(),
                                       HirValueCategory::Value,
                                       ZC_ASSERT_NONNULL(accInitializerSpan)},
            HirLocalWriteStatement{HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)),
                                   zc::none, bodyWriteResultType, HirNodeId(),
                                   HirLocalWriteKind::Overwrite, ZC_ASSERT_NONNULL(bodyWriteSpan),
                                   ZC_ASSERT_NONNULL(bodyWriteValueSpan)},
            HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), bodyWriteLhsType,
                                         bodyWriteResultType, HirValueCategory::Value,
                                         bodyWriteOperation, ZC_ASSERT_NONNULL(bodyWriteValueSpan)},
            HirLocalReferenceExpression{
                HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)), bodyWriteLhsType,
                HirValueCategory::Place, ZC_ASSERT_NONNULL(bodyWriteLhsSpan)},
            true, zc::none,
            zc::some(HirScalarLiteralExpression{
                HirNodeId(), bodyWriteRhsType, bodyWriteRhsLiteralFact.literal.clone(),
                HirValueCategory::Value, ZC_ASSERT_NONNULL(bodyWriteRhsSpan)}),
            accPattern, bodyWriteExpr});
      } else {
        accumulators.add(PendingForLoopAccumulator{
            HirLocalBinding{HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)), accType,
                            zc::none, ZC_ASSERT_NONNULL(accPatternSpan),
                            ZC_ASSERT_NONNULL(accInitializerSpan)},
            HirScalarLiteralExpression{HirNodeId(), accType, accLiteralFact.literal.clone(),
                                       HirValueCategory::Value,
                                       ZC_ASSERT_NONNULL(accInitializerSpan)},
            HirLocalWriteStatement{HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)),
                                   zc::none, bodyWriteResultType, HirNodeId(),
                                   HirLocalWriteKind::Overwrite, ZC_ASSERT_NONNULL(bodyWriteSpan),
                                   ZC_ASSERT_NONNULL(bodyWriteValueSpan)},
            HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), bodyWriteLhsType,
                                         bodyWriteResultType, HirValueCategory::Value,
                                         bodyWriteOperation, ZC_ASSERT_NONNULL(bodyWriteValueSpan)},
            HirLocalReferenceExpression{
                HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)), bodyWriteLhsType,
                HirValueCategory::Place, ZC_ASSERT_NONNULL(bodyWriteLhsSpan)},
            false,
            zc::some(HirLocalReferenceExpression{
                HirNodeId(), hirLocalId(static_cast<uint32_t>(accumulatorCount + 1)),
                bodyWriteRhsType, HirValueCategory::Place, ZC_ASSERT_NONNULL(bodyWriteRhsSpan)}),
            zc::none, accPattern, bodyWriteExpr});
      }
    }
    if (!accumulatorOk || accumulators.size() != accumulatorCount) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Return reference: the trailing `return <accumulator-local>;` names
    // the first accumulator local.
    auto returnBinding = resolvedOwnerLocal(bound.bindings(), shape.value);
    auto returnTypeIndex = facts.nodeTypes().indexOf(shape.value);
    auto returnSpan = compactRange(tree.node(shape.value).range);
    if (returnBinding == zc::none || returnTypeIndex == zc::none || returnSpan == zc::none ||
        ZC_ASSERT_NONNULL(returnBinding) !=
            ZC_ASSERT_NONNULL(ownerLocalBindingForPattern(
                bound.definitions(), shape.forLoopAccumulatorPatterns[0], tree))) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    // Validate the loop init/cond/update facts.
    if (initBinding == zc::none || initTypeIndex == zc::none || initLiteralIndex == zc::none ||
        patternSpan == zc::none || initializerSpan == zc::none || condResultTypeIndex == zc::none ||
        condCallIndex == zc::none || condLhsTypeIndex == zc::none || condRhsTypeIndex == zc::none ||
        condLhsBinding == zc::none || condRhsLiteralIndex == zc::none || condSpan == zc::none ||
        condLhsSpan == zc::none || condRhsSpan == zc::none || updateTargetBinding == zc::none ||
        updateValueTypeIndex == zc::none || updateCallIndex == zc::none ||
        updateLhsTypeIndex == zc::none || updateRhsTypeIndex == zc::none ||
        updateLhsBinding == zc::none || updateRhsLiteralIndex == zc::none ||
        updateSpan == zc::none || updateValueSpan == zc::none || updateLhsSpan == zc::none ||
        updateRhsSpan == zc::none || loopSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    if (ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(condLhsBinding) ||
        ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(updateTargetBinding) ||
        ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(updateLhsBinding)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Resolve the init type early so the break condition validation can
    // compare against it.
    size_t initTypeSlot = 0;
    ZC_IF_SOME(index, initTypeIndex) { initTypeSlot = index; }
    const auto initType = facts.nodeTypes().entries()[initTypeSlot].value;
    // Resolve the break condition comparison facts when a guarded break is
    // present. The left operand must resolve to the loop init local and the
    // operation must be a scalar comparison.
    checker::PrimitiveOperation breakCondOperation = checker::PrimitiveOperation::Eq;
    identity::SemanticTypeId breakCondResultType{};
    identity::SemanticTypeId breakCondLhsType{};
    identity::SemanticTypeId breakCondRhsType{};
    zc::Maybe<checker::checked::CanonicalConstValue> breakCondRhsLiteral;
    bool breakCondResolved = false;
    if (shape.forLoopBodyBreakCondition) {
      if (breakCondResultTypeIndex == zc::none || breakCondCallIndex == zc::none ||
          breakCondLhsTypeIndex == zc::none || breakCondRhsTypeIndex == zc::none ||
          breakCondLhsBinding == zc::none || breakCondRhsLiteralIndex == zc::none ||
          breakCondSpan == zc::none || breakCondLhsSpan == zc::none ||
          breakCondRhsSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      if (ZC_ASSERT_NONNULL(initBinding) != ZC_ASSERT_NONNULL(breakCondLhsBinding)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      size_t breakCondResultTypeSlot = 0;
      size_t breakCondCallSlot = 0;
      size_t breakCondLhsTypeSlot = 0;
      size_t breakCondRhsTypeSlot = 0;
      size_t breakCondRhsLiteralSlot = 0;
      ZC_IF_SOME(index, breakCondResultTypeIndex) { breakCondResultTypeSlot = index; }
      ZC_IF_SOME(index, breakCondCallIndex) { breakCondCallSlot = index; }
      ZC_IF_SOME(index, breakCondLhsTypeIndex) { breakCondLhsTypeSlot = index; }
      ZC_IF_SOME(index, breakCondRhsTypeIndex) { breakCondRhsTypeSlot = index; }
      ZC_IF_SOME(index, breakCondRhsLiteralIndex) { breakCondRhsLiteralSlot = index; }
      breakCondResultType = facts.nodeTypes().entries()[breakCondResultTypeSlot].value;
      breakCondLhsType = facts.nodeTypes().entries()[breakCondLhsTypeSlot].value;
      breakCondRhsType = facts.nodeTypes().entries()[breakCondRhsTypeSlot].value;
      const auto& breakCondRhsLiteralFact =
          facts.literals().entries()[breakCondRhsLiteralSlot].value;
      breakCondRhsLiteral = breakCondRhsLiteralFact.literal.clone();
      const auto& breakCondCallFact = facts.calls().entries()[breakCondCallSlot].value;
      const auto& breakCondSelected = breakCondCallFact.invocation.selected.variant();
      if (!breakCondSelected.is<checker::checked::PrimitiveCallable>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      breakCondOperation = breakCondSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarComparisonOperation(breakCondOperation) ||
          !isBoolSemanticType(checkedTypes, breakCondResultType) ||
          breakCondLhsType != breakCondRhsType || breakCondLhsType != initType ||
          breakCondRhsLiteralFact.type != breakCondRhsType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      breakCondResolved = true;
    }
    size_t initLiteralSlot = 0;
    size_t condResultTypeSlot = 0;
    size_t condCallSlot = 0;
    size_t condLhsTypeSlot = 0;
    size_t condRhsTypeSlot = 0;
    size_t condRhsLiteralSlot = 0;
    size_t updateValueTypeSlot = 0;
    size_t updateCallSlot = 0;
    size_t updateLhsTypeSlot = 0;
    size_t updateRhsTypeSlot = 0;
    size_t updateRhsLiteralSlot = 0;
    size_t returnTypeSlot = 0;
    ZC_IF_SOME(index, initLiteralIndex) { initLiteralSlot = index; }
    ZC_IF_SOME(index, condResultTypeIndex) { condResultTypeSlot = index; }
    ZC_IF_SOME(index, condCallIndex) { condCallSlot = index; }
    ZC_IF_SOME(index, condLhsTypeIndex) { condLhsTypeSlot = index; }
    ZC_IF_SOME(index, condRhsTypeIndex) { condRhsTypeSlot = index; }
    ZC_IF_SOME(index, condRhsLiteralIndex) { condRhsLiteralSlot = index; }
    ZC_IF_SOME(index, updateValueTypeIndex) { updateValueTypeSlot = index; }
    ZC_IF_SOME(index, updateCallIndex) { updateCallSlot = index; }
    ZC_IF_SOME(index, updateLhsTypeIndex) { updateLhsTypeSlot = index; }
    ZC_IF_SOME(index, updateRhsTypeIndex) { updateRhsTypeSlot = index; }
    ZC_IF_SOME(index, updateRhsLiteralIndex) { updateRhsLiteralSlot = index; }
    ZC_IF_SOME(index, returnTypeIndex) { returnTypeSlot = index; }
    const auto& initLiteralFact = facts.literals().entries()[initLiteralSlot].value;
    const auto condResultType = facts.nodeTypes().entries()[condResultTypeSlot].value;
    const auto condLhsType = facts.nodeTypes().entries()[condLhsTypeSlot].value;
    const auto condRhsType = facts.nodeTypes().entries()[condRhsTypeSlot].value;
    const auto& condRhsLiteralFact = facts.literals().entries()[condRhsLiteralSlot].value;
    const auto updateValueType = facts.nodeTypes().entries()[updateValueTypeSlot].value;
    const auto updateLhsType = facts.nodeTypes().entries()[updateLhsTypeSlot].value;
    const auto updateRhsType = facts.nodeTypes().entries()[updateRhsTypeSlot].value;
    const auto& updateRhsLiteralFact = facts.literals().entries()[updateRhsLiteralSlot].value;
    const auto returnType = facts.nodeTypes().entries()[returnTypeSlot].value;
    const auto& condCallFact = facts.calls().entries()[condCallSlot].value;
    const auto& condSelected = condCallFact.invocation.selected.variant();
    const auto& updateCallFact = facts.calls().entries()[updateCallSlot].value;
    const auto& updateSelected = updateCallFact.invocation.selected.variant();
    if (!condSelected.is<checker::checked::PrimitiveCallable>() ||
        !updateSelected.is<checker::checked::PrimitiveCallable>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto condOperation = condSelected.get<checker::checked::PrimitiveCallable>().operation;
    const auto updateOperation =
        updateSelected.get<checker::checked::PrimitiveCallable>().operation;
    if (!isScalarComparisonOperation(condOperation) ||
        !isScalarArithmeticOperation(updateOperation) ||
        !isBoolSemanticType(checkedTypes, condResultType) || condLhsType != condRhsType ||
        condLhsType != initType || updateLhsType != updateRhsType || updateLhsType != initType ||
        updateValueType != updateLhsType || initLiteralFact.type != initType ||
        condRhsLiteralFact.type != condRhsType || updateRhsLiteralFact.type != updateRhsType ||
        accumulators[0].local.type != initType || returnType != accumulators[0].local.type ||
        returnType != resultType) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Build the if-guarded break condition comparison when present. The
    // left operand is a place reference to the loop init local; the right
    // operand is the scalar literal. The lowering function materializes the
    // nodes and wires them to the loop statement's breakCondition field.
    zc::Maybe<HirPrimitiveBinaryExpression> breakCondition;
    zc::Maybe<HirLocalReferenceExpression> breakConditionLeft;
    zc::Maybe<HirScalarLiteralExpression> breakConditionRight;
    if (breakCondResolved) {
      breakCondition = zc::some(HirPrimitiveBinaryExpression{
          HirNodeId(), HirNodeId(), HirNodeId(), breakCondLhsType, breakCondResultType,
          HirValueCategory::Value, breakCondOperation, ZC_ASSERT_NONNULL(breakCondSpan)});
      breakConditionLeft = zc::some(HirLocalReferenceExpression{
          HirNodeId(), hirLocalId(static_cast<uint32_t>(accumulatorCount + 1)), breakCondLhsType,
          HirValueCategory::Place, ZC_ASSERT_NONNULL(breakCondLhsSpan)});
      breakConditionRight = zc::some(HirScalarLiteralExpression{
          HirNodeId(), breakCondRhsType, zc::mv(ZC_ASSERT_NONNULL(breakCondRhsLiteral)),
          HirValueCategory::Value, ZC_ASSERT_NONNULL(breakCondRhsSpan)});
    }
    loops.forLoopAccumulatorReturn = PendingForLoopAccumulatorReturn{
        HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), condLhsType,
                                     condResultType, HirValueCategory::Value, condOperation,
                                     ZC_ASSERT_NONNULL(condSpan)},
        HirLocalReferenceExpression{
            HirNodeId(), hirLocalId(static_cast<uint32_t>(accumulatorCount + 1)), condLhsType,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(condLhsSpan)},
        HirScalarLiteralExpression{HirNodeId(), condRhsType, condRhsLiteralFact.literal.clone(),
                                   HirValueCategory::Value, ZC_ASSERT_NONNULL(condRhsSpan)},
        ZC_ASSERT_NONNULL(loopSpan),
        HirLocalBinding{HirNodeId(), hirLocalId(static_cast<uint32_t>(accumulatorCount + 1)),
                        initType, zc::none, ZC_ASSERT_NONNULL(patternSpan),
                        ZC_ASSERT_NONNULL(initializerSpan)},
        HirScalarLiteralExpression{HirNodeId(), initType, initLiteralFact.literal.clone(),
                                   HirValueCategory::Value, ZC_ASSERT_NONNULL(initializerSpan)},
        HirLocalWriteStatement{HirNodeId(), hirLocalId(static_cast<uint32_t>(accumulatorCount + 1)),
                               zc::none, updateValueType, HirNodeId(), HirLocalWriteKind::Overwrite,
                               ZC_ASSERT_NONNULL(updateSpan), ZC_ASSERT_NONNULL(updateValueSpan)},
        HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), updateLhsType,
                                     updateValueType, HirValueCategory::Value, updateOperation,
                                     ZC_ASSERT_NONNULL(updateValueSpan)},
        HirLocalReferenceExpression{
            HirNodeId(), hirLocalId(static_cast<uint32_t>(accumulatorCount + 1)), updateLhsType,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(updateLhsSpan)},
        HirScalarLiteralExpression{HirNodeId(), updateRhsType, updateRhsLiteralFact.literal.clone(),
                                   HirValueCategory::Value, ZC_ASSERT_NONNULL(updateRhsSpan)},
        zc::mv(accumulators),
        HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), returnType, HirValueCategory::Place,
                                    ZC_ASSERT_NONNULL(returnSpan)},
        zc::mv(breakSpan),
        zc::mv(continueSpan),
        zc::mv(breakCondition),
        zc::mv(breakConditionLeft),
        zc::mv(breakConditionRight),
        shape.forLoopStatement,
        shape.returnStatement};
  }
  // For-in loop accumulator shape: N leading scalar `mut` accumulator
  // locals, a `for (let x in [<lit>, ...]) { <accumulator> =
  // <accumulator> <bin> x; ... }` loop, and a trailing
  // `return <accumulator-local>;`. The loop is compile-time unrolled: each
  // array element literal is substituted for the binding in the body write
  // template. Resolve the accumulator locals, the body write template, the
  // element literals, and the return reference into a pending carrier.
  if (shape.isForInLoopAccumulator) {
    const size_t accumulatorCount = shape.forInAccumulatorPatterns.size();
    // Resolve the N accumulator locals: pattern binding, initializer type
    // and literal facts, and source spans.
    zc::Vector<PendingForInLoopAccumulatorReturn::Accumulator> accumulators;
    bool accumulatorOk = true;
    for (size_t accIndex = 0; accIndex < accumulatorCount; ++accIndex) {
      const ast::NodeId accPattern = shape.forInAccumulatorPatterns[accIndex];
      const ast::NodeId accInitializer = shape.forInAccumulatorInitializers[accIndex];
      auto accBinding = ownerLocalBindingForPattern(bound.definitions(), accPattern, tree);
      auto accTypeIndex = facts.nodeTypes().indexOf(accInitializer);
      auto accLiteralIndex = facts.literals().indexOf(accInitializer);
      auto accPatternSpan = compactRange(tree.node(accPattern).range);
      auto accInitializerSpan = compactRange(tree.node(accInitializer).range);
      if (accBinding == zc::none || accTypeIndex == zc::none || accLiteralIndex == zc::none ||
          accPatternSpan == zc::none || accInitializerSpan == zc::none) {
        accumulatorOk = false;
        break;
      }
      size_t accTypeSlot = 0;
      size_t accLiteralSlot = 0;
      ZC_IF_SOME(index, accTypeIndex) { accTypeSlot = index; }
      ZC_IF_SOME(index, accLiteralIndex) { accLiteralSlot = index; }
      const auto accType = facts.nodeTypes().entries()[accTypeSlot].value;
      const auto& accLiteralFact = facts.literals().entries()[accLiteralSlot].value;
      const auto accLocalId = hirLocalId(static_cast<uint32_t>(accIndex + 1));
      accumulators.add(PendingForInLoopAccumulatorReturn::Accumulator{
          HirLocalBinding{HirNodeId(), accLocalId, accType, zc::none,
                          ZC_ASSERT_NONNULL(accPatternSpan), ZC_ASSERT_NONNULL(accInitializerSpan)},
          HirScalarLiteralExpression{HirNodeId(), accType, accLiteralFact.literal.clone(),
                                     HirValueCategory::Value,
                                     ZC_ASSERT_NONNULL(accInitializerSpan)},
          accPattern});
    }
    // Resolve the body write template from the first accumulator's body
    // write. All accumulators share the same binary operation; the builder
    // validates this when it resolves each write's call fact.
    checker::PrimitiveOperation operation{};
    identity::SemanticTypeId operandType{};
    identity::SemanticTypeId resultType{};
    zc::Maybe<ir::CompactSpan> writeSpan;
    zc::Maybe<ir::CompactSpan> valueSpan;
    zc::Maybe<ir::CompactSpan> leftSpan;
    zc::Vector<ast::NodeId> bodyWriteNodes;
    if (accumulatorOk) {
      for (size_t accIndex = 0; accIndex < accumulatorCount; ++accIndex) {
        const ast::NodeId bodyWriteStmt = shape.forInBodyWrites[accIndex];
        auto bodyWriteItem = statementItem(tree, bodyWriteStmt);
        if (bodyWriteItem == zc::none) {
          accumulatorOk = false;
          break;
        }
        ast::NodeId bodyWriteStmtNode;
        ZC_IF_SOME(item, bodyWriteItem) { bodyWriteStmtNode = item; }
        const ast::NodeId bodyWriteExpr(
            tree.node(bodyWriteStmtNode).payload.words[ast::kExpressionStatementExpressionWord]);
        const ast::NodeId bodyWriteTarget(
            tree.node(bodyWriteExpr).payload.words[ast::kAssignmentExprLhsWord]);
        const ast::NodeId bodyWriteValueNode(
            tree.node(bodyWriteExpr).payload.words[ast::kAssignmentExprRhsWord]);
        if (!tree.contains(bodyWriteExpr) ||
            tree.node(bodyWriteExpr).kind != ast::SyntaxKind::AssignmentExpr ||
            !tree.contains(bodyWriteTarget) ||
            tree.node(bodyWriteTarget).kind != ast::SyntaxKind::IdentExpr ||
            !tree.contains(bodyWriteValueNode) ||
            tree.node(bodyWriteValueNode).kind != ast::SyntaxKind::BinaryExpr) {
          accumulatorOk = false;
          break;
        }
        const auto& bodyWriteBin = tree.node(bodyWriteValueNode);
        const ast::NodeId bodyWriteLhs(bodyWriteBin.payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId bodyWriteRhs(bodyWriteBin.payload.words[ast::kBinaryExprRhsWord]);
        if (!tree.contains(bodyWriteLhs) ||
            tree.node(bodyWriteLhs).kind != ast::SyntaxKind::IdentExpr ||
            !tree.contains(bodyWriteRhs) ||
            tree.node(bodyWriteRhs).kind != ast::SyntaxKind::IdentExpr) {
          accumulatorOk = false;
          break;
        }
        auto bodyWriteTargetBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteTarget);
        auto bodyWriteLhsBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteLhs);
        auto bodyWriteResultTypeIndex = facts.nodeTypes().indexOf(bodyWriteValueNode);
        auto bodyWriteCallIndex = facts.calls().indexOf(bodyWriteValueNode);
        auto bodyWriteLhsTypeIndex = facts.nodeTypes().indexOf(bodyWriteLhs);
        auto bodyWriteRhsTypeIndex = facts.nodeTypes().indexOf(bodyWriteRhs);
        auto bodyWriteSpan = compactRange(tree.node(bodyWriteExpr).range);
        auto bodyWriteValueSpan = compactRange(bodyWriteBin.range);
        auto bodyWriteLhsSpan = compactRange(tree.node(bodyWriteLhs).range);
        if (bodyWriteTargetBinding == zc::none || bodyWriteLhsBinding == zc::none ||
            bodyWriteResultTypeIndex == zc::none || bodyWriteCallIndex == zc::none ||
            bodyWriteLhsTypeIndex == zc::none || bodyWriteRhsTypeIndex == zc::none ||
            bodyWriteSpan == zc::none || bodyWriteValueSpan == zc::none ||
            bodyWriteLhsSpan == zc::none) {
          accumulatorOk = false;
          break;
        }
        // The target and left operand must resolve to this accumulator.
        if (ZC_ASSERT_NONNULL(bodyWriteTargetBinding) !=
                ownerLocalBindingForPattern(bound.definitions(),
                                            shape.forInAccumulatorPatterns[accIndex], tree) ||
            ZC_ASSERT_NONNULL(bodyWriteLhsBinding) !=
                ownerLocalBindingForPattern(bound.definitions(),
                                            shape.forInAccumulatorPatterns[accIndex], tree)) {
          accumulatorOk = false;
          break;
        }
        size_t bodyWriteResultTypeSlot = 0;
        size_t bodyWriteCallSlot = 0;
        size_t bodyWriteLhsTypeSlot = 0;
        size_t bodyWriteRhsTypeSlot = 0;
        ZC_IF_SOME(index, bodyWriteResultTypeIndex) { bodyWriteResultTypeSlot = index; }
        ZC_IF_SOME(index, bodyWriteCallIndex) { bodyWriteCallSlot = index; }
        ZC_IF_SOME(index, bodyWriteLhsTypeIndex) { bodyWriteLhsTypeSlot = index; }
        ZC_IF_SOME(index, bodyWriteRhsTypeIndex) { bodyWriteRhsTypeSlot = index; }
        const auto bodyWriteResultType = facts.nodeTypes().entries()[bodyWriteResultTypeSlot].value;
        const auto bodyWriteLhsType = facts.nodeTypes().entries()[bodyWriteLhsTypeSlot].value;
        const auto bodyWriteRhsType = facts.nodeTypes().entries()[bodyWriteRhsTypeSlot].value;
        const auto& bodyWriteCallFact = facts.calls().entries()[bodyWriteCallSlot].value;
        const auto& bodyWriteSelected = bodyWriteCallFact.invocation.selected.variant();
        if (!bodyWriteSelected.is<checker::checked::PrimitiveCallable>()) {
          accumulatorOk = false;
          break;
        }
        const auto bodyWriteOperation =
            bodyWriteSelected.get<checker::checked::PrimitiveCallable>().operation;
        if (accIndex == 0) {
          operation = bodyWriteOperation;
          operandType = bodyWriteLhsType;
          resultType = bodyWriteResultType;
          writeSpan = ZC_ASSERT_NONNULL(bodyWriteSpan);
          valueSpan = ZC_ASSERT_NONNULL(bodyWriteValueSpan);
          leftSpan = ZC_ASSERT_NONNULL(bodyWriteLhsSpan);
        } else if (bodyWriteOperation != operation || bodyWriteLhsType != operandType ||
                   bodyWriteRhsType != operandType || bodyWriteResultType != resultType) {
          accumulatorOk = false;
          break;
        }
        bodyWriteNodes.add(bodyWriteExpr);
      }
    }
    // Resolve the array element literals.
    zc::Vector<HirScalarLiteralExpression> elements;
    if (accumulatorOk) {
      const auto& arrayLit = tree.node(shape.forInCollection);
      const ast::NodeList elems{arrayLit.payload.words[ast::kArrayLiteralElemsFirstWord],
                                arrayLit.payload.words[ast::kArrayLiteralElemsSizeWord]};
      if (!tree.contains(elems) || elems.size == 0) {
        accumulatorOk = false;
      } else {
        for (const auto& elem : tree.list(elems)) {
          auto elemTypeIndex = facts.nodeTypes().indexOf(elem);
          auto elemLiteralIndex = facts.literals().indexOf(elem);
          auto elemSpan = compactRange(tree.node(elem).range);
          if (elemTypeIndex == zc::none || elemLiteralIndex == zc::none || elemSpan == zc::none) {
            accumulatorOk = false;
            break;
          }
          size_t elemTypeSlot = 0;
          size_t elemLiteralSlot = 0;
          ZC_IF_SOME(index, elemTypeIndex) { elemTypeSlot = index; }
          ZC_IF_SOME(index, elemLiteralIndex) { elemLiteralSlot = index; }
          const auto elemType = facts.nodeTypes().entries()[elemTypeSlot].value;
          const auto& elemLiteralFact = facts.literals().entries()[elemLiteralSlot].value;
          if (elemType != operandType) {
            accumulatorOk = false;
            break;
          }
          elements.add(
              HirScalarLiteralExpression{HirNodeId(), elemType, elemLiteralFact.literal.clone(),
                                         HirValueCategory::Value, ZC_ASSERT_NONNULL(elemSpan)});
        }
      }
    }
    // Resolve the return reference: the trailing `return
    // <accumulator-local>;` names the first accumulator local.
    zc::Maybe<HirLocalReferenceExpression> returnReference;
    if (accumulatorOk) {
      auto returnBinding = resolvedOwnerLocal(bound.bindings(), shape.value);
      auto returnTypeIndex = facts.nodeTypes().indexOf(shape.value);
      auto returnSpan = compactRange(tree.node(shape.value).range);
      if (returnBinding == zc::none || returnTypeIndex == zc::none || returnSpan == zc::none ||
          ZC_ASSERT_NONNULL(returnBinding) !=
              ownerLocalBindingForPattern(bound.definitions(), shape.forInAccumulatorPatterns[0],
                                          tree)) {
        accumulatorOk = false;
      } else {
        size_t returnTypeSlot = 0;
        ZC_IF_SOME(index, returnTypeIndex) { returnTypeSlot = index; }
        const auto returnType = facts.nodeTypes().entries()[returnTypeSlot].value;
        returnReference = zc::some(HirLocalReferenceExpression{HirNodeId(), hirLocalId(1),
                                                               returnType, HirValueCategory::Place,
                                                               ZC_ASSERT_NONNULL(returnSpan)});
      }
    }
    if (accumulatorOk && writeSpan != zc::none && valueSpan != zc::none && leftSpan != zc::none &&
        returnReference != zc::none) {
      loops.forInLoopAccumulatorReturn =
          PendingForInLoopAccumulatorReturn{zc::mv(accumulators),
                                            operation,
                                            operandType,
                                            resultType,
                                            zc::mv(ZC_ASSERT_NONNULL(writeSpan)),
                                            zc::mv(ZC_ASSERT_NONNULL(valueSpan)),
                                            zc::mv(ZC_ASSERT_NONNULL(leftSpan)),
                                            zc::mv(elements),
                                            zc::mv(ZC_ASSERT_NONNULL(returnReference)),
                                            shape.forInLoopStatement,
                                            shape.returnStatement,
                                            zc::mv(bodyWriteNodes)};
    }
  }
  // Nested for-loop accumulator shape: N leading scalar `mut` accumulator
  // locals, an outer `for` loop whose sole body statement is an inner
  // `for` loop that writes each accumulator, and a trailing
  // `return <accumulator-local>;`. Resolve the outer and inner loop
  // init/cond/update, the N accumulator body writes, and the return
  // reference into a self-contained pending carrier.
  if (shape.isNestedForLoopAccumulator) {
    const size_t accumulatorCount = shape.forLoopAccumulatorPatterns.size();
    // Resolve a for-loop init/cond/update from AST nodes. Returns true on
    // success and fills the output carriers.
    auto resolveLoopParts = [&](ast::NodeId initNode, ast::NodeId condNode, ast::NodeId updateNode,
                                ast::NodeId loopStmtNode, uint32_t initLocalOrdinal,
                                zc::Maybe<HirLocalBinding>& outLocal,
                                zc::Maybe<HirScalarLiteralExpression>& outInitLiteral,
                                zc::Maybe<HirPrimitiveBinaryExpression>& outCondition,
                                zc::Maybe<HirLocalReferenceExpression>& outConditionLeft,
                                zc::Maybe<HirScalarLiteralExpression>& outConditionRight,
                                zc::Maybe<ir::CompactSpan>& outLoopSpan,
                                zc::Maybe<HirLocalWriteStatement>& outWrite,
                                zc::Maybe<HirPrimitiveBinaryExpression>& outWriteValue,
                                zc::Maybe<HirLocalReferenceExpression>& outWriteValueLeft,
                                zc::Maybe<HirScalarLiteralExpression>& outWriteValueRight) -> bool {
      const auto& letNode = tree.node(initNode);
      const ast::NodeId declarations(letNode.payload.words[ast::kLetStmtDeclarationsWord]);
      const ast::NodeList declarators{
          tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
          tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
      if (!tree.contains(declarations) ||
          tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList ||
          !tree.contains(declarators) || declarators.size != 1) {
        return false;
      }
      const auto declarator = tree.list(declarators)[0];
      const ast::NodeId pattern(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
        return false;
      }
      auto initBinding = ownerLocalBindingForPattern(bound.definitions(), pattern, tree);
      auto initTypeIndex = facts.nodeTypes().indexOf(initializer);
      auto initLiteralIndex = facts.literals().indexOf(initializer);
      auto patternSpan = compactRange(tree.node(pattern).range);
      auto initializerSpan = compactRange(tree.node(initializer).range);
      if (initBinding == zc::none || initTypeIndex == zc::none || initLiteralIndex == zc::none ||
          patternSpan == zc::none || initializerSpan == zc::none) {
        return false;
      }
      size_t initTypeSlot = 0;
      size_t initLiteralSlot = 0;
      ZC_IF_SOME(index, initTypeIndex) { initTypeSlot = index; }
      ZC_IF_SOME(index, initLiteralIndex) { initLiteralSlot = index; }
      const auto initType = facts.nodeTypes().entries()[initTypeSlot].value;
      const auto& initLiteralFact = facts.literals().entries()[initLiteralSlot].value;
      // Cond: binary comparison with identifier left and scalar literal right.
      const auto& condAstNode = tree.node(condNode);
      const ast::NodeId condLhs(condAstNode.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId condRhs(condAstNode.payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(condLhs) || tree.node(condLhs).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(condRhs) || !isScalarLiteral(tree.node(condRhs).kind)) {
        return false;
      }
      auto condResultTypeIndex = facts.nodeTypes().indexOf(condNode);
      auto condCallIndex = facts.calls().indexOf(condNode);
      auto condLhsTypeIndex = facts.nodeTypes().indexOf(condLhs);
      auto condRhsTypeIndex = facts.nodeTypes().indexOf(condRhs);
      auto condLhsBinding = resolvedOwnerLocal(bound.bindings(), condLhs);
      auto condRhsLiteralIndex = facts.literals().indexOf(condRhs);
      auto condSpan = compactRange(condAstNode.range);
      auto condLhsSpan = compactRange(tree.node(condLhs).range);
      auto condRhsSpan = compactRange(tree.node(condRhs).range);
      if (condResultTypeIndex == zc::none || condCallIndex == zc::none ||
          condLhsTypeIndex == zc::none || condRhsTypeIndex == zc::none ||
          condLhsBinding == zc::none || condRhsLiteralIndex == zc::none || condSpan == zc::none ||
          condLhsSpan == zc::none || condRhsSpan == zc::none) {
        return false;
      }
      size_t condResultTypeSlot = 0;
      size_t condCallSlot = 0;
      size_t condLhsTypeSlot = 0;
      size_t condRhsTypeSlot = 0;
      size_t condRhsLiteralSlot = 0;
      ZC_IF_SOME(index, condResultTypeIndex) { condResultTypeSlot = index; }
      ZC_IF_SOME(index, condCallIndex) { condCallSlot = index; }
      ZC_IF_SOME(index, condLhsTypeIndex) { condLhsTypeSlot = index; }
      ZC_IF_SOME(index, condRhsTypeIndex) { condRhsTypeSlot = index; }
      ZC_IF_SOME(index, condRhsLiteralIndex) { condRhsLiteralSlot = index; }
      const auto condResultType = facts.nodeTypes().entries()[condResultTypeSlot].value;
      const auto condLhsType = facts.nodeTypes().entries()[condLhsTypeSlot].value;
      const auto condRhsType = facts.nodeTypes().entries()[condRhsTypeSlot].value;
      const auto& condCallFact = facts.calls().entries()[condCallSlot].value;
      const auto& condSelected = condCallFact.invocation.selected.variant();
      if (!condSelected.is<checker::checked::PrimitiveCallable>()) { return false; }
      const auto condOperation = condSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarComparisonOperation(condOperation) || condLhsType != initType ||
          condRhsType != initType) {
        return false;
      }
      const auto& condRhsLiteralFact = facts.literals().entries()[condRhsLiteralSlot].value;
      if (condRhsLiteralFact.type != condRhsType) { return false; }
      // Update: assignment of arithmetic binary to the loop local.
      const auto& updateAstNode = tree.node(updateNode);
      const ast::NodeId updateTarget(updateAstNode.payload.words[ast::kAssignmentExprLhsWord]);
      const ast::NodeId updateValueNode(updateAstNode.payload.words[ast::kAssignmentExprRhsWord]);
      if (!tree.contains(updateTarget) ||
          tree.node(updateTarget).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(updateValueNode) ||
          tree.node(updateValueNode).kind != ast::SyntaxKind::BinaryExpr) {
        return false;
      }
      const auto& updateValueBin = tree.node(updateValueNode);
      const ast::NodeId updateLhs(updateValueBin.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId updateRhs(updateValueBin.payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(updateLhs) || tree.node(updateLhs).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(updateRhs) || !isScalarLiteral(tree.node(updateRhs).kind)) {
        return false;
      }
      auto updateTargetBinding = resolvedOwnerLocal(bound.bindings(), updateTarget);
      auto updateValueTypeIndex = facts.nodeTypes().indexOf(updateValueNode);
      auto updateCallIndex = facts.calls().indexOf(updateValueNode);
      auto updateLhsTypeIndex = facts.nodeTypes().indexOf(updateLhs);
      auto updateRhsTypeIndex = facts.nodeTypes().indexOf(updateRhs);
      auto updateLhsBinding = resolvedOwnerLocal(bound.bindings(), updateLhs);
      auto updateRhsLiteralIndex = facts.literals().indexOf(updateRhs);
      auto updateSpan = compactRange(updateAstNode.range);
      auto updateValueSpan = compactRange(updateValueBin.range);
      auto updateLhsSpan = compactRange(tree.node(updateLhs).range);
      auto updateRhsSpan = compactRange(tree.node(updateRhs).range);
      if (updateTargetBinding == zc::none || updateValueTypeIndex == zc::none ||
          updateCallIndex == zc::none || updateLhsTypeIndex == zc::none ||
          updateRhsTypeIndex == zc::none || updateLhsBinding == zc::none ||
          updateRhsLiteralIndex == zc::none || updateSpan == zc::none ||
          updateValueSpan == zc::none || updateLhsSpan == zc::none || updateRhsSpan == zc::none) {
        return false;
      }
      size_t updateValueTypeSlot = 0;
      size_t updateCallSlot = 0;
      size_t updateLhsTypeSlot = 0;
      size_t updateRhsTypeSlot = 0;
      size_t updateRhsLiteralSlot = 0;
      ZC_IF_SOME(index, updateValueTypeIndex) { updateValueTypeSlot = index; }
      ZC_IF_SOME(index, updateCallIndex) { updateCallSlot = index; }
      ZC_IF_SOME(index, updateLhsTypeIndex) { updateLhsTypeSlot = index; }
      ZC_IF_SOME(index, updateRhsTypeIndex) { updateRhsTypeSlot = index; }
      ZC_IF_SOME(index, updateRhsLiteralIndex) { updateRhsLiteralSlot = index; }
      const auto updateValueType = facts.nodeTypes().entries()[updateValueTypeSlot].value;
      const auto updateLhsType = facts.nodeTypes().entries()[updateLhsTypeSlot].value;
      const auto updateRhsType = facts.nodeTypes().entries()[updateRhsTypeSlot].value;
      const auto& updateCallFact = facts.calls().entries()[updateCallSlot].value;
      const auto& updateSelected = updateCallFact.invocation.selected.variant();
      if (!updateSelected.is<checker::checked::PrimitiveCallable>()) { return false; }
      const auto updateOperation =
          updateSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(updateOperation) || updateLhsType != initType ||
          updateRhsType != initType || updateValueType != initType) {
        return false;
      }
      const auto& updateRhsLiteralFact = facts.literals().entries()[updateRhsLiteralSlot].value;
      if (updateRhsLiteralFact.type != updateRhsType) { return false; }
      auto loopSpan = compactRange(tree.node(loopStmtNode).range);
      if (loopSpan == zc::none) { return false; }
      outLocal = zc::some(HirLocalBinding{HirNodeId(), hirLocalId(initLocalOrdinal), initType,
                                          zc::none, ZC_ASSERT_NONNULL(patternSpan),
                                          ZC_ASSERT_NONNULL(initializerSpan)});
      outInitLiteral = zc::some(
          HirScalarLiteralExpression{HirNodeId(), initType, initLiteralFact.literal.clone(),
                                     HirValueCategory::Value, ZC_ASSERT_NONNULL(initializerSpan)});
      outCondition = zc::some(HirPrimitiveBinaryExpression{
          HirNodeId(), HirNodeId(), HirNodeId(), condLhsType, condResultType,
          HirValueCategory::Value, condOperation, ZC_ASSERT_NONNULL(condSpan)});
      outConditionLeft = zc::some(
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(initLocalOrdinal), condLhsType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(condLhsSpan)});
      outConditionRight = zc::some(
          HirScalarLiteralExpression{HirNodeId(), condRhsType, condRhsLiteralFact.literal.clone(),
                                     HirValueCategory::Value, ZC_ASSERT_NONNULL(condRhsSpan)});
      outLoopSpan = ZC_ASSERT_NONNULL(loopSpan);
      outWrite = zc::some(HirLocalWriteStatement{
          HirNodeId(), hirLocalId(initLocalOrdinal), zc::none, updateValueType, HirNodeId(),
          HirLocalWriteKind::Overwrite, ZC_ASSERT_NONNULL(updateSpan),
          ZC_ASSERT_NONNULL(updateValueSpan)});
      outWriteValue = zc::some(HirPrimitiveBinaryExpression{
          HirNodeId(), HirNodeId(), HirNodeId(), updateLhsType, updateValueType,
          HirValueCategory::Value, updateOperation, ZC_ASSERT_NONNULL(updateValueSpan)});
      outWriteValueLeft = zc::some(
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(initLocalOrdinal), updateLhsType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(updateLhsSpan)});
      outWriteValueRight = zc::some(HirScalarLiteralExpression{
          HirNodeId(), updateRhsType, updateRhsLiteralFact.literal.clone(), HirValueCategory::Value,
          ZC_ASSERT_NONNULL(updateRhsSpan)});
      return true;
    };
    // Resolve the outer loop (init local ordinal N+1) and inner loop
    // (init local ordinal N+2).
    zc::Maybe<HirLocalBinding> outerLocal;
    zc::Maybe<HirScalarLiteralExpression> outerInitLiteral;
    zc::Maybe<HirPrimitiveBinaryExpression> outerCondition;
    zc::Maybe<HirLocalReferenceExpression> outerConditionLeft;
    zc::Maybe<HirScalarLiteralExpression> outerConditionRight;
    zc::Maybe<ir::CompactSpan> outerLoopSpan;
    zc::Maybe<HirLocalWriteStatement> outerWrite;
    zc::Maybe<HirPrimitiveBinaryExpression> outerWriteValue;
    zc::Maybe<HirLocalReferenceExpression> outerWriteValueLeft;
    zc::Maybe<HirScalarLiteralExpression> outerWriteValueRight;
    zc::Maybe<HirLocalBinding> innerLocal;
    zc::Maybe<HirScalarLiteralExpression> innerInitLiteral;
    zc::Maybe<HirPrimitiveBinaryExpression> innerCondition;
    zc::Maybe<HirLocalReferenceExpression> innerConditionLeft;
    zc::Maybe<HirScalarLiteralExpression> innerConditionRight;
    zc::Maybe<ir::CompactSpan> innerLoopSpan;
    zc::Maybe<HirLocalWriteStatement> innerWrite;
    zc::Maybe<HirPrimitiveBinaryExpression> innerWriteValue;
    zc::Maybe<HirLocalReferenceExpression> innerWriteValueLeft;
    zc::Maybe<HirScalarLiteralExpression> innerWriteValueRight;
    const uint32_t outerInitOrdinal = static_cast<uint32_t>(accumulatorCount + 1);
    const uint32_t innerInitOrdinal = static_cast<uint32_t>(accumulatorCount + 2);
    bool outerOk =
        resolveLoopParts(shape.forLoopInit, shape.forLoopCond, shape.forLoopUpdate,
                         shape.forLoopStatement, outerInitOrdinal, outerLocal, outerInitLiteral,
                         outerCondition, outerConditionLeft, outerConditionRight, outerLoopSpan,
                         outerWrite, outerWriteValue, outerWriteValueLeft, outerWriteValueRight);
    bool innerOk = false;
    if (outerOk) {
      innerOk = resolveLoopParts(shape.nestedForLoopInnerInit, shape.nestedForLoopInnerCond,
                                 shape.nestedForLoopInnerUpdate, shape.nestedForLoopInnerStatement,
                                 innerInitOrdinal, innerLocal, innerInitLiteral, innerCondition,
                                 innerConditionLeft, innerConditionRight, innerLoopSpan, innerWrite,
                                 innerWriteValue, innerWriteValueLeft, innerWriteValueRight);
    }
    // Resolve the N accumulator locals and their body writes (same pattern
    // as the for-loop accumulator).
    zc::Vector<PendingForLoopAccumulator> nestedAccumulators;
    bool accumulatorsOk = innerOk;
    if (innerOk) {
      for (size_t accIndex = 0; accIndex < accumulatorCount; ++accIndex) {
        const ast::NodeId accPattern = shape.forLoopAccumulatorPatterns[accIndex];
        const ast::NodeId accInitializer = shape.forLoopAccumulatorInitializers[accIndex];
        auto accBinding = ownerLocalBindingForPattern(bound.definitions(), accPattern, tree);
        auto accTypeIndex = facts.nodeTypes().indexOf(accInitializer);
        auto accLiteralIndex = facts.literals().indexOf(accInitializer);
        auto accPatternSpan = compactRange(tree.node(accPattern).range);
        auto accInitializerSpan = compactRange(tree.node(accInitializer).range);
        const ast::NodeId bodyWriteStmt = shape.forLoopBodyWrites[accIndex];
        auto bodyWriteItem = statementItem(tree, bodyWriteStmt);
        if (bodyWriteItem == zc::none) {
          accumulatorsOk = false;
          break;
        }
        ast::NodeId bodyWriteStmtNode;
        ZC_IF_SOME(item, bodyWriteItem) { bodyWriteStmtNode = item; }
        const ast::NodeId bodyWriteExpr(
            tree.node(bodyWriteStmtNode).payload.words[ast::kExpressionStatementExpressionWord]);
        const ast::NodeId bodyWriteTarget(
            tree.node(bodyWriteExpr).payload.words[ast::kAssignmentExprLhsWord]);
        const ast::NodeId bodyWriteValueNode(
            tree.node(bodyWriteExpr).payload.words[ast::kAssignmentExprRhsWord]);
        if (!tree.contains(bodyWriteExpr) ||
            tree.node(bodyWriteExpr).kind != ast::SyntaxKind::AssignmentExpr ||
            !tree.contains(bodyWriteTarget) ||
            tree.node(bodyWriteTarget).kind != ast::SyntaxKind::IdentExpr ||
            !tree.contains(bodyWriteValueNode) ||
            tree.node(bodyWriteValueNode).kind != ast::SyntaxKind::BinaryExpr) {
          accumulatorsOk = false;
          break;
        }
        const auto& bodyWriteBin = tree.node(bodyWriteValueNode);
        const ast::NodeId bodyWriteLhs(bodyWriteBin.payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId bodyWriteRhs(bodyWriteBin.payload.words[ast::kBinaryExprRhsWord]);
        const bool rhsIsLiteral = isScalarLiteral(tree.node(bodyWriteRhs).kind);
        if (!tree.contains(bodyWriteLhs) ||
            tree.node(bodyWriteLhs).kind != ast::SyntaxKind::IdentExpr ||
            !tree.contains(bodyWriteRhs) ||
            (tree.node(bodyWriteRhs).kind != ast::SyntaxKind::IdentExpr && !rhsIsLiteral)) {
          accumulatorsOk = false;
          break;
        }
        auto bodyWriteTargetBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteTarget);
        auto bodyWriteResultTypeIndex = facts.nodeTypes().indexOf(bodyWriteValueNode);
        auto bodyWriteCallIndex = facts.calls().indexOf(bodyWriteValueNode);
        auto bodyWriteLhsTypeIndex = facts.nodeTypes().indexOf(bodyWriteLhs);
        auto bodyWriteRhsTypeIndex = facts.nodeTypes().indexOf(bodyWriteRhs);
        auto bodyWriteLhsBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteLhs);
        zc::Maybe<binder::OwnerLocalBindingId> bodyWriteRhsBinding;
        zc::Maybe<size_t> bodyWriteRhsLiteralIndex;
        if (!rhsIsLiteral) {
          bodyWriteRhsBinding = resolvedOwnerLocal(bound.bindings(), bodyWriteRhs);
        } else {
          bodyWriteRhsLiteralIndex = facts.literals().indexOf(bodyWriteRhs);
        }
        auto bodyWriteSpan = compactRange(tree.node(bodyWriteExpr).range);
        auto bodyWriteValueSpan = compactRange(bodyWriteBin.range);
        auto bodyWriteLhsSpan = compactRange(tree.node(bodyWriteLhs).range);
        auto bodyWriteRhsSpan = compactRange(tree.node(bodyWriteRhs).range);
        if (accBinding == zc::none || accTypeIndex == zc::none || accLiteralIndex == zc::none ||
            accPatternSpan == zc::none || accInitializerSpan == zc::none ||
            bodyWriteTargetBinding == zc::none || bodyWriteResultTypeIndex == zc::none ||
            bodyWriteCallIndex == zc::none || bodyWriteLhsTypeIndex == zc::none ||
            bodyWriteRhsTypeIndex == zc::none || bodyWriteLhsBinding == zc::none ||
            bodyWriteSpan == zc::none || bodyWriteValueSpan == zc::none ||
            bodyWriteLhsSpan == zc::none || bodyWriteRhsSpan == zc::none ||
            (!rhsIsLiteral && bodyWriteRhsBinding == zc::none) ||
            (rhsIsLiteral && bodyWriteRhsLiteralIndex == zc::none)) {
          accumulatorsOk = false;
          break;
        }
        size_t accTypeSlot = 0;
        size_t accLiteralSlot = 0;
        size_t bodyWriteResultTypeSlot = 0;
        size_t bodyWriteCallSlot = 0;
        size_t bodyWriteLhsTypeSlot = 0;
        size_t bodyWriteRhsTypeSlot = 0;
        ZC_IF_SOME(index, accTypeIndex) { accTypeSlot = index; }
        ZC_IF_SOME(index, accLiteralIndex) { accLiteralSlot = index; }
        ZC_IF_SOME(index, bodyWriteResultTypeIndex) { bodyWriteResultTypeSlot = index; }
        ZC_IF_SOME(index, bodyWriteCallIndex) { bodyWriteCallSlot = index; }
        ZC_IF_SOME(index, bodyWriteLhsTypeIndex) { bodyWriteLhsTypeSlot = index; }
        ZC_IF_SOME(index, bodyWriteRhsTypeIndex) { bodyWriteRhsTypeSlot = index; }
        const auto accType = facts.nodeTypes().entries()[accTypeSlot].value;
        const auto& accLiteralFact = facts.literals().entries()[accLiteralSlot].value;
        const auto bodyWriteResultType = facts.nodeTypes().entries()[bodyWriteResultTypeSlot].value;
        const auto bodyWriteLhsType = facts.nodeTypes().entries()[bodyWriteLhsTypeSlot].value;
        const auto bodyWriteRhsType = facts.nodeTypes().entries()[bodyWriteRhsTypeSlot].value;
        const auto& bodyWriteCallFact = facts.calls().entries()[bodyWriteCallSlot].value;
        const auto& bodyWriteSelected = bodyWriteCallFact.invocation.selected.variant();
        if (!bodyWriteSelected.is<checker::checked::PrimitiveCallable>()) {
          accumulatorsOk = false;
          break;
        }
        const auto bodyWriteOperation =
            bodyWriteSelected.get<checker::checked::PrimitiveCallable>().operation;
        if (!isScalarArithmeticOperation(bodyWriteOperation) || bodyWriteLhsType != accType ||
            bodyWriteRhsType != accType || bodyWriteResultType != accType ||
            accLiteralFact.type != accType) {
          accumulatorsOk = false;
          break;
        }
        if (rhsIsLiteral) {
          size_t bodyWriteRhsLiteralSlot = 0;
          ZC_IF_SOME(index, bodyWriteRhsLiteralIndex) { bodyWriteRhsLiteralSlot = index; }
          const auto& bodyWriteRhsLiteralFact =
              facts.literals().entries()[bodyWriteRhsLiteralSlot].value;
          if (bodyWriteRhsLiteralFact.type != bodyWriteRhsType) {
            accumulatorsOk = false;
            break;
          }
        }
        // The body write right operand must reference the inner loop init
        // local (not the outer loop init local).
        if (!rhsIsLiteral) {
          auto innerInitBinding = ownerLocalBindingForPattern(
              bound.definitions(),
              [&]() -> ast::NodeId {
                const auto& innerLetNode = tree.node(shape.nestedForLoopInnerInit);
                const ast::NodeId innerDeclarations(
                    innerLetNode.payload.words[ast::kLetStmtDeclarationsWord]);
                const ast::NodeList innerDeclarators{
                    tree.node(innerDeclarations)
                        .payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
                    tree.node(innerDeclarations)
                        .payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
                const auto innerDeclarator = tree.list(innerDeclarators)[0];
                return ast::NodeId(
                    tree.node(innerDeclarator).payload.words[ast::kVariableDeclaratorPatternWord]);
              }(),
              tree);
          if (innerInitBinding == zc::none ||
              ZC_ASSERT_NONNULL(bodyWriteRhsBinding) != ZC_ASSERT_NONNULL(innerInitBinding)) {
            accumulatorsOk = false;
            break;
          }
        }
        HirLocalReferenceExpression bodyWriteLeft{
            HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)), bodyWriteLhsType,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(bodyWriteLhsSpan)};
        zc::Maybe<HirLocalReferenceExpression> bodyWriteRight;
        zc::Maybe<HirScalarLiteralExpression> bodyWriteRightLiteral;
        if (rhsIsLiteral) {
          size_t bodyWriteRhsLiteralSlot = 0;
          ZC_IF_SOME(index, bodyWriteRhsLiteralIndex) { bodyWriteRhsLiteralSlot = index; }
          const auto& bodyWriteRhsLiteralFact =
              facts.literals().entries()[bodyWriteRhsLiteralSlot].value;
          bodyWriteRightLiteral = zc::some(HirScalarLiteralExpression{
              HirNodeId(), bodyWriteRhsType, bodyWriteRhsLiteralFact.literal.clone(),
              HirValueCategory::Value, ZC_ASSERT_NONNULL(bodyWriteRhsSpan)});
        } else {
          bodyWriteRight = zc::some(HirLocalReferenceExpression{
              HirNodeId(), hirLocalId(innerInitOrdinal), bodyWriteRhsType, HirValueCategory::Place,
              ZC_ASSERT_NONNULL(bodyWriteRhsSpan)});
        }
        nestedAccumulators.add(PendingForLoopAccumulator{
            HirLocalBinding{HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)), accType,
                            zc::none, ZC_ASSERT_NONNULL(accPatternSpan),
                            ZC_ASSERT_NONNULL(accInitializerSpan)},
            HirScalarLiteralExpression{HirNodeId(), accType, accLiteralFact.literal.clone(),
                                       HirValueCategory::Value,
                                       ZC_ASSERT_NONNULL(accInitializerSpan)},
            HirLocalWriteStatement{HirNodeId(), hirLocalId(static_cast<uint32_t>(accIndex + 1)),
                                   zc::none, bodyWriteResultType, HirNodeId(),
                                   HirLocalWriteKind::Overwrite, ZC_ASSERT_NONNULL(bodyWriteSpan),
                                   ZC_ASSERT_NONNULL(bodyWriteValueSpan)},
            HirPrimitiveBinaryExpression{HirNodeId(), HirNodeId(), HirNodeId(), bodyWriteLhsType,
                                         bodyWriteResultType, HirValueCategory::Value,
                                         bodyWriteOperation, ZC_ASSERT_NONNULL(bodyWriteValueSpan)},
            zc::mv(bodyWriteLeft), rhsIsLiteral, zc::mv(bodyWriteRight),
            zc::mv(bodyWriteRightLiteral), accPattern, bodyWriteExpr});
      }
    }
    if (accumulatorsOk) {
      auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
      auto returnTypeIndex = facts.nodeTypes().indexOf(shape.value);
      if (returnSpan == zc::none || returnTypeIndex == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t returnTypeSlot = 0;
      ZC_IF_SOME(index, returnTypeIndex) { returnTypeSlot = index; }
      const auto returnType = facts.nodeTypes().entries()[returnTypeSlot].value;
      // Resolve the inner loop's trailing break/continue spans and
      // determine whether a labeled break/continue targets the outer
      // loop. The binder has already validated the label; in the
      // two-level nested accumulator slice, a labeled break/continue
      // in the inner body can only target the outer loop.
      zc::Maybe<ir::CompactSpan> innerBreakSpan;
      zc::Maybe<ir::CompactSpan> innerContinueSpan;
      bool innerBreakTargetsEnclosing = false;
      bool innerContinueTargetsEnclosing = false;
      if (shape.nestedForLoopInnerBreak) {
        innerBreakSpan = compactRange(tree.node(shape.nestedForLoopInnerBreak).range);
        const auto labelWord =
            tree.node(shape.nestedForLoopInnerBreak).payload.words[ast::kBreakStmtLabelWord];
        if (labelWord != 0) { innerBreakTargetsEnclosing = true; }
      }
      if (shape.nestedForLoopInnerContinue) {
        innerContinueSpan = compactRange(tree.node(shape.nestedForLoopInnerContinue).range);
        const auto labelWord = tree.node(shape.nestedForLoopInnerContinue)
                                   .payload.words[ast::kContinueStatementLabelWord];
        if (labelWord != 0) { innerContinueTargetsEnclosing = true; }
      }
      loops.nestedForLoopAccumulatorReturn = PendingNestedForLoopAccumulatorReturn{
          zc::mv(ZC_ASSERT_NONNULL(outerCondition)),
          zc::mv(ZC_ASSERT_NONNULL(outerConditionLeft)),
          zc::mv(ZC_ASSERT_NONNULL(outerConditionRight)),
          zc::mv(ZC_ASSERT_NONNULL(outerLoopSpan)),
          zc::mv(ZC_ASSERT_NONNULL(outerLocal)),
          zc::mv(ZC_ASSERT_NONNULL(outerInitLiteral)),
          zc::mv(ZC_ASSERT_NONNULL(outerWrite)),
          zc::mv(ZC_ASSERT_NONNULL(outerWriteValue)),
          zc::mv(ZC_ASSERT_NONNULL(outerWriteValueLeft)),
          zc::mv(ZC_ASSERT_NONNULL(outerWriteValueRight)),
          zc::mv(ZC_ASSERT_NONNULL(innerCondition)),
          zc::mv(ZC_ASSERT_NONNULL(innerConditionLeft)),
          zc::mv(ZC_ASSERT_NONNULL(innerConditionRight)),
          zc::mv(ZC_ASSERT_NONNULL(innerLoopSpan)),
          zc::mv(ZC_ASSERT_NONNULL(innerLocal)),
          zc::mv(ZC_ASSERT_NONNULL(innerInitLiteral)),
          zc::mv(ZC_ASSERT_NONNULL(innerWrite)),
          zc::mv(ZC_ASSERT_NONNULL(innerWriteValue)),
          zc::mv(ZC_ASSERT_NONNULL(innerWriteValueLeft)),
          zc::mv(ZC_ASSERT_NONNULL(innerWriteValueRight)),
          zc::mv(nestedAccumulators),
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), returnType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(returnSpan)},
          shape.forLoopStatement,
          shape.nestedForLoopInnerStatement,
          shape.returnStatement,
          zc::mv(innerBreakSpan),
          zc::mv(innerContinueSpan),
          innerBreakTargetsEnclosing,
          innerContinueTargetsEnclosing};
    }
  }
  // The function's semantic result type is the success type.  The `?!`
  return loops;
}

}  // namespace zomlang::compiler::hir::detail
