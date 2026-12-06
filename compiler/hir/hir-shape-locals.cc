// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape-internal.h"

namespace zomlang::compiler::hir::detail {

namespace {

// Read a value scope's leading bindings and trailing expression in source
// order for checked-fact lookup. The HIR materializer retains them as the
// scope expression's children.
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

// Classify statements inside lexical scopes in execution order while retaining
// the scope anchors that own those statements. The block is admitted when it
// does not end in a bare value
// expression: a trailing value would have to be dropped, and the body slice has
// no drop for it. A nested statement-position scope is expanded recursively; a
// nested value-position scope is admitted by the binding chain that already
// handles one. Anything else stays unclaimed, so a statement-position scope
// never degrades into a plain block.
zc::Maybe<zc::Vector<ast::NodeId>> expandedStatementList(const ast::Tree& tree,
                                                         const ast::NodeList& statements,
                                                         size_t depth,
                                                         zc::Vector<ast::NodeId>& scopes) {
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
    scopes.add(expression);
    auto inner = expandedStatementList(tree, scopeStatements, depth + 1, scopes);
    if (inner == zc::none) return zc::none;
    ZC_IF_SOME(values, inner) {
      for (const auto value : values) { expanded.add(value); }
    }
  }
  return expanded;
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

// A concatenation of two checked string literals lowers to canonical bytes.
bool isLiteralStringConcatenation(const ast::Tree& tree, ast::NodeId initializer) {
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

}  // namespace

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
  // Resolve local bindings in execution order before building nested HIR.
  SequentialLocalShape shape{};
  auto expanded = expandedStatementList(tree, statements, 0, shape.statementScopes);
  if (expanded == zc::none) return zc::none;
  zc::Vector<ast::NodeId> statements_;
  ZC_IF_SOME(values, expanded) { statements_ = zc::mv(values); }
  if (statements_.size() < 2) return zc::none;
  const size_t bindingCount = statements_.size() - 1;
  shape.body = body;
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
      if ((shape.localWrites.size() != 0 && shape.statementScopes.empty()) ||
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
    // Resolve the scope's body binding facts before classifying the value
    // supplied by its trailing expression.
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
    ast::NodeId lengthSourcePattern;
    ast::NodeId lengthSourceInitializer;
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
    } else if (isLiteralStringConcatenation(tree, initializer)) {
      kind = SequentialInitializerKind::LiteralStringConcat;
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
        if (!tree.contains(unaryOperandNode)) return zc::none;
        const auto operandKind = tree.node(unaryOperandNode).kind;
        SequentialBinaryOperand classified{};
        classified.node = unaryOperandNode;
        if (isScalarLiteral(operandKind)) {
          classified.kind = SequentialBinaryOperandKind::Literal;
        } else if (operandKind == ast::SyntaxKind::IdentExpr) {
          classified.kind = SequentialBinaryOperandKind::ParameterReference;
          for (size_t earlier = 0; earlier < earlierCount; ++earlier) {
            if (matchesLocalReference(tree, shape.bindings[earlier].pattern, unaryOperandNode)) {
              classified.kind = SequentialBinaryOperandKind::LocalReference;
              classified.referencedLocal = earlier;
              break;
            }
          }
        } else {
          return zc::none;
        }
        auto operation = checker::OperatorKind::fromUnary(unaryOp);
        if (operation == zc::none ||
            !ZC_ASSERT_NONNULL(operation).variant().is<checker::PrimitiveOperation>()) {
          return zc::none;
        }
        kind = SequentialInitializerKind::PrimitiveUnary;
        unaryOperation = ZC_ASSERT_NONNULL(operation).variant().get<checker::PrimitiveOperation>();
        unaryOperand = zc::mv(classified);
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
      // The binding carrier accepts integer casts. A return-position cast of a
      // float literal has a separate closed-value carrier.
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
      // Retain the binding and literal anchors for the immutable length check.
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
            lengthSourcePattern = shape.bindings[earlier].pattern;
            lengthSourceInitializer = shape.bindings[earlier].initializer;
            break;
          }
        }
      }
      if (!folded) return zc::none;
      kind = SequentialInitializerKind::StaticStringLength;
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
    shape.bindings.add(SequentialLocalBinding{declarator,
                                              pattern,
                                              initializer,
                                              kind,
                                              referencedLocal,
                                              zc::mv(leftOperand),
                                              zc::mv(rightOperand),
                                              zc::mv(unaryOperation),
                                              zc::mv(unaryOperand),
                                              castInnerNode,
                                              castInnerIsLocal,
                                              castReferencedLocal,
                                              ternaryCondNode,
                                              ternaryThenNode,
                                              ternaryElseNode,
                                              ternaryConditionIsLocal,
                                              ternaryConditionIsLiteral,
                                              matchHasDefaultArm,
                                              lengthSourcePattern,
                                              lengthSourceInitializer});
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
    // This return carrier requires a binding or parameter operand to anchor
    // the operand type.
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
  // Seed dead string literals whose only use is a verified static length.
  // Their byte lengths are available without reading runtime storage.
  for (size_t i = 0; i < count; ++i) {
    if (removed[i] || !dead[i]) continue;
    if (shape.bindings[i].initializerKind != SequentialInitializerKind::Literal) continue;
    if (!tree.contains(shape.bindings[i].initializer) ||
        tree.node(shape.bindings[i].initializer).kind != ast::SyntaxKind::StringLiteralExpr) {
      continue;
    }
    for (size_t later = i + 1; later < count; ++later) {
      if (shape.bindings[later].initializerKind != SequentialInitializerKind::StaticStringLength) {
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
  for (const auto scope : shape.statementScopes) filtered.statementScopes.add(scope);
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

zc::Maybe<ClaimedReturnShape> sequentialBodyReturnShape(
    const ReturnShapeInput& input, zc::Maybe<ast::NodeId> unsafeBlock,
    zc::Maybe<ast::NodeId> sequentialUnsafeBlock, bool bodyUnwrappedFromNestedBlock) {
  const auto& [tree, body, statements, returnNode, value] = input;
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
      statementScopeExpanded = !shape.statementScopes.empty();
      if (!shape.localWrites.empty() &&
          tree.node(shape.returnValue).kind == ast::SyntaxKind::BinaryExpr) {
        const auto& writtenBinary = tree.node(shape.returnValue);
        const ast::NodeId writtenBinaryLeft(writtenBinary.payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId writtenBinaryRight(writtenBinary.payload.words[ast::kBinaryExprRhsWord]);
        writtenFlatBinaryReturn =
            tree.node(writtenBinaryLeft).kind != ast::SyntaxKind::BinaryExpr &&
            tree.node(writtenBinaryRight).kind != ast::SyntaxKind::BinaryExpr;
      }
      const auto benignInitializerKind = [](SequentialInitializerKind kind) {
        return kind == SequentialInitializerKind::Literal ||
               kind == SequentialInitializerKind::LocalReference ||
               kind == SequentialInitializerKind::ParameterReference ||
               kind == SequentialInitializerKind::LiteralBooleanNot;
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
          shape.bindings.size() == 1 && benignInitializerKind(shape.bindings[0].initializerKind) &&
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
                   SequentialInitializerKind::LiteralStringConcat ||
               shape.bindings[0].initializerKind == SequentialInitializerKind::LiteralBooleanNot ||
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
      shape.unsafeBlock = recursiveUnsafeSafe ? zc::mv(sequentialUnsafeBlock) : zc::mv(unsafeBlock);
      return ClaimedReturnShape{zc::mv(shape)};
    }
    if (statementScopeExpanded) {
      // An expanded body that did not route here stays unclaimed: no
      // classifier below can read a statement-position scope.
      return ClaimedReturnShape{};
    }
  }
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
