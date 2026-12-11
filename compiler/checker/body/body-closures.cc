// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {
namespace {

bool isClosure(ast::SyntaxKind kind) {
  return kind == ast::SyntaxKind::FunctionExpression || kind == ast::SyntaxKind::LambdaExpression;
}

ast::NodeId nearestClosure(const ast::Tree& tree, ast::NodeId node) {
  for (auto parent = tree.parentOf(node); tree.contains(parent); parent = tree.parentOf(parent)) {
    if (isClosure(tree.node(parent).kind)) return parent;
  }
  return {};
}

bool containsCapture(const BodyCheckingInput& input, const binder::AnonymousOwnerLocalKey& key) {
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (requirement.key.closure == key) return true;
  }
  return false;
}

bool usesStackEnvironment(const BodyCheckingInput& input, ast::NodeId value) {
  const auto& tree = input.boundModule.tree();
  const auto parent = tree.parentOf(value);
  if (!tree.contains(parent)) return false;
  const auto& syntax = tree.node(parent);
  switch (syntax.kind) {
    case ast::SyntaxKind::CallExpression:
      return value == ast::NodeId(syntax.payload.words[ast::kCallExpressionCalleeWord]);
    case ast::SyntaxKind::VariableDeclarator: {
      if (value != ast::NodeId(syntax.payload.words[ast::kVariableDeclaratorInitWord])) {
        return false;
      }
      const ast::NodeId pattern(syntax.payload.words[ast::kVariableDeclaratorPatternWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern) {
        return false;
      }
      for (const auto& binding : input.boundModule.definitions().ownerLocalBindings()) {
        if (binding.node == pattern) {
          return !isMutableOwnerLocalBinding(input.boundModule, binding.binding);
        }
      }
      return false;
    }
    default:
      return false;
  }
}

}  // namespace

zc::Maybe<ast::NodeId> closureInitializer(const BodyCheckingInput& input, ast::NodeId valueNode) {
  const auto& tree = input.boundModule.tree();
  const auto bound = input.boundModule.definitions().ownerLocalBindings().size();
  for (size_t index = 0; index <= bound && tree.contains(valueNode); ++index) {
    const auto kind = tree.node(valueNode).kind;
    if (isClosure(kind)) return valueNode;
    if (kind != ast::SyntaxKind::IdentExpr) break;
    const auto local = resolvedOwnerLocal(input.boundModule.bindings(), valueNode);
    if (local == zc::none) break;
    const auto binding = ZC_ASSERT_NONNULL(local);
    if (isMutableOwnerLocalBinding(input.boundModule, binding)) break;
    const auto initializer = ownerLocalInitializer(input.boundModule, binding);
    if (initializer == zc::none) break;
    valueNode = ZC_ASSERT_NONNULL(initializer);
  }
  return zc::none;
}

zc::Maybe<identity::DefId> enclosingClosure(const BodyCheckingInput& input, ast::NodeId node) {
  const auto closure = nearestClosure(input.boundModule.tree(), node);
  return input.boundModule.definitions().closureDefinitionAt(closure);
}

zc::Maybe<ClosureValueShape> closureValueShape(const BodyCheckingInput& input, ast::NodeId node) {
  const auto closure = input.boundModule.definitions().closureDefinitionAt(node);
  ZC_IF_SOME(definition, closure) {
    ZC_IF_SOME(callable, sameModuleCallable(input, definition)) {
      zc::Vector<identity::SemanticTypeId> parameters(callable.parameters.size());
      for (const auto& parameter : callable.parameters) parameters.add(parameter.type);
      ZC_IF_SOME(type, internTypeData(
                           input, type::semantic::TypeData(type::semantic::FunctionTypeData{
                                      zc::mv(parameters), callable.success, callable.raises}))) {
        return ClosureValueShape{definition, type};
      }
    }
  }
  return zc::none;
}

