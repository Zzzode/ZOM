// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/checker/admission/surface-admission.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/checker/operator-kind.h"

namespace zomlang::compiler::ownership {
namespace {

bool occursAfter(const SurfaceFailure& left, const SurfaceFailure& right) noexcept {
  if (left.primarySpan.byteStart() != right.primarySpan.byteStart()) {
    return left.primarySpan.byteStart() > right.primarySpan.byteStart();
  }
  if (left.primarySpan.byteEnd() != right.primarySpan.byteEnd()) {
    return left.primarySpan.byteEnd() > right.primarySpan.byteEnd();
  }
  if (left.traversalOrdinal != right.traversalOrdinal) {
    return left.traversalOrdinal > right.traversalOrdinal;
  }
  return static_cast<uint8_t>(left.kind) > static_cast<uint8_t>(right.kind);
}

void insertFailure(zc::Vector<SurfaceFailure>& failures, SurfaceFailure&& failure) {
  failures.add(zc::mv(failure));
  for (size_t index = failures.size() - 1;
       index != 0 && occursAfter(failures[index - 1], failures[index]); --index) {
    auto prior = zc::mv(failures[index - 1]);
    failures[index - 1] = zc::mv(failures[index]);
    failures[index] = zc::mv(prior);
  }
}

bool isScalarLiteral(ast::SyntaxKind kind) noexcept {
  switch (kind) {
    case ast::SyntaxKind::NullLiteral:
    case ast::SyntaxKind::BoolLiteral:
    case ast::SyntaxKind::IntLiteral:
    case ast::SyntaxKind::FloatLiteralExpr:
    case ast::SyntaxKind::BigIntLiteral:
    case ast::SyntaxKind::StringLiteralExpr:
    case ast::SyntaxKind::UnitLiteral:
    case ast::SyntaxKind::CharacterLiteralExpr:
    case ast::SyntaxKind::NoSubstitutionTemplateLiteralExpr:
      return true;
    default:
      return false;
  }
}

zc::Maybe<ast::NodeId> statementItem(const ast::Tree& tree, ast::NodeId statement);

bool isArrayIndexTarget(const ast::Tree& tree, ast::NodeId target) {
  const auto& index = tree.node(target);
  if (index.kind != ast::SyntaxKind::IndexExpression) return false;
  const ast::NodeId base(index.payload.words[ast::kIndexExpressionObjectWord]);
  const ast::NodeId subscript(index.payload.words[ast::kIndexExpressionIndexWord]);
  return tree.contains(base) && tree.node(base).kind == ast::SyntaxKind::IdentExpr &&
         tree.contains(subscript);
}

bool isAdmittedWriteTarget(const ast::Tree& tree, ast::NodeId target) {
  if (!tree.contains(target)) return false;
  const auto& syntax = tree.node(target);
  if (syntax.kind == ast::SyntaxKind::IdentExpr || isArrayIndexTarget(tree, target)) return true;
  if (syntax.kind != ast::SyntaxKind::MemberExpression) return false;
  const ast::NodeId object(syntax.payload.words[ast::kMemberExpressionObjectWord]);
  return tree.contains(object) && (tree.node(object).kind == ast::SyntaxKind::IdentExpr ||
                                   tree.node(object).kind == ast::SyntaxKind::ThisExpr);
}

// RFC 0060 R2: the only spawn surface admitted into lowering is a
// zero-modifier, no-priority call form (`spawn f(a)`). Block, detached,
// blocking, and priority-qualified spawns stay on the existing concurrency
// rejection. This is a purely structural gate; entry identity, argument type,
// and the intrinsic role are validated (and still fail-closed) in the body
// checker and HIR stages.
bool isAdmittedCallFormSpawn(const ast::Tree& tree, const ast::Node& spawn) {
  const uint32_t modFlags = spawn.payload.words[ast::kSpawnExpressionModFlagsWord];
  const uint32_t priority = spawn.payload.words[ast::kSpawnExpressionPriorityWord];
  if (modFlags != 0 || priority != 0) { return false; }
  const ast::NodeId body(spawn.payload.words[ast::kSpawnExpressionBodyWord]);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::ExpressionStatement) {
    return false;
  }
  const ast::NodeId inner(tree.node(body).payload.words[ast::kExpressionStatementExpressionWord]);
  if (!tree.contains(inner) || tree.node(inner).kind != ast::SyntaxKind::CallExpression) {
    return false;
  }
  // The admitted spawn form passes exactly one i64 argument; a zero- or
  // multi-argument call stays on the concurrency rejection like every other
  // unadmitted spawn surface.
  const ast::NodeList innerArgs{tree.node(inner).payload.words[ast::kCallExpressionArgsFirstWord],
                                tree.node(inner).payload.words[ast::kCallExpressionArgsSizeWord]};
  return tree.contains(innerArgs) && tree.list(innerArgs).size() == 1;
}

bool isBarePlaceOperation(const ast::Node& expression) {
  return expression.kind == ast::SyntaxKind::UnaryExpression &&
         checker::isPlaceUnary(static_cast<ast::UnaryOperatorKind>(
             expression.payload.words[ast::kUnaryExpressionOpWord]));
}

bool hasBarePlaceOperation(const ast::Tree& tree, ast::NodeId expression) {
  const auto& syntax = tree.node(expression);
  if (isBarePlaceOperation(syntax)) return true;
  if (syntax.kind == ast::SyntaxKind::UnsafeBlockExpr) return false;
  bool found = false;
  ast::visitChildNodeIds(tree, syntax, [&](ast::NodeId child) {
    if (!found) found = hasBarePlaceOperation(tree, child);
  });
  return found;
}

bool hasBlockAncestor(const ast::Tree& tree, ast::NodeId node) {
  for (auto parent = tree.parentOf(node); tree.contains(parent); parent = tree.parentOf(parent)) {
    if (tree.node(parent).kind == ast::SyntaxKind::BlockStmt) return true;
  }
  return false;
}

bool insideCallableBody(const ast::Tree& tree, ast::NodeId node) {
  for (auto parent = tree.parentOf(node); tree.contains(parent); parent = tree.parentOf(parent)) {
    switch (tree.node(parent).kind) {
      case ast::SyntaxKind::FunctionDecl:
      case ast::SyntaxKind::MethodDecl:
        return !hasBlockAncestor(tree, parent);
      case ast::SyntaxKind::FunctionExpression:
      case ast::SyntaxKind::LambdaExpression:
        return false;
      default:
        break;
    }
  }
  return false;
}

bool isAdmittedDiscardedCall(const checker::CheckerBoundModuleView& boundModule,
                             ast::NodeId callId) {
  const auto& tree = boundModule.tree();
  const auto& call = tree.node(callId);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || call.payload.words[ast::kCallExpressionTypeArgsSizeWord] != 0) {
    return false;
  }
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(arguments)) return false;
  for (const auto argument : tree.list(arguments)) {
    if (hasBarePlaceOperation(tree, argument)) return false;
  }
  const auto& syntax = tree.node(callee);
  if (syntax.kind == ast::SyntaxKind::MemberExpression) {
    const ast::NodeId receiver(syntax.payload.words[ast::kMemberExpressionObjectWord]);
    return static_cast<ast::MemberAccessKind>(
               syntax.payload.words[ast::kMemberExpressionAccessWord]) ==
               ast::MemberAccessKind::Dot &&
           tree.contains(receiver) &&
           (tree.node(receiver).kind == ast::SyntaxKind::IdentExpr ||
            tree.node(receiver).kind == ast::SyntaxKind::ThisExpr);
  }
  if (syntax.kind != ast::SyntaxKind::IdentExpr || !insideCallableBody(tree, callId)) return false;
  for (const auto& resolution : boundModule.bindings().nodeBindings()) {
    if (resolution.node != callee || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::DefinitionBindingTarget>()) continue;
    const auto definition = target.get<binder::DefinitionBindingTarget>().definition;
    for (const auto& candidate : boundModule.definitions().definitions()) {
      if (candidate.definition != definition) continue;
      const auto& declaration = tree.node(candidate.node);
      return declaration.kind == ast::SyntaxKind::FunctionDecl &&
             !hasBlockAncestor(tree, candidate.node) &&
             !tree.contains(
                 ast::NodeId(declaration.payload.words[ast::kFunctionDeclTypeParamsIdWord]));
    }
  }
  return false;
}

