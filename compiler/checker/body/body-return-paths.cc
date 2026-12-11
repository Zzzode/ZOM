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
using ast::NodeList;
using ast::SyntaxKind;

NodeId callableBlock(const ast::Node& node) {
  switch (node.kind) {
    case SyntaxKind::FunctionDecl:
      if (static_cast<ast::FunctionBodyForm>(node.payload.words[ast::kFunctionDeclBodyFormWord]) !=
          ast::FunctionBodyForm::Block) {
        return {};
      }
      return NodeId(node.payload.words[ast::kFunctionDeclBodyWord]);
    case SyntaxKind::MethodDecl:
      return NodeId(node.payload.words[ast::kMethodDeclBodyWord]);
    case SyntaxKind::FunctionExpression:
      return NodeId(node.payload.words[ast::kFunctionExpressionBodyWord]);
    case SyntaxKind::LambdaExpression:
      return NodeId(node.payload.words[ast::kLambdaExpressionBodyWord]);
    default:
      return {};
  }
}

struct ExitTarget final {
  NodeId statement;
  bool hasBreak = false;
  bool hasContinue = false;
};

// A transfer only affects its bound target. Unreachable statements cannot
// introduce an exit.
class ReturnPaths final {
public:
  ReturnPaths(const BodyCheckingInput& input, zc::ArrayPtr<const size_t> typeIndex,
              zc::ArrayPtr<const checked::NodeTypeMap::Entry> types)
      : input(input), tree(input.boundModule.tree()), typeIndex(typeIndex), types(types) {}

  NodeId missingValue(NodeId block) {
    const bool fallsThrough = reachesEnd(block);
    if (bareReturn) return bareReturn;
    return fallsThrough ? block : NodeId{};
  }

private:
  bool evaluatesNormally(NodeId expression) const {
    if (!tree.contains(expression)) return true;
    const auto index = typeIndex[expression.value - 1];
    return index == 0 || primitiveKindOf(input.semanticTypes, types[index - 1].value) !=
                             type::semantic::PrimitiveKind::Never;
  }

  NodeId child(NodeId parent, uint32_t word) const {
    return NodeId(tree.node(parent).payload.words[word]);
  }

  void transfer(NodeId node) {
    for (const auto& fact : input.boundModule.bindings().controlTransfers()) {
      if (fact.node != node) continue;
      NodeId explicitTarget;
      const bool explicitLabel = fact.target.is<binder::ExplicitLabelControlTarget>();
      if (explicitLabel) {
        const auto& labelId = fact.target.get<binder::ExplicitLabelControlTarget>().label;
        for (const auto& label : input.boundModule.bindings().labels()) {
          if (label.identity != labelId) continue;
          explicitTarget = label.statement;
          while (tree.contains(explicitTarget) &&
                 tree.node(explicitTarget).kind == SyntaxKind::LabeledStatement) {
            explicitTarget = child(explicitTarget, ast::kLabeledStatementStatementWord);
          }
          break;
        }
      }
      const bool matchTarget = fact.target.is<binder::MatchControlTarget>();
      for (size_t remaining = targets.size(); remaining > 0; --remaining) {
        auto& target = targets[remaining - 1];
        const bool isMatch = tree.node(target.statement).kind == SyntaxKind::MatchStmt;
        if (explicitLabel ? target.statement != explicitTarget : isMatch != matchTarget) continue;
        if (fact.kind == binder::ControlTransferKind::Break) {
          target.hasBreak = true;
        } else {
          target.hasContinue = true;
        }
        return;
      }
    }
  }

  bool match(NodeId node) {
    if (!reachesEnd(child(node, ast::kMatchStmtScrutineeWord))) return false;
    const auto& words = tree.node(node).payload.words;
    const NodeList arms{words[ast::kMatchStmtArmsFirstWord], words[ast::kMatchStmtArmsSizeWord]};
    targets.add(ExitTarget{node});
    bool reachesJoin = false;
    // Match exhaustiveness has already been checked by the body checker.
    for (const auto arm : tree.list(arms)) {
      reachesJoin |= reachesEnd(child(arm, ast::kMatchArmStmtGuardWord)) &&
                     reachesEnd(child(arm, ast::kMatchArmStmtBodyWord));
    }
    reachesJoin |= targets.back().hasBreak;
    targets.removeLast();
    return reachesJoin;
  }

