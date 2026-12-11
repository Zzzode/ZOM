// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {
namespace {

using checked::CaptureMode;
using checked::CaptureOrigin;

enum class CaptureUse { Read, SharedBorrow, MutableBorrow, Consume };

struct CaptureAccess final {
  ast::NodeId place;
  CaptureUse use;
};

CaptureAccess captureAccess(const ast::Tree& tree, ast::NodeId reference,
                            zc::ArrayPtr<const checked::CallFactMap::Entry> calls) {
  auto place = reference;
  auto parent = tree.parentOf(place);
  while (tree.contains(parent)) {
    const auto& syntax = tree.node(parent);
    if ((syntax.kind == ast::SyntaxKind::MemberExpression &&
         place == ast::NodeId(syntax.payload.words[ast::kMemberExpressionObjectWord])) ||
        (syntax.kind == ast::SyntaxKind::IndexExpression &&
         place == ast::NodeId(syntax.payload.words[ast::kIndexExpressionObjectWord]))) {
      place = parent;
      parent = tree.parentOf(place);
      continue;
    }
    break;
  }
  if (!tree.contains(parent)) return {place, CaptureUse::Read};
  const auto& syntax = tree.node(parent);
  if (isUpdateOperand(tree, place)) return {place, CaptureUse::MutableBorrow};
  switch (syntax.kind) {
    case ast::SyntaxKind::AssignmentExpr:
      return {place, place == ast::NodeId(syntax.payload.words[ast::kAssignmentExprLhsWord])
                         ? CaptureUse::MutableBorrow
                         : CaptureUse::Consume};
    case ast::SyntaxKind::UnaryExpression:
      switch (
          static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord])) {
        case ast::UnaryOperatorKind::Ref:
          return {place, CaptureUse::SharedBorrow};
        case ast::UnaryOperatorKind::RefMut:
          return {place, CaptureUse::MutableBorrow};
        default:
          return {place, CaptureUse::Read};
      }
    case ast::SyntaxKind::CallExpression:
      if (place != ast::NodeId(syntax.payload.words[ast::kCallExpressionCalleeWord])) {
        return {place, CaptureUse::Consume};
      }
      ZC_IF_SOME(call, factEntry(calls, parent)) {
        const auto mode = call.value.invocation.receiverMode;
        if (mode == signature::ReceiverMode::Mutable) return {reference, CaptureUse::MutableBorrow};
        if (mode == signature::ReceiverMode::Move) return {reference, CaptureUse::Consume};
        if (mode == signature::ReceiverMode::Shared) return {reference, CaptureUse::SharedBorrow};
      }
      return {place, CaptureUse::Read};
    case ast::SyntaxKind::ReturnStmt:
    case ast::SyntaxKind::LambdaExpression:
    case ast::SyntaxKind::VariableDeclarator:
    case ast::SyntaxKind::ArrayLiteral:
    case ast::SyntaxKind::TupleLiteral:
    case ast::SyntaxKind::ObjectProperty:
    case ast::SyntaxKind::MatchExpr:
    case ast::SyntaxKind::MatchStmt:
    case ast::SyntaxKind::ForInStatement:
      return {place, CaptureUse::Consume};
    case ast::SyntaxKind::ConditionalExpr:
      return {place, place == ast::NodeId(syntax.payload.words[ast::kConditionalExprCondWord])
                         ? CaptureUse::Read
                         : CaptureUse::Consume};
    default:
      return {place, CaptureUse::Read};
  }
}

zc::ArrayPtr<const ast::NodeId> captureReferences(const BodyCheckingInput& input,
                                                  const checked::CaptureKey& key) {
  for (const auto& closure : input.boundModule.bindings().closureFreeVariables()) {
    if (closure.closure != key.closure) continue;
    for (const auto& variable : closure.variables) {
      if (checked::CaptureKey{key.closure.clone(), variable.target.clone()} == key) {
        return variable.referenceSites.asPtr();
      }
    }
    break;
  }
  return {};
}

bool sameClosureSyntax(const binder::AnonymousOwnerLocalKey& left,
                       const binder::AnonymousOwnerLocalKey& right) {
  return left.owner() == right.owner() && left.path() == right.path();
}

bool withinClosure(const ast::Tree& tree, ast::NodeId node, ast::NodeId closure) {
  for (auto parent = tree.parentOf(node); tree.contains(parent); parent = tree.parentOf(parent)) {
    if (parent == closure) return true;
  }
  return false;
}

ast::NodeId targetDeclaration(const CheckerBoundModuleView& boundModule,
                              const binder::BindingTarget& target) {
  const auto& inventory = boundModule.definitions();
  const auto& value = target.value();
  if (value.is<binder::OwnerLocalBindingTarget>()) {
    const auto binding = value.get<binder::OwnerLocalBindingTarget>().binding;
    for (const auto& local : inventory.ownerLocalBindings()) {
      if (local.binding == binding) return local.node;
    }
  } else if (value.is<binder::CallableParameterBindingTarget>()) {
    const auto parameter = value.get<binder::CallableParameterBindingTarget>().parameter;
    for (const auto& entry : inventory.callableParameters()) {
      if (entry.parameter == parameter) return entry.node;
    }
  }
  return {};
}

