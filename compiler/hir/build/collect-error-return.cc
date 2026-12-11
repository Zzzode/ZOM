// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/hir/build/hir-build-context.h"

namespace zomlang::compiler::hir::detail {

HirFactCollection HirBuildContext::collectErrorReturn(const CallableSite& site) {
  using ast::NodeId;
  using ast::SyntaxKind;
  using checker::checked::ErrorOperatorKind;
  const auto& tree = bound.tree();
  const auto& definition = site.definition;
  const auto unsupported = [&]() -> HirFactCollection {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  };
  const auto invalid = [&]() -> HirFactCollection {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         site.ordinal + 2);
  };
  auto header = collectCallableHeader(site);
  if (header.is<HirBuildResult>()) return zc::mv(header).get<HirBuildResult>();
  auto function = zc::mv(header).get<PendingFunctionDeclaration>();

  const auto& block = tree.node(site.body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size != 1) return unsupported();
  auto ret = tree.list(statements)[0];
  if (tree.node(ret).kind == SyntaxKind::StatementListItem) {
    ret = NodeId(tree.node(ret).payload.words[ast::kStatementListItemItemWord]);
  }
  if (!tree.contains(ret) || tree.node(ret).kind != SyntaxKind::ReturnStmt) return unsupported();
  const NodeId value(tree.node(ret).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(value)) return unsupported();
  const auto operatorFact = facts.errorOperators().entryFor(value);
  if (operatorFact == zc::none) {
    if (!isScalarLiteral(tree.node(value).kind) &&
        resolvedCallableParameter(bound.bindings(), value) == zc::none) {
      return unsupported();
    }
    pendingFunctions.add(zc::mv(function));
    return CollectedHirFacts{};
  }

  if (tree.node(value).kind != SyntaxKind::PostfixExpression) return invalid();
  const NodeId source(tree.node(value).payload.words[ast::kPostfixExpressionOperandWord]);
  if (!tree.contains(source) || tree.node(source).kind != SyntaxKind::CallExpression) {
    return unsupported();
  }
  const auto call = facts.calls().entryFor(source);
  const auto dispatchKey = checkedNodeKey(tree, source);
  if (call == zc::none || dispatchKey == zc::none) return invalid();
  const auto dispatchIndex = findDispatchFact(ZC_ASSERT_NONNULL(dispatchKey));
  if (dispatchIndex == zc::none) return invalid();
  const auto& row = dispatchRows[ZC_ASSERT_NONNULL(dispatchIndex)];
  const auto& invocation = ZC_ASSERT_NONNULL(call).value.invocation;
  const auto& selected = invocation.selected.variant();
  const auto& target = row.fact.target.variant();
  const auto& operation = ZC_ASSERT_NONNULL(operatorFact).value;
  if (!selected.is<checker::checked::DirectCallable>() || invocation.substitutions != zc::none ||
      invocation.witnesses != zc::none || invocation.receiver != zc::none) {
    return unsupported();
  }
  const auto callee = selected.get<checker::checked::DirectCallable>().callee;
  const auto callSpan = compactRange(tree.node(source).range);
  const auto returnSpan = compactRange(tree.node(ret).range);
  if (!target.is<checker::dispatch::DirectTarget>() ||
      target.get<checker::dispatch::DirectTarget>().callee != callee ||
      row.owner != definition.definition || invocation.raises == zc::none ||
      row.fact.raises != invocation.raises || operation.residualType != invocation.raises ||
      invocation.successType != function.resultType ||
      operation.successType != function.resultType ||
      invocation.resultType != operation.operandType ||
      row.fact.successType != invocation.successType ||
      row.fact.resultType != invocation.resultType ||
      row.fact.arguments.size() != invocation.arguments.size() ||
      row.fact.substitutions != zc::none || row.fact.witnesses != zc::none ||
      !row.fact.resultTransform.variant().is<checker::dispatch::IdentityResultTransform>() ||
      callSpan == zc::none || returnSpan == zc::none ||
      !spanMatches(ZC_ASSERT_NONNULL(call).value.sourceSpan, ZC_ASSERT_NONNULL(callSpan)) ||
      !spanMatches(row.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
    return invalid();
  }

  zc::Vector<HirDirectCallArgument> arguments;
  arguments.reserve(invocation.arguments.size());
  for (size_t index = 0; index < invocation.arguments.size(); ++index) {
    const auto& argument = invocation.arguments[index];
    const auto& dispatch = row.fact.arguments[index];
    if (!tree.contains(argument.sourceNode)) return invalid();
    const auto anchor = checkedNodeKey(tree, argument.sourceNode);
    const auto span = compactRange(tree.node(argument.sourceNode).range);
    const auto type = facts.nodeTypes().entryFor(argument.sourceNode);
    if (anchor == zc::none || span == zc::none || type == zc::none ||
        !sameNodeKey(dispatch.sourceNode, ZC_ASSERT_NONNULL(anchor)) ||
        ZC_ASSERT_NONNULL(type).value != argument.sourceType ||
        dispatch.sourceType != argument.sourceType ||
        dispatch.parameterType != argument.parameterType) {
      return invalid();
    }
    if (argument.adjustment != zc::none || dispatch.adjustment != zc::none ||
        argument.sourceType != argument.parameterType) {
      return unsupported();
    }
    zc::Maybe<checker::checked::CanonicalConstValue> literal;
    zc::Maybe<identity::CallableParameterKey> parameter;
    ZC_IF_SOME(fact, facts.literals().entryFor(argument.sourceNode)) {
      if (fact.value.type != argument.sourceType) return invalid();
      literal = fact.value.literal.clone();
    }
    ZC_IF_SOME(id, resolvedCallableParameter(bound.bindings(), argument.sourceNode)) {
      ZC_IF_SOME(authority, registries.callableParameter(id)) {
        for (const auto& candidate : function.parameters) {
          if (candidate.key == authority.key() && candidate.type == argument.sourceType) {
            parameter = candidate.key.clone();
          }
        }
      }
    }
    if ((literal == zc::none) == (parameter == zc::none)) return unsupported();
    arguments.add(HirDirectCallArgument{argument.sourceType, zc::mv(literal), zc::mv(parameter),
                                        zc::none, zc::none, zc::none, ZC_ASSERT_NONNULL(span)});
  }
  const bool unwrap = operation.kind == ErrorOperatorKind::ForcedUnwrap;
  function.returnNode = ret;
  function.returnValueNode = source;
  function.returnSpan = ZC_ASSERT_NONNULL(returnSpan);
  function.shape = PendingErrorReturn{
      HirDirectCallExpression{HirNodeId(), callee, invocation.calleeType,
                              unwrap ? invocation.resultType : function.resultType,
                              zc::mv(arguments), zc::none, zc::none, ZC_ASSERT_NONNULL(callSpan)},
      unwrap};
  pendingFunctions.add(zc::mv(function));
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
