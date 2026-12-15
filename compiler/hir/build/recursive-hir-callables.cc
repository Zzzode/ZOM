// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"

namespace zomlang::compiler::hir::detail {

HirNodeId HirBuildContext::RecursiveBodyBuilder::functionAddress(ast::NodeId source,
                                                                 identity::SemanticTypeId type) {
  const auto resolved = resolvedDefinition(bindingsMetadata, source);
  const auto functionType = hirType<type::semantic::FunctionTypeData>(context.checkedTypes, type);
  if (resolved == zc::none || functionType == zc::none) return {};
  const auto definition = ZC_ASSERT_NONNULL(resolved);
  if (!hasDefinitionKind(definition, identity::DefinitionKind::Function)) return {};
  const auto signature = context.lookupSignature(definition);
  if (signature == zc::none) return {};
  const auto& record = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!record.is<checker::signature::CallableSignature>() ||
      !functionValueMatches(ZC_ASSERT_NONNULL(functionType),
                            record.get<checker::signature::CallableSignature>())) {
    return {};
  }
  const auto node = output.allocNode(source);
  output.add(HirFunctionAddressExpression{node, definition, type, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::functionValueCall(
    ast::NodeId source, const checker::checked::CheckedCallEnvelope& invocation,
    const checker::dispatch::DispatchFact& plan) {
  if (invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
      invocation.receiverAdjustment != zc::none || invocation.substitutions != zc::none ||
      invocation.witnesses != zc::none || plan.receiver != zc::none ||
      !supportsFunctionValueResult(context.checkedTypes, invocation.resultType)) {
    return {};
  }
  const auto callee = child(source, ast::kCallExpressionCalleeWord);
  if (nodeType(callee) != invocation.calleeType ||
      !supportsValueType(invocation.calleeType, callee)) {
    return {};
  }
  // A raising function value must agree with the checked call contract.
  ZC_IF_SOME(functionType, hirType<type::semantic::FunctionTypeData>(context.checkedTypes,
                                                                     invocation.calleeType)) {
    if (functionType.raises != invocation.raises ||
        functionType.success != invocation.successType ||
        functionType.parameters.size() != invocation.arguments.size()) {
      return {};
    }
  } else {
    return {};
  }
  const auto node = output.allocNode(source);
  const auto function = expression(callee);
  zc::Vector<HirDirectCallArgument> arguments(invocation.arguments.size());
  if (!function.isValid() || !appendArguments(invocation, plan, arguments)) return {};
  output.add(HirFunctionValueCallExpression{node, function, invocation.calleeType,
                                            invocation.resultType, zc::mv(arguments),
                                            span(source)});
  return node;
}

}  // namespace zomlang::compiler::hir::detail