bool isAdmittedExpressionStatement(const checker::CheckerBoundModuleView& boundModule,
                                   ast::NodeId statement) {
  const auto& tree = boundModule.tree();
  const ast::NodeId expression(
      tree.node(statement).payload.words[ast::kExpressionStatementExpressionWord]);
  if (!tree.contains(expression)) return false;
  if (tree.node(expression).kind == ast::SyntaxKind::ScopeExpression ||
      tree.node(expression).kind == ast::SyntaxKind::SpawnExpression) {
    return true;
  }
  if (tree.node(expression).kind == ast::SyntaxKind::CallExpression) {
    const auto parent = tree.parentOf(statement);
    // Spawn expressions own the syntax of their contained call statement.
    return !(tree.contains(parent) && tree.node(parent).kind == ast::SyntaxKind::SpawnExpression) &&
           isAdmittedDiscardedCall(boundModule, expression);
  }
  if (tree.node(expression).kind == ast::SyntaxKind::PostfixExpression) {
    const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
        tree.node(expression).payload.words[ast::kPostfixExpressionOpWord]);
    if (postfixOp != ast::PostfixOperatorKind::Increment &&
        postfixOp != ast::PostfixOperatorKind::Decrement) {
      return false;
    }
    const ast::NodeId operand(
        tree.node(expression).payload.words[ast::kPostfixExpressionOperandWord]);
    return isAdmittedWriteTarget(tree, operand);
  }
  if (tree.node(expression).kind == ast::SyntaxKind::UnaryExpression) {
    const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
        tree.node(expression).payload.words[ast::kUnaryExpressionOpWord]);
    if (unaryOp != ast::UnaryOperatorKind::PreIncrement &&
        unaryOp != ast::UnaryOperatorKind::PreDecrement) {
      return false;
    }
    const ast::NodeId operand(
        tree.node(expression).payload.words[ast::kUnaryExpressionOperandWord]);
    return isAdmittedWriteTarget(tree, operand);
  }
  if (tree.node(expression).kind != ast::SyntaxKind::AssignmentExpr) {
    // An unsafe block expression statement (`unsafe { *ptr = <literal>; }`) is
    // admitted when its sole inner statement is a raw-pointer write: an
    // assignment whose target is a Deref unary over an identifier and whose
    // value is a scalar literal. Pointer mutability and pointee type matching
    // are checker decisions, kept out of surface admission.
    if (tree.node(expression).kind != ast::SyntaxKind::UnsafeBlockExpr) return false;
    const ast::NodeId unsafeBody(
        tree.node(expression).payload.words[ast::kUnsafeBlockExprBodyWord]);
    if (!tree.contains(unsafeBody) || tree.node(unsafeBody).kind != ast::SyntaxKind::BlockStmt) {
      return false;
    }
    const ast::NodeList unsafeStatements{
        tree.node(unsafeBody).payload.words[ast::kBlockStmtStmtsFirstWord],
        tree.node(unsafeBody).payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(unsafeStatements) || unsafeStatements.size != 1) return false;
    auto innerItem = statementItem(tree, tree.list(unsafeStatements)[0]);
    if (innerItem == zc::none) return false;
    ast::NodeId innerStatement;
    ZC_IF_SOME(item, innerItem) { innerStatement = item; }
    if (!tree.contains(innerStatement) ||
        tree.node(innerStatement).kind != ast::SyntaxKind::ExpressionStatement) {
      return false;
    }
    const ast::NodeId innerExpr(
        tree.node(innerStatement).payload.words[ast::kExpressionStatementExpressionWord]);
    if (!tree.contains(innerExpr) || tree.node(innerExpr).kind != ast::SyntaxKind::AssignmentExpr) {
      return false;
    }
    const auto innerOp = static_cast<ast::AssignmentOperatorKind>(
        tree.node(innerExpr).payload.words[ast::kAssignmentExprOpWord]);
    if (innerOp != ast::AssignmentOperatorKind::Assign) return false;
    const ast::NodeId innerTarget(tree.node(innerExpr).payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId innerValue(tree.node(innerExpr).payload.words[ast::kAssignmentExprRhsWord]);
    if (!tree.contains(innerTarget) || !tree.contains(innerValue)) return false;
    if (tree.node(innerTarget).kind != ast::SyntaxKind::UnaryExpression) return false;
    const auto derefOp = static_cast<ast::UnaryOperatorKind>(
        tree.node(innerTarget).payload.words[ast::kUnaryExpressionOpWord]);
    if (derefOp != ast::UnaryOperatorKind::Deref) return false;
    const ast::NodeId derefOperand(
        tree.node(innerTarget).payload.words[ast::kUnaryExpressionOperandWord]);
    return tree.contains(derefOperand) &&
           tree.node(derefOperand).kind == ast::SyntaxKind::IdentExpr &&
           isScalarLiteral(tree.node(innerValue).kind);
  }
  const auto& assignment = tree.node(expression);
  const auto assignmentOp = static_cast<ast::AssignmentOperatorKind>(
      assignment.payload.words[ast::kAssignmentExprOpWord]);
  // A compound assignment (`x += 1`) desugars to a binary write (`x = x + 1`);
  // the target and value structural checks below are the same as a plain write.
  if (assignmentOp != ast::AssignmentOperatorKind::Assign &&
      checker::primitiveCompoundOperation(assignmentOp) == zc::none) {
    return false;
  }
  const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(assignment.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || !tree.contains(value)) return false;
  if (assignmentOp != ast::AssignmentOperatorKind::Assign &&
      tree.node(value).kind == ast::SyntaxKind::StructLiteralExpr) {
    return false;
  }
  return isAdmittedWriteTarget(tree, target) && !hasBarePlaceOperation(tree, value);
}

