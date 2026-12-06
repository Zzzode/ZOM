// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/hir-shape.h"

namespace zomlang::compiler::hir::detail {

struct ReturnShapeInput final {
  const ast::Tree& tree;
  ast::NodeId body;
  ast::NodeList statements;
  ast::NodeId returnNode;
  ast::NodeId value;
};

// A recognized statement family may reject a body within that family.
// Only an absent claim lets the dispatcher consider the next family.
struct ClaimedReturnShape final {
  zc::Maybe<FunctionReturnShape> shape;
};

bool isRelationalBinaryOperator(ast::BinaryOperatorKind syntax);
bool isArithmeticBinaryOperator(ast::BinaryOperatorKind syntax);
bool isPrimitiveBinaryOperator(ast::BinaryOperatorKind syntax);

zc::Maybe<FunctionReturnShape> destructorReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                     const ast::NodeList& statements);
zc::Maybe<FunctionReturnShape> methodReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                 const ast::NodeList& statements,
                                                 const ast::Node& function);

zc::Maybe<FunctionReturnShape> conditionalReturnShape(
    const ast::Tree& tree, ast::NodeId body, ast::NodeId statement,
    zc::Maybe<ast::NodeId> elseOverride = zc::none);
zc::Maybe<ClaimedReturnShape> conditionalBodyReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                         const ast::NodeList& statements);
zc::Maybe<FunctionReturnShape> conditionalWriteReturnShape(const ReturnShapeInput& input,
                                                           ast::NodeId middleStmt);

zc::Maybe<FunctionReturnShape> forLoopReturnShape(const ReturnShapeInput& input,
                                                  ast::NodeId forStmt);
zc::Maybe<FunctionReturnShape> accumulatorLoopReturnShape(const ReturnShapeInput& input);
zc::Maybe<FunctionReturnShape> writingLoopReturnShape(const ReturnShapeInput& input,
                                                      ast::NodeId middleStmt);

zc::Maybe<FunctionReturnShape> closureCallReturnShape(const ReturnShapeInput& input);

zc::Maybe<FunctionReturnShape> discardedReceiverCallReturnShape(const ReturnShapeInput& input,
                                                                ast::NodeId middleStmt);
zc::Maybe<FunctionReturnShape> dynFieldReturnShape(const ReturnShapeInput& input,
                                                   zc::Maybe<ast::NodeId> unsafeBlock);

zc::Maybe<FunctionReturnShape> arrayElementReturnShape(const ReturnShapeInput& input);
zc::Maybe<FunctionReturnShape> rawPointerWriteReturnShape(const ReturnShapeInput& input);
zc::Maybe<FunctionReturnShape> singleStatementReturnShape(const ReturnShapeInput& input,
                                                          zc::Maybe<ast::NodeId> unsafeBlock);
zc::Maybe<FunctionReturnShape> singleLocalReturnShape(const ReturnShapeInput& input,
                                                      const ast::Node& function,
                                                      zc::Maybe<ast::NodeId> unsafeBlock);

zc::Maybe<ClaimedReturnShape> sequentialBodyReturnShape(
    const ReturnShapeInput& input, zc::Maybe<ast::NodeId> unsafeBlock,
    zc::Maybe<ast::NodeId> sequentialUnsafeBlock, bool bodyUnwrappedFromNestedBlock);

}  // namespace zomlang::compiler::hir::detail
