// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape-internal.h"

namespace zomlang::compiler::hir::detail {

namespace {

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

zc::Maybe<FunctionReturnShape> arrayElementReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  if (tree.node(value).kind == ast::SyntaxKind::IndexExpression && statements.size >= 2) {
    const auto& access = tree.node(value);
    const ast::NodeId base(access.payload.words[ast::kIndexExpressionObjectWord]);
    const ast::NodeId index(access.payload.words[ast::kIndexExpressionIndexWord]);
    ZC_IF_SOME(declarator, localDeclarator(tree, tree.list(statements)[0])) {
      const auto& binding = tree.node(declarator);
      const ast::NodeId pattern(binding.payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(binding.payload.words[ast::kVariableDeclaratorInitWord]);
      if (tree.contains(initializer) &&
          tree.node(initializer).kind == ast::SyntaxKind::ArrayLiteral && tree.contains(index) &&
          tree.node(index).kind == ast::SyntaxKind::IntLiteral &&
          matchesLocalReference(tree, pattern, base)) {
        FunctionReturnShape shape{};
        shape.body = body;
        shape.returnStatement = returnNode;
        shape.value = value;
        shape.localPattern = pattern;
        shape.localInitializer = initializer;
        shape.localWrites = ast::NodeList{statements.first + 1, statements.size - 2};
        shape.returnsArrayElement = true;
        return shape;
      }
    }
  }
  return zc::none;
}

zc::Maybe<FunctionReturnShape> rawPointerWriteReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // Raw-pointer write-read shape: a leading
  // `unsafe { *ptr = <literal>; };` expression statement followed by
  // `return unsafe { *ptr };` where `ptr` is a `*mut T` parameter. Both
  // unsafe blocks are unwrapped to reach the AssignmentExpr and the Deref
  // unary respectively.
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
                    const ast::NodeId target(assignNode.payload.words[ast::kAssignmentExprLhsWord]);
                    const ast::NodeId writeValue(
                        assignNode.payload.words[ast::kAssignmentExprRhsWord]);
                    if (tree.contains(target) &&
                        tree.node(target).kind == ast::SyntaxKind::UnaryExpression &&
                        static_cast<ast::UnaryOperatorKind>(
                            tree.node(target).payload.words[ast::kUnaryExpressionOpWord]) ==
                            ast::UnaryOperatorKind::Deref &&
                        tree.contains(writeValue) && isScalarLiteral(tree.node(writeValue).kind)) {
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
                                        .payload.words[ast::kExpressionStatementExpressionWord]);
                                if (tree.contains(retExpr) &&
                                    tree.node(retExpr).kind == ast::SyntaxKind::UnaryExpression &&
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
                                      tree.node(writeOperand).kind == ast::SyntaxKind::IdentExpr &&
                                      tree.contains(retOperand) &&
                                      tree.node(retOperand).kind == ast::SyntaxKind::IdentExpr) {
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
  return zc::none;
}

zc::Maybe<FunctionReturnShape> singleStatementReturnShape(const ReturnShapeInput& input,
                                                          zc::Maybe<ast::NodeId> unsafeBlock) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // A return may concatenate two checked string literals.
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
        shape.returnsLiteralStringConcat = true;
        shape.unsafeBlock = zc::mv(unsafeBlock);
        return shape;
      }
    }
  }
  // A checked integer conversion consumes the float literal's canonical bits.
  if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::CastExpression) {
    const ast::NodeId castExpr(tree.node(value).payload.words[ast::kCastExpressionExprWord]);
    if (tree.contains(castExpr) && tree.node(castExpr).kind == ast::SyntaxKind::FloatLiteralExpr) {
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.returnsLiteralFloatCast = true;
      shape.unsafeBlock = zc::mv(unsafeBlock);
      return shape;
    }
  }
  // A single `return <BinaryExpr>` returns the operation result directly. The
  // BinaryExpr is one of the six relational comparisons (result bool) or one of
  // the twelve arithmetic/bitwise operators (result operand type) over two
  // operands, each an IdentExpr parameter reference or a scalar literal.
  // Which operators are supported is a checker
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
    if ((!leftIdent && !leftLiteral) || (!rightIdent && !rightLiteral)) { return zc::none; }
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
    const bool isPrimitiveUnary =
        unaryOp == ast::UnaryOperatorKind::Plus || unaryOp == ast::UnaryOperatorKind::Minus ||
        unaryOp == ast::UnaryOperatorKind::LogicalNot || unaryOp == ast::UnaryOperatorKind::BitNot;
    if (isPrimitiveUnary) {
      const ast::NodeId operand(tree.node(value).payload.words[ast::kUnaryExpressionOperandWord]);
      if (tree.contains(operand)) {
        const bool operandIdent = tree.node(operand).kind == ast::SyntaxKind::IdentExpr;
        const bool operandLiteral = isScalarLiteral(tree.node(operand).kind);
        if (operandIdent || operandLiteral) {
          FunctionReturnShape shape{};
          shape.body = body;
          shape.returnStatement = returnNode;
          shape.value = value;
          shape.returnsUnary = true;
          shape.unaryOperand = operand;
          shape.unaryOperandIsLiteral = operandLiteral;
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
  if (tree.contains(value) && tree.node(value).kind == ast::SyntaxKind::MemberExpression &&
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
      const ast::NodeId operand(tree.node(value).payload.words[ast::kPostfixExpressionOperandWord]);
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
      const ast::NodeId operand(tree.node(value).payload.words[ast::kPostfixExpressionOperandWord]);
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

zc::Maybe<FunctionReturnShape> singleLocalReturnShape(const ReturnShapeInput& input,
                                                      const ast::Node& function,
                                                      zc::Maybe<ast::NodeId> unsafeBlock) {
  const auto& [tree, body, statements, returnNode, value] = input;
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
  bool returnsStaticLength = false;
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
    // Record a `length` access on an owner local. The builder uses the verified
    // array extent or the immutable string initializer's checked byte length.
    const auto lengthAccessKind = static_cast<ast::MemberAccessKind>(
        tree.node(value).payload.words[ast::kMemberExpressionAccessWord]);
    if (lengthAccessKind == ast::MemberAccessKind::Dot) {
      const auto lengthPropertyName = tree.ident(
          ast::IdentId(tree.node(value).payload.words[ast::kMemberExpressionPropertyWord]));
      if (lengthPropertyName == "length"_zc) {
        returnsStaticLength = true;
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
             isArithmeticBinaryOperator(static_cast<ast::BinaryOperatorKind>(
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
    // This static length carrier requires a binding initializer. An ordinary
    // field access uses the member-fact path.
    if (returnsStaticLength) {
      returnsStaticLength = false;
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
  // This static length carrier accepts an immutable binding with a fixed-array
  // or string literal initializer. Other bindings use the member-fact path.
  if (returnsStaticLength && static_cast<ast::BindingDeclarationKind>(
                                 tree.node(letNode).payload.words[ast::kLetStmtKindWord]) ==
                                 ast::BindingDeclarationKind::Mut) {
    returnsStaticLength = false;
    returnsLocalField = true;
  }
  if (returnsStaticLength && tree.contains(initializer) &&
      tree.node(initializer).kind != ast::SyntaxKind::ArrayLiteral &&
      tree.node(initializer).kind != ast::SyntaxKind::StringLiteralExpr) {
    returnsStaticLength = false;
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
    shape.returnsStaticLength = returnsStaticLength;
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
  shape.returnsStaticLength = returnsStaticLength;
  shape.unsafeBlock = zc::mv(unsafeBlock);
  return shape;
}

}  // namespace zomlang::compiler::hir::detail
