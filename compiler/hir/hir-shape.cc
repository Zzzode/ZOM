// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape-internal.h"

namespace zomlang::compiler::hir::detail {

zc::Maybe<ast::NodeId> statementItem(const ast::Tree& tree, ast::NodeId statement) {
  if (!tree.contains(statement)) return zc::none;
  if (tree.node(statement).kind != ast::SyntaxKind::StatementListItem) { return statement; }
  const ast::NodeId item(tree.node(statement).payload.words[ast::kStatementListItemItemWord]);
  if (!tree.contains(item)) return zc::none;
  return item;
}

zc::Maybe<ast::NodeId> localDeclarator(const ast::Tree& tree, ast::NodeId statement) {
  auto item = statementItem(tree, statement);
  if (item == zc::none) return zc::none;
  ast::NodeId local;
  ZC_IF_SOME(value, item) { local = value; }
  if (tree.node(local).kind != ast::SyntaxKind::LetStmt) return zc::none;
  const ast::NodeId declarations(tree.node(local).payload.words[ast::kLetStmtDeclarationsWord]);
  if (!tree.contains(declarations) ||
      tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
    return zc::none;
  }
  const auto& declarationList = tree.node(declarations);
  const ast::NodeList declarators{
      declarationList.payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
      declarationList.payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
  if (!tree.contains(declarators) || declarators.size != 1) return zc::none;
  const ast::NodeId declarator(tree.list(declarators)[0]);
  if (!tree.contains(declarator) ||
      tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
    return zc::none;
  }
  const ast::NodeId pattern(
      tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
  const ast::NodeId initializer(
      tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
  if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
      !tree.contains(initializer)) {
    return zc::none;
  }
  return declarator;
}

// Returns true when the syntactic binary operator is one of the six relational
// comparisons supported as a conditional condition. Strict identity operators
// and every arithmetic, bitwise, or logical operator are excluded.
bool isRelationalBinaryOperator(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    return variant.is<checker::PrimitiveOperation>() &&
           isScalarComparisonOperation(variant.get<checker::PrimitiveOperation>());
  }
  return false;
}

// Returns true when the syntactic binary operator is a scalar arithmetic or
// bitwise operator (add, sub, mul, div, rem, bit-and/or/xor, shift). These
// are admitted as one-level nested arithmetic operands of a comparison.
bool isArithmeticBinaryOperator(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<checker::PrimitiveOperation>()) return false;
    return isScalarArithmeticOperation(variant.get<checker::PrimitiveOperation>());
  }
  return false;
}

// Returns true when the syntactic binary operator is a relational comparison,
// an arithmetic/bitwise operator, or a logical short-circuit operator, i.e. a
// primitive binary operation lowerable in return position. Strict identity is
// excluded.
bool isPrimitiveBinaryOperator(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<checker::PrimitiveOperation>()) return false;
    const auto operation = variant.get<checker::PrimitiveOperation>();
    return isScalarComparisonOperation(operation) || isScalarArithmeticOperation(operation);
  }
  return false;
}

namespace {

ast::NodeId callableBlock(const ast::Node& function) {
  switch (function.kind) {
    case ast::SyntaxKind::FunctionDecl:
      return ast::NodeId(function.payload.words[ast::kFunctionDeclBodyWord]);
    case ast::SyntaxKind::MethodDecl:
      return ast::NodeId(function.payload.words[ast::kMethodDeclBodyWord]);
    case ast::SyntaxKind::DestructorDecl:
      return ast::NodeId(function.payload.words[ast::kDestructorDeclBodyWord]);
    case ast::SyntaxKind::FunctionExpression:
      return ast::NodeId(function.payload.words[ast::kFunctionExpressionBodyWord]);
    case ast::SyntaxKind::LambdaExpression:
      return ast::NodeId(function.payload.words[ast::kLambdaExpressionBodyWord]);
    default:
      return {};
  }
}

}  // namespace

