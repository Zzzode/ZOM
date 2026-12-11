// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/identity/key/definition-key.h"

namespace zomlang::compiler::hir::detail {
namespace {

using ast::SyntaxKind;
using checker::checked::CaptureMode;
using type::semantic::Mutability;

identity::SemanticTypeId internEnvironmentType(type::SemanticTypeStore& types,
                                               type::semantic::TypeData data) {
  auto canonical = types.canonicalizeClosed(zc::mv(data));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return {};
  const auto interned = types.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return {};
  return interned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<Mutability> captureMutability(CaptureMode mode) {
  switch (mode) {
    case CaptureMode::SharedReference:
      return Mutability::Const;
    case CaptureMode::MutableReference:
      return Mutability::Mutable;
    default:
      return zc::none;
  }
}

}  // namespace

zc::Maybe<const HirBuildContext::ClosureEnvironment&> HirBuildContext::closureEnvironment(
    identity::DefId closure) {
  ZC_IF_SOME(environment, closureEnvironments.find(closure)) { return environment; }
  return zc::none;
}

HirFactCollection HirBuildContext::collectRecursiveClosure(
    const binder::MaterializedClosureDefinitionEntry& closure) {
  const auto signature = lookupSignature(closure.definition);
  if (signature == zc::none) return CollectedHirFacts{};
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  auto invalid = [&] {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         closure.node.value + 2);
  };
  auto unsupported = [&] {
    return rejectHirCapability<HirModuleCandidate>(closure.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   closure.source.clone());
  };
  const auto& tree = bound.tree();
  if (!tree.contains(closure.node) || !payload.is<checker::signature::CallableSignature>() ||
      ZC_ASSERT_NONNULL(signature).definitionKind != identity::DefinitionKind::Closure) {
    return invalid();
  }
  const auto& callable = payload.get<checker::signature::CallableSignature>();
  if (callable.receiver != zc::none || callable.raises != zc::none || callable.abi != zc::none ||
      !callable.genericParameters.empty()) {
    return unsupported();
  }
  const auto& syntax = tree.node(closure.node);
  ast::NodeId body;
  ast::NodeId expression;
  if (syntax.kind == SyntaxKind::FunctionExpression) {
    body = ast::NodeId(syntax.payload.words[ast::kFunctionExpressionBodyWord]);
  } else if (syntax.kind == SyntaxKind::LambdaExpression) {
    body = ast::NodeId(syntax.payload.words[ast::kLambdaExpressionBodyWord]);
    expression = ast::NodeId(syntax.payload.words[ast::kLambdaExpressionExprBodyWord]);
  }
  const auto bodySyntax = expression ? expression : body;
  if (!tree.contains(bodySyntax) || (body && expression)) return unsupported();
  if (body && (tree.node(body).kind != SyntaxKind::BlockStmt ||
               tree.node(body).payload.words[ast::kBlockStmtStmtsSizeWord] == 0)) {
    return unsupported();
  }
  const auto sourceSpan = compactSpan(closure.source);
  const auto bodySpan = compactRange(tree.node(bodySyntax).range).orDefault(sourceSpan);
  zc::Vector<HirParameter> parameters;
  const auto order = closureCaptureOrder(facts.captures(), bound.definitions(), closure.closureKey);
  if (order == zc::none) return invalid();
  const auto& captureOrder = ZC_ASSERT_NONNULL(order);
  if (!captureOrder.empty()) {
    zc::Vector<identity::SemanticTypeId> fields(captureOrder.size());
    zc::Vector<ClosureCaptureSlot> captures(captureOrder.size());
    bool consumes = false;
    for (const auto index : captureOrder) {
      const auto& capture = facts.captures().entries()[index].value;
      auto type = capture.capturedType;
      ZC_IF_SOME(mutability, captureMutability(capture.mode)) {
        type = internEnvironmentType(
            semanticTypes,
            type::semantic::TypeData(type::semantic::ReferenceTypeData{mutability, type}));
      }
      if (!type.isValid()) return unsupported();
      fields.add(type);
      captures.add(ClosureCaptureSlot{capture, type});
      consumes = consumes || capture.mode == CaptureMode::Move;
    }
    const auto environment = internEnvironmentType(
        semanticTypes, type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(fields)}));
    if (!environment.isValid()) return unsupported();
    const auto pointer = internEnvironmentType(
        semanticTypes, type::semantic::TypeData(
                           type::semantic::ReferenceTypeData{Mutability::Mutable, environment}));
    if (!pointer.isValid()) return unsupported();
    const auto parameterRecord = identity::CallableParameterIdentityRecord::from(
        closure.key.clone(),
        identity::CallableParameterPosition::ordinary(callable.parameters.size()));
    parameters.add(HirParameter{identity::CallableParameterKey::compute(parameterRecord), pointer,
                                sourceSpan});
    closureEnvironments.insert(
        closure.definition, ClosureEnvironment{environment, pointer, consumes, zc::mv(captures)});
  }
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault) return unsupported();
    parameters.add(HirParameter{parameter.parameter.clone(), parameter.type, sourceSpan});
  }
  pendingFunctions.add(PendingFunctionDeclaration{closure.definition,
                                                  closure.node,
                                                  callable.success,
                                                  zc::mv(parameters),
                                                  zc::none,
                                                  HirVisibility::module(module),
                                                  HirLinkage::Internal,
                                                  sourceSpan,
                                                  bodySpan,
                                                  bodySpan,
                                                  bodySpan,
                                                  closure.key.encode(),
                                                  body,
                                                  {},
                                                  {},
                                                  zc::none,
                                                  PendingFunctionShape{},
                                                  true,
                                                  zc::none,
                                                  expression});
  return CollectedHirFacts{};
}