CheckOutcome BodyCheckingContext::rejectClosureArity(const BodyProductionSite& site,
                                                     const DirectCallableShape& callable,
                                                     zc::ArrayPtr<const ast::NodeId> arguments) {
  zc::Vector<identity::SemanticTypeId> types(arguments.size());
  for (const auto argument : arguments) {
    const auto type = typeOf(argument);
    if (type == zc::none) return rejectUnsupported(site);
    types.add(ZC_ASSERT_NONNULL(type));
  }
  const auto actual =
      internTypeData(input, type::semantic::TypeData(type::semantic::FunctionTypeData{
                                zc::mv(types), callable.success, callable.raises}));
  ZC_IF_SOME(type, actual) {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectTypeMismatch(site, ordinal, callable.calleeType, type), input, factStoreBrands));
      }
    }
  }
  return rejectUnsupported(site);
}

CheckOutcome BodyCheckingContext::checkClosureUses() {
  if (input.boundModule.definitions().closureDefinitions().size() == 0) return {};

  for (const auto& closure : input.boundModule.definitions().closureDefinitions()) {
    const auto closureSite = siteFor(closure.node);
    if (closureSite == zc::none) continue;
    const auto callable = sameModuleCallable(input, closure.definition);
    if (callable == zc::none) return rejectUnsupported(ZC_ASSERT_NONNULL(closureSite));
    if (containsCapture(input, closure.closureKey)) {
      const auto& signature = ZC_ASSERT_NONNULL(callable);
      ZC_IF_SOME(data, lookupTypeData(input, signature.success)) {
        // The callable signature has no lifetime origin for the environment.
        if (data.is<type::semantic::ReferenceTypeData>()) {
          return rejectUnsupported(ZC_ASSERT_NONNULL(closureSite));
        }
      }
      if (!usesStackEnvironment(input, closure.node)) {
        return rejectUnsupported(ZC_ASSERT_NONNULL(closureSite));
      }
    }
  }

  if (input.requirements.captureRequirements().size() == 0) return {};

  // Capturing values may be invoked within their defining callable. Every
  // immutable alias shares the same environment and follows lexical visibility.
  for (const auto& resolution : input.boundModule.bindings().nodeBindings()) {
    const auto node = resolution.node;
    if (!syntaxTree.contains(node) || syntaxTree.node(node).kind != ast::SyntaxKind::IdentExpr) {
      continue;
    }
    ZC_IF_SOME(initializer, closureInitializer(input, node)) {
      const auto& definitions = input.boundModule.definitions();
      for (const auto& closure : definitions.closureDefinitions()) {
        if (closure.node != initializer || !containsCapture(input, closure.closureKey)) continue;
        if (nearestClosure(syntaxTree, node) == nearestClosure(syntaxTree, initializer) &&
            usesStackEnvironment(input, node)) {
          break;
        }
        ZC_IF_SOME(site, siteFor(closure.node)) { return rejectUnsupported(site); }
      }
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkClosureValue(const BodyProductionSite& site,
                                                    TypeHint& producedType) {
  ZC_IF_SOME(value, closureValueShape(input, site.node)) {
    const auto& syntax = syntaxTree.node(site.node);
    if (syntax.kind == ast::SyntaxKind::LambdaExpression) {
      const ast::NodeId body(syntax.payload.words[ast::kLambdaExpressionExprBodyWord]);
      if (syntaxTree.contains(body)) {
        const auto actual = typeOf(body);
        const auto expected = callableSuccess(input.signatureFacts, value.closure);
        if (actual == zc::none || expected == zc::none) return rejectUnsupported(site);
        if (actual != expected) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
              ZC_IF_SOME(bodySite, siteFor(body)) {
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectTypeMismatch(bodySite, ordinal, ZC_ASSERT_NONNULL(expected),
                                       ZC_ASSERT_NONNULL(actual)),
                    input, factStoreBrands));
              }
            }
          }
          return rejectUnsupported(site);
        }
      }
    }
    producedType = value.functionType;
    return {};
  }
  return rejectUnsupported(site);
}

}  // namespace zomlang::compiler::checker::body::detail
