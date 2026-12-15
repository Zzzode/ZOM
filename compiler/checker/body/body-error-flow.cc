// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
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

// True when `node` is the write target of an assignment or increment operator.
bool isWriteTarget(const ast::Tree& tree, NodeId node) {
  const auto parent = tree.parentOf(node);
  if (!tree.contains(parent)) return false;
  const auto& parentSyntax = tree.node(parent);
  if (parentSyntax.kind == ast::SyntaxKind::AssignmentExpr) {
    return node == NodeId(parentSyntax.payload.words[ast::kAssignmentExprLhsWord]);
  }
  if (parentSyntax.kind == ast::SyntaxKind::PostfixExpression) {
    const auto op = static_cast<ast::PostfixOperatorKind>(
        parentSyntax.payload.words[ast::kPostfixExpressionOpWord]);
    if (op == ast::PostfixOperatorKind::Increment || op == ast::PostfixOperatorKind::Decrement) {
      return node == NodeId(parentSyntax.payload.words[ast::kPostfixExpressionOperandWord]);
    }
  }
  if (parentSyntax.kind == ast::SyntaxKind::UnaryExpression) {
    const auto op = static_cast<ast::UnaryOperatorKind>(
        parentSyntax.payload.words[ast::kUnaryExpressionOpWord]);
    if (op == ast::UnaryOperatorKind::PreIncrement || op == ast::UnaryOperatorKind::PreDecrement) {
      return node == NodeId(parentSyntax.payload.words[ast::kUnaryExpressionOperandWord]);
    }
  }
  return false;
}

// Returns the body block word of a callable declaration, or none when the
// node is not a block-bodied callable.
zc::Maybe<NodeId> callableBodyBlock(const ast::Tree& tree, NodeId callable) {
  if (!tree.contains(callable)) return zc::none;
  const auto& syntax = tree.node(callable);
  switch (syntax.kind) {
    case ast::SyntaxKind::FunctionDecl:
      return NodeId(syntax.payload.words[ast::kFunctionDeclBodyWord]);
    case ast::SyntaxKind::MethodDecl:
      return NodeId(syntax.payload.words[ast::kMethodDeclBodyWord]);
    case ast::SyntaxKind::ConstructorDecl:
      return NodeId(syntax.payload.words[ast::kConstructorDeclBodyWord]);
    case ast::SyntaxKind::DestructorDecl:
      return NodeId(syntax.payload.words[ast::kDestructorDeclBodyWord]);
    case ast::SyntaxKind::FunctionExpression:
      return NodeId(syntax.payload.words[ast::kFunctionExpressionBodyWord]);
    case ast::SyntaxKind::LambdaExpression:
      return NodeId(syntax.payload.words[ast::kLambdaExpressionBodyWord]);
    default:
      return zc::none;
  }
}

}  // namespace

void BodyCheckingContext::ensureErrorFlowIndex() {
  if (errorFlowIndexBuilt) return;
  errorFlowIndexBuilt = true;
  // Count pattern leaves per introducer. Destructuring patterns share one
  // declarator across several bindings and must not own a single role slot.
  zc::HashMap<uint32_t, uint32_t> introducerLeaves;
  for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) continue;
    const auto& pattern = site.get<binder::PatternBindingSite>();
    if (!syntaxTree.contains(pattern.introducer)) continue;
    uint32_t leaves = 1;
    ZC_IF_SOME(existing, introducerLeaves.find(pattern.introducer.value)) { leaves = existing + 1; }
    introducerLeaves.upsert(pattern.introducer.value, leaves);
  }
  for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) continue;
    const auto& pattern = site.get<binder::PatternBindingSite>();
    if (!syntaxTree.contains(pattern.introducer)) continue;
    uint32_t count = 0;
    ZC_IF_SOME(found, introducerLeaves.find(pattern.introducer.value)) { count = found; }
    // Index only the unique leaf of an introducer. Destructuring patterns
    // attach several leaves to one declarator; those aliases are not a single
    // unambiguous role carrier and are skipped entirely.
    if (count != 1) continue;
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

  // Only the callable's own body block is a function return tail. A final
  // expression inside a nested `scope`/`unsafe`/block expression is that
  // expression's value, not the enclosing function's return contract.
  const auto closure = enclosingClosure(input, node);
  const auto owner = enclosingBodyOwner(input.boundModule, node);
  zc::Maybe<identity::DefId> callable;
  if (closure != zc::none) {
    callable = closure;
  } else {
    callable = owner;
  }
  if (callable == zc::none) return {};
  // The block's parent must be the callable declaration and this block must be
  // its body word. This excludes nested scope/unsafe/if/loop blocks.
  const auto callableNode = syntaxTree.parentOf(block);
  ZC_IF_SOME(bodyBlock, callableBodyBlock(syntaxTree, callableNode)) {
    if (bodyBlock != block) return {};
  } else {
    return {};
  }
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

