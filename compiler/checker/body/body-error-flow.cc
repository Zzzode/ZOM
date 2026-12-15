// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

using ast::NodeId;
using checked::ErrorUnionShapeFact;
using checked::ErrorUnionShapeOrigin;
using identity::SourceSpan;

// Copies the role triple carried by the shape fact keyed at `node`.
zc::Maybe<ErrorUnionRole> roleForShape(
    zc::ArrayPtr<const checked::ErrorUnionShapeFactMap::Entry> shapes, NodeId node) {
  ZC_IF_SOME(entry, factEntry(shapes, node)) {
    const auto& fact = entry.value;
    return ErrorUnionRole{fact.valueType, fact.successType, fact.residualType};
  }
  return zc::none;
}

// Appends a shape fact unless the node already carries one. A node is checked
// once, but the call rail publishes the RaisingCall shape inside synthesis, so
// the flow rail must never duplicate that key.
void publishShape(zc::Vector<checked::ErrorUnionShapeFactMap::Entry>& shapes, NodeId node,
                  const ErrorUnionRole& role, ErrorUnionShapeOrigin origin,
                  const SourceSpan& span) {
  for (const auto& entry : shapes) {
    if (entry.key == node) return;
  }
  shapes.add(checked::ErrorUnionShapeFactMap::Entry{
      node,
      ErrorUnionShapeFact{node, role.valueType, role.successType, role.residualType, origin,
                          span.clone()},
      zc::Array<uint8_t>()});
}

}  // namespace

void BodyCheckingContext::ensureErrorFlowIndex() {
  if (errorFlowIndexBuilt) return;
  errorFlowIndexBuilt = true;
  for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) continue;
    const auto& pattern = site.get<binder::PatternBindingSite>();
    if (!syntaxTree.contains(pattern.introducer)) continue;
    // Destructuring patterns create several leaves sharing one introducer; an
    // upsert keeps the index valid. Role flow only applies to simple
    // identifier initializers, which carry one unambiguous binding.
    declaratorBindingSlots.upsert(pattern.introducer.value, local.binding.index());
  }
}

zc::Maybe<ErrorUnionRole> BodyCheckingContext::errorRoleForNode(NodeId node) const {
  return roleForShape(errorUnionShapes.asPtr(), node);
}

bool BodyCheckingContext::returnContractAccepts(identity::DefId callable,
                                                identity::SemanticTypeId actual,
                                                NodeId valueNode) const {
  const auto success = callableSuccess(input.signatureFacts, callable);
  if (success == zc::none) return false;
  if (actual == ZC_ASSERT_NONNULL(success)) return true;
  const auto raises = callableRaises(input.signatureFacts, callable);
  if (raises == zc::none) return false;
  // A direct residual error value, or one alternative of a declared residual
  // union, is a legal return of a raising callable.
  if (residualAcceptedByRaises(input, actual, ZC_ASSERT_NONNULL(raises))) return true;
  // A value carrying a matching error-union role (`T | E`) is legal when its
  // success component is the callable result and its residual is accepted.
  ZC_IF_SOME(role, errorRoleForNode(valueNode)) {
    if (role.valueType == actual && role.successType == ZC_ASSERT_NONNULL(success) &&
        residualAcceptedByRaises(input, role.residualType, ZC_ASSERT_NONNULL(raises))) {
      return true;
    }
  }
  return false;
}

CheckOutcome BodyCheckingContext::checkTailReturn(const BodyProductionSite& site,
                                                  const TypeHint& producedType) {
  const auto node = site.node;
  const auto expressionStatement = syntaxTree.parentOf(node);
  if (!syntaxTree.contains(expressionStatement) ||
      syntaxTree.node(expressionStatement).kind != ast::SyntaxKind::ExpressionStatement) {
    return {};
  }
  const auto listItem = syntaxTree.parentOf(expressionStatement);
  if (!syntaxTree.contains(listItem) ||
      syntaxTree.node(listItem).kind != ast::SyntaxKind::StatementListItem) {
    return {};
  }
  const auto block = syntaxTree.parentOf(listItem);
  if (!syntaxTree.contains(block) || syntaxTree.node(block).kind != ast::SyntaxKind::BlockStmt) {
    return {};
  }
  if (syntaxTree.blockTailExpression(block) != node) return {};

  const auto closure = enclosingClosure(input, node);
  const auto owner = enclosingBodyOwner(input.boundModule, node);
  zc::Maybe<identity::DefId> callable;
  if (closure != zc::none) {
    callable = closure;
  } else {
    callable = owner;
  }
  if (callable == zc::none) return {};
  // Only raising callables gain the relaxed tail contract in this slice.
  // Non-raises callables keep the historical checker behavior.
  if (callableRaises(input.signatureFacts, ZC_ASSERT_NONNULL(callable)) == zc::none) { return {}; }
  if (producedType == zc::none) return {};
  const auto actual = ZC_ASSERT_NONNULL(producedType);
  if (returnContractAccepts(ZC_ASSERT_NONNULL(callable), actual, node)) return {};

  const auto expected = callableSuccess(input.signatureFacts, ZC_ASSERT_NONNULL(callable));
  const auto ownerOrdinal = definitionPreorder(input.boundModule, ZC_ASSERT_NONNULL(callable));
  if (expected == zc::none || ownerOrdinal == zc::none) return rejectUnsupported(site);
  return BodyCheckingResult(
      attachRecoveryLedger(rejectTypeMismatch(site, ZC_ASSERT_NONNULL(ownerOrdinal),
                                              ZC_ASSERT_NONNULL(expected), actual),
                           input, factStoreBrands));
}

