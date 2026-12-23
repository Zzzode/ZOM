// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/recursive-hir-builder.h"

#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

namespace {

using ast::SyntaxKind;
using type::semantic::PrimitiveKind;

struct LoopParts final {
  ast::NodeId condition;
  ast::NodeId body;
  ast::NodeId init;
  ast::NodeId update;
  bool isDoWhile = false;
};

LoopParts loopParts(const ast::Node& syntax) {
  const auto& words = syntax.payload.words;
  if (syntax.kind == SyntaxKind::WhileStmt) {
    return {ast::NodeId(words[ast::kWhileStmtCondWord]),
            ast::NodeId(words[ast::kWhileStmtBodyWord]),
            {},
            {}};
  }
  if (syntax.kind == SyntaxKind::DoWhileStatement) {
    return {ast::NodeId(words[ast::kDoWhileStatementCondWord]),
            ast::NodeId(words[ast::kDoWhileStatementBodyWord]),
            {},
            {},
            true};
  }
  return {ast::NodeId(words[ast::kForStmtCondWord]), ast::NodeId(words[ast::kForStmtBodyWord]),
          ast::NodeId(words[ast::kForStmtInitWord]), ast::NodeId(words[ast::kForStmtUpdateWord])};
}

bool isLoop(SyntaxKind kind) {
  return kind == SyntaxKind::WhileStmt || kind == SyntaxKind::DoWhileStatement ||
         kind == SyntaxKind::ForStmt || kind == SyntaxKind::ForInStatement;
}

}  // namespace

HirBuildContext::RecursiveBodyBuilder::RecursiveBodyBuilder(HirBuildContext& context,
                                                            PendingFunctionDeclaration& function,
                                                            HirFnCtx& output)
    : context(context),
      function(function),
      output(output),
      tree(context.bound.tree()),
      bindingsMetadata(context.bound.bindings()),
      checked(context.facts) {}

HirFactCollection HirBuildContext::lowerRecursiveBody(PendingFunctionDeclaration& function,
                                                      HirFnCtx& ctx) {
  if (recursiveBodyIndex == zc::none) {
    RecursiveBodyIndex index;
    const auto& bindings = bound.bindings();
    for (const auto& reference : bindings.nodeBindings()) {
      if (!reference.value.is<binder::BoundNameResolution>()) continue;
      const auto& target = reference.value.get<binder::BoundNameResolution>().canonicalTarget;
      if (!target.value().is<binder::OwnerLocalBindingTarget>()) continue;
      const auto id = target.value().get<binder::OwnerLocalBindingTarget>().binding.index();
      ZC_IF_SOME(type, facts.nodeTypes().entryFor(reference.node)) {
        ZC_IF_SOME(previous, index.localTypes.find(id)) {
          if (previous != type.value) previous = {};
        } else {
          index.localTypes.insert(id, type.value);
        }
      }
    }
    const auto transfers = bindings.controlTransfers();
    for (size_t position = 0; position < transfers.size(); ++position) {
      index.controlTransfers.insert(transfers[position].node.value, position);
    }
    index.moveCapturedBindings = moveCaptureBindingSlots(facts.captures(), module);
    recursiveBodyIndex = zc::mv(index);
  }
  return RecursiveBodyBuilder(*this, function, ctx).build();
}

HirFactCollection HirBuildContext::RecursiveBodyBuilder::build() {
  const auto declaration = output.allocNode(function.sourceNode);
  HirNodeId body;
  if (supportsValueType(function.resultType, {}, /*allowCarrier=*/true) && prepareClosure()) {
    const auto expression = function.shape.get<PendingRecursiveBody>().expression;
    body = expression ? closureExpressionBody(expression)
                      : block(function.bodyNode, /*allowTailReturn=*/true);
  }
  if (!body.isValid()) {
    return rejectHirCapability<HirModuleCandidate>(
        function.definition, context.registries, ir::IrFailureKind::UnsupportedSourceConstruct,
        context.sourceFiles.expand(function.declarationSpan));
  }
  auto lowered = HirFunctionDeclaration{declaration,
                                        function.definition,
                                        function.resultType,
                                        zc::mv(function.parameters),
                                        zc::mv(function.receiver),
                                        zc::mv(function.visibility),
                                        function.linkage,
                                        function.declarationSpan,
                                        body,
                                        zc::none};
  ZC_IF_SOME(layout, environment) {
    if (layout.consumes) lowered.ownedClosureEnvironment = layout.type;
  }
  ZC_IF_SOME(value, function.successType) { lowered.successType = value; }
  ZC_IF_SOME(value, function.raisesType) { lowered.raisesType = value; }
  output.add(zc::mv(lowered));
  return CollectedHirFacts{};
}

