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

zc::OneOf<PendingFunctionShape, HirBuildResult>
HirBuildContext::CallableBodyCollector::collectConditionalLocalWrite() {
  const identity::SemanticTypeId targetType = ZC_ASSERT_NONNULL(local).type;
  struct DiamondArm {
    HirLocalWriteStatement write;
    PendingLocalWriteValue value;
  };
  bool diamondSkip = false;
  bool diamondReject = false;
  // Resolve one arm assignment to an Initialize write plus a literal or
  // parameter copy value. diamondSkip means the leaf is valid source the
  // lowering does not emit yet (fall through to ZOM4099); diamondReject
  // means a required checker fact was missing (internal invalid fact).
  auto resolveDiamondArm = [&](ast::NodeId assignmentNode) -> zc::Maybe<DiamondArm> {
    const auto& assignment = tree.node(assignmentNode);
    const ast::NodeId rhsNode(assignment.payload.words[ast::kAssignmentExprRhsWord]);
    auto assignmentSpan = context.compactRange(assignment.range);
    auto valueSpan = context.compactRange(tree.node(rhsNode).range);
    if (assignmentSpan == zc::none || valueSpan == zc::none) {
      diamondReject = true;
      return zc::none;
    }
    PendingLocalWriteValue writeValue;
    if (isScalarLiteral(tree.node(rhsNode).kind)) {
      auto literalIndex = context.facts.literals().indexOf(rhsNode);
      if (literalIndex == zc::none) {
        diamondReject = true;
        return zc::none;
      }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& sourceLiteral = context.facts.literals().entries()[literalSlot].value;
      if (sourceLiteral.type != targetType ||
          !context.spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(valueSpan))) {
        diamondReject = true;
        return zc::none;
      }
      writeValue.literal = sourceLiteral.literal.clone();
    } else if (tree.node(rhsNode).kind == ast::SyntaxKind::IdentExpr) {
      auto parameter = resolvedCallableParameter(context.bound.bindings(), rhsNode);
      if (parameter == zc::none) {
        // An identifier that is not a parameter is the target local or
        // an earlier local this transaction does not lower.
        diamondSkip = true;
        return zc::none;
      }
      identity::CallableParameterId handle;
      ZC_IF_SOME(value, parameter) { handle = value; }
      auto authority = context.registries.callableParameter(handle);
      if (authority == zc::none) {
        diamondReject = true;
        return zc::none;
      }
      bool parameterMatches = false;
      ZC_IF_SOME(entry, authority) {
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key() && candidate.type == targetType) {
            parameterMatches = true;
          }
        }
        if (parameterMatches) {
          writeValue.parameter = HirParameterReferenceExpression{
              HirNodeId(), entry.key().clone(), targetType, HirValueCategory::Place,
              ZC_ASSERT_NONNULL(valueSpan)};
        }
      }
      if (!parameterMatches) {
        diamondReject = true;
        return zc::none;
      }
    } else {
      diamondSkip = true;
      return zc::none;
    }
    // A binding that already has an initializer is overwritten on each
    // path; the late-init form performs the first write on each path.
    const auto writeKind = shape.conditionalLocalWriteOverwrites ? HirLocalWriteKind::Overwrite
                                                                 : HirLocalWriteKind::Initialize;
    DiamondArm arm{HirLocalWriteStatement{HirNodeId(), hirLocalId(1), zc::none, targetType,
                                          HirNodeId(), writeKind, ZC_ASSERT_NONNULL(assignmentSpan),
                                          ZC_ASSERT_NONNULL(valueSpan)},
                   zc::mv(writeValue)};
    return arm;
  };
  auto resolveIfPresent = [&](bool present, ast::NodeId assignmentNode) -> zc::Maybe<DiamondArm> {
    if (!present) return zc::none;
    return resolveDiamondArm(assignmentNode);
  };
  auto thenArm = resolveIfPresent(!shape.thenArmMissing, shape.thenAssignment);
  auto elseArm = resolveIfPresent(!shape.elseArmMissing, shape.elseAssignment);
  const bool thenPresent = !shape.thenArmMissing;
  const bool elsePresent = !shape.elseArmMissing;
  zc::Maybe<HirParameterReferenceExpression> conditionParameter;
  zc::Maybe<PendingEqualityCondition> conditionComparison;
  zc::Maybe<ir::CompactSpan> conditionalSpan;
  if (!diamondSkip && !diamondReject) {
    const ast::NodeId condNode = shape.conditionalCondition;
    auto condSpan = context.compactRange(tree.node(shape.conditionalStatement).range);
    if (condSpan == zc::none) {
      diamondReject = true;
    } else {
      conditionalSpan = ZC_ASSERT_NONNULL(condSpan);
    }
    if (!diamondReject && tree.node(condNode).kind == ast::SyntaxKind::IdentExpr) {
      auto parameter = resolvedCallableParameter(context.bound.bindings(), condNode);
      auto condTypeIndex = context.facts.nodeTypes().indexOf(condNode);
      if (parameter == zc::none || condTypeIndex == zc::none) {
        diamondSkip = true;
      } else {
        identity::CallableParameterId handle;
        ZC_IF_SOME(value, parameter) { handle = value; }
        auto authority = context.registries.callableParameter(handle);
        size_t condTypeSlot = 0;
        ZC_IF_SOME(index, condTypeIndex) { condTypeSlot = index; }
        const auto condType = context.facts.nodeTypes().entries()[condTypeSlot].value;
        bool parameterMatches = false;
        ZC_IF_SOME(entry, authority) {
          for (const auto& candidate : parameters) {
            if (candidate.key == entry.key() && candidate.type == condType) {
              parameterMatches = true;
            }
          }
          if (parameterMatches && isBoolSemanticType(context.checkedTypes, condType)) {
            auto conditionReferenceSpan = context.compactRange(tree.node(condNode).range);
            if (conditionReferenceSpan == zc::none) {
              diamondReject = true;
            } else {
              conditionParameter = HirParameterReferenceExpression{
                  HirNodeId(), entry.key().clone(), condType, HirValueCategory::Place,
                  ZC_ASSERT_NONNULL(conditionReferenceSpan)};
            }
          }
        }
        if (conditionParameter == zc::none) diamondSkip = true;
      }
    } else if (!diamondReject && tree.node(condNode).kind == ast::SyntaxKind::BinaryExpr) {
      const auto& condBinary = tree.node(condNode);
      const ast::NodeId condLhs(condBinary.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId condRhs(condBinary.payload.words[ast::kBinaryExprRhsWord]);
      auto condResultTypeIndex = context.facts.nodeTypes().indexOf(condNode);
      auto condCallIndex = context.facts.calls().indexOf(condNode);
      auto condLhsTypeIndex = context.facts.nodeTypes().indexOf(condLhs);
      auto condRhsTypeIndex = context.facts.nodeTypes().indexOf(condRhs);
      if (condResultTypeIndex == zc::none || condCallIndex == zc::none ||
          condLhsTypeIndex == zc::none || condRhsTypeIndex == zc::none || !tree.contains(condLhs) ||
          !tree.contains(condRhs)) {
        diamondReject = true;
      } else {
        size_t resultSlot = 0;
        size_t callSlot = 0;
        size_t lhsTypeSlot = 0;
        size_t rhsTypeSlot = 0;
        ZC_IF_SOME(index, condResultTypeIndex) { resultSlot = index; }
        ZC_IF_SOME(index, condCallIndex) { callSlot = index; }
        ZC_IF_SOME(index, condLhsTypeIndex) { lhsTypeSlot = index; }
        ZC_IF_SOME(index, condRhsTypeIndex) { rhsTypeSlot = index; }
        const auto resultType = context.facts.nodeTypes().entries()[resultSlot].value;
        const auto lhsType = context.facts.nodeTypes().entries()[lhsTypeSlot].value;
        const auto rhsType = context.facts.nodeTypes().entries()[rhsTypeSlot].value;
        const auto& selected =
            context.facts.calls().entries()[callSlot].value.invocation.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>()) {
          diamondReject = true;
        } else {
          const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
          // Resolve one comparison leaf: literal or parameter only.
          auto resolveCondLeaf =
              [&](ast::NodeId leafNode,
                  identity::SemanticTypeId leafType) -> zc::Maybe<PendingConditionalArm> {
            auto leafSpan = context.compactRange(tree.node(leafNode).range);
            if (leafSpan == zc::none) {
              diamondReject = true;
              return zc::none;
            }
            if (isScalarLiteral(tree.node(leafNode).kind)) {
              auto leafLiteralIndex = context.facts.literals().indexOf(leafNode);
              if (leafLiteralIndex == zc::none) {
                diamondReject = true;
                return zc::none;
              }
              size_t leafSlot = 0;
              ZC_IF_SOME(index, leafLiteralIndex) { leafSlot = index; }
              const auto& leafLiteral = context.facts.literals().entries()[leafSlot].value;
              if (leafLiteral.type != leafType) {
                diamondReject = true;
                return zc::none;
              }
              return PendingConditionalArm{
                  leafLiteral.literal.clone(), zc::none, zc::none, leafType,
                  ZC_ASSERT_NONNULL(leafSpan), zc::none, leafNode};
            }
            if (tree.node(leafNode).kind == ast::SyntaxKind::IdentExpr) {
              auto parameter = resolvedCallableParameter(context.bound.bindings(), leafNode);
              if (parameter == zc::none) {
                // A condition leaf may also read the diamond's own
                // target local (`if (s < 20) { s = 41; }`), which is
                // already live on every path that reaches the test.
                auto targetLocal = resolvedOwnerLocal(context.bound.bindings(), leafNode);
                if (targetLocal == zc::none) {
                  diamondSkip = true;
                  return zc::none;
                }
                if (ZC_ASSERT_NONNULL(targetLocal) !=
                    resolvedOwnerLocal(context.bound.bindings(), shape.value)) {
                  diamondSkip = true;
                  return zc::none;
                }
                // Reading the target in the condition is only sound when
                // the binding already holds a value. In the late-init
                // form this test reads an unassigned slot, which the
                // definite-assignment rail owns; this transaction does
                // not emit it, so it declines rather than building a
                // reference to a dead local.
                if (!shape.conditionalLocalWriteOverwrites) {
                  diamondSkip = true;
                  return zc::none;
                }
                return PendingConditionalArm{
                    zc::none,
                    zc::none,
                    HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), leafType,
                                                HirValueCategory::Place,
                                                ZC_ASSERT_NONNULL(leafSpan)},
                    leafType,
                    ZC_ASSERT_NONNULL(leafSpan),
                    zc::none,
                    leafNode};
              }
              identity::CallableParameterId leafHandle;
              ZC_IF_SOME(value, parameter) { leafHandle = value; }
              auto leafAuthority = context.registries.callableParameter(leafHandle);
              zc::Maybe<PendingConditionalArm> leafArm;
              ZC_IF_SOME(entry, leafAuthority) {
                bool leafMatches = false;
                for (const auto& candidate : parameters) {
                  if (candidate.key == entry.key() && candidate.type == leafType) {
                    leafMatches = true;
                  }
                }
                if (leafMatches) {
                  auto reference = HirParameterReferenceExpression{
                      HirNodeId(), entry.key().clone(), leafType, HirValueCategory::Place,
                      ZC_ASSERT_NONNULL(leafSpan)};
                  leafArm = PendingConditionalArm{zc::none, zc::mv(reference),           zc::none,
                                                  leafType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                                                  leafNode};
                }
              }
              if (leafArm == zc::none) diamondReject = true;
              return leafArm;
            }
            diamondSkip = true;
            return zc::none;
          };
          auto leftLeaf = resolveCondLeaf(condLhs, lhsType);
          auto rightLeaf = resolveCondLeaf(condRhs, rhsType);
          if (!diamondSkip && !diamondReject && leftLeaf != zc::none && rightLeaf != zc::none &&
              isScalarComparisonOperation(operation) &&
              isBoolSemanticType(context.checkedTypes, resultType) && lhsType == rhsType) {
            auto comparisonSpan = context.compactRange(tree.node(condNode).range);
            if (comparisonSpan == zc::none) {
              diamondReject = true;
            } else {
              conditionComparison = PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(leftLeaf)),
                                                             zc::mv(ZC_ASSERT_NONNULL(rightLeaf)),
                                                             lhsType,
                                                             resultType,
                                                             operation,
                                                             ZC_ASSERT_NONNULL(comparisonSpan),
                                                             false,
                                                             condNode};
            }
          } else if (!diamondReject) {
            diamondSkip = true;
          }
        }
      }
    } else if (!diamondReject) {
      diamondSkip = true;
    }
  }
  if (diamondReject) { return invalidFact(); }
  if (!diamondSkip && (thenArm != zc::none || elseArm != zc::none) &&
      (thenPresent == (thenArm != zc::none)) && (elsePresent == (elseArm != zc::none)) &&
      ((conditionParameter != zc::none) != (conditionComparison != zc::none)) &&
      conditionalSpan != zc::none) {
    return PendingFunctionShape(ConditionalLocalWriteReturn{
        zc::mv(ZC_ASSERT_NONNULL(local)),
        thenPresent ? zc::Maybe<HirLocalWriteStatement>(zc::mv(ZC_ASSERT_NONNULL(thenArm).write))
                    : zc::none,
        elsePresent ? zc::Maybe<HirLocalWriteStatement>(zc::mv(ZC_ASSERT_NONNULL(elseArm).write))
                    : zc::none,
        thenPresent ? zc::Maybe<PendingLocalWriteValue>(zc::mv(ZC_ASSERT_NONNULL(thenArm).value))
                    : zc::none,
        elsePresent ? zc::Maybe<PendingLocalWriteValue>(zc::mv(ZC_ASSERT_NONNULL(elseArm).value))
                    : zc::none,
        zc::mv(ZC_ASSERT_NONNULL(localReference)), zc::mv(conditionParameter),
        zc::mv(conditionComparison), thenPresent, elsePresent,
        shape.conditionalLocalWriteOverwrites ? zc::mv(literal)
                                              : zc::Maybe<checker::checked::CanonicalConstValue>{},
        shape.thenAssignment, shape.elseAssignment, shape.thenValue, shape.elseValue,
        shape.conditionalStatement, zc::mv(ZC_ASSERT_NONNULL(conditionalSpan))});
  }
  // The recognizer claims this diamond but the lowering above did not
  // produce a carrier. The verifier re-derives the diamond from syntax,
  // so a generic fallthrough is an internal error, not a drain.

  const auto span = context.compactRange(tree.node(shape.conditionalStatement).range);
  return rejectHirCapability<HirModuleCandidate>(
      definition.definition, context.registries, ir::IrFailureKind::UnsupportedSourceConstruct,
      span != zc::none ? context.sourceFiles.expand(ZC_ASSERT_NONNULL(span))
                       : definition.source.clone());
}

}  // namespace zomlang::compiler::hir::detail
