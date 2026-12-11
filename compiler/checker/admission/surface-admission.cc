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
#include "compiler/ast/tuple-projection.h"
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

bool isAdmittedWriteTarget(const ast::Tree& tree, ast::NodeId target) {
  while (tree.contains(target)) {
    const auto& syntax = tree.node(target);
    switch (syntax.kind) {
      case ast::SyntaxKind::IdentExpr:
        return true;
      case ast::SyntaxKind::IndexExpression:
        if (!tree.contains(ast::NodeId(syntax.payload.words[ast::kIndexExpressionIndexWord]))) {
          return false;
        }
        target = ast::NodeId(syntax.payload.words[ast::kIndexExpressionObjectWord]);
        break;
      case ast::SyntaxKind::MemberExpression:
        target = ast::NodeId(syntax.payload.words[ast::kMemberExpressionObjectWord]);
        if (tree.contains(target) && tree.node(target).kind == ast::SyntaxKind::ThisExpr)
          return true;
        break;
      default:
        return false;
    }
  }
  return false;
}

bool isDereference(const ast::Tree& tree, ast::NodeId node) {
  return tree.contains(node) && tree.node(node).kind == ast::SyntaxKind::UnaryExpression &&
         static_cast<ast::UnaryOperatorKind>(
             tree.node(node).payload.words[ast::kUnaryExpressionOpWord]) ==
             ast::UnaryOperatorKind::Deref;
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

bool hasBlockAncestor(const ast::Tree& tree, ast::NodeId node) {
  for (auto parent = tree.parentOf(node); tree.contains(parent); parent = tree.parentOf(parent)) {
    if (tree.node(parent).kind == ast::SyntaxKind::BlockStmt) return true;
  }
  return false;
}

ast::NodeId callableResult(const ast::Node& callable) {
  switch (callable.kind) {
    case ast::SyntaxKind::MethodDecl:
      return ast::NodeId(callable.payload.words[ast::kMethodDeclRetTyWord]);
    case ast::SyntaxKind::FunctionExpression:
      return ast::NodeId(callable.payload.words[ast::kFunctionExpressionRetTyWord]);
    case ast::SyntaxKind::LambdaExpression:
      return ast::NodeId(callable.payload.words[ast::kLambdaExpressionRetTyWord]);
    default:
      return ast::NodeId(callable.payload.words[ast::kFunctionDeclRetTyWord]);
  }
}

bool insideCallableBody(const ast::Tree& tree, ast::NodeId node) {
  for (auto parent = tree.parentOf(node); tree.contains(parent); parent = tree.parentOf(parent)) {
    switch (tree.node(parent).kind) {
      case ast::SyntaxKind::FunctionDecl:
      case ast::SyntaxKind::MethodDecl:
        return !hasBlockAncestor(tree, parent);
      case ast::SyntaxKind::FunctionExpression:
      case ast::SyntaxKind::LambdaExpression:
        return tree.contains(callableResult(tree.node(parent)));
      default:
        break;
    }
  }
  return false;
}

bool isLocalPayloadConstructor(const checker::CheckerBoundModuleView& boundModule,
                               ast::NodeId receiver, ast::IdentId property) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(receiver) || tree.node(receiver).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  for (const auto& resolution : boundModule.bindings().nodeBindings()) {
    if (resolution.node != receiver || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::DefinitionBindingTarget>()) return false;
    const auto definition = target.get<binder::DefinitionBindingTarget>().definition;
    for (const auto& candidate : boundModule.definitions().definitions()) {
      if (candidate.definition != definition) continue;
      const auto& declaration = tree.node(candidate.node);
      if (declaration.kind != ast::SyntaxKind::EnumDeclaration) return false;
      const ast::NodeId variants(declaration.payload.words[ast::kEnumDeclarationVariantsIdWord]);
      if (!tree.contains(variants)) return false;
      const auto& list = tree.node(variants);
      const ast::NodeList entries{list.payload.words[ast::kEnumVariantListVariantsFirstWord],
                                  list.payload.words[ast::kEnumVariantListVariantsSizeWord]};
      for (const auto variant : tree.list(entries)) {
        const auto& syntax = tree.node(variant);
        if (syntax.kind == ast::SyntaxKind::TupleVariant &&
            ast::IdentId(syntax.payload.words[ast::kTupleVariantNameWord]) == property) {
          return true;
        }
      }
      return false;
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
  const auto& syntax = tree.node(callee);
  if (syntax.kind == ast::SyntaxKind::CallExpression || ast::tupleProjectionIndex(tree, callee) ||
      syntax.kind == ast::SyntaxKind::ConditionalExpr ||
      syntax.kind == ast::SyntaxKind::FunctionExpression ||
      syntax.kind == ast::SyntaxKind::LambdaExpression) {
    return insideCallableBody(tree, callId);
  }
  if (syntax.kind == ast::SyntaxKind::MemberExpression) {
    const ast::NodeId receiver(syntax.payload.words[ast::kMemberExpressionObjectWord]);
    const auto access =
        static_cast<ast::MemberAccessKind>(syntax.payload.words[ast::kMemberExpressionAccessWord]);
    if (access == ast::MemberAccessKind::Qualified) {
      return insideCallableBody(tree, callId) &&
             isLocalPayloadConstructor(
                 boundModule, receiver,
                 ast::IdentId(syntax.payload.words[ast::kMemberExpressionPropertyWord]));
    }
    return access == ast::MemberAccessKind::Dot && tree.contains(receiver) &&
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
    if (target.is<binder::OwnerLocalBindingTarget>() ||
        target.is<binder::CallableParameterBindingTarget>()) {
      return true;
    }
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
  const auto listItem = tree.parentOf(statement);
  const auto block = tree.parentOf(listItem);
  const auto scope = tree.parentOf(block);
  if (tree.contains(scope) && tree.node(scope).kind == ast::SyntaxKind::UnsafeBlockExpr &&
      tree.blockTailExpression(block) == expression) {
    return true;
  }
  if (tree.node(expression).kind == ast::SyntaxKind::ScopeExpression ||
      tree.node(expression).kind == ast::SyntaxKind::SpawnExpression) {
    return true;
  }
  if (tree.node(expression).kind == ast::SyntaxKind::UnsafeBlockExpr) {
    return hasBlockAncestor(tree, statement);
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
  if (tree.node(expression).kind != ast::SyntaxKind::AssignmentExpr) return false;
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
  if (isAdmittedWriteTarget(tree, target) || isDereference(tree, target)) return true;
  if (tree.node(target).kind != ast::SyntaxKind::MemberExpression) return false;
  const auto& member = tree.node(target);
  return static_cast<ast::MemberAccessKind>(
             member.payload.words[ast::kMemberExpressionAccessWord]) ==
             ast::MemberAccessKind::Dot &&
         isDereference(tree, ast::NodeId(member.payload.words[ast::kMemberExpressionObjectWord]));
}

bool isStructuredLoop(ast::SyntaxKind kind) {
  return kind == ast::SyntaxKind::WhileStmt || kind == ast::SyntaxKind::DoWhileStatement ||
         kind == ast::SyntaxKind::ForStmt || kind == ast::SyntaxKind::ForInStatement;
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
      case ast::SyntaxKind::FunctionExpression:
      case ast::SyntaxKind::LambdaExpression:
        return parent;
      case ast::SyntaxKind::DestructorDecl:
      case ast::SyntaxKind::ConstructorDecl:
        return {};
      default:
        break;
    }
  }
  return {};
}

bool isCallableBodyReturn(const ast::Tree& tree, ast::NodeId node) {
  const auto callable = enclosingCallable(tree, node);
  if (!tree.contains(callable)) return false;
  const auto& declaration = tree.node(callable);
  if (declaration.kind == ast::SyntaxKind::FunctionExpression ||
      declaration.kind == ast::SyntaxKind::LambdaExpression) {
    return isUnitType(tree, callableResult(declaration));
  }
  if (hasBlockAncestor(tree, callable)) return false;

  for (auto parent = tree.parentOf(node); parent != callable; parent = tree.parentOf(parent)) {
    if (tree.node(parent).kind == ast::SyntaxKind::MatchStmt) return false;
  }
  for (auto parent = tree.parentOf(callable); tree.contains(parent);
       parent = tree.parentOf(parent)) {
    if (tree.node(parent).kind == ast::SyntaxKind::ClassDecl) return false;
  }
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
    if (tree.contains(type) && tree.node(type).kind == ast::SyntaxKind::UnionTypeExpr) {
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
  if (syntax.kind == ast::SyntaxKind::ForInStatement) {
    return tree.contains(enclosingCallable(tree, loop));
  }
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

bool isStructuredJump(const checker::CheckerBoundModuleView& boundModule, ast::NodeId node) {
  const auto& tree = boundModule.tree();
  for (const auto& transfer : boundModule.bindings().controlTransfers()) {
    if (transfer.node != node) continue;
    if (transfer.target.is<binder::MatchControlTarget>()) {
      return transfer.kind == binder::ControlTransferKind::Break;
    }
    if (transfer.target.is<binder::LoopControlTarget>()) {
      for (auto parent = tree.parentOf(node); tree.contains(parent);
           parent = tree.parentOf(parent)) {
        const auto kind = tree.node(parent).kind;
        if (isStructuredLoop(kind)) return true;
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
    } else if ((syntax.kind == ast::SyntaxKind::MatchStmt ||
                syntax.kind == ast::SyntaxKind::MatchExpr) &&
               !tree.contains(enclosingCallable(tree, nodeId))) {
      kind = SurfaceSyntaxKind::Match;
      rejected = true;
    } else if (isStructuredLoop(syntax.kind) && !isAdmittedLoopStatement(boundModule, nodeId)) {
      kind = SurfaceSyntaxKind::Loop;
      rejected = true;
    } else if ((syntax.kind == ast::SyntaxKind::BreakStmt ||
                syntax.kind == ast::SyntaxKind::ContinueStatement) &&
               !isStructuredJump(boundModule, nodeId)) {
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
    // The body checker validates the scope operation and its nested statements.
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