ir::CompactSpan HirBuildContext::RecursiveBodyBuilder::span(ast::NodeId source) const {
  if (tree.contains(source)) {
    ZC_IF_SOME(compact, context.compactRange(tree.node(source).range)) { return compact; }
  }
  return function.declarationSpan;
}

ast::NodeId HirBuildContext::RecursiveBodyBuilder::child(ast::NodeId source, uint32_t word) const {
  return ast::NodeId(tree.node(source).payload.words[word]);
}

ast::NodeId HirBuildContext::RecursiveBodyBuilder::unwrapStatement(ast::NodeId source) const {
  if (tree.contains(source) && tree.node(source).kind == SyntaxKind::StatementListItem) {
    return child(source, ast::kStatementListItemItemWord);
  }
  return source;
}

zc::ArrayPtr<const ast::NodeId> HirBuildContext::RecursiveBodyBuilder::blockItems(
    ast::NodeId block) const {
  const auto& words = tree.node(block).payload.words;
  return tree.list({words[ast::kBlockStmtStmtsFirstWord], words[ast::kBlockStmtStmtsSizeWord]});
}

identity::SemanticTypeId HirBuildContext::RecursiveBodyBuilder::nodeType(ast::NodeId source) const {
  if (isDestructorReceiver(source)) return ZC_ASSERT_NONNULL(function.receiver).type;
  ZC_IF_SOME(entry, checked.nodeTypes().entryFor(source)) { return entry.value; }
  return {};
}

identity::SemanticTypeId HirBuildContext::RecursiveBodyBuilder::primitive(PrimitiveKind kind) {
  auto canonical = context.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return {};
  auto result =
      context.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!result.is<type::SemanticTypeInterned>()) return {};
  return result.get<type::SemanticTypeInterned>().id;
}

bool HirBuildContext::RecursiveBodyBuilder::hasDefinitionKind(identity::DefId definition,
                                                              identity::DefinitionKind kind) const {
  ZC_IF_SOME(authority, context.registries.definition(definition)) {
    return authority.record().kind() == kind;
  }
  return false;
}

