// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/hir/build/collect-expression-return-internal.h"

namespace zomlang::compiler::hir::detail {

SpecializedHirFactCollection HirBuildContext::collectExpressionReturn(const CallableSite& site) {
  if (site.shape.isConditional) return collectConditionalReturn(site);
  if (site.shape.returnsComparison) return collectPrimitiveBinaryReturn(site);
  if (site.shape.returnsUnary) return collectPrimitiveUnaryReturn(site);
  return InapplicableHirShape{};
}

zc::OneOf<HirBuildContext::ConditionalReturnState::ExpressionCallable, HirBuildResult>
HirBuildContext::ConditionalReturnState::collectCallable(
    HirBuildContext& context, const CallableSite& site,
    zc::Maybe<identity::SemanticTypeId> expectedResultType) {
  const auto& definition = site.definition;
  const auto ordinal = site.ordinal;
  const auto rootSlot = site.rootSlot;
  const bool isMethod = site.isMethod;
  const auto& tree = context.bound.tree();
  const auto& signature = ZC_ASSERT_NONNULL(site.signature);
  const auto& scope = signature.scope.variant();
  const auto memberScope = scope.tryGet<checker::signature::MemberSignatureScope>();
  const bool scopeMatches = isMethod
                                ? memberScope != zc::none
                                : scope.is<checker::signature::ModuleDefinitionSignatureScope>();
  if (!signature.payload.variant().is<checker::signature::CallableSignature>() || !scopeMatches) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, context.module,
                                         context.registries, ordinal + 2);
  }
  const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
  zc::Maybe<HirVisibility> functionVisibility;
  if (isMethod) {
    functionVisibility =
        memberVisibility(ZC_ASSERT_NONNULL(memberScope).visibility, context.module);
  } else {
    const auto& root = context.signatures.roots[rootSlot];
    functionVisibility = visibility(root.visibility);
  }
  auto functionLinkage = linkage(callable);
  const bool moduleMembershipValid =
      isMethod ? definitionBelongsToModule(definition, context.bound.definitions())
               : (context.signatures.roots[rootSlot].sourceModule == context.module &&
                  context.signatures.roots[rootSlot].canonicalDefinition == definition.definition);
  // Raises clauses and non-shared receivers fall outside this lowering.
  if (callable.raises != zc::none ||
      (isMethod && callable.receiver != zc::none &&
       ZC_ASSERT_NONNULL(callable.receiver).mode != checker::signature::ReceiverMode::Shared)) {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  }
  if (functionVisibility == zc::none || functionLinkage == zc::none ||
      signature.definitionKind !=
          (isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function) ||
      !moduleMembershipValid || (!isMethod && callable.receiver != zc::none) ||
      (isMethod && callable.receiver == zc::none) ||
      (expectedResultType != zc::none &&
       ZC_ASSERT_NONNULL(expectedResultType) != callable.success) ||
      !(signature.declarationSpan == definition.source)) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, context.module,
                                         context.registries, ordinal + 2);
  }
  const ast::NodeId parameterListNode(
      tree.node(definition.node)
          .payload.words[isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord]);
  if (!tree.contains(parameterListNode) ||
      tree.node(parameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, context.module,
                                         context.registries, ordinal + 2);
  }
  const auto& parameterList = tree.node(parameterListNode);
  const ast::NodeList parameterNodes{
      parameterList.payload.words[ast::kFunctionParameterListParamsFirstWord],
      parameterList.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  // A method's AST parameter list leads with the implicit `this`
  // receiver, which is carried separately and never enters `parameters`.
  if (!tree.contains(parameterNodes) || parameterNodes.size < callable.parameters.size()) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, context.module,
                                         context.registries, ordinal + 2);
  }
  const size_t receiverCount = parameterNodes.size - callable.parameters.size();
  if ((!isMethod && receiverCount != 0) || (isMethod && receiverCount > 1)) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, context.module,
                                         context.registries, ordinal + 2);
  }
  zc::Vector<HirParameter> parameters(callable.parameters.size());
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    const auto parameterNode = tree.list(parameterNodes)[receiverCount + index];
    const auto& parameter = callable.parameters[index];
    if (!tree.contains(parameterNode) ||
        tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl ||
        parameter.hasDefault || !typeExists(parameter.type, context.checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, context.module,
                                           context.registries, ordinal + 2);
    }
    auto parameterSpan = context.compactRange(tree.node(parameterNode).range);
    if (parameterSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, context.module,
                                           context.registries, ordinal + 2);
    }
    ZC_IF_SOME(span, parameterSpan) {
      parameters.add(HirParameter{parameter.parameter.clone(), parameter.type, span});
    }
  }
  zc::Maybe<HirParameter> methodReceiver;
  if (isMethod) {
    const auto owner = ZC_ASSERT_NONNULL(memberScope).owner;
    if (owner == definition.definition) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, context.module,
                                           context.registries, ordinal + 2);
    }
    auto selfType = parametricSelfType(owner, context.semanticTypes, context.localSignatures);
    if (selfType == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, context.module,
                                           context.registries, ordinal + 2);
    }
    methodReceiver = buildMethodReceiverParameter(
        definition, ZC_ASSERT_NONNULL(selfType), ZC_ASSERT_NONNULL(callable.receiver),
        context.bound, context.sourceFiles, context.registries, context.semanticTypes);
    if (methodReceiver == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, context.module,
                                           context.registries, ordinal + 2);
    }
  }
  if (!typeExists(callable.success, context.checkedTypes) ||
      (methodReceiver != zc::none &&
       !typeExists(ZC_ASSERT_NONNULL(methodReceiver).type, context.checkedTypes))) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, context.module,
                                         context.registries, ordinal + 2);
  }
  if (isExistentialSemanticType(context.checkedTypes, callable.success)) {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  }
  return ExpressionCallable{callable, zc::mv(parameters), zc::mv(methodReceiver),
                            zc::mv(ZC_ASSERT_NONNULL(functionVisibility)),
                            ZC_ASSERT_NONNULL(functionLinkage)};
}

}  // namespace zomlang::compiler::hir::detail
