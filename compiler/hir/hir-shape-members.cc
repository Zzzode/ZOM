// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape-internal.h"

namespace zomlang::compiler::hir::detail {

namespace {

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

}  // namespace

// Destructor body shapes: `deinit() { }` (zero statements),
// `deinit() { let x: T = <scalar-literal>; ... }` (one or more scalar-let
// statements), or `deinit() { this.<field> = <scalar-literal>; }` (one
// field-write statement). The callable result is Unit; there is no return
// statement or return value. The checker's canonical destructor shape
// (signature-facts.cc) expects no receiver and no ordinary parameters, so
// the body is the only carrier.
zc::Maybe<FunctionReturnShape> destructorReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                     const ast::NodeList& statements) {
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

// An inherent method is admitted only for a single flat return statement,
// with parameter arities matching the lowered shapes exactly so the
// capability drain keeps every other body on ZOM4099:
// `return <literal>;` (receiver optional, no ordinary parameters),
// `return <ordinary-parameter>;` or `return <ordinary-parameter> OP
// <ordinary-parameter|literal>;` (receiver plus exactly one parameter), or
// `return this.<field>;` (receiver, no ordinary parameters). Every other body
// shape (locals, calls, loops, unsafe blocks, field-operand binaries, extra
// parameters) returns none until its lowering exists.
zc::Maybe<FunctionReturnShape> methodReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                 const ast::NodeList& statements,
                                                 const ast::Node& function) {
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
    const ast::NodeId writeTarget(tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId writeValue(tree.node(assignment).payload.words[ast::kAssignmentExprRhsWord]);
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
    if (!tree.contains(returnObject) || tree.node(returnObject).kind != ast::SyntaxKind::ThisExpr) {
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
    if ((!leftIdent && !leftLiteral) || (!rightIdent && !rightLiteral)) { return zc::none; }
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
      if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::MemberExpression) {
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
    const ast::NodeId directCallee(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList directTypeArguments{
        tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
        tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList directArguments{
        tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
        tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
    if (tree.contains(directCallee) && tree.node(directCallee).kind == ast::SyntaxKind::IdentExpr &&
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

zc::Maybe<FunctionReturnShape> discardedReceiverCallReturnShape(const ReturnShapeInput& input,
                                                                ast::NodeId middleStmt) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // Discarded receiver-call statement shape:
  // `<let|mut> id = T { .. }; id.set(<literal args>); return id.get();`. The
  // middle statement is a discarded owner-local receiver call and the
  // trailing return is a second receiver call on the same owner local.
  // Only scalar-literal arguments and empty type-argument lists are
  // admitted; mutability is a checker decision. A non-matching middle
  // statement falls through to the later shape arms unchanged.
  bool matchesDiscardedShape = tree.node(middleStmt).kind == ast::SyntaxKind::ExpressionStatement;
  ast::NodeId middleCall;
  ast::NodeId middleCallee;
  ast::NodeList middleTypeArguments{0, 0};
  ast::NodeList middleArguments{0, 0};
  ast::NodeId middleReceiver;
  if (matchesDiscardedShape) {
    middleCall =
        ast::NodeId(tree.node(middleStmt).payload.words[ast::kExpressionStatementExpressionWord]);
    matchesDiscardedShape =
        tree.contains(middleCall) && tree.node(middleCall).kind == ast::SyntaxKind::CallExpression;
  }
  if (matchesDiscardedShape) {
    middleCallee = ast::NodeId(tree.node(middleCall).payload.words[ast::kCallExpressionCalleeWord]);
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
    trailingCallee = ast::NodeId(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
    trailingTypeArguments = {tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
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
    bool letMatches = tree.node(letNode).kind == ast::SyntaxKind::LetStmt &&
                      tree.contains(letDeclarations) &&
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
      pattern =
          ast::NodeId(tree.node(letDeclarator).payload.words[ast::kVariableDeclaratorPatternWord]);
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
  return zc::none;
}

zc::Maybe<FunctionReturnShape> dynFieldReturnShape(const ReturnShapeInput& input,
                                                   zc::Maybe<ast::NodeId> unsafeBlock) {
  const auto& [tree, body, statements, returnNode, value] = input;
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
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