zc::Maybe<ast::NodeId> statementItem(const ast::Tree& tree, ast::NodeId statement) {
  if (!tree.contains(statement)) return zc::none;
  if (tree.node(statement).kind != ast::SyntaxKind::StatementListItem) return statement;
  const ast::NodeId item(tree.node(statement).payload.words[ast::kStatementListItemItemWord]);
  if (!tree.contains(item)) return zc::none;
  return item;
}

bool isAdmittedPrimitiveBinary(const ast::Tree& tree, ast::NodeId value) {
  if (!tree.contains(value) || tree.node(value).kind != ast::SyntaxKind::BinaryExpr) return false;
  const ast::NodeId left(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return false;
  auto isLeaf = [&](ast::NodeId operand) {
    return tree.node(operand).kind == ast::SyntaxKind::IdentExpr ||
           isScalarLiteral(tree.node(operand).kind);
  };
  // A nested operand is a one-level binary whose own operands are leaves, with at
  // least one identifier leaf.
  auto isNested = [&](ast::NodeId operand) {
    if (tree.node(operand).kind != ast::SyntaxKind::BinaryExpr) return false;
    const ast::NodeId innerLeft(tree.node(operand).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId innerRight(tree.node(operand).payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(innerLeft) || !tree.contains(innerRight)) return false;
    const bool innerLeftIdent = tree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr;
    const bool innerRightIdent = tree.node(innerRight).kind == ast::SyntaxKind::IdentExpr;
    return isLeaf(innerLeft) && isLeaf(innerRight) && (innerLeftIdent || innerRightIdent);
  };
  const bool leftNested = isNested(left);
  const bool rightNested = isNested(right);
  // At most one operand may be nested in this slice.
  if (leftNested && rightNested) return false;
  const bool leftIdent = tree.node(left).kind == ast::SyntaxKind::IdentExpr;
  const bool rightIdent = tree.node(right).kind == ast::SyntaxKind::IdentExpr;
  const bool leftOk = leftIdent || isScalarLiteral(tree.node(left).kind) || leftNested;
  const bool rightOk = rightIdent || isScalarLiteral(tree.node(right).kind) || rightNested;
  const bool result = leftOk && rightOk && (leftIdent || rightIdent || leftNested || rightNested);
  return result;
}

bool isAdmittedForInBodyWrite(const ast::Tree& tree, ast::NodeId statement) {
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
  if (!tree.contains(target) || !tree.contains(value)) return false;
  const auto valueKind = tree.node(value).kind;
  const bool scalarValue = isScalarLiteral(valueKind) || valueKind == ast::SyntaxKind::IdentExpr;
  if (tree.node(target).kind != ast::SyntaxKind::IdentExpr) return false;
  return scalarValue ||
         (valueKind == ast::SyntaxKind::BinaryExpr && isAdmittedPrimitiveBinary(tree, value));
}

bool isStructuredLoop(ast::SyntaxKind kind) {
  return kind == ast::SyntaxKind::WhileStmt || kind == ast::SyntaxKind::DoWhileStatement ||
         kind == ast::SyntaxKind::ForStmt;
}

bool isUnitType(const ast::Tree& tree, ast::NodeId type) {
  if (!tree.contains(type)) return true;
  constexpr uint32_t unitTypeCode = 14;  // PredefinedTypeExpr schema.
  const auto& syntax = tree.node(type);
  return syntax.kind == ast::SyntaxKind::PredefinedTypeExpr &&
         syntax.payload.words[ast::kPredefinedTypeExprKindWord] == unitTypeCode;
}

ast::NodeId enclosingCallable(const ast::Tree& tree, ast::NodeId node) {
  for (auto parent = tree.parentOf(node); tree.contains(parent); parent = tree.parentOf(parent)) {
    switch (tree.node(parent).kind) {
      case ast::SyntaxKind::FunctionDecl:
      case ast::SyntaxKind::MethodDecl:
        return parent;
      case ast::SyntaxKind::FunctionExpression:
      case ast::SyntaxKind::LambdaExpression:
      case ast::SyntaxKind::DestructorDecl:
      case ast::SyntaxKind::ConstructorDecl:
        return {};
      default:
        break;
    }
  }
  return {};
}

ast::NodeId callableResult(const ast::Node& callable) {
  const auto word = callable.kind == ast::SyntaxKind::MethodDecl ? ast::kMethodDeclRetTyWord
                                                                 : ast::kFunctionDeclRetTyWord;
  return ast::NodeId(callable.payload.words[word]);
}

bool isCallableBodyReturn(const ast::Tree& tree, ast::NodeId node) {
  const auto callable = enclosingCallable(tree, node);
  if (!tree.contains(callable) || hasBlockAncestor(tree, callable)) return false;

  for (auto parent = tree.parentOf(node); parent != callable; parent = tree.parentOf(parent)) {
    if (tree.node(parent).kind == ast::SyntaxKind::MatchStmt) return false;
  }
  for (auto parent = tree.parentOf(callable); tree.contains(parent);
       parent = tree.parentOf(parent)) {
    if (tree.node(parent).kind == ast::SyntaxKind::ClassDecl) return false;
  }
  const auto& declaration = tree.node(callable);
  const auto result = callableResult(declaration);
  if (!isUnitType(tree, result) && tree.node(result).kind != ast::SyntaxKind::NamedTypeExpr) {
    return false;
  }
  const bool method = declaration.kind == ast::SyntaxKind::MethodDecl;
  const auto genericsWord =
      method ? ast::kMethodDeclTypeParamsIdWord : ast::kFunctionDeclTypeParamsIdWord;
  const auto parametersWord =
      method ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord;
  if (tree.contains(ast::NodeId(declaration.payload.words[genericsWord]))) return false;
  const ast::NodeId params(declaration.payload.words[parametersWord]);
  if (!tree.contains(params)) return true;
  const auto& list = tree.node(params);
  const ast::NodeList parameters{list.payload.words[ast::kFunctionParameterListParamsFirstWord],
                                 list.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  if (!tree.contains(parameters)) return false;
  for (const auto parameter : tree.list(parameters)) {
    const auto& param = tree.node(parameter);
    if (param.kind != ast::SyntaxKind::FunctionParameterDecl) continue;
    const ast::NodeId type(param.payload.words[ast::kFunctionParameterDeclTyWord]);
    if (tree.contains(type) && (tree.node(type).kind == ast::SyntaxKind::ReferenceTypeExpr ||
                                tree.node(type).kind == ast::SyntaxKind::UnionTypeExpr)) {
      return false;
    }
  }
  return true;
}

bool isInitializedImmutableTarget(const checker::CheckerBoundModuleView& boundModule,
                                  ast::NodeId target) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::IdentExpr) return false;
  for (const auto& resolution : boundModule.bindings().nodeBindings()) {
    if (resolution.node != target || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& binding =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (binding.is<binder::CallableParameterBindingTarget>()) return true;
    if (!binding.is<binder::OwnerLocalBindingTarget>()) continue;
    const auto local = binding.get<binder::OwnerLocalBindingTarget>().binding;
    for (const auto& entry : boundModule.definitions().ownerLocalBindings()) {
      if (entry.binding != local || !entry.site.value().is<binder::PatternBindingSite>()) continue;
      const auto introducer = entry.site.value().get<binder::PatternBindingSite>().introducer;
      if (!tree.contains(introducer) ||
          tree.node(introducer).kind != ast::SyntaxKind::VariableDeclarator ||
          !tree.contains(
              ast::NodeId(tree.node(introducer).payload.words[ast::kVariableDeclaratorInitWord]))) {
        return false;
      }
      for (auto parent = tree.parentOf(introducer); tree.contains(parent);
           parent = tree.parentOf(parent)) {
        const auto& declaration = tree.node(parent);
        if (declaration.kind != ast::SyntaxKind::LetStmt) continue;
        const auto owner = tree.parentOf(parent);
        if (tree.contains(owner) && tree.node(owner).kind == ast::SyntaxKind::ForStmt &&
            ast::NodeId(tree.node(owner).payload.words[ast::kForStmtInitWord]) == parent) {
          return false;
        }
        return static_cast<ast::BindingDeclarationKind>(
                   declaration.payload.words[ast::kLetStmtKindWord]) !=
               ast::BindingDeclarationKind::Mut;
      }
      return false;
    }
  }
  return false;
}

bool isAdmittedLoopStatement(const checker::CheckerBoundModuleView& boundModule, ast::NodeId loop) {
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(loop);
  const bool forLoop = syntax.kind == ast::SyntaxKind::ForStmt;
  const auto& words = syntax.payload.words;
  const auto bodyWord = forLoop ? ast::kForStmtBodyWord
                        : syntax.kind == ast::SyntaxKind::DoWhileStatement
                            ? ast::kDoWhileStatementBodyWord
                            : ast::kWhileStmtBodyWord;
  const ast::NodeId body(words[bodyWord]);
  if (!tree.contains(body)) return false;
  if (forLoop) {
    const ast::NodeId init(words[ast::kForStmtInitWord]);
    if (tree.contains(init) && tree.node(init).kind != ast::SyntaxKind::LetStmt &&
        (tree.node(init).kind != ast::SyntaxKind::ExpressionStatement ||
         !isAdmittedExpressionStatement(boundModule, init))) {
      return false;
    }
  }
  const auto owner = enclosingCallable(tree, loop);
  const bool returnsUnit =
      tree.contains(owner) && isUnitType(tree, callableResult(tree.node(owner)));
  const ast::NodeId update = forLoop ? ast::NodeId(words[ast::kForStmtUpdateWord]) : ast::NodeId{};
  const bool updateEffect =
      tree.contains(update) && tree.node(update).kind != ast::SyntaxKind::AssignmentExpr;
  const bool checkWriteTargets = updateEffect || tree.node(body).kind != ast::SyntaxKind::BlockStmt;
  const auto unsupported = [&](ast::NodeId node, auto&& self) -> bool {
    const auto& item = tree.node(node);
    if (item.kind == ast::SyntaxKind::UnsafeBlockExpr) return false;
    if (isBarePlaceOperation(item)) return true;
    if (returnsUnit && item.kind == ast::SyntaxKind::ReturnStmt) {
      const ast::NodeId value(item.payload.words[ast::kReturnStmtValueWord]);
      if (tree.contains(value) && isScalarLiteral(tree.node(value).kind) &&
          tree.node(value).kind != ast::SyntaxKind::UnitLiteral) {
        return true;
      }
    }
    if (checkWriteTargets && item.kind == ast::SyntaxKind::AssignmentExpr &&
        isInitializedImmutableTarget(
            boundModule, ast::NodeId(item.payload.words[ast::kAssignmentExprLhsWord]))) {
      return true;
    }
    bool found = false;
    ast::visitChildNodeIds(tree, item, [&](ast::NodeId child) {
      if (!found) found = self(child, self);
    });
    return found;
  };
  return !unsupported(body, unsupported);
}

bool isStructuredLoopJump(const checker::CheckerBoundModuleView& boundModule, ast::NodeId node) {
  const auto& tree = boundModule.tree();
  for (const auto& transfer : boundModule.bindings().controlTransfers()) {
    if (transfer.node != node) continue;
    if (transfer.target.is<binder::LoopControlTarget>()) {
      for (auto parent = tree.parentOf(node); tree.contains(parent);
           parent = tree.parentOf(parent)) {
        const auto kind = tree.node(parent).kind;
        if (isStructuredLoop(kind)) return true;
        if (kind == ast::SyntaxKind::ForInStatement) return false;
      }
    } else if (transfer.target.is<binder::ExplicitLabelControlTarget>()) {
      const auto& target = transfer.target.get<binder::ExplicitLabelControlTarget>().label;
      for (const auto& label : boundModule.bindings().labels()) {
        if (label.identity == target) {
          return label.target.value().is<binder::LoopLabelTarget>() &&
                 tree.contains(label.statement) &&
                 isStructuredLoop(tree.node(label.statement).kind);
        }
      }
    }
    return false;
  }
  return false;
}

/// \brief Structurally admits one `for (let id in [lit, ...]) { ... }` loop.
///
/// The binding is an identifier pattern, the collection is an array literal
/// with one or more scalar literal elements, and the body is a block with one
/// or more admitted loop-body writes. The loop variable is immutable and is
/// substituted per element at HIR construction time (compile-time unrolling).
bool isAdmittedForInStatement(const ast::Tree& tree, ast::NodeId forInStmt) {
  if (!tree.contains(forInStmt) || tree.node(forInStmt).kind != ast::SyntaxKind::ForInStatement) {
    return false;
  }
  const auto& loop = tree.node(forInStmt);
  const ast::NodeId binding(loop.payload.words[ast::kForInStatementBindingWord]);
  const ast::NodeId collection(loop.payload.words[ast::kForInStatementExpressionWord]);
  const ast::NodeId body(loop.payload.words[ast::kForInStatementBodyWord]);
  // Binding: identifier pattern.
  if (!tree.contains(binding) || tree.node(binding).kind != ast::SyntaxKind::IdentifierPattern) {
    return false;
  }
  // Collection: array literal with one or more scalar literal elements.
  if (!tree.contains(collection) || tree.node(collection).kind != ast::SyntaxKind::ArrayLiteral) {
    return false;
  }
  const auto& arrayLit = tree.node(collection);
  const ast::NodeList elements{arrayLit.payload.words[ast::kArrayLiteralElemsFirstWord],
                               arrayLit.payload.words[ast::kArrayLiteralElemsSizeWord]};
  if (!tree.contains(elements) || elements.size == 0) return false;
  for (const auto& element : tree.list(elements)) {
    if (!tree.contains(element) || !isScalarLiteral(tree.node(element).kind)) return false;
  }
  // Body: a block with one or more admitted loop-body writes.
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return false;
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size == 0) return false;
  for (const auto& stmt : tree.list(statements)) {
    if (!isAdmittedForInBodyWrite(tree, stmt)) return false;
  }
  return true;
}

// (wildcard) arm is not admitted because the default covers the remaining
// domain unconditionally.
bool isAdmittedMatchGuard(const ast::Tree& tree, ast::NodeId guard) {
  if (!tree.contains(guard) || tree.node(guard).kind != ast::SyntaxKind::BinaryExpr) {
    return false;
  }
  const ast::NodeId left(tree.node(guard).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(guard).payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return false;
  const bool leftIdent = tree.node(left).kind == ast::SyntaxKind::IdentExpr;
  const bool rightIdent = tree.node(right).kind == ast::SyntaxKind::IdentExpr;
  if (leftIdent == rightIdent) return false;
  const ast::NodeId literalOperand = leftIdent ? right : left;
  return isScalarLiteral(tree.node(literalOperand).kind);
}

// Structurally admits a match statement: `match (b) { when true => return
// <lit>; when false => return <lit>; }` (block-bodied arms are also admitted)
// or `match (x) { when <int> => return <lit>; default => return <lit>; }` or
// `match (c) { when Color::Red => return <lit>; ... }` with N (>= 2) enum arms.
// The scrutinee is a bare identifier (a bool, integer, or enum parameter
// reference); each arm pattern is a bool literal (one true, one false, no
// duplicates, or a single literal arm whose uncovered counterpart the checker
// rejects with ZOM4022), an integer literal (N, paired with a default arm), an
// enum unit-variant pattern (N >= 2, no default needed on the closed domain),
// or a `default` (wildcard) arm; the literal arm may carry a guard that is a
// single identifier-vs-scalar-literal binary; each arm body tails a
// scalar-literal return. The HIR builder lowers the bool shape to the same
// conditional path as a bare-parameter `if` and the integer shape to the
// equality conditional path, so the admitted surface is exactly the
// conditional surface.
bool isAdmittedMatchStatement(const ast::Tree& tree, ast::NodeId node) {
  const auto& matchNode = tree.node(node);
  if (matchNode.kind != ast::SyntaxKind::MatchStmt) return false;
  const ast::NodeId scrutinee(matchNode.payload.words[ast::kMatchStmtScrutineeWord]);
  if (!tree.contains(scrutinee) || tree.node(scrutinee).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                           matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
  if (!tree.contains(arms) || arms.size < 1) return false;
  bool sawTrue = false;
  bool sawFalse = false;
  size_t intLiteralCount = 0;
  bool sawDefault = false;
  bool sawGuard = false;
  bool sawEnumPattern = false;
  bool sawDestructurePattern = false;
  bool sawArmBindings = false;
  for (size_t index = 0; index < arms.size; ++index) {
    const ast::NodeId armId = tree.list(arms)[index];
    if (!tree.contains(armId)) return false;
    const auto& arm = tree.node(armId);
    if (arm.kind != ast::SyntaxKind::MatchArmStmt) return false;
    const ast::NodeId guard(arm.payload.words[ast::kMatchArmStmtGuardWord]);
    const bool hasGuard = tree.contains(guard);
    const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
    if (!tree.contains(pattern)) return false;
    const bool isDefault = tree.node(pattern).kind == ast::SyntaxKind::WildcardPattern;
    if (hasGuard) {
      if (isDefault || sawGuard) return false;
      if (!isAdmittedMatchGuard(tree, guard)) return false;
      sawGuard = true;
    }
    if (tree.node(pattern).kind == ast::SyntaxKind::LiteralPattern) {
      const ast::NodeId literal(tree.node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
      if (!tree.contains(literal)) return false;
      if (tree.node(literal).kind == ast::SyntaxKind::BoolLiteral) {
        if (intLiteralCount > 0) return false;
        const bool value = tree.node(literal).payload.words[ast::kBoolLiteralValueWord] != 0;
        if (value) {
          if (sawTrue) return false;
          sawTrue = true;
        } else {
          if (sawFalse) return false;
          sawFalse = true;
        }
      } else if (tree.node(literal).kind == ast::SyntaxKind::IntLiteral) {
        // The integer domain is open, so N literal arms paired with a single
        // default arm are admitted; literal arms without a default stay
        // fail-closed.
        if (sawTrue || sawFalse || sawEnumPattern) return false;
        ++intLiteralCount;
      } else {
        return false;
      }
    } else if (tree.node(pattern).kind == ast::SyntaxKind::WildcardPattern) {
      if (sawDefault) return false;
      sawDefault = true;
    } else if (tree.node(pattern).kind == ast::SyntaxKind::EnumPattern) {
      // An enum variant pattern. Unit-variant patterns (e.g., `Color::Red`)
      // are admitted when the scrutinee is an enum type. Tuple-variant
      // patterns (e.g., `Result::Ok(v)`) are admitted when the payload is a
      // single IdentifierPattern; the variant resolution and type matching
      // are checker decisions. Mixing unit and tuple variants is rejected.
      const uint32_t argsSize = tree.node(pattern).payload.words[ast::kEnumPatternArgsSizeWord];
      if (argsSize != 0) {
        if (sawEnumPattern && !sawDestructurePattern) return false;
        if (argsSize != 1) return false;
        const ast::NodeList args{tree.node(pattern).payload.words[ast::kEnumPatternArgsFirstWord],
                                 argsSize};
        if (!tree.contains(args) || args.size != 1) return false;
        const ast::NodeId binding = tree.list(args)[0];
        if (!tree.contains(binding) ||
            tree.node(binding).kind != ast::SyntaxKind::IdentifierPattern) {
          return false;
        }
        sawDestructurePattern = true;
      } else {
        if (sawDestructurePattern) return false;
      }
      if (intLiteralCount > 0 || sawTrue || sawFalse || sawDefault) return false;
      sawEnumPattern = true;
    } else {
      return false;
    }
    const ast::NodeId body(arm.payload.words[ast::kMatchArmStmtBodyWord]);
    if (!tree.contains(body)) return false;
    // A multi-statement arm is admitted when every statement before its tail
    // return is a `let id: T = <scalar literal | identifier>;` binding. The
    // HIR carrier hoists those bindings ahead of the synthesized conditional,
    // so the admitted surface is exactly the leading-local binding surface.
    ast::NodeId returnStmt;
    if (tree.node(body).kind == ast::SyntaxKind::ReturnStmt) {
      returnStmt = body;
    } else if (tree.node(body).kind == ast::SyntaxKind::BlockStmt) {
      const ast::NodeList stmts{tree.node(body).payload.words[ast::kBlockStmtStmtsFirstWord],
                                tree.node(body).payload.words[ast::kBlockStmtStmtsSizeWord]};
      if (!tree.contains(stmts) || stmts.size == 0) return false;
      if (stmts.size > 1) {
        // A hoisted multi-statement arm is admitted only for the two-arm bool
        // match with no guard: the carrier folds the scrutinee and both arms
        // into one conditional, so a guard or an open-domain pattern cannot be
        // combined with hoisted bindings.
        if (sawGuard || intLiteralCount > 0 || sawEnumPattern || sawDestructurePattern ||
            arms.size != 2) {
          return false;
        }
        sawArmBindings = true;
      }
      for (size_t stmtIndex = 0; stmtIndex + 1 < stmts.size; ++stmtIndex) {
        auto item = statementItem(tree, tree.list(stmts)[stmtIndex]);
        if (item == zc::none) return false;
        ast::NodeId bindingStatement;
        ZC_IF_SOME(itemValue, item) { bindingStatement = itemValue; }
        if (tree.node(bindingStatement).kind != ast::SyntaxKind::LetStmt) return false;
        const ast::NodeId declarations(
            tree.node(bindingStatement).payload.words[ast::kLetStmtDeclarationsWord]);
        if (!tree.contains(declarations) ||
            tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
          return false;
        }
        const auto& declarationList = tree.node(declarations);
        const ast::NodeList declarators{
            declarationList.payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
            declarationList.payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
        if (!tree.contains(declarators) || declarators.size != 1) return false;
        const ast::NodeId declarator(tree.list(declarators)[0]);
        if (!tree.contains(declarator) ||
            tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
          return false;
        }
        const ast::NodeId init(
            tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
        if (!tree.contains(init)) return false;
        if (!isScalarLiteral(tree.node(init).kind) &&
            tree.node(init).kind != ast::SyntaxKind::IdentExpr) {
          return false;
        }
      }
      auto item = statementItem(tree, tree.list(stmts)[stmts.size - 1]);
      if (item == zc::none) return false;
      ZC_IF_SOME(itemValue, item) { returnStmt = itemValue; }
      if (tree.node(returnStmt).kind != ast::SyntaxKind::ReturnStmt) return false;
    } else {
      return false;
    }
    const ast::NodeId returnValue(tree.node(returnStmt).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(returnValue)) { return false; }
    // Destructure arms return the pattern binding directly (an IdentExpr);
    // unit-variant and literal arms return scalar literals.
    if (sawDestructurePattern) {
      if (tree.node(returnValue).kind != ast::SyntaxKind::IdentExpr) { return false; }
    } else if (!isScalarLiteral(tree.node(returnValue).kind) &&
               !(sawArmBindings && (tree.node(returnValue).kind == ast::SyntaxKind::IdentExpr ||
                                    tree.node(returnValue).kind == ast::SyntaxKind::BinaryExpr))) {
      return false;
    }
  }
  // Bool: one literal arm (the checker rejects the uncovered arm with
  // ZOM4022), two literal arms (true + false), or one literal arm plus one
  // default arm. Integer: N literal arms plus one default arm. Enum: N (>= 2)
  // unit-variant pattern arms on the same enum type; the closed domain needs
  // no default arm.
  if (intLiteralCount > 0) { return sawDefault && arms.size == intLiteralCount + 1; }
  if (sawEnumPattern) return arms.size >= 2;
  if (arms.size == 1) return !sawDefault && (sawTrue != sawFalse);
  if (arms.size != 2) return false;
  return sawDefault ? (sawTrue != sawFalse) : (sawTrue && sawFalse);
}

}  // namespace

struct SurfaceSourceRejected::Impl final {
  explicit Impl(zc::Vector<SurfaceFailure>&& failures) noexcept : failureValues(zc::mv(failures)) {}

  zc::Vector<SurfaceFailure> failureValues;
};

SurfaceSourceRejected::SurfaceSourceRejected(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
SurfaceSourceRejected::~SurfaceSourceRejected() noexcept(false) = default;
SurfaceSourceRejected::SurfaceSourceRejected(SurfaceSourceRejected&&) noexcept = default;
SurfaceSourceRejected& SurfaceSourceRejected::operator=(SurfaceSourceRejected&&) noexcept = default;
zc::ArrayPtr<const SurfaceFailure> SurfaceSourceRejected::failures() const noexcept {
  return impl->failureValues.asPtr();
}

struct AdmittedBoundModule::Impl final {
  explicit Impl(checker::CheckerBoundModuleView&& boundModule) noexcept
      : boundModuleValue(zc::mv(boundModule)) {}

  checker::CheckerBoundModuleView boundModuleValue;
};

AdmittedBoundModule::AdmittedBoundModule(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
AdmittedBoundModule::~AdmittedBoundModule() noexcept(false) = default;
AdmittedBoundModule::AdmittedBoundModule(AdmittedBoundModule&&) noexcept = default;
AdmittedBoundModule& AdmittedBoundModule::operator=(AdmittedBoundModule&&) noexcept = default;
const checker::CheckerBoundModuleView& AdmittedBoundModule::boundModule() const noexcept {
  return impl->boundModuleValue;
}
AdmittedBoundModule AdmittedBoundModule::retain() const {
  return AdmittedBoundModule(zc::heap<Impl>(impl->boundModuleValue.retain()));
}
AdmittedBoundModule::operator const checker::CheckerBoundModuleView&() const noexcept {
  return boundModule();
}
identity::SemanticContextBrand AdmittedBoundModule::semanticContext() const noexcept {
  return boundModule().semanticContext();
}
identity::CompilationUnitId AdmittedBoundModule::compilationUnit() const noexcept {
  return boundModule().compilationUnit();
}
identity::CrateId AdmittedBoundModule::crate() const noexcept { return boundModule().crate(); }
identity::ModuleId AdmittedBoundModule::module() const noexcept { return boundModule().module(); }
identity::SourceFileId AdmittedBoundModule::sourceFile() const noexcept {
  return boundModule().sourceFile();
}
const identity::ContextFingerprint& AdmittedBoundModule::semanticFingerprint() const noexcept {
  return boundModule().semanticFingerprint();
}
const ast::Tree& AdmittedBoundModule::tree() const noexcept { return boundModule().tree(); }
const binder::CanonicalParsedModule& AdmittedBoundModule::parsedModule() const noexcept {
  return boundModule().parsedModule();
}
const binder::ImmutableDefinitionInventory& AdmittedBoundModule::definitions() const noexcept {
  return boundModule().definitions();
}
zc::ArrayPtr<const binder::MaterializedDependencyExportSurface>
AdmittedBoundModule::dependencySurfaces() const noexcept {
  return boundModule().dependencySurfaces();
}
zc::Maybe<const binder::MaterializedDependencyExportSurface&> AdmittedBoundModule::preludeSurface()
    const noexcept {
  return boundModule().preludeSurface();
}
zc::ArrayPtr<const binder::ImportBindingFact> AdmittedBoundModule::resolvedImports()
    const noexcept {
  return boundModule().resolvedImports();
}
zc::ArrayPtr<const binder::ModuleAliasBindingFact> AdmittedBoundModule::resolvedModuleAliases()
    const noexcept {
  return boundModule().resolvedModuleAliases();
}
const binder::ImmutableBindingMetadata& AdmittedBoundModule::bindings() const noexcept {
  return boundModule().bindings();
}
const binder::VerifiedExportSurface& AdmittedBoundModule::bindingSurface() const noexcept {
  return boundModule().bindingSurface();
}

SurfaceAdmissionResult SurfaceAdmissionBuilder::admit(
    checker::CheckerBoundModuleView&& boundModule) {
  zc::Vector<SurfaceFailure> failures;
  zc::Vector<SurfaceFailure> functionVoidReturns;
  bool hasUnadmittedModuleExpression = false;
  uint32_t traversalOrdinal = 0;
  // Custom traversal that skips the interior of unsafe blocks: their tail
  // expression is admitted as the block's value, not as a standalone
  // expression statement.
  const auto& tree = boundModule.tree();
  auto walk = [&](ast::NodeId nodeId, auto&& self) -> void {
    const auto& syntax = tree.node(nodeId);
    ZC_IREQUIRE(traversalOrdinal != UINT32_MAX, "ownership surface traversal overflow");
    const uint32_t ordinal = traversalOrdinal++;
    SurfaceSyntaxKind kind;
    bool rejected = false;
    bool deferredVoidReturn = false;
    if (syntax.kind == ast::SyntaxKind::SpawnExpression) {
      kind = SurfaceSyntaxKind::Spawn;
      // Admit only the zero-modifier call form; every other spawn surface
      // (block/detached/blocking/priority) keeps the concurrency rejection.
      rejected = !isAdmittedCallFormSpawn(boundModule.tree(), syntax);
    } else if (syntax.kind == ast::SyntaxKind::SuspendStatement) {
      kind = SurfaceSyntaxKind::Suspend;
      rejected = true;
    } else if (syntax.kind == ast::SyntaxKind::MatchStmt &&
               !isAdmittedMatchStatement(boundModule.tree(), nodeId)) {
      kind = SurfaceSyntaxKind::Match;
      rejected = true;
    } else if ((syntax.kind == ast::SyntaxKind::ForInStatement &&
                !isAdmittedForInStatement(tree, nodeId)) ||
               (isStructuredLoop(syntax.kind) && !isAdmittedLoopStatement(boundModule, nodeId))) {
      kind = SurfaceSyntaxKind::Loop;
      rejected = true;
    } else if ((syntax.kind == ast::SyntaxKind::BreakStmt ||
                syntax.kind == ast::SyntaxKind::ContinueStatement) &&
               !isStructuredLoopJump(boundModule, nodeId)) {
      kind = SurfaceSyntaxKind::LoopControl;
      rejected = true;
    } else if (syntax.kind == ast::SyntaxKind::LabeledStatement) {
      auto target = nodeId;
      while (tree.contains(target) && tree.node(target).kind == ast::SyntaxKind::LabeledStatement) {
        target = ast::NodeId(tree.node(target).payload.words[ast::kLabeledStatementStatementWord]);
      }
      if (!tree.contains(target) || !isStructuredLoop(tree.node(target).kind)) {
        kind = SurfaceSyntaxKind::Label;
        rejected = true;
      }
    } else if (syntax.kind == ast::SyntaxKind::ReturnStmt &&
               !tree.contains(ast::NodeId(syntax.payload.words[ast::kReturnStmtValueWord]))) {
      kind = SurfaceSyntaxKind::VoidReturn;
      deferredVoidReturn = isCallableBodyReturn(tree, nodeId);
      rejected = !deferredVoidReturn;
    } else if (syntax.kind == ast::SyntaxKind::ExpressionStatement &&
               !isAdmittedExpressionStatement(boundModule, nodeId)) {
      kind = SurfaceSyntaxKind::ExpressionStatement;
      rejected = true;
      hasUnadmittedModuleExpression |= !hasBlockAncestor(tree, nodeId);
    }
    if (rejected || deferredVoidReturn) {
      auto span = boundModule.parsedModule().spanFor(syntax.range);
      ZC_IREQUIRE(span != zc::none, "ownership surface syntax must retain a source span");
      ZC_IF_SOME(value, span) {
        auto failure = SurfaceFailure{kind, value.clone(), ordinal};
        if (deferredVoidReturn) {
          functionVoidReturns.add(zc::mv(failure));
        } else {
          insertFailure(failures, zc::mv(failure));
        }
      }
    }
    // An admitted call-form spawn owns its inner call statement; skip the
    // subtree so the body ExpressionStatement is not separately rejected as an
    // unsupported free-function call. The body checker still validates the
    // full AST. Rejected spawns fall through and surface their inner nodes.
    if (syntax.kind == ast::SyntaxKind::SpawnExpression &&
        isAdmittedCallFormSpawn(boundModule.tree(), syntax)) {
      return;
    }
    if (syntax.kind == ast::SyntaxKind::UnsafeBlockExpr) return;
    // A `scope` expression is admitted as a unit: its body is a nested
    // statement scope, so the trailing expression is the block's value rather
    // than a standalone expression statement, and the inner statements are
    // checked by the checker and lowered by a later slice. Matches the unsafe
    // block skip above.
    if (syntax.kind == ast::SyntaxKind::ScopeExpression) return;
    ast::visitChildNodeIds(tree, syntax, [&](ast::NodeId child) { self(child, self); });
  };
  walk(tree.root(), walk);
  // Function-body admission applies to modules with an admitted initialization surface.
  if (hasUnadmittedModuleExpression) {
    for (auto& failure : functionVoidReturns) insertFailure(failures, zc::mv(failure));
  }
  if (failures.size() != 0) {
    return SurfaceSourceRejected(zc::heap<SurfaceSourceRejected::Impl>(zc::mv(failures)));
  }
  return AdmittedBoundModule(zc::heap<AdmittedBoundModule::Impl>(zc::mv(boundModule)));
}

}  // namespace zomlang::compiler::ownership
