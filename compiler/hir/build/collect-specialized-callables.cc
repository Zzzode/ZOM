// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

SpecializedHirFactCollection HirBuildContext::collectTaskInvocation(const CallableSite& site) {
  const auto& definition = site.definition;
  auto& shape = site.shape;
  const auto& signaturePtr = site.signature;
  const auto ordinal = site.ordinal;
  const auto rootSlot = site.rootSlot;
  const bool isMethod = site.isMethod;
  const auto& tree = bound.tree();
  // RFC 0060 R2 W6: the combined keyword-spawn plus method-join caller.
  // One owner carries both a TaskSpawn fact and a TaskJoin fact; the join
  // consumes the spawn handle owner local and the trailing return reads the
  // answer local. Detection is fact-driven and runs before the single-task
  // branch so a combined owner never routes through the one-local shape.
  {
    const auto combinedMaybe =
        ownedCombinedTaskCallNodes(tree, bound.definitions(), facts, definition.definition);
    if (combinedMaybe != zc::none) {
      const auto combinedNodes = ZC_ASSERT_NONNULL(combinedMaybe);
      const auto combinedSpawnSlot = facts.taskSpawns().indexOf(combinedNodes.spawn);
      const auto combinedJoinSlot = facts.taskJoins().indexOf(combinedNodes.join);
      const auto combinedSpawnPattern =
          letPatternForInitializer(tree, shape.body, combinedNodes.spawn);
      const auto combinedJoinPattern =
          letPatternForInitializer(tree, shape.body, combinedNodes.join);
      if (combinedSpawnSlot != zc::none && combinedJoinSlot != zc::none &&
          combinedSpawnPattern != zc::none && combinedJoinPattern != zc::none) {
        loweredTaskCalls.add(combinedNodes.spawn);
        loweredTaskCalls.add(combinedNodes.join);
        const auto rejectCombined = [&]() {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        };
        if (!ZC_ASSERT_NONNULL(signaturePtr)
                 .payload.variant()
                 .is<checker::signature::CallableSignature>()) {
          return rejectCombined();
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
            return rejectCombined();
          }
          const auto& memberScope = ZC_ASSERT_NONNULL(signaturePtr)
                                        .scope.variant()
                                        .get<checker::signature::MemberSignatureScope>();
          combinedVisibility = memberVisibility(memberScope.visibility, module);
        } else {
          if (!ZC_ASSERT_NONNULL(signaturePtr)
                   .scope.variant()
                   .is<checker::signature::ModuleDefinitionSignatureScope>() ||
              ZC_ASSERT_NONNULL(signaturePtr).definitionKind !=
                  identity::DefinitionKind::Function ||
              combinedCallable.receiver != zc::none) {
            return rejectCombined();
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
          return rejectCombined();
        }
        const auto& spawnFact =
            facts.taskSpawns().entries()[ZC_ASSERT_NONNULL(combinedSpawnSlot)].value;
        const auto& joinFact =
            facts.taskJoins().entries()[ZC_ASSERT_NONNULL(combinedJoinSlot)].value;
        // The spawn argument is one of three forms: a scalar literal, a
        // callable parameter reference, or an owner local whose seed let
        // carries the literal. The checker already admitted the argument
        // fact; this only recovers the matching HIR expression.
        const auto argumentParamId =
            resolvedCallableParameter(bound.bindings(), spawnFact.argumentNode);
        const auto argumentOwnerBinding =
            argumentParamId == zc::none
                ? resolvedOwnerLocal(bound.bindings(), spawnFact.argumentNode)
                : zc::Maybe<binder::OwnerLocalBindingId>{zc::none};
        const auto argumentLiteralSlot = facts.literals().indexOf(spawnFact.argumentNode);
        const bool isParameterForm = argumentParamId != zc::none;
        const bool isOwnerLocalForm = !isParameterForm && argumentOwnerBinding != zc::none;
        const bool isLiteralForm =
            !isParameterForm && !isOwnerLocalForm && argumentLiteralSlot != zc::none;
        if (!isParameterForm && !isOwnerLocalForm && !isLiteralForm) { return rejectCombined(); }
        const ast::NodeList combinedBodyStatements{
            tree.node(shape.body).payload.words[ast::kBlockStmtStmtsFirstWord],
            tree.node(shape.body).payload.words[ast::kBlockStmtStmtsSizeWord]};
        if (!tree.contains(combinedBodyStatements)) { return rejectCombined(); }
        zc::Maybe<ast::NodeId> seedDeclarator;
        if (isOwnerLocalForm) {
          for (const ast::NodeId statementNode : tree.list(combinedBodyStatements)) {
            auto declaratorMaybe = localDeclarator(tree, statementNode);
            if (declaratorMaybe == zc::none) { continue; }
            const ast::NodeId declaratorNode = ZC_ASSERT_NONNULL(declaratorMaybe);
            const ast::NodeId patternNode(
                tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
            if (tree.contains(patternNode) &&
                ownerLocalBindingForPattern(bound.definitions(), patternNode, tree) ==
                    argumentOwnerBinding) {
              seedDeclarator = declaratorNode;
              break;
            }
          }
          if (seedDeclarator == zc::none) { return rejectCombined(); }
        }
        zc::Maybe<HirScalarLiteralExpression> seedLiteralExpr;
        zc::Maybe<HirLocalBinding> seedLocal;
        zc::Maybe<ir::CompactSpan> seedPatternSpan;
        zc::Maybe<ir::CompactSpan> seedInitSpan;
        if (isOwnerLocalForm) {
          const ast::NodeId seedPatternNode(
              tree.node(ZC_ASSERT_NONNULL(seedDeclarator))
                  .payload.words[ast::kVariableDeclaratorPatternWord]);
          const ast::NodeId seedInitNode(tree.node(ZC_ASSERT_NONNULL(seedDeclarator))
                                             .payload.words[ast::kVariableDeclaratorInitWord]);
          const auto seedLiteralSlot = facts.literals().indexOf(seedInitNode);
          if (seedLiteralSlot == zc::none) { return rejectCombined(); }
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
        auto combinedBodySpan = compactRange(tree.node(shape.body).range);
        auto combinedReturnSpan = compactRange(tree.node(shape.returnStatement).range);
        auto combinedValueSpan = compactRange(tree.node(shape.value).range);
        auto spawnPatternSpan =
            compactRange(tree.node(ZC_ASSERT_NONNULL(combinedSpawnPattern)).range);
        auto spawnInitSpan = compactRange(tree.node(combinedNodes.spawn).range);
        auto joinPatternSpan =
            compactRange(tree.node(ZC_ASSERT_NONNULL(combinedJoinPattern)).range);
        auto joinInitSpan = compactRange(tree.node(combinedNodes.join).range);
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
          const auto argumentEntry =
              registries.callableParameter(ZC_ASSERT_NONNULL(argumentParamId));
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
              HirNodeId(), hirLocalId(1), ZC_ASSERT_NONNULL(seedLocal).type,
              HirValueCategory::Place, ZC_ASSERT_NONNULL(argumentSpan)};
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
        HirTaskSpawnExpression pendingSpawn{
            HirNodeId(), ZC_ASSERT_NONNULL(spawnCallee), spawnFact.entryCallee,
            HirNodeId(), spawnFact.handleType,           compactSpan(spawnFact.sourceSpan)};
        // The callable's own parameter list is carried into the HIR
        // declaration so a parameter-argument spawn resolves its slot.
        zc::Vector<HirParameter> combinedParameters(combinedCallable.parameters.size());
        const ast::NodeId combinedParameterListNode(
            tree.node(definition.node)
                .payload
                .words[isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord]);
        if (!tree.contains(combinedParameterListNode) ||
            tree.node(combinedParameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
          return rejectCombined();
        }
        {
          const auto& parameterList = tree.node(combinedParameterListNode);
          const ast::NodeList parameterNodes{
              parameterList.payload.words[ast::kFunctionParameterListParamsFirstWord],
              parameterList.payload.words[ast::kFunctionParameterListParamsSizeWord]};
          if (!tree.contains(parameterNodes) ||
              parameterNodes.size != combinedCallable.parameters.size()) {
            return rejectCombined();
          }
          for (size_t index = 0; index < combinedCallable.parameters.size(); ++index) {
            const auto parameterNode = tree.list(parameterNodes)[index];
            const auto& parameter = combinedCallable.parameters[index];
            if (!tree.contains(parameterNode) ||
                tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl ||
                parameter.hasDefault || !typeExists(parameter.type, checkedTypes)) {
              return rejectCombined();
            }
            auto parameterSpan = compactRange(tree.node(parameterNode).range);
            if (parameterSpan == zc::none) { return rejectCombined(); }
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
            ZC_ASSERT_NONNULL(combinedValueSpan), zc::mv(combinedOrderingKey), shape.body,
            shape.returnStatement, shape.value, zc::none,
            TaskSpawnInitializerReturn{zc::mv(pendingSpawn), zc::mv(handleLocal),
                                       zc::mv(literalArgument), zc::mv(parameterArgument),
                                       zc::mv(ownerLocalArgument), zc::mv(seedLocal),
                                       zc::mv(seedLiteralExpr), zc::none, zc::mv(joinPart)}});
        return CollectedHirFacts{};
      }
    }
  }
  // RFC 0066 G4: a task intrinsic call admitted only as the initializer of
  // one local (`let h = __zom_task_spawn(..);` / `let a =
  // __zom_task_join(..);`). Detection is purely fact-driven and independent
  // of the generic shape probe: a body whose trailing literal routes through
  // the sequential classifier (the spawn shape) loses its local-initializer
  // fields, so ownership is established from the checker task facts and the
  // enclosing executable definition, and the binding pattern is recovered
  // directly from the AST. Every non-initializer task position falls through
  // to the residual capability guard.
  const ast::NodeId taskCallNode =
      ownedTaskCallNode(tree, bound.definitions(), facts, definition.definition);
  if (tree.contains(taskCallNode)) {
    const auto joinSlot = facts.taskJoins().indexOf(taskCallNode);
    const auto spawnSlot = facts.taskSpawns().indexOf(taskCallNode);
    const auto taskPatternMaybe = letPatternForInitializer(tree, shape.body, taskCallNode);
    // A task call outside the single-local initializer position is left for
    // the residual capability guard, which drains its owner as ZOM4099.
    if (taskPatternMaybe != zc::none) {
      const ast::NodeId taskPatternNode = ZC_ASSERT_NONNULL(taskPatternMaybe);
      loweredTaskCalls.add(taskCallNode);
      // A well-formed caller the task initializer shape cannot lower is a
      // capability drain (ZOM4099), never an internal invariant: the
      // checker admitted the source, and the unsupported owner/operand
      // shape is a lowering-slice boundary rather than fact corruption.
      const auto rejectTaskCapability = [&]() {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      };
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
      auto bodySpanMaybe = compactRange(tree.node(shape.body).range);
      auto returnSpanMaybe = compactRange(tree.node(shape.returnStatement).range);
      auto valueSpanMaybe = compactRange(tree.node(shape.value).range);
      auto patternSpanMaybe = compactRange(tree.node(taskPatternNode).range);
      auto initializerSpanMaybe = compactRange(tree.node(taskCallNode).range);
      if (bodySpanMaybe == zc::none || returnSpanMaybe == zc::none || valueSpanMaybe == zc::none ||
          patternSpanMaybe == zc::none || initializerSpanMaybe == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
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
        const auto role = joinSlot != zc::none ? ast::CoreIntrinsicRole::TaskJoin
                                               : ast::CoreIntrinsicRole::TaskSpawn;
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
        HirTaskJoinExpression joinExpression{HirNodeId(), taskCallee, HirNodeId(),
                                             joinFact.resultType, compactSpan(joinFact.sourceSpan)};
        HirLocalBinding joinLocal{HirNodeId(),
                                  hirLocalId(1),
                                  joinFact.resultType,
                                  HirNodeId(),
                                  ZC_ASSERT_NONNULL(patternSpanMaybe),
                                  ZC_ASSERT_NONNULL(initializerSpanMaybe)};
        HirLocalReferenceExpression joinLocalReference{HirNodeId(), hirLocalId(1),
                                                       joinFact.resultType, HirValueCategory::Place,
                                                       ZC_ASSERT_NONNULL(valueSpanMaybe)};
        pendingFunctions.add(PendingFunctionDeclaration{
            definition.definition, definition.node, taskCallable.success, zc::mv(taskParameters),
            zc::none, zc::mv(taskVisibility), taskLinkage, compactSpan(definition.source),
            ZC_ASSERT_NONNULL(bodySpanMaybe), ZC_ASSERT_NONNULL(returnSpanMaybe),
            ZC_ASSERT_NONNULL(valueSpanMaybe), zc::mv(taskOrderingKey), shape.body,
            shape.returnStatement, shape.value, zc::none,
            TaskJoinInitializerReturn{zc::mv(joinExpression), zc::mv(joinLocal),
                                      zc::mv(joinLocalReference), zc::mv(handleReference)}});
        return CollectedHirFacts{};
      }
      const auto& spawnFact = facts.taskSpawns().entries()[ZC_ASSERT_NONNULL(spawnSlot)].value;
      const auto returnedLiteralSlot = facts.literals().indexOf(shape.value);
      // The trailing return stays a literal in both spawn argument shapes.
      if (returnedLiteralSlot == zc::none) { return rejectTaskCapability(); }
      const auto& returnedLiteral =
          facts.literals().entries()[ZC_ASSERT_NONNULL(returnedLiteralSlot)].value;
      HirScalarLiteralExpression spawnReturned{
          HirNodeId(), returnedLiteral.type, returnedLiteral.literal.clone(),
          HirValueCategory::Value, compactSpan(returnedLiteral.sourceSpan)};
      HirTaskSpawnExpression spawnExpression{
          HirNodeId(), taskCallee,           spawnFact.entryCallee,
          HirNodeId(), spawnFact.handleType, compactSpan(spawnFact.sourceSpan)};
      // Classify the i64 spawn argument before assigning local ordinals: a
      // callable parameter, an owner local (which adds a leading seed
      // local), or a scalar literal. The role contract pins the carrier to
      // i64 and the checker already admitted the argument fact.
      const auto argumentParamId =
          resolvedCallableParameter(bound.bindings(), spawnFact.argumentNode);
      const auto argumentOwnerBinding =
          argumentParamId == zc::none ? resolvedOwnerLocal(bound.bindings(), spawnFact.argumentNode)
                                      : zc::Maybe<binder::OwnerLocalBindingId>{zc::none};
      const auto argumentLiteralSlot = facts.literals().indexOf(spawnFact.argumentNode);
      const bool isOwnerLocalForm = argumentParamId == zc::none &&
                                    argumentOwnerBinding != zc::none &&
                                    argumentLiteralSlot == zc::none;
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
        // Recover the seed let binding in the body whose owner-local
        // binding matches the argument, then require a literal initializer.
        const ast::NodeList bodyStatements{
            tree.node(shape.body).payload.words[ast::kBlockStmtStmtsFirstWord],
            tree.node(shape.body).payload.words[ast::kBlockStmtStmtsSizeWord]};
        if (!tree.contains(bodyStatements)) { return rejectTaskCapability(); }
        zc::Maybe<ast::NodeId> seedDeclarator;
        for (const ast::NodeId statement : tree.list(bodyStatements)) {
          auto declaratorMaybe = localDeclarator(tree, statement);
          if (declaratorMaybe == zc::none) { continue; }
          const ast::NodeId declarator = ZC_ASSERT_NONNULL(declaratorMaybe);
          const ast::NodeId pattern(
              tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
          // A pattern node binds through the inventory helper rather than
          // the expression-oriented owner-local resolver.
          if (tree.contains(pattern) && ownerLocalBindingForPattern(bound.definitions(), pattern,
                                                                    tree) == argumentOwnerBinding) {
            seedDeclarator = declarator;
            break;
          }
        }
        if (seedDeclarator == zc::none) { return rejectTaskCapability(); }
        const ast::NodeId seedPattern(tree.node(ZC_ASSERT_NONNULL(seedDeclarator))
                                          .payload.words[ast::kVariableDeclaratorPatternWord]);
        const ast::NodeId seedInit(tree.node(ZC_ASSERT_NONNULL(seedDeclarator))
                                       .payload.words[ast::kVariableDeclaratorInitWord]);
        const auto seedLiteralSlot = facts.literals().indexOf(seedInit);
        auto seedPatternSpan = compactRange(tree.node(seedPattern).range);
        auto seedInitSpan = compactRange(tree.node(seedInit).range);
        if (seedLiteralSlot == zc::none || seedPatternSpan == zc::none ||
            seedInitSpan == zc::none) {
          return rejectTaskCapability();
        }
        const auto& seedLiteral =
            facts.literals().entries()[ZC_ASSERT_NONNULL(seedLiteralSlot)].value;
        auto argumentSpanMaybe = compactRange(tree.node(spawnFact.argumentNode).range);
        if (argumentSpanMaybe == zc::none) { return rejectTaskCapability(); }
        ownerLocalSeed = HirLocalBinding{HirNodeId(),
                                         hirLocalId(1),
                                         seedLiteral.type,
                                         HirNodeId(),
                                         ZC_ASSERT_NONNULL(seedPatternSpan),
                                         ZC_ASSERT_NONNULL(seedInitSpan)};
        ownerLocalSeedLiteral = HirScalarLiteralExpression{
            HirNodeId(), seedLiteral.type, seedLiteral.literal.clone(), HirValueCategory::Value,
            compactSpan(seedLiteral.sourceSpan)};
        ownerLocalArgument = HirLocalReferenceExpression{HirNodeId(), hirLocalId(1),
                                                         seedLiteral.type, HirValueCategory::Place,
                                                         ZC_ASSERT_NONNULL(argumentSpanMaybe)};
      } else {
        if (argumentLiteralSlot == zc::none) { return rejectTaskCapability(); }
        const auto& argumentLiteral =
            facts.literals().entries()[ZC_ASSERT_NONNULL(argumentLiteralSlot)].value;
        literalArgument = HirScalarLiteralExpression{
            HirNodeId(), argumentLiteral.type, argumentLiteral.literal.clone(),
            HirValueCategory::Value, compactSpan(argumentLiteral.sourceSpan)};
      }
      pendingFunctions.add(PendingFunctionDeclaration{
          definition.definition, definition.node, taskCallable.success, zc::mv(taskParameters),
          zc::none, zc::mv(taskVisibility), taskLinkage, compactSpan(definition.source),
          ZC_ASSERT_NONNULL(bodySpanMaybe), ZC_ASSERT_NONNULL(returnSpanMaybe),
          ZC_ASSERT_NONNULL(valueSpanMaybe), zc::mv(taskOrderingKey), shape.body,
          shape.returnStatement, shape.value, zc::none,
          TaskSpawnInitializerReturn{
              zc::mv(spawnExpression), zc::mv(spawnLocal), zc::mv(literalArgument),
              zc::mv(parameterArgument), zc::mv(ownerLocalArgument), zc::mv(ownerLocalSeed),
              zc::mv(ownerLocalSeedLiteral), zc::mv(spawnReturned), zc::none}});
      return CollectedHirFacts{};
    }
  }
  return InapplicableHirShape{};
}

SpecializedHirFactCollection HirBuildContext::collectClosureInvocation(const CallableSite& site) {
  const auto& definition = site.definition;
  auto& shape = site.shape;
  const auto& signaturePtr = site.signature;
  const auto ordinal = site.ordinal;
  const auto rootSlot = site.rootSlot;
  const auto& tree = bound.tree();
  if (shape.returnsCapturingClosureAliasCall) {
    // RFC 0058 B1/B2: one or two leading `let x: T = <lit>;` locals, then
    // `let f = fn() -> T { .. }; return f();`. The caller lowers like the
    // scalar-local call family (N literal-initialized locals, one direct
    // call passing locals 1..N), except the callee is the closure DefId and
    // every argument is implicit: the source call and checker call fact
    // both carry zero arguments. The verified capture facts are the sole
    // admission gate; their canonical order (owner-local declaration
    // preorder) fixes both local and implicit-argument order.
    const auto rejectCapturing = [&]() {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    };
    const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
    if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
        !signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    if (callable.parameters.size() != 0 || callable.receiver != zc::none ||
        callable.raises != zc::none || callable.abi != zc::none) {
      return rejectCapturing();
    }
    const auto& root = signatures.roots[rootSlot];
    auto functionVisibility = visibility(root.visibility);
    auto functionLinkage = linkage(callable);
    if (functionVisibility == zc::none || functionLinkage == zc::none ||
        signature.definitionKind != identity::DefinitionKind::Function ||
        root.canonicalDefinition != definition.definition || root.sourceModule != module ||
        !(signature.declarationSpan == definition.source)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Resolve the closure rail row for the alias initializer.
    const binder::MaterializedClosureDefinitionEntry* closureRow = nullptr;
    for (const auto& closure : bound.definitions().closureDefinitions()) {
      if (closure.node == shape.closureAliasInitializer) {
        closureRow = &closure;
        break;
      }
    }
    if (closureRow == nullptr) { return rejectCapturing(); }
    const auto closureDefId = closureRow->definition;
    if (resolvedDefinition(
            bound.bindings(),
            ast::NodeId(tree.node(shape.value).payload.words[ast::kCallExpressionCalleeWord])) !=
        zc::none) {
      return rejectCapturing();
    }
    const ast::NodeId calleeNode(
        tree.node(shape.value).payload.words[ast::kCallExpressionCalleeWord]);
    if (resolveClosureAliasCallee(tree, bound.definitions(), bound.bindings(), calleeNode) !=
        closureDefId) {
      return rejectCapturing();
    }
    // One or two verified Copy captures for this closure, in canonical
    // environment order (owner-local declaration preorder).
    auto orderedFacts = sortedClosureCaptureFacts(facts.captures(), closureRow->closureKey);
    if (orderedFacts.size() < 1 || orderedFacts.size() > 2 ||
        orderedFacts.size() != shape.capturedLocals.size()) {
      return rejectCapturing();
    }
    for (const auto* captureFact : orderedFacts) {
      if (captureFact->mode != checker::checked::CaptureMode::Copy ||
          captureFact->origin != checker::checked::CaptureOrigin::Inferred ||
          captureFact->capturedType != callable.success) {
        return rejectCapturing();
      }
    }
    // Exact-set reconciliation: each capture fact names one distinct
    // leading local, and every leading local is named exactly once. The
    // fact's canonical order then fixes local ordinal and implicit
    // argument order.
    zc::Vector<binder::OwnerLocalBindingId> leadingBindings;
    for (const auto& capturedLocal : shape.capturedLocals) {
      auto capturedBinding =
          ownerLocalBindingForPattern(bound.definitions(), capturedLocal.pattern, tree);
      if (capturedBinding == zc::none) { return rejectCapturing(); }
      leadingBindings.add(ZC_ASSERT_NONNULL(capturedBinding));
    }
    zc::Vector<size_t> factLocalSlots;
    for (const auto* captureFact : orderedFacts) {
      const auto factBinding =
          captureFact->target.value().get<binder::OwnerLocalBindingTarget>().binding;
      zc::Maybe<size_t> matchedSlot;
      for (size_t index = 0; index < leadingBindings.size(); ++index) {
        if (leadingBindings[index] != factBinding) { continue; }
        if (matchedSlot != zc::none) { return rejectCapturing(); }
        matchedSlot = index;
      }
      if (matchedSlot == zc::none) { return rejectCapturing(); }
      size_t slot = 0;
      ZC_IF_SOME(value, matchedSlot) { slot = value; }
      for (const auto existing : factLocalSlots) {
        if (existing == slot) { return rejectCapturing(); }
      }
      factLocalSlots.add(slot);
    }
    // Each leading local's initializer is a scalar literal fact of the
    // matching capture's scalar type.
    struct ResolvedCapturedLocal {
      ast::NodeId pattern;
      ast::NodeId initializer;
      identity::SemanticTypeId type;
      checker::checked::CanonicalConstValue literal;
      ir::CompactSpan patternSpan;
      ir::CompactSpan initializerSpan;
    };
    zc::Vector<ResolvedCapturedLocal> resolvedLocals;
    for (const auto* captureFact : orderedFacts) {
      const size_t slot = factLocalSlots[resolvedLocals.size()];
      const auto& capturedLocal = shape.capturedLocals[slot];
      auto literalIndex = facts.literals().indexOf(capturedLocal.initializer);
      if (literalIndex == zc::none) { return rejectCapturing(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      if (literalFact.node != capturedLocal.initializer ||
          literalFact.type != captureFact->capturedType) {
        return rejectCapturing();
      }
      auto patternSpan = compactRange(tree.node(capturedLocal.pattern).range);
      auto initializerSpan = compactRange(tree.node(capturedLocal.initializer).range);
      if (patternSpan == zc::none || initializerSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      resolvedLocals.add(ResolvedCapturedLocal{
          capturedLocal.pattern, capturedLocal.initializer, captureFact->capturedType,
          literalFact.literal.clone(), ZC_ASSERT_NONNULL(patternSpan),
          ZC_ASSERT_NONNULL(initializerSpan)});
    }
    // The checker call fact targets the closure directly and carries no
    // source arguments.
    auto checkedCallIndex = facts.calls().indexOf(shape.value);
    if (checkedCallIndex == zc::none) { return rejectCapturing(); }
    size_t checkedCallSlot = 0;
    ZC_IF_SOME(value, checkedCallIndex) { checkedCallSlot = value; }
    const auto& invocation = facts.calls().entries()[checkedCallSlot].value.invocation;
    if (!invocation.selected.variant().is<checker::checked::DirectCallable>() ||
        invocation.selected.variant().get<checker::checked::DirectCallable>().callee !=
            closureDefId ||
        invocation.arguments.size() != 0 || invocation.receiver != zc::none ||
        invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
        invocation.successType != callable.success || invocation.resultType != callable.success) {
      return rejectCapturing();
    }
    auto bodySpan = compactRange(tree.node(shape.body).range);
    auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
    auto callSpan = compactRange(tree.node(shape.value).range);
    if (bodySpan == zc::none || returnSpan == zc::none || callSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    // One implicit by-value argument per captured local, passing caller
    // local 1..N in canonical environment order.
    zc::Vector<HirDirectCallArgument> callArguments;
    zc::Vector<CapturingClosureAliasCallReturn::CapturedLocal> pendingLocals;
    for (size_t index = 0; index < resolvedLocals.size(); ++index) {
      const auto& resolved = resolvedLocals[index];
      zc::Maybe<checker::checked::CanonicalConstValue> noValue;
      zc::Maybe<identity::CallableParameterKey> noParameter;
      zc::Maybe<HirLocalId> argumentLocal = hirLocalId(index + 1);
      zc::Maybe<identity::DefId> noField;
      zc::Maybe<checker::PrimitiveOperation> noComparison;
      callArguments.add(HirDirectCallArgument{resolved.type, zc::mv(noValue), zc::mv(noParameter),
                                              zc::mv(argumentLocal), zc::mv(noField),
                                              zc::mv(noComparison), resolved.patternSpan});
      pendingLocals.add(CapturingClosureAliasCallReturn::CapturedLocal{
          HirLocalBinding{HirNodeId(), hirLocalId(index + 1), resolved.type, HirNodeId(),
                          resolved.patternSpan, resolved.initializerSpan},
          resolved.literal.clone()});
    }
    HirDirectCallExpression call{HirNodeId(),
                                 closureDefId,
                                 invocation.calleeType,
                                 callable.success,
                                 zc::mv(callArguments),
                                 zc::none,
                                 zc::none,
                                 ZC_ASSERT_NONNULL(callSpan)};
    zc::Array<uint8_t> orderingKey = definition.key.encode();
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition,
        definition.node,
        callable.success,
        {},
        zc::none,
        zc::mv(ZC_ASSERT_NONNULL(functionVisibility)),
        ZC_ASSERT_NONNULL(functionLinkage),
        compactSpan(definition.source),
        ZC_ASSERT_NONNULL(bodySpan),
        ZC_ASSERT_NONNULL(returnSpan),
        ZC_ASSERT_NONNULL(callSpan),
        zc::mv(orderingKey),
        shape.body,
        shape.returnStatement,
        shape.value,
        zc::none,
        CapturingClosureAliasCallReturn{zc::mv(call), zc::mv(pendingLocals)}});
    return CollectedHirFacts{};
  }
  if (shape.returnsClosureValueCall) {
    // RFC 0057 slice 1b value carrier: `let f = fn(..) { .. }; let g = f;
    // ...; return g(42);`. The origin local holds the closure address, each
    // middle local copies the previous pointer slot, and the trailing call
    // invokes the closure through the final slot. The checker call fact
    // already targets the anonymous closure definition through the alias
    // chain; HIR materializes the address/copy/indirect-call value path.
    const auto rejectValueCall = [&]() {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    };
    const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
    if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
        !signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    if (callable.parameters.size() != 0 || callable.receiver != zc::none ||
        callable.raises != zc::none || callable.abi != zc::none) {
      return rejectValueCall();
    }
    const auto& root = signatures.roots[rootSlot];
    auto functionVisibility = visibility(root.visibility);
    auto functionLinkage = linkage(callable);
    if (functionVisibility == zc::none || functionLinkage == zc::none ||
        signature.definitionKind != identity::DefinitionKind::Function ||
        root.canonicalDefinition != definition.definition || root.sourceModule != module ||
        !(signature.declarationSpan == definition.source)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Resolve the closure rail row for the origin initializer.
    const binder::MaterializedClosureDefinitionEntry* closureRow = nullptr;
    for (const auto& closure : bound.definitions().closureDefinitions()) {
      if (closure.node == shape.closureAliasInitializer) {
        closureRow = &closure;
        break;
      }
    }
    if (closureRow == nullptr) { return rejectValueCall(); }
    const auto closureDefId = closureRow->definition;
    // Reconcile the copy chain with binder owner-local metadata: each copy
    // pattern binds one distinct owner local whose initializer identifier
    // resolves to the previous pattern's local, starting at the origin.
    auto originBinding =
        ownerLocalBindingForPattern(bound.definitions(), shape.closureAliasPattern, tree);
    if (originBinding == zc::none) { return rejectValueCall(); }
    zc::Vector<binder::OwnerLocalBindingId> chainBindings;
    chainBindings.add(ZC_ASSERT_NONNULL(originBinding));
    for (const auto& copy : shape.closureValueCopies) {
      auto copyBinding = ownerLocalBindingForPattern(bound.definitions(), copy.pattern, tree);
      if (copyBinding == zc::none) { return rejectValueCall(); }
      for (const auto existing : chainBindings) {
        if (existing == ZC_ASSERT_NONNULL(copyBinding)) { return rejectValueCall(); }
      }
      auto initializerBinding = resolvedOwnerLocal(bound.bindings(), copy.initializer);
      if (initializerBinding == zc::none ||
          ZC_ASSERT_NONNULL(initializerBinding) != chainBindings[chainBindings.size() - 1]) {
        return rejectValueCall();
      }
      chainBindings.add(ZC_ASSERT_NONNULL(copyBinding));
    }
    const ast::NodeId callNode(shape.value);
    if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
      return rejectValueCall();
    }
    const ast::NodeId calleeNode(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList callTypeArguments{
        tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsFirstWord],
        tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList callArguments{
        tree.node(callNode).payload.words[ast::kCallExpressionArgsFirstWord],
        tree.node(callNode).payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(callTypeArguments) || !callTypeArguments.empty() ||
        !tree.contains(callArguments) || callArguments.size > kMaxClosureValueCallArguments) {
      return rejectValueCall();
    }
    {
      auto calleeBinding = resolvedOwnerLocal(bound.bindings(), calleeNode);
      if (calleeBinding == zc::none ||
          ZC_ASSERT_NONNULL(calleeBinding) != chainBindings[chainBindings.size() - 1]) {
        return rejectValueCall();
      }
    }
    zc::Vector<ast::NodeId> argumentNodes;
    for (size_t argumentIndex = 0; argumentIndex < callArguments.size; ++argumentIndex) {
      const ast::NodeId argumentNode = tree.list(callArguments)[argumentIndex];
      if (!tree.contains(argumentNode) || !isScalarLiteral(tree.node(argumentNode).kind)) {
        return rejectValueCall();
      }
      argumentNodes.add(argumentNode);
    }
    auto calleeTypeIndex = facts.nodeTypes().indexOf(calleeNode);
    auto checkedCallIndex = facts.calls().indexOf(callNode);
    auto callKey = checkedNodeKey(tree, callNode);
    zc::Vector<size_t> literalSlots;
    zc::Vector<identity::SemanticTypeId> argumentTypes;
    for (const auto argumentNode : argumentNodes) {
      auto argumentTypeIndex = facts.nodeTypes().indexOf(argumentNode);
      auto literalFactIndex = facts.literals().indexOf(argumentNode);
      auto argumentKey = checkedNodeKey(tree, argumentNode);
      if (argumentTypeIndex == zc::none || literalFactIndex == zc::none ||
          argumentKey == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t argumentTypeSlot = 0;
      size_t literalSlot = 0;
      ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
      ZC_IF_SOME(value, literalFactIndex) { literalSlot = value; }
      literalSlots.add(literalSlot);
      argumentTypes.add(facts.nodeTypes().entries()[argumentTypeSlot].value);
    }
    if (calleeTypeIndex == zc::none || checkedCallIndex == zc::none || callKey == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t calleeTypeSlot = 0;
    size_t checkedCallSlot = 0;
    ZC_IF_SOME(value, calleeTypeIndex) { calleeTypeSlot = value; }
    ZC_IF_SOME(value, checkedCallIndex) { checkedCallSlot = value; }
    const auto& invocation = facts.calls().entries()[checkedCallSlot].value.invocation;
    const auto& selected = invocation.selected.variant();
    auto dispatchIndex = findDispatchFact(ZC_ASSERT_NONNULL(callKey));
    if (dispatchIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t dispatchSlot = 0;
    ZC_IF_SOME(value, dispatchIndex) { dispatchSlot = value; }
    const auto& dispatch = dispatchRows[dispatchSlot];
    const auto& target = dispatch.fact.target.variant();
    const auto& transform = dispatch.fact.resultTransform.variant();
    if (!selected.is<checker::checked::DirectCallable>() ||
        selected.get<checker::checked::DirectCallable>().callee != closureDefId ||
        invocation.calleeType != facts.nodeTypes().entries()[calleeTypeSlot].value ||
        invocation.successType != callable.success || invocation.resultType != callable.success ||
        invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
        invocation.receiverAdjustment != zc::none ||
        invocation.arguments.size() != argumentNodes.size() ||
        invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
        invocation.raises != zc::none || !target.is<checker::dispatch::DirectTarget>() ||
        target.get<checker::dispatch::DirectTarget>().callee != closureDefId ||
        !transform.is<checker::dispatch::IdentityResultTransform>() ||
        dispatch.fact.receiver != zc::none ||
        dispatch.fact.arguments.size() != argumentNodes.size() ||
        dispatch.fact.successType != callable.success ||
        dispatch.fact.resultType != callable.success || dispatch.fact.substitutions != zc::none ||
        dispatch.fact.witnesses != zc::none || dispatch.fact.raises != zc::none ||
        !typeExists(invocation.calleeType, checkedTypes)) {
      return rejectValueCall();
    }
    for (size_t argumentIndex = 0; argumentIndex < argumentNodes.size(); ++argumentIndex) {
      const ast::NodeId argumentNode = argumentNodes[argumentIndex];
      const auto argumentType = argumentTypes[argumentIndex];
      const auto& checkedArgument = invocation.arguments[argumentIndex];
      const auto& dispatchArgument = dispatch.fact.arguments[argumentIndex];
      auto argumentKey = checkedNodeKey(tree, argumentNode);
      const auto& literalFact = facts.literals().entries()[literalSlots[argumentIndex]].value;
      if (checkedArgument.sourceNode != argumentNode ||
          checkedArgument.sourceType != argumentType ||
          checkedArgument.parameterType != argumentType || checkedArgument.adjustment != zc::none ||
          !sameNodeKey(dispatchArgument.sourceNode, ZC_ASSERT_NONNULL(argumentKey)) ||
          dispatchArgument.sourceType != argumentType ||
          dispatchArgument.parameterType != argumentType ||
          dispatchArgument.adjustment != zc::none || literalFact.node != argumentNode ||
          literalFact.type != argumentType || !isI32SemanticType(checkedTypes, argumentType)) {
        return rejectValueCall();
      }
    }
    auto bodySpan = compactRange(tree.node(shape.body).range);
    auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
    auto callSpan = compactRange(tree.node(callNode).range);
    auto calleeSpan = compactRange(tree.node(calleeNode).range);
    auto closureSpan = compactRange(tree.node(shape.closureAliasInitializer).range);
    auto originPatternSpan = compactRange(tree.node(shape.closureAliasPattern).range);
    if (bodySpan == zc::none || returnSpan == zc::none || callSpan == zc::none ||
        calleeSpan == zc::none || closureSpan == zc::none || originPatternSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const auto functionType = invocation.calleeType;
    zc::Vector<ClosureValueCallReturn::AliasLocal> pendingAliases;
    for (size_t index = 0; index < shape.closureValueCopies.size(); ++index) {
      const auto& copy = shape.closureValueCopies[index];
      auto patternSpan = compactRange(tree.node(copy.pattern).range);
      auto initializerSpan = compactRange(tree.node(copy.initializer).range);
      if (patternSpan == zc::none || initializerSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      pendingAliases.add(ClosureValueCallReturn::AliasLocal{
          HirLocalBinding{HirNodeId(), hirLocalId(index + 2), functionType, HirNodeId(),
                          ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan)},
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(index + 1), functionType,
                                      HirValueCategory::Place,
                                      ZC_ASSERT_NONNULL(initializerSpan)}});
    }
    zc::Vector<HirDirectCallArgument> pendingArguments;
    for (size_t argumentIndex = 0; argumentIndex < argumentNodes.size(); ++argumentIndex) {
      auto argumentSpan = compactRange(tree.node(argumentNodes[argumentIndex]).range);
      if (argumentSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      const auto& literalFact = facts.literals().entries()[literalSlots[argumentIndex]].value;
      pendingArguments.add(
          HirDirectCallArgument{argumentTypes[argumentIndex], literalFact.literal.clone(), zc::none,
                                zc::none, zc::none, zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
    }
    auto pendingOriginBinding = HirLocalBinding{HirNodeId(),
                                                hirLocalId(1),
                                                functionType,
                                                HirNodeId(),
                                                ZC_ASSERT_NONNULL(originPatternSpan),
                                                ZC_ASSERT_NONNULL(closureSpan)};
    auto pendingClosureAddress = HirClosureAddressExpression{
        HirNodeId(), closureDefId, functionType, ZC_ASSERT_NONNULL(closureSpan)};
    const HirLocalId finalSlot = hirLocalId(chainBindings.size());
    auto pendingFunctionReference =
        HirLocalReferenceExpression{HirNodeId(), finalSlot, functionType, HirValueCategory::Place,
                                    ZC_ASSERT_NONNULL(calleeSpan)};
    auto pendingCall = HirIndirectCallExpression{HirNodeId(),
                                                 HirNodeId(),
                                                 closureDefId,
                                                 callable.success,
                                                 zc::mv(pendingArguments),
                                                 ZC_ASSERT_NONNULL(callSpan)};
    zc::Array<uint8_t> orderingKey = definition.key.encode();
    pendingFunctions.add(
        PendingFunctionDeclaration{definition.definition,
                                   definition.node,
                                   callable.success,
                                   {},
                                   zc::none,
                                   zc::mv(ZC_ASSERT_NONNULL(functionVisibility)),
                                   ZC_ASSERT_NONNULL(functionLinkage),
                                   compactSpan(definition.source),
                                   ZC_ASSERT_NONNULL(bodySpan),
                                   ZC_ASSERT_NONNULL(returnSpan),
                                   ZC_ASSERT_NONNULL(callSpan),
                                   zc::mv(orderingKey),
                                   shape.body,
                                   shape.returnStatement,
                                   shape.value,
                                   zc::none,
                                   ClosureValueCallReturn{{},
                                                          zc::mv(pendingOriginBinding),
                                                          zc::mv(pendingClosureAddress),
                                                          zc::mv(pendingAliases),
                                                          zc::mv(pendingFunctionReference),
                                                          zc::mv(pendingCall)}});
    return CollectedHirFacts{};
  }
  if (shape.returnsCapturingClosureValueCall) {
    // RFC 0057 slice 2 captured-value carrier: `let x: T = <lit>;
    // let f = fn() -> T { return x; }; let g = f; return g();`. The leading
    // captured locals become by-value environment arguments of the
    // indirect call; the pointer chain materializes the closure address
    // and copies exactly like the non-capturing value path. The source
    // call and checker call fact carry zero arguments; the verified
    // capture facts are the sole admission gate and fix environment order.
    const auto rejectCapturedValue = [&]() {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    };
    const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
    if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
        !signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    // The entry signature carries zero parameters; the declared-parameter
    // count and mixed-form decision come from the closure's own signature,
    // resolved from the closure definition below.
    if (callable.parameters.size() != 0 || callable.receiver != zc::none ||
        callable.raises != zc::none || callable.abi != zc::none) {
      return rejectCapturedValue();
    }
    const auto& root = signatures.roots[rootSlot];
    auto functionVisibility = visibility(root.visibility);
    auto functionLinkage = linkage(callable);
    if (functionVisibility == zc::none || functionLinkage == zc::none ||
        signature.definitionKind != identity::DefinitionKind::Function ||
        root.canonicalDefinition != definition.definition || root.sourceModule != module ||
        !(signature.declarationSpan == definition.source)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const binder::MaterializedClosureDefinitionEntry* closureRow = nullptr;
    for (const auto& closure : bound.definitions().closureDefinitions()) {
      if (closure.node == shape.closureAliasInitializer) {
        closureRow = &closure;
        break;
      }
    }
    if (closureRow == nullptr) { return rejectCapturedValue(); }
    const auto closureDefId = closureRow->definition;
    // The mixed form derives from the closure's own published signature:
    // exactly one declared by-value i32 parameter plus the captured
    // environment. The checker call fact carries only the declared source
    // arguments, so declaredArgumentCount follows the closure signature.
    const auto closureSignatureRow = lookupSignature(closureDefId);
    if (closureSignatureRow == zc::none || !ZC_ASSERT_NONNULL(closureSignatureRow)
                                                .payload.variant()
                                                .is<checker::signature::CallableSignature>()) {
      return rejectCapturedValue();
    }
    const auto& closureCallable = ZC_ASSERT_NONNULL(closureSignatureRow)
                                      .payload.variant()
                                      .get<checker::signature::CallableSignature>();
    if (closureCallable.parameters.size() > 1 || closureCallable.receiver != zc::none ||
        closureCallable.raises != zc::none || closureCallable.abi != zc::none ||
        closureCallable.success != callable.success) {
      return rejectCapturedValue();
    }
    const bool mixedParameterCapture = closureCallable.parameters.size() == 1;
    if (mixedParameterCapture) {
      const auto& declaredParameter = closureCallable.parameters[0];
      if (declaredParameter.mode != checker::signature::ParameterMode::Value ||
          declaredParameter.type != callable.success ||
          !isI32SemanticType(checkedTypes, declaredParameter.type)) {
        return rejectCapturedValue();
      }
    }
    const size_t declaredArgumentCount = closureCallable.parameters.size();
    // One or two verified Copy captures in canonical environment order.
    auto orderedFacts = sortedClosureCaptureFacts(facts.captures(), closureRow->closureKey);
    if (orderedFacts.size() < 1 || orderedFacts.size() > 2 ||
        orderedFacts.size() != shape.capturedLocals.size()) {
      return rejectCapturedValue();
    }
    // The mixed one-parameter form combines its single declared parameter
    // with exactly one captured slot.
    if (mixedParameterCapture && orderedFacts.size() != 1) { return rejectCapturedValue(); }
    for (const auto* captureFact : orderedFacts) {
      if (captureFact->mode != checker::checked::CaptureMode::Copy ||
          captureFact->origin != checker::checked::CaptureOrigin::Inferred ||
          captureFact->capturedType != callable.success) {
        return rejectCapturedValue();
      }
    }
    // Exact-set reconciliation of capture facts against the leading locals.
    zc::Vector<binder::OwnerLocalBindingId> leadingBindings;
    for (const auto& capturedLocal : shape.capturedLocals) {
      auto capturedBinding =
          ownerLocalBindingForPattern(bound.definitions(), capturedLocal.pattern, tree);
      if (capturedBinding == zc::none) { return rejectCapturedValue(); }
      leadingBindings.add(ZC_ASSERT_NONNULL(capturedBinding));
    }
    zc::Vector<size_t> factLocalSlots;
    for (const auto* captureFact : orderedFacts) {
      const auto factBinding =
          captureFact->target.value().get<binder::OwnerLocalBindingTarget>().binding;
      zc::Maybe<size_t> matchedSlot;
      for (size_t index = 0; index < leadingBindings.size(); ++index) {
        if (leadingBindings[index] != factBinding) { continue; }
        if (matchedSlot != zc::none) { return rejectCapturedValue(); }
        matchedSlot = index;
      }
      if (matchedSlot == zc::none) { return rejectCapturedValue(); }
      size_t slot = 0;
      ZC_IF_SOME(value, matchedSlot) { slot = value; }
      for (const auto existing : factLocalSlots) {
        if (existing == slot) { return rejectCapturedValue(); }
      }
      factLocalSlots.add(slot);
    }
    // Resolve the pointer chain bindings exactly like the non-capturing
    // value path; pointer slots follow the captured locals.
    auto originBinding =
        ownerLocalBindingForPattern(bound.definitions(), shape.closureAliasPattern, tree);
    if (originBinding == zc::none) { return rejectCapturedValue(); }
    zc::Vector<binder::OwnerLocalBindingId> chainBindings;
    chainBindings.add(ZC_ASSERT_NONNULL(originBinding));
    for (const auto& copy : shape.closureValueCopies) {
      auto copyBinding = ownerLocalBindingForPattern(bound.definitions(), copy.pattern, tree);
      if (copyBinding == zc::none) { return rejectCapturedValue(); }
      for (const auto existing : chainBindings) {
        if (existing == ZC_ASSERT_NONNULL(copyBinding)) { return rejectCapturedValue(); }
      }
      auto copyInitializerBinding = resolvedOwnerLocal(bound.bindings(), copy.initializer);
      if (copyInitializerBinding == zc::none ||
          ZC_ASSERT_NONNULL(copyInitializerBinding) != chainBindings[chainBindings.size() - 1]) {
        return rejectCapturedValue();
      }
      chainBindings.add(ZC_ASSERT_NONNULL(copyBinding));
    }
    const size_t capturedCount = orderedFacts.size();
    const ast::NodeId callNode(shape.value);
    const ast::NodeId calleeNode(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList callTypeArguments{
        tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsFirstWord],
        tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList callArguments{
        tree.node(callNode).payload.words[ast::kCallExpressionArgsFirstWord],
        tree.node(callNode).payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(callTypeArguments) || !callTypeArguments.empty() ||
        !tree.contains(callArguments) || callArguments.size != declaredArgumentCount ||
        shape.closureValueCallArguments.size() != declaredArgumentCount) {
      return rejectCapturedValue();
    }
    {
      auto calleeBinding = resolvedOwnerLocal(bound.bindings(), calleeNode);
      if (calleeBinding == zc::none ||
          ZC_ASSERT_NONNULL(calleeBinding) != chainBindings[chainBindings.size() - 1]) {
        return rejectCapturedValue();
      }
    }
    auto calleeTypeIndex = facts.nodeTypes().indexOf(calleeNode);
    auto checkedCallIndex = facts.calls().indexOf(callNode);
    auto callKey = checkedNodeKey(tree, callNode);
    if (calleeTypeIndex == zc::none || checkedCallIndex == zc::none || callKey == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t calleeTypeSlot = 0;
    size_t checkedCallSlot = 0;
    ZC_IF_SOME(value, calleeTypeIndex) { calleeTypeSlot = value; }
    ZC_IF_SOME(value, checkedCallIndex) { checkedCallSlot = value; }
    const auto& invocation = facts.calls().entries()[checkedCallSlot].value.invocation;
    const auto& selected = invocation.selected.variant();
    if (facts.nodeTypes().entries()[calleeTypeSlot].value != invocation.calleeType ||
        !selected.is<checker::checked::DirectCallable>() ||
        selected.get<checker::checked::DirectCallable>().callee != closureDefId ||
        invocation.arguments.size() != declaredArgumentCount || invocation.receiver != zc::none ||
        invocation.receiverMode != zc::none || invocation.receiverAdjustment != zc::none ||
        invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
        invocation.raises != zc::none || invocation.successType != callable.success ||
        invocation.resultType != callable.success ||
        !typeExists(invocation.calleeType, checkedTypes)) {
      return rejectCapturedValue();
    }
    // Mixed form: the one declared argument is a scalar-literal i32 whose
    // checker call argument and literal fact reconcile exactly, carrying
    // the published parameter key at ordinary position zero.
    zc::Maybe<checker::checked::CanonicalConstValue> declaredLiteral;
    zc::Maybe<identity::CallableParameterKey> declaredParameterKey;
    ir::CompactSpan declaredArgumentSpan = compactSpan(definition.source);
    if (mixedParameterCapture) {
      const ast::NodeId argumentNode = tree.list(callArguments)[0];
      if (argumentNode != shape.closureValueCallArguments[0] ||
          invocation.arguments[0].sourceNode != argumentNode ||
          invocation.arguments[0].sourceType != callable.success ||
          invocation.arguments[0].parameterType != callable.success ||
          invocation.arguments[0].adjustment != zc::none) {
        return rejectCapturedValue();
      }
      auto declaredLiteralIndex = facts.literals().indexOf(argumentNode);
      if (declaredLiteralIndex == zc::none) { return rejectCapturedValue(); }
      const auto& declaredLiteralFact =
          facts.literals().entries()[ZC_ASSERT_NONNULL(declaredLiteralIndex)].value;
      if (declaredLiteralFact.node != argumentNode ||
          declaredLiteralFact.type != callable.success) {
        return rejectCapturedValue();
      }
      auto argumentSpan = compactRange(tree.node(argumentNode).range);
      if (argumentSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      declaredLiteral = declaredLiteralFact.literal.clone();
      declaredParameterKey = closureCallable.parameters[0].parameter.clone();
      declaredArgumentSpan = ZC_ASSERT_NONNULL(argumentSpan);
    }
    // Resolve each captured local's literal fact and spans, in canonical
    // capture order.
    struct ResolvedCapturedLocal {
      ast::NodeId pattern;
      identity::SemanticTypeId type;
      checker::checked::CanonicalConstValue literal;
      ir::CompactSpan patternSpan;
      ir::CompactSpan initializerSpan;
    };
    zc::Vector<ResolvedCapturedLocal> resolvedCaptured;
    for (size_t index = 0; index < capturedCount; ++index) {
      const auto* captureFact = orderedFacts[index];
      const auto& capturedLocal = shape.capturedLocals[factLocalSlots[index]];
      auto literalIndex = facts.literals().indexOf(capturedLocal.initializer);
      if (literalIndex == zc::none) { return rejectCapturedValue(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      if (literalFact.node != capturedLocal.initializer ||
          literalFact.type != captureFact->capturedType) {
        return rejectCapturedValue();
      }
      auto patternSpan = compactRange(tree.node(capturedLocal.pattern).range);
      auto initializerSpan = compactRange(tree.node(capturedLocal.initializer).range);
      if (patternSpan == zc::none || initializerSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      resolvedCaptured.add(ResolvedCapturedLocal{
          capturedLocal.pattern, captureFact->capturedType, literalFact.literal.clone(),
          ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan)});
    }
    auto bodySpan = compactRange(tree.node(shape.body).range);
    auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
    auto callSpan = compactRange(tree.node(callNode).range);
    auto calleeSpan = compactRange(tree.node(calleeNode).range);
    auto closureSpan = compactRange(tree.node(shape.closureAliasInitializer).range);
    auto originPatternSpan = compactRange(tree.node(shape.closureAliasPattern).range);
    if (bodySpan == zc::none || returnSpan == zc::none || callSpan == zc::none ||
        calleeSpan == zc::none || closureSpan == zc::none || originPatternSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const identity::SemanticTypeId functionType = invocation.calleeType;
    zc::Vector<ClosureValueCallReturn::CapturedLocal> pendingCaptured;
    for (size_t index = 0; index < capturedCount; ++index) {
      const auto& resolved = resolvedCaptured[index];
      pendingCaptured.add(ClosureValueCallReturn::CapturedLocal{
          HirLocalBinding{HirNodeId(), hirLocalId(index + 1), resolved.type, HirNodeId(),
                          resolved.patternSpan, resolved.initializerSpan},
          resolved.literal.clone()});
    }
    zc::Vector<ClosureValueCallReturn::AliasLocal> pendingAliases;
    for (size_t index = 0; index < shape.closureValueCopies.size(); ++index) {
      const auto& copy = shape.closureValueCopies[index];
      auto patternSpan = compactRange(tree.node(copy.pattern).range);
      auto initializerSpan = compactRange(tree.node(copy.initializer).range);
      if (patternSpan == zc::none || initializerSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      pendingAliases.add(ClosureValueCallReturn::AliasLocal{
          HirLocalBinding{HirNodeId(), hirLocalId(capturedCount + index + 2), functionType,
                          HirNodeId(), ZC_ASSERT_NONNULL(patternSpan),
                          ZC_ASSERT_NONNULL(initializerSpan)},
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(capturedCount + index + 1),
                                      functionType, HirValueCategory::Place,
                                      ZC_ASSERT_NONNULL(initializerSpan)}});
    }
    auto pendingOriginBinding = HirLocalBinding{
        HirNodeId(), hirLocalId(capturedCount + 1),        functionType,
        HirNodeId(), ZC_ASSERT_NONNULL(originPatternSpan), ZC_ASSERT_NONNULL(closureSpan)};
    auto pendingClosureAddress = HirClosureAddressExpression{
        HirNodeId(), closureDefId, functionType, ZC_ASSERT_NONNULL(closureSpan)};
    const HirLocalId finalSlot = hirLocalId(capturedCount + chainBindings.size());
    auto pendingFunctionReference =
        HirLocalReferenceExpression{HirNodeId(), finalSlot, functionType, HirValueCategory::Place,
                                    ZC_ASSERT_NONNULL(calleeSpan)};
    zc::Vector<HirDirectCallArgument> pendingArguments;
    if (mixedParameterCapture) {
      // Declared-first ABI: the source literal keeps ordinary parameter
      // position zero; the captured environment arguments follow.
      zc::Maybe<HirLocalId> noLocal;
      zc::Maybe<identity::DefId> noField;
      zc::Maybe<checker::PrimitiveOperation> noComparison;
      pendingArguments.add(HirDirectCallArgument{
          callable.success, zc::mv(declaredLiteral), zc::mv(declaredParameterKey), zc::mv(noLocal),
          zc::mv(noField), zc::mv(noComparison), zc::mv(declaredArgumentSpan)});
    }
    for (size_t index = 0; index < capturedCount; ++index) {
      const auto& resolved = resolvedCaptured[index];
      zc::Maybe<checker::checked::CanonicalConstValue> noValue;
      zc::Maybe<identity::CallableParameterKey> noParameter;
      zc::Maybe<HirLocalId> argumentLocal = hirLocalId(index + 1);
      zc::Maybe<identity::DefId> noField;
      zc::Maybe<checker::PrimitiveOperation> noComparison;
      pendingArguments.add(HirDirectCallArgument{
          resolved.type, zc::mv(noValue), zc::mv(noParameter), zc::mv(argumentLocal),
          zc::mv(noField), zc::mv(noComparison), resolved.patternSpan});
    }
    auto pendingCall = HirIndirectCallExpression{HirNodeId(),
                                                 HirNodeId(),
                                                 closureDefId,
                                                 callable.success,
                                                 zc::mv(pendingArguments),
                                                 ZC_ASSERT_NONNULL(callSpan)};
    zc::Array<uint8_t> orderingKey = definition.key.encode();
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition,
        definition.node,
        callable.success,
        {},
        zc::none,
        zc::mv(ZC_ASSERT_NONNULL(functionVisibility)),
        ZC_ASSERT_NONNULL(functionLinkage),
        compactSpan(definition.source),
        ZC_ASSERT_NONNULL(bodySpan),
        ZC_ASSERT_NONNULL(returnSpan),
        ZC_ASSERT_NONNULL(callSpan),
        zc::mv(orderingKey),
        shape.body,
        shape.returnStatement,
        shape.value,
        zc::none,
        ClosureValueCallReturn{zc::mv(pendingCaptured), zc::mv(pendingOriginBinding),
                               zc::mv(pendingClosureAddress), zc::mv(pendingAliases),
                               zc::mv(pendingFunctionReference), zc::mv(pendingCall)}});
    return CollectedHirFacts{};
  }
  return InapplicableHirShape{};
}

SpecializedHirFactCollection HirBuildContext::collectExpressionReturn(const CallableSite& site) {
  const auto& definition = site.definition;
  auto& shape = site.shape;
  const auto& signaturePtr = site.signature;
  const auto ordinal = site.ordinal;
  const auto rootSlot = site.rootSlot;
  const bool isMethod = site.isMethod;
  const auto& tree = bound.tree();
  if (shape.isConditional) {
    // Conditional shape: if/else where both branches return either a scalar
    // literal or a bare parameter reference. Arms may differ in kind.
    auto conditionTypeIndex = facts.nodeTypes().indexOf(shape.condition);
    auto thenTypeIndex = facts.nodeTypes().indexOf(shape.thenReturnValue);
    auto elseTypeIndex = facts.nodeTypes().indexOf(shape.elseReturnValue);
    auto bodySpan = compactRange(tree.node(shape.body).range);
    auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
    auto valueSpan = compactRange(tree.node(shape.value).range);
    auto conditionSpan = compactRange(tree.node(shape.condition).range);
    auto thenSpan = compactRange(tree.node(shape.thenReturnValue).range);
    auto elseSpan = compactRange(tree.node(shape.elseReturnValue).range);
    if (conditionTypeIndex == zc::none || thenTypeIndex == zc::none || elseTypeIndex == zc::none ||
        bodySpan == zc::none || returnSpan == zc::none || valueSpan == zc::none ||
        conditionSpan == zc::none || thenSpan == zc::none || elseSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
    checker::signature::MemberSignatureScope conditionalMemberScopeValue;
    zc::Maybe<checker::signature::MemberSignatureScope> conditionalMemberScope;
    if (isMethod) {
      if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
          !signature.scope.variant().is<checker::signature::MemberSignatureScope>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      conditionalMemberScope =
          signature.scope.variant().get<checker::signature::MemberSignatureScope>();
      conditionalMemberScopeValue = ZC_ASSERT_NONNULL(conditionalMemberScope);
    } else if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
               !signature.scope.variant()
                    .is<checker::signature::ModuleDefinitionSignatureScope>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    zc::Maybe<HirVisibility> functionVisibility;
    if (isMethod) {
      functionVisibility = memberVisibility(conditionalMemberScopeValue.visibility, module);
    } else {
      const auto& root = signatures.roots[rootSlot];
      functionVisibility = visibility(root.visibility);
    }
    auto functionLinkage = linkage(callable);
    const bool conditionalModuleMembershipValid =
        isMethod ? definitionBelongsToModule(definition, bound.definitions())
                 : (signatures.roots[rootSlot].sourceModule == module &&
                    signatures.roots[rootSlot].canonicalDefinition == definition.definition);
    // A raises clause on this return shape is well-formed source the
    // current lowering does not emit; drain the owning definition with the
    // capability code rather than an invariant.
    if (callable.raises != zc::none ||
        (isMethod && callable.receiver != zc::none &&
         ZC_ASSERT_NONNULL(callable.receiver).mode != checker::signature::ReceiverMode::Shared)) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    if (functionVisibility == zc::none || functionLinkage == zc::none ||
        signature.definitionKind !=
            (isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function) ||
        !conditionalModuleMembershipValid || (!isMethod && callable.receiver != zc::none) ||
        (isMethod && callable.receiver == zc::none) ||
        !(signature.declarationSpan == definition.source)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const ast::NodeId parameterListNode(
        tree.node(definition.node)
            .payload
            .words[isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord]);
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
    // A method's AST parameter list leads with the implicit `this`
    // receiver, which is carried separately and never enters `parameters`.
    if (!tree.contains(parameterNodes) || parameterNodes.size < callable.parameters.size()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const size_t conditionalReceiverCount = parameterNodes.size - callable.parameters.size();
    if ((!isMethod && conditionalReceiverCount != 0) ||
        (isMethod && conditionalReceiverCount > 1)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Vector<HirParameter> parameters(callable.parameters.size());
    for (size_t index = 0; index < callable.parameters.size(); ++index) {
      const auto parameterNode = tree.list(parameterNodes)[conditionalReceiverCount + index];
      const auto& parameter = callable.parameters[index];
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
      ZC_IF_SOME(span, parameterSpan) {
        parameters.add(HirParameter{parameter.parameter.clone(), parameter.type, span});
      }
    }
    zc::Maybe<HirParameter> conditionalReceiver;
    if (isMethod) {
      ZC_IF_SOME(receiver, callable.receiver) {
        if (conditionalMemberScope == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto owner = ZC_ASSERT_NONNULL(conditionalMemberScope).owner;
        if (owner == definition.definition) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto selfType = parametricSelfType(owner, semanticTypes, localSignatures);
        if (selfType == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto built = buildMethodReceiverParameter(definition, ZC_ASSERT_NONNULL(selfType), receiver,
                                                  bound, sourceFiles, registries, semanticTypes);
        if (built == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        conditionalReceiver = zc::mv(built);
      }
      if (conditionalReceiver == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
    }
    if (!typeExists(callable.success, checkedTypes) ||
        (conditionalReceiver != zc::none &&
         !typeExists(ZC_ASSERT_NONNULL(conditionalReceiver).type, checkedTypes))) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    if (isExistentialSemanticType(checkedTypes, callable.success)) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    size_t thenTypeSlot = 0;
    size_t elseTypeSlot = 0;
    ZC_IF_SOME(index, thenTypeIndex) { thenTypeSlot = index; }
    ZC_IF_SOME(index, elseTypeIndex) { elseTypeSlot = index; }
    const auto thenType = facts.nodeTypes().entries()[thenTypeSlot].value;
    const auto elseType = facts.nodeTypes().entries()[elseTypeSlot].value;
    if (thenType != callable.success || elseType != callable.success) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Resolve the condition: either a bare bool parameter reference or an
    // `a == b` equality comparison of two same-typed scalar parameters. The
    // equality form consumes the checker Eq call fact.
    HirVisibility visibilityValue = HirVisibility::external();
    HirLinkage linkageValue = HirLinkage::Internal;
    ZC_IF_SOME(value, functionVisibility) { visibilityValue = zc::mv(value); }
    ZC_IF_SOME(value, functionLinkage) { linkageValue = value; }
    ir::CompactSpan bodySpanValue = compactSpan(definition.source);
    ir::CompactSpan returnSpanValue = compactSpan(definition.source);
    ir::CompactSpan valueSpanValue = compactSpan(definition.source);
    ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
    ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
    ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
    zc::Array<uint8_t> orderingKey = definition.key.encode();
    size_t conditionTypeSlot = 0;
    ZC_IF_SOME(index, conditionTypeIndex) { conditionTypeSlot = index; }
    const auto conditionType = facts.nodeTypes().entries()[conditionTypeSlot].value;
    if (shape.isLeadingLocalConditional) {
      // K leading scalar-local bindings followed by one comparison
      // conditional with two literal arms. The bindings reuse the
      // sequential-local binding classification; each comparison operand
      // resolves to a leading local, a parameter, or a scalar literal.
      // A sole-if whose comparison operand is a nested arithmetic
      // expression has no source let bindings; the builder synthesizes
      // one arithmetic temp binding instead.
      auto leadingShapeMaybe = leadingLocalConditionalShape(tree, shape.body);
      const bool synthesizedArithmetic =
          shape.conditionLeftIsNestedArithmetic || shape.conditionRightIsNestedArithmetic;
      if (leadingShapeMaybe == zc::none && !synthesizedArithmetic) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      LeadingLocalConditionalShape leadingShape{};
      ZC_IF_SOME(value, leadingShapeMaybe) { leadingShape = zc::mv(value); }
      if (isMethod || conditionalReceiver != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      zc::Vector<PendingLeadingLocalBinding> pendingBindings;
      zc::Vector<binder::OwnerLocalBindingId> localBindingIds;
      bool leadingRejected = false;
      if (synthesizedArithmetic && leadingShapeMaybe == zc::none) {
        // Synthesize one arithmetic temp binding from the nested
        // arithmetic comparison operand. The arithmetic result is
        // computed into the temp, then the comparison reads it.
        const ast::NodeId arithNode =
            shape.conditionLeftIsNestedArithmetic ? shape.conditionLeft : shape.conditionRight;
        auto arithTypeIndex = facts.nodeTypes().indexOf(arithNode);
        auto arithCallIndex = facts.calls().indexOf(arithNode);
        auto arithSpan = compactRange(tree.node(arithNode).range);
        if (arithTypeIndex == zc::none || arithCallIndex == zc::none || arithSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t arithTypeSlot = 0;
        size_t arithCallSlot = 0;
        ZC_IF_SOME(index, arithTypeIndex) { arithTypeSlot = index; }
        ZC_IF_SOME(index, arithCallIndex) { arithCallSlot = index; }
        const auto arithType = facts.nodeTypes().entries()[arithTypeSlot].value;
        const auto& arithCallFact = facts.calls().entries()[arithCallSlot].value;
        const auto& arithCall = arithCallFact.invocation;
        const auto& arithSelected = arithCall.selected.variant();
        if (arithCallFact.node != arithNode ||
            !arithSelected.is<checker::checked::PrimitiveCallable>() ||
            !isScalarArithmeticOperation(
                arithSelected.get<checker::checked::PrimitiveCallable>().operation) ||
            arithCall.calleeType != arithType || arithCall.receiver != zc::none ||
            arithCall.receiverMode != zc::none || arithCall.receiverAdjustment != zc::none ||
            arithCall.arguments.size() != 2 ||
            arithCall.arguments[0].sourceNode != shape.nestedArithmeticLeft ||
            arithCall.arguments[0].sourceType != arithType ||
            arithCall.arguments[1].sourceNode != shape.nestedArithmeticRight ||
            arithCall.arguments[1].sourceType != arithType || arithCall.successType != arithType ||
            arithCall.resultType != arithType || arithCall.substitutions != zc::none ||
            arithCall.witnesses != zc::none || arithCall.raises != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto arithOperation =
            arithSelected.get<checker::checked::PrimitiveCallable>().operation;
        // Resolve one arithmetic leaf operand to a parameter or a literal.
        auto resolveArithmeticLeaf =
            [&](ast::NodeId leafNode, bool isLiteral,
                const ir::CompactSpan& leafSpan) -> zc::Maybe<PendingLeadingConditionOperand> {
          if (isLiteral) {
            auto leafLiteralIndex = facts.literals().indexOf(leafNode);
            if (leafLiteralIndex == zc::none) return zc::none;
            size_t leafLiteralSlot = 0;
            ZC_IF_SOME(index, leafLiteralIndex) { leafLiteralSlot = index; }
            const auto& leafLiteralFact = facts.literals().entries()[leafLiteralSlot].value;
            if (leafLiteralFact.type != arithType) return zc::none;
            return PendingLeadingConditionOperand{
                arithType, leafSpan, leafLiteralFact.literal.clone(), zc::none, 0, false, leafNode};
          }
          auto parameterHandle = resolvedCallableParameter(bound.bindings(), leafNode);
          if (parameterHandle == zc::none) return zc::none;
          zc::Maybe<identity::CallableParameterKey> resolvedKey;
          ZC_IF_SOME(handle, parameterHandle) {
            auto authority = registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) {
              for (const auto& parameter : parameters) {
                if (parameter.key == entry.key() && parameter.type == arithType) {
                  resolvedKey = entry.key().clone();
                }
              }
            }
          }
          if (resolvedKey == zc::none) return zc::none;
          return PendingLeadingConditionOperand{arithType, leafSpan, zc::none, zc::mv(resolvedKey),
                                                0,         false,    leafNode};
        };
        auto arithLeftSpan = compactRange(tree.node(shape.nestedArithmeticLeft).range);
        auto arithRightSpan = compactRange(tree.node(shape.nestedArithmeticRight).range);
        if (arithLeftSpan == zc::none || arithRightSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto arithLeft =
            resolveArithmeticLeaf(shape.nestedArithmeticLeft, shape.nestedArithmeticLeftIsLiteral,
                                  ZC_ASSERT_NONNULL(arithLeftSpan));
        auto arithRight =
            resolveArithmeticLeaf(shape.nestedArithmeticRight, shape.nestedArithmeticRightIsLiteral,
                                  ZC_ASSERT_NONNULL(arithRightSpan));
        if (arithLeft == zc::none || arithRight == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        pendingBindings.add(PendingLeadingLocalBinding{
            arithType, ZC_ASSERT_NONNULL(arithSpan), ZC_ASSERT_NONNULL(arithSpan),
            SequentialInitializerKind::PrimitiveBinary, zc::none, zc::none, 0, arithOperation,
            zc::mv(arithLeft), zc::mv(arithRight), ast::NodeId{}, arithNode});
      }
      if (leadingShapeMaybe != zc::none) {
        for (size_t bindingIndex = 0; bindingIndex < leadingShape.bindings.size(); ++bindingIndex) {
          const auto& binding = leadingShape.bindings[bindingIndex];
          auto ownerBinding =
              ownerLocalBindingForPattern(bound.definitions(), binding.pattern, tree);
          auto patternSpan = compactRange(tree.node(binding.pattern).range);
          auto initializerSpan = compactRange(tree.node(binding.initializer).range);
          auto initializerTypeIndex = facts.nodeTypes().indexOf(binding.initializer);
          if (ownerBinding == zc::none || patternSpan == zc::none || initializerSpan == zc::none ||
              initializerTypeIndex == zc::none ||
              !ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(ownerBinding),
                                 binding.pattern, tree)) {
            break;
          }
          size_t initializerTypeSlot = 0;
          ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
          const identity::SemanticTypeId bindingType =
              facts.nodeTypes().entries()[initializerTypeSlot].value;
          if (!typeExists(bindingType, checkedTypes)) { break; }
          for (const auto existing : localBindingIds) {
            if (existing == ZC_ASSERT_NONNULL(ownerBinding)) leadingRejected = true;
          }
          if (leadingRejected) break;
          localBindingIds.add(ZC_ASSERT_NONNULL(ownerBinding));
          zc::Maybe<checker::checked::CanonicalConstValue> bindingLiteral;
          zc::Maybe<identity::CallableParameterKey> bindingParameter;
          size_t referencedLocal = 0;
          zc::Maybe<checker::PrimitiveOperation> bindingArithmeticOperation;
          zc::Maybe<PendingLeadingConditionOperand> bindingArithmeticLeft;
          zc::Maybe<PendingLeadingConditionOperand> bindingArithmeticRight;
          if (binding.initializerKind == SequentialInitializerKind::Literal) {
            auto literalIndex = facts.literals().indexOf(binding.initializer);
            if (literalIndex == zc::none) { break; }
            size_t literalSlot = 0;
            ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
            const auto& literalFact = facts.literals().entries()[literalSlot].value;
            if (literalFact.type != bindingType ||
                !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
              break;
            }
            bindingLiteral = literalFact.literal.clone();
          } else if (binding.initializerKind == SequentialInitializerKind::LiteralBooleanNot) {
            const auto& unary = tree.node(binding.initializer);
            const auto operand = ast::NodeId(unary.payload.words[ast::kUnaryExpressionOperandWord]);
            const auto literal = facts.literals().entryFor(operand);
            if (literal == zc::none || ZC_ASSERT_NONNULL(literal).value.type != bindingType) break;
            const auto value = ZC_ASSERT_NONNULL(literal).value.literal.booleanValue();
            if (value == zc::none) break;
            bindingLiteral =
                checker::checked::CanonicalConstValue::boolean(!ZC_ASSERT_NONNULL(value));
          } else if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
            auto referenceBinding = resolvedOwnerLocal(bound.bindings(), binding.initializer);
            if (referenceBinding == zc::none ||
                binding.referencedLocal >= localBindingIds.size() - 1 ||
                ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[binding.referencedLocal]) {
              break;
            }
            referencedLocal = binding.referencedLocal;
          } else if (binding.initializerKind == SequentialInitializerKind::PrimitiveBinary) {
            // A primitive binary initializer: validate its checked call fact
            // and resolve each leaf operand to a literal, a parameter, or an
            // earlier local.
            auto callIndex = facts.calls().indexOf(binding.initializer);
            if (callIndex == zc::none || binding.leftOperand == zc::none ||
                binding.rightOperand == zc::none) {
              break;
            }
            size_t callSlot = 0;
            ZC_IF_SOME(index, callIndex) { callSlot = index; }
            const auto& callFact = facts.calls().entries()[callSlot].value;
            const auto& call = callFact.invocation;
            const auto& selected = call.selected.variant();
            if (!selected.is<checker::checked::PrimitiveCallable>()) { break; }
            const auto binaryOperation =
                selected.get<checker::checked::PrimitiveCallable>().operation;
            const bool comparison = isScalarComparisonOperation(binaryOperation);
            const bool arithmetic = isScalarArithmeticOperation(binaryOperation);
            // The operand type is the shared argument type; a comparison
            // yields a bool result while an arithmetic or logical operator
            // yields its operand type.
            const auto binaryOperandType =
                call.arguments.size() == 2 ? call.arguments[0].sourceType : bindingType;
            const bool operationSupported =
                comparison || (arithmetic && bindingType == binaryOperandType);
            const ast::NodeId binaryLeft(
                tree.node(binding.initializer).payload.words[ast::kBinaryExprLhsWord]);
            const ast::NodeId binaryRight(
                tree.node(binding.initializer).payload.words[ast::kBinaryExprRhsWord]);
            if (!operationSupported || callFact.node != binding.initializer ||
                call.calleeType != binaryOperandType || call.receiver != zc::none ||
                call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
                call.arguments.size() != 2 || call.arguments[0].sourceNode != binaryLeft ||
                call.arguments[0].sourceType != binaryOperandType ||
                call.arguments[1].sourceNode != binaryRight ||
                call.arguments[1].sourceType != binaryOperandType ||
                call.successType != bindingType || call.resultType != bindingType ||
                call.substitutions != zc::none || call.witnesses != zc::none ||
                call.raises != zc::none) {
              break;
            }
            // Resolve each classified leaf operand to a materializable
            // condition operand.
            auto resolveLeaf = [&](const SequentialBinaryOperand& leaf)
                -> zc::Maybe<PendingLeadingConditionOperand> {
              auto leafSpan = compactRange(tree.node(leaf.node).range);
              if (leafSpan == zc::none) return zc::none;
              if (leaf.kind == SequentialBinaryOperandKind::Literal) {
                auto leafLiteral = facts.literals().indexOf(leaf.node);
                if (leafLiteral == zc::none) return zc::none;
                size_t leafLiteralSlot = 0;
                ZC_IF_SOME(index, leafLiteral) { leafLiteralSlot = index; }
                const auto& literalFact = facts.literals().entries()[leafLiteralSlot].value;
                if (literalFact.type != binaryOperandType) return zc::none;
                return PendingLeadingConditionOperand{binaryOperandType,
                                                      ZC_ASSERT_NONNULL(leafSpan),
                                                      literalFact.literal.clone(),
                                                      zc::none,
                                                      0,
                                                      false,
                                                      leaf.node};
              }
              if (leaf.kind == SequentialBinaryOperandKind::LocalReference) {
                if (leaf.referencedLocal >= localBindingIds.size()) return zc::none;
                auto referenceBinding = resolvedOwnerLocal(bound.bindings(), leaf.node);
                if (referenceBinding == zc::none ||
                    ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[leaf.referencedLocal]) {
                  return zc::none;
                }
                return PendingLeadingConditionOperand{
                    binaryOperandType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                    zc::none,          leaf.referencedLocal,        true,
                    leaf.node};
              }
              auto parameterHandle = resolvedCallableParameter(bound.bindings(), leaf.node);
              if (parameterHandle == zc::none) return zc::none;
              zc::Maybe<identity::CallableParameterKey> resolvedKey;
              ZC_IF_SOME(handle, parameterHandle) {
                auto authority = registries.callableParameter(handle);
                ZC_IF_SOME(entry, authority) {
                  for (const auto& parameter : parameters) {
                    if (parameter.key == entry.key() && parameter.type == binaryOperandType) {
                      resolvedKey = entry.key().clone();
                    }
                  }
                }
              }
              if (resolvedKey == zc::none) return zc::none;
              return PendingLeadingConditionOperand{binaryOperandType,
                                                    ZC_ASSERT_NONNULL(leafSpan),
                                                    zc::none,
                                                    zc::mv(resolvedKey),
                                                    0,
                                                    false,
                                                    leaf.node};
            };
            auto leftResolved = resolveLeaf(ZC_ASSERT_NONNULL(binding.leftOperand));
            auto rightResolved = resolveLeaf(ZC_ASSERT_NONNULL(binding.rightOperand));
            if (leftResolved == zc::none || rightResolved == zc::none) break;
            bindingArithmeticOperation = binaryOperation;
            bindingArithmeticLeft = zc::mv(leftResolved);
            bindingArithmeticRight = zc::mv(rightResolved);
          } else {
            auto parameterHandle = resolvedCallableParameter(bound.bindings(), binding.initializer);
            if (parameterHandle == zc::none) { break; }
            zc::Maybe<identity::CallableParameterKey> resolvedKey;
            ZC_IF_SOME(handle, parameterHandle) {
              auto authority = registries.callableParameter(handle);
              ZC_IF_SOME(entry, authority) {
                for (const auto& parameter : parameters) {
                  if (parameter.key == entry.key() && parameter.type == bindingType) {
                    resolvedKey = entry.key().clone();
                  }
                }
              }
            }
            if (resolvedKey == zc::none) { break; }
            bindingParameter = zc::mv(resolvedKey);
          }
          pendingBindings.add(PendingLeadingLocalBinding{
              bindingType, ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan),
              binding.initializerKind, zc::mv(bindingLiteral), zc::mv(bindingParameter),
              referencedLocal, zc::mv(bindingArithmeticOperation), zc::mv(bindingArithmeticLeft),
              zc::mv(bindingArithmeticRight), binding.declarator, binding.initializer});
        }
      }
      if (synthesizedArithmetic && leadingShapeMaybe != zc::none) {
        // Synthesize one arithmetic temp binding from the nested
        // arithmetic comparison operand. The arithmetic result is
        // computed into the temp, then the comparison reads it.
        // The leaf operands may reference leading locals, parameters,
        // or scalar literals.
        const ast::NodeId arithNode =
            shape.conditionLeftIsNestedArithmetic ? shape.conditionLeft : shape.conditionRight;
        auto arithTypeIndex = facts.nodeTypes().indexOf(arithNode);
        auto arithCallIndex = facts.calls().indexOf(arithNode);
        auto arithSpan = compactRange(tree.node(arithNode).range);
        if (arithTypeIndex == zc::none || arithCallIndex == zc::none || arithSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t arithTypeSlot = 0;
        size_t arithCallSlot = 0;
        ZC_IF_SOME(index, arithTypeIndex) { arithTypeSlot = index; }
        ZC_IF_SOME(index, arithCallIndex) { arithCallSlot = index; }
        const auto arithType = facts.nodeTypes().entries()[arithTypeSlot].value;
        const auto& arithCallFact = facts.calls().entries()[arithCallSlot].value;
        const auto& arithCall = arithCallFact.invocation;
        const auto& arithSelected = arithCall.selected.variant();
        if (arithCallFact.node != arithNode ||
            !arithSelected.is<checker::checked::PrimitiveCallable>() ||
            !isScalarArithmeticOperation(
                arithSelected.get<checker::checked::PrimitiveCallable>().operation) ||
            arithCall.calleeType != arithType || arithCall.receiver != zc::none ||
            arithCall.receiverMode != zc::none || arithCall.receiverAdjustment != zc::none ||
            arithCall.arguments.size() != 2 ||
            arithCall.arguments[0].sourceNode != shape.nestedArithmeticLeft ||
            arithCall.arguments[0].sourceType != arithType ||
            arithCall.arguments[1].sourceNode != shape.nestedArithmeticRight ||
            arithCall.arguments[1].sourceType != arithType || arithCall.successType != arithType ||
            arithCall.resultType != arithType || arithCall.substitutions != zc::none ||
            arithCall.witnesses != zc::none || arithCall.raises != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto arithOperation =
            arithSelected.get<checker::checked::PrimitiveCallable>().operation;
        auto resolveArithmeticLeaf =
            [&](ast::NodeId leafNode, bool isLiteral,
                const ir::CompactSpan& leafSpan) -> zc::Maybe<PendingLeadingConditionOperand> {
          if (isLiteral) {
            auto leafLiteralIndex = facts.literals().indexOf(leafNode);
            if (leafLiteralIndex == zc::none) return zc::none;
            size_t leafLiteralSlot = 0;
            ZC_IF_SOME(index, leafLiteralIndex) { leafLiteralSlot = index; }
            const auto& leafLiteralFact = facts.literals().entries()[leafLiteralSlot].value;
            if (leafLiteralFact.type != arithType) return zc::none;
            return PendingLeadingConditionOperand{
                arithType, leafSpan, leafLiteralFact.literal.clone(), zc::none, 0, false, leafNode};
          }
          auto ownerBinding = resolvedOwnerLocal(bound.bindings(), leafNode);
          if (ownerBinding != zc::none) {
            for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size(); ++bindingIndex) {
              if (ZC_ASSERT_NONNULL(ownerBinding) == localBindingIds[bindingIndex]) {
                return PendingLeadingConditionOperand{arithType,    leafSpan, zc::none, zc::none,
                                                      bindingIndex, true,     leafNode};
              }
            }
          }
          auto parameterHandle = resolvedCallableParameter(bound.bindings(), leafNode);
          if (parameterHandle == zc::none) return zc::none;
          zc::Maybe<identity::CallableParameterKey> resolvedKey;
          ZC_IF_SOME(handle, parameterHandle) {
            auto authority = registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) {
              for (const auto& parameter : parameters) {
                if (parameter.key == entry.key() && parameter.type == arithType) {
                  resolvedKey = entry.key().clone();
                }
              }
            }
          }
          if (resolvedKey == zc::none) return zc::none;
          return PendingLeadingConditionOperand{arithType, leafSpan, zc::none, zc::mv(resolvedKey),
                                                0,         false,    leafNode};
        };
        auto arithLeftSpan = compactRange(tree.node(shape.nestedArithmeticLeft).range);
        auto arithRightSpan = compactRange(tree.node(shape.nestedArithmeticRight).range);
        if (arithLeftSpan == zc::none || arithRightSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto arithLeft =
            resolveArithmeticLeaf(shape.nestedArithmeticLeft, shape.nestedArithmeticLeftIsLiteral,
                                  ZC_ASSERT_NONNULL(arithLeftSpan));
        auto arithRight =
            resolveArithmeticLeaf(shape.nestedArithmeticRight, shape.nestedArithmeticRightIsLiteral,
                                  ZC_ASSERT_NONNULL(arithRightSpan));
        if (arithLeft == zc::none || arithRight == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        pendingBindings.add(PendingLeadingLocalBinding{
            arithType, ZC_ASSERT_NONNULL(arithSpan), ZC_ASSERT_NONNULL(arithSpan),
            SequentialInitializerKind::PrimitiveBinary, zc::none, zc::none, 0, arithOperation,
            zc::mv(arithLeft), zc::mv(arithRight), ast::NodeId{}, arithNode});
      }
      // Resolve one comparison operand to a leading local, a parameter, or
      // a scalar literal.
      auto resolveConditionOperand =
          [&](ast::NodeId operandNode, bool isLiteral,
              const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingLeadingConditionOperand> {
        if (!isLiteral) {
          auto operandTypeIndex = facts.nodeTypes().indexOf(operandNode);
          if (operandTypeIndex == zc::none) return zc::none;
          size_t operandTypeSlot = 0;
          ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
          const auto resolvedType = facts.nodeTypes().entries()[operandTypeSlot].value;
          auto ownerBinding = resolvedOwnerLocal(bound.bindings(), operandNode);
          if (ownerBinding != zc::none) {
            for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size(); ++bindingIndex) {
              if (ZC_ASSERT_NONNULL(ownerBinding) == localBindingIds[bindingIndex]) {
                return PendingLeadingConditionOperand{
                    resolvedType, operandSpan, zc::none, zc::none, bindingIndex, true, operandNode};
              }
            }
          }
          auto parameterHandle = resolvedCallableParameter(bound.bindings(), operandNode);
          if (parameterHandle != zc::none) {
            identity::CallableParameterId handle;
            ZC_IF_SOME(value, parameterHandle) { handle = value; }
            auto authority = registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) {
              for (const auto& parameter : parameters) {
                if (parameter.key == entry.key()) {
                  return PendingLeadingConditionOperand{parameter.type,      operandSpan, zc::none,
                                                        entry.key().clone(), 0,           false,
                                                        operandNode};
                }
              }
            }
          }
          (void)resolvedType;
          return zc::none;
        }
        auto literalIndex = facts.literals().indexOf(operandNode);
        if (literalIndex == zc::none) return zc::none;
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        return PendingLeadingConditionOperand{
            literalFact.type, operandSpan, literalFact.literal.clone(), zc::none, 0, false,
            operandNode};
      };
      // The operand types and comparison call fact are validated below once
      // both operands resolve; placeholder kept out-of-line by computing the
      // spans and node types first.
      zc::Maybe<PendingLeadingConditionOperand> leftOperand;
      zc::Maybe<PendingLeadingConditionOperand> rightOperand;
      identity::SemanticTypeId operandType{};
      checker::PrimitiveOperation operation{};
      if (shape.conditionIsUnary) {
        // The unary `!x` condition desugars to `x == false`. The operand is
        // a parameter reference or a scalar literal; the synthetic false
        // operand has no AST node and carries no checker-produced fact.
        auto operandTypeIndex = facts.nodeTypes().indexOf(shape.conditionUnaryOperand);
        auto unaryCallIndex = facts.calls().indexOf(shape.condition);
        auto operandSpan = compactRange(tree.node(shape.conditionUnaryOperand).range);
        if (leadingRejected || operandTypeIndex == zc::none || unaryCallIndex == zc::none ||
            operandSpan == zc::none) {
          // A unary condition whose operand type or call fact is missing
          // (the body checker drained the construct, or a leading binding
          // could not be resolved) is legal source the lowering carrier
          // does not implement yet. Drain it as a per-definition capability
          // rejection (ZOM4099) rather than an internal missing-fact
          // incident.
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        size_t operandTypeSlot = 0;
        size_t unaryCallSlot = 0;
        ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
        ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
        operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
        const auto& unaryCallFact = facts.calls().entries()[unaryCallSlot].value;
        const auto& unaryCall = unaryCallFact.invocation;
        const auto& unarySelected = unaryCall.selected.variant();
        if (unaryCallFact.node != shape.condition ||
            !unarySelected.is<checker::checked::PrimitiveCallable>() ||
            unarySelected.get<checker::checked::PrimitiveCallable>().operation !=
                checker::PrimitiveOperation::LogicalNot ||
            unaryCall.calleeType != operandType || unaryCall.receiver != zc::none ||
            unaryCall.receiverMode != zc::none || unaryCall.receiverAdjustment != zc::none ||
            unaryCall.arguments.size() != 1 ||
            unaryCall.arguments[0].sourceNode != shape.conditionUnaryOperand ||
            unaryCall.arguments[0].sourceType != operandType ||
            unaryCall.successType != conditionType || unaryCall.resultType != conditionType ||
            unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
            unaryCall.raises != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        leftOperand = resolveConditionOperand(shape.conditionUnaryOperand,
                                              shape.conditionUnaryOperandIsLiteral,
                                              ZC_ASSERT_NONNULL(operandSpan));
        if (leftOperand == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        // The synthetic false operand: `!x` desugars to `x == false`.
        auto syntheticValue = checker::checked::CanonicalConstValue::boolean(false);
        rightOperand = PendingLeadingConditionOperand{
            operandType, ZC_ASSERT_NONNULL(conditionSpan), zc::mv(syntheticValue), zc::none, 0,
            false};
        operation = checker::PrimitiveOperation::Eq;
      } else if (shape.conditionIsBoolLiteral) {
        // A bare bool literal condition desugars to `<literal> == true`.
        // The literal carries a checker literal fact, so both operands are
        // constants and the comparison folds to the selected arm.
        auto literalIndex = facts.literals().indexOf(shape.condition);
        auto literalSpan = compactRange(tree.node(shape.condition).range);
        if (leadingRejected || literalIndex == zc::none || literalSpan == zc::none) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        operandType = literalFact.type;
        leftOperand = PendingLeadingConditionOperand{operandType,
                                                     ZC_ASSERT_NONNULL(literalSpan),
                                                     literalFact.literal.clone(),
                                                     zc::none,
                                                     0,
                                                     false,
                                                     shape.condition};
        auto syntheticValue = checker::checked::CanonicalConstValue::boolean(true);
        rightOperand = PendingLeadingConditionOperand{
            operandType, ZC_ASSERT_NONNULL(conditionSpan), zc::mv(syntheticValue), zc::none, 0,
            false};
        operation = checker::PrimitiveOperation::Eq;
      } else if (shape.conditionIsBoolReference) {
        // A bare bool identifier condition desugars to `c == true`. The
        // operand is a leading local or parameter reference; the synthetic
        // true operand has no AST node and carries no checker-produced fact.
        auto operandTypeIndex = facts.nodeTypes().indexOf(shape.condition);
        if (leadingRejected || operandTypeIndex == zc::none) {
          // A bool-reference condition whose type fact is missing (the body
          // checker drained the construct, or a leading binding could not
          // be resolved) is legal source the lowering carrier does not
          // implement yet. Drain it as a per-definition capability
          // rejection (ZOM4099) rather than an internal missing-fact
          // incident.
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        size_t operandTypeSlot = 0;
        ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
        operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
        leftOperand =
            resolveConditionOperand(shape.condition, false, ZC_ASSERT_NONNULL(conditionSpan));
        if (leftOperand == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        // The synthetic true operand: `c` desugars to `c == true`.
        auto syntheticValue = checker::checked::CanonicalConstValue::boolean(true);
        rightOperand = PendingLeadingConditionOperand{
            operandType, ZC_ASSERT_NONNULL(conditionSpan), zc::mv(syntheticValue), zc::none, 0,
            false};
        operation = checker::PrimitiveOperation::Eq;
      } else {
        auto leftTypeIndex = facts.nodeTypes().indexOf(shape.conditionLeft);
        auto rightTypeIndex = facts.nodeTypes().indexOf(shape.conditionRight);
        auto callIndex = facts.calls().indexOf(shape.condition);
        auto leftSpan = compactRange(tree.node(shape.conditionLeft).range);
        auto rightSpan = compactRange(tree.node(shape.conditionRight).range);
        if (leadingRejected || leftTypeIndex == zc::none || rightTypeIndex == zc::none ||
            callIndex == zc::none || leftSpan == zc::none || rightSpan == zc::none) {
          // A comparison condition whose operand type or call fact is
          // missing (the body checker drained the construct, or a leading
          // binding could not be resolved) is legal source the lowering
          // carrier does not implement yet. Drain it as a per-definition
          // capability rejection (ZOM4099) rather than an internal
          // missing-fact incident.
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        size_t leftTypeSlot = 0;
        size_t rightTypeSlot = 0;
        size_t callSlot = 0;
        ZC_IF_SOME(index, leftTypeIndex) { leftTypeSlot = index; }
        ZC_IF_SOME(index, rightTypeIndex) { rightTypeSlot = index; }
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        operandType = facts.nodeTypes().entries()[leftTypeSlot].value;
        const auto rightType = facts.nodeTypes().entries()[rightTypeSlot].value;
        const auto& callFact = facts.calls().entries()[callSlot].value;
        const auto& call = callFact.invocation;
        const auto& selected = call.selected.variant();
        if (operandType != rightType || callFact.node != shape.condition ||
            !selected.is<checker::checked::PrimitiveCallable>() ||
            !(isScalarComparisonOperation(
                  selected.get<checker::checked::PrimitiveCallable>().operation) ||
              selected.get<checker::checked::PrimitiveCallable>().operation ==
                  checker::PrimitiveOperation::LogicalAnd ||
              selected.get<checker::checked::PrimitiveCallable>().operation ==
                  checker::PrimitiveOperation::LogicalOr) ||
            call.calleeType != operandType || call.receiver != zc::none ||
            call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
            call.arguments.size() != 2 || call.arguments[0].sourceNode != shape.conditionLeft ||
            call.arguments[0].sourceType != operandType ||
            call.arguments[1].sourceNode != shape.conditionRight ||
            call.arguments[1].sourceType != operandType || call.successType != conditionType ||
            call.resultType != conditionType || call.substitutions != zc::none ||
            call.witnesses != zc::none || call.raises != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        // The nested arithmetic operand resolves to the synthesized
        // temp local (the last binding); the other operand resolves
        // normally.
        if (synthesizedArithmetic && shape.conditionLeftIsNestedArithmetic) {
          leftOperand = PendingLeadingConditionOperand{
              operandType,        ZC_ASSERT_NONNULL(leftSpan), zc::none,
              zc::none,           pendingBindings.size() - 1,  true,
              shape.conditionLeft};
        } else {
          leftOperand = resolveConditionOperand(shape.conditionLeft, shape.conditionLeftIsLiteral,
                                                ZC_ASSERT_NONNULL(leftSpan));
        }
        if (synthesizedArithmetic && shape.conditionRightIsNestedArithmetic) {
          rightOperand = PendingLeadingConditionOperand{operandType,
                                                        ZC_ASSERT_NONNULL(rightSpan),
                                                        zc::none,
                                                        zc::none,
                                                        pendingBindings.size() - 1,
                                                        true,
                                                        shape.conditionRight};
        } else {
          rightOperand = resolveConditionOperand(
              shape.conditionRight, shape.conditionRightIsLiteral, ZC_ASSERT_NONNULL(rightSpan));
        }
        if (leftOperand == zc::none || rightOperand == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        // Every condition operand shares the comparison operand type.
        const auto& leftResolved = ZC_ASSERT_NONNULL(leftOperand);
        const auto& rightResolved = ZC_ASSERT_NONNULL(rightOperand);
        if (leftResolved.type != operandType || rightResolved.type != operandType) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        operation = selected.get<checker::checked::PrimitiveCallable>().operation;
      }
      // Build one conditional arm from its return-value node. A scalar-
      // literal arm carries the checked literal fact; a bare-identifier
      // arm resolves to a leading local reference or a function parameter
      // reference; a binary arm resolves the checked call fact and lowers
      // its two leaf operands into a primitive binary operation.
      bool armRejected = false;
      auto buildLeadingArm =
          [&](ast::NodeId armNode, identity::SemanticTypeId armType,
              const ir::CompactSpan& armSpan) -> zc::Maybe<PendingConditionalArm> {
        if (tree.node(armNode).kind == ast::SyntaxKind::IdentExpr) {
          auto ownerBinding = resolvedOwnerLocal(bound.bindings(), armNode);
          if (ownerBinding != zc::none) {
            for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size(); ++bindingIndex) {
              if (ZC_ASSERT_NONNULL(ownerBinding) == localBindingIds[bindingIndex]) {
                auto reference = HirLocalReferenceExpression{
                    HirNodeId(), hirLocalId(static_cast<uint32_t>(bindingIndex + 1)), armType,
                    HirValueCategory::Place, armSpan};
                return PendingConditionalArm{
                    zc::none, zc::none, zc::mv(reference), armType, armSpan, zc::none, armNode};
              }
            }
          }
          auto parameter = resolvedCallableParameter(bound.bindings(), armNode);
          if (parameter == zc::none) {
            armRejected = true;
            return zc::none;
          }
          identity::CallableParameterId handle;
          ZC_IF_SOME(value, parameter) { handle = value; }
          auto authority = registries.callableParameter(handle);
          if (authority == zc::none) {
            armRejected = true;
            return zc::none;
          }
          zc::Maybe<PendingConditionalArm> built;
          ZC_IF_SOME(entry, authority) {
            bool matches = false;
            for (const auto& parameterCandidate : parameters) {
              if (parameterCandidate.key == entry.key() && parameterCandidate.type == armType) {
                matches = true;
              }
            }
            if (!matches) {
              armRejected = true;
            } else {
              auto reference = HirParameterReferenceExpression{
                  HirNodeId(), entry.key().clone(), armType, HirValueCategory::Place, armSpan};
              built = PendingConditionalArm{zc::none, zc::mv(reference), zc::none, armType,
                                            armSpan,  zc::none,          armNode};
            }
          }
          return built;
        }
        if (tree.node(armNode).kind == ast::SyntaxKind::BinaryExpr) {
          auto armCallIndex = facts.calls().indexOf(armNode);
          if (armCallIndex == zc::none) {
            armRejected = true;
            return zc::none;
          }
          size_t armCallSlot = 0;
          ZC_IF_SOME(index, armCallIndex) { armCallSlot = index; }
          const auto& armCallFact = facts.calls().entries()[armCallSlot].value;
          const auto& armCall = armCallFact.invocation;
          const auto& armSelected = armCall.selected.variant();
          if (!armSelected.is<checker::checked::PrimitiveCallable>()) {
            armRejected = true;
            return zc::none;
          }
          const auto armOperation =
              armSelected.get<checker::checked::PrimitiveCallable>().operation;
          if (!isScalarArithmeticOperation(armOperation) &&
              !isScalarComparisonOperation(armOperation)) {
            armRejected = true;
            return zc::none;
          }
          if (armCall.arguments.size() != 2 || armCall.resultType != armType ||
              armCall.successType != armType || armCall.receiver != zc::none ||
              armCall.receiverMode != zc::none || armCall.receiverAdjustment != zc::none) {
            armRejected = true;
            return zc::none;
          }
          const auto armOperandType = armCall.arguments[0].sourceType;
          if (armCall.arguments[1].sourceType != armOperandType ||
              armCall.calleeType != armOperandType) {
            armRejected = true;
            return zc::none;
          }
          auto buildLeaf = [&](ast::NodeId operandNode) -> zc::Maybe<PendingConditionalArm> {
            if (tree.node(operandNode).kind == ast::SyntaxKind::IdentExpr) {
              auto leafOwnerBinding = resolvedOwnerLocal(bound.bindings(), operandNode);
              if (leafOwnerBinding != zc::none) {
                for (size_t bindingIndex = 0; bindingIndex < localBindingIds.size();
                     ++bindingIndex) {
                  if (ZC_ASSERT_NONNULL(leafOwnerBinding) == localBindingIds[bindingIndex]) {
                    auto leafSpan = compactRange(tree.node(operandNode).range);
                    if (leafSpan == zc::none) {
                      armRejected = true;
                      return zc::none;
                    }
                    auto reference = HirLocalReferenceExpression{
                        HirNodeId(), hirLocalId(static_cast<uint32_t>(bindingIndex + 1)),
                        armOperandType, HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
                    return PendingConditionalArm{zc::none,
                                                 zc::none,
                                                 zc::mv(reference),
                                                 armOperandType,
                                                 ZC_ASSERT_NONNULL(leafSpan),
                                                 zc::none,
                                                 operandNode};
                  }
                }
              }
              auto leafParameter = resolvedCallableParameter(bound.bindings(), operandNode);
              if (leafParameter == zc::none) {
                armRejected = true;
                return zc::none;
              }
              identity::CallableParameterId leafHandle;
              ZC_IF_SOME(value, leafParameter) { leafHandle = value; }
              auto leafAuthority = registries.callableParameter(leafHandle);
              if (leafAuthority == zc::none) {
                armRejected = true;
                return zc::none;
              }
              zc::Maybe<PendingConditionalArm> leafBuilt;
              ZC_IF_SOME(entry, leafAuthority) {
                bool leafMatches = false;
                for (const auto& parameterCandidate : parameters) {
                  if (parameterCandidate.key == entry.key() &&
                      parameterCandidate.type == armOperandType) {
                    leafMatches = true;
                  }
                }
                auto leafSpan = compactRange(tree.node(operandNode).range);
                if (!leafMatches || leafSpan == zc::none) {
                  armRejected = true;
                } else {
                  auto reference = HirParameterReferenceExpression{
                      HirNodeId(), entry.key().clone(), armOperandType, HirValueCategory::Place,
                      ZC_ASSERT_NONNULL(leafSpan)};
                  leafBuilt =
                      PendingConditionalArm{zc::none,       zc::mv(reference),           zc::none,
                                            armOperandType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                                            operandNode};
                }
              }
              return leafBuilt;
            }
            if (!isScalarLiteral(tree.node(operandNode).kind)) {
              armRejected = true;
              return zc::none;
            }
            auto leafLiteralIndex = facts.literals().indexOf(operandNode);
            if (leafLiteralIndex == zc::none) {
              armRejected = true;
              return zc::none;
            }
            size_t leafLiteralSlot = 0;
            ZC_IF_SOME(index, leafLiteralIndex) { leafLiteralSlot = index; }
            const auto& leafLiteralFact = facts.literals().entries()[leafLiteralSlot].value;
            auto leafSpan = compactRange(tree.node(operandNode).range);
            if (leafSpan == zc::none) {
              armRejected = true;
              return zc::none;
            }
            return PendingConditionalArm{
                leafLiteralFact.literal.clone(), zc::none, zc::none,   armOperandType,
                ZC_ASSERT_NONNULL(leafSpan),     zc::none, operandNode};
          };
          auto armLeft = buildLeaf(armCall.arguments[0].sourceNode);
          auto armRight = buildLeaf(armCall.arguments[1].sourceNode);
          if (armRejected || armLeft == zc::none || armRight == zc::none) { return zc::none; }
          auto armBinary = PendingConditionalArmBinary{
              zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(armLeft))),
              zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(armRight))), armOperandType,
              armOperation};
          return PendingConditionalArm{zc::none, zc::none,          zc::none, armType,
                                       armSpan,  zc::mv(armBinary), armNode};
        }
        auto literalIndex = facts.literals().indexOf(armNode);
        if (literalIndex == zc::none) {
          armRejected = true;
          return zc::none;
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        if (literalFact.type != armType) {
          armRejected = true;
          return zc::none;
        }
        return PendingConditionalArm{
            literalFact.literal.clone(), zc::none, zc::none, armType, armSpan, zc::none, armNode};
      };
      auto thenArm =
          buildLeadingArm(shape.thenReturnValue, callable.success, ZC_ASSERT_NONNULL(thenSpan));
      auto elseArm =
          buildLeadingArm(shape.elseReturnValue, callable.success, ZC_ASSERT_NONNULL(elseSpan));
      if (armRejected || thenArm == zc::none || elseArm == zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      auto leadingPending = PendingLeadingLocalConditionalReturn{
          zc::mv(pendingBindings),
          zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
          zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
          operandType,
          conditionType,
          operation,
          ZC_ASSERT_NONNULL(conditionSpan),
          zc::mv(ZC_ASSERT_NONNULL(thenArm)),
          zc::mv(ZC_ASSERT_NONNULL(elseArm)),
          callable.success,
          ZC_ASSERT_NONNULL(thenSpan),
          ZC_ASSERT_NONNULL(elseSpan),
          returnSpanValue,
          shape.conditionIsUnary || shape.conditionIsBoolReference || shape.conditionIsBoolLiteral,
          shape.conditionIsBoolReference,
          leadingShape.tailStatement};
      pendingFunctions.add(PendingFunctionDeclaration{
          definition.definition, definition.node, callable.success, zc::mv(parameters), zc::none,
          zc::mv(visibilityValue), linkageValue, compactSpan(definition.source), bodySpanValue,
          returnSpanValue, valueSpanValue, zc::mv(orderingKey), shape.body, shape.returnStatement,
          shape.value, zc::none, LeadingLocalConditionalReturn{zc::mv(leadingPending)}});
      return CollectedHirFacts{};
    }
    if (shape.isMatchChainedEquality) {
      // Chained integer match: N literal arms plus one default arm. Build N
      // synthetic equality conditions (scrutinee == literal_i) and N+1
      // arms, then create a PendingChainedConditionalReturn for the
      // lowering pass to materialize as a nested conditional chain.
      auto scrutineeTypeIndex = facts.nodeTypes().indexOf(shape.condition);
      if (scrutineeTypeIndex == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t scrutineeTypeSlot = 0;
      ZC_IF_SOME(index, scrutineeTypeIndex) { scrutineeTypeSlot = index; }
      const auto operandType = facts.nodeTypes().entries()[scrutineeTypeSlot].value;
      auto boolCanonical = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
          type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
      if (!boolCanonical.is<type::semantic::CanonicalTypeData>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto boolInterned =
          semanticTypes.intern(zc::mv(boolCanonical).get<type::semantic::CanonicalTypeData>());
      if (!boolInterned.is<type::SemanticTypeInterned>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto boolType = boolInterned.get<type::SemanticTypeInterned>().id;
      auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
      if (conditionParameter == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      identity::CallableParameterId conditionHandle;
      ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
      auto conditionAuthority = registries.callableParameter(conditionHandle);
      if (conditionAuthority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      zc::Maybe<identity::CallableParameterKey> parameterKey;
      bool parameterMatches = false;
      ZC_IF_SOME(entry, conditionAuthority) {
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key() && candidate.type == operandType) {
            parameterMatches = true;
            parameterKey = entry.key().clone();
            break;
          }
        }
      }
      if (!parameterMatches) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // A destructure arm's value is the pattern binding, not a literal: the
      // lowered arm is a positional payload extraction off the scrutinee
      // parameter (payload at aggregate index 1), the same arm the two-arm
      // destructure carrier builds.
      zc::Maybe<identity::DefId> destructureEnum;
      if (shape.isMatchEnumDestructure) {
        if (shape.matchDestructureBindings.size() != shape.matchChainedLiterals.size() + 1) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto typeLookup = semanticTypes.get(operandType);
        if (!typeLookup.is<type::SemanticTypeLookup>() ||
            !typeLookup.get<type::SemanticTypeLookup>()
                 .data()
                 .is<type::semantic::NominalTypeData>()) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        destructureEnum = typeLookup.get<type::SemanticTypeLookup>()
                              .data()
                              .get<type::semantic::NominalTypeData>()
                              .definition;
      }
      auto chainedArm = [&](ast::NodeId valueNode, size_t bindingIndex,
                            identity::SemanticTypeId resultType,
                            const ir::CompactSpan& armSpan) -> zc::Maybe<PendingConditionalArm> {
        if (destructureEnum != zc::none) {
          if (bindingIndex >= shape.matchDestructureBindings.size()) { return zc::none; }
          // The arm returns its own pattern binding; anything else is a
          // shape the carrier does not claim.
          const auto bindingNode = shape.matchDestructureBindings[bindingIndex];
          if (!tree.contains(valueNode) || !tree.contains(bindingNode) ||
              tree.node(valueNode).kind != ast::SyntaxKind::IdentExpr ||
              tree.node(bindingNode).kind != ast::SyntaxKind::IdentifierPattern ||
              tree.node(valueNode).payload.words[ast::kIdentExprNameWord] !=
                  tree.node(bindingNode).payload.words[ast::kIdentifierPatternNameWord]) {
            return zc::none;
          }
          auto projection = PendingConditionalArmParameterFieldProjection{
              ZC_ASSERT_NONNULL(parameterKey).clone(), operandType,
              ZC_ASSERT_NONNULL(destructureEnum), resultType, 1};
          return PendingConditionalArm{zc::none, zc::none,  zc::none, resultType,        armSpan,
                                       zc::none, valueNode, zc::none, zc::mv(projection)};
        }
        auto literalIndex = facts.literals().indexOf(valueNode);
        if (literalIndex == zc::none) { return zc::none; }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        return PendingConditionalArm{literalFact.literal.clone(),
                                     zc::none,
                                     zc::none,
                                     resultType,
                                     armSpan,
                                     zc::none,
                                     valueNode};
      };
      zc::Vector<PendingChainedConditionalReturn::Entry> entries;
      for (size_t armIndex = 0; armIndex < shape.matchChainedLiterals.size(); ++armIndex) {
        const auto literalNode = shape.matchChainedLiterals[armIndex];
        const auto thenValueNode = shape.matchChainedThenValues[armIndex];
        auto literalIndex = facts.literals().indexOf(literalNode);
        auto literalSpan = compactRange(tree.node(literalNode).range);
        if (literalIndex == zc::none || literalSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        auto leftReference = HirParameterReferenceExpression{
            HirNodeId(), ZC_ASSERT_NONNULL(parameterKey).clone(), operandType,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(conditionSpan)};
        auto leftOperand = PendingConditionalArm{zc::none,
                                                 zc::mv(leftReference),
                                                 zc::none,
                                                 operandType,
                                                 ZC_ASSERT_NONNULL(conditionSpan),
                                                 zc::none,
                                                 shape.condition};
        auto rightOperand =
            PendingConditionalArm{literalFact.literal.clone(),    zc::none, zc::none,   operandType,
                                  ZC_ASSERT_NONNULL(literalSpan), zc::none, literalNode};
        auto equalityCondition = PendingEqualityCondition{zc::mv(leftOperand),
                                                          zc::mv(rightOperand),
                                                          operandType,
                                                          boolType,
                                                          checker::PrimitiveOperation::Eq,
                                                          ZC_ASSERT_NONNULL(conditionSpan),
                                                          false};
        auto thenSpan = compactRange(tree.node(thenValueNode).range);
        if (thenSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto thenArm = chainedArm(thenValueNode, armIndex, thenType, ZC_ASSERT_NONNULL(thenSpan));
        if (thenArm == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        entries.add(PendingChainedConditionalReturn::Entry{zc::mv(equalityCondition),
                                                           zc::mv(ZC_ASSERT_NONNULL(thenArm))});
      }
      auto elseSpan = compactRange(tree.node(shape.matchChainedElseValue).range);
      if (elseSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      auto elseArm = chainedArm(shape.matchChainedElseValue, shape.matchChainedLiterals.size(),
                                elseType, ZC_ASSERT_NONNULL(elseSpan));
      if (elseArm == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      auto chainedReturn =
          PendingChainedConditionalReturn{zc::mv(entries), zc::mv(ZC_ASSERT_NONNULL(elseArm)),
                                          valueSpanValue, shape.matchStatement};
      pendingFunctions.add(PendingFunctionDeclaration{
          definition.definition, definition.node, callable.success, zc::mv(parameters),
          zc::mv(conditionalReceiver), zc::mv(visibilityValue), linkageValue,
          compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
          zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
          ChainedConditionalReturn{zc::mv(chainedReturn)}});
      return CollectedHirFacts{};
    }
    PendingConditionalCondition pendingCondition;
    if (shape.isMatchEquality) {
      // Integer match-equality: synthesize `scrutinee == literal` without
      // an AST BinaryExpr node. The scrutinee resolves to a parameter
      // reference (left operand); the pattern literal provides the right
      // operand and its checked literal fact. The comparison has no call
      // fact or comparison-result node-type fact, so the count equations
      // subtract the phantom terms.
      auto scrutineeTypeIndex = facts.nodeTypes().indexOf(shape.condition);
      auto literalIndex = facts.literals().indexOf(shape.matchEqualityLiteral);
      auto literalSpan = compactRange(tree.node(shape.matchEqualityLiteral).range);
      if (scrutineeTypeIndex == zc::none || literalIndex == zc::none || literalSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t scrutineeTypeSlot = 0;
      size_t literalSlot = 0;
      ZC_IF_SOME(index, scrutineeTypeIndex) { scrutineeTypeSlot = index; }
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto operandType = facts.nodeTypes().entries()[scrutineeTypeSlot].value;
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      auto boolCanonical = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
          type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
      if (!boolCanonical.is<type::semantic::CanonicalTypeData>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto boolInterned =
          semanticTypes.intern(zc::mv(boolCanonical).get<type::semantic::CanonicalTypeData>());
      if (!boolInterned.is<type::SemanticTypeInterned>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto boolType = boolInterned.get<type::SemanticTypeInterned>().id;
      auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
      if (conditionParameter == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      identity::CallableParameterId conditionHandle;
      ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
      auto conditionAuthority = registries.callableParameter(conditionHandle);
      if (conditionAuthority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      zc::Maybe<PendingConditionalArm> leftOperand;
      ZC_IF_SOME(entry, conditionAuthority) {
        bool matches = false;
        for (const auto& parameterCandidate : parameters) {
          if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
            matches = true;
          }
        }
        if (!matches) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto reference = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                         operandType, HirValueCategory::Place,
                                                         ZC_ASSERT_NONNULL(conditionSpan)};
        leftOperand = PendingConditionalArm{
            zc::none, zc::mv(reference), zc::none, operandType, ZC_ASSERT_NONNULL(conditionSpan),
            zc::none, shape.condition};
      }
      auto rightOperand = PendingConditionalArm{literalFact.literal.clone(),
                                                zc::none,
                                                zc::none,
                                                operandType,
                                                ZC_ASSERT_NONNULL(literalSpan),
                                                zc::none,
                                                shape.matchEqualityLiteral};
      pendingCondition.equality = PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                                           zc::mv(rightOperand),
                                                           operandType,
                                                           boolType,
                                                           checker::PrimitiveOperation::Eq,
                                                           ZC_ASSERT_NONNULL(conditionSpan),
                                                           false};
    } else if (shape.conditionIsEquality) {
      // The comparison condition consumes the checked relational call fact
      // whose two arguments are the left and right operands. Each operand is
      // either a parameter reference or a scalar literal; at least one is a
      // parameter, from which the shared operand type is derived.
      auto leftTypeIndex = facts.nodeTypes().indexOf(shape.conditionLeft);
      auto rightTypeIndex = facts.nodeTypes().indexOf(shape.conditionRight);
      auto callIndex = facts.calls().indexOf(shape.condition);
      auto leftSpan = compactRange(tree.node(shape.conditionLeft).range);
      auto rightSpan = compactRange(tree.node(shape.conditionRight).range);
      if (leftTypeIndex == zc::none || rightTypeIndex == zc::none || callIndex == zc::none ||
          leftSpan == zc::none || rightSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t leftTypeSlot = 0;
      size_t rightTypeSlot = 0;
      size_t callSlot = 0;
      ZC_IF_SOME(index, leftTypeIndex) { leftTypeSlot = index; }
      ZC_IF_SOME(index, rightTypeIndex) { rightTypeSlot = index; }
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      const auto operandType = facts.nodeTypes().entries()[leftTypeSlot].value;
      const auto rightType = facts.nodeTypes().entries()[rightTypeSlot].value;
      const auto& callFact = facts.calls().entries()[callSlot].value;
      const auto& call = callFact.invocation;
      const auto& selected = call.selected.variant();
      // Both operand type facts must share the primitive scalar type and the
      // call fact must match the binary-operation contract exactly for one
      // of the six relational comparison operators or the two logical
      // short-circuit operators (all produce bool).
      const auto conditionOp = selected.get<checker::checked::PrimitiveCallable>().operation;
      const bool conditionOpSupported = isScalarComparisonOperation(conditionOp) ||
                                        conditionOp == checker::PrimitiveOperation::LogicalAnd ||
                                        conditionOp == checker::PrimitiveOperation::LogicalOr;
      if (operandType != rightType || callFact.node != shape.condition ||
          !selected.is<checker::checked::PrimitiveCallable>() || !conditionOpSupported ||
          call.calleeType != operandType || call.receiver != zc::none ||
          call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
          call.arguments.size() != 2 || call.arguments[0].sourceNode != shape.conditionLeft ||
          call.arguments[0].sourceType != operandType ||
          call.arguments[1].sourceNode != shape.conditionRight ||
          call.arguments[1].sourceType != operandType || call.successType != conditionType ||
          call.resultType != conditionType || call.substitutions != zc::none ||
          call.witnesses != zc::none || call.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // Build one operand: a parameter operand resolves to a parameter
      // reference; a literal operand consumes its checked literal fact. Both
      // operands must share the derived operand type.
      bool operandRejected = false;
      auto buildOperand =
          [&](ast::NodeId operandNode, bool isLiteral,
              const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingConditionalArm> {
        if (!isLiteral) {
          auto parameter = resolvedCallableParameter(bound.bindings(), operandNode);
          if (parameter == zc::none) {
            operandRejected = true;
            return zc::none;
          }
          identity::CallableParameterId handle;
          ZC_IF_SOME(value, parameter) { handle = value; }
          auto authority = registries.callableParameter(handle);
          if (authority == zc::none) {
            operandRejected = true;
            return zc::none;
          }
          zc::Maybe<PendingConditionalArm> built;
          ZC_IF_SOME(entry, authority) {
            bool matches = false;
            for (const auto& parameterCandidate : parameters) {
              if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
                matches = true;
              }
            }
            if (!matches) {
              operandRejected = true;
            } else {
              auto reference =
                  HirParameterReferenceExpression{HirNodeId(), entry.key().clone(), operandType,
                                                  HirValueCategory::Place, operandSpan};
              built = PendingConditionalArm{zc::none,    zc::mv(reference), zc::none,   operandType,
                                            operandSpan, zc::none,          operandNode};
            }
          }
          return built;
        }
        auto literalIndex = facts.literals().indexOf(operandNode);
        if (literalIndex == zc::none) {
          operandRejected = true;
          return zc::none;
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        return PendingConditionalArm{literalFact.literal.clone(),
                                     zc::none,
                                     zc::none,
                                     operandType,
                                     operandSpan,
                                     zc::none,
                                     operandNode};
      };
      auto leftOperand = buildOperand(shape.conditionLeft, shape.conditionLeftIsLiteral,
                                      ZC_ASSERT_NONNULL(leftSpan));
      auto rightOperand = buildOperand(shape.conditionRight, shape.conditionRightIsLiteral,
                                       ZC_ASSERT_NONNULL(rightSpan));
      if (operandRejected || leftOperand == zc::none || rightOperand == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      pendingCondition.equality =
          PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                   zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                                   operandType,
                                   conditionType,
                                   selected.get<checker::checked::PrimitiveCallable>().operation,
                                   ZC_ASSERT_NONNULL(conditionSpan),
                                   false,
                                   shape.condition};
    } else if (shape.conditionIsUnary) {
      // The unary `!x` condition desugars to `x == false`. The operand is
      // a parameter reference or a scalar literal; the synthetic false
      // operand has no AST node and carries no checker-produced fact. The
      // desugared comparison reuses the equality condition path.
      auto operandTypeIndex = facts.nodeTypes().indexOf(shape.conditionUnaryOperand);
      auto callIndex = facts.calls().indexOf(shape.condition);
      auto operandSpan = compactRange(tree.node(shape.conditionUnaryOperand).range);
      if (operandTypeIndex == zc::none || callIndex == zc::none || operandSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t operandTypeSlot = 0;
      size_t callSlot = 0;
      ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      const auto operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
      const auto& callFact = facts.calls().entries()[callSlot].value;
      const auto& call = callFact.invocation;
      const auto& selected = call.selected.variant();
      // The call fact must match the primitive-unary contract: one argument
      // (the operand), a LogicalNot primitive callable, and a bool result.
      if (callFact.node != shape.condition || !selected.is<checker::checked::PrimitiveCallable>() ||
          selected.get<checker::checked::PrimitiveCallable>().operation !=
              checker::PrimitiveOperation::LogicalNot ||
          call.calleeType != operandType || call.receiver != zc::none ||
          call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
          call.arguments.size() != 1 ||
          call.arguments[0].sourceNode != shape.conditionUnaryOperand ||
          call.arguments[0].sourceType != operandType || call.successType != conditionType ||
          call.resultType != conditionType || call.substitutions != zc::none ||
          call.witnesses != zc::none || call.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // Build the real operand: a parameter reference or a scalar literal.
      bool operandRejected = false;
      zc::Maybe<PendingConditionalArm> realOperand;
      if (!shape.conditionUnaryOperandIsLiteral) {
        auto parameter = resolvedCallableParameter(bound.bindings(), shape.conditionUnaryOperand);
        if (parameter == zc::none) {
          operandRejected = true;
        } else {
          identity::CallableParameterId handle;
          ZC_IF_SOME(value, parameter) { handle = value; }
          auto authority = registries.callableParameter(handle);
          if (authority == zc::none) {
            operandRejected = true;
          } else {
            ZC_IF_SOME(entry, authority) {
              bool matches = false;
              for (const auto& parameterCandidate : parameters) {
                if (parameterCandidate.key == entry.key() &&
                    parameterCandidate.type == operandType) {
                  matches = true;
                }
              }
              if (!matches) {
                operandRejected = true;
              } else {
                auto reference = HirParameterReferenceExpression{
                    HirNodeId(), entry.key().clone(), operandType, HirValueCategory::Place,
                    ZC_ASSERT_NONNULL(operandSpan)};
                realOperand = PendingConditionalArm{zc::none,
                                                    zc::mv(reference),
                                                    zc::none,
                                                    operandType,
                                                    ZC_ASSERT_NONNULL(operandSpan),
                                                    zc::none,
                                                    shape.conditionUnaryOperand};
              }
            }
          }
        }
      } else {
        auto literalIndex = facts.literals().indexOf(shape.conditionUnaryOperand);
        if (literalIndex == zc::none) {
          operandRejected = true;
        } else {
          size_t literalSlot = 0;
          ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          realOperand = PendingConditionalArm{literalFact.literal.clone(),
                                              zc::none,
                                              zc::none,
                                              operandType,
                                              ZC_ASSERT_NONNULL(operandSpan),
                                              zc::none,
                                              shape.conditionUnaryOperand};
        }
      }
      if (operandRejected || realOperand == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // The synthetic false operand: `!x` desugars to `x == false`.
      auto syntheticValue = checker::checked::CanonicalConstValue::boolean(false);
      auto syntheticOperand = PendingConditionalArm{zc::mv(syntheticValue), zc::none, zc::none,
                                                    operandType, ZC_ASSERT_NONNULL(conditionSpan)};
      pendingCondition.equality = PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(realOperand)),
                                                           zc::mv(syntheticOperand),
                                                           operandType,
                                                           conditionType,
                                                           checker::PrimitiveOperation::Eq,
                                                           ZC_ASSERT_NONNULL(conditionSpan),
                                                           true};
    } else if (shape.hasMatchGuard) {
      // Match-guard: the condition is a conjunction of the scrutinee bool
      // parameter and the guard comparison. The scrutinee resolves to a
      // parameter reference (the bare-parameter path); the guard resolves
      // to an equality condition whose operands are a parameter reference
      // and a scalar literal. The HIR builder materializes the guard
      // comparison and the conjunction (BitAnd) as two primitive binaries,
      // keeping the four-block diamond CFG.
      auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
      if (conditionParameter == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      identity::CallableParameterId conditionHandle;
      ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
      auto conditionAuthority = registries.callableParameter(conditionHandle);
      if (conditionAuthority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      zc::Maybe<HirParameterReferenceExpression> scrutineeRef;
      ZC_IF_SOME(entry, conditionAuthority) {
        scrutineeRef = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                       conditionType, HirValueCategory::Place,
                                                       ZC_ASSERT_NONNULL(conditionSpan)};
      }
      if (scrutineeRef == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // The guard is a BinaryExpr whose one operand is a bare identifier
      // (parameter reference) and whose other operand is a scalar literal.
      const ast::NodeId guardLeft(
          tree.node(shape.matchGuard).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId guardRight(
          tree.node(shape.matchGuard).payload.words[ast::kBinaryExprRhsWord]);
      const bool guardLeftIsIdent =
          tree.contains(guardLeft) && tree.node(guardLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool guardRightIsIdent =
          tree.contains(guardRight) && tree.node(guardRight).kind == ast::SyntaxKind::IdentExpr;
      if (guardLeftIsIdent == guardRightIsIdent) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const ast::NodeId guardParamNode = guardLeftIsIdent ? guardLeft : guardRight;
      const ast::NodeId guardLiteralNode = guardLeftIsIdent ? guardRight : guardLeft;
      auto guardLeftTypeIndex = facts.nodeTypes().indexOf(guardLeft);
      auto guardRightTypeIndex = facts.nodeTypes().indexOf(guardRight);
      auto guardCallIndex = facts.calls().indexOf(shape.matchGuard);
      auto guardLeftSpan = compactRange(tree.node(guardLeft).range);
      auto guardRightSpan = compactRange(tree.node(guardRight).range);
      if (guardLeftTypeIndex == zc::none || guardRightTypeIndex == zc::none ||
          guardCallIndex == zc::none || guardLeftSpan == zc::none || guardRightSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t guardLeftTypeSlot = 0;
      size_t guardRightTypeSlot = 0;
      size_t guardCallSlot = 0;
      ZC_IF_SOME(index, guardLeftTypeIndex) { guardLeftTypeSlot = index; }
      ZC_IF_SOME(index, guardRightTypeIndex) { guardRightTypeSlot = index; }
      ZC_IF_SOME(index, guardCallIndex) { guardCallSlot = index; }
      const auto guardOperandType = facts.nodeTypes().entries()[guardLeftTypeSlot].value;
      const auto guardRightType = facts.nodeTypes().entries()[guardRightTypeSlot].value;
      const auto& guardCallFact = facts.calls().entries()[guardCallSlot].value;
      const auto& guardCall = guardCallFact.invocation;
      const auto& guardSelected = guardCall.selected.variant();
      const auto guardOp = guardSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (guardOperandType != guardRightType || guardCallFact.node != shape.matchGuard ||
          !guardSelected.is<checker::checked::PrimitiveCallable>() ||
          !isScalarComparisonOperation(guardOp) || guardCall.calleeType != guardOperandType ||
          guardCall.receiver != zc::none || guardCall.receiverMode != zc::none ||
          guardCall.receiverAdjustment != zc::none || guardCall.arguments.size() != 2 ||
          guardCall.arguments[0].sourceNode != guardLeft ||
          guardCall.arguments[0].sourceType != guardOperandType ||
          guardCall.arguments[1].sourceNode != guardRight ||
          guardCall.arguments[1].sourceType != guardOperandType ||
          guardCall.successType != conditionType || guardCall.resultType != conditionType ||
          guardCall.substitutions != zc::none || guardCall.witnesses != zc::none ||
          guardCall.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // Build the guard parameter operand.
      auto guardParameter = resolvedCallableParameter(bound.bindings(), guardParamNode);
      if (guardParameter == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      identity::CallableParameterId guardParamHandle;
      ZC_IF_SOME(value, guardParameter) { guardParamHandle = value; }
      auto guardParamAuthority = registries.callableParameter(guardParamHandle);
      if (guardParamAuthority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      zc::Maybe<PendingConditionalArm> guardParamArm;
      ZC_IF_SOME(entry, guardParamAuthority) {
        bool matches = false;
        for (const auto& parameterCandidate : parameters) {
          if (parameterCandidate.key == entry.key() &&
              parameterCandidate.type == guardOperandType) {
            matches = true;
          }
        }
        if (!matches) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto reference = HirParameterReferenceExpression{
            HirNodeId(), entry.key().clone(), guardOperandType, HirValueCategory::Place,
            (guardLeftIsIdent ? ZC_ASSERT_NONNULL(guardLeftSpan)
                              : ZC_ASSERT_NONNULL(guardRightSpan))};
        guardParamArm =
            PendingConditionalArm{zc::none,
                                  zc::mv(reference),
                                  zc::none,
                                  guardOperandType,
                                  (guardLeftIsIdent ? ZC_ASSERT_NONNULL(guardLeftSpan)
                                                    : ZC_ASSERT_NONNULL(guardRightSpan)),
                                  zc::none,
                                  guardParamNode};
      }
      if (guardParamArm == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // Build the guard literal operand.
      auto guardLiteralIndex = facts.literals().indexOf(guardLiteralNode);
      if (guardLiteralIndex == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t guardLiteralSlot = 0;
      ZC_IF_SOME(index, guardLiteralIndex) { guardLiteralSlot = index; }
      const auto& guardLiteralFact = facts.literals().entries()[guardLiteralSlot].value;
      auto guardLiteralArm = PendingConditionalArm{
          guardLiteralFact.literal.clone(),
          zc::none,
          zc::none,
          guardOperandType,
          (guardLeftIsIdent ? ZC_ASSERT_NONNULL(guardRightSpan) : ZC_ASSERT_NONNULL(guardLeftSpan)),
          zc::none,
          guardLiteralNode};
      // The guard comparison condition. The left operand is the parameter
      // and the right operand is the literal when the guard source is
      // `param <op> literal`; the roles swap for `literal <op> param`.
      auto guardEquality = PendingEqualityCondition{
          guardLeftIsIdent ? zc::mv(ZC_ASSERT_NONNULL(guardParamArm)) : zc::mv(guardLiteralArm),
          guardLeftIsIdent ? zc::mv(guardLiteralArm) : zc::mv(ZC_ASSERT_NONNULL(guardParamArm)),
          guardOperandType,
          conditionType,
          guardOp,
          ZC_ASSERT_NONNULL(conditionSpan),
          false,
          shape.matchGuard};
      pendingCondition.conjunctive = PendingConjunctiveCondition{
          zc::mv(ZC_ASSERT_NONNULL(scrutineeRef)), zc::mv(guardEquality),
          ZC_ASSERT_NONNULL(conditionSpan), shape.matchGuard};
    } else if (shape.conditionIsCall) {
      // A direct call condition: `if (f(args))`. The checked call fact on
      // the condition node resolves to a DirectCallable whose callee is a
      // free function. The call result is bool and drives the conditional.
      // The HIR builder materializes the call as a HirDirectCallExpression;
      // the MIR builder evaluates it into a temporary before SwitchInt.
      const auto& sourceCall = tree.node(shape.condition);
      const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeList arguments{sourceCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                    sourceCall.payload.words[ast::kCallExpressionArgsSizeWord]};
      auto calleeTypeIndex = facts.nodeTypes().indexOf(calleeNode);
      auto checkedCallIndex = facts.calls().indexOf(shape.condition);
      auto callKey = checkedNodeKey(tree, shape.condition);
      auto dispatchIndex =
          callKey == zc::none ? zc::none : findDispatchFact(ZC_ASSERT_NONNULL(callKey));
      auto callee = resolvedDefinition(bound.bindings(), calleeNode);
      if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(arguments) || calleeTypeIndex == zc::none ||
          checkedCallIndex == zc::none || callKey == zc::none || dispatchIndex == zc::none ||
          callee == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t calleeTypeSlot = 0;
      size_t checkedCallSlot = 0;
      size_t dispatchSlot = 0;
      ZC_IF_SOME(index, calleeTypeIndex) { calleeTypeSlot = index; }
      ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
      ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
      const auto& checkedCall = facts.calls().entries()[checkedCallSlot].value;
      const auto& invocation = checkedCall.invocation;
      const auto& selected = invocation.selected.variant();
      const auto& dispatch = dispatchRows[dispatchSlot];
      const auto& target = dispatch.fact.target.variant();
      const auto& transform = dispatch.fact.resultTransform.variant();
      bool dispatchOwnerMatches = false;
      ZC_IF_SOME(owner, dispatch.owner) { dispatchOwnerMatches = owner == definition.definition; }
      if (!selected.is<checker::checked::DirectCallable>() ||
          selected.get<checker::checked::DirectCallable>().callee != ZC_ASSERT_NONNULL(callee) ||
          invocation.calleeType != facts.nodeTypes().entries()[calleeTypeSlot].value ||
          invocation.successType != conditionType || invocation.resultType != conditionType ||
          invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
          invocation.receiverAdjustment != zc::none ||
          invocation.arguments.size() != arguments.size || invocation.substitutions != zc::none ||
          invocation.witnesses != zc::none || invocation.raises != zc::none ||
          !dispatchOwnerMatches || !target.is<checker::dispatch::DirectTarget>() ||
          target.get<checker::dispatch::DirectTarget>().callee != ZC_ASSERT_NONNULL(callee) ||
          !transform.is<checker::dispatch::IdentityResultTransform>() ||
          dispatch.fact.receiver != zc::none || dispatch.fact.arguments.size() != arguments.size ||
          dispatch.fact.successType != conditionType || dispatch.fact.resultType != conditionType ||
          dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
          dispatch.fact.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // Build the call arguments: each is a scalar literal or a parameter
      // reference, matching the shape classification contract.
      zc::Vector<HirDirectCallArgument> callArguments;
      const auto argumentNodes = tree.list(arguments);
      for (size_t index = 0; index < argumentNodes.size(); ++index) {
        const auto argument = argumentNodes[index];
        auto argumentTypeIndex = facts.nodeTypes().indexOf(argument);
        auto argumentSpan = compactRange(tree.node(argument).range);
        const bool isLiteralArgument =
            tree.contains(argument) && isScalarLiteral(tree.node(argument).kind);
        const bool isParameterArgument =
            tree.contains(argument) && tree.node(argument).kind == ast::SyntaxKind::IdentExpr;
        if ((!isLiteralArgument && !isParameterArgument) || argumentTypeIndex == zc::none ||
            argumentSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t argumentTypeSlot = 0;
        ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
        const auto& checkedArgument = invocation.arguments[index];
        const auto& dispatchArgument = dispatch.fact.arguments[index];
        const auto argumentType = facts.nodeTypes().entries()[argumentTypeSlot].value;
        if (checkedArgument.sourceNode != argument || checkedArgument.sourceType != argumentType ||
            checkedArgument.parameterType != argumentType ||
            checkedArgument.adjustment != zc::none || dispatchArgument.sourceType != argumentType ||
            dispatchArgument.parameterType != argumentType ||
            dispatchArgument.adjustment != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        if (isLiteralArgument) {
          auto literalIndex = facts.literals().indexOf(argument);
          if (literalIndex == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
          const auto& literal = facts.literals().entries()[literalSlot].value;
          if (literal.node != argument || literal.type != argumentType) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          zc::Maybe<identity::CallableParameterKey> noParameter;
          callArguments.add(HirDirectCallArgument{argumentType, literal.literal.clone(),
                                                  zc::mv(noParameter), zc::none, zc::none, zc::none,
                                                  ZC_ASSERT_NONNULL(argumentSpan)});
        } else {
          auto parameter = resolvedCallableParameter(bound.bindings(), argument);
          if (parameter == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          identity::CallableParameterId handle;
          ZC_IF_SOME(value, parameter) { handle = value; }
          auto authority = registries.callableParameter(handle);
          if (authority == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          zc::Maybe<identity::CallableParameterKey> parameterKey;
          ZC_IF_SOME(entry, authority) {
            bool matches = false;
            for (const auto& parameterCandidate : parameters) {
              if (parameterCandidate.key == entry.key() &&
                  parameterCandidate.type == argumentType) {
                matches = true;
              }
            }
            if (!matches) {
              return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                   ir::IrFailureKind::InvalidFact, module,
                                                   registries, ordinal + 2);
            }
            parameterKey = entry.key().clone();
          }
          zc::Maybe<checker::checked::CanonicalConstValue> noValue;
          callArguments.add(HirDirectCallArgument{argumentType, zc::mv(noValue),
                                                  zc::mv(parameterKey), zc::none, zc::none,
                                                  zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
        }
      }
      pendingCondition.call = PendingCallCondition{
          HirDirectCallExpression{HirNodeId(), ZC_ASSERT_NONNULL(callee), invocation.calleeType,
                                  conditionType, zc::mv(callArguments), zc::none, zc::none,
                                  ZC_ASSERT_NONNULL(conditionSpan)},
          ZC_ASSERT_NONNULL(conditionSpan), shape.condition};
    } else {
      auto conditionParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
      if (conditionParameter == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      identity::CallableParameterId conditionHandle;
      ZC_IF_SOME(value, conditionParameter) { conditionHandle = value; }
      auto conditionAuthority = registries.callableParameter(conditionHandle);
      if (conditionAuthority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      ZC_IF_SOME(entry, conditionAuthority) {
        pendingCondition.parameter = HirParameterReferenceExpression{
            HirNodeId(), entry.key().clone(), conditionType, HirValueCategory::Place,
            ZC_ASSERT_NONNULL(conditionSpan)};
      }
    }
    // Build one conditional arm from its return-value node. A scalar-literal
    // arm carries the checked literal fact; a bare-identifier arm resolves to
    // a function parameter reference (no literal fact is required for it); a
    // binary arm resolves the checked call fact and lowers its two leaf
    // operands into a primitive binary operation. An enum-destructure arm
    // resolves the pattern binding to a positional field extraction off the
    // scrutinee parameter (payload at field index 1).
    bool armRejected = false;
    auto buildArm = [&](ast::NodeId armNode, identity::SemanticTypeId armType,
                        const ir::CompactSpan& armSpan,
                        zc::Maybe<ast::NodeId> patternBinding) -> zc::Maybe<PendingConditionalArm> {
      if (tree.node(armNode).kind == ast::SyntaxKind::IdentExpr) {
        // Enum destructure: the arm is a pattern binding, not a callable
        // parameter. Resolve the scrutinee parameter and synthesize a
        // positional field extraction (payload at aggregate index 1).
        if (shape.isMatchEnumDestructure && patternBinding != zc::none) {
          const auto armName = tree.node(armNode).payload.words[ast::kIdentExprNameWord];
          const auto bindingName = tree.node(ZC_ASSERT_NONNULL(patternBinding))
                                       .payload.words[ast::kIdentifierPatternNameWord];
          if (armName == bindingName) {
            auto scrutineeParameter = resolvedCallableParameter(bound.bindings(), shape.condition);
            if (scrutineeParameter == zc::none) {
              armRejected = true;
              return zc::none;
            }
            identity::CallableParameterId scrutineeHandle;
            ZC_IF_SOME(value, scrutineeParameter) { scrutineeHandle = value; }
            auto scrutineeAuthority = registries.callableParameter(scrutineeHandle);
            if (scrutineeAuthority == zc::none) {
              armRejected = true;
              return zc::none;
            }
            zc::Maybe<PendingConditionalArm> built;
            ZC_IF_SOME(entry, scrutineeAuthority) {
              bool matches = false;
              for (const auto& parameterCandidate : parameters) {
                if (parameterCandidate.key == entry.key() &&
                    parameterCandidate.type == conditionType) {
                  matches = true;
                }
              }
              if (!matches) {
                armRejected = true;
              } else {
                // Resolve the enum definition's DefId from the scrutinee's
                // nominal type for fact correlation.
                auto typeLookup = semanticTypes.get(conditionType);
                if (!typeLookup.is<type::SemanticTypeLookup>()) {
                  armRejected = true;
                } else {
                  const auto& typeData = typeLookup.get<type::SemanticTypeLookup>().data();
                  if (!typeData.is<type::semantic::NominalTypeData>()) {
                    armRejected = true;
                  } else {
                    const auto& nominal = typeData.get<type::semantic::NominalTypeData>();
                    auto projection = PendingConditionalArmParameterFieldProjection{
                        entry.key().clone(), conditionType, nominal.definition, armType, 1};
                    built = PendingConditionalArm{zc::none, zc::none, zc::none,
                                                  armType,  armSpan,  zc::none,
                                                  armNode,  zc::none, zc::mv(projection)};
                  }
                }
              }
            }
            return built;
          }
        }
        auto parameter = resolvedCallableParameter(bound.bindings(), armNode);
        if (parameter == zc::none) {
          armRejected = true;
          return zc::none;
        }
        identity::CallableParameterId handle;
        ZC_IF_SOME(value, parameter) { handle = value; }
        auto authority = registries.callableParameter(handle);
        if (authority == zc::none) {
          armRejected = true;
          return zc::none;
        }
        zc::Maybe<PendingConditionalArm> built;
        ZC_IF_SOME(entry, authority) {
          bool matches = false;
          for (const auto& parameterCandidate : parameters) {
            if (parameterCandidate.key == entry.key() && parameterCandidate.type == armType) {
              matches = true;
            }
          }
          if (!matches) {
            armRejected = true;
          } else {
            auto reference = HirParameterReferenceExpression{
                HirNodeId(), entry.key().clone(), armType, HirValueCategory::Place, armSpan};
            built = PendingConditionalArm{zc::none, zc::mv(reference), zc::none, armType,
                                          armSpan,  zc::none,          armNode};
          }
        }
        return built;
      }
      if (tree.node(armNode).kind == ast::SyntaxKind::BinaryExpr) {
        // An arithmetic or comparison arm (`0 - x`, `a < b`): resolve the
        // checked call fact and lower the two leaf operands into a binary
        // arm. The operands are bare parameter references or scalar
        // literals; nested binaries keep their own future shape.
        auto armCallIndex = facts.calls().indexOf(armNode);
        if (armCallIndex == zc::none) {
          armRejected = true;
          return zc::none;
        }
        size_t armCallSlot = 0;
        ZC_IF_SOME(index, armCallIndex) { armCallSlot = index; }
        const auto& armCallFact = facts.calls().entries()[armCallSlot].value;
        const auto& armCall = armCallFact.invocation;
        const auto& armSelected = armCall.selected.variant();
        if (!armSelected.is<checker::checked::PrimitiveCallable>()) {
          armRejected = true;
          return zc::none;
        }
        const auto armOperation = armSelected.get<checker::checked::PrimitiveCallable>().operation;
        if (!isScalarArithmeticOperation(armOperation) &&
            !isScalarComparisonOperation(armOperation)) {
          armRejected = true;
          return zc::none;
        }
        if (armCall.arguments.size() != 2 || armCall.resultType != armType ||
            armCall.successType != armType || armCall.receiver != zc::none ||
            armCall.receiverMode != zc::none || armCall.receiverAdjustment != zc::none) {
          armRejected = true;
          return zc::none;
        }
        const auto armOperandType = armCall.arguments[0].sourceType;
        if (armCall.arguments[1].sourceType != armOperandType ||
            armCall.calleeType != armOperandType) {
          armRejected = true;
          return zc::none;
        }
        auto buildLeaf = [&](ast::NodeId operandNode) -> zc::Maybe<PendingConditionalArm> {
          if (tree.node(operandNode).kind == ast::SyntaxKind::IdentExpr) {
            auto parameter = resolvedCallableParameter(bound.bindings(), operandNode);
            if (parameter == zc::none) {
              armRejected = true;
              return zc::none;
            }
            identity::CallableParameterId leafHandle;
            ZC_IF_SOME(value, parameter) { leafHandle = value; }
            auto leafAuthority = registries.callableParameter(leafHandle);
            if (leafAuthority == zc::none) {
              armRejected = true;
              return zc::none;
            }
            zc::Maybe<PendingConditionalArm> leafBuilt;
            ZC_IF_SOME(entry, leafAuthority) {
              bool leafMatches = false;
              for (const auto& parameterCandidate : parameters) {
                if (parameterCandidate.key == entry.key() &&
                    parameterCandidate.type == armOperandType) {
                  leafMatches = true;
                }
              }
              auto leafSpan = compactRange(tree.node(operandNode).range);
              if (!leafMatches || leafSpan == zc::none) {
                armRejected = true;
              } else {
                auto reference = HirParameterReferenceExpression{
                    HirNodeId(), entry.key().clone(), armOperandType, HirValueCategory::Place,
                    ZC_ASSERT_NONNULL(leafSpan)};
                leafBuilt =
                    PendingConditionalArm{zc::none,       zc::mv(reference),           zc::none,
                                          armOperandType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                                          operandNode};
              }
            }
            return leafBuilt;
          }
          if (!isScalarLiteral(tree.node(operandNode).kind)) {
            armRejected = true;
            return zc::none;
          }
          auto leafLiteralIndex = facts.literals().indexOf(operandNode);
          if (leafLiteralIndex == zc::none) {
            armRejected = true;
            return zc::none;
          }
          size_t leafLiteralSlot = 0;
          ZC_IF_SOME(index, leafLiteralIndex) { leafLiteralSlot = index; }
          const auto& leafLiteralFact = facts.literals().entries()[leafLiteralSlot].value;
          auto leafSpan = compactRange(tree.node(operandNode).range);
          if (leafSpan == zc::none) {
            armRejected = true;
            return zc::none;
          }
          return PendingConditionalArm{
              leafLiteralFact.literal.clone(), zc::none, zc::none,   armOperandType,
              ZC_ASSERT_NONNULL(leafSpan),     zc::none, operandNode};
        };
        auto armLeft = buildLeaf(armCall.arguments[0].sourceNode);
        auto armRight = buildLeaf(armCall.arguments[1].sourceNode);
        if (armRejected || armLeft == zc::none || armRight == zc::none) { return zc::none; }
        auto armBinary = PendingConditionalArmBinary{
            zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(armLeft))),
            zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(armRight))), armOperandType,
            armOperation};
        return PendingConditionalArm{zc::none, zc::none,          zc::none, armType,
                                     armSpan,  zc::mv(armBinary), armNode};
      }
      auto literalIndex = facts.literals().indexOf(armNode);
      if (literalIndex == zc::none) {
        armRejected = true;
        return zc::none;
      }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      return PendingConditionalArm{
          literalFact.literal.clone(), zc::none, zc::none, armType, armSpan, zc::none, armNode};
    };
    zc::Maybe<ast::NodeId> thenPatternBinding;
    zc::Maybe<ast::NodeId> elsePatternBinding;
    if (shape.isMatchEnumDestructure && shape.matchDestructureBindings.size() >= 2) {
      thenPatternBinding = shape.matchDestructureBindings[0];
      elsePatternBinding = shape.matchDestructureBindings[1];
    }
    auto thenArm =
        buildArm(shape.thenReturnValue, thenType, ZC_ASSERT_NONNULL(thenSpan), thenPatternBinding);
    auto elseArm =
        buildArm(shape.elseReturnValue, elseType, ZC_ASSERT_NONNULL(elseSpan), elsePatternBinding);
    if (armRejected || thenArm == zc::none || elseArm == zc::none) {
      // A conditional arm that is neither a scalar literal, a bare parameter
      // reference, nor a one-level arithmetic/comparison binary is legal
      // source the lowering carrier does not implement yet. Drain it as a
      // per-definition capability rejection (ZOM4099) rather than an
      // internal invalid-fact incident.
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    {
      auto conditionalReturn =
          PendingConditionalReturn{zc::mv(pendingCondition),
                                   zc::mv(ZC_ASSERT_NONNULL(thenArm)),
                                   zc::mv(ZC_ASSERT_NONNULL(elseArm)),
                                   valueSpanValue,
                                   shape.isMatchReturn,
                                   shape.matchHasDefaultArm,
                                   shape.isMatchEquality,
                                   shape.hasMatchGuard,
                                   shape.isMatchReturn ? shape.matchStatement : shape.condition};
      pendingFunctions.add(PendingFunctionDeclaration{
          definition.definition, definition.node, callable.success, zc::mv(parameters),
          zc::mv(conditionalReceiver), zc::mv(visibilityValue), linkageValue,
          compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
          zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
          ConditionalReturn{zc::mv(conditionalReturn)}});
    }
    return CollectedHirFacts{};
  }
  if (shape.returnsComparison) {
    // Comparison-return shape: `return <a CMP b>`. The comparison result is
    // the function's bool return value. This consumes the same checked
    // relational call fact as the equality-conditional condition, but the
    // result flows into the Return terminator rather than a SwitchInt.
    auto nodeTypeIndex = facts.nodeTypes().indexOf(shape.value);
    auto leftTypeIndex = facts.nodeTypes().indexOf(shape.comparisonLeft);
    auto rightTypeIndex = facts.nodeTypes().indexOf(shape.comparisonRight);
    auto callIndex = facts.calls().indexOf(shape.value);
    auto bodySpan = compactRange(tree.node(shape.body).range);
    auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
    auto valueSpan = compactRange(tree.node(shape.value).range);
    auto leftSpan = compactRange(tree.node(shape.comparisonLeft).range);
    auto rightSpan = compactRange(tree.node(shape.comparisonRight).range);
    if (nodeTypeIndex == zc::none || leftTypeIndex == zc::none || rightTypeIndex == zc::none ||
        callIndex == zc::none || bodySpan == zc::none || returnSpan == zc::none ||
        valueSpan == zc::none || leftSpan == zc::none || rightSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
    checker::signature::MemberSignatureScope comparisonMemberScopeValue;
    zc::Maybe<checker::signature::MemberSignatureScope> comparisonMemberScope;
    if (isMethod) {
      if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
          !signature.scope.variant().is<checker::signature::MemberSignatureScope>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      comparisonMemberScope =
          signature.scope.variant().get<checker::signature::MemberSignatureScope>();
      comparisonMemberScopeValue = ZC_ASSERT_NONNULL(comparisonMemberScope);
    } else if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
               !signature.scope.variant()
                    .is<checker::signature::ModuleDefinitionSignatureScope>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    zc::Maybe<HirVisibility> functionVisibility;
    if (isMethod) {
      functionVisibility = memberVisibility(comparisonMemberScopeValue.visibility, module);
    } else {
      const auto& root = signatures.roots[rootSlot];
      functionVisibility = visibility(root.visibility);
    }
    auto functionLinkage = linkage(callable);
    size_t nodeTypeSlot = 0;
    ZC_IF_SOME(index, nodeTypeIndex) { nodeTypeSlot = index; }
    const auto resultType = facts.nodeTypes().entries()[nodeTypeSlot].value;
    const bool comparisonModuleMembershipValid =
        isMethod ? definitionBelongsToModule(definition, bound.definitions())
                 : (signatures.roots[rootSlot].sourceModule == module &&
                    signatures.roots[rootSlot].canonicalDefinition == definition.definition);
    // See the conditional-return arm: a raises clause here is a capability
    // boundary, not a broken fact.
    if (callable.raises != zc::none ||
        (isMethod && callable.receiver != zc::none &&
         ZC_ASSERT_NONNULL(callable.receiver).mode != checker::signature::ReceiverMode::Shared)) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    if (functionVisibility == zc::none || functionLinkage == zc::none ||
        signature.definitionKind !=
            (isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function) ||
        !comparisonModuleMembershipValid || (!isMethod && callable.receiver != zc::none) ||
        (isMethod && callable.receiver == zc::none) || callable.success != resultType ||
        !(signature.declarationSpan == definition.source)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const ast::NodeId parameterListNode(
        tree.node(definition.node)
            .payload
            .words[isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord]);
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
    // A method's AST parameter list leads with the implicit `this`
    // receiver, which is carried separately and never enters `parameters`.
    if (!tree.contains(parameterNodes) || parameterNodes.size < callable.parameters.size()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const size_t comparisonReceiverCount = parameterNodes.size - callable.parameters.size();
    if ((!isMethod && comparisonReceiverCount != 0) || (isMethod && comparisonReceiverCount > 1)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Vector<HirParameter> parameters(callable.parameters.size());
    for (size_t index = 0; index < callable.parameters.size(); ++index) {
      const auto parameterNode = tree.list(parameterNodes)[comparisonReceiverCount + index];
      const auto& parameter = callable.parameters[index];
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
      ZC_IF_SOME(span, parameterSpan) {
        parameters.add(HirParameter{parameter.parameter.clone(), parameter.type, span});
      }
    }
    zc::Maybe<HirParameter> comparisonReceiver;
    if (isMethod) {
      ZC_IF_SOME(receiver, callable.receiver) {
        if (comparisonMemberScope == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto owner = ZC_ASSERT_NONNULL(comparisonMemberScope).owner;
        if (owner == definition.definition) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto selfType = parametricSelfType(owner, semanticTypes, localSignatures);
        if (selfType == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto built = buildMethodReceiverParameter(definition, ZC_ASSERT_NONNULL(selfType), receiver,
                                                  bound, sourceFiles, registries, semanticTypes);
        if (built == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        comparisonReceiver = zc::mv(built);
      }
      if (comparisonReceiver == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
    }
    if (!typeExists(callable.success, checkedTypes) ||
        (comparisonReceiver != zc::none &&
         !typeExists(ZC_ASSERT_NONNULL(comparisonReceiver).type, checkedTypes))) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    if (isExistentialSemanticType(checkedTypes, callable.success)) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    size_t leftTypeSlot = 0;
    size_t rightTypeSlot = 0;
    size_t callSlot = 0;
    ZC_IF_SOME(index, leftTypeIndex) { leftTypeSlot = index; }
    ZC_IF_SOME(index, rightTypeIndex) { rightTypeSlot = index; }
    ZC_IF_SOME(index, callIndex) { callSlot = index; }
    const auto operandType = facts.nodeTypes().entries()[leftTypeSlot].value;
    const auto rightType = facts.nodeTypes().entries()[rightTypeSlot].value;
    const auto& callFact = facts.calls().entries()[callSlot].value;
    const auto& call = callFact.invocation;
    const auto& selected = call.selected.variant();
    // The call fact must match the primitive-binary contract exactly for one
    // of the supported operators. A comparison produces the bool return type;
    // an arithmetic/bitwise operator produces the operand type, so for
    // arithmetic the function return type (resultType) equals operandType.
    const auto selectedOperation =
        selected.is<checker::checked::PrimitiveCallable>()
            ? zc::Maybe<checker::PrimitiveOperation>(
                  selected.get<checker::checked::PrimitiveCallable>().operation)
            : zc::Maybe<checker::PrimitiveOperation>(zc::none);
    bool operationSupported = false;
    ZC_IF_SOME(op, selectedOperation) {
      operationSupported = isScalarComparisonOperation(op) ||
                           (isScalarArithmeticOperation(op) && resultType == operandType);
    }
    if (operandType != rightType || callFact.node != shape.value || !operationSupported ||
        call.calleeType != operandType || call.receiver != zc::none ||
        call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
        call.arguments.size() != 2 || call.arguments[0].sourceNode != shape.comparisonLeft ||
        call.arguments[0].sourceType != operandType ||
        call.arguments[1].sourceNode != shape.comparisonRight ||
        call.arguments[1].sourceType != operandType || call.successType != resultType ||
        call.resultType != resultType || call.substitutions != zc::none ||
        call.witnesses != zc::none || call.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    HirVisibility visibilityValue = HirVisibility::external();
    HirLinkage linkageValue = HirLinkage::Internal;
    ZC_IF_SOME(value, functionVisibility) { visibilityValue = zc::mv(value); }
    ZC_IF_SOME(value, functionLinkage) { linkageValue = value; }
    ir::CompactSpan bodySpanValue = compactSpan(definition.source);
    ir::CompactSpan returnSpanValue = compactSpan(definition.source);
    ir::CompactSpan valueSpanValue = compactSpan(definition.source);
    ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
    ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
    ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
    zc::Array<uint8_t> orderingKey = definition.key.encode();
    // Build one comparison operand: a parameter operand resolves to a
    // parameter reference; a literal operand consumes its checked literal
    // fact. Both operands share the derived operand type.
    bool operandRejected = false;
    auto buildOperand =
        [&](ast::NodeId operandNode, bool isLiteral,
            const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingConditionalArm> {
      if (!isLiteral) {
        auto parameter = resolvedCallableParameter(bound.bindings(), operandNode);
        if (parameter == zc::none) {
          operandRejected = true;
          return zc::none;
        }
        identity::CallableParameterId handle;
        ZC_IF_SOME(value, parameter) { handle = value; }
        auto authority = registries.callableParameter(handle);
        if (authority == zc::none) {
          operandRejected = true;
          return zc::none;
        }
        zc::Maybe<PendingConditionalArm> built;
        ZC_IF_SOME(entry, authority) {
          bool matches = false;
          for (const auto& parameterCandidate : parameters) {
            if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
              matches = true;
            }
          }
          if (!matches) {
            operandRejected = true;
          } else {
            auto reference =
                HirParameterReferenceExpression{HirNodeId(), entry.key().clone(), operandType,
                                                HirValueCategory::Place, operandSpan};
            built = PendingConditionalArm{zc::none,    zc::mv(reference), zc::none,   operandType,
                                          operandSpan, zc::none,          operandNode};
          }
        }
        return built;
      }
      auto literalIndex = facts.literals().indexOf(operandNode);
      if (literalIndex == zc::none) {
        operandRejected = true;
        return zc::none;
      }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      return PendingConditionalArm{literalFact.literal.clone(),
                                   zc::none,
                                   zc::none,
                                   operandType,
                                   operandSpan,
                                   zc::none,
                                   operandNode};
    };
    auto leftOperand = buildOperand(shape.comparisonLeft, shape.comparisonLeftIsLiteral,
                                    ZC_ASSERT_NONNULL(leftSpan));
    auto rightOperand = buildOperand(shape.comparisonRight, shape.comparisonRightIsLiteral,
                                     ZC_ASSERT_NONNULL(rightSpan));
    if (operandRejected || leftOperand == zc::none || rightOperand == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto comparisonReturn =
        PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                 zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                                 operandType,
                                 resultType,
                                 selected.get<checker::checked::PrimitiveCallable>().operation,
                                 ZC_ASSERT_NONNULL(valueSpan),
                                 false,
                                 shape.condition};
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, callable.success, zc::mv(parameters),
        zc::mv(comparisonReceiver), zc::mv(visibilityValue), linkageValue,
        compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
        zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
        ComparisonReturn{zc::mv(comparisonReturn)}});
    return CollectedHirFacts{};
  }
  if (shape.returnsUnary) {
    // Unary-return shape: `return <op x>`. The unary operation is desugared
    // to an equivalent binary operation with a synthetic constant operand,
    // reusing the comparison-return materialization path:
    //   Neg        -> Sub(0, x)
    //   UnaryPlus  -> Add(x, 0)
    //   BitNot     -> BitXor(x, -1)
    //   LogicalNot -> Eq(x, false)
    // The synthetic operand has no AST node; its constant is constructed
    // from the operand type and the desugared operation. The real operand
    // must be a parameter reference so the MIR builder derives the shared
    // operand type from it.
    auto nodeTypeIndex = facts.nodeTypes().indexOf(shape.value);
    auto operandTypeIndex = facts.nodeTypes().indexOf(shape.unaryOperand);
    auto callIndex = facts.calls().indexOf(shape.value);
    auto bodySpan = compactRange(tree.node(shape.body).range);
    auto returnSpan = compactRange(tree.node(shape.returnStatement).range);
    auto valueSpan = compactRange(tree.node(shape.value).range);
    auto operandSpan = compactRange(tree.node(shape.unaryOperand).range);
    if (nodeTypeIndex == zc::none || operandTypeIndex == zc::none || callIndex == zc::none ||
        bodySpan == zc::none || returnSpan == zc::none || valueSpan == zc::none ||
        operandSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
    checker::signature::MemberSignatureScope unaryMemberScopeValue;
    zc::Maybe<checker::signature::MemberSignatureScope> unaryMemberScope;
    if (isMethod) {
      if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
          !signature.scope.variant().is<checker::signature::MemberSignatureScope>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      unaryMemberScope = signature.scope.variant().get<checker::signature::MemberSignatureScope>();
      unaryMemberScopeValue = ZC_ASSERT_NONNULL(unaryMemberScope);
    } else if (!signature.payload.variant().is<checker::signature::CallableSignature>() ||
               !signature.scope.variant()
                    .is<checker::signature::ModuleDefinitionSignatureScope>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    zc::Maybe<HirVisibility> functionVisibility;
    if (isMethod) {
      functionVisibility = memberVisibility(unaryMemberScopeValue.visibility, module);
    } else {
      const auto& root = signatures.roots[rootSlot];
      functionVisibility = visibility(root.visibility);
    }
    auto functionLinkage = linkage(callable);
    size_t nodeTypeSlot = 0;
    ZC_IF_SOME(index, nodeTypeIndex) { nodeTypeSlot = index; }
    const auto resultType = facts.nodeTypes().entries()[nodeTypeSlot].value;
    const bool unaryModuleMembershipValid =
        isMethod ? definitionBelongsToModule(definition, bound.definitions())
                 : (signatures.roots[rootSlot].sourceModule == module &&
                    signatures.roots[rootSlot].canonicalDefinition == definition.definition);
    // See the conditional-return arm: a raises clause here is a capability
    // boundary, not a broken fact.
    if (callable.raises != zc::none ||
        (isMethod && callable.receiver != zc::none &&
         ZC_ASSERT_NONNULL(callable.receiver).mode != checker::signature::ReceiverMode::Shared)) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    if (functionVisibility == zc::none || functionLinkage == zc::none ||
        signature.definitionKind !=
            (isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function) ||
        !unaryModuleMembershipValid || (!isMethod && callable.receiver != zc::none) ||
        (isMethod && callable.receiver == zc::none) || callable.success != resultType ||
        !(signature.declarationSpan == definition.source)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const ast::NodeId parameterListNode(
        tree.node(definition.node)
            .payload
            .words[isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord]);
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
    if (!tree.contains(parameterNodes) || parameterNodes.size < callable.parameters.size()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const size_t unaryReceiverCount = parameterNodes.size - callable.parameters.size();
    if ((!isMethod && unaryReceiverCount != 0) || (isMethod && unaryReceiverCount > 1)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Vector<HirParameter> parameters(callable.parameters.size());
    for (size_t index = 0; index < callable.parameters.size(); ++index) {
      const auto parameterNode = tree.list(parameterNodes)[unaryReceiverCount + index];
      const auto& parameter = callable.parameters[index];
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
      ZC_IF_SOME(span, parameterSpan) {
        parameters.add(HirParameter{parameter.parameter.clone(), parameter.type, span});
      }
    }
    zc::Maybe<HirParameter> unaryReceiver;
    if (isMethod) {
      ZC_IF_SOME(receiver, callable.receiver) {
        if (unaryMemberScope == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto owner = ZC_ASSERT_NONNULL(unaryMemberScope).owner;
        if (owner == definition.definition) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto selfType = parametricSelfType(owner, semanticTypes, localSignatures);
        if (selfType == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto built = buildMethodReceiverParameter(definition, ZC_ASSERT_NONNULL(selfType), receiver,
                                                  bound, sourceFiles, registries, semanticTypes);
        if (built == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        unaryReceiver = zc::mv(built);
      }
      if (unaryReceiver == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
    }
    if (!typeExists(callable.success, checkedTypes) ||
        (unaryReceiver != zc::none &&
         !typeExists(ZC_ASSERT_NONNULL(unaryReceiver).type, checkedTypes))) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    if (isExistentialSemanticType(checkedTypes, callable.success)) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
    size_t operandTypeSlot = 0;
    size_t callSlot = 0;
    ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
    ZC_IF_SOME(index, callIndex) { callSlot = index; }
    const auto operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
    const auto& callFact = facts.calls().entries()[callSlot].value;
    const auto& call = callFact.invocation;
    const auto& selected = call.selected.variant();
    // The call fact must match the primitive-unary contract exactly: one
    // argument (the operand), a unary primitive callable, and the result
    // type derived from the operation (bool for LogicalNot, operand type
    // otherwise).
    const auto selectedOperation =
        selected.is<checker::checked::PrimitiveCallable>()
            ? zc::Maybe<checker::PrimitiveOperation>(
                  selected.get<checker::checked::PrimitiveCallable>().operation)
            : zc::Maybe<checker::PrimitiveOperation>(zc::none);
    bool operationSupported = false;
    ZC_IF_SOME(op, selectedOperation) {
      operationSupported = isScalarUnaryOperation(op) && callable.success == resultType;
    }
    if (callFact.node != shape.value || !operationSupported || call.calleeType != operandType ||
        call.receiver != zc::none || call.receiverMode != zc::none ||
        call.receiverAdjustment != zc::none || call.arguments.size() != 1 ||
        call.arguments[0].sourceNode != shape.unaryOperand ||
        call.arguments[0].sourceType != operandType || call.successType != resultType ||
        call.resultType != resultType || call.substitutions != zc::none ||
        call.witnesses != zc::none || call.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Desugar the unary operation to an equivalent binary operation. The
    // synthetic constant operand is constructed from the operand type.
    const auto unaryOperation = ZC_ASSERT_NONNULL(selectedOperation);
    checker::PrimitiveOperation binaryOperation;
    bool syntheticOnLeft = false;
    switch (unaryOperation) {
      case checker::PrimitiveOperation::Neg:
        // -x == 0 - x: synthetic zero on the left.
        binaryOperation = checker::PrimitiveOperation::Sub;
        syntheticOnLeft = true;
        break;
      case checker::PrimitiveOperation::UnaryPlus:
        // +x == x + 0: synthetic zero on the right.
        binaryOperation = checker::PrimitiveOperation::Add;
        break;
      case checker::PrimitiveOperation::BitNot:
        // ~x == x ^ -1: synthetic -1 on the right.
        binaryOperation = checker::PrimitiveOperation::BitXor;
        break;
      case checker::PrimitiveOperation::LogicalNot:
        // !x == x == false: synthetic false on the right.
        binaryOperation = checker::PrimitiveOperation::Eq;
        break;
      default:
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
    }
    auto operandKind = primitiveKindOf(checkedTypes, operandType);
    if (operandKind == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto kind = ZC_ASSERT_NONNULL(operandKind);
    zc::Maybe<checker::checked::CanonicalConstValue> syntheticValue;
    switch (unaryOperation) {
      case checker::PrimitiveOperation::Neg:
      case checker::PrimitiveOperation::UnaryPlus: {
        // Zero of the operand type: integer zero or float zero.
        if (kind == type::semantic::PrimitiveKind::F32) {
          syntheticValue = checker::checked::CanonicalConstValue::float32(0);
        } else if (kind == type::semantic::PrimitiveKind::F64) {
          syntheticValue = checker::checked::CanonicalConstValue::float64(0);
        } else {
          syntheticValue =
              checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                  checker::signature::IntegerSign::NonNegative, zc::Array<uint8_t>{}});
        }
        break;
      }
      case checker::PrimitiveOperation::BitNot: {
        // -1: Negative sign with magnitude {1}.
        auto magnitude = zc::heapArray<uint8_t>(1);
        magnitude[0] = 1;
        syntheticValue =
            checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                checker::signature::IntegerSign::Negative, zc::mv(magnitude)});
        break;
      }
      case checker::PrimitiveOperation::LogicalNot:
        syntheticValue = checker::checked::CanonicalConstValue::boolean(false);
        break;
      default:
        break;
    }
    if (syntheticValue == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    HirVisibility visibilityValue = HirVisibility::external();
    HirLinkage linkageValue = HirLinkage::Internal;
    ZC_IF_SOME(value, functionVisibility) { visibilityValue = zc::mv(value); }
    ZC_IF_SOME(value, functionLinkage) { linkageValue = value; }
    ir::CompactSpan bodySpanValue = compactSpan(definition.source);
    ir::CompactSpan returnSpanValue = compactSpan(definition.source);
    ir::CompactSpan valueSpanValue = compactSpan(definition.source);
    ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
    ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
    ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
    zc::Array<uint8_t> orderingKey = definition.key.encode();
    zc::Maybe<PendingConditionalArm> realOperand;
    if (shape.unaryOperandIsLiteral) {
      ZC_IF_SOME(literal, facts.literals().entryFor(shape.unaryOperand)) {
        if (literal.value.type == operandType &&
            spanMatches(literal.value.sourceSpan, ZC_ASSERT_NONNULL(operandSpan))) {
          realOperand = PendingConditionalArm{
              literal.value.literal.clone(),  zc::none, zc::none,          operandType,
              ZC_ASSERT_NONNULL(operandSpan), zc::none, shape.unaryOperand};
        }
      }
    } else {
      auto parameter = resolvedCallableParameter(bound.bindings(), shape.unaryOperand);
      if (parameter == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      identity::CallableParameterId handle;
      ZC_IF_SOME(value, parameter) { handle = value; }
      auto authority = registries.callableParameter(handle);
      if (authority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& parameterCandidate : parameters) {
          if (parameterCandidate.key == entry.key() && parameterCandidate.type == operandType) {
            matches = true;
          }
        }
        if (!matches) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto reference = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                         operandType, HirValueCategory::Place,
                                                         ZC_ASSERT_NONNULL(operandSpan)};
        realOperand = PendingConditionalArm{
            zc::none, zc::mv(reference), zc::none, operandType, ZC_ASSERT_NONNULL(operandSpan),
            zc::none, shape.unaryOperand};
      }
    }
    if (realOperand == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto syntheticOperand =
        PendingConditionalArm{zc::mv(ZC_ASSERT_NONNULL(syntheticValue)), zc::none, zc::none,
                              operandType, ZC_ASSERT_NONNULL(valueSpan)};
    auto comparisonReturn = syntheticOnLeft
                                ? PendingEqualityCondition{zc::mv(syntheticOperand),
                                                           zc::mv(ZC_ASSERT_NONNULL(realOperand)),
                                                           operandType,
                                                           resultType,
                                                           binaryOperation,
                                                           ZC_ASSERT_NONNULL(valueSpan),
                                                           true}
                                : PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(realOperand)),
                                                           zc::mv(syntheticOperand),
                                                           operandType,
                                                           resultType,
                                                           binaryOperation,
                                                           ZC_ASSERT_NONNULL(valueSpan),
                                                           true};
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, callable.success, zc::mv(parameters),
        zc::mv(unaryReceiver), zc::mv(visibilityValue), linkageValue,
        compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
        zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value, zc::none,
        ComparisonReturn{zc::mv(comparisonReturn)}});
    return CollectedHirFacts{};
  }
  return InapplicableHirShape{};
}

}  // namespace zomlang::compiler::hir::detail
