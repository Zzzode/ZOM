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

SpecializedHirFactCollection HirBuildContext::collectClosureInvocation(const CallableSite& site) {
  const auto& definition = site.definition;
  auto& shape = site.shape;
  const auto& signaturePtr = site.signature;
  const auto ordinal = site.ordinal;
  const auto rootSlot = site.rootSlot;
  const auto& tree = bound.tree();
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
        ClosureValueCallReturn{zc::mv(pendingOriginBinding), zc::mv(pendingClosureAddress),
                               zc::mv(pendingAliases), zc::mv(pendingFunctionReference),
                               zc::mv(pendingCall)}});
    return CollectedHirFacts{};
  }
  return InapplicableHirShape{};
}

}  // namespace zomlang::compiler::hir::detail
