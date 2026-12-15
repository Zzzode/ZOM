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
    ZC_IF_SOME(initializer, closureInitializer(input, calleeNode)) {
      ZC_IF_SOME(shape, closureValueShape(input, initializer)) {
        ZC_IF_SOME(data, lookupTypeData(input, shape.functionType)) {
          const auto& function = data.get<type::semantic::FunctionTypeData>();
          zc::Vector<identity::SemanticTypeId> parameters;
          for (const auto parameter : function.parameters) parameters.add(parameter);
          return DirectCallableShape{shape.closure, shape.functionType, function.success,
                                     function.raises, zc::mv(parameters)};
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
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none) return false;
    if (callable.abi != zc::none) {
      // A C function cannot escape as an ordinary function value. Its direct
      // call site carries the unsafe obligation and the foreign definition.
      const auto& tree = input.boundModule.tree();
      const auto parent = tree.parentOf(calleeNode);
      if (!isExternCdecl(input.signatureFacts, semanticSignature.definition) ||
          !tree.contains(parent) || tree.node(parent).kind != ast::SyntaxKind::CallExpression ||
          ast::NodeId(tree.node(parent).payload.words[ast::kCallExpressionCalleeWord]) !=
              calleeNode) {
        return false;
      }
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
  if (!tree.contains(callee) || !tree.contains(typeArguments) || !tree.contains(arguments) ||
      !typeArguments.empty()) {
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
      // Raising function values are admitted by the checker so the call
      // publishes a RaisingCall role; general indirect lowering stays a
      // downstream D2 capability gate.
      if (data.is<type::semantic::FunctionTypeData>() &&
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
  // A raising function value produces the canonical `success | raises`
  // union and a RaisingCall role, matching a direct raising call.
  zc::Maybe<identity::SemanticTypeId> raisingResultType;
  if (function.raises != zc::none) {
    raisingResultType =
        canonicalErrorUnionType(input, function.success, ZC_ASSERT_NONNULL(function.raises));
    if (raisingResultType == zc::none) return rejectUnsupported(site);
  }
  const identity::SemanticTypeId resultType =
      raisingResultType != zc::none ? ZC_ASSERT_NONNULL(raisingResultType) : function.success;
  calls.add(checked::CallFactMap::Entry{
      site.node,
      checked::TypedCallFact{
          site.node,
          checked::CheckedCallEnvelope{checked::SelectedCallable(checked::IndirectCallable{}),
                                       ZC_ASSERT_NONNULL(calleeType), zc::none, zc::none, zc::none,
                                       zc::mv(facts), function.success, resultType, zc::none,
                                       zc::none, function.raises},
          site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});
  if (function.raises != zc::none && raisingResultType != zc::none) {
    errorUnionShapes.add(checked::ErrorUnionShapeFactMap::Entry{
        site.node,
        checked::ErrorUnionShapeFact{site.node, ZC_ASSERT_NONNULL(raisingResultType),
                                     function.success, ZC_ASSERT_NONNULL(function.raises),
                                     checked::ErrorUnionShapeOrigin::RaisingCall,
                                     site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
  }
  producedType = resultType;
  return CheckOutcome();
}

}  // namespace zomlang::compiler::checker::body::detail
