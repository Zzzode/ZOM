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

SpecializedHirFactCollection HirBuildContext::collectChainedMatchReturn(
    const CallableSite& site, ConditionalReturnState& state) {
  const auto& definition = site.definition;
  const auto& shape = site.shape;
  const auto rejectChainedMatch = [&](ir::IrFailureKind kind) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction, kind, module,
                                         registries, site.ordinal + 2);
  };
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
  auto& thenType = state.thenType;
  auto& elseType = state.elseType;
  auto& conditionSpan = state.conditionSpan;

  // Chained integer match: N literal arms plus one default arm. Build N
  // synthetic equality conditions (scrutinee == literal_i) and N+1
  // arms, then create a PendingChainedConditionalReturn for the
  // lowering pass to materialize as a nested conditional chain.
  auto scrutineeTypeIndex = facts.nodeTypes().indexOf(shape.condition);
  if (scrutineeTypeIndex == zc::none) {
    return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact);
  }
  size_t scrutineeTypeSlot = 0;
  ZC_IF_SOME(index, scrutineeTypeIndex) { scrutineeTypeSlot = index; }
  const auto operandType = facts.nodeTypes().entries()[scrutineeTypeSlot].value;
  auto boolCanonical = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
  if (!boolCanonical.is<type::semantic::CanonicalTypeData>()) {
    return rejectChainedMatch(ir::IrFailureKind::InvalidFact);
  }
  auto boolInterned =
      semanticTypes.intern(zc::mv(boolCanonical).get<type::semantic::CanonicalTypeData>());
  if (!boolInterned.is<type::SemanticTypeInterned>()) {
    return rejectChainedMatch(ir::IrFailureKind::InvalidFact);
  }
  const auto boolType = boolInterned.get<type::SemanticTypeInterned>().id;
  auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
  if (conditionParameter == zc::none) { return rejectChainedMatch(ir::IrFailureKind::InvalidFact); }
  identity::CallableParameterId conditionHandle;
  ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
  auto conditionAuthority = registries.callableParameter(conditionHandle);
  if (conditionAuthority == zc::none) {
    return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact);
  }
  zc::Maybe<identity::CallableParameterKey> parameterKey;
  bool parameterMatches = false;
  ZC_IF_SOME(entry, conditionAuthority) {
    for (const auto& candidate : parameters) {
      if (candidate.key == entry.key() && candidate.type == operandType) {
        parameterMatches = true;
        parameterKey = entry.key().clone();
        break;
      }
    }
  }
  if (!parameterMatches) { return rejectChainedMatch(ir::IrFailureKind::InvalidFact); }
  // A destructure arm's value is the pattern binding, not a literal: the
  // lowered arm is a positional payload extraction off the scrutinee
  // parameter (payload at aggregate index 1), the same arm the two-arm
  // destructure carrier builds.
  zc::Maybe<identity::DefId> destructureEnum;
  if (shape.isMatchEnumDestructure) {
    if (shape.matchDestructureBindings.size() != shape.matchChainedLiterals.size() + 1) {
      return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact);
    }
    auto typeLookup = semanticTypes.get(operandType);
    if (!typeLookup.is<type::SemanticTypeLookup>() ||
        !typeLookup.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>()) {
      return rejectChainedMatch(ir::IrFailureKind::InvalidFact);
    }
    destructureEnum = typeLookup.get<type::SemanticTypeLookup>()
                          .data()
                          .get<type::semantic::NominalTypeData>()
                          .definition;
  }
  auto chainedArm = [&](ast::NodeId valueNode, size_t bindingIndex,
                        identity::SemanticTypeId resultType,
                        const ir::CompactSpan& armSpan) -> zc::Maybe<PendingConditionalArm> {
    if (destructureEnum != zc::none) {
      if (bindingIndex >= shape.matchDestructureBindings.size()) { return zc::none; }
      // The arm returns its own pattern binding; anything else is a
      // shape the carrier does not claim.
      const auto bindingNode = shape.matchDestructureBindings[bindingIndex];
      if (!tree.contains(valueNode) || !tree.contains(bindingNode) ||
          tree.node(valueNode).kind != ast::SyntaxKind::IdentExpr ||
          tree.node(bindingNode).kind != ast::SyntaxKind::IdentifierPattern ||
          tree.node(valueNode).payload.words[ast::kIdentExprNameWord] !=
              tree.node(bindingNode).payload.words[ast::kIdentifierPatternNameWord]) {
        return zc::none;
      }
      auto projection = PendingConditionalArmParameterFieldProjection{
          ZC_ASSERT_NONNULL(parameterKey).clone(), operandType, ZC_ASSERT_NONNULL(destructureEnum),
          resultType, 1};
      return PendingConditionalArm{zc::none, zc::none,  zc::none, resultType,        armSpan,
                                   zc::none, valueNode, zc::none, zc::mv(projection)};
    }
    auto literalIndex = facts.literals().indexOf(valueNode);
    if (literalIndex == zc::none) { return zc::none; }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    return PendingConditionalArm{
        literalFact.literal.clone(), zc::none, zc::none, resultType, armSpan, zc::none, valueNode};
  };
  zc::Vector<PendingChainedConditionalReturn::Entry> entries;
  for (size_t armIndex = 0; armIndex < shape.matchChainedLiterals.size(); ++armIndex) {
    const auto literalNode = shape.matchChainedLiterals[armIndex];
    const auto thenValueNode = shape.matchChainedThenValues[armIndex];
    auto literalIndex = facts.literals().indexOf(literalNode);
    auto literalSpan = compactRange(tree.node(literalNode).range);
    if (literalIndex == zc::none || literalSpan == zc::none) {
      return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact);
    }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    auto leftReference =
        HirParameterReferenceExpression{HirNodeId(), ZC_ASSERT_NONNULL(parameterKey).clone(),
                                        operandType, HirValueCategory::Place, conditionSpan};
    auto leftOperand =
        PendingConditionalArm{zc::none, zc::mv(leftReference), zc::none, operandType, conditionSpan,
                              zc::none, shape.condition};
    auto rightOperand =
        PendingConditionalArm{literalFact.literal.clone(),    zc::none, zc::none,   operandType,
                              ZC_ASSERT_NONNULL(literalSpan), zc::none, literalNode};
    auto equalityCondition = PendingEqualityCondition{zc::mv(leftOperand),
                                                      zc::mv(rightOperand),
                                                      operandType,
                                                      boolType,
                                                      checker::PrimitiveOperation::Eq,
                                                      conditionSpan,
                                                      false};
    auto thenSpan = compactRange(tree.node(thenValueNode).range);
    if (thenSpan == zc::none) { return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact); }
    auto thenArm = chainedArm(thenValueNode, armIndex, thenType, ZC_ASSERT_NONNULL(thenSpan));
    if (thenArm == zc::none) { return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact); }
    entries.add(PendingChainedConditionalReturn::Entry{zc::mv(equalityCondition),
                                                       zc::mv(ZC_ASSERT_NONNULL(thenArm))});
  }
  auto elseSpan = compactRange(tree.node(shape.matchChainedElseValue).range);
  if (elseSpan == zc::none) { return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact); }
  auto elseArm = chainedArm(shape.matchChainedElseValue, shape.matchChainedLiterals.size(),
                            elseType, ZC_ASSERT_NONNULL(elseSpan));
  if (elseArm == zc::none) { return rejectChainedMatch(ir::IrFailureKind::MissingRequiredFact); }
  auto chainedReturn = PendingChainedConditionalReturn{
      zc::mv(entries), zc::mv(ZC_ASSERT_NONNULL(elseArm)), valueSpanValue, shape.matchStatement};
  pendingFunctions.add(PendingFunctionDeclaration{
      definition.definition, definition.node, callable.success, zc::mv(parameters),
      zc::mv(conditionalReceiver), zc::mv(visibilityValue), linkageValue,
      compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
      zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
      ChainedConditionalReturn{zc::mv(chainedReturn)}});
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