bool HirBuildContext::RecursiveBodyBuilder::prepareClosure() {
  const auto& inventory = context.bound.definitions();
  const auto closure = inventory.closureDefinition(function.definition);
  if (closure == zc::none) return true;
  const auto& definition = ZC_ASSERT_NONNULL(closure);
  ZC_IF_SOME(owner, definition.closureKey.owner().definitionKey()) {
    closureDispatchOwner = inventory.namedDefinition(owner);
  }
  environment = context.closureEnvironment(function.definition);
  const auto parameterWord = tree.node(definition.node).kind == SyntaxKind::FunctionExpression
                                 ? ast::kFunctionExpressionParamsIdWord
                                 : ast::kLambdaExpressionParamsIdWord;
  const auto list = child(definition.node, parameterWord);
  if (!tree.contains(list) || tree.node(list).kind != SyntaxKind::FunctionParameterList)
    return false;
  const auto& words = tree.node(list).payload.words;
  const ast::NodeList parameters{words[ast::kFunctionParameterListParamsFirstWord],
                                 words[ast::kFunctionParameterListParamsSizeWord]};
  const auto offset = unsigned(environment != zc::none);
  if (!tree.contains(parameters) || parameters.size + offset != function.parameters.size())
    return false;
  size_t index = offset;
  for (const auto syntax : tree.list(parameters)) {
    ZC_IF_SOME(binding, inventory.ownerLocalBindingAt(syntax)) {
      closureParameters.insert(binding.index(), index);
    }
    ++index;
  }
  return true;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::closureExpressionBody(ast::NodeId source) {
  if (nodeType(source) != function.resultType) return {};
  const auto block = output.allocNode({});
  const auto returned = output.allocNode({});
  const auto value = expression(source);
  if (!value.isValid()) return {};
  const auto where = span(source);
  output.add(HirReturnStatement{returned, function.resultType, value, where});
  StatementList statements;
  statements.add(returned);
  output.add(HirBlockStatement{block, zc::mv(statements), where});
  return block;
}

zc::Maybe<const HirParameter&> HirBuildContext::RecursiveBodyBuilder::closureParameter(
    binder::OwnerLocalBindingId binding) const {
  ZC_IF_SOME(index, closureParameters.find(binding.index())) { return function.parameters[index]; }
  return zc::none;
}

zc::Maybe<size_t> HirBuildContext::RecursiveBodyBuilder::captureSlot(
    const binder::BindingTarget& target) const {
  if (environment == zc::none) return zc::none;
  const auto& captures = ZC_ASSERT_NONNULL(environment).captures;
  const auto& expected = target.value();
  for (size_t index = 0; index < captures.size(); ++index) {
    const auto& actual = captures[index].fact.target.value();
    if (expected.is<binder::OwnerLocalBindingTarget>() &&
        actual.is<binder::OwnerLocalBindingTarget>() &&
        actual.get<binder::OwnerLocalBindingTarget>().binding ==
            expected.get<binder::OwnerLocalBindingTarget>().binding) {
      return index;
    }
    if (expected.is<binder::CallableParameterBindingTarget>() &&
        actual.is<binder::CallableParameterBindingTarget>() &&
        actual.get<binder::CallableParameterBindingTarget>().parameter ==
            expected.get<binder::CallableParameterBindingTarget>().parameter) {
      return index;
    }
  }
  return zc::none;
}

zc::Maybe<binder::BindingTarget> HirBuildContext::RecursiveBodyBuilder::closureBindingTarget(
    ast::NodeId source) const {
  ZC_IF_SOME(binding, resolvedOwnerLocal(bindingsMetadata, source)) {
    return binder::BindingTarget::ownerLocal(binding);
  }
  ZC_IF_SOME(parameter, resolvedCallableParameter(bindingsMetadata, source)) {
    return binder::BindingTarget::callableParameter(parameter);
  }
  return zc::none;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::capturePlace(ast::NodeId source,
                                                              const binder::BindingTarget& target) {
  const auto slot = captureSlot(target);
  if (slot == zc::none) return {};
  const auto index = ZC_ASSERT_NONNULL(slot);
  const auto& layout = ZC_ASSERT_NONNULL(environment);
  const auto& capture = layout.captures[index];
  const auto where = span(source);
  const auto outerNode = output.allocNode(source);
  const bool byReference = captureMutability(capture.fact.mode) != zc::none;
  const auto field = byReference ? output.allocNode({}) : outerNode;
  const auto tuple = output.allocNode({});
  const auto parameter = output.allocNode({});
  output.add(HirParameterReferenceExpression{parameter, function.parameters[0].key.clone(),
                                             layout.pointerType, HirValueCategory::Place, where});
  output.add(
      HirDereferenceExpression{tuple, parameter, layout.pointerType, layout.type, false, where});
  output.add(HirTupleProjectionExpression{field, tuple, static_cast<uint32_t>(index), layout.type,
                                          capture.fieldType, where});
  if (byReference) {
    output.add(HirDereferenceExpression{outerNode, field, capture.fieldType,
                                        capture.fact.capturedType, false, where});
  }
  return outerNode;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::closureBindingPlace(
    ast::NodeId source, const binder::BindingTarget& target) {
  const auto& value = target.value();
  zc::Maybe<const HirParameter&> storage;
  if (value.is<binder::OwnerLocalBindingTarget>()) {
    const auto id = value.get<binder::OwnerLocalBindingTarget>().binding;
    ZC_IF_SOME(local, local(id)) {
      return readPlace(source, Place{local, zc::none, zc::none, {}, local.type, local.type});
    }
    storage = closureParameter(id);
  } else if (value.is<binder::CallableParameterBindingTarget>()) {
    storage = parameter(value.get<binder::CallableParameterBindingTarget>().parameter);
  }
  ZC_IF_SOME(parameter, storage) {
    return readPlace(source,
                     Place{zc::none, parameter, zc::none, {}, parameter.type, parameter.type});
  }
  return capturePlace(source, target);
}

bool HirBuildContext::RecursiveBodyBuilder::mutableCapture(ast::NodeId source) const {
  while (tree.contains(source)) {
    switch (tree.node(source).kind) {
      case SyntaxKind::MemberExpression:
        source = child(source, ast::kMemberExpressionObjectWord);
        continue;
      case SyntaxKind::IndexExpression:
        source = child(source, ast::kIndexExpressionObjectWord);
        continue;
      default:
        break;
    }
    ZC_IF_SOME(target, closureBindingTarget(source)) {
      ZC_IF_SOME(index, captureSlot(target)) {
        return ZC_ASSERT_NONNULL(environment).captures[index].fact.mode ==
               CaptureMode::MutableReference;
      }
    }
    return false;
  }
  return false;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::closureAddress(ast::NodeId source,
                                                                identity::SemanticTypeId type) {
  const auto definition = context.bound.definitions().closureDefinitionAt(source);
  if (definition == zc::none ||
      context.closureEnvironment(ZC_ASSERT_NONNULL(definition)) != zc::none)
    return {};
  const auto signature = context.lookupSignature(ZC_ASSERT_NONNULL(definition));
  const auto functionType = hirType<type::semantic::FunctionTypeData>(context.checkedTypes, type);
  if (signature == zc::none || functionType == zc::none) return {};
  const auto& record = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!record.is<checker::signature::CallableSignature>() ||
      !functionValueMatches(ZC_ASSERT_NONNULL(functionType),
                            record.get<checker::signature::CallableSignature>())) {
    return {};
  }
  const auto node = output.allocNode(source);
  output.add(HirFunctionAddressExpression{node, ZC_ASSERT_NONNULL(definition), type, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::closureEnvironmentValue(
    ast::NodeId source, identity::DefId closure, const ClosureEnvironment& environment) {
  const auto node = output.allocNode(source);
  zc::Vector<HirClosureCapture> captures(environment.captures.size());
  for (const auto& capture : environment.captures) {
    const auto place = closureBindingPlace(source, capture.fact.target);
    if (!place.isValid()) return {};
    captures.add(
        HirClosureCapture{place, capture.fact.capturedType, capture.fieldType, capture.fact.mode});
  }
  output.add(HirClosureEnvironmentExpression{node, closure, environment.type, zc::mv(captures),
                                             span(source)});
  return node;
}

zc::Maybe<bool> HirBuildContext::RecursiveBodyBuilder::appendCapturingBinding(
    binder::OwnerLocalBindingId binding, ast::NodeId pattern, ast::NodeId initializer,
    bool mutableBinding, StatementList& statements) {
  ZC_IF_SOME(origin, resolvedOwnerLocal(bindingsMetadata, initializer)) {
    ZC_IF_SOME(alias, closureLocals.find(origin.index())) {
      if (mutableBinding) return false;
      closureLocals.insert(binding.index(), ClosureLocal{alias.closure, alias.environment});
      return true;
    }
  }
  const auto target = context.bound.definitions().closureDefinitionAt(initializer);
  if (target == zc::none) return zc::none;
  const auto definition = ZC_ASSERT_NONNULL(target);
  const auto environment = context.closureEnvironment(definition);
  if (environment == zc::none) return zc::none;
  if (mutableBinding) return false;
  const auto& layout = ZC_ASSERT_NONNULL(environment);
  const auto node = output.allocNode(pattern);
  const auto value = closureEnvironmentValue(initializer, definition, layout);
  if (!value.isValid()) return false;
  const auto local = hirLocalId(nextLocal++);
  closureLocals.insert(binding.index(), ClosureLocal{definition, local});
  output.add(
      HirLocalBinding{node, local, layout.type, value, span(pattern), span(initializer), {}, true});
  statements.add(node);
  return true;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::closureCall(
    ast::NodeId source, identity::DefId closure,
    const checker::checked::CheckedCallEnvelope& invocation,
    const checker::dispatch::DispatchFact& plan) {
  const auto environment = context.closureEnvironment(closure);
  if (environment == zc::none) return functionValueCall(source, invocation, plan);
  const auto& layout = ZC_ASSERT_NONNULL(environment);
  const auto callee = child(source, ast::kCallExpressionCalleeWord);
  const auto node = output.allocNode(source);
  HirNodeId value;
  ZC_IF_SOME(binding, resolvedOwnerLocal(bindingsMetadata, callee)) {
    ZC_IF_SOME(local, closureLocals.find(binding.index())) {
      if (local.closure != closure) return {};
      value = output.allocNode(callee);
      output.add(HirLocalReferenceExpression{value, local.environment, layout.type,
                                             HirValueCategory::Place, span(callee)});
    }
  }
  if (context.bound.definitions().closureDefinitionAt(callee) == closure) {
    value = closureEnvironmentValue(callee, closure, layout);
  }
  zc::Vector<HirDirectCallArgument> arguments(invocation.arguments.size());
  if (!value.isValid() || !appendArguments(invocation, plan, arguments)) return {};
  output.add(HirClosureCallExpression{node, closure, value, layout.type, layout.pointerType,
                                      invocation.resultType, zc::mv(arguments), span(source),
                                      layout.consumes});
  return node;
}

}  // namespace zomlang::compiler::hir::detail
