// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/hir/build/collect-expression-return-internal.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

SpecializedHirFactCollection HirBuildContext::collectLeadingLocalReturn(
    const CallableSite& site, ConditionalReturnState& state) {
  const auto& definition = site.definition;
  const auto& shape = site.shape;
  const auto ordinal = site.ordinal;
  const bool isMethod = site.isMethod;
  const auto& tree = bound.tree();
  auto& callable = state.callable;
  auto& parameters = state.parameters;
  auto& conditionalReceiver = state.conditionalReceiver;
  auto& visibilityValue = state.visibilityValue;
  auto& linkageValue = state.linkageValue;
  auto& bodySpanValue = state.bodySpanValue;
  auto& returnSpanValue = state.returnSpanValue;
  auto& valueSpanValue = state.valueSpanValue;
  auto& orderingKey = state.orderingKey;
  auto& conditionType = state.conditionType;
  auto& conditionSpan = state.conditionSpan;
  auto& thenSpan = state.thenSpan;
  auto& elseSpan = state.elseSpan;

  // K leading scalar-local bindings followed by one comparison
  // conditional with two literal arms. The bindings reuse the
  // sequential-local binding classification; each comparison operand
  // resolves to a leading local, a parameter, or a scalar literal.
  // A sole-if whose comparison operand is a nested arithmetic
  // expression has no source let bindings; the builder synthesizes
  // one arithmetic temp binding instead.
  auto leadingShapeMaybe = leadingLocalConditionalShape(tree, shape.body);
  const bool synthesizedArithmetic =
      shape.conditionLeftIsNestedArithmetic || shape.conditionRightIsNestedArithmetic;
  if (leadingShapeMaybe == zc::none && !synthesizedArithmetic) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  LeadingLocalConditionalShape leadingShape{};
  ZC_IF_SOME(value, leadingShapeMaybe) { leadingShape = zc::mv(value); }
  if (isMethod || conditionalReceiver != zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  zc::Vector<PendingLeadingLocalBinding> pendingBindings;
  zc::Vector<binder::OwnerLocalBindingId> localBindingIds;
  bool leadingRejected = false;
  if (leadingShapeMaybe != zc::none) {
    for (size_t bindingIndex = 0; bindingIndex < leadingShape.bindings.size(); ++bindingIndex) {
      const auto& binding = leadingShape.bindings[bindingIndex];
      auto ownerBinding = ownerLocalBindingForPattern(bound.definitions(), binding.pattern, tree);
      auto patternSpan = compactRange(tree.node(binding.pattern).range);
      auto initializerSpan = compactRange(tree.node(binding.initializer).range);
      auto initializerTypeIndex = facts.nodeTypes().indexOf(binding.initializer);
      if (ownerBinding == zc::none || patternSpan == zc::none || initializerSpan == zc::none ||
          initializerTypeIndex == zc::none ||
          !ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(ownerBinding), binding.pattern,
                             tree)) {
        break;
      }
      size_t initializerTypeSlot = 0;
      ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
      const identity::SemanticTypeId bindingType =
          facts.nodeTypes().entries()[initializerTypeSlot].value;
      if (!typeExists(bindingType, checkedTypes)) { break; }
      for (const auto existing : localBindingIds) {
        if (existing == ZC_ASSERT_NONNULL(ownerBinding)) leadingRejected = true;
      }
      if (leadingRejected) break;
      localBindingIds.add(ZC_ASSERT_NONNULL(ownerBinding));
      zc::Maybe<checker::checked::CanonicalConstValue> bindingLiteral;
      zc::Maybe<identity::CallableParameterKey> bindingParameter;
      size_t referencedLocal = 0;
      zc::Maybe<checker::PrimitiveOperation> bindingArithmeticOperation;
      zc::Maybe<PendingLeadingConditionOperand> bindingArithmeticLeft;
      zc::Maybe<PendingLeadingConditionOperand> bindingArithmeticRight;
      if (binding.initializerKind == SequentialInitializerKind::Literal) {
        auto literalIndex = facts.literals().indexOf(binding.initializer);
        if (literalIndex == zc::none) { break; }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        if (literalFact.type != bindingType ||
            !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          break;
        }
        bindingLiteral = literalFact.literal.clone();
      } else if (binding.initializerKind == SequentialInitializerKind::LiteralBooleanNot) {
        const auto& unary = tree.node(binding.initializer);
        const auto operand = ast::NodeId(unary.payload.words[ast::kUnaryExpressionOperandWord]);
        const auto literal = facts.literals().entryFor(operand);
        if (literal == zc::none || ZC_ASSERT_NONNULL(literal).value.type != bindingType) break;
        const auto value = ZC_ASSERT_NONNULL(literal).value.literal.booleanValue();
        if (value == zc::none) break;
        bindingLiteral = checker::checked::CanonicalConstValue::boolean(!ZC_ASSERT_NONNULL(value));
      } else if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
        auto referenceBinding = resolvedOwnerLocal(bound.bindings(), binding.initializer);
        if (referenceBinding == zc::none || binding.referencedLocal >= localBindingIds.size() - 1 ||
            ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[binding.referencedLocal]) {
          break;
        }
        referencedLocal = binding.referencedLocal;
      } else if (binding.initializerKind == SequentialInitializerKind::PrimitiveBinary) {
        // A primitive binary initializer: validate its checked call fact
        // and resolve each leaf operand to a literal, a parameter, or an
        // earlier local.
        auto callIndex = facts.calls().indexOf(binding.initializer);
        if (callIndex == zc::none || binding.leftOperand == zc::none ||
            binding.rightOperand == zc::none) {
          break;
        }
        size_t callSlot = 0;
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        const auto& callFact = facts.calls().entries()[callSlot].value;
        const auto& call = callFact.invocation;
        const auto& selected = call.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>()) { break; }
        const auto binaryOperation = selected.get<checker::checked::PrimitiveCallable>().operation;
        const bool comparison = isScalarComparisonOperation(binaryOperation);
        const bool arithmetic = isScalarArithmeticOperation(binaryOperation);
        // The operand type is the shared argument type; a comparison
        // yields a bool result while an arithmetic or logical operator
        // yields its operand type.
        const auto binaryOperandType =
            call.arguments.size() == 2 ? call.arguments[0].sourceType : bindingType;
        const bool operationSupported =
            comparison || (arithmetic && bindingType == binaryOperandType);
        const ast::NodeId binaryLeft(
            tree.node(binding.initializer).payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId binaryRight(
            tree.node(binding.initializer).payload.words[ast::kBinaryExprRhsWord]);
        if (!operationSupported || callFact.node != binding.initializer ||
            call.calleeType != binaryOperandType || call.receiver != zc::none ||
            call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
            call.arguments.size() != 2 || call.arguments[0].sourceNode != binaryLeft ||
            call.arguments[0].sourceType != binaryOperandType ||
            call.arguments[1].sourceNode != binaryRight ||
            call.arguments[1].sourceType != binaryOperandType || call.successType != bindingType ||
            call.resultType != bindingType || call.substitutions != zc::none ||
            call.witnesses != zc::none || call.raises != zc::none) {
          break;
        }
        // Resolve each classified leaf operand to a materializable
        // condition operand.
        auto resolveLeaf =
            [&](const SequentialBinaryOperand& leaf) -> zc::Maybe<PendingLeadingConditionOperand> {
          auto leafSpan = compactRange(tree.node(leaf.node).range);
          if (leafSpan == zc::none) return zc::none;
          if (leaf.kind == SequentialBinaryOperandKind::Literal) {
            auto leafLiteral = facts.literals().indexOf(leaf.node);
            if (leafLiteral == zc::none) return zc::none;
            size_t leafLiteralSlot = 0;
            ZC_IF_SOME(index, leafLiteral) { leafLiteralSlot = index; }
            const auto& literalFact = facts.literals().entries()[leafLiteralSlot].value;
            if (literalFact.type != binaryOperandType) return zc::none;
            return PendingLeadingConditionOperand{binaryOperandType,
                                                  ZC_ASSERT_NONNULL(leafSpan),
                                                  literalFact.literal.clone(),
                                                  zc::none,
                                                  0,
                                                  false,
                                                  leaf.node};
          }
          if (leaf.kind == SequentialBinaryOperandKind::LocalReference) {
            if (leaf.referencedLocal >= localBindingIds.size()) return zc::none;
            auto referenceBinding = resolvedOwnerLocal(bound.bindings(), leaf.node);
            if (referenceBinding == zc::none ||
                ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[leaf.referencedLocal]) {
              return zc::none;
            }
            return PendingLeadingConditionOperand{
                binaryOperandType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                zc::none,          leaf.referencedLocal,        true,
                leaf.node};
          }
          auto parameterHandle = resolvedCallableParameter(bound.bindings(), leaf.node);
          if (parameterHandle == zc::none) return zc::none;
          zc::Maybe<identity::CallableParameterKey> resolvedKey;
          ZC_IF_SOME(handle, parameterHandle) {
            auto authority = registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) {
              for (const auto& parameter : parameters) {
                if (parameter.key == entry.key() && parameter.type == binaryOperandType) {
                  resolvedKey = entry.key().clone();
                }
              }
            }
          }
          if (resolvedKey == zc::none) return zc::none;
          return PendingLeadingConditionOperand{binaryOperandType,
                                                ZC_ASSERT_NONNULL(leafSpan),
                                                zc::none,
                                                zc::mv(resolvedKey),
                                                0,
                                                false,
                                                leaf.node};
        };
        auto leftResolved = resolveLeaf(ZC_ASSERT_NONNULL(binding.leftOperand));
        auto rightResolved = resolveLeaf(ZC_ASSERT_NONNULL(binding.rightOperand));
        if (leftResolved == zc::none || rightResolved == zc::none) break;
        bindingArithmeticOperation = binaryOperation;
        bindingArithmeticLeft = zc::mv(leftResolved);
        bindingArithmeticRight = zc::mv(rightResolved);
      } else {
        auto parameterHandle = resolvedCallableParameter(bound.bindings(), binding.initializer);
        if (parameterHandle == zc::none) { break; }
        zc::Maybe<identity::CallableParameterKey> resolvedKey;
        ZC_IF_SOME(handle, parameterHandle) {
          auto authority = registries.callableParameter(handle);
          ZC_IF_SOME(entry, authority) {
            for (const auto& parameter : parameters) {
              if (parameter.key == entry.key() && parameter.type == bindingType) {
                resolvedKey = entry.key().clone();
              }
            }
          }
        }
        if (resolvedKey == zc::none) { break; }
        bindingParameter = zc::mv(resolvedKey);
      }
      pendingBindings.add(PendingLeadingLocalBinding{
          bindingType, ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan),
          binding.initializerKind, zc::mv(bindingLiteral), zc::mv(bindingParameter),
          referencedLocal, zc::mv(bindingArithmeticOperation), zc::mv(bindingArithmeticLeft),
          zc::mv(bindingArithmeticRight), binding.declarator, binding.initializer});
    }
  }
  if (synthesizedArithmetic) {
    // Synthesize one arithmetic temp binding from the nested
    // arithmetic comparison operand. The arithmetic result is
    // computed into the temp, then the comparison reads it.
    // The leaf operands may reference leading locals, parameters,
    // or scalar literals.
    const ast::NodeId arithNode =
        shape.conditionLeftIsNestedArithmetic ? shape.conditionLeft : shape.conditionRight;
    auto arithTypeIndex = facts.nodeTypes().indexOf(arithNode);
    auto arithCallIndex = facts.calls().indexOf(arithNode);
    auto arithSpan = compactRange(tree.node(arithNode).range);
    if (arithTypeIndex == zc::none || arithCallIndex == zc::none || arithSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t arithTypeSlot = 0;
    size_t arithCallSlot = 0;
    ZC_IF_SOME(index, arithTypeIndex) { arithTypeSlot = index; }
    ZC_IF_SOME(index, arithCallIndex) { arithCallSlot = index; }
    const auto arithType = facts.nodeTypes().entries()[arithTypeSlot].value;
    const auto& arithCallFact = facts.calls().entries()[arithCallSlot].value;
    const auto& arithCall = arithCallFact.invocation;
    const auto& arithSelected = arithCall.selected.variant();
    if (arithCallFact.node != arithNode ||
        !arithSelected.is<checker::checked::PrimitiveCallable>() ||
        !isScalarArithmeticOperation(
            arithSelected.get<checker::checked::PrimitiveCallable>().operation) ||
        arithCall.calleeType != arithType || arithCall.receiver != zc::none ||
        arithCall.receiverMode != zc::none || arithCall.receiverAdjustment != zc::none ||
        arithCall.arguments.size() != 2 ||
        arithCall.arguments[0].sourceNode != shape.nestedArithmeticLeft ||
        arithCall.arguments[0].sourceType != arithType ||
        arithCall.arguments[1].sourceNode != shape.nestedArithmeticRight ||
        arithCall.arguments[1].sourceType != arithType || arithCall.successType != arithType ||
        arithCall.resultType != arithType || arithCall.substitutions != zc::none ||
        arithCall.witnesses != zc::none || arithCall.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto arithOperation = arithSelected.get<checker::checked::PrimitiveCallable>().operation;
    auto resolveArithmeticLeaf =
        [&](ast::NodeId leafNode, bool isLiteral,
            const ir::CompactSpan& leafSpan) -> zc::Maybe<PendingLeadingConditionOperand> {
      if (isLiteral) {
        auto leafLiteralIndex = facts.literals().indexOf(leafNode);
        if (leafLiteralIndex == zc::none) return zc::none;
        size_t leafLiteralSlot = 0;
        ZC_IF_SOME(index, leafLiteralIndex) { leafLiteralSlot = index; }
        const auto& leafLiteralFact = facts.literals().entries()[leafLiteralSlot].value;
        if (leafLiteralFact.type != arithType) return zc::none;
        return PendingLeadingConditionOperand{
            arithType, leafSpan, leafLiteralFact.literal.clone(), zc::none, 0, false, leafNode};
      }
      auto ownerBinding = resolvedOwnerLocal(bound.bindings(), leafNode);
      if (ownerBinding != zc::none) {
        for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size(); ++bindingIndex) {
          if (ZC_ASSERT_NONNULL(ownerBinding) == localBindingIds[bindingIndex]) {
            return PendingLeadingConditionOperand{arithType,    leafSpan, zc::none, zc::none,
                                                  bindingIndex, true,     leafNode};
          }
        }
      }
      auto parameterHandle = resolvedCallableParameter(bound.bindings(), leafNode);
      if (parameterHandle == zc::none) return zc::none;
      zc::Maybe<identity::CallableParameterKey> resolvedKey;
      ZC_IF_SOME(handle, parameterHandle) {
        auto authority = registries.callableParameter(handle);
        ZC_IF_SOME(entry, authority) {
          for (const auto& parameter : parameters) {
            if (parameter.key == entry.key() && parameter.type == arithType) {
              resolvedKey = entry.key().clone();
            }
          }
        }
      }
      if (resolvedKey == zc::none) return zc::none;
      return PendingLeadingConditionOperand{arithType, leafSpan, zc::none, zc::mv(resolvedKey),
                                            0,         false,    leafNode};
    };
    auto arithLeftSpan = compactRange(tree.node(shape.nestedArithmeticLeft).range);
    auto arithRightSpan = compactRange(tree.node(shape.nestedArithmeticRight).range);
    if (arithLeftSpan == zc::none || arithRightSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    auto arithLeft =
        resolveArithmeticLeaf(shape.nestedArithmeticLeft, shape.nestedArithmeticLeftIsLiteral,
                              ZC_ASSERT_NONNULL(arithLeftSpan));
    auto arithRight =
        resolveArithmeticLeaf(shape.nestedArithmeticRight, shape.nestedArithmeticRightIsLiteral,
                              ZC_ASSERT_NONNULL(arithRightSpan));
    if (arithLeft == zc::none || arithRight == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    pendingBindings.add(PendingLeadingLocalBinding{
        arithType, ZC_ASSERT_NONNULL(arithSpan), ZC_ASSERT_NONNULL(arithSpan),
        SequentialInitializerKind::PrimitiveBinary, zc::none, zc::none, 0, arithOperation,
        zc::mv(arithLeft), zc::mv(arithRight), ast::NodeId{}, arithNode});
  }
  // Resolve one comparison operand to a leading local, a parameter, or
  // a scalar literal.
  auto resolveConditionOperand =
      [&](ast::NodeId operandNode, bool isLiteral,
          const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingLeadingConditionOperand> {
    if (!isLiteral) {
      auto operandTypeIndex = facts.nodeTypes().indexOf(operandNode);
      if (operandTypeIndex == zc::none) return zc::none;
      size_t operandTypeSlot = 0;
      ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
      const auto resolvedType = facts.nodeTypes().entries()[operandTypeSlot].value;
      auto ownerBinding = resolvedOwnerLocal(bound.bindings(), operandNode);
      if (ownerBinding != zc::none) {
        for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size(); ++bindingIndex) {
          if (ZC_ASSERT_NONNULL(ownerBinding) == localBindingIds[bindingIndex]) {
            return PendingLeadingConditionOperand{resolvedType, operandSpan, zc::none,   zc::none,
                                                  bindingIndex, true,        operandNode};
          }
        }
      }
      auto parameterHandle = resolvedCallableParameter(bound.bindings(), operandNode);
      if (parameterHandle != zc::none) {
        identity::CallableParameterId handle;
        ZC_IF_SOME(value, parameterHandle) { handle = value; }
        auto authority = registries.callableParameter(handle);
        ZC_IF_SOME(entry, authority) {
          for (const auto& parameter : parameters) {
            if (parameter.key == entry.key()) {
              return PendingLeadingConditionOperand{parameter.type,      operandSpan, zc::none,
                                                    entry.key().clone(), 0,           false,
                                                    operandNode};
            }
          }
        }
      }
      (void)resolvedType;
      return zc::none;
    }
    auto literalIndex = facts.literals().indexOf(operandNode);
    if (literalIndex == zc::none) return zc::none;
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    return PendingLeadingConditionOperand{
        literalFact.type, operandSpan, literalFact.literal.clone(), zc::none, 0, false,
        operandNode};
  };
  // The operand types and comparison call fact are validated below once
  // both operands resolve; placeholder kept out-of-line by computing the
  // spans and node types first.
  zc::Maybe<PendingLeadingConditionOperand> leftOperand;
  zc::Maybe<PendingLeadingConditionOperand> rightOperand;
  identity::SemanticTypeId operandType{};
  checker::PrimitiveOperation operation{};
  if (shape.conditionIsUnary) {
    // The unary `!x` condition desugars to `x == false`. The operand is
    // a parameter reference or a scalar literal; the synthetic false
    // operand has no AST node and carries no checker-produced fact.
    auto operandTypeIndex = facts.nodeTypes().indexOf(shape.conditionUnaryOperand);
    auto unaryCallIndex = facts.calls().indexOf(shape.condition);
    auto operandSpan = compactRange(tree.node(shape.conditionUnaryOperand).range);
    if (leadingRejected || operandTypeIndex == zc::none || unaryCallIndex == zc::none ||
        operandSpan == zc::none) {
      // A unary condition whose operand type or call fact is missing
      // (the body checker drained the construct, or a leading binding
      // could not be resolved) is legal source the lowering carrier
      // does not implement yet. Drain it as a per-definition capability
      // rejection (ZOM4099) rather than an internal missing-fact
      // incident.
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    size_t operandTypeSlot = 0;
    size_t unaryCallSlot = 0;
    ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
    ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
    operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
    const auto& unaryCallFact = facts.calls().entries()[unaryCallSlot].value;
    const auto& unaryCall = unaryCallFact.invocation;
    const auto& unarySelected = unaryCall.selected.variant();
    if (unaryCallFact.node != shape.condition ||
        !unarySelected.is<checker::checked::PrimitiveCallable>() ||
        unarySelected.get<checker::checked::PrimitiveCallable>().operation !=
            checker::PrimitiveOperation::LogicalNot ||
        unaryCall.calleeType != operandType || unaryCall.receiver != zc::none ||
        unaryCall.receiverMode != zc::none || unaryCall.receiverAdjustment != zc::none ||
        unaryCall.arguments.size() != 1 ||
        unaryCall.arguments[0].sourceNode != shape.conditionUnaryOperand ||
        unaryCall.arguments[0].sourceType != operandType ||
        unaryCall.successType != conditionType || unaryCall.resultType != conditionType ||
        unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
        unaryCall.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    leftOperand =
        resolveConditionOperand(shape.conditionUnaryOperand, shape.conditionUnaryOperandIsLiteral,
                                ZC_ASSERT_NONNULL(operandSpan));
    if (leftOperand == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // The synthetic false operand: `!x` desugars to `x == false`.
    auto syntheticValue = checker::checked::CanonicalConstValue::boolean(false);
    rightOperand = PendingLeadingConditionOperand{
        operandType, conditionSpan, zc::mv(syntheticValue), zc::none, 0, false};
    operation = checker::PrimitiveOperation::Eq;
  } else if (shape.conditionIsBoolLiteral) {
    // A bare bool literal condition desugars to `<literal> == true`.
    // The literal carries a checker literal fact, so both operands are
    // constants and the comparison folds to the selected arm.
    auto literalIndex = facts.literals().indexOf(shape.condition);
    auto literalSpan = compactRange(tree.node(shape.condition).range);
    if (leadingRejected || literalIndex == zc::none || literalSpan == zc::none) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    operandType = literalFact.type;
    leftOperand = PendingLeadingConditionOperand{operandType,
                                                 ZC_ASSERT_NONNULL(literalSpan),
                                                 literalFact.literal.clone(),
                                                 zc::none,
                                                 0,
                                                 false,
                                                 shape.condition};
    auto syntheticValue = checker::checked::CanonicalConstValue::boolean(true);
    rightOperand = PendingLeadingConditionOperand{
        operandType, conditionSpan, zc::mv(syntheticValue), zc::none, 0, false};
    operation = checker::PrimitiveOperation::Eq;
  } else if (shape.conditionIsBoolReference) {
    // A bare bool identifier condition desugars to `c == true`. The
    // operand is a leading local or parameter reference; the synthetic
    // true operand has no AST node and carries no checker-produced fact.
    auto operandTypeIndex = facts.nodeTypes().indexOf(shape.condition);
    if (leadingRejected || operandTypeIndex == zc::none) {
      // A bool-reference condition whose type fact is missing (the body
      // checker drained the construct, or a leading binding could not
      // be resolved) is legal source the lowering carrier does not
      // implement yet. Drain it as a per-definition capability
      // rejection (ZOM4099) rather than an internal missing-fact
      // incident.
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    size_t operandTypeSlot = 0;
    ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
    operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
    leftOperand = resolveConditionOperand(shape.condition, false, conditionSpan);
    if (leftOperand == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // The synthetic true operand: `c` desugars to `c == true`.
    auto syntheticValue = checker::checked::CanonicalConstValue::boolean(true);
    rightOperand = PendingLeadingConditionOperand{
        operandType, conditionSpan, zc::mv(syntheticValue), zc::none, 0, false};
    operation = checker::PrimitiveOperation::Eq;
  } else {
    auto leftTypeIndex = facts.nodeTypes().indexOf(shape.conditionLeft);
    auto rightTypeIndex = facts.nodeTypes().indexOf(shape.conditionRight);
    auto callIndex = facts.calls().indexOf(shape.condition);
    auto leftSpan = compactRange(tree.node(shape.conditionLeft).range);
    auto rightSpan = compactRange(tree.node(shape.conditionRight).range);
    if (leadingRejected || leftTypeIndex == zc::none || rightTypeIndex == zc::none ||
        callIndex == zc::none || leftSpan == zc::none || rightSpan == zc::none) {
      // A comparison condition whose operand type or call fact is
      // missing (the body checker drained the construct, or a leading
      // binding could not be resolved) is legal source the lowering
      // carrier does not implement yet. Drain it as a per-definition
      // capability rejection (ZOM4099) rather than an internal
      // missing-fact incident.
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    size_t leftTypeSlot = 0;
    size_t rightTypeSlot = 0;
    size_t callSlot = 0;
    ZC_IF_SOME(index, leftTypeIndex) { leftTypeSlot = index; }
    ZC_IF_SOME(index, rightTypeIndex) { rightTypeSlot = index; }
    ZC_IF_SOME(index, callIndex) { callSlot = index; }
    operandType = facts.nodeTypes().entries()[leftTypeSlot].value;
    const auto rightType = facts.nodeTypes().entries()[rightTypeSlot].value;
    const auto& callFact = facts.calls().entries()[callSlot].value;
    const auto& call = callFact.invocation;
    const auto& selected = call.selected.variant();
    if (operandType != rightType || callFact.node != shape.condition ||
        !selected.is<checker::checked::PrimitiveCallable>() ||
        !(isScalarComparisonOperation(
              selected.get<checker::checked::PrimitiveCallable>().operation) ||
          selected.get<checker::checked::PrimitiveCallable>().operation ==
              checker::PrimitiveOperation::LogicalAnd ||
          selected.get<checker::checked::PrimitiveCallable>().operation ==
              checker::PrimitiveOperation::LogicalOr) ||
        call.calleeType != operandType || call.receiver != zc::none ||
        call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
        call.arguments.size() != 2 || call.arguments[0].sourceNode != shape.conditionLeft ||
        call.arguments[0].sourceType != operandType ||
        call.arguments[1].sourceNode != shape.conditionRight ||
        call.arguments[1].sourceType != operandType || call.successType != conditionType ||
        call.resultType != conditionType || call.substitutions != zc::none ||
        call.witnesses != zc::none || call.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // The nested arithmetic operand resolves to the synthesized
    // temp local (the last binding); the other operand resolves
    // normally.
    if (synthesizedArithmetic && shape.conditionLeftIsNestedArithmetic) {
      leftOperand = PendingLeadingConditionOperand{
          operandType, ZC_ASSERT_NONNULL(leftSpan), zc::none, zc::none, pendingBindings.size() - 1,
          true,        shape.conditionLeft};
    } else {
      leftOperand = resolveConditionOperand(shape.conditionLeft, shape.conditionLeftIsLiteral,
                                            ZC_ASSERT_NONNULL(leftSpan));
    }
    if (synthesizedArithmetic && shape.conditionRightIsNestedArithmetic) {
      rightOperand = PendingLeadingConditionOperand{
          operandType, ZC_ASSERT_NONNULL(rightSpan), zc::none, zc::none, pendingBindings.size() - 1,
          true,        shape.conditionRight};
    } else {
      rightOperand = resolveConditionOperand(shape.conditionRight, shape.conditionRightIsLiteral,
                                             ZC_ASSERT_NONNULL(rightSpan));
    }
    if (leftOperand == zc::none || rightOperand == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Every condition operand shares the comparison operand type.
    const auto& leftResolved = ZC_ASSERT_NONNULL(leftOperand);
    const auto& rightResolved = ZC_ASSERT_NONNULL(rightOperand);
    if (leftResolved.type != operandType || rightResolved.type != operandType) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    operation = selected.get<checker::checked::PrimitiveCallable>().operation;
  }
  // Build one conditional arm from its return-value node. A scalar-
  // literal arm carries the checked literal fact; a bare-identifier
  // arm resolves to a leading local reference or a function parameter
  // reference; a binary arm resolves the checked call fact and lowers
  // its two leaf operands into a primitive binary operation.
  bool armRejected = false;
  auto buildLeadingArm = [&](ast::NodeId armNode, identity::SemanticTypeId armType,
                             const ir::CompactSpan& armSpan) -> zc::Maybe<PendingConditionalArm> {
    if (tree.node(armNode).kind == ast::SyntaxKind::IdentExpr) {
      auto ownerBinding = resolvedOwnerLocal(bound.bindings(), armNode);
      if (ownerBinding != zc::none) {
        for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size(); ++bindingIndex) {
          if (ZC_ASSERT_NONNULL(ownerBinding) == localBindingIds[bindingIndex]) {
            auto reference = HirLocalReferenceExpression{
                HirNodeId(), hirLocalId(static_cast<uint32_t>(bindingIndex + 1)), armType,
                HirValueCategory::Place, armSpan};
            return PendingConditionalArm{zc::none, zc::none, zc::mv(reference), armType, armSpan,
                                         zc::none, armNode};
          }
        }
      }
      auto parameter = resolvedCallableParameter(bound.bindings(), armNode);
      if (parameter == zc::none) {
        armRejected = true;
        return zc::none;
      }
      identity::CallableParameterId handle;
      ZC_IF_SOME(value, parameter) { handle = value; }
      auto authority = registries.callableParameter(handle);
      if (authority == zc::none) {
        armRejected = true;
        return zc::none;
      }
      zc::Maybe<PendingConditionalArm> built;
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& parameterCandidate : parameters) {
          if (parameterCandidate.key == entry.key() && parameterCandidate.type == armType) {
            matches = true;
          }
        }
        if (!matches) {
          armRejected = true;
        } else {
          auto reference = HirParameterReferenceExpression{
              HirNodeId(), entry.key().clone(), armType, HirValueCategory::Place, armSpan};
          built = PendingConditionalArm{zc::none, zc::mv(reference), zc::none, armType,
                                        armSpan,  zc::none,          armNode};
        }
      }
      return built;
    }
    if (tree.node(armNode).kind == ast::SyntaxKind::BinaryExpr) {
      auto armCallIndex = facts.calls().indexOf(armNode);
      if (armCallIndex == zc::none) {
        armRejected = true;
        return zc::none;
      }
      size_t armCallSlot = 0;
      ZC_IF_SOME(index, armCallIndex) { armCallSlot = index; }
      const auto& armCallFact = facts.calls().entries()[armCallSlot].value;
      const auto& armCall = armCallFact.invocation;
      const auto& armSelected = armCall.selected.variant();
      if (!armSelected.is<checker::checked::PrimitiveCallable>()) {
        armRejected = true;
        return zc::none;
      }
      const auto armOperation = armSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(armOperation) &&
          !isScalarComparisonOperation(armOperation)) {
        armRejected = true;
        return zc::none;
      }
      if (armCall.arguments.size() != 2 || armCall.resultType != armType ||
          armCall.successType != armType || armCall.receiver != zc::none ||
          armCall.receiverMode != zc::none || armCall.receiverAdjustment != zc::none) {
        armRejected = true;
        return zc::none;
      }
      const auto armOperandType = armCall.arguments[0].sourceType;
      if (armCall.arguments[1].sourceType != armOperandType ||
          armCall.calleeType != armOperandType) {
        armRejected = true;
        return zc::none;
      }
      auto buildLeaf = [&](ast::NodeId operandNode) -> zc::Maybe<PendingConditionalArm> {
        if (tree.node(operandNode).kind == ast::SyntaxKind::IdentExpr) {
          auto leafOwnerBinding = resolvedOwnerLocal(bound.bindings(), operandNode);
          if (leafOwnerBinding != zc::none) {
            for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size(); ++bindingIndex) {
              if (ZC_ASSERT_NONNULL(leafOwnerBinding) == localBindingIds[bindingIndex]) {
                auto leafSpan = compactRange(tree.node(operandNode).range);
                if (leafSpan == zc::none) {
                  armRejected = true;
                  return zc::none;
                }
                auto reference = HirLocalReferenceExpression{
                    HirNodeId(), hirLocalId(static_cast<uint32_t>(bindingIndex + 1)),
                    armOperandType, HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
                return PendingConditionalArm{zc::none,
                                             zc::none,
                                             zc::mv(reference),
                                             armOperandType,
                                             ZC_ASSERT_NONNULL(leafSpan),
                                             zc::none,
                                             operandNode};
              }
            }
          }
          auto leafParameter = resolvedCallableParameter(bound.bindings(), operandNode);
          if (leafParameter == zc::none) {
            armRejected = true;
            return zc::none;
          }
          identity::CallableParameterId leafHandle;
          ZC_IF_SOME(value, leafParameter) { leafHandle = value; }
          auto leafAuthority = registries.callableParameter(leafHandle);
          if (leafAuthority == zc::none) {
            armRejected = true;
            return zc::none;
          }
          zc::Maybe<PendingConditionalArm> leafBuilt;
          ZC_IF_SOME(entry, leafAuthority) {
            bool leafMatches = false;
            for (const auto& parameterCandidate : parameters) {
              if (parameterCandidate.key == entry.key() &&
                  parameterCandidate.type == armOperandType) {
                leafMatches = true;
              }
            }
            auto leafSpan = compactRange(tree.node(operandNode).range);
            if (!leafMatches || leafSpan == zc::none) {
              armRejected = true;
            } else {
              auto reference = HirParameterReferenceExpression{
                  HirNodeId(), entry.key().clone(), armOperandType, HirValueCategory::Place,
                  ZC_ASSERT_NONNULL(leafSpan)};
              leafBuilt =
                  PendingConditionalArm{zc::none,       zc::mv(reference),           zc::none,
                                        armOperandType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                                        operandNode};
            }
          }
          return leafBuilt;
        }
        if (!isScalarLiteral(tree.node(operandNode).kind)) {
          armRejected = true;
          return zc::none;
        }
        auto leafLiteralIndex = facts.literals().indexOf(operandNode);
        if (leafLiteralIndex == zc::none) {
          armRejected = true;
          return zc::none;
        }
        size_t leafLiteralSlot = 0;
        ZC_IF_SOME(index, leafLiteralIndex) { leafLiteralSlot = index; }
        const auto& leafLiteralFact = facts.literals().entries()[leafLiteralSlot].value;
        auto leafSpan = compactRange(tree.node(operandNode).range);
        if (leafSpan == zc::none) {
          armRejected = true;
          return zc::none;
        }
        return PendingConditionalArm{
            leafLiteralFact.literal.clone(), zc::none, zc::none,   armOperandType,
            ZC_ASSERT_NONNULL(leafSpan),     zc::none, operandNode};
      };
      auto armLeft = buildLeaf(armCall.arguments[0].sourceNode);
      auto armRight = buildLeaf(armCall.arguments[1].sourceNode);
      if (armRejected || armLeft == zc::none || armRight == zc::none) { return zc::none; }
      auto armBinary = PendingConditionalArmBinary{
          zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(armLeft))),
          zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(armRight))), armOperandType,
          armOperation};
      return PendingConditionalArm{zc::none, zc::none,          zc::none, armType,
                                   armSpan,  zc::mv(armBinary), armNode};
    }
    auto literalIndex = facts.literals().indexOf(armNode);
    if (literalIndex == zc::none) {
      armRejected = true;
      return zc::none;
    }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    if (literalFact.type != armType) {
      armRejected = true;
      return zc::none;
    }
    return PendingConditionalArm{
        literalFact.literal.clone(), zc::none, zc::none, armType, armSpan, zc::none, armNode};
  };
  auto thenArm = buildLeadingArm(shape.thenReturnValue, callable.success, thenSpan);
  auto elseArm = buildLeadingArm(shape.elseReturnValue, callable.success, elseSpan);
  if (armRejected || thenArm == zc::none || elseArm == zc::none) {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  }
  auto leadingPending = PendingLeadingLocalConditionalReturn{
      zc::mv(pendingBindings),
      zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
      zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
      operandType,
      conditionType,
      operation,
      conditionSpan,
      zc::mv(ZC_ASSERT_NONNULL(thenArm)),
      zc::mv(ZC_ASSERT_NONNULL(elseArm)),
      callable.success,
      thenSpan,
      elseSpan,
      returnSpanValue,
      shape.conditionIsUnary || shape.conditionIsBoolReference || shape.conditionIsBoolLiteral,
      shape.conditionIsBoolReference,
      leadingShape.tailStatement};
  pendingFunctions.add(PendingFunctionDeclaration{
      definition.definition, definition.node, callable.success, zc::mv(parameters), zc::none,
      zc::mv(visibilityValue), linkageValue, compactSpan(definition.source), bodySpanValue,
      returnSpanValue, valueSpanValue, zc::mv(orderingKey), shape.body, shape.returnStatement,
      shape.value, zc::none, LeadingLocalConditionalReturn{zc::mv(leadingPending)}});
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
