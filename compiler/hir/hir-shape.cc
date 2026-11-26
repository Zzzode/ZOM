// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-shape.h"

#include "compiler/hir/hir-internal.h"

namespace zomlang::compiler::hir {
namespace detail {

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

namespace {

// RFC 0062 scope value: flatten `scope { <leading lets>; <value> }` into the
// enclosing binding stream. The scope introduces no runtime effect in this
// slice, so its body's leading bindings join the enclosing body in source order
// and the block's trailing expression becomes the initializer of the binding
// the scope itself initializes.
//
// Admitted body, deliberately narrow: every leading statement is
// `let <ident>: <ty> = <scalar literal>;` or `let <ident>: <ty> = <call>;` where
// the callee is an identifier. The trailing expression is admitted by the same
// classification chain as any other initializer, so a computed value and any
// other supported expression form read the same way. Anything else, including a
// nested scope or a statement-position scope, stays unclaimed and keeps draining
// at the capability boundary, so a scope never silently degrades into a plain
// block.
zc::Maybe<zc::Vector<SequentialLocalBinding>> scopeValueBindings(const ast::Tree& tree,
                                                                 ast::NodeId scopeNode,
                                                                 ast::NodeId& valueNode) {
  if (!tree.contains(scopeNode) || tree.node(scopeNode).kind != ast::SyntaxKind::ScopeExpression) {
    return zc::none;
  }
  const ast::NodeId body(tree.node(scopeNode).payload.words[ast::kScopeExpressionBodyWord]);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size == 0) return zc::none;
  const size_t bindingCount = statements.size - 1;
  zc::Vector<SequentialLocalBinding> bindings;
  for (size_t index = 0; index < bindingCount; ++index) {
    auto declaratorMaybe = localDeclarator(tree, tree.list(statements)[index]);
    if (declaratorMaybe == zc::none) return zc::none;
    ast::NodeId declarator;
    ZC_IF_SOME(value, declaratorMaybe) { declarator = value; }
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    SequentialInitializerKind kind;
    if (isScalarLiteral(tree.node(initializer).kind)) {
      kind = SequentialInitializerKind::Literal;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::CallExpression) {
      const ast::NodeId callee(
          tree.node(initializer).payload.words[ast::kCallExpressionCalleeWord]);
      if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr) {
        return zc::none;
      }
      kind = SequentialInitializerKind::DirectCall;
    } else {
      return zc::none;
    }
    SequentialLocalBinding binding{};
    binding.declarator = declarator;
    binding.pattern = pattern;
    binding.initializer = initializer;
    binding.initializerKind = kind;
    bindings.add(zc::mv(binding));
  }
  auto tailItem = statementItem(tree, tree.list(statements)[statements.size - 1]);
  if (tailItem == zc::none) return zc::none;
  ast::NodeId tailStatement;
  ZC_IF_SOME(value, tailItem) { tailStatement = value; }
  if (tree.node(tailStatement).kind != ast::SyntaxKind::ExpressionStatement) return zc::none;
  const ast::NodeId tail(
      tree.node(tailStatement).payload.words[ast::kExpressionStatementExpressionWord]);
  if (!tree.contains(tail)) return zc::none;
  valueNode = tail;
  return bindings;
}

// RFC 0062 statement-position scope: a `scope { ... };` statement contributes
// no value, so it lowers by splicing its body's statements into the enclosing
// body in source order. Bindings declared inside the block join the enclosing
// binding stream and assignments to enclosing mutable locals are emitted in
// order, which is what makes their effect visible to the statements that
// follow. The block is admitted when it does not end in a bare value
// expression: a trailing value would have to be dropped, and the body slice has
// no drop for it. A nested statement-position scope is expanded recursively; a
// nested value-position scope is admitted by the binding chain that already
// handles one. Anything else stays unclaimed, so a statement-position scope
// never degrades into a plain block.
zc::Maybe<zc::Vector<ast::NodeId>> expandedStatementList(const ast::Tree& tree,
                                                         const ast::NodeList& statements,
                                                         size_t depth, bool& spliced) {
  if (depth > 32) return zc::none;
  zc::Vector<ast::NodeId> expanded;
  for (size_t index = 0; index < statements.size; ++index) {
    const ast::NodeId statement(tree.list(statements)[index]);
    ast::NodeId item = statement;
    if (tree.contains(statement) &&
        tree.node(statement).kind == ast::SyntaxKind::StatementListItem) {
      item = ast::NodeId(tree.node(statement).payload.words[ast::kStatementListItemItemWord]);
    }
    if (!tree.contains(item) || tree.node(item).kind != ast::SyntaxKind::ExpressionStatement) {
      expanded.add(statement);
      continue;
    }
    const ast::NodeId expression(
        tree.node(item).payload.words[ast::kExpressionStatementExpressionWord]);
    if (!tree.contains(expression) ||
        tree.node(expression).kind != ast::SyntaxKind::ScopeExpression) {
      expanded.add(statement);
      continue;
    }
    const ast::NodeId body(tree.node(expression).payload.words[ast::kScopeExpressionBodyWord]);
    if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) {
      return zc::none;
    }
    const auto& scopeBlock = tree.node(body);
    const ast::NodeList scopeStatements{scopeBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                                        scopeBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(scopeStatements)) return zc::none;
    if (scopeStatements.size != 0) {
      const ast::NodeId last(tree.list(scopeStatements)[scopeStatements.size - 1]);
      ast::NodeId lastItem = last;
      if (tree.contains(last) && tree.node(last).kind == ast::SyntaxKind::StatementListItem) {
        lastItem = ast::NodeId(tree.node(last).payload.words[ast::kStatementListItemItemWord]);
      }
      if (tree.contains(lastItem) &&
          tree.node(lastItem).kind == ast::SyntaxKind::ExpressionStatement) {
        const ast::NodeId lastExpression(
            tree.node(lastItem).payload.words[ast::kExpressionStatementExpressionWord]);
        if (tree.contains(lastExpression) &&
            tree.node(lastExpression).kind != ast::SyntaxKind::AssignmentExpr) {
          // A trailing value in a statement-position scope would have to be
          // dropped; the body slice has no drop for it.
          return zc::none;
        }
      }
    }
    auto inner = expandedStatementList(tree, scopeStatements, depth + 1, spliced);
    if (inner == zc::none) return zc::none;
    spliced = true;
    ZC_IF_SOME(values, inner) {
      for (const auto value : values) { expanded.add(value); }
    }
  }
  return expanded;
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

// Returns true when the syntactic binary operator is one of the two logical
// short-circuit operators (`&&` / `||`). These produce bool and are admitted
// as conditional conditions alongside the relational comparisons.
bool isLogicalBinaryOperator(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<checker::PrimitiveOperation>()) return false;
    const auto operation = variant.get<checker::PrimitiveOperation>();
    return operation == checker::PrimitiveOperation::LogicalAnd ||
           operation == checker::PrimitiveOperation::LogicalOr;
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

// Whether a single-binding body's trailing value is a relational comparison.
// The arithmetic spelling over one binding already has its own carrier, so only
// the comparison form re-routes here; widening the route to every binary would
// change that carrier's node layout.
bool isComparisonReturnSyntax(const ast::Tree& tree, ast::NodeId value) {
  if (!tree.contains(value) || tree.node(value).kind != ast::SyntaxKind::BinaryExpr) {
    return false;
  }
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(static_cast<ast::BinaryOperatorKind>(
                       tree.node(value).payload.words[ast::kBinaryExprOpWord]))) {
    const auto& variant = kind.variant();
    if (variant.is<checker::PrimitiveOperation>()) {
      return isScalarComparisonOperation(variant.get<checker::PrimitiveOperation>());
    }
  }
  return false;
}

// Whether a single-binding body's trailing value is one primitive binary with a
// nested binary operand, e.g. `let a = 20; return a + 2 + 1;`. The flat
// single-binding carrier admits only leaf operands, while the sequential-local
// carrier already lowers a nested operand by evaluating it into a temporary.
// Route this spelling to that complete rail instead of widening the flat
// carrier's own node layout, which the single-operand spelling still uses.
bool isNestedBinaryReturnSyntax(const ast::Tree& tree, ast::NodeId value) {
  if (!tree.contains(value) || tree.node(value).kind != ast::SyntaxKind::BinaryExpr) {
    return false;
  }
  for (const auto word : {ast::kBinaryExprLhsWord, ast::kBinaryExprRhsWord}) {
    const ast::NodeId operand(tree.node(value).payload.words[word]);
    if (tree.contains(operand) && tree.node(operand).kind == ast::SyntaxKind::BinaryExpr) {
      return true;
    }
  }
  return false;
}

// Structurally admits a binary whose result type is the operand type — the
// arithmetic and bitwise families, plus the logical short-circuit pair. The
// relational comparisons are excluded because their result is bool: the caller
// here anchors an operand type on a result type, so a comparison has no
// matching anchor and belongs on the paths that model the bool result
// explicitly.
bool isPrimitiveBinaryArithmeticOperator(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<checker::PrimitiveOperation>()) return false;
    return isScalarArithmeticOperation(variant.get<checker::PrimitiveOperation>());
  }
  return false;
}

// Structurally admits a `<int-literal> <op> <int-literal>` binary as a
// return-position compile-time fold. The fold itself (computing the constant
// and emitting the literal fact) runs in the body checker, so the shape layer
// only verifies the structure. The operator set is the arithmetic and bitwise
// family, matching the checker's fold predicate.
bool isLiteralArithmeticFoldSyntax(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) { return false; }
  const auto& binary = tree.node(node);
  const auto syntax =
      static_cast<ast::BinaryOperatorKind>(binary.payload.words[ast::kBinaryExprOpWord]);
  bool folds = false;
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (variant.is<checker::PrimitiveOperation>()) {
      switch (variant.get<checker::PrimitiveOperation>()) {
        case checker::PrimitiveOperation::Add:
        case checker::PrimitiveOperation::Sub:
        case checker::PrimitiveOperation::Mul:
        case checker::PrimitiveOperation::Div:
        case checker::PrimitiveOperation::Rem:
        case checker::PrimitiveOperation::BitAnd:
        case checker::PrimitiveOperation::BitOr:
        case checker::PrimitiveOperation::BitXor:
        case checker::PrimitiveOperation::Shl:
        case checker::PrimitiveOperation::Shr:
          folds = true;
          break;
        default:
          break;
      }
    }
  }
  if (!folds) return false;
  const ast::NodeId left(binary.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(binary.payload.words[ast::kBinaryExprRhsWord]);
  return tree.contains(left) && tree.contains(right) &&
         tree.node(left).kind == ast::SyntaxKind::IntLiteral &&
         tree.node(right).kind == ast::SyntaxKind::IntLiteral;
}

