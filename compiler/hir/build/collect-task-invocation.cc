// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"

namespace zomlang::compiler::hir::detail {
namespace {

using ast::NodeId;
using ast::SyntaxKind;

struct TaskBody final {
  NodeId block;
  NodeId returnStatement;
  NodeId value;
  zc::ArrayPtr<const NodeId> statements;
};

struct TaskBinding final {
  NodeId pattern;
  NodeId initializer;
};

NodeId statementNode(const ast::Tree& tree, NodeId node) {
  if (tree.contains(node) && tree.node(node).kind == SyntaxKind::StatementListItem) {
    return NodeId(tree.node(node).payload.words[ast::kStatementListItemItemWord]);
  }
  return node;
}

zc::ArrayPtr<const NodeId> blockStatements(const ast::Tree& tree, NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != SyntaxKind::BlockStmt) return {};
  const auto& words = tree.node(node).payload.words;
  const ast::NodeList nodes{words[ast::kBlockStmtStmtsFirstWord],
                            words[ast::kBlockStmtStmtsSizeWord]};
  return tree.contains(nodes) ? tree.list(nodes) : zc::ArrayPtr<const NodeId>{};
}

zc::Maybe<TaskBody> taskBody(const ast::Tree& tree, NodeId declaration) {
  if (!tree.contains(declaration)) return zc::none;
  const auto& syntax = tree.node(declaration);
  NodeId block;
  if (syntax.kind == SyntaxKind::FunctionDecl) {
    block = NodeId(syntax.payload.words[ast::kFunctionDeclBodyWord]);
  } else if (syntax.kind == SyntaxKind::MethodDecl) {
    block = NodeId(syntax.payload.words[ast::kMethodDeclBodyWord]);
  } else {
    return zc::none;
  }
  auto statements = blockStatements(tree, block);
  if (statements.size() == 1) {
    const auto nested = statementNode(tree, statements[0]);
    if (tree.contains(nested) && tree.node(nested).kind == SyntaxKind::BlockStmt) {
      block = nested;
      statements = blockStatements(tree, block);
    }
  }
  if (statements.size() == 0) return zc::none;
  const auto returned = statementNode(tree, statements.back());
  if (!tree.contains(returned) || tree.node(returned).kind != SyntaxKind::ReturnStmt) {
    return zc::none;
  }
  const NodeId value(tree.node(returned).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(value)) return zc::none;
  return TaskBody{block, returned, value, statements};
}

zc::Maybe<TaskBinding> taskBindingAt(const ast::Tree& tree, const TaskBody& body, size_t index) {
  const auto statement = statementNode(tree, body.statements[index]);
  if (!tree.contains(statement) || tree.node(statement).kind != SyntaxKind::LetStmt) {
    return zc::none;
  }
  const NodeId list(tree.node(statement).payload.words[ast::kLetStmtDeclarationsWord]);
  if (!tree.contains(list) || tree.node(list).kind != SyntaxKind::VariableDeclaratorList) {
    return zc::none;
  }
  const auto& words = tree.node(list).payload.words;
  const ast::NodeList items{words[ast::kVariableDeclaratorListDeclsFirstWord],
                            words[ast::kVariableDeclaratorListDeclsSizeWord]};
  if (!tree.contains(items) || items.size != 1) return zc::none;
  const auto declarator = tree.list(items)[0];
  if (!tree.contains(declarator) || tree.node(declarator).kind != SyntaxKind::VariableDeclarator) {
    return zc::none;
  }
  const auto& local = tree.node(declarator).payload.words;
  const NodeId pattern(local[ast::kVariableDeclaratorPatternWord]);
  const NodeId initializer(local[ast::kVariableDeclaratorInitWord]);
  if (!tree.contains(pattern) || tree.node(pattern).kind != SyntaxKind::IdentifierPattern ||
      !tree.contains(initializer)) {
    return zc::none;
  }
  return TaskBinding{pattern, initializer};
}

bool referencesBinding(const ownership::AdmittedBoundModule& bound, NodeId pattern, NodeId value) {
  const auto local = ownerLocalBindingForPattern(bound.definitions(), pattern, bound.tree());
  return local != zc::none && local == resolvedOwnerLocal(bound.bindings(), value);
}

struct TaskSites final {
  NodeId spawn;
  NodeId join;
  bool repeated = false;
};

TaskSites taskSites(const ownership::AdmittedBoundModule& bound,
                    const checker::checked::VerifiedCheckedFacts& facts, identity::DefId owner) {
  TaskSites result;
  const auto record = [&](NodeId& destination, NodeId node) {
    if (enclosingExecutableDefinition(bound.tree(), bound.definitions(), node) != owner) return;
    if (destination) {
      result.repeated = true;
    } else {
      destination = node;
    }
  };
  for (const auto& entry : facts.taskSpawns().entries()) { record(result.spawn, entry.key); }
  for (const auto& entry : facts.taskJoins().entries()) { record(result.join, entry.key); }
  return result;
}

struct CombinedTaskBindings final {
  TaskBinding handle;
  TaskBinding answer;
  zc::Maybe<TaskBinding> seed;
};

zc::Maybe<CombinedTaskBindings> combinedTaskBindings(
    const ownership::AdmittedBoundModule& bound,
    const checker::checked::VerifiedCheckedFacts& facts, const TaskBody& body,
    const TaskSites& sites) {
  const auto& tree = bound.tree();
  if (sites.repeated || !sites.spawn || !sites.join ||
      (body.statements.size() != 3 && body.statements.size() != 4) ||
      tree.node(sites.spawn).kind != SyntaxKind::SpawnExpression ||
      tree.node(sites.join).kind != SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto first = body.statements.size() - 3;
  const auto handle = taskBindingAt(tree, body, first);
  const auto answer = taskBindingAt(tree, body, first + 1);
  if (handle == zc::none || answer == zc::none ||
      ZC_ASSERT_NONNULL(handle).initializer != sites.spawn ||
      ZC_ASSERT_NONNULL(answer).initializer != sites.join) {
    return zc::none;
  }
  const auto& spawn = ZC_ASSERT_NONNULL(facts.taskSpawns().entryFor(sites.spawn)).value;
  const auto& join = ZC_ASSERT_NONNULL(facts.taskJoins().entryFor(sites.join)).value;
  const NodeId joinCallee(tree.node(sites.join).payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(joinCallee) || tree.node(joinCallee).kind != SyntaxKind::MemberExpression ||
      static_cast<ast::MemberAccessKind>(
          tree.node(joinCallee).payload.words[ast::kMemberExpressionAccessWord]) !=
          ast::MemberAccessKind::Dot ||
      !referencesBinding(bound, ZC_ASSERT_NONNULL(handle).pattern, join.handleNode) ||
      !referencesBinding(bound, ZC_ASSERT_NONNULL(answer).pattern, body.value)) {
    return zc::none;
  }
  zc::Maybe<TaskBinding> seed;
  if (first != 0) {
    seed = taskBindingAt(tree, body, 0);
    if (seed == zc::none ||
        !referencesBinding(bound, ZC_ASSERT_NONNULL(seed).pattern, spawn.argumentNode)) {
      return zc::none;
    }
  }
  return CombinedTaskBindings{ZC_ASSERT_NONNULL(handle), ZC_ASSERT_NONNULL(answer), zc::mv(seed)};
}

}  // namespace

bool HirBuildContext::hasReceiverlessTaskBody(
    const binder::MaterializedDefinitionInventoryEntry& definition) const {
  const auto sites = taskSites(bound, facts, definition.definition);
  if (!sites.spawn || !sites.join) return false;
  const auto body = taskBody(bound.tree(), definition.node);
  return body != zc::none &&
         combinedTaskBindings(bound, facts, ZC_ASSERT_NONNULL(body), sites) != zc::none;
}

SpecializedHirFactCollection HirBuildContext::collectTaskBody(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    zc::Maybe<const checker::signature::SemanticSignature&> signaturePtr, uint32_t ordinal,
    size_t rootSlot) {
  const auto sites = taskSites(bound, facts, definition.definition);
  if (!sites.spawn && !sites.join) return InapplicableHirShape{};
  const auto rejectTaskCapability = [&]() {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  };
  if (sites.repeated) return rejectTaskCapability();
  const auto source = taskBody(bound.tree(), definition.node);
  if (source == zc::none) return rejectTaskCapability();
  const auto& body = ZC_ASSERT_NONNULL(source);
  const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method;
  const auto& tree = bound.tree();
  // RFC 0060 R2 W6: the combined keyword-spawn plus method-join caller.
  // One owner carries both a TaskSpawn fact and a TaskJoin fact; the join
  // consumes the spawn handle owner local and the trailing return reads the
  // answer local. Detection is fact-driven and runs before the single-task
  // branch so a combined owner never routes through the one-local shape.
  {
    const auto combinedMaybe = combinedTaskBindings(bound, facts, body, sites);
    if (combinedMaybe != zc::none) {
      const auto& combined = ZC_ASSERT_NONNULL(combinedMaybe);
      loweredTaskCalls.add(sites.spawn);
      loweredTaskCalls.add(sites.join);
      if (signaturePtr == zc::none || !ZC_ASSERT_NONNULL(signaturePtr)
                                           .payload.variant()
                                           .is<checker::signature::CallableSignature>()) {
        return rejectTaskCapability();
      }
      const auto& combinedCallable = ZC_ASSERT_NONNULL(signaturePtr)
                                         .payload.variant()
                                         .get<checker::signature::CallableSignature>();
      // A free function takes its visibility from the module-scope
      // signature root; a method takes it from the enclosing nominal's
      // member scope. Both are receiverless in this shape.
      zc::Maybe<HirVisibility> combinedVisibility;
      if (isMethod) {
        if (!ZC_ASSERT_NONNULL(signaturePtr)
                 .scope.variant()
                 .is<checker::signature::MemberSignatureScope>() ||
            ZC_ASSERT_NONNULL(signaturePtr).definitionKind != identity::DefinitionKind::Method ||
            combinedCallable.receiver != zc::none ||
            !definitionBelongsToModule(definition, bound.definitions())) {
          return rejectTaskCapability();
        }
        const auto& memberScope = ZC_ASSERT_NONNULL(signaturePtr)
                                      .scope.variant()
                                      .get<checker::signature::MemberSignatureScope>();
        combinedVisibility = memberVisibility(memberScope.visibility, module);
      } else {
        if (!ZC_ASSERT_NONNULL(signaturePtr)
                 .scope.variant()
                 .is<checker::signature::ModuleDefinitionSignatureScope>() ||
            ZC_ASSERT_NONNULL(signaturePtr).definitionKind != identity::DefinitionKind::Function ||
            combinedCallable.receiver != zc::none) {
          return rejectTaskCapability();
        }
        const auto& root = signatures.roots[rootSlot];
        if (root.canonicalDefinition != definition.definition || root.sourceModule != module) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        combinedVisibility = visibility(root.visibility);
      }
      auto combinedLinkage = linkage(combinedCallable);
      if (combinedCallable.raises != zc::none || combinedCallable.abi != zc::none ||
          combinedVisibility == zc::none || combinedLinkage == zc::none ||
          !(ZC_ASSERT_NONNULL(signaturePtr).declarationSpan == definition.source)) {
        return rejectTaskCapability();
      }
      const auto& spawnFact = ZC_ASSERT_NONNULL(facts.taskSpawns().entryFor(sites.spawn)).value;
      const auto& joinFact = ZC_ASSERT_NONNULL(facts.taskJoins().entryFor(sites.join)).value;
      // The spawn argument is one of three forms: a scalar literal, a
      // callable parameter reference, or an owner local whose seed let
      // carries the literal. The checker already admitted the argument
      // fact; this only recovers the matching HIR expression.
      const auto argumentParamId =
          resolvedCallableParameter(bound.bindings(), spawnFact.argumentNode);
      const auto argumentOwnerBinding =
          argumentParamId == zc::none ? resolvedOwnerLocal(bound.bindings(), spawnFact.argumentNode)
                                      : zc::Maybe<binder::OwnerLocalBindingId>{zc::none};
      const auto argumentLiteralSlot = facts.literals().indexOf(spawnFact.argumentNode);
      const bool isParameterForm = argumentParamId != zc::none;
      const bool isOwnerLocalForm = !isParameterForm && argumentOwnerBinding != zc::none;
      const bool isLiteralForm =
          !isParameterForm && !isOwnerLocalForm && argumentLiteralSlot != zc::none;
      if (!isParameterForm && !isOwnerLocalForm && !isLiteralForm) {
        return rejectTaskCapability();
      }
      if (isOwnerLocalForm != (combined.seed != zc::none)) return rejectTaskCapability();
      zc::Maybe<HirScalarLiteralExpression> seedLiteralExpr;
      zc::Maybe<HirLocalBinding> seedLocal;
      zc::Maybe<ir::CompactSpan> seedPatternSpan;
      zc::Maybe<ir::CompactSpan> seedInitSpan;
      if (isOwnerLocalForm) {
        const auto& seed = ZC_ASSERT_NONNULL(combined.seed);
        const auto seedPatternNode = seed.pattern;
        const auto seedInitNode = seed.initializer;
        const auto seedLiteralSlot = facts.literals().indexOf(seedInitNode);
        if (seedLiteralSlot == zc::none) { return rejectTaskCapability(); }
        const auto& seedLiteral =
            facts.literals().entries()[ZC_ASSERT_NONNULL(seedLiteralSlot)].value;
        seedPatternSpan = compactRange(tree.node(seedPatternNode).range);
        seedInitSpan = compactRange(tree.node(seedInitNode).range);
        if (seedPatternSpan == zc::none || seedInitSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        seedLocal = HirLocalBinding{HirNodeId(),
                                    hirLocalId(1),
                                    seedLiteral.type,
                                    HirNodeId(),
                                    ZC_ASSERT_NONNULL(seedPatternSpan),
                                    ZC_ASSERT_NONNULL(seedInitSpan)};
        seedLiteralExpr = HirScalarLiteralExpression{
            HirNodeId(), seedLiteral.type, seedLiteral.literal.clone(), HirValueCategory::Value,
            compactSpan(seedLiteral.sourceSpan)};
      }
      // The keyword spawn and the method-form join intrinsic are both
      // resolved from the session role registry; neither has a call fact.
      if (intrinsicRoleRegistry == nullptr) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto spawnCallee = intrinsicRoleRegistry->ownerOf(ast::CoreIntrinsicRole::TaskSpawn);
      const auto joinCallee = intrinsicRoleRegistry->ownerOf(ast::CoreIntrinsicRole::TaskJoin);
      if (spawnCallee == zc::none || joinCallee == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto combinedBodySpan = compactRange(tree.node(body.block).range);
      auto combinedReturnSpan = compactRange(tree.node(body.returnStatement).range);
      auto combinedValueSpan = compactRange(tree.node(body.value).range);
      auto spawnPatternSpan = compactRange(tree.node(combined.handle.pattern).range);
      auto spawnInitSpan = compactRange(tree.node(sites.spawn).range);
      auto joinPatternSpan = compactRange(tree.node(combined.answer.pattern).range);
      auto joinInitSpan = compactRange(tree.node(sites.join).range);
      auto argumentSpan = compactRange(tree.node(spawnFact.argumentNode).range);
      if (combinedBodySpan == zc::none || combinedReturnSpan == zc::none ||
          combinedValueSpan == zc::none || spawnPatternSpan == zc::none ||
          spawnInitSpan == zc::none || joinPatternSpan == zc::none || joinInitSpan == zc::none ||
          argumentSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      // Local numbering: the owner-local form seeds local 1, so the
      // handle is local 2 and the answer local 3; every other form keeps
      // the handle as local 1 and the answer as local 2.
      const HirLocalId handleOrdinal = isOwnerLocalForm ? hirLocalId(2) : hirLocalId(1);
      const HirLocalId answerOrdinal = isOwnerLocalForm ? hirLocalId(3) : hirLocalId(2);
      zc::Maybe<HirScalarLiteralExpression> literalArgument;
      zc::Maybe<HirParameterReferenceExpression> parameterArgument;
      zc::Maybe<HirLocalReferenceExpression> ownerLocalArgument;
      if (isParameterForm) {
        const auto argumentEntry = registries.callableParameter(ZC_ASSERT_NONNULL(argumentParamId));
        if (argumentEntry == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto argumentPosition = ZC_ASSERT_NONNULL(argumentEntry).record().position();
        const auto argumentOrdinal = argumentPosition.ordinal();
        if (argumentPosition.kind() != identity::CallableParameterPositionKind::Ordinary ||
            argumentOrdinal == zc::none ||
            ZC_ASSERT_NONNULL(argumentOrdinal) >= combinedCallable.parameters.size()) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        parameterArgument = HirParameterReferenceExpression{
            HirNodeId(), ZC_ASSERT_NONNULL(argumentEntry).key().clone(),
            combinedCallable.parameters[ZC_ASSERT_NONNULL(argumentOrdinal)].type,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(argumentSpan)};
      } else if (isOwnerLocalForm) {
        ownerLocalArgument = HirLocalReferenceExpression{
            HirNodeId(), hirLocalId(1), ZC_ASSERT_NONNULL(seedLocal).type, HirValueCategory::Place,
            ZC_ASSERT_NONNULL(argumentSpan)};
      } else {
        const auto& argumentLiteral =
            facts.literals().entries()[ZC_ASSERT_NONNULL(argumentLiteralSlot)].value;
        literalArgument = HirScalarLiteralExpression{
            HirNodeId(), argumentLiteral.type, argumentLiteral.literal.clone(),
            HirValueCategory::Value, compactSpan(argumentLiteral.sourceSpan)};
      }
      HirLocalBinding handleLocal{HirNodeId(),
                                  handleOrdinal,
                                  spawnFact.handleType,
                                  HirNodeId(),
                                  ZC_ASSERT_NONNULL(spawnPatternSpan),
                                  ZC_ASSERT_NONNULL(spawnInitSpan)};
      HirLocalBinding answerLocal{HirNodeId(),
                                  answerOrdinal,
                                  joinFact.resultType,
                                  HirNodeId(),
                                  ZC_ASSERT_NONNULL(joinPatternSpan),
                                  ZC_ASSERT_NONNULL(joinInitSpan)};
      HirLocalReferenceExpression joinHandle{HirNodeId(), handleOrdinal, spawnFact.handleType,
                                             HirValueCategory::Place,
                                             ZC_ASSERT_NONNULL(joinInitSpan)};
      HirTaskJoinExpression joinExpr{HirNodeId(), ZC_ASSERT_NONNULL(joinCallee), HirNodeId(),
                                     joinFact.resultType, compactSpan(joinFact.sourceSpan)};
      HirLocalReferenceExpression answerReference{HirNodeId(), answerOrdinal, joinFact.resultType,
                                                  HirValueCategory::Place,
                                                  ZC_ASSERT_NONNULL(combinedValueSpan)};
      CombinedTaskJoinPart joinPart{zc::mv(joinExpr), zc::mv(answerLocal), zc::mv(joinHandle),
                                    zc::mv(answerReference)};
      HirTaskSpawnExpression pendingSpawn{HirNodeId(),           ZC_ASSERT_NONNULL(spawnCallee),
                                          spawnFact.entryCallee, HirNodeId(),
                                          spawnFact.handleType,  compactSpan(spawnFact.sourceSpan)};
      // The callable's own parameter list is carried into the HIR
      // declaration so a parameter-argument spawn resolves its slot.
      zc::Vector<HirParameter> combinedParameters(combinedCallable.parameters.size());
      const ast::NodeId combinedParameterListNode(
          tree.node(definition.node)
              .payload
              .words[isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord]);
      if (!tree.contains(combinedParameterListNode) ||
          tree.node(combinedParameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
        return rejectTaskCapability();
      }
      {
        const auto& parameterList = tree.node(combinedParameterListNode);
        const ast::NodeList parameterNodes{
            parameterList.payload.words[ast::kFunctionParameterListParamsFirstWord],
            parameterList.payload.words[ast::kFunctionParameterListParamsSizeWord]};
        if (!tree.contains(parameterNodes) ||
            parameterNodes.size != combinedCallable.parameters.size()) {
          return rejectTaskCapability();
        }
        for (size_t index = 0; index < combinedCallable.parameters.size(); ++index) {
          const auto parameterNode = tree.list(parameterNodes)[index];
          const auto& parameter = combinedCallable.parameters[index];
          if (!tree.contains(parameterNode) ||
              tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl ||
              parameter.hasDefault || !typeExists(parameter.type, checkedTypes)) {
            return rejectTaskCapability();
          }
          auto parameterSpan = compactRange(tree.node(parameterNode).range);
          if (parameterSpan == zc::none) { return rejectTaskCapability(); }
          combinedParameters.add(HirParameter{parameter.parameter.clone(), parameter.type,
                                              ZC_ASSERT_NONNULL(parameterSpan)});
        }
      }
      zc::Array<uint8_t> combinedOrderingKey = definition.key.encode();
      pendingFunctions.add(PendingFunctionDeclaration{
          definition.definition, definition.node, combinedCallable.success,
          zc::mv(combinedParameters), zc::none, zc::mv(ZC_ASSERT_NONNULL(combinedVisibility)),
          zc::mv(ZC_ASSERT_NONNULL(combinedLinkage)), compactSpan(definition.source),
          ZC_ASSERT_NONNULL(combinedBodySpan), ZC_ASSERT_NONNULL(combinedReturnSpan),
          zc::mv(combinedOrderingKey), body.block, body.returnStatement, body.value,
          TaskSpawnInitializerReturn{zc::mv(pendingSpawn), zc::mv(handleLocal),
                                     zc::mv(literalArgument), zc::mv(parameterArgument),
                                     zc::mv(ownerLocalArgument), zc::mv(seedLocal),
                                     zc::mv(seedLiteralExpr), zc::none, zc::mv(joinPart)}});
      return CollectedHirFacts{};
    }
  }
  // Standalone core operations bind a local in the owner block. The
  // optional preceding seed belongs to a spawn argument.
  if (sites.spawn && sites.join) return rejectTaskCapability();
  const auto taskCallNode = sites.join ? sites.join : sites.spawn;
  const auto joinSlot = facts.taskJoins().indexOf(taskCallNode);
  const auto spawnSlot = facts.taskSpawns().indexOf(taskCallNode);
  if (body.statements.size() != 2 && body.statements.size() != 3) return rejectTaskCapability();
  const auto taskIndex = body.statements.size() - 2;
  const auto taskBinding = taskBindingAt(tree, body, taskIndex);
  if (taskBinding == zc::none || ZC_ASSERT_NONNULL(taskBinding).initializer != taskCallNode ||
      (sites.join &&
       (taskIndex != 0 ||
        !referencesBinding(bound, ZC_ASSERT_NONNULL(taskBinding).pattern, body.value)))) {
    return rejectTaskCapability();
  }
  const auto taskPatternNode = ZC_ASSERT_NONNULL(taskBinding).pattern;
  loweredTaskCalls.add(taskCallNode);
  if (signaturePtr == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
  // A call fact on a definition whose signature is not callable is a
  // broken cross-layer fact, independent of the task lowering contract.
  if (!signature.payload.variant().is<checker::signature::CallableSignature>()) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  const auto& taskCallable =
      signature.payload.variant().get<checker::signature::CallableSignature>();
  // The task initializer shape lowers only ordinary module-level
  // functions: no method owner, receiver, raises clause, or ABI
  // modifier. A verified caller outside that contract drains here.
  if (!signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>() ||
      signature.definitionKind != identity::DefinitionKind::Function ||
      taskCallable.receiver != zc::none || taskCallable.raises != zc::none ||
      taskCallable.abi != zc::none) {
    return rejectTaskCapability();
  }
  const auto& root = signatures.roots[rootSlot];
  auto taskVisibilityMaybe = visibility(root.visibility);
  auto taskLinkageMaybe = linkage(taskCallable);
  if (taskVisibilityMaybe == zc::none || taskLinkageMaybe == zc::none ||
      root.canonicalDefinition != definition.definition || root.sourceModule != module ||
      !(signature.declarationSpan == definition.source)) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  HirVisibility taskVisibility = zc::mv(ZC_ASSERT_NONNULL(taskVisibilityMaybe));
  HirLinkage taskLinkage = ZC_ASSERT_NONNULL(taskLinkageMaybe);
  const ast::NodeId parameterListNode(
      tree.node(definition.node).payload.words[ast::kFunctionDeclParamsIdWord]);
  if (!tree.contains(parameterListNode) ||
      tree.node(parameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  const auto& parameterList = tree.node(parameterListNode);
  const ast::NodeList parameterNodes{
      parameterList.payload.words[ast::kFunctionParameterListParamsFirstWord],
      parameterList.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  if (!tree.contains(parameterNodes) || parameterNodes.size != taskCallable.parameters.size()) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  zc::Vector<HirParameter> taskParameters(taskCallable.parameters.size());
  for (size_t index = 0; index < taskCallable.parameters.size(); ++index) {
    const auto parameterNode = tree.list(parameterNodes)[index];
    const auto& parameter = taskCallable.parameters[index];
    if (!tree.contains(parameterNode) ||
        tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl ||
        parameter.hasDefault || !typeExists(parameter.type, checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto parameterSpan = compactRange(tree.node(parameterNode).range);
    if (parameterSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    taskParameters.add(HirParameter{parameter.parameter.clone(), parameter.type,
                                    ZC_ASSERT_NONNULL(parameterSpan)});
  }
  auto bodySpanMaybe = compactRange(tree.node(body.block).range);
  auto returnSpanMaybe = compactRange(tree.node(body.returnStatement).range);
  auto valueSpanMaybe = compactRange(tree.node(body.value).range);
  auto patternSpanMaybe = compactRange(tree.node(taskPatternNode).range);
  auto initializerSpanMaybe = compactRange(tree.node(taskCallNode).range);
  if (bodySpanMaybe == zc::none || returnSpanMaybe == zc::none || valueSpanMaybe == zc::none ||
      patternSpanMaybe == zc::none || initializerSpanMaybe == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  const bool isKeywordSpawn = tree.node(taskCallNode).kind == ast::SyntaxKind::SpawnExpression;
  zc::Maybe<identity::DefId> resolvedTaskCallee;
  if (isKeywordSpawn) {
    // A keyword spawn/join has no intrinsic call fact; the intrinsic
    // DefId is read from the session role registry.
    if (intrinsicRoleRegistry == nullptr) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto role =
        joinSlot != zc::none ? ast::CoreIntrinsicRole::TaskJoin : ast::CoreIntrinsicRole::TaskSpawn;
    resolvedTaskCallee = intrinsicRoleRegistry->ownerOf(role);
  } else {
    const auto callSlot = facts.calls().indexOf(taskCallNode);
    if (callSlot == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& taskInvocation =
        facts.calls().entries()[ZC_ASSERT_NONNULL(callSlot)].value.invocation;
    if (!taskInvocation.selected.variant().is<checker::checked::DirectCallable>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    resolvedTaskCallee =
        taskInvocation.selected.variant().get<checker::checked::DirectCallable>().callee;
  }
  if (resolvedTaskCallee == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  const identity::DefId taskCallee = ZC_ASSERT_NONNULL(resolvedTaskCallee);
  zc::Array<uint8_t> taskOrderingKey = definition.key.encode();
  if (joinSlot != zc::none) {
    const auto& joinFact = facts.taskJoins().entries()[ZC_ASSERT_NONNULL(joinSlot)].value;
    const auto handleId = resolvedCallableParameter(bound.bindings(), joinFact.handleNode);
    // The checker drains every non-parameter handle (a local, a nested
    // expression) before a join fact is published, so this branch is a
    // fail-closed guard rather than a production path. If a fact ever
    // names another handle kind, it is an unsupported shape, not a
    // broken fact; classify it as a capability drain.
    if (handleId == zc::none) { return rejectTaskCapability(); }
    const auto handleEntry = registries.callableParameter(ZC_ASSERT_NONNULL(handleId));
    if (handleEntry == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Carry the parameter's own declared signature type rather than the
    // join result type. Under the i64-only role contract the two are
    // equal, but this keeps the reference correct if handle width is
    // widened later. A receiver position or an out-of-range ordinal is a
    // broken fact: the caller was already proven receiver-less above.
    const auto handlePosition = ZC_ASSERT_NONNULL(handleEntry).record().position();
    const auto handleOrdinal = handlePosition.ordinal();
    if (handlePosition.kind() != identity::CallableParameterPositionKind::Ordinary ||
        handleOrdinal == zc::none ||
        ZC_ASSERT_NONNULL(handleOrdinal) >= taskCallable.parameters.size()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const identity::SemanticTypeId handleType =
        taskCallable.parameters[ZC_ASSERT_NONNULL(handleOrdinal)].type;
    HirParameterReferenceExpression handleReference{
        HirNodeId(), ZC_ASSERT_NONNULL(handleEntry).key().clone(), handleType,
        HirValueCategory::Place,
        compactRange(tree.node(joinFact.handleNode).range)
            .orDefault(ZC_ASSERT_NONNULL(initializerSpanMaybe))};
    HirTaskJoinExpression joinExpression{HirNodeId(), taskCallee, HirNodeId(), joinFact.resultType,
                                         compactSpan(joinFact.sourceSpan)};
    HirLocalBinding joinLocal{HirNodeId(),
                              hirLocalId(1),
                              joinFact.resultType,
                              HirNodeId(),
                              ZC_ASSERT_NONNULL(patternSpanMaybe),
                              ZC_ASSERT_NONNULL(initializerSpanMaybe)};
    HirLocalReferenceExpression joinLocalReference{HirNodeId(), hirLocalId(1), joinFact.resultType,
                                                   HirValueCategory::Place,
                                                   ZC_ASSERT_NONNULL(valueSpanMaybe)};
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, taskCallable.success, zc::mv(taskParameters),
        zc::none, zc::mv(taskVisibility), taskLinkage, compactSpan(definition.source),
        ZC_ASSERT_NONNULL(bodySpanMaybe), ZC_ASSERT_NONNULL(returnSpanMaybe),
        zc::mv(taskOrderingKey), body.block, body.returnStatement, body.value,
        TaskJoinInitializerReturn{zc::mv(joinExpression), zc::mv(joinLocal),
                                  zc::mv(joinLocalReference), zc::mv(handleReference)}});
    return CollectedHirFacts{};
  }
  const auto& spawnFact = facts.taskSpawns().entries()[ZC_ASSERT_NONNULL(spawnSlot)].value;
  const auto returnedLiteralSlot = facts.literals().indexOf(body.value);
  // The trailing return stays a literal in both spawn argument shapes.
  if (returnedLiteralSlot == zc::none) { return rejectTaskCapability(); }
  const auto& returnedLiteral =
      facts.literals().entries()[ZC_ASSERT_NONNULL(returnedLiteralSlot)].value;
  HirScalarLiteralExpression spawnReturned{HirNodeId(), returnedLiteral.type,
                                           returnedLiteral.literal.clone(), HirValueCategory::Value,
                                           compactSpan(returnedLiteral.sourceSpan)};
  HirTaskSpawnExpression spawnExpression{HirNodeId(),           taskCallee,
                                         spawnFact.entryCallee, HirNodeId(),
                                         spawnFact.handleType,  compactSpan(spawnFact.sourceSpan)};
  // Classify the i64 spawn argument before assigning local ordinals: a
  // callable parameter, an owner local (which adds a leading seed
  // local), or a scalar literal. The role contract pins the carrier to
  // i64 and the checker already admitted the argument fact.
  const auto argumentParamId = resolvedCallableParameter(bound.bindings(), spawnFact.argumentNode);
  const auto argumentOwnerBinding =
      argumentParamId == zc::none ? resolvedOwnerLocal(bound.bindings(), spawnFact.argumentNode)
                                  : zc::Maybe<binder::OwnerLocalBindingId>{zc::none};
  const auto argumentLiteralSlot = facts.literals().indexOf(spawnFact.argumentNode);
  const bool isOwnerLocalForm = argumentParamId == zc::none && argumentOwnerBinding != zc::none &&
                                argumentLiteralSlot == zc::none;
  if (isOwnerLocalForm != (taskIndex != 0)) return rejectTaskCapability();
  // The owner-local form numbers the seed as local 1 and the task
  // handle as local 2; every other form keeps the handle as local 1.
  const HirLocalId handleLocalId = isOwnerLocalForm ? hirLocalId(2) : hirLocalId(1);
  HirLocalBinding spawnLocal{HirNodeId(),
                             handleLocalId,
                             spawnFact.handleType,
                             HirNodeId(),
                             ZC_ASSERT_NONNULL(patternSpanMaybe),
                             ZC_ASSERT_NONNULL(initializerSpanMaybe)};
  zc::Maybe<HirScalarLiteralExpression> literalArgument;
  zc::Maybe<HirParameterReferenceExpression> parameterArgument;
  zc::Maybe<HirLocalReferenceExpression> ownerLocalArgument;
  zc::Maybe<HirLocalBinding> ownerLocalSeed;
  zc::Maybe<HirScalarLiteralExpression> ownerLocalSeedLiteral;
  if (argumentParamId != zc::none) {
    const auto argumentEntry = registries.callableParameter(ZC_ASSERT_NONNULL(argumentParamId));
    auto argumentSpanMaybe = compactRange(tree.node(spawnFact.argumentNode).range);
    if (argumentEntry == zc::none || argumentSpanMaybe == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto argumentPosition = ZC_ASSERT_NONNULL(argumentEntry).record().position();
    const auto argumentOrdinal = argumentPosition.ordinal();
    if (argumentPosition.kind() != identity::CallableParameterPositionKind::Ordinary ||
        argumentOrdinal == zc::none ||
        ZC_ASSERT_NONNULL(argumentOrdinal) >= taskCallable.parameters.size()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto argumentType = taskCallable.parameters[ZC_ASSERT_NONNULL(argumentOrdinal)].type;
    parameterArgument = HirParameterReferenceExpression{
        HirNodeId(), ZC_ASSERT_NONNULL(argumentEntry).key().clone(), argumentType,
        HirValueCategory::Place, ZC_ASSERT_NONNULL(argumentSpanMaybe)};
  } else if (isOwnerLocalForm) {
    const auto seed = taskBindingAt(tree, body, 0);
    if (seed == zc::none ||
        !referencesBinding(bound, ZC_ASSERT_NONNULL(seed).pattern, spawnFact.argumentNode)) {
      return rejectTaskCapability();
    }
    const auto seedPattern = ZC_ASSERT_NONNULL(seed).pattern;
    const auto seedInit = ZC_ASSERT_NONNULL(seed).initializer;
    const auto seedLiteralSlot = facts.literals().indexOf(seedInit);
    auto seedPatternSpan = compactRange(tree.node(seedPattern).range);
    auto seedInitSpan = compactRange(tree.node(seedInit).range);
    if (seedLiteralSlot == zc::none || seedPatternSpan == zc::none || seedInitSpan == zc::none) {
      return rejectTaskCapability();
    }
    const auto& seedLiteral = facts.literals().entries()[ZC_ASSERT_NONNULL(seedLiteralSlot)].value;
    auto argumentSpanMaybe = compactRange(tree.node(spawnFact.argumentNode).range);
    if (argumentSpanMaybe == zc::none) { return rejectTaskCapability(); }
    ownerLocalSeed = HirLocalBinding{HirNodeId(),
                                     hirLocalId(1),
                                     seedLiteral.type,
                                     HirNodeId(),
                                     ZC_ASSERT_NONNULL(seedPatternSpan),
                                     ZC_ASSERT_NONNULL(seedInitSpan)};
    ownerLocalSeedLiteral =
        HirScalarLiteralExpression{HirNodeId(), seedLiteral.type, seedLiteral.literal.clone(),
                                   HirValueCategory::Value, compactSpan(seedLiteral.sourceSpan)};
    ownerLocalArgument =
        HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), seedLiteral.type,
                                    HirValueCategory::Place, ZC_ASSERT_NONNULL(argumentSpanMaybe)};
  } else {
    if (argumentLiteralSlot == zc::none) { return rejectTaskCapability(); }
    const auto& argumentLiteral =
        facts.literals().entries()[ZC_ASSERT_NONNULL(argumentLiteralSlot)].value;
    literalArgument = HirScalarLiteralExpression{
        HirNodeId(), argumentLiteral.type, argumentLiteral.literal.clone(), HirValueCategory::Value,
        compactSpan(argumentLiteral.sourceSpan)};
  }
  pendingFunctions.add(PendingFunctionDeclaration{
      definition.definition, definition.node, taskCallable.success, zc::mv(taskParameters),
      zc::none, zc::mv(taskVisibility), taskLinkage, compactSpan(definition.source),
      ZC_ASSERT_NONNULL(bodySpanMaybe), ZC_ASSERT_NONNULL(returnSpanMaybe), zc::mv(taskOrderingKey),
      body.block, body.returnStatement, body.value,
      TaskSpawnInitializerReturn{zc::mv(spawnExpression), zc::mv(spawnLocal),
                                 zc::mv(literalArgument), zc::mv(parameterArgument),
                                 zc::mv(ownerLocalArgument), zc::mv(ownerLocalSeed),
                                 zc::mv(ownerLocalSeedLiteral), zc::mv(spawnReturned), zc::none}});
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
