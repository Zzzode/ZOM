// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape-internal.h"

namespace zomlang::compiler::hir::detail {

namespace {

bool isLoopComparisonOperand(const ast::Tree& tree, ast::NodeId operand) {
  if (!tree.contains(operand)) return false;
  const auto& node = tree.node(operand);
  if (node.kind == ast::SyntaxKind::IdentExpr || isScalarLiteral(node.kind)) return true;
  if (node.kind != ast::SyntaxKind::BinaryExpr ||
      !isArithmeticBinaryOperator(
          static_cast<ast::BinaryOperatorKind>(node.payload.words[ast::kBinaryExprOpWord]))) {
    return false;
  }
  return isLoopComparisonOperand(tree, ast::NodeId(node.payload.words[ast::kBinaryExprLhsWord])) &&
         isLoopComparisonOperand(tree, ast::NodeId(node.payload.words[ast::kBinaryExprRhsWord]));
}

// Structurally admits one for-loop accumulator body write: an
// `<ident> = <binary>;` assignment whose binary operands are leaves
// (identifier or scalar literal), with at least one identifier. The builder
// resolves which local each operand names; the shape only records the
// structure. This mirrors the surface-admission loop-body write contract for
// the binary-value case.
bool isAccumulatorBodyWrite(const ast::Tree& tree, ast::NodeId statement) {
  auto item = statementItem(tree, statement);
  if (item == zc::none) return false;
  ast::NodeId writeStmt;
  ZC_IF_SOME(value, item) { writeStmt = value; }
  if (tree.node(writeStmt).kind != ast::SyntaxKind::ExpressionStatement) return false;
  const ast::NodeId assignment(
      tree.node(writeStmt).payload.words[ast::kExpressionStatementExpressionWord]);
  if (!tree.contains(assignment) || tree.node(assignment).kind != ast::SyntaxKind::AssignmentExpr ||
      static_cast<ast::AssignmentOperatorKind>(
          tree.node(assignment).payload.words[ast::kAssignmentExprOpWord]) !=
          ast::AssignmentOperatorKind::Assign) {
    return false;
  }
  const ast::NodeId target(tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(tree.node(assignment).payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || !tree.contains(value) ||
      tree.node(target).kind != ast::SyntaxKind::IdentExpr ||
      tree.node(value).kind != ast::SyntaxKind::BinaryExpr) {
    return false;
  }
  const ast::NodeId left(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return false;
  auto isLeaf = [&](ast::NodeId operand) {
    return tree.node(operand).kind == ast::SyntaxKind::IdentExpr ||
           isScalarLiteral(tree.node(operand).kind);
  };
  const bool leftIdent = tree.node(left).kind == ast::SyntaxKind::IdentExpr;
  const bool rightIdent = tree.node(right).kind == ast::SyntaxKind::IdentExpr;
  return isLeaf(left) && isLeaf(right) && (leftIdent || rightIdent);
}

// One if-guarded `break;` loop-body statement: `if (<cond>) { break; }` with no
// else branch. Returns the condition comparison AST node when the statement
// matches, so the caller can carry it for the builder.
zc::Maybe<ast::NodeId> accumulatorGuardedBreakCondition(const ast::Tree& tree,
                                                        ast::NodeId statement) {
  auto item = statementItem(tree, statement);
  if (item == zc::none) return zc::none;
  ast::NodeId stmt;
  ZC_IF_SOME(value, item) { stmt = value; }
  if (tree.node(stmt).kind != ast::SyntaxKind::IfStmt) return zc::none;
  const auto& ifNode = tree.node(stmt);
  if (ifNode.payload.words[ast::kIfStmtElseStmtWord] != 0) return zc::none;
  const ast::NodeId cond(ifNode.payload.words[ast::kIfStmtCondWord]);
  const ast::NodeId thenStmt(ifNode.payload.words[ast::kIfStmtThenStmtWord]);
  if (!tree.contains(cond) || tree.node(cond).kind != ast::SyntaxKind::BinaryExpr ||
      !tree.contains(thenStmt) || tree.node(thenStmt).kind != ast::SyntaxKind::BlockStmt) {
    return zc::none;
  }
  const ast::NodeId condLeft(tree.node(cond).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId condRight(tree.node(cond).payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(condLeft) || !tree.contains(condRight)) return zc::none;
  const bool condLeftIdent = tree.node(condLeft).kind == ast::SyntaxKind::IdentExpr;
  const bool condRightIdent = tree.node(condRight).kind == ast::SyntaxKind::IdentExpr;
  const bool condLeftOk = condLeftIdent || isScalarLiteral(tree.node(condLeft).kind);
  const bool condRightOk = condRightIdent || isScalarLiteral(tree.node(condRight).kind);
  if (!condLeftOk || !condRightOk || (!condLeftIdent && !condRightIdent)) return zc::none;
  const auto& thenBlock = tree.node(thenStmt);
  const ast::NodeList thenStmts{thenBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                                thenBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(thenStmts) || thenStmts.size != 1) return zc::none;
  auto breakItem = statementItem(tree, tree.list(thenStmts)[0]);
  if (breakItem == zc::none) return zc::none;
  ast::NodeId breakStmt;
  ZC_IF_SOME(value, breakItem) { breakStmt = value; }
  if (tree.node(breakStmt).kind != ast::SyntaxKind::BreakStmt) return zc::none;
  if (tree.node(breakStmt).payload.words[ast::kBreakStmtLabelWord] != 0) return zc::none;
  return cond;
}

}  // namespace

zc::Maybe<FunctionReturnShape> forLoopReturnShape(const ReturnShapeInput& input,
                                                  ast::NodeId forStmt) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // For-loop shape: a C-style `for (let id = <lit>; <ident> <cmp> <lit>;
  // <ident> = <binary>) {}` followed by a scalar return. The for-loop
  // desugars to a leading local binding plus a loop whose condition is the
  // comparison and whose body is the update write.
  const auto& loop = tree.node(forStmt);
  const ast::NodeId init(loop.payload.words[ast::kForStmtInitWord]);
  const ast::NodeId cond(loop.payload.words[ast::kForStmtCondWord]);
  const ast::NodeId update(loop.payload.words[ast::kForStmtUpdateWord]);
  const ast::NodeId forBody(loop.payload.words[ast::kForStmtBodyWord]);
  if (!tree.contains(init) || !tree.contains(cond) || !tree.contains(update) ||
      !tree.contains(forBody) || !isScalarLiteral(tree.node(value).kind)) {
    return zc::none;
  }
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = returnNode;
  shape.value = value;
  shape.isForLoop = true;
  shape.forLoopInit = init;
  shape.forLoopCond = cond;
  shape.forLoopUpdate = update;
  shape.forLoopBody = forBody;
  shape.forLoopStatement = forStmt;
  return shape;
}

namespace {

zc::Maybe<FunctionReturnShape> forAccumulatorReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // For-loop accumulator shape: N leading scalar `mut` accumulator locals, a
  // C-style `for` loop whose body writes each accumulator, and a trailing
  // `return <accumulator-local>;`. The for-loop is the second-to-last
  // statement; N = statements.size - 2 >= 1. The return names the first
  // accumulator. The for-loop init/cond/update reuse the for-loop fields; the
  // accumulator patterns, initializers, and body writes are carried for the
  // builder.
  if (statements.size >= 3) {
    auto forItem = statementItem(tree, tree.list(statements)[statements.size - 2]);
    if (forItem != zc::none) {
      ast::NodeId forStmt;
      ZC_IF_SOME(item, forItem) { forStmt = item; }
      ast::NodeId labeledStmt{};
      if (tree.node(forStmt).kind == ast::SyntaxKind::LabeledStatement) {
        const ast::NodeId inner(
            tree.node(forStmt).payload.words[ast::kLabeledStatementStatementWord]);
        if (tree.contains(inner) && tree.node(inner).kind == ast::SyntaxKind::ForStmt) {
          labeledStmt = forStmt;
          forStmt = inner;
        }
      }
      if (tree.node(forStmt).kind == ast::SyntaxKind::ForStmt) {
        const size_t accumulatorCount = statements.size - 2;
        const auto& loop = tree.node(forStmt);
        const ast::NodeId init(loop.payload.words[ast::kForStmtInitWord]);
        const ast::NodeId cond(loop.payload.words[ast::kForStmtCondWord]);
        const ast::NodeId update(loop.payload.words[ast::kForStmtUpdateWord]);
        const ast::NodeId forBody(loop.payload.words[ast::kForStmtBodyWord]);
        if (tree.contains(init) && tree.contains(cond) && tree.contains(update) &&
            tree.contains(forBody) && tree.node(value).kind == ast::SyntaxKind::IdentExpr) {
          // Validate the N leading mut declarations.
          zc::Vector<ast::NodeId> patterns;
          zc::Vector<ast::NodeId> initializers;
          bool leadingOk = true;
          for (size_t i = 0; i < accumulatorCount; ++i) {
            auto letItem = statementItem(tree, tree.list(statements)[i]);
            if (letItem == zc::none) {
              leadingOk = false;
              break;
            }
            ast::NodeId letNode;
            ZC_IF_SOME(item, letItem) { letNode = item; }
            if (tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
                static_cast<ast::BindingDeclarationKind>(
                    tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
                    ast::BindingDeclarationKind::Mut) {
              leadingOk = false;
              break;
            }
            const ast::NodeId declarations(
                tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
            if (!tree.contains(declarations) ||
                tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
              leadingOk = false;
              break;
            }
            const ast::NodeList declarators{
                tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
                tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
            if (!tree.contains(declarators) || declarators.size != 1) {
              leadingOk = false;
              break;
            }
            const auto declarator = tree.list(declarators)[0];
            if (!tree.contains(declarator) ||
                tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
              leadingOk = false;
              break;
            }
            const ast::NodeId pattern(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
            const ast::NodeId initializer(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
            if (!tree.contains(pattern) ||
                tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
                !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
              leadingOk = false;
              break;
            }
            patterns.add(pattern);
            initializers.add(initializer);
          }
          if (leadingOk && matchesLocalReference(tree, patterns[0], value)) {
            // The loop body is N admitted accumulator writes optionally
            // followed by one trailing unlabeled `break;` or `continue;`.
            const auto& loopBlock = tree.node(forBody);
            const ast::NodeList loopStatements{
                loopBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                loopBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
            if (tree.contains(loopStatements) && loopStatements.size >= accumulatorCount &&
                loopStatements.size <= accumulatorCount + 2) {
              zc::Vector<ast::NodeId> bodyWrites;
              bool bodyOk = true;
              // An if-guarded break leads the body: `if (<cond>) { break; }`
              // followed by the N accumulator writes. The guard evaluates
              // before the writes in source order, so the write suffix starts
              // at index 1 and the body size is N+1.
              auto guardedBreak =
                  accumulatorGuardedBreakCondition(tree, tree.list(loopStatements)[0]);
              const bool hasGuardedBreak = guardedBreak != zc::none;
              const size_t writeOffset = hasGuardedBreak ? 1 : 0;
              if (hasGuardedBreak && loopStatements.size != accumulatorCount + 1) {
                bodyOk = false;
              }
              for (size_t i = 0; bodyOk && i < accumulatorCount; ++i) {
                if (!isAccumulatorBodyWrite(tree, tree.list(loopStatements)[writeOffset + i])) {
                  bodyOk = false;
                  break;
                }
                bodyWrites.add(tree.list(loopStatements)[writeOffset + i]);
              }
              ast::NodeId trailingBreak{};
              ast::NodeId trailingContinue{};
              if (bodyOk && !hasGuardedBreak && loopStatements.size == accumulatorCount + 1) {
                auto trailingItem =
                    statementItem(tree, tree.list(loopStatements)[accumulatorCount]);
                if (trailingItem == zc::none) {
                  bodyOk = false;
                } else {
                  ast::NodeId trailingStmt;
                  ZC_IF_SOME(item, trailingItem) { trailingStmt = item; }
                  const auto trailingKind = tree.node(trailingStmt).kind;
                  if (trailingKind != ast::SyntaxKind::BreakStmt &&
                      trailingKind != ast::SyntaxKind::ContinueStatement) {
                    bodyOk = false;
                  } else if (trailingKind == ast::SyntaxKind::BreakStmt) {
                    trailingBreak = trailingStmt;
                  } else {
                    trailingContinue = trailingStmt;
                  }
                }
              }
              if (bodyOk) {
                FunctionReturnShape shape{};
                shape.body = body;
                shape.returnStatement = returnNode;
                shape.value = value;
                shape.isForLoopAccumulator = true;
                shape.forLoopAccumulatorPatterns = zc::mv(patterns);
                shape.forLoopAccumulatorInitializers = zc::mv(initializers);
                shape.forLoopBodyWrites = zc::mv(bodyWrites);
                shape.forLoopInit = init;
                shape.forLoopCond = cond;
                shape.forLoopUpdate = update;
                shape.forLoopBody = forBody;
                shape.forLoopStatement = forStmt;
                shape.forLoopLabeledStatement = labeledStmt;
                shape.forLoopBodyBreak = trailingBreak;
                shape.forLoopBodyContinue = trailingContinue;
                if (hasGuardedBreak) {
                  ZC_IF_SOME(breakCond, guardedBreak) {
                    shape.forLoopBodyBreakCondition = breakCond;
                  }
                }
                return shape;
              }
            }
          }
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<FunctionReturnShape> nestedForAccumulatorReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // Nested for-loop accumulator shape: N leading scalar `mut` accumulator
  // locals, an outer C-style `for` loop whose sole body statement is an inner
  // C-style `for` loop that writes each accumulator, and a trailing
  // `return <accumulator-local>;`. The outer loop reuses the for-loop fields;
  // the inner loop nodes are carried in the nested fields. The accumulator
  // patterns, initializers, and body writes reuse the forLoopAccumulator*
  // fields. The return names the first accumulator.
  if (statements.size >= 3) {
    auto forItem = statementItem(tree, tree.list(statements)[statements.size - 2]);
    if (forItem != zc::none) {
      ast::NodeId forStmt;
      ZC_IF_SOME(item, forItem) { forStmt = item; }
      ast::NodeId labeledStmt{};
      if (tree.node(forStmt).kind == ast::SyntaxKind::LabeledStatement) {
        const ast::NodeId inner(
            tree.node(forStmt).payload.words[ast::kLabeledStatementStatementWord]);
        if (tree.contains(inner) && tree.node(inner).kind == ast::SyntaxKind::ForStmt) {
          labeledStmt = forStmt;
          forStmt = inner;
        }
      }
      if (tree.node(forStmt).kind == ast::SyntaxKind::ForStmt) {
        const size_t accumulatorCount = statements.size - 2;
        const auto& loop = tree.node(forStmt);
        const ast::NodeId init(loop.payload.words[ast::kForStmtInitWord]);
        const ast::NodeId cond(loop.payload.words[ast::kForStmtCondWord]);
        const ast::NodeId update(loop.payload.words[ast::kForStmtUpdateWord]);
        const ast::NodeId forBody(loop.payload.words[ast::kForStmtBodyWord]);
        if (tree.contains(init) && tree.contains(cond) && tree.contains(update) &&
            tree.contains(forBody) && tree.node(value).kind == ast::SyntaxKind::IdentExpr) {
          // Validate the N leading mut declarations.
          zc::Vector<ast::NodeId> patterns;
          zc::Vector<ast::NodeId> initializers;
          bool leadingOk = true;
          for (size_t i = 0; i < accumulatorCount; ++i) {
            auto letItem = statementItem(tree, tree.list(statements)[i]);
            if (letItem == zc::none) {
              leadingOk = false;
              break;
            }
            ast::NodeId letNode;
            ZC_IF_SOME(item, letItem) { letNode = item; }
            if (tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
                static_cast<ast::BindingDeclarationKind>(
                    tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
                    ast::BindingDeclarationKind::Mut) {
              leadingOk = false;
              break;
            }
            const ast::NodeId declarations(
                tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
            if (!tree.contains(declarations) ||
                tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
              leadingOk = false;
              break;
            }
            const ast::NodeList declarators{
                tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
                tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
            if (!tree.contains(declarators) || declarators.size != 1) {
              leadingOk = false;
              break;
            }
            const auto declarator = tree.list(declarators)[0];
            if (!tree.contains(declarator) ||
                tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
              leadingOk = false;
              break;
            }
            const ast::NodeId pattern(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
            const ast::NodeId initializer(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
            if (!tree.contains(pattern) ||
                tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
                !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
              leadingOk = false;
              break;
            }
            patterns.add(pattern);
            initializers.add(initializer);
          }
          if (leadingOk && matchesLocalReference(tree, patterns[0], value)) {
            // The outer loop body has exactly one statement: the inner for-loop.
            const auto& outerLoopBlock = tree.node(forBody);
            const ast::NodeList outerLoopStatements{
                outerLoopBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                outerLoopBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
            if (tree.contains(outerLoopStatements) && outerLoopStatements.size == 1) {
              auto innerForItem = statementItem(tree, tree.list(outerLoopStatements)[0]);
              if (innerForItem != zc::none) {
                ast::NodeId innerForStmt;
                ZC_IF_SOME(item, innerForItem) { innerForStmt = item; }
                if (tree.node(innerForStmt).kind == ast::SyntaxKind::ForStmt) {
                  const auto& innerLoop = tree.node(innerForStmt);
                  const ast::NodeId innerInit(innerLoop.payload.words[ast::kForStmtInitWord]);
                  const ast::NodeId innerCond(innerLoop.payload.words[ast::kForStmtCondWord]);
                  const ast::NodeId innerUpdate(innerLoop.payload.words[ast::kForStmtUpdateWord]);
                  const ast::NodeId innerBody(innerLoop.payload.words[ast::kForStmtBodyWord]);
                  if (tree.contains(innerInit) && tree.contains(innerCond) &&
                      tree.contains(innerUpdate) && tree.contains(innerBody)) {
                    // The inner loop body has N or N+1 statements: N
                    // accumulator writes, optionally followed by one trailing
                    // break/continue (labeled or unlabeled). The update write
                    // is in the for-loop header, not the body.
                    const auto& innerLoopBlock = tree.node(innerBody);
                    const ast::NodeList innerLoopStatements{
                        innerLoopBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                        innerLoopBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
                    if (tree.contains(innerLoopStatements) &&
                        (innerLoopStatements.size == accumulatorCount ||
                         innerLoopStatements.size == accumulatorCount + 1)) {
                      zc::Vector<ast::NodeId> bodyWrites;
                      bool bodyOk = true;
                      for (size_t i = 0; i < accumulatorCount; ++i) {
                        if (!isAccumulatorBodyWrite(tree, tree.list(innerLoopStatements)[i])) {
                          bodyOk = false;
                          break;
                        }
                        bodyWrites.add(tree.list(innerLoopStatements)[i]);
                      }
                      ast::NodeId innerBreak{};
                      ast::NodeId innerContinue{};
                      if (bodyOk && innerLoopStatements.size == accumulatorCount + 1) {
                        auto trailingItem =
                            statementItem(tree, tree.list(innerLoopStatements)[accumulatorCount]);
                        if (trailingItem == zc::none) {
                          bodyOk = false;
                        } else {
                          ast::NodeId trailingStmt;
                          ZC_IF_SOME(item, trailingItem) { trailingStmt = item; }
                          const auto trailingKind = tree.node(trailingStmt).kind;
                          if (trailingKind == ast::SyntaxKind::BreakStmt) {
                            innerBreak = trailingStmt;
                          } else if (trailingKind == ast::SyntaxKind::ContinueStatement) {
                            innerContinue = trailingStmt;
                          } else {
                            bodyOk = false;
                          }
                        }
                      }
                      if (bodyOk) {
                        FunctionReturnShape shape{};
                        shape.body = body;
                        shape.returnStatement = returnNode;
                        shape.value = value;
                        shape.isNestedForLoopAccumulator = true;
                        shape.forLoopAccumulatorPatterns = zc::mv(patterns);
                        shape.forLoopAccumulatorInitializers = zc::mv(initializers);
                        shape.forLoopBodyWrites = zc::mv(bodyWrites);
                        shape.forLoopInit = init;
                        shape.forLoopCond = cond;
                        shape.forLoopUpdate = update;
                        shape.forLoopBody = forBody;
                        shape.forLoopStatement = forStmt;
                        shape.forLoopLabeledStatement = labeledStmt;
                        shape.nestedForLoopInnerInit = innerInit;
                        shape.nestedForLoopInnerCond = innerCond;
                        shape.nestedForLoopInnerUpdate = innerUpdate;
                        shape.nestedForLoopInnerBody = innerBody;
                        shape.nestedForLoopInnerStatement = innerForStmt;
                        shape.nestedForLoopInnerBreak = innerBreak;
                        shape.nestedForLoopInnerContinue = innerContinue;
                        return shape;
                      }
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<FunctionReturnShape> forInAccumulatorReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // For-in loop accumulator shape: N leading scalar `mut` accumulator locals,
  // a `for (let x in [<lit>, ...]) { <accumulator-write> }` loop whose body
  // writes each accumulator using the loop binding, and a trailing
  // `return <accumulator-local>;`. The loop is the second-to-last statement;
  // N = statements.size - 2 >= 1. The return names the first accumulator.
  // The loop is unrolled at compile time: each array element literal is
  // substituted for the binding in the body write template.
  if (statements.size >= 3) {
    auto forInItem = statementItem(tree, tree.list(statements)[statements.size - 2]);
    if (forInItem != zc::none) {
      ast::NodeId forInStmt;
      ZC_IF_SOME(item, forInItem) { forInStmt = item; }
      if (tree.node(forInStmt).kind == ast::SyntaxKind::ForInStatement) {
        const size_t accumulatorCount = statements.size - 2;
        const auto& loop = tree.node(forInStmt);
        const ast::NodeId binding(loop.payload.words[ast::kForInStatementBindingWord]);
        const ast::NodeId collection(loop.payload.words[ast::kForInStatementExpressionWord]);
        const ast::NodeId forBody(loop.payload.words[ast::kForInStatementBodyWord]);
        if (tree.contains(binding) &&
            tree.node(binding).kind == ast::SyntaxKind::IdentifierPattern &&
            tree.contains(collection) &&
            tree.node(collection).kind == ast::SyntaxKind::ArrayLiteral && tree.contains(forBody) &&
            tree.node(forBody).kind == ast::SyntaxKind::BlockStmt &&
            tree.node(value).kind == ast::SyntaxKind::IdentExpr) {
          // Validate the array literal has 1+ scalar literal elements.
          const auto& arrayLit = tree.node(collection);
          const ast::NodeList elems{arrayLit.payload.words[ast::kArrayLiteralElemsFirstWord],
                                    arrayLit.payload.words[ast::kArrayLiteralElemsSizeWord]};
          bool elemsOk = tree.contains(elems) && elems.size > 0;
          if (elemsOk) {
            for (const auto& elem : tree.list(elems)) {
              if (!tree.contains(elem) || !isScalarLiteral(tree.node(elem).kind)) {
                elemsOk = false;
                break;
              }
            }
          }
          // Validate the N leading mut declarations.
          zc::Vector<ast::NodeId> patterns;
          zc::Vector<ast::NodeId> initializers;
          bool leadingOk = true;
          for (size_t i = 0; i < accumulatorCount; ++i) {
            auto letItem = statementItem(tree, tree.list(statements)[i]);
            if (letItem == zc::none) {
              leadingOk = false;
              break;
            }
            ast::NodeId letNode;
            ZC_IF_SOME(item, letItem) { letNode = item; }
            if (tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
                static_cast<ast::BindingDeclarationKind>(
                    tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
                    ast::BindingDeclarationKind::Mut) {
              leadingOk = false;
              break;
            }
            const ast::NodeId declarations(
                tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
            if (!tree.contains(declarations) ||
                tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
              leadingOk = false;
              break;
            }
            const ast::NodeList declarators{
                tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
                tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
            if (!tree.contains(declarators) || declarators.size != 1) {
              leadingOk = false;
              break;
            }
            const auto declarator = tree.list(declarators)[0];
            if (!tree.contains(declarator) ||
                tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
              leadingOk = false;
              break;
            }
            const ast::NodeId pattern(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
            const ast::NodeId initializer(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
            if (!tree.contains(pattern) ||
                tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
                !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
              leadingOk = false;
              break;
            }
            patterns.add(pattern);
            initializers.add(initializer);
          }
          if (elemsOk && leadingOk && matchesLocalReference(tree, patterns[0], value)) {
            // The loop body has exactly N accumulator writes.
            const auto& loopBlock = tree.node(forBody);
            const ast::NodeList loopStatements{
                loopBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                loopBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
            if (tree.contains(loopStatements) && loopStatements.size == accumulatorCount) {
              zc::Vector<ast::NodeId> bodyWrites;
              bool bodyOk = true;
              for (size_t i = 0; i < accumulatorCount; ++i) {
                if (!isAccumulatorBodyWrite(tree, tree.list(loopStatements)[i])) {
                  bodyOk = false;
                  break;
                }
                bodyWrites.add(tree.list(loopStatements)[i]);
              }
              if (bodyOk) {
                FunctionReturnShape shape{};
                shape.body = body;
                shape.returnStatement = returnNode;
                shape.value = value;
                shape.isForInLoopAccumulator = true;
                shape.forInAccumulatorPatterns = zc::mv(patterns);
                shape.forInAccumulatorInitializers = zc::mv(initializers);
                shape.forInBindingPattern = binding;
                shape.forInCollection = collection;
                shape.forInBodyWrites = zc::mv(bodyWrites);
                shape.forInLoopStatement = forInStmt;
                return shape;
              }
            }
          }
        }
      }
    }
  }
  return zc::none;
}

}  // namespace

zc::Maybe<FunctionReturnShape> accumulatorLoopReturnShape(const ReturnShapeInput& input) {
  if (auto loop = forAccumulatorReturnShape(input); loop != zc::none) return loop;
  if (auto loop = nestedForAccumulatorReturnShape(input); loop != zc::none) return loop;
  return forInAccumulatorReturnShape(input);
}

zc::Maybe<FunctionReturnShape> writingLoopReturnShape(const ReturnShapeInput& input,
                                                      ast::NodeId middleStmt) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // Loop-body composite shape: a leading `mut` local declaration, an admitted
  // `while` or `do { <body> } while (<cond>);` loop whose body writes that
  // local, and a trailing `return <ident>;`. A condition can compare computed
  // scalar operands. The loop body writes become the loop's statement edges.
  const bool isDoWhile = tree.node(middleStmt).kind == ast::SyntaxKind::DoWhileStatement;
  auto leadingItem = statementItem(tree, tree.list(statements)[0]);
  ast::NodeId letNode;
  ZC_IF_SOME(item, leadingItem) { letNode = item; }
  const auto& loop = tree.node(middleStmt);
  // WhileStmt stores (cond, body); DoWhileStatement stores (body, cond).
  const ast::NodeId loopCondition(isDoWhile ? loop.payload.words[ast::kDoWhileStatementCondWord]
                                            : loop.payload.words[ast::kWhileStmtCondWord]);
  const ast::NodeId loopBody(isDoWhile ? loop.payload.words[ast::kDoWhileStatementBodyWord]
                                       : loop.payload.words[ast::kWhileStmtBodyWord]);
  bool conditionOk = false;
  if (tree.contains(loopCondition)) {
    if (tree.node(loopCondition).kind == ast::SyntaxKind::IdentExpr) {
      conditionOk = true;
    } else if (tree.node(loopCondition).kind == ast::SyntaxKind::BinaryExpr) {
      const auto& condition = tree.node(loopCondition);
      const auto operation =
          static_cast<ast::BinaryOperatorKind>(condition.payload.words[ast::kBinaryExprOpWord]);
      const ast::NodeId left(condition.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId right(condition.payload.words[ast::kBinaryExprRhsWord]);
      conditionOk = isRelationalBinaryOperator(operation) && isLoopComparisonOperand(tree, left) &&
                    isLoopComparisonOperand(tree, right);
    }
  }
  if (leadingItem == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
      static_cast<ast::BindingDeclarationKind>(
          tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
          ast::BindingDeclarationKind::Mut ||
      !conditionOk || !tree.contains(loopBody) ||
      tree.node(loopBody).kind != ast::SyntaxKind::BlockStmt ||
      tree.node(value).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const ast::NodeId declarations(tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
  if (!tree.contains(declarations) ||
      tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
    return zc::none;
  }
  const ast::NodeList declarators{
      tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
      tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
  if (!tree.contains(declarators) || declarators.size != 1) return zc::none;
  const auto declarator = tree.list(declarators)[0];
  if (!tree.contains(declarator) ||
      tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
    return zc::none;
  }
  const ast::NodeId pattern(
      tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
  const ast::NodeId initializer(
      tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
  if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
      !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
    return zc::none;
  }
  const auto& loopBlock = tree.node(loopBody);
  const ast::NodeList loopStatements{loopBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                                     loopBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(loopStatements) || loopStatements.empty()) return zc::none;
  // The body is a sequence of write statements optionally followed by one
  // trailing `break;` or `continue;` (labeled or unlabeled; the bounded
  // slice admits a break/continue only as the final statement). The write
  // prefix feeds `localWrites`; the trailing break/continue node is
  // recorded separately.
  ast::NodeId trailingBreak{};
  ast::NodeId trailingContinue{};
  size_t writeCount = loopStatements.size;
  const auto statementNodes = tree.list(loopStatements);
  for (size_t statementIndex = 0; statementIndex < statementNodes.size(); ++statementIndex) {
    auto item = statementItem(tree, statementNodes[statementIndex]);
    if (item == zc::none) return zc::none;
    ast::NodeId writeStmt;
    ZC_IF_SOME(value, item) { writeStmt = value; }
    const bool isLast = statementIndex + 1 == statementNodes.size();
    const auto kind = tree.node(writeStmt).kind;
    if (kind == ast::SyntaxKind::BreakStmt || kind == ast::SyntaxKind::ContinueStatement) {
      if (!isLast) return zc::none;
      if (kind == ast::SyntaxKind::BreakStmt) {
        trailingBreak = writeStmt;
      } else {
        trailingContinue = writeStmt;
      }
      writeCount = statementIndex;
      break;
    }
    if (kind != ast::SyntaxKind::ExpressionStatement) return zc::none;
    const ast::NodeId assignment(
        tree.node(writeStmt).payload.words[ast::kExpressionStatementExpressionWord]);
    if (!tree.contains(assignment) ||
        tree.node(assignment).kind != ast::SyntaxKind::AssignmentExpr ||
        static_cast<ast::AssignmentOperatorKind>(
            tree.node(assignment).payload.words[ast::kAssignmentExprOpWord]) !=
            ast::AssignmentOperatorKind::Assign) {
      return zc::none;
    }
    const ast::NodeId target(tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
    if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
  }
  // A loop body with zero writes has nothing to lower and would ICE in
  // the HIR builder's per-write digest.  Reject it at the shape level.
  if (writeCount == 0) return zc::none;
  zc::Maybe<ast::NodeId> localInitializer;
  localInitializer = initializer;
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = returnNode;
  shape.value = value;
  shape.localPattern = pattern;
  shape.localInitializer = zc::mv(localInitializer);
  shape.localWrites = ast::NodeList{loopStatements.first, static_cast<uint32_t>(writeCount)};
  shape.returnsLocal = true;
  shape.localReference = value;
  shape.isLoopBody = true;
  shape.isDoWhileLoopBody = isDoWhile;
  shape.loopCondition = loopCondition;
  shape.loopStatement = middleStmt;
  shape.loopBodyBreak = trailingBreak;
  shape.loopBodyContinue = trailingContinue;
  return shape;
}

}  // namespace zomlang::compiler::hir::detail