// Structurally admits a `"a" + "b"` binary as a compile-time fold initializer.
// Both operands must be string literals and the operator must be `+`. The fold
// itself (concatenating the string bytes and emitting the constant) runs in the
// body checker, so the shape layer only verifies the structure. This must be
// checked before the PrimitiveBinary branch because `+` is a primitive binary
// operator, but the checker emits a Literal fact (not Call/dispatch facts) for
// a fold, so the primitive-binary lowering would reject it.
bool isStringConcatFoldInitializer(const ast::Tree& tree, ast::NodeId initializer) {
  if (!tree.contains(initializer) || tree.node(initializer).kind != ast::SyntaxKind::BinaryExpr) {
    return false;
  }
  const auto& binary = tree.node(initializer);
  if (static_cast<ast::BinaryOperatorKind>(binary.payload.words[ast::kBinaryExprOpWord]) !=
      ast::BinaryOperatorKind::Add) {
    return false;
  }
  const ast::NodeId left(binary.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(binary.payload.words[ast::kBinaryExprRhsWord]);
  return tree.contains(left) && tree.contains(right) &&
         tree.node(left).kind == ast::SyntaxKind::StringLiteralExpr &&
         tree.node(right).kind == ast::SyntaxKind::StringLiteralExpr;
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

// One method parameter-list classification: whether the leading declared
// parameter is the implicit `this` receiver and the count of ordinary declared
// parameters after it.
struct MethodParameterLayout final {
  bool hasReceiver;
  size_t ordinaryCount;
};

zc::Maybe<MethodParameterLayout> methodParameterLayout(const ast::Tree& tree,
                                                       const ast::Node& function) {
  const ast::NodeId listNode(function.payload.words[ast::kMethodDeclParamsIdWord]);
  if (!tree.contains(listNode) ||
      tree.node(listNode).kind != ast::SyntaxKind::FunctionParameterList) {
    return zc::none;
  }
  const ast::NodeList parameters{
      tree.node(listNode).payload.words[ast::kFunctionParameterListParamsFirstWord],
      tree.node(listNode).payload.words[ast::kFunctionParameterListParamsSizeWord]};
  if (!tree.contains(parameters)) return zc::none;
  bool hasReceiver = false;
  size_t ordinaryCount = 0;
  for (size_t index = 0; index < parameters.size; ++index) {
    const auto parameter = tree.list(parameters)[index];
    if (!tree.contains(parameter) ||
        tree.node(parameter).kind != ast::SyntaxKind::FunctionParameterDecl) {
      return zc::none;
    }
    const auto name = tree.ident(
        ast::IdentId(tree.node(parameter).payload.words[ast::kFunctionParameterDeclNameWord]));
    if (name == "this"_zc) {
      if (index != 0 || hasReceiver) return zc::none;
      hasReceiver = true;
    } else {
      ++ordinaryCount;
    }
  }
  return MethodParameterLayout{hasReceiver, ordinaryCount};
}

// Classifies one statement as the conditional-return shape: an `if` with block
// branches whose tails each return, either over a bare identifier condition or
// a relational comparison of identifier/scalar-literal operands. Returns none
// for every other statement.
zc::Maybe<FunctionReturnShape> conditionalReturnShape(
    const ast::Tree& tree, ast::NodeId body, ast::NodeId statement,
    zc::Maybe<ast::NodeId> elseOverride = zc::none) {
  if (!tree.contains(statement) || tree.node(statement).kind != ast::SyntaxKind::IfStmt) {
    return zc::none;
  }
  const auto& ifNode = tree.node(statement);
  const ast::NodeId thenStmt(ifNode.payload.words[ast::kIfStmtThenStmtWord]);
  const ast::NodeId elseStmt(ifNode.payload.words[ast::kIfStmtElseStmtWord]);
  // An if without an else is admitted when the caller supplies the trailing
  // value: `if (c) { return X; } return Y;` behaves exactly like
  // `if (c) { return X; } else { return Y; }`, so the trailing value stands in
  // for the else arm and every downstream carrier sees one shape. An explicit
  // else block always wins over a supplied override.
  const bool hasElseBranch =
      tree.contains(elseStmt) && tree.node(elseStmt).kind == ast::SyntaxKind::BlockStmt;
  if (!tree.contains(thenStmt) || tree.node(thenStmt).kind != ast::SyntaxKind::BlockStmt ||
      (!hasElseBranch && elseOverride == zc::none)) {
    return zc::none;
  }
  auto branchReturnValue = [&](ast::NodeId branch) -> zc::Maybe<ast::NodeId> {
    const auto& branchNode = tree.node(branch);
    const ast::NodeList branchStmts{branchNode.payload.words[ast::kBlockStmtStmtsFirstWord],
                                    branchNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(branchStmts) || branchStmts.empty()) return zc::none;
    auto tail = statementItem(tree, tree.list(branchStmts)[branchStmts.size - 1]);
    if (tail == zc::none) return zc::none;
    ast::NodeId tailStmt;
    ZC_IF_SOME(value, tail) { tailStmt = value; }
    if (tree.node(tailStmt).kind != ast::SyntaxKind::ReturnStmt) return zc::none;
    const ast::NodeId returnValue(tree.node(tailStmt).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(returnValue)) return zc::none;
    return returnValue;
  };
  auto thenValue = branchReturnValue(thenStmt);
  auto elseValue = hasElseBranch ? branchReturnValue(elseStmt) : elseOverride;
  if (thenValue == zc::none || elseValue == zc::none) return zc::none;
  ast::NodeId thenNode;
  ast::NodeId elseNode;
  ZC_IF_SOME(value, thenValue) { thenNode = value; }
  ZC_IF_SOME(value, elseValue) { elseNode = value; }
  const ast::NodeId condition(ifNode.payload.words[ast::kIfStmtCondWord]);
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = statement;
  shape.value = statement;
  shape.isConditional = true;
  shape.condition = condition;
  shape.thenReturnValue = thenNode;
  shape.elseReturnValue = elseNode;
  // Detect the comparison or logical condition: a BinaryExpr for one of the
  // six relational operators or the two logical short-circuit operators whose
  // operands are each an IdentExpr parameter/local reference or a scalar
  // literal, with at least one identifier operand. A bare identifier condition
  // keeps the parameter-reference lowering.
  if (tree.contains(condition) && tree.node(condition).kind == ast::SyntaxKind::BinaryExpr &&
      (isRelationalBinaryOperator(static_cast<ast::BinaryOperatorKind>(
           tree.node(condition).payload.words[ast::kBinaryExprOpWord])) ||
       isLogicalBinaryOperator(static_cast<ast::BinaryOperatorKind>(
           tree.node(condition).payload.words[ast::kBinaryExprOpWord])))) {
    const ast::NodeId left(tree.node(condition).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId right(tree.node(condition).payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(left) || !tree.contains(right)) return zc::none;
    const bool leftIdent = tree.node(left).kind == ast::SyntaxKind::IdentExpr;
    const bool rightIdent = tree.node(right).kind == ast::SyntaxKind::IdentExpr;
    const bool leftLiteral = isScalarLiteral(tree.node(left).kind);
    const bool rightLiteral = isScalarLiteral(tree.node(right).kind);
    // Classify a one-level nested arithmetic operand: a BinaryExpr with an
    // arithmetic/bitwise operator whose two operands are each an IdentExpr or
    // a scalar literal. The HIR builder synthesizes a leading local binding for
    // the arithmetic result, then compares that local.
    auto classifyNestedArithmetic = [&](ast::NodeId operand, ast::NodeId& leafLeft,
                                        ast::NodeId& leafRight, bool& leafLeftIsLiteral,
                                        bool& leafRightIsLiteral) -> bool {
      if (tree.node(operand).kind != ast::SyntaxKind::BinaryExpr) return false;
      const auto op = static_cast<ast::BinaryOperatorKind>(
          tree.node(operand).payload.words[ast::kBinaryExprOpWord]);
      if (!isArithmeticBinaryOperator(op)) return false;
      const ast::NodeId innerLeft(tree.node(operand).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId innerRight(tree.node(operand).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(innerLeft) || !tree.contains(innerRight)) return false;
      const bool innerLeftIdent = tree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool innerRightIdent = tree.node(innerRight).kind == ast::SyntaxKind::IdentExpr;
      const bool innerLeftLiteral = isScalarLiteral(tree.node(innerLeft).kind);
      const bool innerRightLiteral = isScalarLiteral(tree.node(innerRight).kind);
      if ((!innerLeftIdent && !innerLeftLiteral) || (!innerRightIdent && !innerRightLiteral)) {
        return false;
      }
      leafLeft = innerLeft;
      leafRight = innerRight;
      leafLeftIsLiteral = innerLeftLiteral;
      leafRightIsLiteral = innerRightLiteral;
      return true;
    };
    ast::NodeId nestedLeft;
    ast::NodeId nestedRight;
    bool nestedLeftIsLiteral = false;
    bool nestedRightIsLiteral = false;
    const bool leftIsNestedArithmetic =
        !leftIdent && !leftLiteral &&
        classifyNestedArithmetic(left, nestedLeft, nestedRight, nestedLeftIsLiteral,
                                 nestedRightIsLiteral);
    const bool rightIsNestedArithmetic =
        !rightIdent && !rightLiteral && !leftIsNestedArithmetic &&
        classifyNestedArithmetic(right, nestedLeft, nestedRight, nestedLeftIsLiteral,
                                 nestedRightIsLiteral);
    if ((!leftIdent && !leftLiteral && !leftIsNestedArithmetic) ||
        (!rightIdent && !rightLiteral && !rightIsNestedArithmetic)) {
      return zc::none;
    }
    shape.conditionIsEquality = true;
    shape.conditionLeft = left;
    shape.conditionRight = right;
    shape.conditionLeftIsLiteral = !leftIdent && !leftIsNestedArithmetic;
    shape.conditionRightIsLiteral = !rightIdent && !rightIsNestedArithmetic;
    if (leftIsNestedArithmetic || rightIsNestedArithmetic) {
      shape.conditionLeftIsNestedArithmetic = leftIsNestedArithmetic;
      shape.conditionRightIsNestedArithmetic = rightIsNestedArithmetic;
      shape.nestedArithmeticLeft = nestedLeft;
      shape.nestedArithmeticRight = nestedRight;
      shape.nestedArithmeticLeftIsLiteral = nestedLeftIsLiteral;
      shape.nestedArithmeticRightIsLiteral = nestedRightIsLiteral;
    }
  } else if (tree.contains(condition) &&
             tree.node(condition).kind == ast::SyntaxKind::UnaryExpression) {
    // Detect the unary `!x` condition: a UnaryExpression with the LogicalNot
    // operator whose operand is an IdentExpr parameter/local reference or a
    // scalar literal. The HIR builder desugars `!x` to `x == false`, reusing
    // the comparison condition path.
    const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
        tree.node(condition).payload.words[ast::kUnaryExpressionOpWord]);
    if (unaryOp == ast::UnaryOperatorKind::LogicalNot) {
      const ast::NodeId operand(
          tree.node(condition).payload.words[ast::kUnaryExpressionOperandWord]);
      if (tree.contains(operand)) {
        const bool operandIdent = tree.node(operand).kind == ast::SyntaxKind::IdentExpr;
        const bool operandLiteral = isScalarLiteral(tree.node(operand).kind);
        if (operandIdent || operandLiteral) {
          shape.conditionIsUnary = true;
          shape.conditionUnaryOperand = operand;
          shape.conditionUnaryOperandIsLiteral = operandLiteral;
        }
      }
    }
  } else if (tree.contains(condition) && tree.node(condition).kind == ast::SyntaxKind::IdentExpr) {
    // A bare bool identifier condition (a parameter or local reference). The
    // HIR builder desugars it to `c == true`, reusing the comparison path.
    shape.conditionIsBoolReference = true;
  } else if (tree.contains(condition) &&
             tree.node(condition).kind == ast::SyntaxKind::BoolLiteral) {
    // A bare bool literal condition. The builder desugars it to
    // `<literal> == true`, so `if (true)` takes the then-arm and `if (false)`
    // the else-arm through the ordinary constant fold.
    shape.conditionIsBoolLiteral = true;
  } else if (tree.contains(condition) &&
             tree.node(condition).kind == ast::SyntaxKind::CallExpression) {
    // A direct call condition: the callee is an IdentExpr naming a free
    // function and every argument is a scalar literal or an identifier. The
    // body checker verifies the call returns bool; the HIR builder resolves
    // the checked call fact and lowers the call result as the conditional
    // discriminant.
    const ast::NodeId callee(tree.node(condition).payload.words[ast::kCallExpressionCalleeWord]);
    if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    const ast::NodeList arguments{
        tree.node(condition).payload.words[ast::kCallExpressionArgsFirstWord],
        tree.node(condition).payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(arguments)) return zc::none;
    for (const auto argument : tree.list(arguments)) {
      if (!tree.contains(argument)) return zc::none;
      if (tree.node(argument).kind != ast::SyntaxKind::IdentExpr &&
          !isScalarLiteral(tree.node(argument).kind)) {
        return zc::none;
      }
    }
    shape.conditionIsCall = true;
  }
  // A condition none of the classifications above recognizes (most commonly a
  // bare `true` / `false` literal) carries no carrier downstream: the builder
  // requires exactly one condition flag to be set. Leaving it claimed would
  // reach that requirement as an invariant failure, so decline here and let the
  // definition drain as the per-definition capability code instead.
  if (!shape.conditionIsEquality && !shape.conditionIsUnary && !shape.conditionIsBoolReference &&
      !shape.conditionIsBoolLiteral && !shape.conditionIsCall) {
    return zc::none;
  }
  return shape;
}

// One admitted arm value: a scalar literal, a bare identifier (parameter or
// local reference), or a one-level scalar arithmetic/comparison binary whose
// two leaf operands are each an identifier or a scalar literal. This is the
// value contract the leading-local conditional carrier resolves for its arms.
bool isLeadingLocalArmValue(const ast::Tree& tree, ast::NodeId armValue) {
  if (!tree.contains(armValue)) return false;
  if (isScalarLiteral(tree.node(armValue).kind)) return true;
  if (tree.node(armValue).kind == ast::SyntaxKind::IdentExpr) return true;
  if (tree.node(armValue).kind != ast::SyntaxKind::BinaryExpr) return false;
  const auto op = static_cast<ast::BinaryOperatorKind>(
      tree.node(armValue).payload.words[ast::kBinaryExprOpWord]);
  if (!isArithmeticBinaryOperator(op) && !isRelationalBinaryOperator(op)) return false;
  const ast::NodeId left(tree.node(armValue).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(armValue).payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return false;
  auto isLeaf = [&](ast::NodeId leaf) -> bool {
    return tree.node(leaf).kind == ast::SyntaxKind::IdentExpr ||
           isScalarLiteral(tree.node(leaf).kind);
  };
  return isLeaf(left) && isLeaf(right);
}

// One admitted match arm body: the arm's tail `return` and its leading `let`
// bindings. A multi-statement arm block is admitted only when every statement
// before the tail return is a `let id: T = <initializer>;` whose initializer is
// a scalar literal, a parameter reference, or a reference to an earlier binding
// in the same arm. Every other statement keeps the arm unsupported.
struct MatchArmBody final {
  ast::NodeId returnStatement;
  zc::Vector<SequentialLocalBinding> bindings;
};

// Classifies one match arm body. A bare `return` statement has no bindings; a
// block is admitted when its statements are K leading let bindings followed by
// one tail return. Returns none for any other shape.
zc::Maybe<MatchArmBody> matchArmBody(const ast::Tree& tree, ast::NodeId armBody) {
  if (!tree.contains(armBody)) return zc::none;
  if (tree.node(armBody).kind == ast::SyntaxKind::ReturnStmt) {
    return MatchArmBody{armBody, zc::Vector<SequentialLocalBinding>()};
  }
  if (tree.node(armBody).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const ast::NodeList stmts{tree.node(armBody).payload.words[ast::kBlockStmtStmtsFirstWord],
                            tree.node(armBody).payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(stmts) || stmts.size == 0) return zc::none;
  MatchArmBody body{};
  const size_t bindingCount = stmts.size - 1;
  for (size_t index = 0; index < bindingCount; ++index) {
    auto declaratorNode = localDeclarator(tree, tree.list(stmts)[index]);
    if (declaratorNode == zc::none) return zc::none;
    ast::NodeId declarator;
    ZC_IF_SOME(value, declaratorNode) { declarator = value; }
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    SequentialInitializerKind kind;
    size_t referencedLocal = 0;
    if (isScalarLiteral(tree.node(initializer).kind)) {
      kind = SequentialInitializerKind::Literal;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::IdentExpr) {
      kind = SequentialInitializerKind::ParameterReference;
      for (size_t earlier = 0; earlier < index; ++earlier) {
        if (matchesLocalReference(tree, body.bindings[earlier].pattern, initializer)) {
          kind = SequentialInitializerKind::LocalReference;
          referencedLocal = earlier;
          break;
        }
      }
    } else {
      return zc::none;
    }
    body.bindings.add(SequentialLocalBinding{
        declarator, pattern, initializer, kind, referencedLocal, zc::none, zc::none, zc::none,
        zc::none, ast::NodeId(), false, 0, ast::NodeId(), ast::NodeId(), ast::NodeId()});
  }
  auto item = statementItem(tree, tree.list(stmts)[bindingCount]);
  if (item == zc::none) return zc::none;
  ast::NodeId tail;
  ZC_IF_SOME(value, item) { tail = value; }
  if (tree.node(tail).kind != ast::SyntaxKind::ReturnStmt) return zc::none;
  body.returnStatement = tail;
  return body;
}

// Classifies one statement as the match-return shape: a match whose
// scrutinee is a bare identifier (a bool, integer, or enum parameter
// reference) and whose arms each tail-return a scalar literal. A bool match
// has one arm for `true` and one for `false`, or one literal arm plus a
// `default` (wildcard) arm covering the remaining bool value; it reuses the
// conditional fields (`condition`, `thenReturnValue`, `elseReturnValue`) so
// the HIR builder lowers it through the bare-parameter conditional path. An
// integer match has one or more integer-literal arms plus a `default` arm
// covering the open integer domain; a single literal arm sets `isMatchEquality`
// and carries the pattern literal node so the HIR builder synthesizes
// `scrutinee == literal` through the equality conditional path, while two or
// more literal arms set `isMatchChainedEquality` and carry all literal nodes
// and return values for a chained conditional. An enum match has N (>= 2)
// unit-variant pattern arms on the closed enum domain; two arms route through
// the equality path and three or more through the chained path with the last
// arm as the else branch. Returns none for every other statement.
zc::Maybe<FunctionReturnShape> matchReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                ast::NodeId statement) {
  if (!tree.contains(statement) || tree.node(statement).kind != ast::SyntaxKind::MatchStmt) {
    return zc::none;
  }
  const auto& matchNode = tree.node(statement);
  const ast::NodeId scrutinee(matchNode.payload.words[ast::kMatchStmtScrutineeWord]);
  if (!tree.contains(scrutinee) || tree.node(scrutinee).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                           matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
  if (!tree.contains(arms) || arms.size < 2) return zc::none;
  zc::Maybe<ast::NodeId> trueValue;
  zc::Maybe<ast::NodeId> falseValue;
  zc::Maybe<ast::NodeId> defaultValue;
  bool sawDefault = false;
  zc::Vector<ast::NodeId> intLiteralNodes;
  zc::Vector<ast::NodeId> intLiteralValues;
  zc::Maybe<ast::NodeId> guardNode;
  bool sawEnumPattern = false;
  zc::Vector<ast::NodeId> enumPatternNodes;
  zc::Vector<ast::NodeId> enumReturnValues;
  // Destructure (tuple-variant) pattern tracking. When any arm carries a
  // tuple-variant pattern, every arm must be one; the IdentifierPattern node
  // inside each pattern's single-arg payload is recorded for the builder.
  bool sawDestructurePattern = false;
  zc::Vector<ast::NodeId> destructureBindings;
  // True when at least one arm body leads with `let` bindings. The match then
  // lowers through the leading-local conditional carrier, and every arm value
  // follows the leading-local arm contract. The decision is made before the
  // arm walk so both arms are classified by one symmetric rule.
  bool sawArmBindings = false;
  for (size_t index = 0; index < arms.size; ++index) {
    const ast::NodeId armId = tree.list(arms)[index];
    if (!tree.contains(armId)) return zc::none;
    auto probe =
        matchArmBody(tree, ast::NodeId(tree.node(armId).payload.words[ast::kMatchArmStmtBodyWord]));
    if (probe != zc::none && ZC_ASSERT_NONNULL(probe).bindings.size() != 0) {
      sawArmBindings = true;
    }
  }
  for (size_t index = 0; index < arms.size; ++index) {
    const ast::NodeId armId = tree.list(arms)[index];
    if (!tree.contains(armId)) return zc::none;
    const auto& arm = tree.node(armId);
    if (arm.kind != ast::SyntaxKind::MatchArmStmt) return zc::none;
    const ast::NodeId guard(arm.payload.words[ast::kMatchArmStmtGuardWord]);
    const bool hasGuard = tree.contains(guard);
    const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
    if (!tree.contains(pattern)) return zc::none;
    // A literal pattern carries its bool value explicitly or its integer
    // literal node; a wildcard (default) arm covers the remaining domain and
    // is assigned after both arms are read.
    bool isLiteral = false;
    bool literalValue = false;
    bool isIntLiteral = false;
    if (tree.node(pattern).kind == ast::SyntaxKind::LiteralPattern) {
      const ast::NodeId literal(tree.node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
      if (!tree.contains(literal)) return zc::none;
      if (tree.node(literal).kind == ast::SyntaxKind::BoolLiteral) {
        if (intLiteralNodes.size() > 0) return zc::none;
        isLiteral = true;
        literalValue = tree.node(literal).payload.words[ast::kBoolLiteralValueWord] != 0;
      } else if (tree.node(literal).kind == ast::SyntaxKind::IntLiteral) {
        if (sawDefault) return zc::none;
        isIntLiteral = true;
        intLiteralNodes.add(literal);
      } else {
        return zc::none;
      }
    } else if (tree.node(pattern).kind == ast::SyntaxKind::WildcardPattern) {
      if (sawDefault) return zc::none;
      sawDefault = true;
    } else if (tree.node(pattern).kind == ast::SyntaxKind::EnumPattern) {
      // An enum variant pattern. Unit-variant patterns (e.g., `Color::Red`)
      // lower to the equality conditional path; the variant discriminant is
      // read from the checker's literal fact by the builder. Tuple-variant
      // patterns (e.g., `Result::Ok(v)`) carry payload bindings that require
      // downcast + field extraction; the IdentifierPattern inside the single
      // payload arg is recorded for the builder. Mixing unit and tuple
      // variants in one match is rejected.
      const uint32_t argsSize = tree.node(pattern).payload.words[ast::kEnumPatternArgsSizeWord];
      const bool isTupleVariant = argsSize != 0;
      if (isTupleVariant) {
        if (sawEnumPattern && !sawDestructurePattern) return zc::none;
        if (argsSize != 1) return zc::none;
        const ast::NodeList args{tree.node(pattern).payload.words[ast::kEnumPatternArgsFirstWord],
                                 argsSize};
        if (!tree.contains(args) || args.size != 1) return zc::none;
        const ast::NodeId binding = tree.list(args)[0];
        if (!tree.contains(binding) ||
            tree.node(binding).kind != ast::SyntaxKind::IdentifierPattern) {
          return zc::none;
        }
        sawDestructurePattern = true;
        destructureBindings.add(binding);
      } else {
        if (sawDestructurePattern) return zc::none;
      }
      if (intLiteralNodes.size() > 0 || sawDefault) return zc::none;
      sawEnumPattern = true;
      enumPatternNodes.add(pattern);
    } else {
      return zc::none;
    }
    // A guard is admitted only on the true arm of a bool match. The guard must
    // be a single binary expression whose one operand is a bare identifier and
    // whose other operand is a scalar literal. The HIR builder lowers the
    // match to a conjunctive condition (scrutinee AND guard) keeping the
    // four-block diamond CFG.
    if (hasGuard) {
      if (isIntLiteral || !isLiteral || !literalValue || guardNode != zc::none) { return zc::none; }
      if (tree.node(guard).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
      const ast::NodeId guardLeft(tree.node(guard).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId guardRight(tree.node(guard).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(guardLeft) || !tree.contains(guardRight)) return zc::none;
      const bool leftIdent = tree.node(guardLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool rightIdent = tree.node(guardRight).kind == ast::SyntaxKind::IdentExpr;
      if (leftIdent == rightIdent) return zc::none;
      const ast::NodeId guardLiteral = leftIdent ? guardRight : guardLeft;
      if (!isScalarLiteral(tree.node(guardLiteral).kind)) return zc::none;
      guardNode = guard;
    }
    const ast::NodeId armBody(arm.payload.words[ast::kMatchArmStmtBodyWord]);
    auto classifiedBody = matchArmBody(tree, armBody);
    if (classifiedBody == zc::none) return zc::none;
    MatchArmBody armBodyValue = zc::mv(classifiedBody).orDefault(MatchArmBody{});
    if (armBodyValue.bindings.size() != 0) {
      // A multi-statement arm hoists its leading let bindings to the
      // leading-local conditional carrier. That carrier resolves each binding
      // against the arm's own bindings and the function parameters, so the
      // hoist is admitted only for the bool-match shape (a guard left-folds
      // the scrutinee, which the hoisted bindings cannot precede).
      if (sawEnumPattern || sawDestructurePattern || isIntLiteral || hasGuard || !sawArmBindings) {
        return zc::none;
      }
    }
    const ast::NodeId returnStmt = armBodyValue.returnStatement;
    const ast::NodeId returnValue(tree.node(returnStmt).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(returnValue)) { return zc::none; }
    // Destructure arms return the pattern binding directly (an IdentExpr);
    // unit-variant and literal arms return scalar literals. Once any arm hoists
    // leading bindings, every arm is admitted by the leading-local arm
    // contract, which strictly contains the scalar-literal contract.
    const bool isDestructureArm = sawDestructurePattern;
    if (isDestructureArm) {
      if (tree.node(returnValue).kind != ast::SyntaxKind::IdentExpr) { return zc::none; }
    } else if (sawArmBindings) {
      if (!isLeadingLocalArmValue(tree, returnValue)) { return zc::none; }
    } else {
      if (!isScalarLiteral(tree.node(returnValue).kind)) { return zc::none; }
    }
    if (isIntLiteral) {
      intLiteralValues.add(returnValue);
    } else if (isLiteral) {
      if (literalValue) {
        if (trueValue != zc::none) return zc::none;
        trueValue = returnValue;
      } else {
        if (falseValue != zc::none) return zc::none;
        falseValue = returnValue;
      }
    } else if (sawEnumPattern) {
      enumReturnValues.add(returnValue);
    } else {
      defaultValue = returnValue;
    }
  }
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = statement;
  shape.value = statement;
  shape.isConditional = true;
  shape.isMatchReturn = true;
  shape.matchHasDefaultArm = sawDefault;
  shape.condition = scrutinee;
  shape.matchStatement = statement;
  shape.matchArmHasBindings = sawArmBindings;
  if (sawArmBindings) {
    // The hoisted form lowers through the leading-local conditional carrier,
    // which classifies a bare bool scrutinee as a bool reference.
    shape.conditionIsBoolReference = true;
  }
  if (sawEnumPattern) {
    // Enum match: N variant pattern arms on a closed enum domain. Two
    // arms lower to the equality conditional path; three or more lower to the
    // chained conditional path with the last arm as the else branch. The HIR
    // builder reads each variant discriminant from the checker's literal fact
    // on the EnumPattern node and synthesizes `scrutinee == discriminant`.
    // When the patterns are tuple-variants, the builder additionally
    // synthesizes downcast + field extraction and binds the payload.
    if (enumPatternNodes.size() < 2 || enumPatternNodes.size() != enumReturnValues.size()) {
      return zc::none;
    }
    if (sawDestructurePattern) {
      if (destructureBindings.size() != enumPatternNodes.size()) { return zc::none; }
      shape.isMatchEnumDestructure = true;
      for (size_t i = 0; i < destructureBindings.size(); ++i) {
        shape.matchDestructureBindings.add(destructureBindings[i]);
      }
    }
    if (enumPatternNodes.size() == 2) {
      shape.isMatchEnum = true;
      shape.isMatchEquality = true;
      shape.matchEqualityLiteral = enumPatternNodes[0];
      shape.conditionIsEquality = true;
      shape.conditionLeft = scrutinee;
      shape.conditionRight = enumPatternNodes[0];
      shape.conditionLeftIsLiteral = false;
      shape.conditionRightIsLiteral = true;
      shape.thenReturnValue = enumReturnValues[0];
      shape.elseReturnValue = enumReturnValues[1];
      return shape;
    }
    // N >= 3: chained conditional path. The first N-1 arms are the chained
    // equality comparisons; the Nth arm is the else branch.
    shape.isMatchEnum = true;
    shape.isMatchChainedEquality = true;
    const size_t chainedCount = enumPatternNodes.size() - 1;
    for (size_t i = 0; i < chainedCount; ++i) {
      shape.matchChainedLiterals.add(enumPatternNodes[i]);
      shape.matchChainedThenValues.add(enumReturnValues[i]);
    }
    shape.matchChainedElseValue = enumReturnValues[chainedCount];
    shape.thenReturnValue = shape.matchChainedThenValues[0];
    shape.elseReturnValue = shape.matchChainedElseValue;
    return shape;
  }
  if (intLiteralNodes.size() > 0) {
    if (!sawDefault || intLiteralValues.size() != intLiteralNodes.size() ||
        defaultValue == zc::none) {
      return zc::none;
    }
    ast::NodeId elseNode;
    ZC_IF_SOME(value, defaultValue) { elseNode = value; }
    if (intLiteralNodes.size() == 1) {
      // Single literal arm plus default: equality conditional path.
      shape.isMatchEquality = true;
      shape.matchEqualityLiteral = intLiteralNodes[0];
      shape.conditionIsEquality = true;
      shape.conditionLeft = scrutinee;
      shape.conditionRight = intLiteralNodes[0];
      shape.conditionLeftIsLiteral = false;
      shape.conditionRightIsLiteral = true;
      shape.thenReturnValue = intLiteralValues[0];
      shape.elseReturnValue = elseNode;
      return shape;
    }
    // Two or more literal arms plus default: chained conditional path.
    shape.isMatchChainedEquality = true;
    shape.matchChainedLiterals = zc::mv(intLiteralNodes);
    shape.matchChainedThenValues = zc::mv(intLiteralValues);
    shape.matchChainedElseValue = elseNode;
    // Populate the shared then/else slots so the conditional setup code can
    // resolve the return type; all arms share the function's return type.
    shape.thenReturnValue = shape.matchChainedThenValues[0];
    shape.elseReturnValue = elseNode;
    return shape;
  }
  // Assign the default arm to the missing bool value.
  if (sawDefault) {
    if (trueValue != zc::none && falseValue == zc::none) {
      falseValue = defaultValue;
    } else if (falseValue != zc::none && trueValue == zc::none) {
      trueValue = defaultValue;
    } else {
      return zc::none;
    }
  } else if (trueValue == zc::none || falseValue == zc::none) {
    return zc::none;
  }
  // A guard is admitted only when the default arm covers the remaining bool
  // domain, so the conjunctive condition (scrutinee AND guard) is semantically
  // exact: the false arm is the default, and the guard further constrains the
  // true arm. A guard without a default arm would leave the guard-false case
  // uncovered and is rejected here.
  if (guardNode != zc::none && !sawDefault) return zc::none;
  ast::NodeId trueNode;
  ast::NodeId falseNode;
  ZC_IF_SOME(value, trueValue) { trueNode = value; }
  ZC_IF_SOME(value, falseValue) { falseNode = value; }
  shape.thenReturnValue = trueNode;
  shape.elseReturnValue = falseNode;
  ZC_IF_SOME(guard, guardNode) {
    shape.hasMatchGuard = true;
    shape.matchGuard = guard;
  }
  return shape;
}

zc::Maybe<ast::NodeId> localBorrowReference(const ast::Tree& tree, ast::NodeId expression) {
  if (!tree.contains(expression) ||
      tree.node(expression).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      tree.node(expression).payload.words[ast::kUnaryExpressionOpWord]);
  if (operation != ast::UnaryOperatorKind::Ref && operation != ast::UnaryOperatorKind::RefMut) {
    return zc::none;
  }
  const ast::NodeId operand(tree.node(expression).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  return operand;
}

}  // namespace

zc::Maybe<ast::NodeId> reborrowReference(const ast::Tree& tree, ast::NodeId expression) {
  if (!tree.contains(expression) ||
      tree.node(expression).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      tree.node(expression).payload.words[ast::kUnaryExpressionOpWord]);
  if (operation != ast::UnaryOperatorKind::Ref && operation != ast::UnaryOperatorKind::RefMut) {
    return zc::none;
  }
  const ast::NodeId dereference(
      tree.node(expression).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(dereference) ||
      tree.node(dereference).kind != ast::SyntaxKind::UnaryExpression ||
      static_cast<ast::UnaryOperatorKind>(
          tree.node(dereference).payload.words[ast::kUnaryExpressionOpWord]) !=
          ast::UnaryOperatorKind::Deref) {
    return zc::none;
  }
  const ast::NodeId reference(
      tree.node(dereference).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(reference) || tree.node(reference).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  return reference;
}

// Extracts the per-sub-binding sequential bindings from a tuple-destructure
// let statement (`let (a, b) = (e0, e1);`). Each sub-pattern must be an
// identifier and each tuple element must be a scalar literal; the result is
// one Literal-kind binding per element, ready for the sequential-local path.
// Returns none when the statement is not a tuple-destructure let or any
// sub-pattern or element is outside the admitted slice.
zc::Maybe<zc::Vector<SequentialLocalBinding>> tryTupleDestructureBindings(const ast::Tree& tree,
                                                                          ast::NodeId statement) {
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
  if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::TuplePattern ||
      !tree.contains(initializer) || tree.node(initializer).kind != ast::SyntaxKind::TupleLiteral) {
    return zc::none;
  }
  const auto& tuplePattern = tree.node(pattern);
  const ast::NodeList subPatterns{tuplePattern.payload.words[ast::kTuplePatternPatsFirstWord],
                                  tuplePattern.payload.words[ast::kTuplePatternPatsSizeWord]};
  const auto& tupleLiteral = tree.node(initializer);
  const ast::NodeList elements{tupleLiteral.payload.words[ast::kTupleLiteralElemsFirstWord],
                               tupleLiteral.payload.words[ast::kTupleLiteralElemsSizeWord]};
  if (!tree.contains(subPatterns) || !tree.contains(elements) ||
      subPatterns.size != elements.size || subPatterns.size == 0) {
    return zc::none;
  }
  zc::Vector<SequentialLocalBinding> bindings;
  for (uint32_t i = 0; i < subPatterns.size; ++i) {
    const auto subPattern = tree.list(subPatterns)[i];
    const auto element = tree.list(elements)[i];
    if (!tree.contains(subPattern) ||
        tree.node(subPattern).kind != ast::SyntaxKind::IdentifierPattern ||
        !tree.contains(element) || !isScalarLiteral(tree.node(element).kind)) {
      return zc::none;
    }
    SequentialLocalBinding binding{};
    binding.declarator = declarator;
    binding.pattern = subPattern;
    binding.initializer = element;
    binding.initializerKind = SequentialInitializerKind::Literal;
    bindings.add(zc::mv(binding));
  }
  return bindings;
}

// Classifies a function body as the sequential N-local shape: N (>= 2) leading
// `let id: T = <literal | aggregate | identifier>;` statements followed by a
// single `return <identifier>;`. Each identifier initializer names an earlier
// local or a parameter; the return names one of the locals or a parameter.
// Returns none for any other body. The result is recomputed from the AST wher-
// ever the per-binding layout is needed, keeping FunctionReturnShape copyable
// and guaranteeing the producer and verifiers derive one identical layout.
zc::Maybe<SequentialLocalShape> sequentialLocalShape(const ast::Tree& tree, ast::NodeId body) {
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size < 2) return zc::none;
  // A statement-position scope contributes no value, so its body's statements
  // are spliced into the body in source order before classification.
  bool statementScopeSpliced = false;
  auto expanded = expandedStatementList(tree, statements, 0, statementScopeSpliced);
  if (expanded == zc::none) return zc::none;
  zc::Vector<ast::NodeId> statements_;
  ZC_IF_SOME(values, expanded) { statements_ = zc::mv(values); }
  if (statements_.size() < 2) return zc::none;
  const size_t bindingCount = statements_.size() - 1;
  SequentialLocalShape shape{};
  shape.body = body;
  shape.statementScopeExpanded = statementScopeSpliced;
  for (size_t index = 0; index < bindingCount; ++index) {
    // A tuple-destructure let (`let (a, b) = (e0, e1);`) expands into one
    // sequential binding per sub-pattern, reusing the literal-initializer
    // path for each element.
    auto tupleBindings = tryTupleDestructureBindings(tree, statements_[index]);
    if (tupleBindings != zc::none) {
      for (auto& binding : ZC_ASSERT_NONNULL(tupleBindings)) {
        shape.bindings.add(zc::mv(binding));
      }
      continue;
    }
    auto declaratorNode = localDeclarator(tree, statements_[index]);
    if (declaratorNode == zc::none) {
      // A non-declaration statement between the bindings and the return is a
      // plain scalar assignment: `mut s = 0; s = 41;`. Bindings and writes keep
      // source order, so a binding may not follow a write. A body spliced from
      // statement-position scopes admits any number of writes: each scope
      // contributes its own effects, and the sequential rail emits them in
      // source order. A raw body keeps the single-trailing-write bound of the
      // single-local write arm that claims it instead.
      if ((shape.localWrites.size() != 0 && !statementScopeSpliced) ||
          index + 1 >= statements_.size()) {
        return zc::none;
      }
      auto writeStatement = statementItem(tree, statements_[index]);
      if (writeStatement == zc::none) { return zc::none; }
      ast::NodeId statement;
      ZC_IF_SOME(writeItemValue, writeStatement) { statement = writeItemValue; }
      if (tree.node(statement).kind != ast::SyntaxKind::ExpressionStatement) { return zc::none; }
      const ast::NodeId assignment(
          tree.node(statement).payload.words[ast::kExpressionStatementExpressionWord]);
      if (!tree.contains(assignment) ||
          tree.node(assignment).kind != ast::SyntaxKind::AssignmentExpr ||
          static_cast<ast::AssignmentOperatorKind>(
              tree.node(assignment).payload.words[ast::kAssignmentExprOpWord]) !=
              ast::AssignmentOperatorKind::Assign) {
        return zc::none;
      }
      const ast::NodeId target(tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
      const ast::NodeId writeValue(
          tree.node(assignment).payload.words[ast::kAssignmentExprRhsWord]);
      if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(writeValue)) {
        return zc::none;
      }
      size_t targetBinding = 0;
      bool targetResolved = false;
      for (size_t binding = 0; binding < shape.bindings.size(); ++binding) {
        if (matchesLocalReference(tree, shape.bindings[binding].pattern, target)) {
          targetBinding = binding;
          targetResolved = true;
          break;
        }
      }
      if (!targetResolved) { return zc::none; }
      SequentialLocalWrite write{};
      write.statement = statement;
      write.targetBinding = targetBinding;
      write.value = writeValue;
      if (isScalarLiteral(tree.node(writeValue).kind)) {
        write.valueKind = SequentialInitializerKind::Literal;
      } else if (tree.node(writeValue).kind == ast::SyntaxKind::IdentExpr) {
        // An identifier value copies a parameter or one of the earlier
        // bindings. A binding reference is recorded against the body's binding
        // list so the lowerings read the source local's slot.
        write.valueKind = SequentialInitializerKind::ParameterReference;
        for (size_t earlier = 0; earlier < shape.bindings.size(); ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, writeValue)) {
            write.valueKind = SequentialInitializerKind::LocalReference;
            write.referencedBinding = earlier;
            break;
          }
        }
      } else {
        return zc::none;
      }
      shape.localWrites.add(zc::mv(write));
      continue;
    }
    if (shape.localWrites.size() != 0) { return zc::none; }
    ast::NodeId declarator;
    ZC_IF_SOME(value, declaratorNode) { declarator = value; }
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    ast::NodeId initializer(tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    // RFC 0062 scope value: a scope-valued binding is desugared before
    // classification. The scope body's leading bindings are spliced into this
    // stream ahead of the current binding, and the block's trailing expression
    // becomes this binding's initializer, so the classification chain below and
    // every downstream consumer see the ordinary `let v = <value>` form instead
    // of an expression node that carries no checked fact of its own. A body
    // outside the admitted shape leaves the whole definition unclaimed.
    if (tree.node(initializer).kind == ast::SyntaxKind::ScopeExpression) {
      ast::NodeId scopeValue;
      auto flattened = scopeValueBindings(tree, initializer, scopeValue);
      if (flattened == zc::none) return zc::none;
      ZC_IF_SOME(inner, flattened) {
        for (auto& binding : inner) { shape.bindings.add(zc::mv(binding)); }
      }
      initializer = scopeValue;
    }
    // Every binding spliced so far, including a scope body's, is a
    // candidate reference target for this binding's initializer.
    const size_t earlierCount = shape.bindings.size();
    SequentialInitializerKind kind;
    size_t referencedLocal = 0;
    zc::Maybe<SequentialBinaryOperand> leftOperand;
    zc::Maybe<SequentialBinaryOperand> rightOperand;
    zc::Maybe<checker::PrimitiveOperation> unaryOperation;
    zc::Maybe<SequentialBinaryOperand> unaryOperand;
    ast::NodeId castInnerNode;
    bool castInnerIsLocal = false;
    size_t castReferencedLocal = 0;
    ast::NodeId ternaryCondNode;
    ast::NodeId ternaryThenNode;
    ast::NodeId ternaryElseNode;
    bool ternaryConditionIsLocal = false;
    bool ternaryConditionIsLiteral = false;
    bool matchHasDefaultArm = false;
    if (isScalarLiteral(tree.node(initializer).kind)) {
      kind = SequentialInitializerKind::Literal;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::StructLiteralExpr ||
               tree.node(initializer).kind == ast::SyntaxKind::ArrayLiteral) {
      kind = SequentialInitializerKind::Aggregate;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::IdentExpr) {
      kind = SequentialInitializerKind::ParameterReference;
      for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
        if (matchesLocalReference(tree, shape.bindings[earlier].pattern, initializer)) {
          kind = SequentialInitializerKind::LocalReference;
          referencedLocal = earlier;
          break;
        }
      }
    } else if (isLiteralArithmeticFoldSyntax(tree, initializer) &&
               !tree.contains(ast::NodeId(
                   tree.node(declarator).payload.words[ast::kVariableDeclaratorTyWord]))) {
      // An unannotated `let x = 40 + 2;`. The body checker folds the operation
      // to an integer literal fact, so the binding lowers to a scalar literal
      // with no Call/dispatch fact. This must precede the PrimitiveBinary
      // branch for the same reason as the string-concat fold. The annotated
      // spelling keeps PrimitiveBinary: its annotation anchors the operand type
      // and that rail already emits the binary.
      kind = SequentialInitializerKind::FoldedLiteralArithmetic;
    } else if (isStringConcatFoldInitializer(tree, initializer)) {
      // A string-concat fold `"a" + "b"`. The checker folds the concatenation
      // to a string constant; the builder lowers it to a scalar literal. This
      // must precede the PrimitiveBinary branch because `+` is a primitive
      // binary operator, but the fold carries no Call/dispatch facts.
      kind = SequentialInitializerKind::FoldedStringConcat;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::BinaryExpr &&
               isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
                   tree.node(initializer).payload.words[ast::kBinaryExprOpWord]))) {
      // A primitive binary operation whose operands are each a scalar literal, a
      // parameter reference, a reference to an earlier local, or (for at most one
      // operand) a nested one-level primitive binary, with at least one reference
      // or nested operand. Each leaf operand is classified against the earlier
      // bindings the same way an identifier initializer is.
      const ast::NodeId binaryLeft(tree.node(initializer).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(initializer).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(binaryLeft) || !tree.contains(binaryRight)) return zc::none;
      // Classifies a leaf operand: a scalar literal, a parameter reference, or a
      // reference to an earlier local. A leaf operand is never a binary, so this
      // keeps two-level nesting unsupported.
      auto classifyLeaf = [&](ast::NodeId operandNode) -> zc::Maybe<SequentialBinaryLeafOperand> {
        if (isScalarLiteral(tree.node(operandNode).kind)) {
          return SequentialBinaryLeafOperand{operandNode, SequentialBinaryOperandKind::Literal, 0};
        }
        if (tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) return zc::none;
        for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, operandNode)) {
            return SequentialBinaryLeafOperand{
                operandNode, SequentialBinaryOperandKind::LocalReference, earlier};
          }
        }
        return SequentialBinaryLeafOperand{operandNode,
                                           SequentialBinaryOperandKind::ParameterReference, 0};
      };
      auto classifyOperand = [&](ast::NodeId operandNode) -> zc::Maybe<SequentialBinaryOperand> {
        if (tree.node(operandNode).kind == ast::SyntaxKind::BinaryExpr &&
            isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
                tree.node(operandNode).payload.words[ast::kBinaryExprOpWord]))) {
          // A nested one-level primitive binary. Its two leaf operands are
          // classified; at least one must be a reference and neither may be a
          // further binary.
          const ast::NodeId nestedLeft(
              tree.node(operandNode).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId nestedRight(
              tree.node(operandNode).payload.words[ast::kBinaryExprRhsWord]);
          if (!tree.contains(nestedLeft) || !tree.contains(nestedRight)) return zc::none;
          auto innerLeft = classifyLeaf(nestedLeft);
          auto innerRight = classifyLeaf(nestedRight);
          if (innerLeft == zc::none || innerRight == zc::none) return zc::none;
          bool innerLeftLiteral = false;
          bool innerRightLiteral = false;
          ZC_IF_SOME(value, innerLeft) {
            innerLeftLiteral = value.kind == SequentialBinaryOperandKind::Literal;
          }
          ZC_IF_SOME(value, innerRight) {
            innerRightLiteral = value.kind == SequentialBinaryOperandKind::Literal;
          }
          if (innerLeftLiteral && innerRightLiteral) return zc::none;
          zc::Maybe<checker::PrimitiveOperation> nestedOperation;
          ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(static_cast<ast::BinaryOperatorKind>(
                               tree.node(operandNode).payload.words[ast::kBinaryExprOpWord]))) {
            if (kind.variant().is<checker::PrimitiveOperation>()) {
              nestedOperation = kind.variant().get<checker::PrimitiveOperation>();
            }
          }
          if (nestedOperation == zc::none) return zc::none;
          return SequentialBinaryOperand{operandNode,
                                         SequentialBinaryOperandKind::NestedBinary,
                                         0,
                                         zc::mv(nestedOperation),
                                         zc::mv(innerLeft),
                                         zc::mv(innerRight)};
        }
        auto leaf = classifyLeaf(operandNode);
        if (leaf == zc::none) return zc::none;
        SequentialBinaryOperand operand{};
        ZC_IF_SOME(value, leaf) {
          operand.node = value.node;
          operand.kind = value.kind;
          operand.referencedLocal = value.referencedLocal;
        }
        return operand;
      };
      // At most one operand may be a nested binary in this slice.
      const bool leftIsNested = tree.node(binaryLeft).kind == ast::SyntaxKind::BinaryExpr;
      const bool rightIsNested = tree.node(binaryRight).kind == ast::SyntaxKind::BinaryExpr;
      if (leftIsNested && rightIsNested) return zc::none;
      auto left = classifyOperand(binaryLeft);
      auto right = classifyOperand(binaryRight);
      if (left == zc::none || right == zc::none) return zc::none;
      // A literal-vs-literal binary is admitted structurally; the body checker
      // anchors the operand type from the enclosing annotation, and the
      // dead-erase filter removes a dead literal-vs-literal binding before
      // LIR lowering.
      kind = SequentialInitializerKind::PrimitiveBinary;
      leftOperand = zc::mv(left);
      rightOperand = zc::mv(right);
    } else if (tree.node(initializer).kind == ast::SyntaxKind::UnaryExpression) {
      const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
          tree.node(initializer).payload.words[ast::kUnaryExpressionOpWord]);
      const bool isIncrement = unaryOp == ast::UnaryOperatorKind::PreIncrement ||
                               unaryOp == ast::UnaryOperatorKind::PreDecrement;
      if (isIncrement) {
        // A prefix increment/decrement (`++x` / `--x`) over one operand that is
        // an identifier naming an earlier local. The builder desugars this to
        // a binary write (`x = x +/- 1`) followed by a local-reference
        // initializer for the binding. The operand must be a local (never a
        // parameter) because the desugar writes to it.
        const ast::NodeId unaryOperandNode(
            tree.node(initializer).payload.words[ast::kUnaryExpressionOperandWord]);
        if (!tree.contains(unaryOperandNode) ||
            tree.node(unaryOperandNode).kind != ast::SyntaxKind::IdentExpr) {
          return zc::none;
        }
        SequentialBinaryOperand classified{};
        classified.node = unaryOperandNode;
        classified.kind = SequentialBinaryOperandKind::ParameterReference;
        for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, unaryOperandNode)) {
            classified.kind = SequentialBinaryOperandKind::LocalReference;
            classified.referencedLocal = earlier;
            break;
          }
        }
        if (classified.kind != SequentialBinaryOperandKind::LocalReference) return zc::none;
        auto operation = checker::OperatorKind::fromUnary(unaryOp);
        if (operation == zc::none) return zc::none;
        if (!ZC_ASSERT_NONNULL(operation).variant().is<checker::PrimitiveOperation>())
          return zc::none;
        kind = SequentialInitializerKind::Increment;
        referencedLocal = classified.referencedLocal;
        unaryOperation = ZC_ASSERT_NONNULL(operation).variant().get<checker::PrimitiveOperation>();
        unaryOperand = zc::mv(classified);
      } else {
        // A primitive unary operation (`+` `-` `~` `!`) over one operand that is
        // an identifier naming an earlier local or a parameter. The builder
        // desugars the unary to an equivalent binary operation.
        const bool isPrimitiveUnary = unaryOp == ast::UnaryOperatorKind::Plus ||
                                      unaryOp == ast::UnaryOperatorKind::Minus ||
                                      unaryOp == ast::UnaryOperatorKind::LogicalNot ||
                                      unaryOp == ast::UnaryOperatorKind::BitNot;
        if (!isPrimitiveUnary) return zc::none;
        const ast::NodeId unaryOperandNode(
            tree.node(initializer).payload.words[ast::kUnaryExpressionOperandWord]);
        if (tree.contains(unaryOperandNode) &&
            tree.node(unaryOperandNode).kind == ast::SyntaxKind::IntLiteral) {
          // An integer-literal operand has no reference to anchor the operand
          // type, so the body checker folds the unary to an integer literal
          // fact. The binding lowers to that scalar constant.
          kind = SequentialInitializerKind::FoldedLiteralUnary;
        } else if (unaryOp == ast::UnaryOperatorKind::LogicalNot &&
                   tree.contains(unaryOperandNode) &&
                   tree.node(unaryOperandNode).kind == ast::SyntaxKind::BoolLiteral) {
          // A logical-not over a bool literal folds to a bool literal fact the
          // same way the integer spellings fold; the binding lowers to that
          // bool constant.
          kind = SequentialInitializerKind::FoldedLiteralUnary;
        } else {
          if (!tree.contains(unaryOperandNode) ||
              tree.node(unaryOperandNode).kind != ast::SyntaxKind::IdentExpr) {
            return zc::none;
          }
          SequentialBinaryOperand classified{};
          classified.node = unaryOperandNode;
          classified.kind = SequentialBinaryOperandKind::ParameterReference;
          for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
            if (matchesLocalReference(tree, shape.bindings[earlier].pattern, unaryOperandNode)) {
              classified.kind = SequentialBinaryOperandKind::LocalReference;
              classified.referencedLocal = earlier;
              break;
            }
          }
          auto operation = checker::OperatorKind::fromUnary(unaryOp);
          if (operation == zc::none) return zc::none;
          if (!ZC_ASSERT_NONNULL(operation).variant().is<checker::PrimitiveOperation>())
            return zc::none;
          kind = SequentialInitializerKind::PrimitiveUnary;
          unaryOperation =
              ZC_ASSERT_NONNULL(operation).variant().get<checker::PrimitiveOperation>();
          unaryOperand = zc::mv(classified);
        }
      }
    } else if (tree.node(initializer).kind == ast::SyntaxKind::PostfixExpression) {
      const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
          tree.node(initializer).payload.words[ast::kPostfixExpressionOpWord]);
      if (postfixOp == ast::PostfixOperatorKind::Increment ||
          postfixOp == ast::PostfixOperatorKind::Decrement) {
        // A postfix increment/decrement (`x++` / `x--`) over one operand that
        // is an identifier naming an earlier local. The builder desugars this
        // to a local-reference initializer (reading the old value) followed
        // by a binary write (`x = x +/- 1`). The operand must be a local
        // (never a parameter) because the desugar writes to it. The write
        // follows the binding, the reverse of the prefix form.
        const ast::NodeId postfixOperandNode(
            tree.node(initializer).payload.words[ast::kPostfixExpressionOperandWord]);
        if (!tree.contains(postfixOperandNode) ||
            tree.node(postfixOperandNode).kind != ast::SyntaxKind::IdentExpr) {
          return zc::none;
        }
        SequentialBinaryOperand classified{};
        classified.node = postfixOperandNode;
        classified.kind = SequentialBinaryOperandKind::ParameterReference;
        for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, postfixOperandNode)) {
            classified.kind = SequentialBinaryOperandKind::LocalReference;
            classified.referencedLocal = earlier;
            break;
          }
        }
        if (classified.kind != SequentialBinaryOperandKind::LocalReference) return zc::none;
        auto operation = checker::OperatorKind::fromPostfix(postfixOp);
        if (operation == zc::none) return zc::none;
        if (!ZC_ASSERT_NONNULL(operation).variant().is<checker::PrimitiveOperation>())
          return zc::none;
        kind = SequentialInitializerKind::PostfixIncrement;
        referencedLocal = classified.referencedLocal;
        unaryOperation = ZC_ASSERT_NONNULL(operation).variant().get<checker::PrimitiveOperation>();
        unaryOperand = zc::mv(classified);
      } else {
        return zc::none;
      }
    } else if (tree.node(initializer).kind == ast::SyntaxKind::CastExpression) {
      // An integer `as` cast whose inner expression is a scalar literal or an
      // identifier naming a parameter or an earlier binding. The builder keeps
      // the identifier spelling only when the cast is an identity conversion
      // (source and target the same integer type), which lowers to a plain
      // copy; widening and narrowing casts stay on the drain.
      const ast::NodeId castExpr(
          tree.node(initializer).payload.words[ast::kCastExpressionExprWord]);
      if (!tree.contains(castExpr) || (!isScalarLiteral(tree.node(castExpr).kind) &&
                                       tree.node(castExpr).kind != ast::SyntaxKind::IdentExpr)) {
        return zc::none;
      }
      // Float-to-int casts in let position are folded by the body checker into
      // a Literal fact, but the Cast lowering path expects a Cast fact.  Drain
      // to ZOM4099; return-position float casts have a dedicated shape.
      if (tree.node(castExpr).kind == ast::SyntaxKind::FloatLiteralExpr) { return zc::none; }
      if (tree.node(castExpr).kind == ast::SyntaxKind::IdentExpr) {
        castInnerNode = castExpr;
        for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, castExpr)) {
            castInnerIsLocal = true;
            castReferencedLocal = earlier;
            break;
          }
        }
      } else {
        castInnerNode = castExpr;
      }
      kind = SequentialInitializerKind::Cast;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::ConditionalExpr) {
      // A ternary conditional expression `cond ? then : else`. The condition
      // is a bool reference or a bool literal; both branches are scalar
      // literals of the same type. The builder lowers this to a conditional
      // select.
      const ast::NodeId cond(tree.node(initializer).payload.words[ast::kConditionalExprCondWord]);
      const ast::NodeId thenExpr(
          tree.node(initializer).payload.words[ast::kConditionalExprThenExprWord]);
      const ast::NodeId elseExpr(
          tree.node(initializer).payload.words[ast::kConditionalExprElseExprWord]);
      if (!tree.contains(cond) || !tree.contains(thenExpr) || !tree.contains(elseExpr)) {
        return zc::none;
      }
      const bool conditionIsLiteral = tree.node(cond).kind == ast::SyntaxKind::BoolLiteral;
      if ((tree.node(cond).kind != ast::SyntaxKind::IdentExpr && !conditionIsLiteral) ||
          !isScalarLiteral(tree.node(thenExpr).kind) ||
          !isScalarLiteral(tree.node(elseExpr).kind)) {
        return zc::none;
      }
      kind = SequentialInitializerKind::Ternary;
      ternaryCondNode = cond;
      ternaryThenNode = thenExpr;
      ternaryElseNode = elseExpr;
      if (conditionIsLiteral) {
        ternaryConditionIsLiteral = true;
      } else {
        for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, cond)) {
            ternaryConditionIsLocal = true;
            break;
          }
        }
      }
    } else if (tree.node(initializer).kind == ast::SyntaxKind::MatchExpr) {
      // A boolean match expression `match (scrutinee) { when true => e1;
      // when false => e2; [default => e3;] }`. This normalizes to the ternary
      // conditional-select path: the scrutinee becomes the condition, the
      // true-arm body becomes the then-branch, and the false-arm body becomes
      // the else-branch. An optional third default (wildcard) arm is
      // semantically unreachable for bool (true+false cover all bool values)
      // and is dropped; the count equations credit its checker-produced facts.
      const ast::NodeId scrutinee(
          tree.node(initializer).payload.words[ast::kMatchExprScrutineeWord]);
      const ast::NodeList arms{tree.node(initializer).payload.words[ast::kMatchExprArmsFirstWord],
                               tree.node(initializer).payload.words[ast::kMatchExprArmsSizeWord]};
      if (!tree.contains(scrutinee) || !tree.contains(arms) || (arms.size != 2 && arms.size != 3)) {
        return zc::none;
      }
      const bool conditionIsLiteral = tree.node(scrutinee).kind == ast::SyntaxKind::BoolLiteral;
      if (tree.node(scrutinee).kind != ast::SyntaxKind::IdentExpr && !conditionIsLiteral) {
        return zc::none;
      }
      if (arms.size == 3) {
        const ast::NodeId defaultArmId = tree.list(arms)[2];
        if (!tree.contains(defaultArmId) ||
            tree.node(defaultArmId).kind != ast::SyntaxKind::MatchArmExpr) {
          return zc::none;
        }
        const auto& defaultArm = tree.node(defaultArmId);
        const ast::NodeId defaultGuard(defaultArm.payload.words[ast::kMatchArmExprGuardWord]);
        if (tree.contains(defaultGuard)) return zc::none;
        const ast::NodeId defaultPattern(defaultArm.payload.words[ast::kMatchArmExprPatternWord]);
        if (!tree.contains(defaultPattern) ||
            tree.node(defaultPattern).kind != ast::SyntaxKind::WildcardPattern) {
          return zc::none;
        }
        const ast::NodeId defaultBody(defaultArm.payload.words[ast::kMatchArmExprBodyWord]);
        if (!tree.contains(defaultBody) || !isScalarLiteral(tree.node(defaultBody).kind)) {
          return zc::none;
        }
        matchHasDefaultArm = true;
      }
      zc::Maybe<ast::NodeId> trueArmBody;
      zc::Maybe<ast::NodeId> falseArmBody;
      for (size_t armIndex = 0; armIndex < 2; ++armIndex) {
        const ast::NodeId armId = tree.list(arms)[armIndex];
        if (!tree.contains(armId) || tree.node(armId).kind != ast::SyntaxKind::MatchArmExpr) {
          return zc::none;
        }
        const auto& arm = tree.node(armId);
        const ast::NodeId guard(arm.payload.words[ast::kMatchArmExprGuardWord]);
        if (tree.contains(guard)) return zc::none;
        const ast::NodeId pattern(arm.payload.words[ast::kMatchArmExprPatternWord]);
        if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::LiteralPattern) {
          return zc::none;
        }
        const ast::NodeId literal(
            tree.node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
        if (!tree.contains(literal) || tree.node(literal).kind != ast::SyntaxKind::BoolLiteral) {
          return zc::none;
        }
        const ast::NodeId body(arm.payload.words[ast::kMatchArmExprBodyWord]);
        if (!tree.contains(body) || !isScalarLiteral(tree.node(body).kind)) { return zc::none; }
        if (tree.node(literal).payload.words[ast::kBoolLiteralValueWord] != 0) {
          if (trueArmBody != zc::none) return zc::none;
          trueArmBody = body;
        } else {
          if (falseArmBody != zc::none) return zc::none;
          falseArmBody = body;
        }
      }
      if (trueArmBody == zc::none || falseArmBody == zc::none) { return zc::none; }
      kind = SequentialInitializerKind::Ternary;
      ternaryCondNode = scrutinee;
      ZC_IF_SOME(value, trueArmBody) { ternaryThenNode = value; }
      ZC_IF_SOME(value, falseArmBody) { ternaryElseNode = value; }
      if (conditionIsLiteral) {
        ternaryConditionIsLiteral = true;
      } else {
        for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, scrutinee)) {
            ternaryConditionIsLocal = true;
            break;
          }
        }
      }
    } else if (tree.node(initializer).kind == ast::SyntaxKind::MemberExpression &&
               static_cast<ast::MemberAccessKind>(
                   tree.node(initializer).payload.words[ast::kMemberExpressionAccessWord]) ==
                   ast::MemberAccessKind::Qualified) {
      // A qualified enum variant access `EnumName::Variant`. The builder
      // resolves the variant index from the binder and lowers it to an integer
      // constant.
      const ast::NodeId object(
          tree.node(initializer).payload.words[ast::kMemberExpressionObjectWord]);
      if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
        return zc::none;
      }
      kind = SequentialInitializerKind::EnumVariant;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::MemberExpression &&
               static_cast<ast::MemberAccessKind>(
                   tree.node(initializer).payload.words[ast::kMemberExpressionAccessWord]) ==
                   ast::MemberAccessKind::Dot) {
      // A string-length fold `s.length` where `s` is an earlier local
      // initialized with a string literal. The checker folded the byte length
      // to an integer constant; the builder lowers it to a scalar literal.
      const ast::NodeId object(
          tree.node(initializer).payload.words[ast::kMemberExpressionObjectWord]);
      const auto propertyName = tree.ident(
          ast::IdentId(tree.node(initializer).payload.words[ast::kMemberExpressionPropertyWord]));
      bool folded = false;
      if (propertyName == "length"_zc && tree.contains(object) &&
          tree.node(object).kind == ast::SyntaxKind::IdentExpr) {
        for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, object) &&
              tree.contains(shape.bindings[earlier].initializer) &&
              tree.node(shape.bindings[earlier].initializer).kind ==
                  ast::SyntaxKind::StringLiteralExpr) {
            folded = true;
            break;
          }
        }
      }
      if (!folded) return zc::none;
      kind = SequentialInitializerKind::FoldedStringLength;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::CallExpression) {
      // Either an enum tuple-variant construction `Enum::Variant(args)` or a
      // direct call to a module function `callee(args)`. The builder
      // dead-erases an unread construction binding, so no aggregate
      // representation is needed in HIR/MIR/LIR. A direct-call binding carries
      // `HirDirectCallExpression` as its initializer; whether the enclosing
      // body is one the lowerings emit is decided after materialization, by
      // hir::detail::matchCallThenLocalArithmetic.
      const ast::NodeId callee(
          tree.node(initializer).payload.words[ast::kCallExpressionCalleeWord]);
      if (!tree.contains(callee)) return zc::none;
      if (tree.node(callee).kind == ast::SyntaxKind::IdentExpr) {
        kind = SequentialInitializerKind::DirectCall;
      } else if (tree.node(callee).kind == ast::SyntaxKind::MemberExpression &&
                 static_cast<ast::MemberAccessKind>(
                     tree.node(callee).payload.words[ast::kMemberExpressionAccessWord]) ==
                     ast::MemberAccessKind::Qualified) {
        const ast::NodeId object(tree.node(callee).payload.words[ast::kMemberExpressionObjectWord]);
        if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
          return zc::none;
        }
        kind = SequentialInitializerKind::EnumVariantConstruction;
      } else {
        return zc::none;
      }
    } else {
      return zc::none;
    }
    shape.bindings.add(SequentialLocalBinding{
        declarator, pattern, initializer, kind, referencedLocal, zc::mv(leftOperand),
        zc::mv(rightOperand), zc::mv(unaryOperation), zc::mv(unaryOperand), castInnerNode,
        castInnerIsLocal, castReferencedLocal, ternaryCondNode, ternaryThenNode, ternaryElseNode,
        ternaryConditionIsLocal, ternaryConditionIsLiteral, matchHasDefaultArm});
  }
  auto returnItem = statementItem(tree, statements_[statements_.size() - 1]);
  if (returnItem == zc::none) return zc::none;
  ast::NodeId returnNode;
  ZC_IF_SOME(value, returnItem) { returnNode = value; }
  if (tree.node(returnNode).kind != ast::SyntaxKind::ReturnStmt) return zc::none;
  ast::NodeId returnValue(tree.node(returnNode).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(returnValue)) return zc::none;
  // Unwrap unsafe-block-wrapped returns so `return unsafe { x }` classifies the
  // same as `return x`; the unsafe boundary itself is retained by the outer
  // FunctionReturnShape via its own unsafe-block detection.  Nested unsafe
  // blocks are unwrapped layer by layer.
  while (tree.node(returnValue).kind == ast::SyntaxKind::UnsafeBlockExpr) {
    const ast::NodeId unsafeBody(
        tree.node(returnValue).payload.words[ast::kUnsafeBlockExprBodyWord]);
    if (!tree.contains(unsafeBody) || tree.node(unsafeBody).kind != ast::SyntaxKind::BlockStmt) {
      return zc::none;
    }
    const auto& unsafeBodyNode = tree.node(unsafeBody);
    const ast::NodeList unsafeStatements{
        unsafeBodyNode.payload.words[ast::kBlockStmtStmtsFirstWord],
        unsafeBodyNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(unsafeStatements) || unsafeStatements.empty()) return zc::none;
    auto innerItem = statementItem(tree, tree.list(unsafeStatements)[unsafeStatements.size - 1]);
    if (innerItem == zc::none) return zc::none;
    ast::NodeId innerStatement;
    ZC_IF_SOME(value, innerItem) { innerStatement = value; }
    if (tree.node(innerStatement).kind != ast::SyntaxKind::ExpressionStatement) return zc::none;
    returnValue = ast::NodeId(
        tree.node(innerStatement).payload.words[ast::kExpressionStatementExpressionWord]);
    if (!tree.contains(returnValue)) return zc::none;
  }
  // The trailing value is a bare identifier naming one of the leading bindings,
  // one primitive binary over those bindings and scalar literals, or a scalar
  // literal independent of every leading binding. The binary form reuses the
  // same leaf-operand rail as a binary binding initializer.
  const auto returnValueKind = tree.node(returnValue).kind;
  const bool returnIsScalarLiteral = isScalarLiteral(returnValueKind);
  // Whether each return-binary operand is itself a nested binary. Hoisted out
  // of the binary validation block so the trailing-write admission below sees
  // the same nesting bound.
  bool returnBinaryLeftIsNested = false;
  bool returnBinaryRightIsNested = false;
  if (returnValueKind != ast::SyntaxKind::IdentExpr &&
      returnValueKind != ast::SyntaxKind::BinaryExpr && !returnIsScalarLiteral) {
    return zc::none;
  }
  // Only the primitive operator families ride the trailing-binary rail: the
  // arithmetic, bitwise, and relational operators plus the logical
  // short-circuit pair. Any other binary spelling stays unclaimed so the
  // definition drains as the per-definition capability code rather than
  // reaching a lowering that cannot emit it.
  if (returnValueKind == ast::SyntaxKind::BinaryExpr) {
    const auto& returnBinaryNode = tree.node(returnValue);
    if (!isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
            returnBinaryNode.payload.words[ast::kBinaryExprOpWord]))) {
      return zc::none;
    }
    // At least one operand must name a value, mirroring the binding-initializer
    // rule. A literal-vs-literal pair has no operand-type anchor in return
    // position, so the body checker folds it to a constant instead of emitting
    // the call fact this rail resolves; leaving it unclaimed keeps it on the
    // per-definition capability drain.
    const ast::NodeId returnBinaryLeft(returnBinaryNode.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId returnBinaryRight(returnBinaryNode.payload.words[ast::kBinaryExprRhsWord]);
    // An operand contributes a type anchor when it is an identifier, or when it
    // is a one-level nested binary that itself has an identifier leaf.
    auto namesValue = [&](ast::NodeId operand) {
      if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) { return true; }
      if (tree.node(operand).kind != ast::SyntaxKind::BinaryExpr) { return false; }
      const auto& nested = tree.node(operand);
      return tree.node(ast::NodeId(nested.payload.words[ast::kBinaryExprLhsWord])).kind ==
                 ast::SyntaxKind::IdentExpr ||
             tree.node(ast::NodeId(nested.payload.words[ast::kBinaryExprRhsWord])).kind ==
                 ast::SyntaxKind::IdentExpr;
    };
    if (!namesValue(returnBinaryLeft) && !namesValue(returnBinaryRight)) { return zc::none; }
    // At most one operand may be a nested binary: the two inner leaf node ids
    // are a single shared window, the same bound the binding-initializer rail
    // applies.
    const bool leftIsNested = tree.node(returnBinaryLeft).kind == ast::SyntaxKind::BinaryExpr;
    const bool rightIsNested = tree.node(returnBinaryRight).kind == ast::SyntaxKind::BinaryExpr;
    if (leftIsNested && rightIsNested) { return zc::none; }
    returnBinaryLeftIsNested = leftIsNested;
    returnBinaryRightIsNested = rightIsNested;
  }
  shape.returnStatement = returnNode;
  shape.returnValue = returnValue;
  if (returnValueKind == ast::SyntaxKind::IdentExpr) {
    for (size_t index = 0; index < shape.bindings.size(); ++index) {
      if (matchesLocalReference(tree, shape.bindings[index].pattern, returnValue)) {
        shape.returnsLocal = index;
        break;
      }
    }
  }
  // When the return names neither a local nor a parameter, a scalar literal is
  // admitted: the returned constant is independent of every leading binding.
  if (shape.returnsLocal == zc::none && returnValueKind != ast::SyntaxKind::IdentExpr &&
      isScalarLiteral(returnValueKind)) {
    shape.returnsLiteral = true;
  }
  // A body with a trailing write returns the written local directly. A flat
  // primitive binary over the written locals (`s = 2; return 3 + s;`) is also
  // admitted: the writes dominate the binary and the sequential lowering
  // emits them in source order. A trailing parameter read (`s = 2; return z`)
  // is admitted the same way: the writes stay on the written local and the
  // return value pools a parameter reference. A nested binary operand or any
  // other return shape over writes has no layout here and stays on the
  // fail-closed drain.
  if (shape.localWrites.size() != 0 && shape.returnsLocal == zc::none && !shape.returnsLiteral) {
    const bool flatBinaryReturn = returnValueKind == ast::SyntaxKind::BinaryExpr &&
                                  !returnBinaryLeftIsNested && !returnBinaryRightIsNested;
    const bool parameterReturn = returnValueKind == ast::SyntaxKind::IdentExpr;
    if (!flatBinaryReturn && !parameterReturn) { return zc::none; }
  }
  return shape;
}