zc::Maybe<const binder::ExplicitCaptureBindingFact&> explicitCapture(
    const BodyCheckingInput& input, const checked::CaptureKey& key) {
  for (const auto& closure : input.boundModule.bindings().explicitClosureCaptures()) {
    if (!sameClosureSyntax(closure.closure, key.closure)) continue;
    for (const auto& capture : closure.captures) {
      if (checked::CaptureKey{key.closure.clone(), capture.target.clone()} == key) return capture;
    }
    break;
  }
  return zc::none;
}

void forwardExplicitCaptureUses(const CheckerBoundModuleView& boundModule,
                                const checked::CaptureKey& key, ast::NodeId closureNode, bool copy,
                                bool& shared, bool& moves) {
  const auto& tree = boundModule.tree();
  for (const auto& closure : boundModule.bindings().explicitClosureCaptures()) {
    if (sameClosureSyntax(closure.closure, key.closure) ||
        !withinClosure(tree, closure.captureList, closureNode)) {
      continue;
    }
    for (const auto& capture : closure.captures) {
      if (checked::CaptureKey{key.closure.clone(), capture.target.clone()} != key) continue;
      const auto mode = static_cast<ast::CaptureMode>(
          tree.node(capture.item).payload.words[ast::kCaptureItemModeWord]);
      shared = shared || mode == ast::CaptureMode::ByRef;
      moves = moves || (!copy && mode == ast::CaptureMode::ByValue);
    }
  }
}

zc::Maybe<checked::PlaceRoot> captureRoot(const binder::BindingTarget& target) {
  const auto& value = target.value();
  if (value.is<binder::OwnerLocalBindingTarget>()) {
    return checked::PlaceRoot(
        checked::OwnerLocalPlaceRoot{value.get<binder::OwnerLocalBindingTarget>().binding});
  }
  if (value.is<binder::CallableParameterBindingTarget>()) {
    return checked::PlaceRoot(checked::CallableParameterPlaceRoot{
        value.get<binder::CallableParameterBindingTarget>().parameter});
  }
  return zc::none;
}

TypeHint captureType(const BodyCheckingInput& input, const binder::BindingTarget& target,
                     zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& value = target.value();
  if (value.is<binder::OwnerLocalBindingTarget>()) {
    return ownerLocalBindingType(input, value.get<binder::OwnerLocalBindingTarget>().binding,
                                 nodeTypes);
  }
  if (value.is<binder::CallableParameterBindingTarget>()) {
    return callableParameterBindingType(
        input, value.get<binder::CallableParameterBindingTarget>().parameter);
  }
  return zc::none;
}

bool mutableCaptureTarget(const BodyCheckingInput& input, const binder::BindingTarget& target) {
  const auto& value = target.value();
  return value.is<binder::OwnerLocalBindingTarget>() &&
         isMutableOwnerLocalBinding(input.boundModule,
                                    value.get<binder::OwnerLocalBindingTarget>().binding);
}

}  // namespace

zc::Vector<checked::CaptureFactRequirement> closureCaptureRequirements(
    const CheckerBoundModuleView& boundModule) {
  zc::Vector<checked::CaptureFactRequirement> result;
  const auto append = [&](const binder::AnonymousOwnerLocalKey& closure,
                          const binder::BindingTarget& target) {
    checked::CaptureKey key{closure.clone(), target.clone()};
    for (const auto& requirement : result) {
      if (requirement.key == key) return;
    }
    result.add(checked::CaptureFactRequirement{zc::mv(key)});
  };
  for (const auto& closure : boundModule.bindings().closureFreeVariables()) {
    for (const auto& variable : closure.variables) append(closure.closure, variable.target);
  }

  // Explicit captures require storage even when there is no read in the body.
  // Each intervening closure must supply the binding at environment creation.
  const auto& tree = boundModule.tree();
  for (const auto& explicitList : boundModule.bindings().explicitClosureCaptures()) {
    for (const auto& closure : boundModule.definitions().closureDefinitions()) {
      const bool direct = sameClosureSyntax(closure.closureKey, explicitList.closure);
      if (!direct && !withinClosure(tree, explicitList.captureList, closure.node)) continue;
      for (const auto& capture : explicitList.captures) {
        const auto definition = targetDeclaration(boundModule, capture.target);
        if (direct ||
            (tree.contains(definition) && !withinClosure(tree, definition, closure.node))) {
          append(closure.closureKey, capture.target);
        }
      }
    }
  }
  return result;
}

