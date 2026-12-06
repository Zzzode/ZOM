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

}  // namespace zomlang::compiler::hir::detail
