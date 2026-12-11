// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {

zc::Maybe<DirectCallableShape> directCallableShape(const BodyCheckingInput& input,
                                                   ast::NodeId calleeNode) {
  const auto callee = resolvedDefinition(input.boundModule.bindings(), calleeNode);
  if (callee == zc::none) {
    // RFC 0057 slice 1: a callee identifier that names no definition may name
    // an owner local initialized by an admitted non-capturing closure literal.
    // The local is an alias for reading; the call targets the anonymous
    // closure definition directly, so the ordinary direct-call emission path
    // applies unchanged. Function-typed *parameters* stay rejected: their
    // initializer is not a closure literal and the call would need the
    // indirect-call ABI from a later slice.
    //
    // RFC 0057 slice 1b value carrier: the local may instead be one link in a
    // bounded chain of whole-local copies whose origin is a closure literal
    // (`let f = fn ...; let g = f; g(42)`). The chain is read-only here: the
    // closure value ultimately named is the same anonymous definition.
    if (input.boundModule.tree().contains(calleeNode) &&
        input.boundModule.tree().node(calleeNode).kind == ast::SyntaxKind::IdentExpr) {
      const auto local = resolvedOwnerLocal(input.boundModule.bindings(), calleeNode);
      if (local != zc::none) {
        const auto initializer = ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(local));
        zc::Maybe<ast::NodeId> closureInitializer;
        if (initializer != zc::none) {
          // Follow the bounded alias chain of identifier initializers until
          // one names a closure literal. Every hop must resolve to a distinct
          // owner local, so a cycle or a non-identifier/non-closure origin
          // fails closed onto the capability drain.
          ast::NodeId current = ZC_ASSERT_NONNULL(initializer);
          zc::Vector<ast::NodeId> visited;
          for (uint32_t hops = 0;; ++hops) {
            if (!input.boundModule.tree().contains(current) ||
                hops > input.boundModule.definitions().ownerLocalBindings().size()) {
              break;
            }
            const auto currentKind = input.boundModule.tree().node(current).kind;
            if (currentKind == ast::SyntaxKind::FunctionExpression ||
                currentKind == ast::SyntaxKind::LambdaExpression) {
              closureInitializer = current;
              break;
            }
            if (currentKind != ast::SyntaxKind::IdentExpr) { break; }
            bool cycle = false;
            for (const auto seen : visited) {
              if (seen == current) { cycle = true; }
            }
            if (cycle) { break; }
            visited.add(current);
            const auto nextLocal = resolvedOwnerLocal(input.boundModule.bindings(), current);
            if (nextLocal == zc::none) { break; }
            const auto nextInitializer =
                ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(nextLocal));
            if (nextInitializer == zc::none) { break; }
            current = ZC_ASSERT_NONNULL(nextInitializer);
          }
        }
        if (closureInitializer != zc::none) {
          auto closureShape = closureValueShape(input, ZC_ASSERT_NONNULL(closureInitializer));
          if (closureShape != zc::none) {
            auto data = lookupTypeData(input, ZC_ASSERT_NONNULL(closureShape).functionType);
            if (data != zc::none) {
              const auto& typeData = ZC_ASSERT_NONNULL(data);
              if (typeData.is<type::semantic::FunctionTypeData>()) {
                const auto& function = typeData.get<type::semantic::FunctionTypeData>();
                if (function.raises == zc::none) {
                  zc::Vector<identity::SemanticTypeId> parameters;
                  for (const auto parameter : function.parameters) { parameters.add(parameter); }
                  return DirectCallableShape{
                      ZC_ASSERT_NONNULL(closureShape).closure,
                      ZC_ASSERT_NONNULL(closureShape).functionType, function.success,
                      zc::Maybe<identity::SemanticTypeId>{}, zc::mv(parameters)};
                }
              }
            }
          }
        }
      }
    }
    return zc::none;
  }

  zc::Maybe<identity::SemanticTypeId> success;
  zc::Maybe<identity::SemanticTypeId> raises;
  zc::Vector<identity::SemanticTypeId> parameters;
  // Fills `success`/`raises`/`parameters` from one signature. Returns false when
  // the signature is outside the admitted direct-call slice.
  auto readCallable = [&](const signature::SemanticSignature& semanticSignature) -> bool {
    if (success != zc::none ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return false;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none ||
        callable.abi != zc::none) {
      return false;
    }
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault) { return false; }
      parameters.add(parameter.type);
    }
    success = callable.success;
    raises = callable.raises;
    return true;
  };
  ZC_IF_SOME(definition, callee) {
    for (const auto& semanticSignature : input.signatureFacts.signatures()) {
      if (semanticSignature.definition != definition) continue;
      if (!readCallable(semanticSignature)) { return zc::none; }
    }
    // A callee defined in another module has no entry in this module's
    // signature facts; its verified signature is reachable through the
    // imported-signature view the session installed for this module.
    if (success == zc::none) {
      ZC_IF_SOME(imported, input.importedSignatures.lookupDefinition(definition)) {
        if (!readCallable(imported)) { return zc::none; }
      }
    }
  }
  if (success == zc::none) return zc::none;

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) canonicalParameters.add(parameter);
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), raises}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(definition, callee) {
    return DirectCallableShape{definition, interned.get<type::SemanticTypeInterned>().id,
                               ZC_ASSERT_NONNULL(success), raises, zc::mv(parameters)};
  }
  ZC_UNREACHABLE
}