namespace {
// Visits every earlier-local index referenced by `binding`'s initializer: the
// LocalReference target, the local operands of a primitive binary (including
// nested arithmetic), the unary operand, or a ternary condition resolved by
// identifier matching against earlier patterns. Aggregate element references
// are scalar and are not tracked: a removed aggregate binding is skipped
// wholesale, and its scalar element sources stay as ordinary dead locals the
// pipeline lowers.
template <typename Visit>
void forEachBindingLocalReference(const ast::Tree& tree, const SequentialLocalShape& shape,
                                  size_t bindingIndex, Visit&& visit) {
  const auto& binding = shape.bindings[bindingIndex];
  if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
    visit(binding.referencedLocal);
  } else if (binding.initializerKind == SequentialInitializerKind::PrimitiveBinary) {
    for (const auto* operand : {&binding.leftOperand, &binding.rightOperand}) {
      ZC_IF_SOME(value, *operand) {
        if (value.kind == SequentialBinaryOperandKind::LocalReference) {
          visit(value.referencedLocal);
        }
        ZC_IF_SOME(nestedLeft, value.nestedLeft) {
          if (nestedLeft.kind == SequentialBinaryOperandKind::LocalReference) {
            visit(nestedLeft.referencedLocal);
          }
        }
        ZC_IF_SOME(nestedRight, value.nestedRight) {
          if (nestedRight.kind == SequentialBinaryOperandKind::LocalReference) {
            visit(nestedRight.referencedLocal);
          }
        }
      }
    }
  } else if (binding.initializerKind == SequentialInitializerKind::PrimitiveUnary) {
    ZC_IF_SOME(value, binding.unaryOperand) {
      if (value.kind == SequentialBinaryOperandKind::LocalReference) {
        visit(value.referencedLocal);
      }
    }
  } else if (binding.initializerKind == SequentialInitializerKind::Cast &&
             binding.castInnerIsLocal) {
    visit(binding.castReferencedLocal);
  } else if (binding.initializerKind == SequentialInitializerKind::Ternary) {
    if (binding.ternaryConditionIsLocal) {
      // The shape stores only the flag; the referenced binding is found by
      // matching the condition identifier against earlier patterns, the same
      // way the builder resolves it.
      for (size_t earlier = 0; earlier < bindingIndex; ++earlier) {
        if (matchesLocalReference(tree, shape.bindings[earlier].pattern, binding.ternaryCondNode)) {
          visit(earlier);
          break;
        }
      }
    }
  }
}
}  // namespace

