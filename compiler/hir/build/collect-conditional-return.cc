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

SpecializedHirFactCollection HirBuildContext::collectConditionalReturn(const CallableSite& site) {
  const auto& definition = site.definition;
  auto& shape = site.shape;
  const auto ordinal = site.ordinal;
  const auto& tree = bound.tree();
  // Conditional shape: if/else where both branches return either a scalar
  // literal or a bare parameter reference. Arms may differ in kind.
  auto conditionTypeIndex = facts.nodeTypes().indexOf(shape.condition);
  auto thenTypeIndex = facts.nodeTypes().indexOf(shape.thenReturnValue);
  auto elseTypeIndex = facts.nodeTypes().indexOf(shape.elseReturnValue);
  auto bodySpan = compactRange(tree.node(shape.body).range);
  auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
  auto valueSpan = compactRange(tree.node(shape.value).range);
  auto conditionSpan = compactRange(tree.node(shape.condition).range);
  auto thenSpan = compactRange(tree.node(shape.thenReturnValue).range);
  auto elseSpan = compactRange(tree.node(shape.elseReturnValue).range);
  if (conditionTypeIndex == zc::none || thenTypeIndex == zc::none || elseTypeIndex == zc::none ||
      bodySpan == zc::none || returnSpan == zc::none || valueSpan == zc::none ||
      conditionSpan == zc::none || thenSpan == zc::none || elseSpan == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  auto collected = ConditionalReturnState::collectCallable(*this, site, zc::none);
  if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
  auto callable = zc::mv(collected).get<ConditionalReturnState::ExpressionCallable>();
  size_t thenTypeSlot = 0;
  size_t elseTypeSlot = 0;
  ZC_IF_SOME(index, thenTypeIndex) { thenTypeSlot = index; }
  ZC_IF_SOME(index, elseTypeIndex) { elseTypeSlot = index; }
  const auto thenType = facts.nodeTypes().entries()[thenTypeSlot].value;
  const auto elseType = facts.nodeTypes().entries()[elseTypeSlot].value;
  if (thenType != callable.signature.success || elseType != callable.signature.success) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  // Resolve the condition: either a bare bool parameter reference or an
  // `a == b` equality comparison of two same-typed scalar parameters. The
  // equality form consumes the checker Eq call fact.
  ir::CompactSpan bodySpanValue = compactSpan(definition.source);
  ir::CompactSpan returnSpanValue = compactSpan(definition.source);
  ir::CompactSpan valueSpanValue = compactSpan(definition.source);
  ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
  ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
  ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
  zc::Array<uint8_t> orderingKey = definition.key.encode();
  size_t conditionTypeSlot = 0;
  ZC_IF_SOME(index, conditionTypeIndex) { conditionTypeSlot = index; }
  const auto conditionType = facts.nodeTypes().entries()[conditionTypeSlot].value;

  ConditionalReturnState state{callable.signature,
                               zc::mv(callable.parameters),
                               zc::mv(callable.receiver),
                               zc::mv(callable.visibility),
                               callable.linkage,
                               bodySpanValue,
                               returnSpanValue,
                               valueSpanValue,
                               zc::mv(orderingKey),
                               conditionType,
                               thenType,
                               elseType,
                               ZC_ASSERT_NONNULL(conditionSpan),
                               ZC_ASSERT_NONNULL(thenSpan),
                               ZC_ASSERT_NONNULL(elseSpan)};
  if (shape.isLeadingLocalConditional) return collectLeadingLocalReturn(site, state);
  if (shape.isMatchChainedEquality) return collectChainedMatchReturn(site, state);
  return collectConditionAndArms(site, state);
}

SpecializedHirFactCollection HirBuildContext::collectConditionAndArms(
    const CallableSite& site, ConditionalReturnState& state) {
  const auto& definition = site.definition;
  const auto& shape = site.shape;
  const auto ordinal = site.ordinal;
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
  auto& thenType = state.thenType;
  auto& elseType = state.elseType;
  auto& conditionSpan = state.conditionSpan;
  auto& thenSpan = state.thenSpan;
  auto& elseSpan = state.elseSpan;

  PendingConditionalCondition pendingCondition;
  if (shape.isMatchEquality) {
    // Integer match-equality: synthesize `scrutinee == literal` without
    // an AST BinaryExpr node. The scrutinee resolves to a parameter
    // reference (left operand); the pattern literal provides the right
    // operand and its checked literal fact. The comparison has no call
    // fact or comparison-result node-type fact, so the count equations
    // subtract the phantom terms.
    auto scrutineeTypeIndex = facts.nodeTypes().indexOf(shape.condition);
    auto literalIndex = facts.literals().indexOf(shape.matchEqualityLiteral);
    auto literalSpan = compactRange(tree.node(shape.matchEqualityLiteral).range);
    if (scrutineeTypeIndex == zc::none || literalIndex == zc::none || literalSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t scrutineeTypeSlot = 0;
    size_t literalSlot = 0;
    ZC_IF_SOME(index, scrutineeTypeIndex) { scrutineeTypeSlot = index; }
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto operandType = facts.nodeTypes().entries()[scrutineeTypeSlot].value;
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    auto boolCanonical = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
    if (!boolCanonical.is<type::semantic::CanonicalTypeData>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto boolInterned =
        semanticTypes.intern(zc::mv(boolCanonical).get<type::semantic::CanonicalTypeData>());
    if (!boolInterned.is<type::SemanticTypeInterned>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto boolType = boolInterned.get<type::SemanticTypeInterned>().id;
    auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
    if (conditionParameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    identity::CallableParameterId conditionHandle;
    ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
    auto conditionAuthority = registries.callableParameter(conditionHandle);
    if (conditionAuthority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    zc::Maybe<PendingConditionalArm> leftOperand;
    ZC_IF_SOME(entry, conditionAuthority) {
      bool matches = false;
      for (const auto& parameterCandidate : parameters) {
        if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
          matches = true;
        }
      }
      if (!matches) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto reference = HirParameterReferenceExpression{
          HirNodeId(), entry.key().clone(), operandType, HirValueCategory::Place, conditionSpan};
      leftOperand =
          PendingConditionalArm{zc::none,      zc::mv(reference), zc::none,       operandType,
                                conditionSpan, zc::none,          shape.condition};
    }
    auto rightOperand = PendingConditionalArm{literalFact.literal.clone(),
                                              zc::none,
                                              zc::none,
                                              operandType,
                                              ZC_ASSERT_NONNULL(literalSpan),
                                              zc::none,
                                              shape.matchEqualityLiteral};
    pendingCondition.equality = PendingEqualityCondition{
        zc::mv(ZC_ASSERT_NONNULL(leftOperand)), zc::mv(rightOperand), operandType, boolType,
        checker::PrimitiveOperation::Eq,        conditionSpan,        false};
  } else if (shape.conditionIsEquality) {
    // The comparison condition consumes the checked relational call fact
    // whose two arguments are the left and right operands. Each operand is
    // either a parameter reference or a scalar literal; at least one is a
    // parameter, from which the shared operand type is derived.
    auto leftTypeIndex = facts.nodeTypes().indexOf(shape.conditionLeft);
    auto rightTypeIndex = facts.nodeTypes().indexOf(shape.conditionRight);
    auto callIndex = facts.calls().indexOf(shape.condition);
    auto leftSpan = compactRange(tree.node(shape.conditionLeft).range);
    auto rightSpan = compactRange(tree.node(shape.conditionRight).range);
    if (leftTypeIndex == zc::none || rightTypeIndex == zc::none || callIndex == zc::none ||
        leftSpan == zc::none || rightSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t leftTypeSlot = 0;
    size_t rightTypeSlot = 0;
    size_t callSlot = 0;
    ZC_IF_SOME(index, leftTypeIndex) { leftTypeSlot = index; }
    ZC_IF_SOME(index, rightTypeIndex) { rightTypeSlot = index; }
    ZC_IF_SOME(index, callIndex) { callSlot = index; }
    const auto operandType = facts.nodeTypes().entries()[leftTypeSlot].value;
    const auto rightType = facts.nodeTypes().entries()[rightTypeSlot].value;
    const auto& callFact = facts.calls().entries()[callSlot].value;
    const auto& call = callFact.invocation;
    const auto& selected = call.selected.variant();
    // Both operand type facts must share the primitive scalar type and the
    // call fact must match the binary-operation contract exactly for one
    // of the six relational comparison operators or the two logical
    // short-circuit operators (all produce bool).
    const auto conditionOp = selected.get<checker::checked::PrimitiveCallable>().operation;
    const bool conditionOpSupported = isScalarComparisonOperation(conditionOp) ||
                                      conditionOp == checker::PrimitiveOperation::LogicalAnd ||
                                      conditionOp == checker::PrimitiveOperation::LogicalOr;
    if (operandType != rightType || callFact.node != shape.condition ||
        !selected.is<checker::checked::PrimitiveCallable>() || !conditionOpSupported ||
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
    // Build one operand: a parameter operand resolves to a parameter
    // reference; a literal operand consumes its checked literal fact. Both
    // operands must share the derived operand type.
    bool operandRejected = false;
    auto buildOperand =
        [&](ast::NodeId operandNode, bool isLiteral,
            const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingConditionalArm> {
      if (!isLiteral) {
        auto parameter = resolvedCallableParameter(bound.bindings(), operandNode);
        if (parameter == zc::none) {
          operandRejected = true;
          return zc::none;
        }
        identity::CallableParameterId handle;
        ZC_IF_SOME(value, parameter) { handle = value; }
        auto authority = registries.callableParameter(handle);
        if (authority == zc::none) {
          operandRejected = true;
          return zc::none;
        }
        zc::Maybe<PendingConditionalArm> built;
        ZC_IF_SOME(entry, authority) {
          bool matches = false;
          for (const auto& parameterCandidate : parameters) {
            if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
              matches = true;
            }
          }
          if (!matches) {
            operandRejected = true;
          } else {
            auto reference =
                HirParameterReferenceExpression{HirNodeId(), entry.key().clone(), operandType,
                                                HirValueCategory::Place, operandSpan};
            built = PendingConditionalArm{zc::none,    zc::mv(reference), zc::none,   operandType,
                                          operandSpan, zc::none,          operandNode};
          }
        }
        return built;
      }
      auto literalIndex = facts.literals().indexOf(operandNode);
      if (literalIndex == zc::none) {
        operandRejected = true;
        return zc::none;
      }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      return PendingConditionalArm{literalFact.literal.clone(),
                                   zc::none,
                                   zc::none,
                                   operandType,
                                   operandSpan,
                                   zc::none,
                                   operandNode};
    };
    auto leftOperand = buildOperand(shape.conditionLeft, shape.conditionLeftIsLiteral,
                                    ZC_ASSERT_NONNULL(leftSpan));
    auto rightOperand = buildOperand(shape.conditionRight, shape.conditionRightIsLiteral,
                                     ZC_ASSERT_NONNULL(rightSpan));
    if (operandRejected || leftOperand == zc::none || rightOperand == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    pendingCondition.equality =
        PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                 zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                                 operandType,
                                 conditionType,
                                 selected.get<checker::checked::PrimitiveCallable>().operation,
                                 conditionSpan,
                                 false,
                                 shape.condition};
  } else if (shape.conditionIsUnary) {
    // The unary `!x` condition desugars to `x == false`. The operand is
    // a parameter reference or a scalar literal; the synthetic false
    // operand has no AST node and carries no checker-produced fact. The
    // desugared comparison reuses the equality condition path.
    auto operandTypeIndex = facts.nodeTypes().indexOf(shape.conditionUnaryOperand);
    auto callIndex = facts.calls().indexOf(shape.condition);
    auto operandSpan = compactRange(tree.node(shape.conditionUnaryOperand).range);
    if (operandTypeIndex == zc::none || callIndex == zc::none || operandSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t operandTypeSlot = 0;
    size_t callSlot = 0;
    ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
    ZC_IF_SOME(index, callIndex) { callSlot = index; }
    const auto operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
    const auto& callFact = facts.calls().entries()[callSlot].value;
    const auto& call = callFact.invocation;
    const auto& selected = call.selected.variant();
    // The call fact must match the primitive-unary contract: one argument
    // (the operand), a LogicalNot primitive callable, and a bool result.
    if (callFact.node != shape.condition || !selected.is<checker::checked::PrimitiveCallable>() ||
        selected.get<checker::checked::PrimitiveCallable>().operation !=
            checker::PrimitiveOperation::LogicalNot ||
        call.calleeType != operandType || call.receiver != zc::none ||
        call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
        call.arguments.size() != 1 || call.arguments[0].sourceNode != shape.conditionUnaryOperand ||
        call.arguments[0].sourceType != operandType || call.successType != conditionType ||
        call.resultType != conditionType || call.substitutions != zc::none ||
        call.witnesses != zc::none || call.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Build the real operand: a parameter reference or a scalar literal.
    bool operandRejected = false;
    zc::Maybe<PendingConditionalArm> realOperand;
    if (!shape.conditionUnaryOperandIsLiteral) {
      auto parameter = resolvedCallableParameter(bound.bindings(), shape.conditionUnaryOperand);
      if (parameter == zc::none) {
        operandRejected = true;
      } else {
        identity::CallableParameterId handle;
        ZC_IF_SOME(value, parameter) { handle = value; }
        auto authority = registries.callableParameter(handle);
        if (authority == zc::none) {
          operandRejected = true;
        } else {
          ZC_IF_SOME(entry, authority) {
            bool matches = false;
            for (const auto& parameterCandidate : parameters) {
              if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
                matches = true;
              }
            }
            if (!matches) {
              operandRejected = true;
            } else {
              auto reference = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                               operandType, HirValueCategory::Place,
                                                               ZC_ASSERT_NONNULL(operandSpan)};
              realOperand = PendingConditionalArm{zc::none,
                                                  zc::mv(reference),
                                                  zc::none,
                                                  operandType,
                                                  ZC_ASSERT_NONNULL(operandSpan),
                                                  zc::none,
                                                  shape.conditionUnaryOperand};
            }
          }
        }
      }
    } else {
      auto literalIndex = facts.literals().indexOf(shape.conditionUnaryOperand);
      if (literalIndex == zc::none) {
        operandRejected = true;
      } else {
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        realOperand = PendingConditionalArm{literalFact.literal.clone(),
                                            zc::none,
                                            zc::none,
                                            operandType,
                                            ZC_ASSERT_NONNULL(operandSpan),
                                            zc::none,
                                            shape.conditionUnaryOperand};
      }
    }
    if (operandRejected || realOperand == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // The synthetic false operand: `!x` desugars to `x == false`.
    auto syntheticValue = checker::checked::CanonicalConstValue::boolean(false);
    auto syntheticOperand = PendingConditionalArm{zc::mv(syntheticValue), zc::none, zc::none,
                                                  operandType, conditionSpan};
    pendingCondition.equality = PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(realOperand)),
                                                         zc::mv(syntheticOperand),
                                                         operandType,
                                                         conditionType,
                                                         checker::PrimitiveOperation::Eq,
                                                         conditionSpan,
                                                         true};
  } else if (shape.hasMatchGuard) {
    // Match-guard: the condition is a conjunction of the scrutinee bool
    // parameter and the guard comparison. The scrutinee resolves to a
    // parameter reference (the bare-parameter path); the guard resolves
    // to an equality condition whose operands are a parameter reference
    // and a scalar literal. The HIR builder materializes the guard
    // comparison and the conjunction (BitAnd) as two primitive binaries,
    // keeping the four-block diamond CFG.
    auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
    if (conditionParameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    identity::CallableParameterId conditionHandle;
    ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
    auto conditionAuthority = registries.callableParameter(conditionHandle);
    if (conditionAuthority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    zc::Maybe<HirParameterReferenceExpression> scrutineeRef;
    ZC_IF_SOME(entry, conditionAuthority) {
      scrutineeRef = HirParameterReferenceExpression{
          HirNodeId(), entry.key().clone(), conditionType, HirValueCategory::Place, conditionSpan};
    }
    if (scrutineeRef == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // The guard is a BinaryExpr whose one operand is a bare identifier
    // (parameter reference) and whose other operand is a scalar literal.
    const ast::NodeId guardLeft(tree.node(shape.matchGuard).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId guardRight(
        tree.node(shape.matchGuard).payload.words[ast::kBinaryExprRhsWord]);
    const bool guardLeftIsIdent =
        tree.contains(guardLeft) && tree.node(guardLeft).kind == ast::SyntaxKind::IdentExpr;
    const bool guardRightIsIdent =
        tree.contains(guardRight) && tree.node(guardRight).kind == ast::SyntaxKind::IdentExpr;
    if (guardLeftIsIdent == guardRightIsIdent) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const ast::NodeId guardParamNode = guardLeftIsIdent ? guardLeft : guardRight;
    const ast::NodeId guardLiteralNode = guardLeftIsIdent ? guardRight : guardLeft;
    auto guardLeftTypeIndex = facts.nodeTypes().indexOf(guardLeft);
    auto guardRightTypeIndex = facts.nodeTypes().indexOf(guardRight);
    auto guardCallIndex = facts.calls().indexOf(shape.matchGuard);
    auto guardLeftSpan = compactRange(tree.node(guardLeft).range);
    auto guardRightSpan = compactRange(tree.node(guardRight).range);
    if (guardLeftTypeIndex == zc::none || guardRightTypeIndex == zc::none ||
        guardCallIndex == zc::none || guardLeftSpan == zc::none || guardRightSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t guardLeftTypeSlot = 0;
    size_t guardRightTypeSlot = 0;
    size_t guardCallSlot = 0;
    ZC_IF_SOME(index, guardLeftTypeIndex) { guardLeftTypeSlot = index; }
    ZC_IF_SOME(index, guardRightTypeIndex) { guardRightTypeSlot = index; }
    ZC_IF_SOME(index, guardCallIndex) { guardCallSlot = index; }
    const auto guardOperandType = facts.nodeTypes().entries()[guardLeftTypeSlot].value;
    const auto guardRightType = facts.nodeTypes().entries()[guardRightTypeSlot].value;
    const auto& guardCallFact = facts.calls().entries()[guardCallSlot].value;
    const auto& guardCall = guardCallFact.invocation;
    const auto& guardSelected = guardCall.selected.variant();
    const auto guardOp = guardSelected.get<checker::checked::PrimitiveCallable>().operation;
    if (guardOperandType != guardRightType || guardCallFact.node != shape.matchGuard ||
        !guardSelected.is<checker::checked::PrimitiveCallable>() ||
        !isScalarComparisonOperation(guardOp) || guardCall.calleeType != guardOperandType ||
        guardCall.receiver != zc::none || guardCall.receiverMode != zc::none ||
        guardCall.receiverAdjustment != zc::none || guardCall.arguments.size() != 2 ||
        guardCall.arguments[0].sourceNode != guardLeft ||
        guardCall.arguments[0].sourceType != guardOperandType ||
        guardCall.arguments[1].sourceNode != guardRight ||
        guardCall.arguments[1].sourceType != guardOperandType ||
        guardCall.successType != conditionType || guardCall.resultType != conditionType ||
        guardCall.substitutions != zc::none || guardCall.witnesses != zc::none ||
        guardCall.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Build the guard parameter operand.
    auto guardParameter = resolvedCallableParameter(bound.bindings(), guardParamNode);
    if (guardParameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    identity::CallableParameterId guardParamHandle;
    ZC_IF_SOME(value, guardParameter) { guardParamHandle = value; }
    auto guardParamAuthority = registries.callableParameter(guardParamHandle);
    if (guardParamAuthority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    zc::Maybe<PendingConditionalArm> guardParamArm;
    ZC_IF_SOME(entry, guardParamAuthority) {
      bool matches = false;
      for (const auto& parameterCandidate : parameters) {
        if (parameterCandidate.key == entry.key() && parameterCandidate.type == guardOperandType) {
          matches = true;
        }
      }
      if (!matches) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto reference = HirParameterReferenceExpression{
          HirNodeId(), entry.key().clone(), guardOperandType, HirValueCategory::Place,
          (guardLeftIsIdent ? ZC_ASSERT_NONNULL(guardLeftSpan)
                            : ZC_ASSERT_NONNULL(guardRightSpan))};
      guardParamArm = PendingConditionalArm{
          zc::none,
          zc::mv(reference),
          zc::none,
          guardOperandType,
          (guardLeftIsIdent ? ZC_ASSERT_NONNULL(guardLeftSpan) : ZC_ASSERT_NONNULL(guardRightSpan)),
          zc::none,
          guardParamNode};
    }
    if (guardParamArm == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Build the guard literal operand.
    auto guardLiteralIndex = facts.literals().indexOf(guardLiteralNode);
    if (guardLiteralIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t guardLiteralSlot = 0;
    ZC_IF_SOME(index, guardLiteralIndex) { guardLiteralSlot = index; }
    const auto& guardLiteralFact = facts.literals().entries()[guardLiteralSlot].value;
    auto guardLiteralArm = PendingConditionalArm{
        guardLiteralFact.literal.clone(),
        zc::none,
        zc::none,
        guardOperandType,
        (guardLeftIsIdent ? ZC_ASSERT_NONNULL(guardRightSpan) : ZC_ASSERT_NONNULL(guardLeftSpan)),
        zc::none,
        guardLiteralNode};
    // The guard comparison condition. The left operand is the parameter
    // and the right operand is the literal when the guard source is
    // `param <op> literal`; the roles swap for `literal <op> param`.
    auto guardEquality = PendingEqualityCondition{
        guardLeftIsIdent ? zc::mv(ZC_ASSERT_NONNULL(guardParamArm)) : zc::mv(guardLiteralArm),
        guardLeftIsIdent ? zc::mv(guardLiteralArm) : zc::mv(ZC_ASSERT_NONNULL(guardParamArm)),
        guardOperandType,
        conditionType,
        guardOp,
        conditionSpan,
        false,
        shape.matchGuard};
    pendingCondition.conjunctive =
        PendingConjunctiveCondition{zc::mv(ZC_ASSERT_NONNULL(scrutineeRef)), zc::mv(guardEquality),
                                    conditionSpan, shape.matchGuard};
  } else if (shape.conditionIsCall) {
    // A direct call condition: `if (f(args))`. The checked call fact on
    // the condition node resolves to a DirectCallable whose callee is a
    // free function. The call result is bool and drives the conditional.
    // The HIR builder materializes the call as a HirDirectCallExpression;
    // the MIR builder evaluates it into a temporary before SwitchInt.
    const auto& sourceCall = tree.node(shape.condition);
    const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList arguments{sourceCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                  sourceCall.payload.words[ast::kCallExpressionArgsSizeWord]};
    auto calleeTypeIndex = facts.nodeTypes().indexOf(calleeNode);
    auto checkedCallIndex = facts.calls().indexOf(shape.condition);
    auto callKey = checkedNodeKey(tree, shape.condition);
    auto dispatchIndex =
        callKey == zc::none ? zc::none : findDispatchFact(ZC_ASSERT_NONNULL(callKey));
    auto callee = resolvedDefinition(bound.bindings(), calleeNode);
    if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(arguments) || calleeTypeIndex == zc::none || checkedCallIndex == zc::none ||
        callKey == zc::none || dispatchIndex == zc::none || callee == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t calleeTypeSlot = 0;
    size_t checkedCallSlot = 0;
    size_t dispatchSlot = 0;
    ZC_IF_SOME(index, calleeTypeIndex) { calleeTypeSlot = index; }
    ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
    ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
    const auto& checkedCall = facts.calls().entries()[checkedCallSlot].value;
    const auto& invocation = checkedCall.invocation;
    const auto& selected = invocation.selected.variant();
    const auto& dispatch = dispatchRows[dispatchSlot];
    const auto& target = dispatch.fact.target.variant();
    const auto& transform = dispatch.fact.resultTransform.variant();
    bool dispatchOwnerMatches = false;
    ZC_IF_SOME(owner, dispatch.owner) { dispatchOwnerMatches = owner == definition.definition; }
    if (!selected.is<checker::checked::DirectCallable>() ||
        selected.get<checker::checked::DirectCallable>().callee != ZC_ASSERT_NONNULL(callee) ||
        invocation.calleeType != facts.nodeTypes().entries()[calleeTypeSlot].value ||
        invocation.successType != conditionType || invocation.resultType != conditionType ||
        invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
        invocation.receiverAdjustment != zc::none ||
        invocation.arguments.size() != arguments.size || invocation.substitutions != zc::none ||
        invocation.witnesses != zc::none || invocation.raises != zc::none ||
        !dispatchOwnerMatches || !target.is<checker::dispatch::DirectTarget>() ||
        target.get<checker::dispatch::DirectTarget>().callee != ZC_ASSERT_NONNULL(callee) ||
        !transform.is<checker::dispatch::IdentityResultTransform>() ||
        dispatch.fact.receiver != zc::none || dispatch.fact.arguments.size() != arguments.size ||
        dispatch.fact.successType != conditionType || dispatch.fact.resultType != conditionType ||
        dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
        dispatch.fact.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Build the call arguments: each is a scalar literal or a parameter
    // reference, matching the shape classification contract.
    zc::Vector<HirDirectCallArgument> callArguments;
    const auto argumentNodes = tree.list(arguments);
    for (size_t index = 0; index < argumentNodes.size(); ++index) {
      const auto argument = argumentNodes[index];
      auto argumentTypeIndex = facts.nodeTypes().indexOf(argument);
      auto argumentSpan = compactRange(tree.node(argument).range);
      const bool isLiteralArgument =
          tree.contains(argument) && isScalarLiteral(tree.node(argument).kind);
      const bool isParameterArgument =
          tree.contains(argument) && tree.node(argument).kind == ast::SyntaxKind::IdentExpr;
      if ((!isLiteralArgument && !isParameterArgument) || argumentTypeIndex == zc::none ||
          argumentSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t argumentTypeSlot = 0;
      ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
      const auto& checkedArgument = invocation.arguments[index];
      const auto& dispatchArgument = dispatch.fact.arguments[index];
      const auto argumentType = facts.nodeTypes().entries()[argumentTypeSlot].value;
      if (checkedArgument.sourceNode != argument || checkedArgument.sourceType != argumentType ||
          checkedArgument.parameterType != argumentType || checkedArgument.adjustment != zc::none ||
          dispatchArgument.sourceType != argumentType ||
          dispatchArgument.parameterType != argumentType ||
          dispatchArgument.adjustment != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      if (isLiteralArgument) {
        auto literalIndex = facts.literals().indexOf(argument);
        if (literalIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
        const auto& literal = facts.literals().entries()[literalSlot].value;
        if (literal.node != argument || literal.type != argumentType) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        zc::Maybe<identity::CallableParameterKey> noParameter;
        callArguments.add(HirDirectCallArgument{argumentType, literal.literal.clone(),
                                                zc::mv(noParameter), zc::none, zc::none, zc::none,
                                                ZC_ASSERT_NONNULL(argumentSpan)});
      } else {
        auto parameter = resolvedCallableParameter(bound.bindings(), argument);
        if (parameter == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        identity::CallableParameterId handle;
        ZC_IF_SOME(value, parameter) { handle = value; }
        auto authority = registries.callableParameter(handle);
        if (authority == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        zc::Maybe<identity::CallableParameterKey> parameterKey;
        ZC_IF_SOME(entry, authority) {
          bool matches = false;
          for (const auto& parameterCandidate : parameters) {
            if (parameterCandidate.key == entry.key() && parameterCandidate.type == argumentType) {
              matches = true;
            }
          }
          if (!matches) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          parameterKey = entry.key().clone();
        }
        zc::Maybe<checker::checked::CanonicalConstValue> noValue;
        callArguments.add(HirDirectCallArgument{argumentType, zc::mv(noValue), zc::mv(parameterKey),
                                                zc::none, zc::none, zc::none,
                                                ZC_ASSERT_NONNULL(argumentSpan)});
      }
    }
    pendingCondition.call = PendingCallCondition{
        HirDirectCallExpression{HirNodeId(), ZC_ASSERT_NONNULL(callee), invocation.calleeType,
                                conditionType, zc::mv(callArguments), zc::none, zc::none,
                                conditionSpan},
        conditionSpan, shape.condition};
  } else {
    auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
    if (conditionParameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    identity::CallableParameterId conditionHandle;
    ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
    auto conditionAuthority = registries.callableParameter(conditionHandle);
    if (conditionAuthority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    ZC_IF_SOME(entry, conditionAuthority) {
      pendingCondition.parameter = HirParameterReferenceExpression{
          HirNodeId(), entry.key().clone(), conditionType, HirValueCategory::Place, conditionSpan};
    }
  }
  // Build one conditional arm from its return-value node. A scalar-literal
  // arm carries the checked literal fact; a bare-identifier arm resolves to
  // a function parameter reference (no literal fact is required for it); a
  // binary arm resolves the checked call fact and lowers its two leaf
  // operands into a primitive binary operation. An enum-destructure arm
  // resolves the pattern binding to a positional field extraction off the
  // scrutinee parameter (payload at field index 1).
  bool armRejected = false;
  auto buildArm = [&](ast::NodeId armNode, identity::SemanticTypeId armType,
                      const ir::CompactSpan& armSpan,
                      zc::Maybe<ast::NodeId> patternBinding) -> zc::Maybe<PendingConditionalArm> {
    if (tree.node(armNode).kind == ast::SyntaxKind::IdentExpr) {
      // Enum destructure: the arm is a pattern binding, not a callable
      // parameter. Resolve the scrutinee parameter and synthesize a
      // positional field extraction (payload at aggregate index 1).
      if (shape.isMatchEnumDestructure && patternBinding != zc::none) {
        const auto armName = tree.node(armNode).payload.words[ast::kIdentExprNameWord];
        const auto bindingName = tree.node(ZC_ASSERT_NONNULL(patternBinding))
                                     .payload.words[ast::kIdentifierPatternNameWord];
        if (armName == bindingName) {
          auto scrutineeParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
          if (scrutineeParameter == zc::none) {
            armRejected = true;
            return zc::none;
          }
          identity::CallableParameterId scrutineeHandle;
          ZC_IF_SOME(value, scrutineeParameter) { scrutineeHandle = value; }
          auto scrutineeAuthority = registries.callableParameter(scrutineeHandle);
          if (scrutineeAuthority == zc::none) {
            armRejected = true;
            return zc::none;
          }
          zc::Maybe<PendingConditionalArm> built;
          ZC_IF_SOME(entry, scrutineeAuthority) {
            bool matches = false;
            for (const auto& parameterCandidate : parameters) {
              if (parameterCandidate.key == entry.key() &&
                  parameterCandidate.type == conditionType) {
                matches = true;
              }
            }
            if (!matches) {
              armRejected = true;
            } else {
              // Resolve the enum definition's DefId from the scrutinee's
              // nominal type for fact correlation.
              auto typeLookup = semanticTypes.get(conditionType);
              if (!typeLookup.is<type::SemanticTypeLookup>()) {
                armRejected = true;
              } else {
                const auto& typeData = typeLookup.get<type::SemanticTypeLookup>().data();
                if (!typeData.is<type::semantic::NominalTypeData>()) {
                  armRejected = true;
                } else {
                  const auto& nominal = typeData.get<type::semantic::NominalTypeData>();
                  auto projection = PendingConditionalArmParameterFieldProjection{
                      entry.key().clone(), conditionType, nominal.definition, armType, 1};
                  built = PendingConditionalArm{zc::none, zc::none, zc::none,
                                                armType,  armSpan,  zc::none,
                                                armNode,  zc::none, zc::mv(projection)};
                }
              }
            }
          }
          return built;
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
      // An arithmetic or comparison arm (`0 - x`, `a < b`): resolve the
      // checked call fact and lower the two leaf operands into a binary
      // arm. The operands are bare parameter references or scalar
      // literals; nested binaries keep their own future shape.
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
          auto parameter = resolvedCallableParameter(bound.bindings(), operandNode);
          if (parameter == zc::none) {
            armRejected = true;
            return zc::none;
          }
          identity::CallableParameterId leafHandle;
          ZC_IF_SOME(value, parameter) { leafHandle = value; }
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
    return PendingConditionalArm{
        literalFact.literal.clone(), zc::none, zc::none, armType, armSpan, zc::none, armNode};
  };
  zc::Maybe<ast::NodeId> thenPatternBinding;
  zc::Maybe<ast::NodeId> elsePatternBinding;
  if (shape.isMatchEnumDestructure && shape.matchDestructureBindings.size() >= 2) {
    thenPatternBinding = shape.matchDestructureBindings[0];
    elsePatternBinding = shape.matchDestructureBindings[1];
  }
  auto thenArm = buildArm(shape.thenReturnValue, thenType, thenSpan, thenPatternBinding);
  auto elseArm = buildArm(shape.elseReturnValue, elseType, elseSpan, elsePatternBinding);
  if (armRejected || thenArm == zc::none || elseArm == zc::none) {
    // A conditional arm that is neither a scalar literal, a bare parameter
    // reference, nor a one-level arithmetic/comparison binary is legal
    // source the lowering carrier does not implement yet. Drain it as a
    // per-definition capability rejection (ZOM4099) rather than an
    // internal invalid-fact incident.
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  }
  {
    auto conditionalReturn =
        PendingConditionalReturn{zc::mv(pendingCondition),
                                 zc::mv(ZC_ASSERT_NONNULL(thenArm)),
                                 zc::mv(ZC_ASSERT_NONNULL(elseArm)),
                                 valueSpanValue,
                                 shape.isMatchReturn,
                                 shape.matchHasDefaultArm,
                                 shape.isMatchEquality,
                                 shape.hasMatchGuard,
                                 shape.isMatchReturn ? shape.matchStatement : shape.condition};
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, callable.success, zc::mv(parameters),
        zc::mv(conditionalReceiver), zc::mv(visibilityValue), linkageValue,
        compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
        zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
        ConditionalReturn{zc::mv(conditionalReturn)}});
  }
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