  bool loop(NodeId node, NodeId condition, NodeId body) {
    const bool postTest = tree.node(node).kind == SyntaxKind::DoWhileStatement;
    if (!postTest && !reachesEnd(condition)) return false;
    const bool hasConditionExit =
        tree.contains(condition) &&
        (tree.node(condition).kind != SyntaxKind::BoolLiteral ||
         tree.node(condition).payload.words[ast::kBoolLiteralValueWord] == 0);
    targets.add(ExitTarget{node});
    const bool finishesBody = reachesEnd(body);
    const auto target = targets.back();
    targets.removeLast();
    if (postTest) {
      const bool finishesCondition = (finishesBody || target.hasContinue) && reachesEnd(condition);
      return target.hasBreak || (hasConditionExit && finishesCondition);
    }
    return target.hasBreak || hasConditionExit;
  }

  bool sequenceReachesEnd(NodeList items) {
    for (const auto item : tree.list(items)) {
      if (!reachesEnd(item)) return false;
    }
    return true;
  }

  bool alternativesReachEnd(NodeId condition, NodeId first, NodeId second) {
    if (!reachesEnd(condition)) return false;
    const bool firstReachesEnd = reachesEnd(first);
    const bool secondReachesEnd = reachesEnd(second);
    return firstReachesEnd || secondReachesEnd;
  }

  bool eagerExpressionReachesEnd(NodeId node, const ast::Node& syntax) {
    bool evaluatesOperands = true;
    ast::visitChildNodeIds(tree, syntax, [&](NodeId operand) {
      if (evaluatesOperands) evaluatesOperands = reachesEnd(operand);
    });
    return evaluatesOperands && evaluatesNormally(node);
  }

  bool reachesEnd(NodeId node) {
    if (!tree.contains(node)) return true;
    const auto& syntax = tree.node(node);
    const auto& words = syntax.payload.words;
    switch (syntax.kind) {
      case SyntaxKind::BlockStmt:
        return sequenceReachesEnd(
            {words[ast::kBlockStmtStmtsFirstWord], words[ast::kBlockStmtStmtsSizeWord]});
      case SyntaxKind::LetStmt:
        return reachesEnd(child(node, ast::kLetStmtDeclarationsWord));
      case SyntaxKind::VariableDeclaratorList:
        return sequenceReachesEnd({words[ast::kVariableDeclaratorListDeclsFirstWord],
                                   words[ast::kVariableDeclaratorListDeclsSizeWord]});
      case SyntaxKind::VariableDeclarator:
        return reachesEnd(child(node, ast::kVariableDeclaratorInitWord));
      case SyntaxKind::StatementListItem:
        return reachesEnd(child(node, ast::kStatementListItemItemWord));
      case SyntaxKind::ReturnStmt: {
        const auto value = child(node, ast::kReturnStmtValueWord);
        if (tree.contains(value)) {
          reachesEnd(value);
        } else if (!bareReturn) {
          bareReturn = node;
        }
        return false;
      }
      case SyntaxKind::BreakStmt:
      case SyntaxKind::ContinueStatement:
        transfer(node);
        return false;
      case SyntaxKind::IfStmt:
        return alternativesReachEnd(child(node, ast::kIfStmtCondWord),
                                    child(node, ast::kIfStmtThenStmtWord),
                                    child(node, ast::kIfStmtElseStmtWord));
      case SyntaxKind::LabeledStatement:
        return reachesEnd(child(node, ast::kLabeledStatementStatementWord));
      case SyntaxKind::MatchStmt:
        return match(node);
      case SyntaxKind::WhileStmt:
        return loop(node, child(node, ast::kWhileStmtCondWord),
                    child(node, ast::kWhileStmtBodyWord));
      case SyntaxKind::DoWhileStatement:
        return loop(node, child(node, ast::kDoWhileStatementCondWord),
                    child(node, ast::kDoWhileStatementBodyWord));
      case SyntaxKind::ForStmt:
        return reachesEnd(child(node, ast::kForStmtInitWord)) &&
               loop(node, child(node, ast::kForStmtCondWord), child(node, ast::kForStmtBodyWord));
      case SyntaxKind::ForInStatement:
        if (!reachesEnd(child(node, ast::kForInStatementExpressionWord))) return false;
        targets.add(ExitTarget{node});
        reachesEnd(child(node, ast::kForInStatementBodyWord));
        targets.removeLast();
        return true;
      case SyntaxKind::ExpressionStatement:
        return reachesEnd(child(node, ast::kExpressionStatementExpressionWord));
      case SyntaxKind::UnsafeBlockExpr:
        return reachesEnd(child(node, ast::kUnsafeBlockExprBodyWord));
      case SyntaxKind::ScopeExpression:
        return reachesEnd(child(node, ast::kScopeExpressionBodyWord));
      case SyntaxKind::ConditionalExpr:
        return alternativesReachEnd(child(node, ast::kConditionalExprCondWord),
                                    child(node, ast::kConditionalExprThenExprWord),
                                    child(node, ast::kConditionalExprElseExprWord));
      case SyntaxKind::MatchExpr: {
        if (!reachesEnd(child(node, ast::kMatchExprScrutineeWord))) return false;
        const NodeList arms{words[ast::kMatchExprArmsFirstWord],
                            words[ast::kMatchExprArmsSizeWord]};
        bool reachesJoin = false;
        for (const auto arm : tree.list(arms)) {
          reachesJoin |= reachesEnd(child(arm, ast::kMatchArmExprGuardWord)) &&
                         reachesEnd(child(arm, ast::kMatchArmExprBodyWord));
        }
        return reachesJoin;
      }
      case SyntaxKind::BinaryExpr: {
        const auto operation = static_cast<ast::BinaryOperatorKind>(words[ast::kBinaryExprOpWord]);
        if (operation != ast::BinaryOperatorKind::LogAnd &&
            operation != ast::BinaryOperatorKind::LogOr) {
          return eagerExpressionReachesEnd(node, syntax);
        }
        if (!reachesEnd(child(node, ast::kBinaryExprLhsWord))) return false;
        reachesEnd(child(node, ast::kBinaryExprRhsWord));
        return evaluatesNormally(node);
      }
      case SyntaxKind::AssignmentExpr:
      case SyntaxKind::ArrayLiteral:
      case SyntaxKind::CallExpression:
      case SyntaxKind::CastExpression:
      case SyntaxKind::IndexExpression:
      case SyntaxKind::MemberExpression:
      case SyntaxKind::ObjectProperty:
      case SyntaxKind::PostfixExpression:
      case SyntaxKind::StructLiteralExpr:
      case SyntaxKind::TupleLiteral:
      case SyntaxKind::UnaryExpression:
        return eagerExpressionReachesEnd(node, syntax);
      default:
        return evaluatesNormally(node);
    }
  }