zc::Vector<bool> deadSequentialBindings(const ast::Tree& tree, const SequentialLocalShape& shape) {
  const size_t count = shape.bindings.size();
  zc::Vector<bool> live;
  for (size_t i = 0; i < count; ++i) live.add(false);
  // The returned local is the seed of liveness.
  ZC_IF_SOME(returned, shape.returnsLocal) {
    if (returned < count) live[returned] = true;
  }
  // Propagate liveness backward through referenced locals until fixpoint.
  bool changed = true;
  while (changed) {
    changed = false;
    for (size_t i = 0; i < count; ++i) {
      if (!live[i]) continue;
      forEachBindingLocalReference(tree, shape, i, [&](size_t referenced) {
        if (referenced < count && !live[referenced]) {
          live[referenced] = true;
          changed = true;
        }
      });
    }
  }
  zc::Vector<bool> dead;
  for (size_t i = 0; i < count; ++i) dead.add(!live[i]);
  return dead;
}

zc::Vector<bool> erasureRelatedDeadBindings(const ast::Tree& tree,
                                            const SequentialLocalShape& shape,
                                            const zc::Vector<bool>& dead,
                                            const zc::Vector<ast::NodeId>& erasedInitializers) {
  const size_t count = shape.bindings.size();
  zc::Vector<bool> removed;
  for (size_t i = 0; i < count; ++i) removed.add(false);
  // Seed: dead bindings whose initializer is an admitted dead-erase coercion
  // site. Only these bindings (and their dead transitive references) may be
  // filtered; unrelated dead scalar locals stay in the shape so ordinary
  // sequential-local bodies lower unchanged.
  for (size_t i = 0; i < count; ++i) {
    if (!dead[i]) continue;
    for (const auto erased : erasedInitializers) {
      if (shape.bindings[i].initializer == erased) {
        removed[i] = true;
        break;
      }
    }
  }
  // Seed: dead string-literal bindings whose only reader is a string-length
  // fold (`s.length`). The checker folded the byte length to an integer
  // constant, so the string carrier is never read at runtime and can be
  // filtered without a string representation in HIR/MIR/LIR.
  for (size_t i = 0; i < count; ++i) {
    if (removed[i] || !dead[i]) continue;
    if (shape.bindings[i].initializerKind != SequentialInitializerKind::Literal) continue;
    if (!tree.contains(shape.bindings[i].initializer) ||
        tree.node(shape.bindings[i].initializer).kind != ast::SyntaxKind::StringLiteralExpr) {
      continue;
    }
    for (size_t later = i + 1; later < count; ++later) {
      if (shape.bindings[later].initializerKind != SequentialInitializerKind::FoldedStringLength) {
        continue;
      }
      const ast::NodeId memberObject(tree.node(shape.bindings[later].initializer)
                                         .payload.words[ast::kMemberExpressionObjectWord]);
      if (matchesLocalReference(tree, shape.bindings[i].pattern, memberObject)) {
        removed[i] = true;
        break;
      }
    }
  }
  // A removed binding drags its dead transitive references out of the lowered
  // shape: the HIR nodes that read them disappear with the removed binding, so
  // the references have no reader left. The LIR sequential slice admits scalar
  // locals only, so an aggregate source cannot stay behind.
  bool changed = true;
  while (changed) {
    changed = false;
    for (size_t i = 0; i < count; ++i) {
      if (!removed[i]) continue;
      forEachBindingLocalReference(tree, shape, i, [&](size_t referenced) {
        if (referenced < count && dead[referenced] && !removed[referenced]) {
          removed[referenced] = true;
          changed = true;
        }
      });
    }
  }
  // Constraint: a kept binding's references must be kept. If a removed binding
  // is still referenced by a kept binding, keep it (and its references,
  // transitively) so the lowered shape stays self-consistent. Such a shape
  // carries an aggregate or erased local the LIR slice cannot lower, so it is
  // rejected downstream; the filter never produces a broken remap.
  changed = true;
  while (changed) {
    changed = false;
    for (size_t i = 0; i < count; ++i) {
      if (removed[i]) continue;
      forEachBindingLocalReference(tree, shape, i, [&](size_t referenced) {
        if (referenced < count && removed[referenced]) {
          removed[referenced] = false;
          changed = true;
        }
      });
    }
    // A kept binding that is written from an earlier local keeps that source:
    // the write stays in the lowered shape, so an erased source it copies
    // cannot be removed.
    for (const auto& write : shape.localWrites) {
      if (write.valueKind != SequentialInitializerKind::LocalReference) continue;
      if (write.targetBinding >= count || removed[write.targetBinding]) continue;
      if (write.referencedBinding < count && removed[write.referencedBinding]) {
        removed[write.referencedBinding] = false;
        changed = true;
      }
    }
  }
  return removed;
}

SequentialLocalShape filterDeadSequentialBindings(const SequentialLocalShape& shape,
                                                  const zc::Vector<bool>& removed) {
  const size_t count = shape.bindings.size();
  // Build the old-to-new index map; removed bindings map to -1.
  zc::Vector<int> remap;
  for (size_t i = 0; i < count; ++i) remap.add(-1);
  size_t newCount = 0;
  for (size_t i = 0; i < count; ++i) {
    if (!removed[i]) remap[i] = static_cast<int>(newCount++);
  }
  SequentialLocalShape filtered{};
  filtered.body = shape.body;
  filtered.returnStatement = shape.returnStatement;
  filtered.returnValue = shape.returnValue;
  filtered.returnsLiteral = shape.returnsLiteral;
  for (size_t i = 0; i < count; ++i) {
    if (removed[i]) continue;
    SequentialLocalBinding binding = shape.bindings[i];
    if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
      const int mapped = remap[binding.referencedLocal];
      ZC_IREQUIRE(mapped >= 0, "kept binding must not reference a removed binding");
      binding.referencedLocal = static_cast<size_t>(mapped);
    }
    auto remapOperand = [&](SequentialBinaryOperand& operand) {
      if (operand.kind == SequentialBinaryOperandKind::LocalReference) {
        const int mapped = remap[operand.referencedLocal];
        ZC_IREQUIRE(mapped >= 0, "kept binding must not reference a removed binding");
        operand.referencedLocal = static_cast<size_t>(mapped);
      }
      ZC_IF_SOME(nestedLeft, operand.nestedLeft) {
        if (nestedLeft.kind == SequentialBinaryOperandKind::LocalReference) {
          const int mapped = remap[nestedLeft.referencedLocal];
          ZC_IREQUIRE(mapped >= 0, "kept binding must not reference a removed binding");
          nestedLeft.referencedLocal = static_cast<size_t>(mapped);
        }
      }
      ZC_IF_SOME(nestedRight, operand.nestedRight) {
        if (nestedRight.kind == SequentialBinaryOperandKind::LocalReference) {
          const int mapped = remap[nestedRight.referencedLocal];
          ZC_IREQUIRE(mapped >= 0, "kept binding must not reference a removed binding");
          nestedRight.referencedLocal = static_cast<size_t>(mapped);
        }
      }
    };
    ZC_IF_SOME(left, binding.leftOperand) { remapOperand(left); }
    ZC_IF_SOME(right, binding.rightOperand) { remapOperand(right); }
    ZC_IF_SOME(unary, binding.unaryOperand) { remapOperand(unary); }
    // The ternary condition local index is not stored in the shape; the builder
    // resolves it on-the-fly by matching the condition identifier against the
    // (filtered) earlier bindings, so no remapping is needed here.
    filtered.bindings.add(zc::mv(binding));
  }
  ZC_IF_SOME(returned, shape.returnsLocal) {
    const int mapped = remap[returned];
    ZC_IREQUIRE(mapped >= 0, "returned local must not be removed");
    filtered.returnsLocal = static_cast<size_t>(mapped);
  }
  for (auto write : shape.localWrites) {
    const int mappedTarget = remap[static_cast<int>(write.targetBinding)];
    ZC_IREQUIRE(mappedTarget >= 0, "written local must not be removed");
    write.targetBinding = static_cast<size_t>(mappedTarget);
    if (write.valueKind == SequentialInitializerKind::LocalReference) {
      const int mappedSource = remap[static_cast<int>(write.referencedBinding)];
      ZC_IREQUIRE(mappedSource >= 0, "copied local must not be removed");
      write.referencedBinding = static_cast<size_t>(mappedSource);
    }
    filtered.localWrites.add(zc::mv(write));
  }
  return filtered;
}

zc::Maybe<LeadingLocalConditionalShape> leadingLocalConditionalShape(const ast::Tree& tree,
                                                                     ast::NodeId body) {
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size < 1) return zc::none;
  // The tail is the conditional. An early-return body ends with the trailing
  // `return <value>;` instead, so the conditional sits one statement earlier
  // and the leading bindings are everything before it.
  size_t conditionalIndex = statements.size - 1;
  {
    auto tailItemCandidate = statementItem(tree, tree.list(statements)[conditionalIndex]);
    if (tailItemCandidate != zc::none) {
      ast::NodeId tailNode;
      ZC_IF_SOME(value, tailItemCandidate) { tailNode = value; }
      if (tree.node(tailNode).kind == ast::SyntaxKind::ReturnStmt && conditionalIndex > 0) {
        auto earlier = statementItem(tree, tree.list(statements)[conditionalIndex - 1]);
        if (earlier != zc::none) {
          ast::NodeId earlierNode;
          ZC_IF_SOME(value, earlier) { earlierNode = value; }
          if (tree.node(earlierNode).kind == ast::SyntaxKind::IfStmt) {
            conditionalIndex = conditionalIndex - 1;
          }
        }
      }
    }
  }
  const size_t bindingCount = conditionalIndex;
  LeadingLocalConditionalShape shape{};
  shape.body = body;
  for (size_t index = 0; index < bindingCount; ++index) {
    auto declaratorNode = localDeclarator(tree, tree.list(statements)[index]);
    if (declaratorNode == zc::none) return zc::none;
    ast::NodeId declarator;
    ZC_IF_SOME(value, declaratorNode) { declarator = value; }
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    SequentialInitializerKind kind;
    size_t referencedLocal = 0;
    zc::Maybe<SequentialBinaryOperand> leftOperand;
    zc::Maybe<SequentialBinaryOperand> rightOperand;
    if (isScalarLiteral(tree.node(initializer).kind)) {
      kind = SequentialInitializerKind::Literal;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::IdentExpr) {
      kind = SequentialInitializerKind::ParameterReference;
      for (size_t earlier = 0; earlier < index; ++earlier) {
        if (matchesLocalReference(tree, shape.bindings[earlier].pattern, initializer)) {
          kind = SequentialInitializerKind::LocalReference;
          referencedLocal = earlier;
          break;
        }
      }
    } else if (tree.node(initializer).kind == ast::SyntaxKind::BinaryExpr &&
               isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
                   tree.node(initializer).payload.words[ast::kBinaryExprOpWord]))) {
      // A primitive binary operation whose two leaf operands are each a scalar
      // literal, a parameter reference, or a reference to an earlier local.
      // Two-level nesting is unsupported (each leaf is never a binary).
      kind = SequentialInitializerKind::PrimitiveBinary;
      const ast::NodeId binaryLeft(tree.node(initializer).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(initializer).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(binaryLeft) || !tree.contains(binaryRight)) return zc::none;
      auto classifyLeaf = [&](ast::NodeId operandNode) -> zc::Maybe<SequentialBinaryOperand> {
        if (isScalarLiteral(tree.node(operandNode).kind)) {
          return SequentialBinaryOperand{
              operandNode, SequentialBinaryOperandKind::Literal, 0, zc::none, zc::none, zc::none};
        }
        if (tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) return zc::none;
        for (size_t earlier = 0; earlier < index; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, operandNode)) {
            return SequentialBinaryOperand{operandNode, SequentialBinaryOperandKind::LocalReference,
                                           earlier,     zc::none,
                                           zc::none,    zc::none};
          }
        }
        return SequentialBinaryOperand{operandNode, SequentialBinaryOperandKind::ParameterReference,
                                       0,           zc::none,
                                       zc::none,    zc::none};
      };
      leftOperand = classifyLeaf(binaryLeft);
      rightOperand = classifyLeaf(binaryRight);
      if (leftOperand == zc::none || rightOperand == zc::none) return zc::none;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::UnaryExpression) {
      // A logical-not over a bool literal folds to a bool literal fact, the
      // same fold the sequential-local binding classifier applies.
      const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
          tree.node(initializer).payload.words[ast::kUnaryExpressionOpWord]);
      const ast::NodeId unaryOperand(
          tree.node(initializer).payload.words[ast::kUnaryExpressionOperandWord]);
      if (unaryOp != ast::UnaryOperatorKind::LogicalNot || !tree.contains(unaryOperand) ||
          tree.node(unaryOperand).kind != ast::SyntaxKind::BoolLiteral) {
        return zc::none;
      }
      kind = SequentialInitializerKind::FoldedLiteralUnary;
    } else {
      return zc::none;
    }
    shape.bindings.add(SequentialLocalBinding{
        declarator, pattern, initializer, kind, referencedLocal, zc::mv(leftOperand),
        zc::mv(rightOperand), zc::none, zc::none, ast::NodeId(), false, 0, ast::NodeId(),
        ast::NodeId(), ast::NodeId()});
  }
  auto tailItem = statementItem(tree, tree.list(statements)[conditionalIndex]);
  if (tailItem == zc::none) return zc::none;
  ast::NodeId tailStatement;
  ZC_IF_SOME(value, tailItem) { tailStatement = value; }
  // The tail is either an explicit-else `if` or a two-arm bool `match`. A
  // match whose arms lead with `let` bindings reuses this carrier: its
  // scrutinee is a bare bool reference and each arm value follows the
  // leading-local arm contract. The arms' own bindings hoist after the body's
  // leading bindings, in arm order, so every initializer resolves against the
  // bindings that precede it.
  ast::NodeId thenValue;
  ast::NodeId elseValue;
  if (tree.node(tailStatement).kind == ast::SyntaxKind::IfStmt) {
    // An early-return body ends with `return <value>;` after the conditional;
    // that value stands in for the missing else arm.
    zc::Maybe<ast::NodeId> elseOverride;
    if (conditionalIndex + 1 < statements.size) {
      auto trailingItem = statementItem(tree, tree.list(statements)[conditionalIndex + 1]);
      if (trailingItem != zc::none) {
        ast::NodeId trailingNode;
        ZC_IF_SOME(value, trailingItem) { trailingNode = value; }
        if (tree.node(trailingNode).kind == ast::SyntaxKind::ReturnStmt) {
          const ast::NodeId trailingValue(
              tree.node(trailingNode).payload.words[ast::kReturnStmtValueWord]);
          if (tree.contains(trailingValue)) { elseOverride = trailingValue; }
        }
      }
    }
    auto conditional = conditionalReturnShape(tree, body, tailStatement, elseOverride);
    if (conditional == zc::none) return zc::none;
    shape.elseOverride = elseOverride;
    const auto& conditionalValue = ZC_ASSERT_NONNULL(conditional);
    if (!conditionalValue.conditionIsEquality && !conditionalValue.conditionIsUnary &&
        !conditionalValue.conditionIsBoolReference && !conditionalValue.conditionIsBoolLiteral) {
      return zc::none;
    }
    thenValue = conditionalValue.thenReturnValue;
    elseValue = conditionalValue.elseReturnValue;
    // A branch block that leads with `let` bindings hoists them ahead of the
    // conditional, exactly as a multi-statement match arm does below. Each
    // branch numbers its own local references from the start of that branch, so
    // shift them by the hoisted prefix length.
    const ast::NodeId thenStmt(tree.node(tailStatement).payload.words[ast::kIfStmtThenStmtWord]);
    const ast::NodeId elseStmt(tree.node(tailStatement).payload.words[ast::kIfStmtElseStmtWord]);
    // An if without an else has no else block to hoist from; its fall-through
    // value is the trailing return, which carries no bindings.
    const bool hasElseBlock =
        tree.contains(elseStmt) && tree.node(elseStmt).kind == ast::SyntaxKind::BlockStmt;
    zc::Vector<ast::NodeId> branchNodes;
    branchNodes.add(thenStmt);
    if (hasElseBlock) { branchNodes.add(elseStmt); }
    for (const ast::NodeId branch : branchNodes) {
      auto branchBody = matchArmBody(tree, branch);
      if (branchBody == zc::none) return zc::none;
      const size_t branchStart = shape.bindings.size();
      for (auto& binding : ZC_ASSERT_NONNULL(branchBody).bindings) {
        SequentialLocalBinding rebased = binding;
        if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
          rebased.referencedLocal = binding.referencedLocal + branchStart;
        }
        shape.bindings.add(zc::mv(rebased));
      }
    }
    // With hoisted bindings present, each branch value is a scalar literal, a
    // bare identifier (parameter or hoisted local), or a one-level binary.
    if (shape.bindings.size() != 0 &&
        (!isLeadingLocalArmValue(tree, thenValue) || !isLeadingLocalArmValue(tree, elseValue))) {
      return zc::none;
    }
  } else if (tree.node(tailStatement).kind == ast::SyntaxKind::MatchStmt) {
    auto matchShape = matchReturnShape(tree, body, tailStatement);
    if (matchShape == zc::none) return zc::none;
    const auto& matchValue = ZC_ASSERT_NONNULL(matchShape);
    if (!matchValue.matchArmHasBindings || !matchValue.isMatchReturn ||
        matchValue.isMatchEquality || matchValue.isMatchChainedEquality || matchValue.isMatchEnum ||
        matchValue.hasMatchGuard) {
      return zc::none;
    }
    thenValue = matchValue.thenReturnValue;
    elseValue = matchValue.elseReturnValue;
    // Hoist each arm's leading bindings in source arm order.
    const ast::NodeList arms{tree.node(tailStatement).payload.words[ast::kMatchStmtArmsFirstWord],
                             tree.node(tailStatement).payload.words[ast::kMatchStmtArmsSizeWord]};
    if (!tree.contains(arms)) return zc::none;
    for (const auto armId : tree.list(arms)) {
      if (!tree.contains(armId) || tree.node(armId).kind != ast::SyntaxKind::MatchArmStmt) {
        return zc::none;
      }
      auto armBody = matchArmBody(
          tree, ast::NodeId(tree.node(armId).payload.words[ast::kMatchArmStmtBodyWord]));
      if (armBody == zc::none) return zc::none;
      // `matchArmBody` numbers each arm's local references from the start of
      // that arm, so shift them by the hoisted prefix length.
      const size_t armStart = shape.bindings.size();
      for (auto& binding : ZC_ASSERT_NONNULL(armBody).bindings) {
        SequentialLocalBinding rebased = binding;
        if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
          rebased.referencedLocal = binding.referencedLocal + armStart;
        }
        shape.bindings.add(zc::mv(rebased));
      }
    }
  } else {
    return zc::none;
  }
  // Each arm value is a scalar literal, a bare identifier (parameter or local
  // reference), or a one-level binary with leaf operands.
  if (!isLeadingLocalArmValue(tree, thenValue) || !isLeadingLocalArmValue(tree, elseValue)) {
    return zc::none;
  }
  shape.tailStatement = tailStatement;
  return shape;
}

