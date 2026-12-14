// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {
namespace {

struct SelfReceiver final {
  identity::DefId owner;
  identity::SemanticTypeId source;
  identity::SemanticTypeId parameter;
};

zc::Maybe<SelfReceiver> methodReceiver(const BodyCheckingInput& input, ast::NodeId receiver) {
  ZC_IF_SOME(method, enclosingMethodReceiver(input, receiver)) {
    if (!method.receiverMutable) {
      return SelfReceiver{method.ownerDefinition, method.receiverReferenceType,
                          method.receiverReferenceType};
    }
  }
  return zc::none;
}

// A destructor starts from a mutable destruction place. The shared method
// receives a reborrow, recorded by the call's receiver adjustment.
zc::Maybe<SelfReceiver> destructorReceiver(const BodyCheckingInput& input, ast::NodeId receiver) {
  using namespace type::semantic;
  ZC_IF_SOME(owner, destructorOwnerDefinition(input, receiver)) {
    ZC_IF_SOME(nominal, internTypeData(input, TypeData(NominalTypeData{owner, {}}))) {
      auto source =
          internTypeData(input, TypeData(ReferenceTypeData{Mutability::Mutable, nominal}));
      auto parameter =
          internTypeData(input, TypeData(ReferenceTypeData{Mutability::Const, nominal}));
      if (source != zc::none && parameter != zc::none) {
        return SelfReceiver{owner, ZC_ASSERT_NONNULL(source), ZC_ASSERT_NONNULL(parameter)};
      }
    }
  }
  return zc::none;
}

template <typename ResolveReceiver>
zc::Maybe<ConcreteMethodCallShape> selfCall(const BodyCheckingInput& input, ast::NodeId callNode,
                                            ResolveReceiver resolveReceiver) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments) ||
      !arguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  const auto receiver = resolveReceiver(input, receiverNode);
  if (receiver == zc::none) return zc::none;
  const auto& self = ZC_ASSERT_NONNULL(receiver);
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node == callee && fact.base == receiverNode && fact.member.text() == memberName &&
        fact.expectedNamespaces.size() == 1 &&
        fact.expectedNamespaces[0] == binder::Namespace::Value && fact.genericArguments.empty()) {
      deferredMember = true;
      break;
    }
  }
  if (!deferredMember) return zc::none;
  const auto nominal = lookupNominalSignature(input, self.owner);
  if (nominal == nullptr || !nominal->genericParameters.empty()) return zc::none;
  zc::Maybe<identity::DefId> selected;
  for (const auto candidate : nominal->members) {
    if (!memberIsNamedMethod(input, candidate, memberName)) continue;
    if (selected != zc::none) return zc::none;
    selected = candidate;
  }
  ZC_IF_SOME(method, selected) {
    const auto callable = lookupMemberCallable(input, method, self.owner);
    if (callable == nullptr || !callable->genericParameters.empty() ||
        !callable->parameters.empty() || callable->receiver == zc::none ||
        ZC_ASSERT_NONNULL(callable->receiver).mode != signature::ReceiverMode::Shared ||
        callable->raises != zc::none || callable->abi != zc::none) {
      return zc::none;
    }
    auto function = internTypeData(input, type::semantic::TypeData(type::semantic::FunctionTypeData{
                                              {}, callable->success, zc::none}));
    ZC_IF_SOME(calleeType, function) {
      return ConcreteMethodCallShape{receiverNode,
                                     method,
                                     self.source,
                                     self.parameter,
                                     calleeType,
                                     callable->success,
                                     signature::ReceiverMode::Shared,
                                     {},
                                     zc::none,
                                     zc::none,
                                     zc::none,
                                     checked::WitnessArgumentsData{},
                                     true,
                                     GenericBoundsDisposition::Unbounded,
                                     identity::DefId{},
                                     identity::SemanticTypeId{}};
    }
  }
  return zc::none;
}

}  // namespace

zc::Maybe<ConcreteMethodCallShape> thisReceiverMethodCallShape(const BodyCheckingInput& input,
                                                               ast::NodeId callNode) {
  return selfCall(input, callNode, methodReceiver);
}

zc::Maybe<ConcreteMethodCallShape> destructorSelfCallShape(const BodyCheckingInput& input,
                                                           ast::NodeId callNode) {
  return selfCall(input, callNode, destructorReceiver);
}

}  // namespace zomlang::compiler::checker::body::detail