  const BodyCheckingInput& input;
  const ast::Tree& tree;
  zc::ArrayPtr<const size_t> typeIndex;
  zc::ArrayPtr<const checked::NodeTypeMap::Entry> types;
  zc::Vector<ExitTarget> targets;
  NodeId bareReturn;
};

}  // namespace

CheckOutcome BodyCheckingContext::checkReturnPaths() {
  const auto unit = internPrimitiveKind(input, type::semantic::PrimitiveKind::Unit);
  if (unit == zc::none) {
    return BodyCheckingResult(
        rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0));
  }
  CheckOutcome outcome;
  ast::visitTreePreOrder(syntaxTree, syntaxTree.root(), [&](NodeId node, const ast::Node& syntax) {
    if (!outcome.matched()) return;
    const auto body = callableBlock(syntax);
    if (!syntaxTree.contains(body) || syntaxTree.node(body).kind != SyntaxKind::BlockStmt) return;
    const auto owner = enclosingBodyOwner(input.boundModule, body);
    if (owner == zc::none) return;
    const auto closure = input.boundModule.definitions().closureDefinitionAt(node);
    const auto result =
        callableSuccess(input.signatureFacts, closure.orDefault(ZC_ASSERT_NONNULL(owner)));
    if (result == zc::none || result == unit) return;
    const auto failure =
        ReturnPaths(input, nodeTypeIndex.asPtr(), nodeTypes.asPtr()).missingValue(body);
    if (!failure) return;

    const auto ownerOrdinal = definitionPreorder(input.boundModule, ZC_ASSERT_NONNULL(owner));
    auto span = parsedModule.spanFor(syntaxTree.node(failure).range);
    if (span == zc::none || ownerOrdinal == zc::none) {
      outcome = BodyCheckingResult(rejectInvariant(signature::CheckerInvariantKind::InvalidFact,
                                                   module, 0, ZC_ASSERT_NONNULL(owner), failure));
      return;
    }
    uint32_t ordinal = 0;
    uint32_t failureOrdinal = 0;
    ast::visitTreePreOrder(syntaxTree, syntaxTree.root(), [&](NodeId current, const ast::Node&) {
      if (current == failure) failureOrdinal = ordinal;
      ++ordinal;
    });
    const BodyProductionSite site{
        failure,
        checked::CheckedNodeKey{static_cast<uint32_t>(syntaxTree.node(failure).kind),
                                failureOrdinal, zc::mv(ZC_ASSERT_NONNULL(span))},
        CheckedFactGroup::NodeType, BodyProductionKind::Unsupported};
    outcome = BodyCheckingResult(
        attachRecoveryLedger(rejectTypeMismatch(site, ZC_ASSERT_NONNULL(ownerOrdinal),
                                                ZC_ASSERT_NONNULL(result), ZC_ASSERT_NONNULL(unit)),
                             input, factStoreBrands));
  });
  return outcome;
}

}  // namespace zomlang::compiler::checker::body::detail