bool HirBuildContext::RecursiveBodyBuilder::supportsValueType(identity::SemanticTypeId type,
                                                              ast::NodeId source,
                                                              bool allowCarrier) const {
  const auto lookup = context.checkedTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (data.is<type::semantic::PrimitiveTypeData>()) {
    const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
    return kind != PrimitiveKind::Never && kind != PrimitiveKind::Any &&
           kind != PrimitiveKind::Null;
  }
  if (data.is<type::semantic::TypeParameterTypeData>()) {
    return context.registries.genericParameter(
               data.get<type::semantic::TypeParameterTypeData>().parameter) != zc::none;
  }
  if (data.is<type::semantic::NominalTypeData>()) {
    const auto& nominal = data.get<type::semantic::NominalTypeData>();
    return hasDefinitionKind(nominal.definition, identity::DefinitionKind::Struct) ||
           hasDefinitionKind(nominal.definition, identity::DefinitionKind::Class) ||
           hasDefinitionKind(nominal.definition, identity::DefinitionKind::Enum) ||
           hasDefinitionKind(nominal.definition, identity::DefinitionKind::Error);
  }
  if (data.is<type::semantic::UnionTypeData>()) {
    // A structural union is not a value type. Only the callable's own result
    // carrier, or a node that the checker published as an error-union role
    // carrier, is admitted. The carrier is never inherited by a nested
    // component: a tuple element, function-type component, or member read
    // whose type happens to equal `function.resultType` is still an ordinary
    // union value with no verified role.
    bool recognized = allowCarrier && raising() && type == function.resultType;
    if (!recognized && source) {
      ZC_IF_SOME(shape, checked.errorUnionShapes().entryFor(source)) {
        recognized = shape.value.valueType == type;
      }
    }
    if (!recognized) return false;
    for (const auto alternative : data.get<type::semantic::UnionTypeData>().alternatives) {
      if (!supportsValueType(alternative)) return false;
    }
    return true;
  }
  if (data.is<type::semantic::TupleTypeData>()) {
    for (const auto element : data.get<type::semantic::TupleTypeData>().elements) {
      if (!supportsValueType(element)) return false;
    }
    return true;
  }
  if (data.is<type::semantic::ObjectTypeData>()) {
    for (const auto& field : data.get<type::semantic::ObjectTypeData>().fields) {
      if (field.presence != type::semantic::FieldPresence::Required ||
          !supportsValueType(field.type)) {
        return false;
      }
    }
    return true;
  }
  if (data.is<type::semantic::FunctionTypeData>()) {
    const auto& function = data.get<type::semantic::FunctionTypeData>();
    if (!supportsValueType(function.success)) return false;
    // A function type's raises effect is a residual component carrier. Every
    // alternative must itself be a supported value type; the union wrapper is
    // the only positionally allowed union and is checked component-wise.
    if (function.raises != zc::none) {
      const auto raises = ZC_ASSERT_NONNULL(function.raises);
      const auto raisesLookup = context.checkedTypes.get(raises);
      if (!raisesLookup.is<type::SemanticTypeLookup>()) return false;
      const auto& raisesData = raisesLookup.get<type::SemanticTypeLookup>().data();
      if (raisesData.is<type::semantic::UnionTypeData>()) {
        const auto& alternatives = raisesData.get<type::semantic::UnionTypeData>().alternatives;
        if (alternatives.empty()) return false;
        for (const auto alternative : alternatives) {
          if (!supportsValueType(alternative)) return false;
        }
      } else if (!supportsValueType(raises)) {
        return false;
      }
    }
    for (const auto parameter : function.parameters) {
      if (!supportsValueType(parameter)) return false;
    }
    return true;
  }
  if (data.is<type::semantic::FixedArrayTypeData>()) {
    return supportsValueType(data.get<type::semantic::FixedArrayTypeData>().element);
  }
  ZC_IF_SOME(indirection, hirIndirection(context.checkedTypes, type)) {
    return supportsValueType(indirection.pointee);
  }
  return false;
}

bool HirBuildContext::RecursiveBodyBuilder::appendStatement(ast::NodeId source,
                                                            StatementList& statements) {
  source = unwrapStatement(source);
  if (!tree.contains(source)) { return false; }
  HirNodeId statement;
  switch (tree.node(source).kind) {
    case SyntaxKind::BlockStmt:
      statement = scopeStatement(source, source);
      break;
    case SyntaxKind::LetStmt:
      return bindings(source, statements);
    case SyntaxKind::EmptyStatement:
      return true;
    case SyntaxKind::IfStmt:
      statement = ifStatement(source);
      break;
    case SyntaxKind::MatchStmt:
      statement = match(source);
      break;
    case SyntaxKind::ForInStatement:
      statement = forIn(source);
      break;
    case SyntaxKind::WhileStmt:
    case SyntaxKind::DoWhileStatement:
    case SyntaxKind::ForStmt:
      statement = loop(source);
      break;
    case SyntaxKind::LabeledStatement: {
      auto target = source;
      while (tree.contains(target) && tree.node(target).kind == SyntaxKind::LabeledStatement) {
        target = child(target, ast::kLabeledStatementStatementWord);
      }
      if (tree.contains(target) && isLoop(tree.node(target).kind)) {
        statement =
            tree.node(target).kind == SyntaxKind::ForInStatement ? forIn(target) : loop(target);
      }
      break;
    }
    case SyntaxKind::BreakStmt:
    case SyntaxKind::ContinueStatement:
      statement = loopJump(source);
      break;
    case SyntaxKind::ReturnStmt:
      statement = returnStatement(source);
      break;
    case SyntaxKind::ExpressionStatement:
      statement = effect(child(source, ast::kExpressionStatementExpressionWord));
      break;
    default:
      break;
  }
  if (!statement.isValid()) { return false; }
  statements.add(statement);
  return true;
}