zc::Maybe<DirectCallableShape> directCallShape(const BodyCheckingInput& input,
                                               ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode)) return zc::none;
  const auto& call = tree.node(callNode);
  if (call.kind != ast::SyntaxKind::CallExpression) return zc::none;
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr ||
      !tree.contains(typeArguments) || !tree.contains(arguments) || !typeArguments.empty()) {
    return zc::none;
  }
  auto shape = directCallableShape(input, callee);
  if (shape == zc::none) return zc::none;
  ZC_IF_SOME(value, shape) {
    if (arguments.size != value.parameters.size()) return zc::none;
  }
  return shape;
}

TypeHint BodyCheckingContext::indirectCalleeType(ast::NodeId callNode) const {
  const auto& call = syntaxTree.node(callNode);
  if (call.payload.words[ast::kCallExpressionTypeArgsSizeWord] != 0) return zc::none;
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const auto type = typeOf(callee);
  ZC_IF_SOME(value, type) {
    ZC_IF_SOME(data, lookupTypeData(input, value)) {
      if (data.is<type::semantic::FunctionTypeData>() &&
          data.get<type::semantic::FunctionTypeData>().raises == zc::none &&
          directCallableShape(input, callee) == zc::none) {
        return value;
      }
    }
  }
  return zc::none;
}

CheckOutcome BodyCheckingContext::checkExactArguments(
    const BodyProductionSite& site, zc::ArrayPtr<const ast::NodeId> arguments,
    zc::ArrayPtr<const identity::SemanticTypeId> parameters) {
  const auto owner = enclosingBodyOwner(input.boundModule, site.node);
  TypeHint actual;
  identity::SemanticTypeId expected;
  ast::NodeId mismatch;
  if (arguments.size() == parameters.size()) {
    for (size_t index = 0; index < arguments.size(); ++index) {
      actual = typeOf(arguments[index]);
      if (actual == zc::none) return rejectUnsupported(site);
      if (actual != parameters[index]) {
        expected = parameters[index];
        mismatch = arguments[index];
        break;
      }
    }
    if (!mismatch) return {};
  }
  ZC_IF_SOME(definition, owner) {
    ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, definition)) {
      if (!mismatch) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectCallArgumentCount(site, ordinal, parameters.size(), arguments.size()), input,
            factStoreBrands));
      }
      ZC_IF_SOME(argumentSite, siteFor(mismatch)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectTypeMismatch(argumentSite, ordinal, expected, ZC_ASSERT_NONNULL(actual)), input,
            factStoreBrands));
      }
    }
  }
  return rejectUnsupported(site);
}

zc::Maybe<CheckOutcome> BodyCheckingContext::checkIndirectCall(const BodyProductionSite& site,
                                                               TypeHint& producedType) {
  const auto calleeType = indirectCalleeType(site.node);
  if (calleeType == zc::none) return zc::none;
  const auto& function = ZC_ASSERT_NONNULL(lookupTypeData(input, ZC_ASSERT_NONNULL(calleeType)))
                             .get<type::semantic::FunctionTypeData>();
  const auto& call = syntaxTree.node(site.node);
  const ast::NodeList argumentList{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                   call.payload.words[ast::kCallExpressionArgsSizeWord]};
  const auto arguments = syntaxTree.list(argumentList);
  if (auto result = checkExactArguments(site, arguments, function.parameters.asPtr());
      !result.matched()) {
    return zc::mv(result);
  }

  zc::Vector<checked::CheckedArgumentFact> facts(arguments.size());
  for (size_t index = 0; index < arguments.size(); ++index) {
    const auto type = function.parameters[index];
    facts.add(checked::CheckedArgumentFact{arguments[index], type, type, zc::none});
  }
  calls.add(checked::CallFactMap::Entry{
      site.node,
      checked::TypedCallFact{
          site.node,
          checked::CheckedCallEnvelope{checked::SelectedCallable(checked::IndirectCallable{}),
                                       ZC_ASSERT_NONNULL(calleeType), zc::none, zc::none, zc::none,
                                       zc::mv(facts), function.success, function.success, zc::none,
                                       zc::none, zc::none},
          site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});
  producedType = function.success;
  return CheckOutcome();
}

}  // namespace zomlang::compiler::checker::body::detail