CheckOutcome BodyCheckingContext::checkCaptureMutations() {
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (mutableCaptureTarget(input, requirement.key.target)) continue;
    for (const auto reference : captureReferences(input, requirement.key)) {
      const auto access = captureAccess(syntaxTree, reference, {});
      if (access.use != CaptureUse::MutableBorrow) continue;
      ZC_IF_SOME(site, siteFor(syntaxTree.parentOf(access.place))) {
        return rejectImmutablePlace(site, access.place);
      }
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::buildClosureCaptures() {
  const auto requirements = input.requirements.captureRequirements();
  if (requirements.size() == 0) return {};
  auto proofInput = marker::MarkerProofInput::from(input);
  if (proofInput == zc::none) {
    return BodyCheckingResult(
        rejectInvariant(signature::CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }
  marker::MarkerProofEngine proofs(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
  const auto copyMarker = input.standardMarkers.definition(source::core::CoreSemanticRole::Copy);

  for (const auto& requirement : requirements) {
    const auto& key = requirement.key;
    ast::NodeId closureNode;
    for (const auto& closure : input.boundModule.definitions().closureDefinitions()) {
      if (closure.closureKey == key.closure) {
        closureNode = closure.node;
        break;
      }
    }
    const auto site = siteFor(closureNode);
    if (site == zc::none) {
      return BodyCheckingResult(
          rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0));
    }
    auto root = captureRoot(key.target);
    const auto type = captureType(input, key.target, nodeTypes.asPtr());
    if (root == zc::none || type == zc::none) return rejectUnsupported(ZC_ASSERT_NONNULL(site));
    const auto capturedType = ZC_ASSERT_NONNULL(type);
    const auto copyProof = proofs.prove(copyMarker, capturedType);
    if (copyProof.is<marker::MarkerProofInvariantRejected>()) {
      return rejectUnsupported(ZC_ASSERT_NONNULL(site));
    }
    const bool copy = copyProof.is<marker::MarkerProofPositive>();
    const bool writable = mutableCaptureTarget(input, key.target);
    const auto references = captureReferences(input, key);
    bool shared = false;
    bool moves = false;
    bool mutates = false;
    ast::NodeId mutation;
    for (const auto reference : references) {
      const auto access = captureAccess(syntaxTree, reference, calls.asPtr());
      switch (access.use) {
        case CaptureUse::Read:
          break;
        case CaptureUse::SharedBorrow:
          shared = true;
          break;
        case CaptureUse::MutableBorrow:
          mutates = true;
          mutation = access.place;
          break;
        case CaptureUse::Consume:
          if (copy) break;
          ZC_IF_SOME(accessType, typeOf(access.place)) {
            if (proofs.prove(copyMarker, accessType).is<marker::MarkerProofPositive>()) break;
          }
          moves = true;
          break;
      }
    }

    forwardExplicitCaptureUses(input.boundModule, key, closureNode, copy, shared, moves);
    CaptureOrigin origin = CaptureOrigin::Inferred;
    CaptureMode mode = CaptureMode::SharedReference;
    if (copy && !shared) mode = CaptureMode::Copy;
    if (moves) mode = CaptureMode::Move;
    if (mutates) mode = CaptureMode::MutableReference;
    auto placeNode = references.size() == 0 ? closureNode : references[0];
    auto sourceNode = placeNode;
    ZC_IF_SOME(explicitItem, explicitCapture(input, key)) {
      origin = CaptureOrigin::Explicit;
      sourceNode = explicitItem.item;
      const auto syntaxMode = static_cast<ast::CaptureMode>(
          syntaxTree.node(sourceNode).payload.words[ast::kCaptureItemModeWord]);
      if (syntaxMode == ast::CaptureMode::This) return rejectUnsupported(ZC_ASSERT_NONNULL(site));
      if (syntaxMode == ast::CaptureMode::ByRef) {
        if (moves) return rejectUnsupported(ZC_ASSERT_NONNULL(site));
        mode = mutates ? CaptureMode::MutableReference : CaptureMode::SharedReference;
      } else {
        mode = copy ? CaptureMode::Copy : CaptureMode::Move;
      }
    }
    if (mode == CaptureMode::Move) {
      const auto linear = input.standardMarkers.definition(source::core::CoreSemanticRole::Linear);
      const auto linearProof = proofs.prove(linear, capturedType);
      if (linearProof.is<marker::MarkerProofPositive>() ||
          linearProof.is<marker::MarkerProofInvariantRejected>()) {
        return rejectUnsupported(ZC_ASSERT_NONNULL(site));
      }
    }
    if (mutates && !writable) return rejectImmutablePlace(ZC_ASSERT_NONNULL(site), mutation);
    if (mutates && (moves || mode != CaptureMode::MutableReference)) {
      return rejectUnsupported(ZC_ASSERT_NONNULL(site));
    }
    const auto source = parsedModule.spanFor(syntaxTree.node(sourceNode).range);
    if (source == zc::none) return rejectUnsupported(ZC_ASSERT_NONNULL(site));
    captures.add(checked::CaptureFactMap::Entry{
        key.clone(),
        checked::CheckedCaptureFact{
            key.closure.clone(), key.target.clone(),
            checked::CheckedPlaceFact{
                placeNode, zc::mv(ZC_ASSERT_NONNULL(root)), {}, capturedType, writable, true},
            mode, origin, capturedType, ZC_ASSERT_NONNULL(source).clone()},
        {}});
  }
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