zc::Maybe<FunctionReturnShape> functionReturnShape(const ast::Tree& tree,
                                                   const ast::Node& function) {
  const bool isMethod = function.kind == ast::SyntaxKind::MethodDecl;
  const bool isDestructor = function.kind == ast::SyntaxKind::DestructorDecl;
  const bool isClosure = function.kind == ast::SyntaxKind::LambdaExpression ||
                         function.kind == ast::SyntaxKind::FunctionExpression;
  auto body = callableBlock(function);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  // A function body whose sole statement is a nested block is classified
  // against that nested block (`fn f() -> T { { let b = 1; return 41; } }`).
  // The language has no per-scope drop execution yet, so the wrapper block
  // carries no runtime effect; every downstream classifier, builder, and
  // verifier derives the body from this one FunctionReturnShape, so the
  // inner block is the single body node the HIR pools. A wrapper that mixes
  // the nested block with sibling statements keeps the outer body and stays
  // unclaimed. The unwrap happens before the block references are bound so
  // every classification below reads the inner block uniformly.
  // Set when the function body was a sole nested block and was unwrapped to
  // its inner block above. A parameter return beside one binding is admitted
  // only through that unwrapped form; the flat, non-nested spelling
  // (`let x = 1; return a;`) stays on the capability drain because the
  // single-local strategies resolve only owner-local bindings.
  bool bodyUnwrappedFromNestedBlock = false;
  {
    const auto& outerBlock = tree.node(body);
    const ast::NodeList outerStatements{outerBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                                        outerBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (tree.contains(outerStatements) && outerStatements.size == 1) {
      auto soleItem = statementItem(tree, tree.list(outerStatements)[0]);
      if (soleItem != zc::none) {
        ast::NodeId soleStatement;
        ZC_IF_SOME(value, soleItem) { soleStatement = value; }
        if (tree.contains(soleStatement) &&
            tree.node(soleStatement).kind == ast::SyntaxKind::BlockStmt) {
          body = soleStatement;
          bodyUnwrappedFromNestedBlock = true;
        }
      }
    }
  }
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements)) return zc::none;
  if (isDestructor) return destructorReturnShape(tree, body, statements);
  if (statements.empty()) return zc::none;

  // The task spawn/join form also admits a method body.
  if (!isClosure && (statements.size == 3 || statements.size == 4)) {
    auto combined = combinedTaskSpawnJoinShape(tree, body, statements);
    if (combined != zc::none) return combined;
  }
  if (isMethod) return methodReturnShape(tree, body, statements, function);
  ZC_IF_SOME(claim, conditionalBodyReturnShape(tree, body, statements)) {
    return zc::mv(claim.shape);
  }

  auto returnStatement = statementItem(tree, tree.list(statements)[statements.size - 1]);
  if (returnStatement == zc::none) return zc::none;
  const auto returnNode = ZC_ASSERT_NONNULL(returnStatement);
  if (tree.node(returnNode).kind != ast::SyntaxKind::ReturnStmt) return zc::none;
  const ast::NodeId returnedValue(tree.node(returnNode).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(returnedValue)) return zc::none;

  ReturnShapeInput input{tree, body, statements, returnNode, returnedValue};
  auto& value = input.value;
  if (auto array = arrayElementReturnShape(input); array != zc::none) return array;
  if (statements.size == 2) {
    ZC_IF_SOME(first, statementItem(tree, tree.list(statements)[0])) {
      if (tree.node(first).kind == ast::SyntaxKind::ForStmt)
        return forLoopReturnShape(input, first);
    }
    if (auto rawWrite = rawPointerWriteReturnShape(input); rawWrite != zc::none) return rawWrite;
  }
  if (auto closureCall = closureCallReturnShape(input); closureCall != zc::none) return closureCall;
  if (auto loop = accumulatorLoopReturnShape(input); loop != zc::none) return loop;
  if (statements.size == 3) {
    ZC_IF_SOME(middle, statementItem(tree, tree.list(statements)[1])) {
      switch (tree.node(middle).kind) {
        case ast::SyntaxKind::WhileStmt:
        case ast::SyntaxKind::DoWhileStatement:
          return writingLoopReturnShape(input, middle);
        case ast::SyntaxKind::IfStmt:
          return conditionalWriteReturnShape(input, middle);
        case ast::SyntaxKind::ExpressionStatement:
          if (auto call = discardedReceiverCallReturnShape(input, middle); call != zc::none) {
            return call;
          }
          break;
        default:
          break;
      }
    }
  }

  zc::Maybe<ast::NodeId> unsafeBlock;
  // The raw outermost unsafe block, retained even when the default multi-
  // statement path drops the marker. The sequential-local route restores it:
  // its recursive MIR builder emits the child-scope Enter/Exit boundaries
  // around the trailing benign return.
  zc::Maybe<ast::NodeId> sequentialUnsafeBlock;
  while (tree.node(value).kind == ast::SyntaxKind::UnsafeBlockExpr) {
    const ast::NodeId unsafeBody(tree.node(value).payload.words[ast::kUnsafeBlockExprBodyWord]);
    if (!tree.contains(unsafeBody) || tree.node(unsafeBody).kind != ast::SyntaxKind::BlockStmt) {
      return zc::none;
    }
    const auto& unsafeBodyNode = tree.node(unsafeBody);
    const ast::NodeList unsafeStatements{
        unsafeBodyNode.payload.words[ast::kBlockStmtStmtsFirstWord],
        unsafeBodyNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(unsafeStatements) || unsafeStatements.empty()) return zc::none;
    auto unsafeItem = statementItem(tree, tree.list(unsafeStatements)[unsafeStatements.size - 1]);
    if (unsafeItem == zc::none) return zc::none;
    ast::NodeId innerStatement;
    ZC_IF_SOME(item, unsafeItem) { innerStatement = item; }
    if (tree.node(innerStatement).kind != ast::SyntaxKind::ExpressionStatement) return zc::none;
    const ast::NodeId innerValue(
        tree.node(innerStatement).payload.words[ast::kExpressionStatementExpressionWord]);
    if (!tree.contains(innerValue)) return zc::none;
    // Track the outermost unsafe block; inner layers are transparent.
    if (unsafeBlock == zc::none) {
      unsafeBlock = value;
      sequentialUnsafeBlock = value;
    }
    value = innerValue;
  }
  // The scalar-return and parameter-reborrow paths lower unsafe blocks for
  // single-statement shapes; other single-statement inner expressions keep
  // the shape but drop the unsafe-block marker.
  if (unsafeBlock != zc::none && statements.size != 1 && !isScalarLiteral(tree.node(value).kind) &&
      reborrowReference(tree, value) == zc::none) {
    unsafeBlock = zc::none;
  }
  if (statements.size == 1) return singleStatementReturnShape(input, unsafeBlock);
  if (auto dynField = dynFieldReturnShape(input, unsafeBlock); dynField != zc::none)
    return dynField;
  ZC_IF_SOME(claim, sequentialBodyReturnShape(input, unsafeBlock, sequentialUnsafeBlock,
                                              bodyUnwrappedFromNestedBlock)) {
    return zc::mv(claim.shape);
  }
  return singleLocalReturnShape(input, function, unsafeBlock);
}

}  // namespace zomlang::compiler::hir::detail