// Recognizes the combined spawn-join body and returns its FunctionReturnShape.
// Tree-only structural check; the seed statement is optional:
//   [let seed = <initializer>;]
//   let handle = spawn <call>;
//   let answer = handle.join();
//   return answer;
// The zero-modifier call-form spawn contract, the spawn argument form (literal,
// parameter, or owner local), and the Move-self join contract are enforced by
// the checker facts and the HIR builder; here the coarse node kinds only claim
// the layout.
zc::Maybe<FunctionReturnShape> combinedTaskSpawnJoinShape(const ast::Tree& tree, ast::NodeId body,
                                                          const ast::NodeList& statements) {
  if (statements.size != 3 && statements.size != 4) return zc::none;
  const size_t base = statements.size == 4 ? 1 : 0;
  zc::Vector<ast::NodeId> letNodes;
  for (size_t index = 0; index < base + 2; ++index) {
    auto item = statementItem(tree, tree.list(statements)[index]);
    if (item == zc::none) { return zc::none; }
    ast::NodeId letStatement;
    ZC_IF_SOME(value, item) { letStatement = value; }
    if (tree.node(letStatement).kind != ast::SyntaxKind::LetStmt) { return zc::none; }
    auto declarator = localDeclarator(tree, letStatement);
    if (declarator == zc::none) { return zc::none; }
    letNodes.add(ZC_ASSERT_NONNULL(declarator));
  }
  auto returnItem = statementItem(tree, tree.list(statements)[base + 2]);
  if (returnItem == zc::none) { return zc::none; }
  ast::NodeId returnStatement;
  ZC_IF_SOME(value, returnItem) { returnStatement = value; }
  if (tree.node(returnStatement).kind != ast::SyntaxKind::ReturnStmt) { return zc::none; }
  const ast::NodeId returnValue(
      tree.node(returnStatement).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(returnValue) || tree.node(returnValue).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }

  const auto initializerOf = [&](ast::NodeId declarator) -> ast::NodeId {
    return ast::NodeId(tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
  };
  const ast::NodeId spawnInit = initializerOf(letNodes[base]);
  const ast::NodeId joinInit = initializerOf(letNodes[base + 1]);
  if (!tree.contains(spawnInit) || tree.node(spawnInit).kind != ast::SyntaxKind::SpawnExpression) {
    return zc::none;
  }
  if (!tree.contains(joinInit) || tree.node(joinInit).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  // The join initializer's callee must be a dot member access on the spawn
  // handle binding, and the trailing return must read the answer binding.
  const ast::NodeId joinCallee(tree.node(joinInit).payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(joinCallee) ||
      tree.node(joinCallee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& joinMember = tree.node(joinCallee);
  if (static_cast<ast::MemberAccessKind>(
          joinMember.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId joinReceiver(joinMember.payload.words[ast::kMemberExpressionObjectWord]);
  const ast::NodeId handlePattern(
      tree.node(letNodes[base]).payload.words[ast::kVariableDeclaratorPatternWord]);
  const ast::NodeId answerPattern(
      tree.node(letNodes[base + 1]).payload.words[ast::kVariableDeclaratorPatternWord]);
  if (!tree.contains(joinReceiver) || !matchesLocalReference(tree, handlePattern, joinReceiver) ||
      !matchesLocalReference(tree, answerPattern, returnValue)) {
    return zc::none;
  }

  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = returnStatement;
  shape.value = returnValue;
  shape.returnsLocal = true;
  shape.localReference = returnValue;
  shape.isCombinedTaskSpawnJoin = true;
  return shape;
}

zc::Maybe<FunctionReturnShape> functionReturnShape(const ast::Tree& tree,
                                                   const ast::Node& function) {
  const bool isMethod = function.kind == ast::SyntaxKind::MethodDecl;
  const bool isDestructor = function.kind == ast::SyntaxKind::DestructorDecl;
  const bool isLambdaClosure = function.kind == ast::SyntaxKind::LambdaExpression;
  const bool isFunctionExpressionClosure = function.kind == ast::SyntaxKind::FunctionExpression;
  const bool isClosure = isLambdaClosure || isFunctionExpressionClosure;
  if (function.kind != ast::SyntaxKind::FunctionDecl && !isMethod && !isDestructor && !isClosure) {
    return zc::none;
  }
  const auto bodyWord = isDestructor                  ? ast::kDestructorDeclBodyWord
                        : isMethod                    ? ast::kMethodDeclBodyWord
                        : isLambdaClosure             ? ast::kLambdaExpressionBodyWord
                        : isFunctionExpressionClosure ? ast::kFunctionExpressionBodyWord
                                                      : ast::kFunctionDeclBodyWord;
  ast::NodeId body(function.payload.words[bodyWord]);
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
  // Destructor body shapes: `deinit() { }` (zero statements),
  // `deinit() { let x: T = <scalar-literal>; ... }` (one or more scalar-let
  // statements), or `deinit() { this.<field> = <scalar-literal>; }` (one
  // field-write statement). The callable result is Unit; there is no return
  // statement or return value. The checker's canonical destructor shape
  // (signature-facts.cc) expects no receiver and no ordinary parameters, so
  // the body is the only carrier.
  if (isDestructor) {
    if (statements.empty()) {
      FunctionReturnShape shape{};
      shape.body = body;
      shape.isEmptyBody = true;
      return shape;
    }
    if (statements.size == 1) {
      auto writeItem = statementItem(tree, tree.list(statements)[0]);
      if (writeItem != zc::none) {
        ast::NodeId writeStatement;
        ZC_IF_SOME(value, writeItem) { writeStatement = value; }
        if (tree.contains(writeStatement) &&
            tree.node(writeStatement).kind == ast::SyntaxKind::ExpressionStatement) {
          const ast::NodeId writeAssignment(
              tree.node(writeStatement).payload.words[ast::kExpressionStatementExpressionWord]);
          if (tree.contains(writeAssignment) &&
              tree.node(writeAssignment).kind == ast::SyntaxKind::AssignmentExpr &&
              static_cast<ast::AssignmentOperatorKind>(
                  tree.node(writeAssignment).payload.words[ast::kAssignmentExprOpWord]) ==
                  ast::AssignmentOperatorKind::Assign) {
            const ast::NodeId writeTarget(
                tree.node(writeAssignment).payload.words[ast::kAssignmentExprLhsWord]);
            const ast::NodeId writeRhs(
                tree.node(writeAssignment).payload.words[ast::kAssignmentExprRhsWord]);
            if (tree.contains(writeTarget) && tree.contains(writeRhs) &&
                tree.node(writeTarget).kind == ast::SyntaxKind::MemberExpression &&
                static_cast<ast::MemberAccessKind>(
                    tree.node(writeTarget).payload.words[ast::kMemberExpressionAccessWord]) ==
                    ast::MemberAccessKind::Dot &&
                isScalarLiteral(tree.node(writeRhs).kind)) {
              const ast::NodeId writeObject(
                  tree.node(writeTarget).payload.words[ast::kMemberExpressionObjectWord]);
              if (tree.contains(writeObject) &&
                  tree.node(writeObject).kind == ast::SyntaxKind::ThisExpr) {
                FunctionReturnShape shape{};
                shape.body = body;
                shape.isDestructorFieldWriteBody = true;
                shape.receiverWriteStatement = writeStatement;
                shape.receiverWriteAssignment = writeAssignment;
                shape.receiverWriteValue = writeRhs;
                return shape;
              }
            }
          }
        }
      }
    }
    // Destructor method-call body: `deinit() { this.<method>(); }` with exactly
    // one statement. The callable result is Unit; there is no return statement
    // or return value. The call is dead-folded by the HIR builder when the
    // destructor is never called.
    if (statements.size == 1) {
      auto callItem = statementItem(tree, tree.list(statements)[0]);
      if (callItem != zc::none) {
        ast::NodeId callStatement;
        ZC_IF_SOME(value, callItem) { callStatement = value; }
        if (tree.contains(callStatement) &&
            tree.node(callStatement).kind == ast::SyntaxKind::ExpressionStatement) {
          const ast::NodeId callExpression(
              tree.node(callStatement).payload.words[ast::kExpressionStatementExpressionWord]);
          if (tree.contains(callExpression) &&
              tree.node(callExpression).kind == ast::SyntaxKind::CallExpression) {
            const auto& call = tree.node(callExpression);
            const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
            const ast::NodeList typeArguments{
                call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
            const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                          call.payload.words[ast::kCallExpressionArgsSizeWord]};
            if (tree.contains(callee) &&
                tree.node(callee).kind == ast::SyntaxKind::MemberExpression &&
                static_cast<ast::MemberAccessKind>(
                    tree.node(callee).payload.words[ast::kMemberExpressionAccessWord]) ==
                    ast::MemberAccessKind::Dot &&
                tree.contains(typeArguments) && typeArguments.empty() && tree.contains(arguments) &&
                arguments.empty()) {
              const ast::NodeId callObject(
                  tree.node(callee).payload.words[ast::kMemberExpressionObjectWord]);
              if (tree.contains(callObject) &&
                  tree.node(callObject).kind == ast::SyntaxKind::ThisExpr) {
                FunctionReturnShape shape{};
                shape.body = body;
                shape.isDestructorMethodCallBody = true;
                return shape;
              }
            }
          }
        }
      }
    }
    zc::Vector<VoidLetBinding> bindings;
    for (size_t i = 0; i < statements.size; ++i) {
      auto letItem = statementItem(tree, tree.list(statements)[i]);
      if (letItem == zc::none) return zc::none;
      ast::NodeId letNode;
      ZC_IF_SOME(value, letItem) { letNode = value; }
      auto letDeclarator = localDeclarator(tree, letNode);
      if (letDeclarator == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
          static_cast<ast::BindingDeclarationKind>(
              tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
              ast::BindingDeclarationKind::Let) {
        return zc::none;
      }
      ast::NodeId declarator;
      ZC_IF_SOME(value, letDeclarator) { declarator = value; }
      const ast::NodeId pattern(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) || !tree.contains(initializer) ||
          !isScalarLiteral(tree.node(initializer).kind)) {
        return zc::none;
      }
      bindings.add(VoidLetBinding{letNode, pattern, initializer});
    }
    FunctionReturnShape shape{};
    shape.body = body;
    shape.isVoidLetBody = true;
    shape.voidLetBindings = zc::mv(bindings);
    return shape;
  }
  if (statements.empty()) return zc::none;
  // RFC 0060 R2 W6: the combined keyword-spawn plus method-join caller. The
  // body is `let h = spawn f(arg); let a = h.join(); return a;` with an
  // optional leading `let seed = <initializer>;`, which matches no existing
  // sequential classifier because its initializers are a spawn expression and a
  // method call, so it is recognized here structurally and routed to the
  // dedicated HIR task branch. The checker task facts remain the semantic gate;
  // this only claims the tree layout with body/return/value populated. A method
  // body with this exact statement sequence takes the same claim: it is the
  // same lowering once the member's visibility and linkage are resolved.
  if (!isDestructor && !isClosure && (statements.size == 3 || statements.size == 4)) {
    auto combined = combinedTaskSpawnJoinShape(tree, body, statements);
    if (combined != zc::none) { return combined; }
  }
  // An inherent method is admitted only for a single flat return statement,
  // with parameter arities matching the lowered shapes exactly so the
  // capability drain keeps every other body on ZOM4099:
  // `return <literal>;` (receiver optional, no ordinary parameters),
  // `return <ordinary-parameter>;` or `return <ordinary-parameter> OP
  // <ordinary-parameter|literal>;` (receiver plus exactly one parameter), or
  // `return this.<field>;` (receiver, no ordinary parameters). Every other body
  // shape (locals, calls, loops, unsafe blocks, field-operand binaries, extra
  // parameters) returns none until its lowering exists.
  if (isMethod) {
    auto layout = methodParameterLayout(tree, function);
    if (layout == zc::none) return zc::none;
    const bool hasReceiver = ZC_ASSERT_NONNULL(layout).hasReceiver;
    const size_t ordinaryCount = ZC_ASSERT_NONNULL(layout).ordinaryCount;
    // Two-statement mutating-method shape: `this.<field> = <scalar literal>;`
    // immediately followed by `return this.<field>;` on the same field. The
    // write value is a scalar literal in this slice; receiver mutability is a
    // checker decision, not a shape decision.
    if (statements.size == 2) {
      // One-let method shape: `let id = <scalar literal>;` immediately followed
      // by `return id;`, on a shared receiver with no ordinary parameters. The
      // binding must be a plain `let`; mut locals and non-literal initializers
      // keep their own future shapes and return none.
      if (hasReceiver && ordinaryCount == 0) {
        auto letItem = statementItem(tree, tree.list(statements)[0]);
        auto letReturnItem = statementItem(tree, tree.list(statements)[1]);
        if (letItem != zc::none && letReturnItem != zc::none) {
          ast::NodeId letNode;
          ZC_IF_SOME(value, letItem) { letNode = value; }
          ast::NodeId letStatement;
          ZC_IF_SOME(value, letReturnItem) { letStatement = value; }
          auto letDeclarator = localDeclarator(tree, letNode);
          if (letDeclarator != zc::none && tree.node(letNode).kind == ast::SyntaxKind::LetStmt &&
              static_cast<ast::BindingDeclarationKind>(
                  tree.node(letNode).payload.words[ast::kLetStmtKindWord]) ==
                  ast::BindingDeclarationKind::Let &&
              tree.node(letStatement).kind == ast::SyntaxKind::ReturnStmt) {
            ast::NodeId declarator;
            ZC_IF_SOME(value, letDeclarator) { declarator = value; }
            const ast::NodeId pattern(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
            const ast::NodeId initializer(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
            if (tree.contains(pattern) && tree.contains(initializer) &&
                isScalarLiteral(tree.node(initializer).kind)) {
              const ast::NodeId letReturnValue(
                  tree.node(letStatement).payload.words[ast::kReturnStmtValueWord]);
              if (tree.contains(letReturnValue) &&
                  matchesLocalReference(tree, pattern, letReturnValue)) {
                FunctionReturnShape shape{};
                shape.body = body;
                shape.returnStatement = letStatement;
                shape.value = letReturnValue;
                shape.localPattern = pattern;
                shape.localInitializer = initializer;
                shape.returnsLocal = true;
                shape.localReference = letReturnValue;
                return shape;
              }
            }
          }
        }
      }
      auto writeItem = statementItem(tree, tree.list(statements)[0]);
      if (writeItem == zc::none) return zc::none;
      ast::NodeId writeStatement;
      ZC_IF_SOME(value, writeItem) { writeStatement = value; }
      if (!tree.contains(writeStatement) ||
          tree.node(writeStatement).kind != ast::SyntaxKind::ExpressionStatement) {
        return zc::none;
      }
      const ast::NodeId assignment(
          tree.node(writeStatement).payload.words[ast::kExpressionStatementExpressionWord]);
      if (!tree.contains(assignment) ||
          tree.node(assignment).kind != ast::SyntaxKind::AssignmentExpr ||
          static_cast<ast::AssignmentOperatorKind>(
              tree.node(assignment).payload.words[ast::kAssignmentExprOpWord]) !=
              ast::AssignmentOperatorKind::Assign) {
        return zc::none;
      }
      const ast::NodeId writeTarget(
          tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
      const ast::NodeId writeValue(
          tree.node(assignment).payload.words[ast::kAssignmentExprRhsWord]);
      if (!tree.contains(writeTarget) || !tree.contains(writeValue) ||
          tree.node(writeTarget).kind != ast::SyntaxKind::MemberExpression ||
          static_cast<ast::MemberAccessKind>(
              tree.node(writeTarget).payload.words[ast::kMemberExpressionAccessWord]) !=
              ast::MemberAccessKind::Dot ||
          !isScalarLiteral(tree.node(writeValue).kind)) {
        return zc::none;
      }
      const ast::NodeId writeObject(
          tree.node(writeTarget).payload.words[ast::kMemberExpressionObjectWord]);
      if (!tree.contains(writeObject) || tree.node(writeObject).kind != ast::SyntaxKind::ThisExpr) {
        return zc::none;
      }
      auto returnItem = statementItem(tree, tree.list(statements)[1]);
      if (returnItem == zc::none) return zc::none;
      ast::NodeId returnNode;
      ZC_IF_SOME(value, returnItem) { returnNode = value; }
      if (!tree.contains(returnNode) || tree.node(returnNode).kind != ast::SyntaxKind::ReturnStmt) {
        return zc::none;
      }
      const ast::NodeId returnValue(tree.node(returnNode).payload.words[ast::kReturnStmtValueWord]);
      if (!tree.contains(returnValue) ||
          tree.node(returnValue).kind != ast::SyntaxKind::MemberExpression ||
          static_cast<ast::MemberAccessKind>(
              tree.node(returnValue).payload.words[ast::kMemberExpressionAccessWord]) !=
              ast::MemberAccessKind::Dot) {
        return zc::none;
      }
      const ast::NodeId returnObject(
          tree.node(returnValue).payload.words[ast::kMemberExpressionObjectWord]);
      if (!tree.contains(returnObject) ||
          tree.node(returnObject).kind != ast::SyntaxKind::ThisExpr) {
        return zc::none;
      }
      // The return reads the SAME field as the write. The two member expressions
      // are distinct source nodes, so compare their projected properties.
      const ast::IdentId writeProperty(
          tree.node(writeTarget).payload.words[ast::kMemberExpressionPropertyWord]);
      const ast::IdentId returnProperty(
          tree.node(returnValue).payload.words[ast::kMemberExpressionPropertyWord]);
      if (tree.ident(writeProperty) != tree.ident(returnProperty)) { return zc::none; }
      if (!hasReceiver || ordinaryCount != 0) return zc::none;
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = returnValue;
      shape.returnsReceiverField = true;
      shape.writesReceiverField = true;
      shape.receiverWriteStatement = writeStatement;
      shape.receiverWriteAssignment = assignment;
      shape.receiverWriteValue = writeValue;
      return shape;
    }
    // Void mutating-method shape: the sole statement is
    // `this.<field> = <ordinary-parameter>;` and there is no return. Receiver
    // mutability and parameter resolution are checker decisions; shape only
    // records the structure. Tried before the return-only size-1 gate.
    if (statements.size == 1 && hasReceiver && ordinaryCount == 1) {
      auto voidItem = statementItem(tree, tree.list(statements)[0]);
      if (voidItem != zc::none) {
        ast::NodeId voidStatement;
        ZC_IF_SOME(value, voidItem) { voidStatement = value; }
        if (tree.contains(voidStatement) &&
            tree.node(voidStatement).kind == ast::SyntaxKind::ExpressionStatement) {
          const ast::NodeId voidAssignment(
              tree.node(voidStatement).payload.words[ast::kExpressionStatementExpressionWord]);
          if (tree.contains(voidAssignment) &&
              tree.node(voidAssignment).kind == ast::SyntaxKind::AssignmentExpr &&
              static_cast<ast::AssignmentOperatorKind>(
                  tree.node(voidAssignment).payload.words[ast::kAssignmentExprOpWord]) ==
                  ast::AssignmentOperatorKind::Assign) {
            const ast::NodeId voidTarget(
                tree.node(voidAssignment).payload.words[ast::kAssignmentExprLhsWord]);
            const ast::NodeId voidRhs(
                tree.node(voidAssignment).payload.words[ast::kAssignmentExprRhsWord]);
            if (tree.contains(voidTarget) && tree.contains(voidRhs) &&
                tree.node(voidTarget).kind == ast::SyntaxKind::MemberExpression &&
                static_cast<ast::MemberAccessKind>(
                    tree.node(voidTarget).payload.words[ast::kMemberExpressionAccessWord]) ==
                    ast::MemberAccessKind::Dot &&
                tree.node(voidRhs).kind == ast::SyntaxKind::IdentExpr) {
              const ast::NodeId voidObject(
                  tree.node(voidTarget).payload.words[ast::kMemberExpressionObjectWord]);
              if (tree.contains(voidObject) &&
                  tree.node(voidObject).kind == ast::SyntaxKind::ThisExpr) {
                FunctionReturnShape shape{};
                shape.body = body;
                shape.writesReceiverField = true;
                shape.receiverWriteStatement = voidStatement;
                shape.receiverWriteAssignment = voidAssignment;
                shape.receiverWriteValue = voidRhs;
                shape.isVoidBody = true;
                shape.voidWriteValueIsParameter = true;
                return shape;
              }
            }
          }
        }
      }
    }
    if (statements.size != 1) return zc::none;
    auto methodItem = statementItem(tree, tree.list(statements)[0]);
    if (methodItem == zc::none) return zc::none;
    ast::NodeId methodStatement;
    ZC_IF_SOME(value, methodItem) { methodStatement = value; }
    // The method conditional: one if/else whose branches return scalar literals
    // over a bare bool ordinary-parameter condition, on a shared receiver with
    // exactly one ordinary parameter. Equality conditions, field arms, and
    // parameter arms keep their own future shapes.
    if (tree.node(methodStatement).kind == ast::SyntaxKind::IfStmt && hasReceiver &&
        ordinaryCount == 1) {
      auto methodConditional = conditionalReturnShape(tree, body, methodStatement);
      if (methodConditional != zc::none) {
        const auto& conditional = ZC_ASSERT_NONNULL(methodConditional);
        if (!conditional.conditionIsEquality &&
            tree.node(conditional.condition).kind == ast::SyntaxKind::IdentExpr &&
            isScalarLiteral(tree.node(conditional.thenReturnValue).kind) &&
            isScalarLiteral(tree.node(conditional.elseReturnValue).kind)) {
          return zc::mv(methodConditional).orDefault(FunctionReturnShape{});
        }
      }
      return zc::none;
    }
    if (!tree.contains(methodStatement) ||
        tree.node(methodStatement).kind != ast::SyntaxKind::ReturnStmt) {
      return zc::none;
    }
    ast::NodeId value(tree.node(methodStatement).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(value)) return zc::none;
    FunctionReturnShape shape{};
    shape.body = body;
    shape.returnStatement = methodStatement;
    shape.value = value;
    if (isScalarLiteral(tree.node(value).kind)) {
      if (ordinaryCount != 0) return zc::none;
      return shape;
    }
    if (tree.node(value).kind == ast::SyntaxKind::IdentExpr) {
      if (hasReceiver && ordinaryCount == 1) return shape;
      return zc::none;
    }
    // The parameter-binary tail: `return <ident> OP <ident|literal>` over the
    // one ordinary parameter of a shared-receiver method. Each operand is an
    // ordinary-parameter reference or a scalar literal with at least one
    // parameter reference; the operator family (relational or arithmetic) is a
    // checker decision. Receiver-field operands and nested binaries keep their
    // own future shapes.
    if (tree.node(value).kind == ast::SyntaxKind::BinaryExpr && hasReceiver && ordinaryCount == 1 &&
        isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
            tree.node(value).payload.words[ast::kBinaryExprOpWord]))) {
      const ast::NodeId binaryLeft(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(binaryLeft) || !tree.contains(binaryRight)) return zc::none;
      const bool leftIdent = tree.node(binaryLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool rightIdent = tree.node(binaryRight).kind == ast::SyntaxKind::IdentExpr;
      const bool leftLiteral = isScalarLiteral(tree.node(binaryLeft).kind);
      const bool rightLiteral = isScalarLiteral(tree.node(binaryRight).kind);
      if ((!leftIdent && !leftLiteral) || (!rightIdent && !rightLiteral) ||
          (!leftIdent && !rightIdent)) {
        return zc::none;
      }
      shape.returnsComparison = true;
      shape.comparisonLeft = binaryLeft;
      shape.comparisonRight = binaryRight;
      shape.comparisonLeftIsLiteral = !leftIdent;
      shape.comparisonRightIsLiteral = !rightIdent;
      return shape;
    }
    // The receiver-field arithmetic tail: `return this.<field> OP <literal>`
    // (or the mirrored operand order) on a shared or mutable receiver with no
    // ordinary parameters. Exactly one operand is a `this.<field>` dot
    // projection and the other is a scalar literal; parameter and nested
    // operands keep their own shapes. The operator family is a checker
    // decision.
    if (tree.node(value).kind == ast::SyntaxKind::BinaryExpr && hasReceiver && ordinaryCount == 0 &&
        isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
            tree.node(value).payload.words[ast::kBinaryExprOpWord]))) {
      const ast::NodeId binaryLeft(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
      auto isThisField = [&](ast::NodeId operand) -> bool {
        if (!tree.contains(operand) ||
            tree.node(operand).kind != ast::SyntaxKind::MemberExpression) {
          return false;
        }
        const auto& projected = tree.node(operand);
        if (static_cast<ast::MemberAccessKind>(
                projected.payload.words[ast::kMemberExpressionAccessWord]) !=
            ast::MemberAccessKind::Dot) {
          return false;
        }
        const ast::NodeId object(projected.payload.words[ast::kMemberExpressionObjectWord]);
        return tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::ThisExpr;
      };
      const bool leftField = isThisField(binaryLeft);
      const bool rightField = isThisField(binaryRight);
      if (leftField != rightField) {
        const ast::NodeId literalSide = leftField ? binaryRight : binaryLeft;
        if (isScalarLiteral(tree.node(literalSide).kind)) {
          shape.returnsReceiverFieldArithmetic = true;
          // Preserve source operand order; the literal flags record which side
          // is the scalar literal (and therefore which side is the field).
          shape.comparisonLeft = binaryLeft;
          shape.comparisonRight = binaryRight;
          shape.comparisonLeftIsLiteral = !leftField;
          shape.comparisonRightIsLiteral = leftField;
          return shape;
        }
      }
    }
    if (tree.node(value).kind == ast::SyntaxKind::MemberExpression &&
        static_cast<ast::MemberAccessKind>(
            tree.node(value).payload.words[ast::kMemberExpressionAccessWord]) ==
            ast::MemberAccessKind::Dot) {
      const ast::NodeId object(tree.node(value).payload.words[ast::kMemberExpressionObjectWord]);
      if (tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::ThisExpr &&
          hasReceiver && ordinaryCount == 0) {
        shape.returnsReceiverField = true;
        return shape;
      }
    }
    // The self-call tail: `return this.<method>();` with no explicit arguments,
    // forwarding the implicit receiver to a zero-parameter method of the same
    // owner. Ordinary parameters and explicit arguments keep future shapes.
    if (tree.node(value).kind == ast::SyntaxKind::CallExpression && hasReceiver &&
        ordinaryCount == 0) {
      const ast::NodeId selfCallee(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeList selfTypeArguments{
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
      const ast::NodeList selfArguments{
          tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
      if (tree.contains(selfCallee) &&
          tree.node(selfCallee).kind == ast::SyntaxKind::MemberExpression &&
          static_cast<ast::MemberAccessKind>(
              tree.node(selfCallee).payload.words[ast::kMemberExpressionAccessWord]) ==
              ast::MemberAccessKind::Dot &&
          tree.contains(selfTypeArguments) && selfTypeArguments.empty() &&
          tree.contains(selfArguments) && selfArguments.empty()) {
        const ast::NodeId selfObject(
            tree.node(selfCallee).payload.words[ast::kMemberExpressionObjectWord]);
        if (tree.contains(selfObject) && tree.node(selfObject).kind == ast::SyntaxKind::ThisExpr) {
          shape.returnsReceiverSelfCall = true;
          return shape;
        }
      }
    }
    // The receiver-field direct-call tail: `return <name>(this.<field>);` where
    // `<name>` is an ordinary same-module free function (an IdentExpr callee),
    // with no type arguments and exactly one by-value argument that is a dot
    // projection off the implicit receiver. Ordinary parameters, multiple
    // arguments, and non-receiver-field operands keep future shapes.
    if (tree.node(value).kind == ast::SyntaxKind::CallExpression && hasReceiver &&
        ordinaryCount == 0) {
      const ast::NodeId directCallee(
          tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeList directTypeArguments{
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
      const ast::NodeList directArguments{
          tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
      if (tree.contains(directCallee) &&
          tree.node(directCallee).kind == ast::SyntaxKind::IdentExpr &&
          tree.contains(directTypeArguments) && directTypeArguments.empty() &&
          tree.contains(directArguments) && directArguments.size == 1) {
        const ast::NodeId fieldArgument(tree.list(directArguments)[0]);
        if (tree.contains(fieldArgument) &&
            tree.node(fieldArgument).kind == ast::SyntaxKind::MemberExpression &&
            static_cast<ast::MemberAccessKind>(
                tree.node(fieldArgument).payload.words[ast::kMemberExpressionAccessWord]) ==
                ast::MemberAccessKind::Dot) {
          const ast::NodeId fieldObject(
              tree.node(fieldArgument).payload.words[ast::kMemberExpressionObjectWord]);
          if (tree.contains(fieldObject) &&
              tree.node(fieldObject).kind == ast::SyntaxKind::ThisExpr) {
            shape.returnsReceiverFieldCall = true;
            return shape;
          }
        }
      }
    }
    return zc::none;
  }
  if (statements.size == 1) {
    auto conditionalItem = statementItem(tree, tree.list(statements)[0]);
    if (conditionalItem != zc::none) {
      ast::NodeId conditionalStmt;
      ZC_IF_SOME(value, conditionalItem) { conditionalStmt = value; }
      if (tree.node(conditionalStmt).kind == ast::SyntaxKind::IfStmt) {
        auto conditional = conditionalReturnShape(tree, body, conditionalStmt);
        if (conditional != zc::none &&
            (ZC_ASSERT_NONNULL(conditional).conditionLeftIsNestedArithmetic ||
             ZC_ASSERT_NONNULL(conditional).conditionRightIsNestedArithmetic)) {
          // A sole-if with a nested arithmetic comparison operand is routed
          // through the leading-local conditional path: the builder
          // synthesizes one arithmetic binding, then compares that local.
          ZC_ASSERT_NONNULL(conditional).isLeadingLocalConditional = true;
        }
        if (conditional != zc::none && ZC_ASSERT_NONNULL(conditional).conditionIsBoolLiteral) {
          // A sole-if whose condition is a bare bool literal is carried by the
          // leading-local conditional path too: only that path desugars the
          // literal to `<literal> == true`, and the plain conditional path
          // models a condition as a parameter reference.
          ZC_ASSERT_NONNULL(conditional).isLeadingLocalConditional = true;
        }
        return conditional;
      }
      if (tree.node(conditionalStmt).kind == ast::SyntaxKind::MatchStmt) {
        auto matchShape = matchReturnShape(tree, body, conditionalStmt);
        if (matchShape != zc::none && ZC_ASSERT_NONNULL(matchShape).matchArmHasBindings) {
          // An arm leading with `let` bindings reuses the leading-local
          // conditional carrier so those bindings lower as ordinary
          // function-level locals ahead of the synthesized conditional.
          ZC_ASSERT_NONNULL(matchShape).isLeadingLocalConditional = true;
        }
        return matchShape;
      }
    }
  }
  // Leading scalar-local bindings followed by one conditional tail (an
  // explicit-else `if` or a bool `match` whose arms lead with bindings). The
  // conditional shape carries the condition/arm nodes; the leading bindings
  // are derived on demand via leadingLocalConditionalShape.
  {
    auto leading = leadingLocalConditionalShape(tree, body);
    if (leading != zc::none) {
      ast::NodeId tailStatement;
      zc::Maybe<ast::NodeId> elseOverride;
      ZC_IF_SOME(value, leading) {
        tailStatement = value.tailStatement;
        elseOverride = value.elseOverride;
      }
      if (tree.node(tailStatement).kind == ast::SyntaxKind::MatchStmt) {
        auto matchShape = matchReturnShape(tree, body, tailStatement);
        if (matchShape != zc::none) {
          ZC_ASSERT_NONNULL(matchShape).isLeadingLocalConditional = true;
          return matchShape;
        }
      } else {
        auto conditional = conditionalReturnShape(tree, body, tailStatement, elseOverride);
        if (conditional != zc::none) {
          ZC_ASSERT_NONNULL(conditional).isLeadingLocalConditional = true;
          return conditional;
        }
      }
    }
  }
  auto returnStatement = statementItem(tree, tree.list(statements)[statements.size - 1]);
  if (returnStatement == zc::none) return zc::none;
  ZC_IF_SOME(statement, returnStatement) {
    if (tree.node(statement).kind != ast::SyntaxKind::ReturnStmt) return zc::none;
  }
  ast::NodeId returnNode;
  ZC_IF_SOME(statement, returnStatement) { returnNode = statement; }
  ast::NodeId value(tree.node(returnNode).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(value)) return zc::none;
  if (statements.size == 2) {
    // For-loop shape: a C-style `for (let id = <lit>; <ident> <cmp> <lit>;
    // <ident> = <binary>) {}` followed by a scalar return. The for-loop
    // desugars to a leading local binding plus a loop whose condition is the
    // comparison and whose body is the update write.
    auto forItem = statementItem(tree, tree.list(statements)[0]);
    if (forItem != zc::none) {
      ast::NodeId forStmt;
      ZC_IF_SOME(item, forItem) { forStmt = item; }
      if (tree.node(forStmt).kind == ast::SyntaxKind::ForStmt) {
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
    }
    // Raw-pointer write-read shape: a leading
    // `unsafe { *ptr = <literal>; };` expression statement followed by
    // `return unsafe { *ptr };` where `ptr` is a `*mut T` parameter. Both
    // unsafe blocks are unwrapped to reach the AssignmentExpr and the Deref
    // unary respectively.
    {
      auto writeItem = statementItem(tree, tree.list(statements)[0]);
      if (writeItem != zc::none) {
        ast::NodeId writeStmt;
        ZC_IF_SOME(item, writeItem) { writeStmt = item; }
        if (tree.node(writeStmt).kind == ast::SyntaxKind::ExpressionStatement) {
          const ast::NodeId writeExpr(
              tree.node(writeStmt).payload.words[ast::kExpressionStatementExpressionWord]);
          if (tree.contains(writeExpr) &&
              tree.node(writeExpr).kind == ast::SyntaxKind::UnsafeBlockExpr) {
            // Unwrap the write's unsafe block to reach the tail AssignmentExpr.
            const ast::NodeId writeUnsafeBody(
                tree.node(writeExpr).payload.words[ast::kUnsafeBlockExprBodyWord]);
            if (tree.contains(writeUnsafeBody) &&
                tree.node(writeUnsafeBody).kind == ast::SyntaxKind::BlockStmt) {
              const auto& writeBlockNode = tree.node(writeUnsafeBody);
              const ast::NodeList writeUnsafeStmts{
                  writeBlockNode.payload.words[ast::kBlockStmtStmtsFirstWord],
                  writeBlockNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
              if (tree.contains(writeUnsafeStmts) && !writeUnsafeStmts.empty()) {
                auto writeTailItem =
                    statementItem(tree, tree.list(writeUnsafeStmts)[writeUnsafeStmts.size - 1]);
                if (writeTailItem != zc::none) {
                  ast::NodeId writeTailStmt;
                  ZC_IF_SOME(item, writeTailItem) { writeTailStmt = item; }
                  if (tree.node(writeTailStmt).kind == ast::SyntaxKind::ExpressionStatement) {
                    const ast::NodeId assignment(
                        tree.node(writeTailStmt)
                            .payload.words[ast::kExpressionStatementExpressionWord]);
                    if (tree.contains(assignment) &&
                        tree.node(assignment).kind == ast::SyntaxKind::AssignmentExpr) {
                      const auto& assignNode = tree.node(assignment);
                      if (static_cast<ast::AssignmentOperatorKind>(
                              assignNode.payload.words[ast::kAssignmentExprOpWord]) ==
                          ast::AssignmentOperatorKind::Assign) {
                        const ast::NodeId target(
                            assignNode.payload.words[ast::kAssignmentExprLhsWord]);
                        const ast::NodeId writeValue(
                            assignNode.payload.words[ast::kAssignmentExprRhsWord]);
                        if (tree.contains(target) &&
                            tree.node(target).kind == ast::SyntaxKind::UnaryExpression &&
                            static_cast<ast::UnaryOperatorKind>(
                                tree.node(target).payload.words[ast::kUnaryExpressionOpWord]) ==
                                ast::UnaryOperatorKind::Deref &&
                            tree.contains(writeValue) &&
                            isScalarLiteral(tree.node(writeValue).kind)) {
                          const ast::NodeId writeOperand(
                              tree.node(target).payload.words[ast::kUnaryExpressionOperandWord]);
                          // Unwrap the return's unsafe block to reach the tail
                          // Deref unary.
                          if (tree.node(value).kind == ast::SyntaxKind::UnsafeBlockExpr) {
                            const ast::NodeId retUnsafeBody(
                                tree.node(value).payload.words[ast::kUnsafeBlockExprBodyWord]);
                            if (tree.contains(retUnsafeBody) &&
                                tree.node(retUnsafeBody).kind == ast::SyntaxKind::BlockStmt) {
                              const auto& retBlockNode = tree.node(retUnsafeBody);
                              const ast::NodeList retUnsafeStmts{
                                  retBlockNode.payload.words[ast::kBlockStmtStmtsFirstWord],
                                  retBlockNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
                              if (tree.contains(retUnsafeStmts) && !retUnsafeStmts.empty()) {
                                auto retTailItem = statementItem(
                                    tree, tree.list(retUnsafeStmts)[retUnsafeStmts.size - 1]);
                                if (retTailItem != zc::none) {
                                  ast::NodeId retTailStmt;
                                  ZC_IF_SOME(item, retTailItem) { retTailStmt = item; }
                                  if (tree.node(retTailStmt).kind ==
                                      ast::SyntaxKind::ExpressionStatement) {
                                    const ast::NodeId retExpr(
                                        tree.node(retTailStmt)
                                            .payload
                                            .words[ast::kExpressionStatementExpressionWord]);
                                    if (tree.contains(retExpr) &&
                                        tree.node(retExpr).kind ==
                                            ast::SyntaxKind::UnaryExpression &&
                                        static_cast<ast::UnaryOperatorKind>(
                                            tree.node(retExpr)
                                                .payload.words[ast::kUnaryExpressionOpWord]) ==
                                            ast::UnaryOperatorKind::Deref) {
                                      const ast::NodeId retOperand(
                                          tree.node(retExpr)
                                              .payload.words[ast::kUnaryExpressionOperandWord]);
                                      // Both operands are identifier references;
                                      // the builder resolves them to the same
                                      // parameter via binder facts.
                                      if (tree.contains(writeOperand) &&
                                          tree.node(writeOperand).kind ==
                                              ast::SyntaxKind::IdentExpr &&
                                          tree.contains(retOperand) &&
                                          tree.node(retOperand).kind ==
                                              ast::SyntaxKind::IdentExpr) {
                                        FunctionReturnShape shape{};
                                        shape.body = body;
                                        shape.returnStatement = returnNode;
                                        shape.value = retExpr;
                                        shape.returnsRawDereference = true;
                                        shape.rawDereferenceOperand = retOperand;
                                        shape.unsafeBlock = value;
                                        shape.writesRawDereference = true;
                                        shape.rawDereferenceWriteStatement = writeStmt;
                                        shape.rawDereferenceWriteAssignment = assignment;
                                        shape.rawDereferenceWriteValue = writeValue;
                                        shape.rawDereferenceWriteUnsafeBlock = writeExpr;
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
                }
              }
            }
          }
        }
      }
    }
  }
  // Closure-alias call shape: a leading `let f = fn(..) { .. };` (or
  // paren-arrow lambda) alias for a zero-capture closure followed by
  // `return f(args);`. The alias is read-only name resolution: it has no HIR
  // slot and no initializer node, so the lowered body is just a direct call to
  // the anonymous closure definition. Structural shape only; the checker gates
  // the zero-capture requirement, the full annotation, the argument types, and
  // the admitted carrier set.
  if (statements.size == 2) {
    auto aliasItem = statementItem(tree, tree.list(statements)[0]);
    if (aliasItem != zc::none) {
      ast::NodeId aliasLet;
      ZC_IF_SOME(item, aliasItem) { aliasLet = item; }
      auto aliasDeclarator = localDeclarator(tree, aliasLet);
      if (aliasDeclarator != zc::none && tree.node(aliasLet).kind == ast::SyntaxKind::LetStmt &&
          static_cast<ast::BindingDeclarationKind>(
              tree.node(aliasLet).payload.words[ast::kLetStmtKindWord]) ==
              ast::BindingDeclarationKind::Let) {
        ast::NodeId declarator;
        ZC_IF_SOME(item, aliasDeclarator) { declarator = item; }
        const ast::NodeId aliasPattern(
            tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
        const ast::NodeId aliasInitializer(
            tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
        if (tree.contains(aliasPattern) &&
            tree.node(aliasPattern).kind == ast::SyntaxKind::IdentifierPattern &&
            tree.contains(aliasInitializer) &&
            (tree.node(aliasInitializer).kind == ast::SyntaxKind::FunctionExpression ||
             tree.node(aliasInitializer).kind == ast::SyntaxKind::LambdaExpression) &&
            tree.node(value).kind == ast::SyntaxKind::CallExpression) {
          const ast::NodeId callCallee(
              tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
          const ast::NodeList callTypeArguments{
              tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
              tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
          if (tree.contains(callCallee) &&
              tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
              tree.contains(callTypeArguments) && callTypeArguments.empty() &&
              matchesLocalReference(tree, aliasPattern, callCallee)) {
            FunctionReturnShape shape{};
            shape.body = body;
            shape.returnStatement = returnNode;
            shape.value = value;
            shape.returnsClosureAliasCall = true;
            shape.closureAliasLet = aliasLet;
            shape.closureAliasPattern = aliasPattern;
            shape.closureAliasInitializer = aliasInitializer;
            return shape;
          }
        }
      }
    }
  }
  // RFC 0058 B1/B2 capturing-closure-alias shape: one or two leading
  // scalar-literal-initialized lets, a slotless `let f = fn() -> T { .. };`
  // alias for the closure, and a trailing zero-source-argument `return f();`:
  // `let x: T = <lit>; let f = fn() -> T { return x; }; return f();` or
  // `let a: T = <lit>; let b: T = <lit>; let f = fn() -> T { return a + b; };
  // return f();`. Structural only: the checker capture facts gate admission and
  // the builder reconciles each captured local, the zero source arguments, and
  // the one implicit by-value argument per capture. The closure alias stays
  // slotless.
  if (statements.size == 3 || statements.size == 4) {
    const size_t captureCount = statements.size - 2;
    const size_t aliasStatementIndex = captureCount;
    bool structureMatches = true;
    zc::Vector<FunctionReturnShape::CapturedScalarLocal> capturedLocalShapes;
    ast::NodeId aliasLet;
    ast::NodeId aliasPattern;
    ast::NodeId aliasInitializer;
    for (size_t index = 0; index <= aliasStatementIndex; ++index) {
      auto item = statementItem(tree, tree.list(statements)[index]);
      if (item == zc::none) {
        structureMatches = false;
        break;
      }
      ast::NodeId letNode;
      ZC_IF_SOME(value, item) { letNode = value; }
      auto declarator = localDeclarator(tree, letNode);
      if (declarator == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
          static_cast<ast::BindingDeclarationKind>(
              tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
              ast::BindingDeclarationKind::Let) {
        structureMatches = false;
        break;
      }
      ast::NodeId declaratorNode;
      ZC_IF_SOME(value, declarator) { declaratorNode = value; }
      const ast::NodeId pattern(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(initializer)) {
        structureMatches = false;
        break;
      }
      if (index < aliasStatementIndex) {
        if (!isScalarLiteral(tree.node(initializer).kind)) {
          structureMatches = false;
          break;
        }
        capturedLocalShapes.add(
            FunctionReturnShape::CapturedScalarLocal{letNode, pattern, initializer});
      } else {
        if (tree.node(initializer).kind != ast::SyntaxKind::FunctionExpression &&
            tree.node(initializer).kind != ast::SyntaxKind::LambdaExpression) {
          structureMatches = false;
          break;
        }
        aliasLet = letNode;
        aliasPattern = pattern;
        aliasInitializer = initializer;
      }
    }
    if (structureMatches && tree.node(value).kind == ast::SyntaxKind::CallExpression) {
      const ast::NodeId callCallee(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeList callTypeArguments{
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
      const ast::NodeList callArguments{
          tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
      if (tree.contains(callCallee) && tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
          tree.contains(callTypeArguments) && callTypeArguments.empty() &&
          tree.contains(callArguments) && callArguments.empty() &&
          matchesLocalReference(tree, aliasPattern, callCallee)) {
        FunctionReturnShape captureShape{};
        captureShape.body = body;
        captureShape.returnStatement = returnNode;
        captureShape.value = value;
        captureShape.returnsCapturingClosureAliasCall = true;
        captureShape.capturedLocals = zc::mv(capturedLocalShapes);
        captureShape.closureAliasLet = aliasLet;
        captureShape.closureAliasPattern = aliasPattern;
        captureShape.closureAliasInitializer = aliasInitializer;
        return captureShape;
      }
    }
  }
  // RFC 0057 slice 2 captured closure-value shape: one or two leading
  // scalar-literal-initialized lets captured by value, then a
  // `let f = fn() -> T { .. };` origin, zero or more identifier-copy lets
  // (`let g = f;`), and a trailing zero-source-argument `return g();` through
  // the final pointer slot:
  // `let x: T = <lit>; let f = fn() -> T { return x; }; let g = f; return g();`.
  // Structural only; the checker capture facts and the builder gate admission.
  if (statements.size >= 3) {
    // Walk the let run backwards from the return: zero or more identifier
    // copies, exactly one function-expression origin, then one or two scalar
    // literal lets.
    bool structureMatches = true;
    size_t cursor = statements.size - 2;
    zc::Vector<FunctionReturnShape::ClosureValueCopy> capturedValueCopies;
    ast::NodeId capturedOriginLet;
    ast::NodeId capturedOriginPattern;
    ast::NodeId capturedOriginInitializer;
    while (cursor > 0) {
      auto item = statementItem(tree, tree.list(statements)[cursor]);
      if (item == zc::none) {
        structureMatches = false;
        break;
      }
      ast::NodeId letNode;
      ZC_IF_SOME(value, item) { letNode = value; }
      auto declarator = localDeclarator(tree, letNode);
      if (declarator == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
          static_cast<ast::BindingDeclarationKind>(
              tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
              ast::BindingDeclarationKind::Let) {
        structureMatches = false;
        break;
      }
      ast::NodeId declaratorNode;
      ZC_IF_SOME(value, declarator) { declaratorNode = value; }
      const ast::NodeId pattern(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(initializer)) {
        structureMatches = false;
        break;
      }
      if (tree.node(initializer).kind == ast::SyntaxKind::FunctionExpression ||
          tree.node(initializer).kind == ast::SyntaxKind::LambdaExpression) {
        capturedOriginLet = letNode;
        capturedOriginPattern = pattern;
        capturedOriginInitializer = initializer;
        break;
      }
      if (tree.node(initializer).kind != ast::SyntaxKind::IdentExpr) {
        structureMatches = false;
        break;
      }
      capturedValueCopies.add(FunctionReturnShape::ClosureValueCopy{letNode, pattern, initializer});
      --cursor;
    }
    if (structureMatches && tree.contains(capturedOriginInitializer)) {
      // Copies were collected from the final slot backwards; reverse to
      // origin-first order and validate each initializer names the previous
      // slot's pattern, starting at the origin pattern.
      zc::Vector<FunctionReturnShape::ClosureValueCopy> orderedCopies;
      for (size_t index = capturedValueCopies.size(); index > 0; --index) {
        orderedCopies.add(capturedValueCopies[index - 1]);
      }
      ast::NodeId expectedPattern = capturedOriginPattern;
      for (const auto& copy : orderedCopies) {
        if (!matchesLocalReference(tree, expectedPattern, copy.initializer)) {
          structureMatches = false;
          break;
        }
        expectedPattern = copy.pattern;
      }
      const size_t originIndex = cursor;
      zc::Vector<FunctionReturnShape::CapturedScalarLocal> capturedLocalShapes;
      if (structureMatches) {
        for (size_t index = 0; index < originIndex; ++index) {
          auto capturedItem = statementItem(tree, tree.list(statements)[index]);
          if (capturedItem == zc::none) {
            structureMatches = false;
            break;
          }
          ast::NodeId capturedLet;
          ZC_IF_SOME(value, capturedItem) { capturedLet = value; }
          auto capturedDeclarator = localDeclarator(tree, capturedLet);
          if (capturedDeclarator == zc::none ||
              tree.node(capturedLet).kind != ast::SyntaxKind::LetStmt ||
              static_cast<ast::BindingDeclarationKind>(
                  tree.node(capturedLet).payload.words[ast::kLetStmtKindWord]) !=
                  ast::BindingDeclarationKind::Let) {
            structureMatches = false;
            break;
          }
          ast::NodeId capturedDeclaratorNode;
          ZC_IF_SOME(value, capturedDeclarator) { capturedDeclaratorNode = value; }
          const ast::NodeId capturedPattern(
              tree.node(capturedDeclaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
          const ast::NodeId capturedInitializer(
              tree.node(capturedDeclaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
          if (!tree.contains(capturedPattern) ||
              tree.node(capturedPattern).kind != ast::SyntaxKind::IdentifierPattern ||
              !tree.contains(capturedInitializer) ||
              !isScalarLiteral(tree.node(capturedInitializer).kind)) {
            structureMatches = false;
            break;
          }
          capturedLocalShapes.add(FunctionReturnShape::CapturedScalarLocal{
              capturedLet, capturedPattern, capturedInitializer});
        }
      }
      if (structureMatches && capturedLocalShapes.size() >= 1 && capturedLocalShapes.size() <= 2 &&
          tree.node(value).kind == ast::SyntaxKind::CallExpression) {
        const ast::NodeId callCallee(
            tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
        const ast::NodeList callTypeArguments{
            tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
            tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
        const ast::NodeList callArguments{
            tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
            tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
        const ast::NodeId finalPattern = orderedCopies.size() == 0
                                             ? capturedOriginPattern
                                             : orderedCopies[orderedCopies.size() - 1].pattern;
        // The environment-only forms pass zero source arguments; the mixed
        // one-parameter form passes one scalar-literal declared argument.
        zc::Vector<ast::NodeId> sourceArgumentShapes;
        bool sourceArgumentsMatch =
            tree.contains(callArguments) && (callArguments.empty() || callArguments.size == 1);
        if (sourceArgumentsMatch && callArguments.size == 1) {
          const ast::NodeId soleArgument = tree.list(callArguments)[0];
          if (!tree.contains(soleArgument) || !isScalarLiteral(tree.node(soleArgument).kind)) {
            sourceArgumentsMatch = false;
          } else {
            sourceArgumentShapes.add(soleArgument);
          }
        }
        if (sourceArgumentsMatch) {
          const uint32_t originParamsWord =
              tree.node(capturedOriginInitializer).kind == ast::SyntaxKind::LambdaExpression
                  ? ast::kLambdaExpressionParamsIdWord
                  : ast::kFunctionExpressionParamsIdWord;
          const ast::NodeId originParameterList(
              tree.node(capturedOriginInitializer).payload.words[originParamsWord]);
          if (!tree.contains(originParameterList) ||
              tree.node(originParameterList).kind != ast::SyntaxKind::FunctionParameterList) {
            sourceArgumentsMatch = false;
          } else {
            const ast::NodeList originParameters{
                tree.node(originParameterList)
                    .payload.words[ast::kFunctionParameterListParamsFirstWord],
                tree.node(originParameterList)
                    .payload.words[ast::kFunctionParameterListParamsSizeWord]};
            if (!tree.contains(originParameters) || originParameters.size != callArguments.size) {
              sourceArgumentsMatch = false;
            }
          }
        }
        if (tree.contains(callCallee) && tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
            tree.contains(callTypeArguments) && callTypeArguments.empty() && sourceArgumentsMatch &&
            matchesLocalReference(tree, finalPattern, callCallee)) {
          FunctionReturnShape capturedValueShape{};
          capturedValueShape.body = body;
          capturedValueShape.returnStatement = returnNode;
          capturedValueShape.value = value;
          capturedValueShape.returnsCapturingClosureValueCall = true;
          capturedValueShape.capturedLocals = zc::mv(capturedLocalShapes);
          capturedValueShape.closureValueCallArguments = zc::mv(sourceArgumentShapes);
          capturedValueShape.closureAliasLet = capturedOriginLet;
          capturedValueShape.closureAliasPattern = capturedOriginPattern;
          capturedValueShape.closureAliasInitializer = capturedOriginInitializer;
          capturedValueShape.closureValueCopies = zc::mv(orderedCopies);
          return capturedValueShape;
        }
      }
    }
  }
  // Closure-value copy-chain call shape: a leading `let f = fn(..) { .. };`
  // origin for a zero-capture closure, one or more identifier-copy lets
  // (`let g = f;`), and a trailing `return g(args);` through the final slot.
  // Every chain statement materializes a HIR local (the origin holds the
  // closure address, each copy holds the previous slot), so the returned call
  // lowers through the function-address/indirect-call value path rather than
  // the slotless direct-call edge. Structural shape only; the checker gates
  // the zero-capture requirement, the alias chain, the argument types, and the
  // admitted carrier set.
  if (statements.size >= 3) {
    const size_t copyCount = statements.size - 2;
    auto originItem = statementItem(tree, tree.list(statements)[0]);
    bool chainMatches = false;
    zc::Vector<FunctionReturnShape::ClosureValueCopy> copyShapes;
    ast::NodeId chainLet;
    ast::NodeId chainPattern;
    ast::NodeId chainInitializer;
    if (originItem != zc::none) {
      ast::NodeId originLet;
      ZC_IF_SOME(item, originItem) { originLet = item; }
      const auto originDeclaratorMaybe = localDeclarator(tree, originLet);
      if (originDeclaratorMaybe != zc::none &&
          tree.node(originLet).kind == ast::SyntaxKind::LetStmt &&
          static_cast<ast::BindingDeclarationKind>(
              tree.node(originLet).payload.words[ast::kLetStmtKindWord]) ==
              ast::BindingDeclarationKind::Let) {
        ast::NodeId originDeclarator;
        ZC_IF_SOME(item, originDeclaratorMaybe) { originDeclarator = item; }
        const ast::NodeId originPattern(
            tree.node(originDeclarator).payload.words[ast::kVariableDeclaratorPatternWord]);
        const ast::NodeId originInitializer(
            tree.node(originDeclarator).payload.words[ast::kVariableDeclaratorInitWord]);
        if (tree.contains(originPattern) &&
            tree.node(originPattern).kind == ast::SyntaxKind::IdentifierPattern &&
            tree.contains(originInitializer) &&
            (tree.node(originInitializer).kind == ast::SyntaxKind::FunctionExpression ||
             tree.node(originInitializer).kind == ast::SyntaxKind::LambdaExpression)) {
          ast::NodeId previousPattern = originPattern;
          bool copiesMatch = true;
          for (size_t index = 0; index < copyCount; ++index) {
            auto copyItem = statementItem(tree, tree.list(statements)[index + 1]);
            if (copyItem == zc::none) {
              copiesMatch = false;
              break;
            }
            ast::NodeId copyLet;
            ZC_IF_SOME(item, copyItem) { copyLet = item; }
            auto copyDeclarator = localDeclarator(tree, copyLet);
            if (copyDeclarator == zc::none || tree.node(copyLet).kind != ast::SyntaxKind::LetStmt ||
                static_cast<ast::BindingDeclarationKind>(
                    tree.node(copyLet).payload.words[ast::kLetStmtKindWord]) !=
                    ast::BindingDeclarationKind::Let) {
              copiesMatch = false;
              break;
            }
            ast::NodeId copyDeclaratorNode;
            ZC_IF_SOME(item, copyDeclarator) { copyDeclaratorNode = item; }
            const ast::NodeId copyPattern(
                tree.node(copyDeclaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
            const ast::NodeId copyInitializer(
                tree.node(copyDeclaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
            if (!tree.contains(copyPattern) ||
                tree.node(copyPattern).kind != ast::SyntaxKind::IdentifierPattern ||
                !tree.contains(copyInitializer) ||
                tree.node(copyInitializer).kind != ast::SyntaxKind::IdentExpr ||
                !matchesLocalReference(tree, previousPattern, copyInitializer)) {
              copiesMatch = false;
              break;
            }
            copyShapes.add(
                FunctionReturnShape::ClosureValueCopy{copyLet, copyPattern, copyInitializer});
            previousPattern = copyPattern;
          }
          if (copiesMatch && tree.node(value).kind == ast::SyntaxKind::CallExpression) {
            const ast::NodeId callCallee(
                tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
            const ast::NodeList callTypeArguments{
                tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
                tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
            if (tree.contains(callCallee) &&
                tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
                tree.contains(callTypeArguments) && callTypeArguments.empty() &&
                matchesLocalReference(tree, previousPattern, callCallee)) {
              chainMatches = true;
              chainLet = originLet;
              chainPattern = originPattern;
              chainInitializer = originInitializer;
            }
          }
        }
      }
    }
    if (chainMatches) {
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.returnsClosureValueCall = true;
      shape.closureAliasLet = chainLet;
      shape.closureAliasPattern = chainPattern;
      shape.closureAliasInitializer = chainInitializer;
      shape.closureValueCopies = zc::mv(copyShapes);
      return shape;
    }
  }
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
  if (statements.size == 3) {
    // Loop-body composite shape: a leading `mut` local declaration, an admitted
    // `while` or `do { <body> } while (<cond>);` loop whose body writes that
    // local, and a trailing `return <ident>;`. The while-loop condition is a
    // bare identifier; the do-while condition is a binary comparison with
    // ident/literal operands or a bare identifier. The loop body writes reuse
    // the mut-local write lowering; they become the loop statement's body node
    // ids.
    auto middleItem = statementItem(tree, tree.list(statements)[1]);
    ast::NodeId middleStmt;
    ZC_IF_SOME(item, middleItem) { middleStmt = item; }
    if (middleItem != zc::none &&
        (tree.node(middleStmt).kind == ast::SyntaxKind::WhileStmt ||
         tree.node(middleStmt).kind == ast::SyntaxKind::DoWhileStatement)) {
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
      // The condition admits a binary comparison with ident/literal operands
      // (at least one identifier) or a bare identifier, for both while and
      // do-while loops.
      bool conditionOk = false;
      if (tree.contains(loopCondition)) {
        if (tree.node(loopCondition).kind == ast::SyntaxKind::IdentExpr) {
          conditionOk = true;
        } else if (tree.node(loopCondition).kind == ast::SyntaxKind::BinaryExpr) {
          const ast::NodeId condLeft(
              tree.node(loopCondition).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId condRight(
              tree.node(loopCondition).payload.words[ast::kBinaryExprRhsWord]);
          if (tree.contains(condLeft) && tree.contains(condRight)) {
            const bool leftIdent = tree.node(condLeft).kind == ast::SyntaxKind::IdentExpr;
            const bool rightIdent = tree.node(condRight).kind == ast::SyntaxKind::IdentExpr;
            const bool leftOk = leftIdent || isScalarLiteral(tree.node(condLeft).kind);
            const bool rightOk = rightIdent || isScalarLiteral(tree.node(condRight).kind);
            conditionOk = leftOk && rightOk && (leftIdent || rightIdent);
          }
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
      const ast::NodeId declarations(
          tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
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
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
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
    } else if (middleItem != zc::none && tree.node(middleStmt).kind == ast::SyntaxKind::IfStmt) {
      // Conditional-local-write diamond: an initializer-less local binding, a
      // statement-level if/else whose two arms each assign that binding once,
      // and a trailing return of the binding. Bounded structurally here: one
      // declarator with an identifier pattern and a type annotation but no
      // initializer; each arm is a single plain AssignmentExpr whose
      // identifier LHS is the binding; the condition is a bare identifier or a
      // binary comparison. The bounded diamond classification (both writes are
      // Initialize) and mutability are checker decisions.
      const auto& ifNode = tree.node(middleStmt);
      const ast::NodeId ifCond(ifNode.payload.words[ast::kIfStmtCondWord]);
      const ast::NodeId ifThen(ifNode.payload.words[ast::kIfStmtThenStmtWord]);
      const ast::NodeId ifElse(ifNode.payload.words[ast::kIfStmtElseStmtWord]);
      if (!tree.contains(ifCond) || !tree.contains(ifThen) || !tree.contains(ifElse) ||
          tree.node(ifThen).kind != ast::SyntaxKind::BlockStmt ||
          tree.node(ifElse).kind != ast::SyntaxKind::BlockStmt) {
        return zc::none;
      }
      const auto condKind = tree.node(ifCond).kind;
      if (condKind != ast::SyntaxKind::IdentExpr && condKind != ast::SyntaxKind::BinaryExpr) {
        return zc::none;
      }
      auto leadingItem = statementItem(tree, tree.list(statements)[0]);
      ast::NodeId letNode;
      ZC_IF_SOME(item, leadingItem) { letNode = item; }
      if (leadingItem == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt) {
        return zc::none;
      }
      const ast::NodeId declarations(
          tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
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
      const ast::NodeId declaredType(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorTyWord]);
      const ast::NodeId initializer(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
      // The binding must be an identifier pattern with a type annotation. It
      // may be late-initialized (no initializer, so each arm performs the first
      // write) or already initialized (so each arm overwrites). An unannotated
      // binding has no closed declared type for the diamond, so it stays
      // unclaimed.
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(declaredType)) {
        return zc::none;
      }
      const bool overwrites = tree.contains(initializer);
      if (overwrites && !isScalarLiteral(tree.node(initializer).kind)) { return zc::none; }
      const auto targetName = tree.node(pattern).payload.words[ast::kIdentifierPatternNameWord];
      // Inspect one arm block. An empty block is a missing arm (the target is
      // not initialized on that path, the error-preserving ZOM4093 case). A
      // non-empty arm must be exactly one plain assignment to `targetName`.
      struct ArmInfo {
        bool present = false;
        bool missing = false;
        ast::NodeId assignment{};
      };
      auto armAssignment = [&](ast::NodeId blockNode) -> zc::Maybe<ArmInfo> {
        const auto& block = tree.node(blockNode);
        const ast::NodeList armStatements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                          block.payload.words[ast::kBlockStmtStmtsSizeWord]};
        if (!tree.contains(armStatements)) return zc::none;
        if (armStatements.size == 0) return ArmInfo{false, true, ast::NodeId{}};
        // A present arm is exactly one plain assignment to the target; the
        // checker rejects arm re-writes (ZOM4024) before this recognizer runs.
        if (armStatements.size != 1) return zc::none;
        auto item = statementItem(tree, tree.list(armStatements)[0]);
        ast::NodeId stmt;
        ZC_IF_SOME(value, item) { stmt = value; }
        if (item == zc::none || tree.node(stmt).kind != ast::SyntaxKind::ExpressionStatement) {
          return zc::none;
        }
        const ast::NodeId assignment(
            tree.node(stmt).payload.words[ast::kExpressionStatementExpressionWord]);
        if (!tree.contains(assignment) ||
            tree.node(assignment).kind != ast::SyntaxKind::AssignmentExpr ||
            static_cast<ast::AssignmentOperatorKind>(
                tree.node(assignment).payload.words[ast::kAssignmentExprOpWord]) !=
                ast::AssignmentOperatorKind::Assign) {
          return zc::none;
        }
        const ast::NodeId lhs(tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
        const ast::NodeId rhs(tree.node(assignment).payload.words[ast::kAssignmentExprRhsWord]);
        if (!tree.contains(lhs) || tree.node(lhs).kind != ast::SyntaxKind::IdentExpr ||
            !tree.contains(rhs) ||
            tree.node(lhs).payload.words[ast::kIdentExprNameWord] != targetName) {
          return zc::none;
        }
        return ArmInfo{true, false, assignment};
      };
      auto thenInfo = armAssignment(ifThen);
      auto elseInfo = armAssignment(ifElse);
      if (thenInfo == zc::none || elseInfo == zc::none) return zc::none;
      const ArmInfo& thenArm = ZC_ASSERT_NONNULL(thenInfo);
      const ArmInfo& elseArm = ZC_ASSERT_NONNULL(elseInfo);
      // At least one arm must initialize the target.
      if (!thenArm.present && !elseArm.present) return zc::none;
      if (tree.node(value).kind != ast::SyntaxKind::IdentExpr ||
          tree.node(value).payload.words[ast::kIdentExprNameWord] != targetName) {
        return zc::none;
      }
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.localPattern = pattern;
      shape.localInitializer = overwrites ? zc::Maybe<ast::NodeId>(initializer) : zc::none;
      shape.returnsLocal = true;
      shape.localReference = value;
      shape.isConditionalLocalWrite = true;
      shape.conditionalLocalWriteOverwrites = overwrites;
      shape.conditionalStatement = middleStmt;
      shape.conditionalCondition = ifCond;
      shape.thenArmMissing = thenArm.missing;
      shape.elseArmMissing = elseArm.missing;
      if (thenArm.present) {
        shape.thenAssignment = thenArm.assignment;
        shape.thenValue =
            ast::NodeId(tree.node(thenArm.assignment).payload.words[ast::kAssignmentExprRhsWord]);
      }
      if (elseArm.present) {
        shape.elseAssignment = elseArm.assignment;
        shape.elseValue =
            ast::NodeId(tree.node(elseArm.assignment).payload.words[ast::kAssignmentExprRhsWord]);
      }
      return shape;
    } else {
      // Discarded receiver-call statement shape:
      // `<let|mut> id = T { .. }; id.set(<literal args>); return id.get();`. The
      // middle statement is a discarded owner-local receiver call and the
      // trailing return is a second receiver call on the same owner local.
      // Only scalar-literal arguments and empty type-argument lists are
      // admitted; mutability is a checker decision. A non-matching middle
      // statement falls through to the later shape arms unchanged.
      bool matchesDiscardedShape =
          tree.node(middleStmt).kind == ast::SyntaxKind::ExpressionStatement;
      ast::NodeId middleCall;
      ast::NodeId middleCallee;
      ast::NodeList middleTypeArguments{0, 0};
      ast::NodeList middleArguments{0, 0};
      ast::NodeId middleReceiver;
      if (matchesDiscardedShape) {
        middleCall = ast::NodeId(
            tree.node(middleStmt).payload.words[ast::kExpressionStatementExpressionWord]);
        matchesDiscardedShape = tree.contains(middleCall) &&
                                tree.node(middleCall).kind == ast::SyntaxKind::CallExpression;
      }
      if (matchesDiscardedShape) {
        middleCallee =
            ast::NodeId(tree.node(middleCall).payload.words[ast::kCallExpressionCalleeWord]);
        middleTypeArguments = {
            tree.node(middleCall).payload.words[ast::kCallExpressionTypeArgsFirstWord],
            tree.node(middleCall).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
        middleArguments = {tree.node(middleCall).payload.words[ast::kCallExpressionArgsFirstWord],
                           tree.node(middleCall).payload.words[ast::kCallExpressionArgsSizeWord]};
        matchesDiscardedShape =
            tree.contains(middleCallee) &&
            tree.node(middleCallee).kind == ast::SyntaxKind::MemberExpression &&
            static_cast<ast::MemberAccessKind>(
                tree.node(middleCallee).payload.words[ast::kMemberExpressionAccessWord]) ==
                ast::MemberAccessKind::Dot &&
            tree.contains(middleTypeArguments) && middleTypeArguments.empty() &&
            tree.contains(middleArguments);
      }
      if (matchesDiscardedShape) {
        for (const auto argument : tree.list(middleArguments)) {
          if (!tree.contains(argument) || !isScalarLiteral(tree.node(argument).kind)) {
            matchesDiscardedShape = false;
          }
        }
      }
      if (matchesDiscardedShape) {
        middleReceiver =
            ast::NodeId(tree.node(middleCallee).payload.words[ast::kMemberExpressionObjectWord]);
        matchesDiscardedShape = tree.contains(middleReceiver) &&
                                tree.node(middleReceiver).kind == ast::SyntaxKind::IdentExpr &&
                                tree.node(value).kind == ast::SyntaxKind::CallExpression;
      }
      ast::NodeId trailingCallee;
      ast::NodeList trailingTypeArguments{0, 0};
      ast::NodeId trailingReceiver;
      if (matchesDiscardedShape) {
        trailingCallee =
            ast::NodeId(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
        trailingTypeArguments = {
            tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
            tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
        matchesDiscardedShape =
            tree.contains(trailingCallee) &&
            tree.node(trailingCallee).kind == ast::SyntaxKind::MemberExpression &&
            static_cast<ast::MemberAccessKind>(
                tree.node(trailingCallee).payload.words[ast::kMemberExpressionAccessWord]) ==
                ast::MemberAccessKind::Dot &&
            tree.contains(trailingTypeArguments) && trailingTypeArguments.empty();
      }
      if (matchesDiscardedShape) {
        trailingReceiver =
            ast::NodeId(tree.node(trailingCallee).payload.words[ast::kMemberExpressionObjectWord]);
        matchesDiscardedShape = tree.contains(trailingReceiver) &&
                                tree.node(trailingReceiver).kind == ast::SyntaxKind::IdentExpr;
      }
      auto leadingItem = statementItem(tree, tree.list(statements)[0]);
      ast::NodeId pattern;
      ast::NodeId initializer;
      if (matchesDiscardedShape && leadingItem != zc::none) {
        ast::NodeId letNode;
        ZC_IF_SOME(item, leadingItem) { letNode = item; }
        const ast::NodeId letDeclarations(
            tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
        bool letMatches =
            tree.node(letNode).kind == ast::SyntaxKind::LetStmt && tree.contains(letDeclarations) &&
            tree.node(letDeclarations).kind == ast::SyntaxKind::VariableDeclaratorList;
        ast::NodeId letDeclarator;
        if (letMatches) {
          const ast::NodeList letDeclarators{
              tree.node(letDeclarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
              tree.node(letDeclarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
          letMatches = tree.contains(letDeclarators) && letDeclarators.size == 1;
          if (letMatches) letDeclarator = tree.list(letDeclarators)[0];
        }
        if (letMatches && tree.contains(letDeclarator) &&
            tree.node(letDeclarator).kind == ast::SyntaxKind::VariableDeclarator) {
          pattern = ast::NodeId(
              tree.node(letDeclarator).payload.words[ast::kVariableDeclaratorPatternWord]);
          initializer =
              ast::NodeId(tree.node(letDeclarator).payload.words[ast::kVariableDeclaratorInitWord]);
          letMatches = tree.contains(pattern) &&
                       tree.node(pattern).kind == ast::SyntaxKind::IdentifierPattern &&
                       tree.contains(initializer) &&
                       tree.node(initializer).kind == ast::SyntaxKind::StructLiteralExpr &&
                       matchesLocalReference(tree, pattern, middleReceiver) &&
                       matchesLocalReference(tree, pattern, trailingReceiver);
        }
        if (letMatches) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = value;
          shape.localPattern = pattern;
          shape.localInitializer = initializer;
          shape.returnsLocal = true;
          shape.localReference = trailingReceiver;
          shape.returnsReceiverCall = true;
          shape.hasDiscardedReceiverCallStatement = true;
          shape.discardedCallStatement = middleStmt;
          return shape;
        }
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
  if (statements.size == 1) {
    // A single `return <int-literal> <op> <int-literal>` folds the arithmetic at
    // compile time. The body checker emits an integer-literal fact for the
    // binary node, so the builder lowers the return to that scalar constant.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::BinaryExpr &&
        isLiteralArithmeticFoldSyntax(tree, value)) {
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.returnsFoldedLiteralArithmetic = true;
      shape.unsafeBlock = zc::mv(unsafeBlock);
      return shape;
    }
    // A single `return "a" + "b"` folds the concatenation at compile time.
    // The body checker emits a string-literal fact for the binary node; the
    // builder lowers it to a scalar literal return, reusing the
    // string-literal-return path.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::BinaryExpr) {
      const auto op = static_cast<ast::BinaryOperatorKind>(
          tree.node(value).payload.words[ast::kBinaryExprOpWord]);
      if (op == ast::BinaryOperatorKind::Add) {
        const ast::NodeId left(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId right(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
        if (tree.contains(left) && tree.contains(right) &&
            tree.node(left).kind == ast::SyntaxKind::StringLiteralExpr &&
            tree.node(right).kind == ast::SyntaxKind::StringLiteralExpr) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = value;
          shape.returnsFoldedStringConcat = true;
          shape.unsafeBlock = zc::mv(unsafeBlock);
          return shape;
        }
      }
    }
    // A single `return <float-literal> as <integer-primitive>;` folds the cast
    // to an integer constant at compile time. The body checker emits an
    // integer-literal fact for the cast node; the builder lowers it to a
    // scalar literal return, reusing the literal-return path. The shape only
    // requires the float-literal inner structure; the target type is a
    // checker decision.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::CastExpression) {
      const ast::NodeId castExpr(tree.node(value).payload.words[ast::kCastExpressionExprWord]);
      if (tree.contains(castExpr) &&
          tree.node(castExpr).kind == ast::SyntaxKind::FloatLiteralExpr) {
        FunctionReturnShape shape{};
        shape.body = body;
        shape.returnStatement = returnNode;
        shape.value = value;
        shape.returnsFoldedFloatCast = true;
        shape.unsafeBlock = zc::mv(unsafeBlock);
        return shape;
      }
    }
    // A single `return <BinaryExpr>` returns the operation result directly. The
    // BinaryExpr is one of the six relational comparisons (result bool) or one of
    // the twelve arithmetic/bitwise operators (result operand type) over two
    // operands, each an IdentExpr parameter reference or a scalar literal, with
    // at least one parameter. Which operators are supported is a checker
    // decision; the shape only requires the primitive-binary structure.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::BinaryExpr &&
        isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
            tree.node(value).payload.words[ast::kBinaryExprOpWord]))) {
      const ast::NodeId left(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId right(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(left) || !tree.contains(right)) return zc::none;
      const bool leftIdent = tree.node(left).kind == ast::SyntaxKind::IdentExpr;
      const bool rightIdent = tree.node(right).kind == ast::SyntaxKind::IdentExpr;
      const bool leftLiteral = isScalarLiteral(tree.node(left).kind);
      const bool rightLiteral = isScalarLiteral(tree.node(right).kind);
      if ((!leftIdent && !leftLiteral) || (!rightIdent && !rightLiteral) ||
          (!leftIdent && !rightIdent)) {
        return zc::none;
      }
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.returnsComparison = true;
      shape.comparisonLeft = left;
      shape.comparisonRight = right;
      shape.comparisonLeftIsLiteral = !leftIdent;
      shape.comparisonRightIsLiteral = !rightIdent;
      shape.unsafeBlock = zc::mv(unsafeBlock);
      return shape;
    }
    // A single `return <UnaryExpression>` returns the unary result directly.
    // The UnaryExpression is one of the four primitive unary operators
    // (`+` `-` `~` `!`) over one operand, an IdentExpr parameter reference or a
    // scalar literal. The HIR builder desugars each to an equivalent binary
    // operation, reusing the comparison-return materialization path.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::UnaryExpression) {
      const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
          tree.node(value).payload.words[ast::kUnaryExpressionOpWord]);
      const bool isPrimitiveUnary = unaryOp == ast::UnaryOperatorKind::Plus ||
                                    unaryOp == ast::UnaryOperatorKind::Minus ||
                                    unaryOp == ast::UnaryOperatorKind::LogicalNot ||
                                    unaryOp == ast::UnaryOperatorKind::BitNot;
      if (isPrimitiveUnary) {
        const ast::NodeId operand(tree.node(value).payload.words[ast::kUnaryExpressionOperandWord]);
        if (tree.contains(operand)) {
          const bool operandIdent = tree.node(operand).kind == ast::SyntaxKind::IdentExpr;
          const bool operandLiteral = isScalarLiteral(tree.node(operand).kind);
          if (operandIdent) {
            FunctionReturnShape shape{};
            shape.body = body;
            shape.returnStatement = returnNode;
            shape.value = value;
            shape.returnsUnary = true;
            shape.unaryOperand = operand;
            shape.unsafeBlock = zc::mv(unsafeBlock);
            return shape;
          }
          if (operandLiteral && tree.node(operand).kind == ast::SyntaxKind::IntLiteral) {
            // An integer-literal operand has no reference to anchor the operand
            // type, so the body checker folds the operation to a literal fact on
            // the unary node. The builder lowers the return to that constant.
            // Every other literal kind stays unclaimed and drains.
            FunctionReturnShape shape{};
            shape.body = body;
            shape.returnStatement = returnNode;
            shape.value = value;
            shape.returnsFoldedLiteralUnary = true;
            shape.unsafeBlock = zc::mv(unsafeBlock);
            return shape;
          }
        }
      }
    }
    // A single `return unsafe { *ptr }` where `ptr` is a raw-pointer
    // parameter. The Deref unary over an IdentExpr parameter reference is
    // lowered to a parameter reference wrapped in an unsafe block; the MIR
    // builder emits a [Dereference] projection on the parameter place.
    //
    // A dereference outside an unsafe block is not a raw-pointer dereference:
    // it reads through a reference type, which has no place root and no
    // lowering in this slice. Rejecting it here keeps the shape unclaimed so
    // the definition drains as a capability gap instead of reaching a builder
    // that requires the unsafe block and can only fail.
    if (unsafeBlock != zc::none && tree.contains(value) &&
        tree.node(value).kind == ast::SyntaxKind::UnaryExpression) {
      const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
          tree.node(value).payload.words[ast::kUnaryExpressionOpWord]);
      if (unaryOp == ast::UnaryOperatorKind::Deref) {
        const ast::NodeId operand(tree.node(value).payload.words[ast::kUnaryExpressionOperandWord]);
        if (tree.contains(operand) && tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = value;
          shape.returnsRawDereference = true;
          shape.rawDereferenceOperand = operand;
          shape.unsafeBlock = zc::mv(unsafeBlock);
          return shape;
        }
      }
    }
    // Single-statement free-function shape:
    // `return <ordinary-parameter>.<field>;` reads one field of a by-value
    // struct parameter. There are no locals in the body, so the member object is
    // necessarily a callable parameter; the builder resolves it against the
    // binder facts. Methods keep the receiver-only shapes.
    if (!isMethod && tree.contains(value) &&
        tree.node(value).kind == ast::SyntaxKind::MemberExpression &&
        static_cast<ast::MemberAccessKind>(
            tree.node(value).payload.words[ast::kMemberExpressionAccessWord]) ==
            ast::MemberAccessKind::Dot) {
      const ast::NodeId object(tree.node(value).payload.words[ast::kMemberExpressionObjectWord]);
      if (tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::IdentExpr) {
        FunctionReturnShape shape{};
        shape.body = body;
        shape.returnStatement = returnNode;
        shape.value = value;
        shape.returnsParameterField = true;
        shape.unsafeBlock = zc::mv(unsafeBlock);
        return shape;
      }
    }
    // Single-statement enum construction return:
    // `return Result::Ok(41);`. The return value is a CallExpression whose
    // callee is a qualified MemberExpression (e.g. `Result::Ok`). The body
    // checker produces an aggregate fact for the construction; the builder
    // lowers it to a HirNominalAggregateExpression wired directly to the
    // return value (no intermediate local).
    if (tree.contains(value) && isEnumConstructionCall(tree, value)) {
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.returnsEnumConstruction = true;
      shape.unsafeBlock = zc::mv(unsafeBlock);
      return shape;
    }
    // Single-statement aggregate construction return:
    // `fn f() -> dyn I { return P { ..constants.. }; }`. The return value is
    // a StructLiteralExpr whose concrete type is erased to the existential
    // return type by the body checker. The HIR builder attaches a
    // HirErasureRecord to the function declaration so downstream stages emit
    // the fat-pointer carrier.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::StructLiteralExpr) {
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.returnsAggregateConstruction = true;
      shape.unsafeBlock = zc::mv(unsafeBlock);
      return shape;
    }
    // Single-statement error-propagate return: `return f(args)?!;`. The
    // return value is a PostfixExpression whose operator is ErrorPropagate
    // and whose operand is a CallExpression. The operator is a codegen
    // no-op: the error-union aggregate passes through unchanged.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::PostfixExpression) {
      const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
          tree.node(value).payload.words[ast::kPostfixExpressionOpWord]);
      if (postfixOp == ast::PostfixOperatorKind::ErrorPropagate) {
        const ast::NodeId operand(
            tree.node(value).payload.words[ast::kPostfixExpressionOperandWord]);
        if (tree.contains(operand) && tree.node(operand).kind == ast::SyntaxKind::CallExpression) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = operand;
          shape.returnsErrorPropagateCall = true;
          shape.unsafeBlock = zc::mv(unsafeBlock);
          return shape;
        }
      }
      if (postfixOp == ast::PostfixOperatorKind::ErrorUnwrap) {
        const ast::NodeId operand(
            tree.node(value).payload.words[ast::kPostfixExpressionOperandWord]);
        if (tree.contains(operand) && tree.node(operand).kind == ast::SyntaxKind::CallExpression) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = operand;
          shape.returnsErrorUnwrapCall = true;
          shape.unsafeBlock = zc::mv(unsafeBlock);
          return shape;
        }
      }
    }
    // Single-statement dyn-trait method call on a callable parameter:
    // `fn f(a: dyn I) -> T { return a.m(); }`. The return value is a
    // CallExpression whose callee is a dot-access MemberExpression; the
    // receiver is an IdentExpr naming a callable parameter. The body
    // checker resolves the call through the existential type and records
    // a DynMethodCallable dispatch fact. The builder lowers the receiver
    // through the parameter carrier and the call through an indirect
    // vtable dispatch.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::CallExpression) {
      const ast::NodeId paramCallee(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeList paramTypeArgs{
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
      if (tree.contains(paramCallee) &&
          tree.node(paramCallee).kind == ast::SyntaxKind::MemberExpression &&
          static_cast<ast::MemberAccessKind>(
              tree.node(paramCallee).payload.words[ast::kMemberExpressionAccessWord]) ==
              ast::MemberAccessKind::Dot &&
          tree.contains(paramTypeArgs) && paramTypeArgs.empty()) {
        const ast::NodeId paramReceiver(
            tree.node(paramCallee).payload.words[ast::kMemberExpressionObjectWord]);
        if (tree.contains(paramReceiver) &&
            tree.node(paramReceiver).kind == ast::SyntaxKind::IdentExpr) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = value;
          shape.returnsParameterReceiverCall = true;
          shape.unsafeBlock = zc::mv(unsafeBlock);
          return shape;
        }
      }
    }
    // A single-statement `return a[0];` on a callable parameter has no
    // admitted lowering shape: the body checker produces ReadIndex facts, but
    // the HIR verifier has no parameter-index return carrier. Reject it as a
    // capability gap (ZOM4099) rather than letting the builder emit an
    // unverifiable HIR node.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::IndexExpression) {
      return zc::none;
    }
    // A tuple literal return (`return (1, 2);`) has no admitted lowering
    // shape: the HIR verifier has no tuple-value carrier. Reject it as a
    // capability gap rather than emitting a shape with no recognized return
    // form, which the verifier reports as an internal error.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::TupleLiteral) {
      return zc::none;
    }
    // A dereference that reaches this fallback was not claimed as a raw-pointer
    // dereference above, so its operand is a reference (a dereference outside an
    // unsafe block). Reading through a reference has no place root and no
    // lowering in this slice; the fallthrough shape carries no lowering form,
    // so the HIR builder would emit a body the verifier rejects. Decline here
    // so the definition drains as a capability gap.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::UnaryExpression &&
        static_cast<ast::UnaryOperatorKind>(
            tree.node(value).payload.words[ast::kUnaryExpressionOpWord]) ==
            ast::UnaryOperatorKind::Deref) {
      return zc::none;
    }
    // A cast return outside the compile-time float-literal fold arm above has
    // no admitted lowering in the scalar carrier slice: an integer-literal or
    // reference cast (`return 1 as i32`, `return a as i32`, `return 1 as i64`)
    // would otherwise ride this generic fallthrough and fail later as an
    // ir-phase incident with no user diagnostic. Decline here so the
    // definition drains as a capability gap (ZOM4099); casts in local
    // initializer position keep their separate admitted lowering.
    if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::CastExpression) {
      return zc::none;
    }
    FunctionReturnShape shape{};
    shape.body = body;
    shape.returnStatement = returnNode;
    shape.value = value;
    shape.unsafeBlock = zc::mv(unsafeBlock);
    return shape;
  }
  // Dyn field-access shape: exactly three statements -- an aggregate-initialized
  // local with per-field erasure, a field-read local, and a trailing
  // method-call return on the field-read local.
  if (statements.size == 3) {
    auto aggregateDeclarator = localDeclarator(tree, tree.list(statements)[0]);
    auto fieldReadDeclarator = localDeclarator(tree, tree.list(statements)[1]);
    if (aggregateDeclarator != zc::none && fieldReadDeclarator != zc::none) {
      ast::NodeId aggregateDecl;
      ZC_IF_SOME(v, aggregateDeclarator) { aggregateDecl = v; }
      ast::NodeId fieldReadDecl;
      ZC_IF_SOME(v, fieldReadDeclarator) { fieldReadDecl = v; }
      const ast::NodeId aggregatePattern(
          tree.node(aggregateDecl).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId aggregateInit(
          tree.node(aggregateDecl).payload.words[ast::kVariableDeclaratorInitWord]);
      const ast::NodeId fieldReadPattern(
          tree.node(fieldReadDecl).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId fieldReadInit(
          tree.node(fieldReadDecl).payload.words[ast::kVariableDeclaratorInitWord]);
      if (tree.contains(aggregateInit) &&
          tree.node(aggregateInit).kind == ast::SyntaxKind::StructLiteralExpr &&
          tree.contains(fieldReadInit) &&
          tree.node(fieldReadInit).kind == ast::SyntaxKind::MemberExpression &&
          static_cast<ast::MemberAccessKind>(
              tree.node(fieldReadInit).payload.words[ast::kMemberExpressionAccessWord]) ==
              ast::MemberAccessKind::Dot &&
          matchesLocalReference(
              tree, aggregatePattern,
              ast::NodeId(
                  tree.node(fieldReadInit).payload.words[ast::kMemberExpressionObjectWord])) &&
          tree.node(value).kind == ast::SyntaxKind::CallExpression) {
        const ast::NodeId callCallee(
            tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
        if (tree.contains(callCallee) &&
            tree.node(callCallee).kind == ast::SyntaxKind::MemberExpression &&
            static_cast<ast::MemberAccessKind>(
                tree.node(callCallee).payload.words[ast::kMemberExpressionAccessWord]) ==
                ast::MemberAccessKind::Dot &&
            matchesLocalReference(
                tree, fieldReadPattern,
                ast::NodeId(
                    tree.node(callCallee).payload.words[ast::kMemberExpressionObjectWord]))) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = value;
          shape.dynFieldAccessReturn = true;
          shape.unsafeBlock = zc::mv(unsafeBlock);
          return shape;
        }
      }
    }
  }
  {
    auto sequential = sequentialLocalShape(tree, body);
    // The N>=2 sequential shape is claimed for every leading-`let` body. A body
    // with exactly one leading `let` is normally handled by the single-local
    // path; only when that single binding is a primitive binary does it route
    // here, reusing the complete sequential binary lowering instead of a
    // separate single-local binary rail.
    if (sequential != zc::none) {
      bool routeToSequential = false;
      // Set when the shape's statement list was expanded from statement-position
      // scopes. Such a body is consumed only by the sequential rail.
      bool statementScopeExpanded = false;
      // Set when this sequential body is wrapped in an unsafe block whose only
      // content is the benign trailing return. The recursive MIR builder
      // structurally lowers every component and emits the child-scope
      // Enter/Exit boundaries itself, so the marker can be preserved instead
      // of dropped. Any component the recursive builder does not model (a cast
      // or ternary binding, a binary-value write, a fold-only carrier) keeps
      // the marker dropped and drains as before.
      bool recursiveUnsafeSafe = false;
      ZC_IF_SOME(shape, sequential) {
        // A flat primitive-binary return over trailing plain writes
        // (`mut s = 0; s = 2; return 3 + s;`) rides the sequential rail, which
        // already lowers writes and a binary return; the single-local write
        // arm models only a place return. The inner binary's leaves are
        // scalar literals or locals, so like a trailing local-reference
        // return an enclosing unsafe block is transparent here: no unsafe
        // operation is representable in the admitted leaves, and the router
        // already drops the marker for non-literal multi-statement bodies.
        bool writtenFlatBinaryReturn = false;
        statementScopeExpanded = shape.statementScopeExpanded;
        if (!shape.localWrites.empty() &&
            tree.node(shape.returnValue).kind == ast::SyntaxKind::BinaryExpr) {
          const auto& writtenBinary = tree.node(shape.returnValue);
          const ast::NodeId writtenBinaryLeft(writtenBinary.payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId writtenBinaryRight(
              writtenBinary.payload.words[ast::kBinaryExprRhsWord]);
          writtenFlatBinaryReturn =
              tree.node(writtenBinaryLeft).kind != ast::SyntaxKind::BinaryExpr &&
              tree.node(writtenBinaryRight).kind != ast::SyntaxKind::BinaryExpr;
        }
        const auto benignInitializerKind = [](SequentialInitializerKind kind) {
          return kind == SequentialInitializerKind::Literal ||
                 kind == SequentialInitializerKind::LocalReference ||
                 kind == SequentialInitializerKind::ParameterReference ||
                 kind == SequentialInitializerKind::FoldedLiteralArithmetic ||
                 kind == SequentialInitializerKind::FoldedLiteralUnary;
        };
        bool benignComponents = true;
        for (const auto& binding : shape.bindings) {
          if (!benignInitializerKind(binding.initializerKind)) benignComponents = false;
        }
        for (const auto& write : shape.localWrites) {
          if (write.valueKind != SequentialInitializerKind::Literal &&
              write.valueKind != SequentialInitializerKind::LocalReference &&
              write.valueKind != SequentialInitializerKind::ParameterReference) {
            benignComponents = false;
          }
        }
        const bool benignReturnValue =
            shape.returnsLiteral || isScalarLiteral(tree.node(shape.returnValue).kind) ||
            tree.node(shape.returnValue).kind == ast::SyntaxKind::IdentExpr ||
            (writtenFlatBinaryReturn && !shape.localWrites.empty());
        recursiveUnsafeSafe =
            sequentialUnsafeBlock != zc::none && benignComponents && benignReturnValue;
        // The literal-return rail has no unsafe lowering (the shape-table MIR
        // strategy declines an unsafe block), so an unsafe-wrapped literal
        // stays unclaimed and drains at the capability boundary instead of
        // publishing a HIR body the MIR builder rejects with an incident.
        // The recursive builder rail is the exception: it emits the scope
        // boundaries itself (recursiveUnsafeSafe).
        const bool literalTrappedInUnsafe =
            shape.returnsLiteral && unsafeBlock != zc::none && !recursiveUnsafeSafe;
        // A single benign leading binding whose trailing return reads a
        // different identifier (a parameter, since it cannot match the
        // binding's own pattern): admitted when the body was a sole nested
        // block unwrapped above (`{ let b = 1; return a; }`), or when a
        // trailing plain write precedes the parameter return
        // (`mut s = 0; s = 2; return z;`). The flat, write-free spelling
        // (`let x = 1; return a;`) keeps draining, so this is never gated on
        // binding count alone.
        const bool singleBindingReturnsParameter =
            shape.bindings.size() == 1 &&
            benignInitializerKind(shape.bindings[0].initializerKind) &&
            tree.node(shape.returnValue).kind == ast::SyntaxKind::IdentExpr &&
            !matchesLocalReference(tree, shape.bindings[0].pattern, shape.returnValue) &&
            (bodyUnwrappedFromNestedBlock || !shape.localWrites.empty());
        if (statementScopeExpanded) {
          // A body whose statements were spliced out of a statement-position
          // scope has no other consumer: the classifiers below read the raw
          // statement list, where the scope statement stands in for the
          // statements it contributes. The expanded shape is admitted, so it
          // routes here. An enclosing unsafe block keeps draining: the
          // recursive unsafe-body rail has no statement-scope coverage, and a
          // capability gap is the honest report.
          routeToSequential = unsafeBlock == zc::none;
        } else {
          routeToSequential =
              !literalTrappedInUnsafe &&
              (shape.bindings.size() >= 2 || shape.returnsLiteral || writtenFlatBinaryReturn ||
               singleBindingReturnsParameter ||
               // A benign single-binding body wrapped in an unsafe block routes
               // here so the recursive MIR builder can emit the scope boundaries;
               // the single-local strategy table arm models no unsafe scope.
               (shape.bindings.size() == 1 &&
                (recursiveUnsafeSafe ||
                 shape.bindings[0].initializerKind == SequentialInitializerKind::PrimitiveBinary ||
                 shape.bindings[0].initializerKind == SequentialInitializerKind::PrimitiveUnary ||
                 shape.bindings[0].initializerKind == SequentialInitializerKind::Cast ||
                 shape.bindings[0].initializerKind == SequentialInitializerKind::Ternary ||
                 shape.bindings[0].initializerKind ==
                     SequentialInitializerKind::FoldedStringConcat ||
                 shape.bindings[0].initializerKind ==
                     SequentialInitializerKind::FoldedLiteralArithmetic ||
                 shape.bindings[0].initializerKind ==
                     SequentialInitializerKind::FoldedLiteralUnary ||
                 isComparisonReturnSyntax(tree, shape.returnValue) ||
                 isNestedBinaryReturnSyntax(tree, shape.returnValue))));
        }
      }
      if (routeToSequential) {
        FunctionReturnShape shape{};
        shape.body = body;
        shape.returnStatement = returnNode;
        shape.value = value;
        shape.returnsLocal = true;
        shape.localReference = value;
        shape.isSequentialLocalReturn = true;
        shape.unsafeBlock =
            recursiveUnsafeSafe ? zc::mv(sequentialUnsafeBlock) : zc::mv(unsafeBlock);
        return shape;
      }
      if (statementScopeExpanded) {
        // An expanded body that did not route here stays unclaimed: no
        // classifier below can read a statement-position scope.
        return zc::none;
      }
    }
  }
  auto localStatement = statementItem(tree, tree.list(statements)[0]);
  if (localStatement == zc::none) return zc::none;
  ast::NodeId letNode;
  ZC_IF_SOME(statement, localStatement) { letNode = statement; }
  if (tree.node(letNode).kind != ast::SyntaxKind::LetStmt) { return zc::none; }
  // Two-statement multi-field struct-literal local summed over two fields:
  // `let p: P = P { x: 1, y: 2 }; return p.x <op> p.y;` (also the mirrored
  // operand order and the arithmetic/comparison operator families). The
  // leading binding must be a single-declarator `let` whose initializer is a
  // struct literal, and the return value a primitive binary whose two operands
  // are each a dot MemberExpression on that same local. This is claimed before
  // the generic single-local fallthrough, which takes its local reference from
  // the returned expression and therefore rejects a binary. The operator
  // family and field indices are checker decisions resolved downstream.
  if (statements.size == 2 && tree.contains(value) &&
      tree.node(value).kind == ast::SyntaxKind::BinaryExpr &&
      isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
          tree.node(value).payload.words[ast::kBinaryExprOpWord]))) {
    const ast::NodeId binaryLeft(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId binaryRight(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
    auto declaratorNode = localDeclarator(tree, letNode);
    if (declaratorNode != zc::none && tree.contains(binaryLeft) && tree.contains(binaryRight)) {
      ast::NodeId declarator;
      ZC_IF_SOME(localDeclaratorValue, declaratorNode) { declarator = localDeclaratorValue; }
      const ast::NodeId pattern(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(
          tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
      auto isLocalFieldOperand = [&](ast::NodeId operand) -> bool {
        if (tree.node(operand).kind != ast::SyntaxKind::MemberExpression) return false;
        const auto& member = tree.node(operand);
        if (static_cast<ast::MemberAccessKind>(
                member.payload.words[ast::kMemberExpressionAccessWord]) !=
            ast::MemberAccessKind::Dot) {
          return false;
        }
        return matchesLocalReference(
            tree, pattern, ast::NodeId(member.payload.words[ast::kMemberExpressionObjectWord]));
      };
      if (tree.node(initializer).kind == ast::SyntaxKind::StructLiteralExpr &&
          isLocalFieldOperand(binaryLeft) && isLocalFieldOperand(binaryRight)) {
        FunctionReturnShape shape{};
        shape.body = body;
        shape.returnStatement = returnNode;
        shape.value = value;
        shape.localPattern = pattern;
        shape.localInitializer = initializer;
        shape.returnsLocal = true;
        shape.returnsLocalFieldBinary = true;
        shape.localFieldBinaryLeft = binaryLeft;
        shape.localFieldBinaryRight = binaryRight;
        shape.unsafeBlock = zc::mv(unsafeBlock);
        return shape;
      }
    }
  }
  ast::NodeId localReference = value;
  bool returnsReceiverCall = false;
  bool returnsDirectAggregateCall = false;
  bool returnsDirectScalarLocalCall = false;
  bool returnsDirectExistentialCall = false;
  bool returnsLocalIncrement = false;
  bool returnsLocalPostfixIncrement = false;
  bool returnsPrimitiveUnary = false;
  bool returnsPrimitiveBinary = false;
  ast::NodeId returnedBinaryLeft;
  ast::NodeId returnedBinaryRight;
  bool returnsArrayIndexFold = false;
  bool returnsLengthFold = false;
  bool returnsLocalField = tree.node(value).kind == ast::SyntaxKind::MemberExpression;
  const auto reborrow = reborrowReference(tree, value);
  const auto localBorrow = localBorrowReference(tree, value);
  if (tree.node(value).kind == ast::SyntaxKind::CallExpression) {
    const ast::NodeId callee(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList callTypeArguments{
        tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
        tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList callArguments{
        tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
        tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
    if (tree.contains(callee) && tree.node(callee).kind == ast::SyntaxKind::MemberExpression &&
        static_cast<ast::MemberAccessKind>(
            tree.node(callee).payload.words[ast::kMemberExpressionAccessWord]) ==
            ast::MemberAccessKind::Dot) {
      localReference =
          ast::NodeId(tree.node(callee).payload.words[ast::kMemberExpressionObjectWord]);
      returnsReceiverCall = true;
    } else if (statements.size == 2 && tree.contains(callee) &&
               tree.node(callee).kind == ast::SyntaxKind::IdentExpr &&
               tree.contains(callTypeArguments) && callTypeArguments.empty() &&
               tree.contains(callArguments) && callArguments.size == 1 &&
               tree.contains(tree.list(callArguments)[0]) &&
               tree.node(tree.list(callArguments)[0]).kind == ast::SyntaxKind::IdentExpr) {
      // Two-statement direct call: `let v = <initializer>; return f(v);`. The
      // sole call argument must name the single local; the carrier is split on
      // the initializer kind below once it is resolved: StructLiteralExpr routes
      // the by-value aggregate slice, a scalar literal routes the scalar-local
      // slice, and every other initializer keeps the generic capability drain.
      localReference = tree.list(callArguments)[0];
      returnsDirectAggregateCall = true;
    } else {
      return zc::none;
    }
  } else if (returnsLocalField) {
    // A `x.length` read on an array-literal-initialized local folds to the
    // array length at compile time. The body checker emits a literal fact for
    // the MemberExpression node; the builder lowers the return to that
    // literal. The shape only verifies the structure (Dot access, property
    // `length`, IdentExpr object); the initializer kind is validated below
    // after the initializer node is resolved.
    const auto lengthAccessKind = static_cast<ast::MemberAccessKind>(
        tree.node(value).payload.words[ast::kMemberExpressionAccessWord]);
    if (lengthAccessKind == ast::MemberAccessKind::Dot) {
      const auto lengthPropertyName = tree.ident(
          ast::IdentId(tree.node(value).payload.words[ast::kMemberExpressionPropertyWord]));
      if (lengthPropertyName == "length"_zc) {
        returnsLengthFold = true;
        returnsLocalField = false;
      }
    }
    localReference = ast::NodeId(tree.node(value).payload.words[ast::kMemberExpressionObjectWord]);
  } else if (reborrow != zc::none) {
    ZC_IF_SOME(reference, reborrow) { localReference = reference; }
  } else if (localBorrow != zc::none) {
    ZC_IF_SOME(reference, localBorrow) { localReference = reference; }
  } else if (tree.node(value).kind == ast::SyntaxKind::UnaryExpression) {
    // A prefix increment/decrement return (`return ++x;` / `return --x;`)
    // desugars to a binary write (`x = x +/- 1`) followed by a local
    // reference return. The operand must be an identifier naming the
    // declared local; the binding match is verified downstream by the
    // builder.
    const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
        tree.node(value).payload.words[ast::kUnaryExpressionOpWord]);
    if (unaryOp == ast::UnaryOperatorKind::PreIncrement ||
        unaryOp == ast::UnaryOperatorKind::PreDecrement) {
      const ast::NodeId unaryOperand(
          tree.node(value).payload.words[ast::kUnaryExpressionOperandWord]);
      if (tree.contains(unaryOperand) &&
          tree.node(unaryOperand).kind == ast::SyntaxKind::IdentExpr) {
        localReference = unaryOperand;
        returnsLocalIncrement = true;
      }
    } else if (unaryOp == ast::UnaryOperatorKind::LogicalNot ||
               unaryOp == ast::UnaryOperatorKind::Plus ||
               unaryOp == ast::UnaryOperatorKind::Minus ||
               unaryOp == ast::UnaryOperatorKind::BitNot) {
      // A primitive unary return (`return !x;` / `return +x;` / etc.)
      // desugars to an equivalent binary with a synthetic constant operand
      // (e.g. `!x` lowers to `x == false`). The operand must be an
      // identifier naming the declared local or a parameter; the builder
      // validates the call fact and resolves the operand.
      const ast::NodeId unaryOperand(
          tree.node(value).payload.words[ast::kUnaryExpressionOperandWord]);
      if (tree.contains(unaryOperand) &&
          tree.node(unaryOperand).kind == ast::SyntaxKind::IdentExpr) {
        localReference = unaryOperand;
        returnsPrimitiveUnary = true;
      }
    }
  } else if (tree.node(value).kind == ast::SyntaxKind::BinaryExpr &&
             isPrimitiveBinaryArithmeticOperator(static_cast<ast::BinaryOperatorKind>(
                 tree.node(value).payload.words[ast::kBinaryExprOpWord]))) {
    // A primitive arithmetic return over an already-declared local:
    // `let x: T = <lit>; return x <op> <operand>;`. The spelling is the
    // explicit counterpart of the desugared unary form above, so it reuses the
    // same leaf-arm carrier; the builder resolves the operation from the
    // binary's checked call fact. The operands are classified here only
    // structurally (scalar literal or identifier); the binding pattern is not
    // resolved yet, so the local-reference anchor and the admitted leaf set are
    // settled further down.
    const ast::NodeId binaryLeft(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId binaryRight(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(binaryLeft) || !tree.contains(binaryRight)) { return zc::none; }
    const auto isAdmittedLeaf = [&](ast::NodeId operand) {
      if (!tree.contains(operand)) { return false; }
      if (isScalarLiteral(tree.node(operand).kind)) { return true; }
      return tree.node(operand).kind == ast::SyntaxKind::IdentExpr;
    };
    if (isAdmittedLeaf(binaryLeft) && isAdmittedLeaf(binaryRight)) {
      returnedBinaryLeft = binaryLeft;
      returnedBinaryRight = binaryRight;
      // The local-reference anchor is deliberately left untouched here. It
      // names the declared local, and at this point the binding pattern is not
      // yet resolved, so treating the first identifier operand as the anchor
      // would let a parameter operand masquerade as the local.
      returnsPrimitiveBinary = true;
    }
  } else if (tree.node(value).kind == ast::SyntaxKind::PostfixExpression) {
    // A postfix increment/decrement return (`return x++;` / `return x--;`)
    // returns the old value. The increment write is dead (the local is
    // destroyed after return) and elides to a local reference return. The
    // operand must be an identifier naming the declared local; the binding
    // match is verified downstream by the builder.
    const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
        tree.node(value).payload.words[ast::kPostfixExpressionOpWord]);
    if (postfixOp == ast::PostfixOperatorKind::Increment ||
        postfixOp == ast::PostfixOperatorKind::Decrement) {
      const ast::NodeId postfixOperand(
          tree.node(value).payload.words[ast::kPostfixExpressionOperandWord]);
      if (tree.contains(postfixOperand) &&
          tree.node(postfixOperand).kind == ast::SyntaxKind::IdentExpr) {
        localReference = postfixOperand;
        returnsLocalPostfixIncrement = true;
      }
    }
  } else if (tree.node(value).kind == ast::SyntaxKind::IndexExpression) {
    // A constant-index array access (`return a[0];`) folds to the selected
    // element at compile time. The base must be a bare identifier naming the
    // declared local; the index must be an integer literal. The fold itself
    // runs in the body checker, so the shape only verifies the structure.
    const ast::NodeId indexBase(tree.node(value).payload.words[ast::kIndexExpressionObjectWord]);
    const ast::NodeId indexSubscript(
        tree.node(value).payload.words[ast::kIndexExpressionIndexWord]);
    if (tree.contains(indexBase) && tree.node(indexBase).kind == ast::SyntaxKind::IdentExpr &&
        tree.contains(indexSubscript) &&
        tree.node(indexSubscript).kind == ast::SyntaxKind::IntLiteral) {
      localReference = indexBase;
      returnsArrayIndexFold = true;
    }
  }
  // The binary carrier resolves its local-reference anchor below, once the
  // binding pattern is known; every other carrier anchors here.
  if (!returnsPrimitiveBinary && (!tree.contains(localReference) ||
                                  tree.node(localReference).kind != ast::SyntaxKind::IdentExpr)) {
    return zc::none;
  }
  const ast::NodeId declarations(tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
  if (!tree.contains(declarations) ||
      tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
    return zc::none;
  }
  const auto& declarationList = tree.node(declarations);
  const ast::NodeList declarators{
      declarationList.payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
      declarationList.payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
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
  if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern) {
    return zc::none;
  }
  // Every carrier except the binary one anchors on the local this declarator
  // declares, so the anchor must name the same identifier the pattern declares.
  // A reference to a parameter (`fn f(a: i32) -> i32 { let x = 1; return a; }`)
  // binds no owner local, and the builder resolves only owner-local bindings,
  // so the shape drains as the per-definition capability code instead of
  // reaching a construction invariant.
  if (!returnsPrimitiveBinary && !matchesLocalReference(tree, pattern, localReference)) {
    return zc::none;
  }
  if (!tree.contains(initializer) && statements.size == 2) {
    // An uninitialized local cannot drive a length fold; restore the
    // local-field classification so the builder uses the member-fact path.
    if (returnsLengthFold) {
      returnsLengthFold = false;
      returnsLocalField = true;
    }
    // A local borrow requires the referent to be initialized at the borrow point.
    if (localBorrow != zc::none) return zc::none;
    // An uninitialized local passed as a direct-call argument is outside both
    // local-argument carriers, which require a literal or aggregate initializer.
    if (returnsDirectAggregateCall) return zc::none;
    FunctionReturnShape shape{};
    shape.body = body;
    shape.returnStatement = returnNode;
    shape.value = value;
    shape.localPattern = pattern;
    shape.returnsLocal = true;
    shape.localReference = localReference;
    shape.returnsLocalField = returnsLocalField;
    shape.returnsLocalReborrow = reborrow != zc::none;
    shape.returnsReceiverCall = returnsReceiverCall;
    shape.returnsDirectAggregateCall = returnsDirectAggregateCall;
    shape.returnsLocalBorrow = localBorrow != zc::none;
    shape.unsafeBlock = zc::mv(unsafeBlock);
    return shape;
  }
  if (tree.contains(initializer) && !isScalarLiteral(tree.node(initializer).kind) &&
      tree.node(initializer).kind != ast::SyntaxKind::CallExpression &&
      tree.node(initializer).kind != ast::SyntaxKind::IdentExpr &&
      tree.node(initializer).kind != ast::SyntaxKind::StructLiteralExpr &&
      tree.node(initializer).kind != ast::SyntaxKind::ArrayLiteral &&
      !(returnsReceiverCall && tree.node(initializer).kind == ast::SyntaxKind::MemberExpression &&
        static_cast<ast::MemberAccessKind>(
            tree.node(initializer).payload.words[ast::kMemberExpressionAccessWord]) ==
            ast::MemberAccessKind::Qualified)) {
    return zc::none;
  }
  // A length fold requires an initializer whose element count the body checker
  // folded: an array literal (fixed length) or a string literal (UTF-8 byte
  // length). A `x.length` access on any other initializer kind keeps the
  // local-field classification so the builder uses the member-fact path.
  // A length fold reads the element or byte count of the binding's
  // initializer. A `mut` binding may be written after its declaration, so the
  // initializer no longer determines the value the read observes; a runtime
  // length carrier is not part of this slice. Keep the member-read
  // classification so the definition drains as a capability gap. The
  // checker's fold predicates apply the same mutability rule.
  if (returnsLengthFold && static_cast<ast::BindingDeclarationKind>(
                               tree.node(letNode).payload.words[ast::kLetStmtKindWord]) ==
                               ast::BindingDeclarationKind::Mut) {
    returnsLengthFold = false;
    returnsLocalField = true;
  }
  if (returnsLengthFold && tree.contains(initializer) &&
      tree.node(initializer).kind != ast::SyntaxKind::ArrayLiteral &&
      tree.node(initializer).kind != ast::SyntaxKind::StringLiteralExpr) {
    returnsLengthFold = false;
    returnsLocalField = true;
  }
  // Split the sole-local direct-call carrier by initializer kind. A struct
  // literal initializer rides the by-value aggregate slice, a scalar literal
  // rides the scalar-local slice, and a call initializer that returns the
  // existential type rides the existential-call slice (the call already
  // produces the fat-pointer carrier, so no erasure is needed). An identifier
  // initializer names a local none of the call-argument carriers admit, so
  // the shape is unclaimed: the builder drains the owning definition with the
  // capability code rather than assembling an unsupported call record.
  if (returnsDirectAggregateCall && tree.contains(initializer)) {
    if (isScalarLiteral(tree.node(initializer).kind)) {
      returnsDirectAggregateCall = false;
      returnsDirectScalarLocalCall = true;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::CallExpression) {
      returnsDirectAggregateCall = false;
      returnsDirectExistentialCall = true;
    } else if (tree.node(initializer).kind != ast::SyntaxKind::StructLiteralExpr) {
      return zc::none;
    }
  }
  if (returnsPrimitiveBinary) {
    // Settle the local-reference anchor and the admitted leaf set now that the
    // binding pattern is known. Every identifier operand must name the declared
    // local: the MIR and LIR rails lower only literal and declared-local
    // leaves, so a parameter operand (`return a + x;`) stays unclaimed here and
    // drains as the per-definition capability code rather than reaching a
    // whole-module lowering rejection. At least one operand must name the local.
    bool foundLocal = false;
    for (const ast::NodeId operand : {returnedBinaryLeft, returnedBinaryRight}) {
      if (tree.node(operand).kind != ast::SyntaxKind::IdentExpr) continue;
      if (!matchesLocalReference(tree, pattern, operand)) { return zc::none; }
      localReference = operand;
      foundLocal = true;
    }
    if (!foundLocal) { return zc::none; }
    // A parameterized function is excluded even when its operands are pure
    // literal/local leaves: the MIR rail's parameterized single-block lowering
    // has no binary-return arm, so admitting one would move the rejection from
    // the per-definition capability drain (ZOM4099) to a whole-module lowering
    // rejection. Widening this set has to land together with that arm.
    const auto parameterListWord = function.kind == ast::SyntaxKind::MethodDecl
                                       ? ast::kMethodDeclParamsIdWord
                                       : ast::kFunctionDeclParamsIdWord;
    const ast::NodeId parameterListNode(function.payload.words[parameterListWord]);
    if (!tree.contains(parameterListNode) ||
        tree.node(parameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
      return zc::none;
    }
    const ast::NodeList functionParameters{
        tree.node(parameterListNode).payload.words[ast::kFunctionParameterListParamsFirstWord],
        tree.node(parameterListNode).payload.words[ast::kFunctionParameterListParamsSizeWord]};
    if (!tree.contains(functionParameters) || functionParameters.size != 0) { return zc::none; }
  }
  if (!tree.contains(localReference) ||
      tree.node(localReference).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  if (statements.size == 2) {
    FunctionReturnShape shape{};
    shape.body = body;
    shape.returnStatement = returnNode;
    shape.value = value;
    shape.localPattern = pattern;
    shape.localInitializer = initializer;
    shape.returnsLocal = true;
    shape.localReference = localReference;
    shape.returnsLocalIncrement = returnsLocalIncrement;
    shape.returnsLocalPostfixIncrement = returnsLocalPostfixIncrement;
    shape.returnsPrimitiveUnary = returnsPrimitiveUnary;
    shape.returnsPrimitiveBinary = returnsPrimitiveBinary;
    shape.primitiveBinaryLeft = returnedBinaryLeft;
    shape.primitiveBinaryRight = returnedBinaryRight;
    shape.returnsLocalField = returnsLocalField;
    shape.returnsLocalReborrow = reborrow != zc::none;
    shape.returnsReceiverCall = returnsReceiverCall;
    shape.returnsDirectAggregateCall = returnsDirectAggregateCall;
    shape.returnsDirectScalarLocalCall = returnsDirectScalarLocalCall;
    shape.returnsDirectExistentialCall = returnsDirectExistentialCall;
    shape.returnsLocalBorrow = localBorrow != zc::none;
    shape.returnsArrayIndexFold = returnsArrayIndexFold;
    shape.returnsLengthFold = returnsLengthFold;
    shape.unsafeBlock = zc::mv(unsafeBlock);
    return shape;
  }
  const auto bindingKind = static_cast<ast::BindingDeclarationKind>(
      tree.node(letNode).payload.words[ast::kLetStmtKindWord]);
  // RFC 0055 slice 2: an initializer-less immutable (let) binding with exactly
  // one prefix plain write (binding + write + return = three statements) is a
  // late initialization and rides the dedicated write arm. A larger prefix or
  // a binary/compound write is rejected downstream; any other immutable shape
  // stays fail-closed.
  const bool letLateInit = bindingKind == ast::BindingDeclarationKind::Let &&
                           !tree.contains(initializer) && statements.size == 3;
  if (bindingKind != ast::BindingDeclarationKind::Mut && !letLateInit) { return zc::none; }
  // A primitive-binary return over a prefix write (`mut s = 0; s = 1;
  // return s + 2;`) has no carrier in this arm: the binary-return layout
  // models one binding with no writes, and the sequential-local rail rejects
  // the same combination. Staying unclaimed drains the definition as the
  // per-definition capability code (ZOM4099) instead of building a HIR body
  // whose prefix write the downstream lowering cannot place.
  if (returnsPrimitiveBinary) { return zc::none; }
  for (size_t index = 1; index + 1 < statements.size; ++index) {
    auto writeStatement = statementItem(tree, tree.list(statements)[index]);
    if (writeStatement == zc::none) return zc::none;
    ZC_IF_SOME(statement, writeStatement) {
      if (tree.node(statement).kind != ast::SyntaxKind::ExpressionStatement) return zc::none;
      const ast::NodeId assignment(
          tree.node(statement).payload.words[ast::kExpressionStatementExpressionWord]);
      if (!tree.contains(assignment)) return zc::none;
      // A postfix increment/decrement (`x++` / `x--`) desugars to a binary
      // write (`x = x + 1` / `x = x - 1`). The operand must be an identifier
      // reference to the same mutable local as the return value; the binding
      // match is verified downstream by the builder.
      if (tree.node(assignment).kind == ast::SyntaxKind::PostfixExpression) {
        const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
            tree.node(assignment).payload.words[ast::kPostfixExpressionOpWord]);
        if (postfixOp != ast::PostfixOperatorKind::Increment &&
            postfixOp != ast::PostfixOperatorKind::Decrement) {
          return zc::none;
        }
        const ast::NodeId postfixOperand(
            tree.node(assignment).payload.words[ast::kPostfixExpressionOperandWord]);
        if (!tree.contains(postfixOperand) ||
            tree.node(postfixOperand).kind != ast::SyntaxKind::IdentExpr) {
          return zc::none;
        }
        continue;
      }
      // A prefix increment/decrement (`++x` / `--x`) desugars to a binary
      // write (`x = x + 1` / `x = x - 1`), the same as the postfix form.
      // The operand must be an identifier reference to the same mutable
      // local as the return value; the binding match is verified downstream
      // by the builder.
      if (tree.node(assignment).kind == ast::SyntaxKind::UnaryExpression) {
        const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
            tree.node(assignment).payload.words[ast::kUnaryExpressionOpWord]);
        if (unaryOp != ast::UnaryOperatorKind::PreIncrement &&
            unaryOp != ast::UnaryOperatorKind::PreDecrement) {
          return zc::none;
        }
        const ast::NodeId unaryOperand(
            tree.node(assignment).payload.words[ast::kUnaryExpressionOperandWord]);
        if (!tree.contains(unaryOperand) ||
            tree.node(unaryOperand).kind != ast::SyntaxKind::IdentExpr) {
          return zc::none;
        }
        continue;
      }
      if (tree.node(assignment).kind != ast::SyntaxKind::AssignmentExpr) return zc::none;
      const auto writeOp = static_cast<ast::AssignmentOperatorKind>(
          tree.node(assignment).payload.words[ast::kAssignmentExprOpWord]);
      // A compound assignment (`x += 1`) desugars to a binary write
      // (`x = x + 1`); the target and value structural checks below are the
      // same as a plain write.
      const bool compoundWrite = isCompoundAssignment(writeOp);
      if (writeOp != ast::AssignmentOperatorKind::Assign && !compoundWrite) { return zc::none; }
      const ast::NodeId target(tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
      const ast::NodeId writeValue(
          tree.node(assignment).payload.words[ast::kAssignmentExprRhsWord]);
      if (!tree.contains(target) || !tree.contains(writeValue)) return zc::none;
      // A scalar-local write value is a scalar literal, an identifier reference
      // (a parameter, resolved downstream), or a primitive binary operation; a
      // field write value stays literal-only in this slice. A compound
      // assignment's RHS is the binary's second operand, not a nested binary,
      // so binary values stay plain-assignment-only.
      const bool identValue = tree.node(writeValue).kind == ast::SyntaxKind::IdentExpr;
      const bool binaryValue =
          !compoundWrite && tree.node(writeValue).kind == ast::SyntaxKind::BinaryExpr;
      if (!isScalarLiteral(tree.node(writeValue).kind) && !identValue && !binaryValue) {
        return zc::none;
      }
      if (tree.node(target).kind == ast::SyntaxKind::IdentExpr) {
        // A write whose value is the target local itself (`x = x`) copies a
        // place into itself. The write arm copies a parameter or a distinct
        // earlier local; a self-referential value has no admitted lowering and
        // would reach an ir-phase incident, so leave it unclaimed to drain at
        // the capability boundary.
        if (identValue && matchesLocalReference(tree, pattern, writeValue)) { return zc::none; }
        continue;
      }
      if (identValue || binaryValue) return zc::none;
      // A constant-index array element write (`a[0] = <literal>`) is admitted
      // when the return value folds from the same array: the write is dead
      // (the read folds to a constant) and elides at the HIR level. The base
      // must name an owner local; the index must be an integer literal. The
      // binding match is verified downstream by the builder.
      if (returnsArrayIndexFold && tree.node(target).kind == ast::SyntaxKind::IndexExpression) {
        const ast::NodeId elemBase(
            tree.node(target).payload.words[ast::kIndexExpressionObjectWord]);
        const ast::NodeId elemIndex(
            tree.node(target).payload.words[ast::kIndexExpressionIndexWord]);
        if (!tree.contains(elemBase) || tree.node(elemBase).kind != ast::SyntaxKind::IdentExpr ||
            !tree.contains(elemIndex) || tree.node(elemIndex).kind != ast::SyntaxKind::IntLiteral) {
          return zc::none;
        }
        continue;
      }
      if (!returnsLocalField || tree.node(target).kind != ast::SyntaxKind::MemberExpression) {
        return zc::none;
      }
      const ast::NodeId object(tree.node(target).payload.words[ast::kMemberExpressionObjectWord]);
      if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
        return zc::none;
      }
    }
  }
  zc::Maybe<ast::NodeId> localInitializer;
  if (tree.contains(initializer)) { localInitializer = initializer; }
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = returnNode;
  shape.value = value;
  shape.localPattern = pattern;
  shape.localInitializer = zc::mv(localInitializer);
  shape.localWrites = ast::NodeList{statements.first + 1, statements.size - 2};
  shape.returnsLocal = true;
  shape.localReference = localReference;
  shape.returnsLocalIncrement = returnsLocalIncrement;
  shape.returnsLocalPostfixIncrement = returnsLocalPostfixIncrement;
  shape.returnsPrimitiveUnary = returnsPrimitiveUnary;
  shape.returnsPrimitiveBinary = returnsPrimitiveBinary;
  shape.primitiveBinaryLeft = returnedBinaryLeft;
  shape.primitiveBinaryRight = returnedBinaryRight;
  shape.returnsLocalField = returnsLocalField;
  shape.returnsLocalReborrow = reborrow != zc::none;
  shape.returnsReceiverCall = returnsReceiverCall;
  shape.returnsDirectAggregateCall = returnsDirectAggregateCall;
  shape.returnsDirectScalarLocalCall = returnsDirectScalarLocalCall;
  shape.returnsDirectExistentialCall = returnsDirectExistentialCall;
  shape.returnsLocalBorrow = localBorrow != zc::none;
  shape.returnsArrayIndexFold = returnsArrayIndexFold;
  shape.returnsLengthFold = returnsLengthFold;
  shape.unsafeBlock = zc::mv(unsafeBlock);
  return shape;
}

}  // namespace detail
}  // namespace zomlang::compiler::hir
