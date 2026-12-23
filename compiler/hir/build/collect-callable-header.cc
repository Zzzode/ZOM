// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/type/error-union-type.h"

namespace zomlang::compiler::hir::detail {

zc::OneOf<PendingFunctionDeclaration, HirBuildResult> HirBuildContext::collectCallableHeader(
    const CallableSite& site) {
  using Result = zc::OneOf<PendingFunctionDeclaration, HirBuildResult>;
  const auto& definition = site.definition;
  const auto& tree = bound.tree();
  const auto invalid = [&]() -> Result {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         site.ordinal + 2);
  };
  const auto unsupported = [&]() -> Result {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  };
  if (!tree.contains(site.body) || tree.node(site.body).kind != ast::SyntaxKind::BlockStmt ||
      (!site.isMethod &&
       static_cast<ast::FunctionBodyForm>(
           tree.node(definition.node).payload.words[ast::kFunctionDeclBodyFormWord]) !=
           ast::FunctionBodyForm::Block)) {
    return unsupported();
  }

  const auto& signature = ZC_ASSERT_NONNULL(site.signature);
  const auto expectedKind =
      site.isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function;
  if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
      signature.definitionKind != expectedKind || signature.declarationSpan != definition.source) {
    return invalid();
  }
  const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
  const auto& scope = signature.scope.variant();
  zc::Maybe<HirVisibility> visibilityValue;
  zc::Maybe<HirParameter> receiver;
  if (site.isMethod) {
    if (!definitionBelongsToModule(definition, bound.definitions())) return invalid();
    if (callable.receiver == zc::none) return unsupported();
    zc::Maybe<identity::SemanticTypeId> self;
    if (scope.is<checker::signature::MemberSignatureScope>()) {
      const auto& member = scope.get<checker::signature::MemberSignatureScope>();
      self = parametricSelfType(member.owner, semanticTypes, localSignatures);
      visibilityValue = memberVisibility(member.visibility, module);
    } else if (scope.is<checker::signature::EnclosedSignatureScope>()) {
      const auto owner = scope.get<checker::signature::EnclosedSignatureScope>().owner;
      self = parametricSelfType(owner, semanticTypes, localSignatures);
      visibilityValue = HirVisibility::external();
    } else if (scope.is<checker::signature::ModuleDefinitionSignatureScope>()) {
      ZC_IF_SOME(impl, implMethodSelf(definition, registries, signatureFacts.implHeads())) {
        self = impl.type;
        visibilityValue = HirVisibility::external();
      }
    }
    if (self == zc::none) return invalid();
    receiver = buildMethodReceiverParameter(definition, ZC_ASSERT_NONNULL(self),
                                            ZC_ASSERT_NONNULL(callable.receiver), bound,
                                            sourceFiles, registries, semanticTypes);
    if (receiver == zc::none || !typeExists(ZC_ASSERT_NONNULL(receiver).type, checkedTypes)) {
      return invalid();
    }
  } else {
    if (!scope.is<checker::signature::ModuleDefinitionSignatureScope>() ||
        callable.receiver != zc::none) {
      return invalid();
    }
    const auto& root = signatures.roots[site.rootSlot];
    if (root.sourceModule != module || root.canonicalDefinition != definition.definition) {
      return invalid();
    }
    visibilityValue = visibility(root.visibility);
  }
  const auto linkageValue = linkage(callable);
  const auto bodySpan = compactRange(tree.node(site.body).range);
  if (visibilityValue == zc::none || linkageValue == zc::none || bodySpan == zc::none ||
      !typeExists(callable.success, checkedTypes)) {
    return invalid();
  }
  // A structural union is never an ordinary parameter or success carrier.
  // Only the canonical error-union carrier of a raising callable is a union.
  if (isUnionSemanticType(checkedTypes, callable.success)) return unsupported();
  for (const auto& parameter : callable.parameters) {
    if (isUnionSemanticType(checkedTypes, parameter.type)) return unsupported();
  }
  // Optional object fields have no verified native carrier; fail closed
  // instead of silently dropping their cleanup at lowering.
  if (containsOptionalObjectSemanticType(checkedTypes, callable.success)) return unsupported();
  for (const auto& parameter : callable.parameters) {
    if (containsOptionalObjectSemanticType(checkedTypes, parameter.type)) return unsupported();
  }
  // A raising callable's HIR/MIR return carrier is the canonical error union
  // `success | raises`. Both contract components are retained so lowering can
  // assign canonical tags without re-reading checker state.
  identity::SemanticTypeId carrier = callable.success;
  zc::Maybe<identity::SemanticTypeId> successType;
  zc::Maybe<identity::SemanticTypeId> raisesType;
  if (callable.raises != zc::none) {
    const auto raises = ZC_ASSERT_NONNULL(callable.raises);
    if (!typeExists(raises, checkedTypes)) return invalid();
    const auto unionType =
        type::semantic::canonicalErrorUnionType(semanticTypes, callable.success, raises);
    if (unionType == zc::none || !typeExists(ZC_ASSERT_NONNULL(unionType), semanticTypes)) {
      return invalid();
    }
    carrier = ZC_ASSERT_NONNULL(unionType);
    successType = callable.success;
    raisesType = raises;
  }

  const auto paramsWord =
      site.isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord;
  const ast::NodeId parameterListId(tree.node(definition.node).payload.words[paramsWord]);
  if (!tree.contains(parameterListId) ||
      tree.node(parameterListId).kind != ast::SyntaxKind::FunctionParameterList) {
    return invalid();
  }
  const auto& list = tree.node(parameterListId);
  const ast::NodeList parameterNodes{list.payload.words[ast::kFunctionParameterListParamsFirstWord],
                                     list.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  if (!tree.contains(parameterNodes) || parameterNodes.size < callable.parameters.size()) {
    return invalid();
  }
  const size_t receiverCount = parameterNodes.size - callable.parameters.size();
  if (receiverCount > (site.isMethod ? 1U : 0U)) return invalid();
  zc::Vector<HirParameter> parameters;
  parameters.reserve(callable.parameters.size());
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    const auto node = tree.list(parameterNodes)[receiverCount + index];
    const auto& parameter = callable.parameters[index];
    if (parameter.hasDefault) return unsupported();
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::FunctionParameterDecl ||
        !typeExists(parameter.type, checkedTypes)) {
      return invalid();
    }
    const auto span = compactRange(tree.node(node).range);
    if (span == zc::none) return invalid();
    parameters.add(
        HirParameter{parameter.parameter.clone(), parameter.type, ZC_ASSERT_NONNULL(span)});
  }
  const auto declarationSpan = compactSpan(definition.source);
  return PendingFunctionDeclaration{definition.definition,
                                    definition.node,
                                    carrier,
                                    zc::mv(parameters),
                                    zc::mv(receiver),
                                    zc::mv(ZC_ASSERT_NONNULL(visibilityValue)),
                                    ZC_ASSERT_NONNULL(linkageValue),
                                    declarationSpan,
                                    ZC_ASSERT_NONNULL(bodySpan),
                                    declarationSpan,
                                    definition.key.encode(),
                                    site.body,
                                    {},
                                    {},
                                    PendingRecursiveBody{},
                                    zc::mv(successType),
                                    zc::mv(raisesType)};
}

HirFactCollection HirBuildContext::collectRecursiveBody(const CallableSite& site) {
  auto header = collectCallableHeader(site);
  if (header.is<HirBuildResult>()) return zc::mv(header).get<HirBuildResult>();
  pendingFunctions.add(zc::mv(header).get<PendingFunctionDeclaration>());
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