zc::Vector<BindingRoleEntry> BodyCheckingContext::snapshotBindingRoles() const {
  zc::Vector<BindingRoleEntry> snapshot;
  for (const auto* it = bindingErrorRoles.begin(); it != bindingErrorRoles.end(); ++it) {
    snapshot.add(BindingRoleEntry{it->key, it->value});
  }
  return snapshot;
}

void BodyCheckingContext::restoreBindingRoles(zc::ArrayPtr<const BindingRoleEntry> snapshot) {
  bindingErrorRoles.clear();
  for (const auto& entry : snapshot) { bindingErrorRoles.upsert(entry.slot, entry.role); }
}

void BodyCheckingContext::intersectBindingRoles(zc::ArrayPtr<const BindingRoleEntry> reference) {
  zc::Vector<BindingRoleEntry> kept;
  for (const auto* it = bindingErrorRoles.begin(); it != bindingErrorRoles.end(); ++it) {
    for (const auto& expected : reference) {
      if (expected.slot == it->key && expected.role.matches(it->value)) {
        kept.add(BindingRoleEntry{it->key, it->value});
        break;
      }
    }
  }
  bindingErrorRoles.clear();
  for (const auto& entry : kept) { bindingErrorRoles.upsert(entry.slot, entry.role); }
}

void BodyCheckingContext::clearLoopVaryingRoles(ast::NodeId loopNode) {
  ast::visitTreePreOrder(syntaxTree, loopNode, [&](NodeId node, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::AssignmentExpr) {
      const NodeId lhs(syntax.payload.words[ast::kAssignmentExprLhsWord]);
      if (syntaxTree.contains(lhs) && syntaxTree.node(lhs).kind == ast::SyntaxKind::IdentExpr) {
        ZC_IF_SOME(binding, resolvedOwnerLocal(input.boundModule.bindings(), lhs)) {
          bindingErrorRoles.erase(binding.index());
        }
      }
    } else if (syntax.kind == ast::SyntaxKind::PostfixExpression) {
      const auto op = static_cast<ast::PostfixOperatorKind>(
          syntax.payload.words[ast::kPostfixExpressionOpWord]);
      if (op == ast::PostfixOperatorKind::Increment || op == ast::PostfixOperatorKind::Decrement) {
        const NodeId operand(syntax.payload.words[ast::kPostfixExpressionOperandWord]);
        if (syntaxTree.contains(operand) &&
            syntaxTree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
          ZC_IF_SOME(binding, resolvedOwnerLocal(input.boundModule.bindings(), operand)) {
            bindingErrorRoles.erase(binding.index());
          }
        }
      }
    } else if (syntax.kind == ast::SyntaxKind::UnaryExpression) {
      const auto op =
          static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
      if (op == ast::UnaryOperatorKind::PreIncrement ||
          op == ast::UnaryOperatorKind::PreDecrement) {
        const NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
        if (syntaxTree.contains(operand) &&
            syntaxTree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
          ZC_IF_SOME(binding, resolvedOwnerLocal(input.boundModule.bindings(), operand)) {
            bindingErrorRoles.erase(binding.index());
          }
        }
      }
    }
  });
}