void BodyCheckingContext::noteErrorUnionFlow(const BodyProductionSite& site, NodeId node,
                                             const TypeHint& producedType) {
  ensureErrorFlowIndex();
  const auto& syntax = syntaxTree.node(node);
  const auto span = site.key.sourceSpan.clone();

  switch (syntax.kind) {
    case ast::SyntaxKind::IdentExpr: {
      // A local read inherits the binding's unambiguous role. Parameters and
      // unresolved identifiers have no role and therefore stay ordinary.
      ZC_IF_SOME(binding, resolvedOwnerLocal(input.boundModule.bindings(), node)) {
        ZC_IF_SOME(role, bindingErrorRoles.find(binding.index())) {
          publishShape(errorUnionShapes, node, role, ErrorUnionShapeOrigin::BindingFlow, span);
        }
      }
      break;
    }
    case ast::SyntaxKind::CastExpression: {
      // A checked conversion preserves the role only when it keeps the exact
      // canonical union value type and decomposition.
      const NodeId operand(syntax.payload.words[ast::kCastExpressionExprWord]);
      ZC_IF_SOME(role, errorRoleForNode(operand)) {
        if (producedType == role.valueType) {
          publishShape(errorUnionShapes, node, role, ErrorUnionShapeOrigin::Coercion, span);
        }
      }
      break;
    }
    case ast::SyntaxKind::ConditionalExpr: {
      const NodeId thenExpr(syntax.payload.words[ast::kConditionalExprThenExprWord]);
      const NodeId elseExpr(syntax.payload.words[ast::kConditionalExprElseExprWord]);
      ZC_IF_SOME(thenRole, errorRoleForNode(thenExpr)) {
        ZC_IF_SOME(elseRole, errorRoleForNode(elseExpr)) {
          if (thenRole.matches(elseRole)) {
            auto joined = thenRole;
            if (producedType != zc::none) joined.valueType = ZC_ASSERT_NONNULL(producedType);
            publishShape(errorUnionShapes, node, joined, ErrorUnionShapeOrigin::ControlFlowJoin,
                         span);
          }
        }
      }
      break;
    }
    case ast::SyntaxKind::MatchExpr: {
      const ast::NodeList arms{syntax.payload.words[ast::kMatchExprArmsFirstWord],
                               syntax.payload.words[ast::kMatchExprArmsSizeWord]};
      zc::Maybe<ErrorUnionRole> joined;
      bool allMatched = true;
      for (const auto arm : syntaxTree.list(arms)) {
        const NodeId body(syntaxTree.node(arm).payload.words[ast::kMatchArmExprBodyWord]);
        ZC_IF_SOME(role, errorRoleForNode(body)) {
          if (joined == zc::none) {
            joined = role;
          } else if (!ZC_ASSERT_NONNULL(joined).matches(role)) {
            allMatched = false;
          }
        } else {
          allMatched = false;
        }
      }
      if (allMatched && joined != zc::none) {
        auto role = ZC_ASSERT_NONNULL(joined);
        if (producedType != zc::none) role.valueType = ZC_ASSERT_NONNULL(producedType);
        publishShape(errorUnionShapes, node, role, ErrorUnionShapeOrigin::ControlFlowJoin, span);
      }
      break;
    }
    default:
      break;
  }

  // A `let x = <init>` declarator initializer establishes the binding role.
  const auto parent = syntaxTree.parentOf(node);
  if (syntaxTree.contains(parent) &&
      syntaxTree.node(parent).kind == ast::SyntaxKind::VariableDeclarator) {
    const NodeId initializer(
        syntaxTree.node(parent).payload.words[ast::kVariableDeclaratorInitWord]);
    if (initializer == node) {
      ZC_IF_SOME(slot, declaratorBindingSlots.find(parent.value)) {
        ZC_IF_SOME(role, errorRoleForNode(node)) {
          bindingErrorRoles.upsert(slot, role);
        } else {
          bindingErrorRoles.erase(slot);
        }
      }
    }
  }

  // A single explicit assignment updates or clears the target role. A write of
  // an ordinary value or a differently shaped union removes the role so a later
  // `?!` / `!!` reports the registered non-union diagnostic.
  if (syntax.kind == ast::SyntaxKind::AssignmentExpr) {
    const NodeId lhs(syntax.payload.words[ast::kAssignmentExprLhsWord]);
    const NodeId rhs(syntax.payload.words[ast::kAssignmentExprRhsWord]);
    if (syntaxTree.contains(lhs) && syntaxTree.node(lhs).kind == ast::SyntaxKind::IdentExpr) {
      ZC_IF_SOME(binding, resolvedOwnerLocal(input.boundModule.bindings(), lhs)) {
        const auto slot = binding.index();
        ZC_IF_SOME(role, errorRoleForNode(rhs)) {
          // A write preserves the role only when it is the single unambiguous
          // role. A different decomposition clears it so later operators fail.
          ZC_IF_SOME(current, bindingErrorRoles.find(slot)) {
            if (!current.matches(role)) { bindingErrorRoles.erase(slot); }
          } else {
            bindingErrorRoles.upsert(slot, role);
          }
        } else {
          bindingErrorRoles.erase(slot);
        }
      }
    }
  }
}

}  // namespace zomlang::compiler::checker::body::detail