bool HirBuildContext::RecursiveBodyBuilder::bindings(ast::NodeId source,
                                                     StatementList& statements) {
  const auto listNode = child(source, ast::kLetStmtDeclarationsWord);
  if (!tree.contains(listNode) || tree.node(listNode).kind != SyntaxKind::VariableDeclaratorList) {
    return false;
  }
  const auto& words = tree.node(listNode).payload.words;
  const ast::NodeList declarators{words[ast::kVariableDeclaratorListDeclsFirstWord],
                                  words[ast::kVariableDeclaratorListDeclsSizeWord]};
  const auto parent = tree.parentOf(source);
  const bool forInitializer = tree.contains(parent) &&
                              tree.node(parent).kind == SyntaxKind::ForStmt &&
                              child(parent, ast::kForStmtInitWord) == source;
  const auto declarationKind = static_cast<ast::BindingDeclarationKind>(
      tree.node(source).payload.words[ast::kLetStmtKindWord]);
  for (const auto declarator : tree.list(declarators)) {
    const auto pattern = child(declarator, ast::kVariableDeclaratorPatternWord);
    const auto initializer = child(declarator, ast::kVariableDeclaratorInitWord);
    if (!tree.contains(pattern)) return false;
    const bool mutableBinding =
        forInitializer || declarationKind == ast::BindingDeclarationKind::Mut;
    if (tree.node(pattern).kind == SyntaxKind::TuplePattern) {
      if (!tupleBindings(pattern, initializer, mutableBinding, statements)) return false;
      continue;
    }
    if (tree.node(pattern).kind != SyntaxKind::IdentifierPattern) return false;
    const auto binding = ownerLocalBindingForPattern(context.bound.definitions(), pattern, tree);
    if (binding == zc::none) return false;
    if (initializer && context.closureEnvironments.size() != 0) {
      ZC_IF_SOME(lowered, appendCapturingBinding(ZC_ASSERT_NONNULL(binding), pattern, initializer,
                                                 mutableBinding, statements)) {
        if (!lowered) return false;
        continue;
      }
    }
    auto type = nodeType(pattern);
    if (!type.isValid() && initializer) type = nodeType(initializer);
    // For a late binding the checker may record the declared type on its
    // references. The key identifies the declaration even under shadowing.
    if (!type.isValid() && !initializer) {
      const auto& types = ZC_ASSERT_NONNULL(context.recursiveBodyIndex).localTypes;
      ZC_IF_SOME(referenced, types.find(ZC_ASSERT_NONNULL(binding).index())) { type = referenced; }
    }
    if (!supportsValueType(type, initializer ? initializer : pattern) ||
        (!initializer && declarationKind != ast::BindingDeclarationKind::Mut &&
         declarationKind != ast::BindingDeclarationKind::Let) ||
        (initializer && (nodeType(initializer) != type ||
                         checked.coercions().entryFor(initializer) != zc::none))) {
      return false;
    }
    const auto node = output.allocNode(pattern);
    const auto localId = hirLocalId(nextLocal++);
    zc::Maybe<HirNodeId> value;
    zc::Maybe<ir::CompactSpan> valueSpan;
    if (initializer) {
      const auto lowered = expression(initializer);
      if (!lowered.isValid()) return false;
      value = lowered;
      valueSpan = span(initializer);
    }
    const auto id = ZC_ASSERT_NONNULL(binding);
    locals.insert(id.index(), Local{localId, type, mutableBinding, declarator});
    const auto& moved = ZC_ASSERT_NONNULL(context.recursiveBodyIndex).moveCapturedBindings;
    output.add(HirLocalBinding{node,
                               localId,
                               type,
                               value,
                               span(pattern),
                               valueSpan,
                               {},
                               mutableBinding,
                               id.belongsTo(context.module) && moved.contains(id.index())});
    statements.add(node);
  }
  return true;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::block(ast::NodeId source, bool allowTailReturn) {
  if (!tree.contains(source)) return {};
  const auto node = output.allocNode(source);
  StatementList statements;
  if (tree.node(source).kind == SyntaxKind::BlockStmt) {
    const auto items = blockItems(source);
    const auto tail = allowTailReturn ? tailReturnExpression(source) : ast::NodeId();
    const size_t statementCount = items.size() - unsigned(static_cast<bool>(tail));
    for (size_t index = 0; index < statementCount; ++index) {
      if (!appendStatement(items[index], statements)) return {};
    }
    if (tail) {
      const auto returned = tailReturn(items.back(), tail);
      if (!returned.isValid()) return {};
      statements.add(returned);
    }
  } else if (!appendStatement(source, statements)) {
    return {};
  }
  output.add(HirBlockStatement{node, zc::mv(statements), span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::scopeStatement(ast::NodeId source,
                                                                ast::NodeId body) {
  if (!tree.contains(body)) return {};
  const auto node = output.allocNode(source);
  StatementList statements;
  if (tree.node(body).kind == SyntaxKind::BlockStmt) {
    for (auto item : blockItems(body)) {
      if (!appendStatement(item, statements)) return {};
    }
  } else if (!appendStatement(body, statements)) {
    return {};
  }
  output.add(HirScopeStatement{node, zc::mv(statements), span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::ifStatement(ast::NodeId source) {
  const auto node = output.allocNode(source);
  const auto condSource = child(source, ast::kIfStmtCondWord);
  if (!isBoolSemanticType(context.checkedTypes, nodeType(condSource))) return {};
  const auto condition = expression(condSource);
  if (!condition.isValid()) return {};
  const auto thenBlock = block(child(source, ast::kIfStmtThenStmtWord));
  if (!thenBlock.isValid()) return {};
  const auto elseSource = child(source, ast::kIfStmtElseStmtWord);
  const auto elseBlock = elseSource ? block(elseSource) : HirNodeId{};
  if (elseSource && !elseBlock.isValid()) return {};
  output.add(HirIfStatement{node, condition, thenBlock, elseBlock, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::loop(ast::NodeId source) {
  const auto parts = loopParts(tree.node(source));
  HirNodeId scope;
  StatementList scoped;
  if (parts.init) {
    scope = output.allocNode({});
    if (!appendStatement(parts.init, scoped)) return {};
  }
  const auto node = output.allocNode(source);
  const auto boolType =
      parts.condition ? nodeType(parts.condition) : primitive(PrimitiveKind::Bool);
  if (!boolType.isValid() ||
      (parts.condition && !isBoolSemanticType(context.checkedTypes, boolType))) {
    return {};
  }
  bool unconditional = !parts.condition;
  if (parts.condition) {
    ZC_IF_SOME(literal, checked.literals().entryFor(parts.condition)) {
      ZC_IF_SOME(value, literal.value.literal.booleanValue()) { unconditional = value; }
    }
  }
  ++loopDepth;
  const auto condition = unconditional ? HirNodeId{} : expression(parts.condition);
  if (!unconditional && !condition.isValid()) return {};
  activeControlTargets.add(source);
  const auto body = scopeStatement(parts.body, parts.body);
  activeControlTargets.removeLast();
  if (!body.isValid()) return {};
  HirNodeId update;
  if (parts.update) update = effect(parts.update);
  --loopDepth;
  if (parts.update && !update.isValid()) return {};
  StatementList bodyStatements;
  bodyStatements.add(body);
  output.add(HirLoopStatement{node,
                              condition,
                              zc::mv(bodyStatements),
                              boolType,
                              HirValueCategory::Value,
                              span(source),
                              zc::none,
                              zc::none,
                              {},
                              false,
                              false,
                              parts.isDoWhile,
                              update});
  if (!scope.isValid()) return node;
  scoped.add(node);
  output.add(HirScopeStatement{scope, zc::mv(scoped), span(source)});
  return scope;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::loopJump(ast::NodeId source) {
  const auto& transfers = ZC_ASSERT_NONNULL(context.recursiveBodyIndex).controlTransfers;
  const auto found = transfers.find(source.value);
  if (found == zc::none || activeControlTargets.empty()) return {};
  const auto& transfer = bindingsMetadata.controlTransfers()[ZC_ASSERT_NONNULL(found)];
  const auto kind = transfer.kind == binder::ControlTransferKind::Break ? HirLoopJumpKind::Break
                                                                        : HirLoopJumpKind::Continue;
  ast::NodeId target;
  if (transfer.target.is<binder::ExplicitLabelControlTarget>()) {
    const auto& explicitTarget = transfer.target.get<binder::ExplicitLabelControlTarget>();
    for (const auto& label : bindingsMetadata.labels()) {
      if (label.identity != explicitTarget.label ||
          !label.target.value().is<binder::LoopLabelTarget>())
        continue;
      target = label.statement;
      while (tree.contains(target) && tree.node(target).kind == SyntaxKind::LabeledStatement) {
        target = child(target, ast::kLabeledStatementStatementWord);
      }
      break;
    }
  }
  const bool explicitTarget = transfer.target.is<binder::ExplicitLabelControlTarget>();
  const bool matchTarget = transfer.target.is<binder::MatchControlTarget>();
  uint32_t depth = 0;
  for (size_t index = activeControlTargets.size(); index > 0; --index) {
    const auto enclosing = activeControlTargets[index - 1];
    const bool matchContext = tree.node(enclosing).kind == SyntaxKind::MatchStmt;
    if (matchContext && kind == HirLoopJumpKind::Continue) continue;
    if (explicitTarget ? enclosing == target : matchContext == matchTarget) {
      const auto node = output.allocNode(source);
      output.add(HirLoopJumpStatement{node, kind, depth, span(source)});
      return node;
    }
    ++depth;
  }
  return {};
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::returnStatement(ast::NodeId source) {
  const auto node = output.allocNode(source);
  const auto valueSource = child(source, ast::kReturnStmtValueWord);
  HirNodeId value;
  if (valueSource) {
    value = lowerReturnValue(source, valueSource);
    if (!value.isValid()) return {};
  } else {
    // A raising callable always returns its canonical error-union carrier;
    // an explicit value-less return is not a legal shape for it.
    if (raising()) return {};
    const auto kind = primitiveKindOf(context.checkedTypes, function.resultType);
    if (kind == zc::none || ZC_ASSERT_NONNULL(kind) != PrimitiveKind::Unit) return {};
  }
  output.add(HirReturnStatement{node, function.resultType, value, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::effect(ast::NodeId source) {
  if (!tree.contains(source)) return {};
  const auto& syntax = tree.node(source);
  switch (syntax.kind) {
    case SyntaxKind::AssignmentExpr:
      return write(source);
    case SyntaxKind::PostfixExpression:
      // `?!`/`!!` are value expressions even in statement position; only
      // increment/decrement suffixes are place writes.
      if (checked.errorOperators().entryFor(source) == zc::none) return write(source);
      break;
    case SyntaxKind::UnaryExpression: {
      const auto op =
          static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
      if (op == ast::UnaryOperatorKind::PreIncrement ||
          op == ast::UnaryOperatorKind::PreDecrement) {
        return write(source);
      }
      break;
    }
    case SyntaxKind::ScopeExpression: {
      const auto body = child(source, ast::kScopeExpressionBodyWord);
      if (!tree.blockTailExpression(body)) return scopeStatement(source, body);
      break;
    }
    case SyntaxKind::UnsafeBlockExpr: {
      const auto body = child(source, ast::kUnsafeBlockExprBodyWord);
      if (!tree.blockTailExpression(body)) return unsafeStatement(source);
      break;
    }
    case SyntaxKind::CallExpression:
      if (primitiveKindOf(context.checkedTypes, nodeType(source)) == PrimitiveKind::Unit) {
        return call(source, nodeType(source));
      }
      break;
    default:
      break;
  }
  const auto node = output.allocNode(source);
  const auto value = expression(source);
  if (!value.isValid()) return {};
  output.add(HirDiscardStatement{node, value, span(source)});
  return node;
}

}  // namespace zomlang::compiler::hir::detail