CheckOutcome BodyCheckingContext::checkIfStatementFlow(ast::NodeId node) {
  const auto& syntax = syntaxTree.node(node);
  const NodeId cond(syntax.payload.words[ast::kIfStmtCondWord]);
  const NodeId thenStmt(syntax.payload.words[ast::kIfStmtThenStmtWord]);
  const NodeId elseStmt(syntax.payload.words[ast::kIfStmtElseStmtWord]);
  if (syntaxTree.contains(cond)) {
    if (auto outcome = checkNode(cond); !outcome.matched()) return outcome;
  }
  // Snapshot after the condition so condition-local writes are part of `pre`.
  const auto pre = snapshotBindingRoles();
  if (syntaxTree.contains(thenStmt)) {
    if (auto outcome = checkNode(thenStmt); !outcome.matched()) return outcome;
  }
  const auto thenOut = snapshotBindingRoles();
  restoreBindingRoles(pre.asPtr());
  if (syntaxTree.contains(elseStmt)) {
    if (auto outcome = checkNode(elseStmt); !outcome.matched()) return outcome;
    const auto elseOut = snapshotBindingRoles();
    // The join keeps only roles present and identical on both outgoing edges.
    zc::Vector<BindingRoleEntry> joined;
    for (const auto& thenEntry : thenOut) {
      for (const auto& elseEntry : elseOut) {
        if (thenEntry.slot == elseEntry.slot && thenEntry.role.matches(elseEntry.role)) {
          joined.add(thenEntry);
        }
      }
    }
    restoreBindingRoles(joined.asPtr());
  } else {
    // No else: the implicit edge carries `pre`, so intersect then with pre.
    restoreBindingRoles(pre.asPtr());
    intersectBindingRoles(thenOut.asPtr());
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkLoopFlow(ast::NodeId node) {
  // Clear loop-varying roles first, then snapshot. The snapshot therefore
  // excludes locals assigned anywhere in the loop, so a role re-created by a
  // body assignment (including after a `break` path) cannot survive the
  // post-loop intersection.
  clearLoopVaryingRoles(node);
  const auto pre = snapshotBindingRoles();
  if (auto outcome = checkChildren(node); !outcome.matched()) return outcome;
  // Intersect the post-loop map (current) with the cleared pre-loop snapshot.
  intersectBindingRoles(pre.asPtr());
  return {};
}

CheckOutcome BodyCheckingContext::checkConditionalExprFlow(NodeId node, TypeHint expectedType) {
  const auto& syntax = syntaxTree.node(node);
  const NodeId cond(syntax.payload.words[ast::kConditionalExprCondWord]);
  const NodeId thenExpr(syntax.payload.words[ast::kConditionalExprThenExprWord]);
  const NodeId elseExpr(syntax.payload.words[ast::kConditionalExprElseExprWord]);
  // The condition is always evaluated; the generic path checks it as a node.
  if (syntaxTree.contains(cond)) {
    if (auto outcome = checkNode(cond); !outcome.matched()) return outcome;
  }
  const auto pre = snapshotBindingRoles();
  if (syntaxTree.contains(thenExpr)) {
    if (auto outcome = checkExpr(thenExpr, expectedType); !outcome.matched()) return outcome;
  }
  const auto thenOut = snapshotBindingRoles();
  restoreBindingRoles(pre.asPtr());
  if (syntaxTree.contains(elseExpr)) {
    if (auto outcome = checkExpr(elseExpr, expectedType); !outcome.matched()) return outcome;
    const auto elseOut = snapshotBindingRoles();
    zc::Vector<BindingRoleEntry> joined;
    for (const auto& thenEntry : thenOut) {
      for (const auto& elseEntry : elseOut) {
        if (thenEntry.slot == elseEntry.slot && thenEntry.role.matches(elseEntry.role)) {
          joined.add(thenEntry);
        }
      }
    }
    restoreBindingRoles(joined.asPtr());
  } else {
    restoreBindingRoles(pre.asPtr());
    intersectBindingRoles(thenOut.asPtr());
  }
  return {};
}

void BodyCheckingContext::noteErrorUnionFlow(const BodyProductionSite& site, NodeId node,
                                             const TypeHint& producedType) {
  ensureErrorFlowIndex();
  const auto& syntax = syntaxTree.node(node);
  const auto span = site.key.sourceSpan.clone();

  switch (syntax.kind) {
    case ast::SyntaxKind::IdentExpr: {
      // A write target is a place, not a value read: never publish a
      // BindingFlow role on an assignment/increment LHS identifier.
      if (isWriteTarget(syntaxTree, node)) break;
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
    case ast::SyntaxKind::ScopeExpression:
    case ast::SyntaxKind::UnsafeBlockExpr: {
      // A scope/unsafe block is a transparent value boundary: its tail role
      // flows onto the block expression when the produced type matches.
      const uint32_t bodyWord = syntax.kind == ast::SyntaxKind::ScopeExpression
                                    ? ast::kScopeExpressionBodyWord
                                    : ast::kUnsafeBlockExprBodyWord;
      const NodeId body(syntax.payload.words[bodyWord]);
      const NodeId tail = syntaxTree.blockTailExpression(body);
      if (syntaxTree.contains(tail)) {
        ZC_IF_SOME(role, errorRoleForNode(tail)) {
          if (producedType == role.valueType) {
            publishShape(errorUnionShapes, node, role, ErrorUnionShapeOrigin::Coercion, span);
          }
        }
      }
      break;
    }
    case ast::SyntaxKind::ConditionalExpr: {
      const NodeId thenExpr(syntax.payload.words[ast::kConditionalExprThenExprWord]);
      const NodeId elseExpr(syntax.payload.words[ast::kConditionalExprElseExprWord]);
      ZC_IF_SOME(thenRole, errorRoleForNode(thenExpr)) {
        ZC_IF_SOME(elseRole, errorRoleForNode(elseExpr)) {
          // Require identical triples and an exact produced-type match rather
          // than overwriting the role's canonical value type.
          if (thenRole.matches(elseRole) &&
              (producedType == zc::none || producedType == thenRole.valueType)) {
            publishShape(errorUnionShapes, node, thenRole, ErrorUnionShapeOrigin::ControlFlowJoin,
                         span);
          }
        }
      }
      break;
    }
    case ast::SyntaxKind::MatchExpr: {
      const uint32_t armsFirst = syntax.payload.words[ast::kMatchExprArmsFirstWord];
      const uint32_t armCount = syntax.payload.words[ast::kMatchExprArmsSizeWord];
      const ast::NodeList armList{armsFirst, armCount};
      // `armsFirst` is a list-storage offset, not a NodeId; validate the
      // NodeList the same way body-match.cc does.
      if (!syntaxTree.contains(armList)) break;
      zc::Maybe<ErrorUnionRole> joined;
      bool allMatched = true;
      for (const auto arm : syntaxTree.list(armList)) {
        if (!syntaxTree.contains(arm)) {
          allMatched = false;
          continue;
        }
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
        const auto role = ZC_ASSERT_NONNULL(joined);
        if (producedType == zc::none || producedType == role.valueType) {
          publishShape(errorUnionShapes, node, role, ErrorUnionShapeOrigin::ControlFlowJoin, span);
        }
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

  // A plain assignment updates or clears the target role. A compound
  // assignment (`+=`, ...) reads and writes the place, so its role is not a
  // single unambiguous incoming role and must be cleared.
  if (syntax.kind == ast::SyntaxKind::AssignmentExpr) {
    const auto op =
        static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]);
    const NodeId lhs(syntax.payload.words[ast::kAssignmentExprLhsWord]);
    const NodeId rhs(syntax.payload.words[ast::kAssignmentExprRhsWord]);
    if (syntaxTree.contains(lhs) && syntaxTree.node(lhs).kind == ast::SyntaxKind::IdentExpr) {
      ZC_IF_SOME(binding, resolvedOwnerLocal(input.boundModule.bindings(), lhs)) {
        const auto slot = binding.index();
        if (op != ast::AssignmentOperatorKind::Assign) {
          bindingErrorRoles.erase(slot);
        } else {
          const auto rhsRole = errorRoleForNode(rhs);
          if (rhsRole == zc::none) {
            bindingErrorRoles.erase(slot);
          } else {
            const ErrorUnionRole& role = ZC_ASSERT_NONNULL(rhsRole);
            ZC_IF_SOME(current, bindingErrorRoles.find(slot)) {
              if (!current.matches(role)) bindingErrorRoles.erase(slot);
            } else {
              bindingErrorRoles.upsert(slot, role);
            }
          }
        }
      }
    }
  }
}

}  // namespace zomlang::compiler::checker::body::detail
