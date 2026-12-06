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

}  // namespace zomlang::compiler::hir::detail
