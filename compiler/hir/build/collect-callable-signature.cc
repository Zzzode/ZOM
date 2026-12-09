// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/hir/build/collect-callable-body-internal.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

// Returns true when the interned semantic type is the canonical Unit primitive,
// the success type of a result-less method such as a mutating `set` body.
bool isUnitSemanticType(const type::SemanticTypeStore& store, identity::SemanticTypeId id) {
  auto lookup = store.get(id);
  return lookup.is<type::SemanticTypeLookup>() &&
         lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::PrimitiveTypeData>() &&
         lookup.get<type::SemanticTypeLookup>()
                 .data()
                 .get<type::semantic::PrimitiveTypeData>()
                 .kind == type::semantic::PrimitiveKind::Unit;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectSignature(
    bool dynBody, bool recursiveBody) {
  const auto& signaturePtr = site.signature;
  const auto rootSlot = site.rootSlot;
  const bool isMethod = site.isMethod;
  const bool hasReturnValue = !shape.isVoidBody && !recursiveBody;
  auto nodeTypeIndex = context.facts.nodeTypes().indexOf(shape.value);
  auto bodySpan = context.compactRange(tree.node(shape.body).range);
  auto returnSpan = !hasReturnValue ? zc::Maybe<ir::CompactSpan>(zc::none)
                                    : context.compactRange(tree.node(shape.returnStatement).range);
  auto valueSpan = !hasReturnValue ? zc::Maybe<ir::CompactSpan>(zc::none)
                                   : context.compactRange(tree.node(shape.value).range);
  if ((hasReturnValue &&
       (nodeTypeIndex == zc::none || returnSpan == zc::none || valueSpan == zc::none)) ||
      bodySpan == zc::none) {
    return missingFact();
  }
  ZC_IF_SOME(unsafeNode, shape.unsafeBlock) {
    auto unsafeSpan = context.compactRange(tree.node(unsafeNode).range);
    if (unsafeSpan == zc::none) { return missingFact(); }
    ZC_IF_SOME(span, unsafeSpan) { unsafeBlockSpan = span; }
  }
  size_t nodeTypeSlot = 0;
  ZC_IF_SOME(index, nodeTypeIndex) { nodeTypeSlot = index; }
  const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
  // A void body consumes no return-value node-type fact and continues on
  // its own branch before any read of this entry; non-void paths index the
  // verified return-value fact below.
  if (hasReturnValue) valueType = context.facts.nodeTypes().entries()[nodeTypeSlot].value;
  if (!signature.payload.variant().is<checker::signature::CallableSignature>()) {
    return invalidFact();
  }
  // The method's self type. A member or enclosed scope names a nominal
  // owner, so its self type is the parametric owner (open type variables
  // for a generic owner, the zero-argument nominal for a closed one); an
  // impl method takes the self type recorded on its verified impl head,
  // which is nominal for `impl I for Struct` and primitive for
  // `impl I for str`.
  zc::Maybe<identity::SemanticTypeId> methodSelfType;
  // Set only when the self type is nominal. A primitive self type has no
  // defining definition, so the checks below skip rather than reject.
  zc::Maybe<identity::DefId> methodSelfDefinition;
  zc::Maybe<HirVisibility> methodScopeVisibility;
  if (isMethod) {
    if (signature.scope.variant().is<checker::signature::MemberSignatureScope>()) {
      const auto& scope = signature.scope.variant().get<checker::signature::MemberSignatureScope>();
      methodSelfDefinition = scope.owner;
      methodSelfType =
          parametricSelfType(scope.owner, context.semanticTypes, context.localSignatures);
      methodScopeVisibility = memberVisibility(scope.visibility, context.module);
    } else if (signature.scope.variant().is<checker::signature::EnclosedSignatureScope>()) {
      const auto owner =
          signature.scope.variant().get<checker::signature::EnclosedSignatureScope>().owner;
      methodSelfDefinition = owner;
      methodSelfType = parametricSelfType(owner, context.semanticTypes, context.localSignatures);
      methodScopeVisibility = HirVisibility::external();
    } else if (signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
      // Impl methods in standalone impl blocks get a
      // ModuleDefinitionSignatureScope from the signature facts because
      // their enclosing owner is an impl, not a definition. Resolve the
      // concrete self type from the verified impl heads.
      auto self =
          implMethodSelf(definition, context.registries, context.signatureFacts.implHeads());
      if (self == zc::none) { return invalidFact(); }
      methodSelfType = ZC_ASSERT_NONNULL(self).type;
      methodSelfDefinition = ZC_ASSERT_NONNULL(self).nominalDefinition;
      methodScopeVisibility = HirVisibility::external();
    } else {
      return invalidFact();
    }
  } else if (!signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
    return invalidFact();
  }
  const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
  // An ordinary function has no receiver; an inherent method must have one.
  if (callable.receiver == zc::none) {
    if (isMethod) { return invalidFact(); }
  } else if (!isMethod) {
    return invalidFact();
  }
  zc::Maybe<HirVisibility> resolvedVisibility;
  if (isMethod) {
    ZC_IF_SOME(vis, methodScopeVisibility) { resolvedVisibility = zc::mv(vis); }
  } else {
    const auto& root = context.signatures.roots[rootSlot];
    resolvedVisibility = visibility(root.visibility);
  }
  auto functionLinkage = linkage(callable);
  const bool moduleMembershipValid =
      isMethod ? definitionBelongsToModule(definition, context.bound.definitions())
               : (context.signatures.roots[rootSlot].sourceModule == context.module &&
                  context.signatures.roots[rootSlot].canonicalDefinition == definition.definition);
  // A void body structurally matches a resultless field-write method but
  // declares a non-Unit result: the lowering does not admit that shape, so
  // drain it as the ZOM4099 capability code rather than an invalid-fact
  // invariant.
  if (shape.isVoidBody && !isUnitSemanticType(context.checkedTypes, callable.success)) {
    return unsupportedBody();
  }
  // For an error-operator return (`return f()?!;` or `return f()!!;`),
  // the return-value node is the operand call whose type is the error
  // union, not the success type. The call's successType is verified
  // against callable.success in the direct-call assembly path below.
  bool hasReturnErasure = false;
  if (dynBody) {
    ZC_IF_SOME(coercion, context.facts.coercions().entryFor(shape.value)) {
      hasReturnErasure = coercion.value.site == checker::checked::CoercionSite::Return &&
                         coercion.value.source == valueType &&
                         coercion.value.destination == callable.success;
    }
  }
  const bool successTypeValid = !hasReturnValue || callable.success == valueType ||
                                hasReturnErasure || shape.returnsErrorPropagateCall ||
                                shape.returnsErrorUnwrapCall || shape.returnsAggregateConstruction;
  if (resolvedVisibility == zc::none || functionLinkage == zc::none ||
      signature.definitionKind !=
          (isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function) ||
      !moduleMembershipValid || !successTypeValid ||
      !(signature.declarationSpan == definition.source)) {
    return invalidFact();
  }
  const auto paramsWord = isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord;
  const ast::NodeId parameterListNode(tree.node(definition.node).payload.words[paramsWord]);
  if (!tree.contains(parameterListNode) ||
      tree.node(parameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
    return invalidFact();
  }
  const auto& parameterList = tree.node(parameterListNode);
  const ast::NodeList parameterNodes{
      parameterList.payload.words[ast::kFunctionParameterListParamsFirstWord],
      parameterList.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  // A method's AST parameter list may lead with the implicit `this`
  // receiver, which is carried separately and never enters `parameters`.
  if (!tree.contains(parameterNodes) || parameterNodes.size < callable.parameters.size()) {
    return missingFact();
  }
  const size_t receiverCount = parameterNodes.size - callable.parameters.size();
  if ((!isMethod && receiverCount != 0) || (isMethod && receiverCount > 1)) {
    return invalidFact();
  }
  parameters.reserve(callable.parameters.size());
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    const auto parameterNode = tree.list(parameterNodes)[receiverCount + index];
    const auto& parameter = callable.parameters[index];
    if (!tree.contains(parameterNode) ||
        tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl ||
        parameter.hasDefault || !typeExists(parameter.type, context.checkedTypes)) {
      return invalidFact();
    }
    auto parameterSpan = context.compactRange(tree.node(parameterNode).range);
    if (parameterSpan == zc::none) { return missingFact(); }
    ZC_IF_SOME(span, parameterSpan) {
      parameters.add(HirParameter{parameter.parameter.clone(), parameter.type, span});
    }
  }
  if (isMethod) {
    ZC_IF_SOME(receiver, callable.receiver) {
      if (methodSelfType == zc::none) { return invalidFact(); }
      // A nominal self type may not be the method's own definition. A
      // primitive self type has no definition to compare against.
      ZC_IF_SOME(selfDefinition, methodSelfDefinition) {
        if (selfDefinition == definition.definition) { return invalidFact(); }
      }
      auto built = buildMethodReceiverParameter(definition, ZC_ASSERT_NONNULL(methodSelfType),
                                                receiver, context.bound, context.sourceFiles,
                                                context.registries, context.semanticTypes);
      if (built == zc::none) { return invalidFact(); }
      methodReceiver = zc::mv(built);
    }
    if (methodReceiver == zc::none) { return invalidFact(); }
  }
  if (!typeExists(callable.success, context.checkedTypes) ||
      (methodReceiver != zc::none &&
       !typeExists(ZC_ASSERT_NONNULL(methodReceiver).type, context.checkedTypes))) {
    return invalidFact();
  }
  if (isExistentialSemanticType(context.checkedTypes, callable.success)) {
    if (dynBody ? !context.supportsNativeDynType(callable.success)
                : !shape.returnsAggregateConstruction) {
      return unsupportedBody();
    }
  }

  resultType = callable.success;
  functionVisibility = zc::mv(ZC_ASSERT_NONNULL(resolvedVisibility));
  linkageValue = ZC_ASSERT_NONNULL(functionLinkage);
  bodySpanValue = ZC_ASSERT_NONNULL(bodySpan);
  returnSpanValue = context.compactSpan(definition.source);
  valueSpanValue = returnSpanValue;
  ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
  ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
  return zc::none;
}

bool HirBuildContext::isRecursiveBodyEligible(
    const binder::MaterializedDefinitionInventoryEntry& definition, ast::NodeId body,
    zc::Maybe<const checker::signature::SemanticSignature&> signature) const {
  const auto& tree = bound.tree();
  // The parser gives a bodyless function an empty block for AST traversal.
  // Only a source block introduces executable statements.
  if (tree.node(definition.node).kind == ast::SyntaxKind::FunctionDecl &&
      static_cast<ast::FunctionBodyForm>(
          tree.node(definition.node).payload.words[ast::kFunctionDeclBodyFormWord]) !=
          ast::FunctionBodyForm::Block) {
    return false;
  }
  if (signature == zc::none) return false;
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!payload.is<checker::signature::CallableSignature>()) return false;
  const auto& callable = payload.get<checker::signature::CallableSignature>();
  if (callable.raises != zc::none || callable.abi != zc::none ||
      !callable.genericParameters.empty() || !tree.contains(body) ||
      tree.node(body).kind != ast::SyntaxKind::BlockStmt) {
    return false;
  }
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault) return false;
  }
  // Recursive function bodies do not create anonymous callable storage. The
  // owning body declines before any separate closure body is materialized.
  for (const auto& closure : bound.definitions().anonymousEntities()) {
    ZC_IF_SOME(owner, closure.key.owner().definitionKey()) {
      if (owner == definition.key) return false;
    }
  }
  return true;
}

HirFactCollection HirBuildContext::CallableBodyCollector::collectRecursive() {
  if (!context.isRecursiveBodyEligible(definition, shape.body, site.signature)) {
    return unsupportedBody();
  }
  ZC_IF_SOME(failure, collectSignature(false, true)) { return zc::mv(failure); }
  return publish(PendingFunctionShape{}, true);
}

HirFactCollection HirBuildContext::collectRecursiveBody(const CallableSite& site) {
  return CallableBodyCollector(*this, site).collectRecursive();
}

HirFactCollection HirBuildContext::CallableBodyCollector::collectVoidBody() {
  // Void mutating-method shape: the sole statement is
  // `this.<field> = <ordinary-parameter>;` and the result is Unit. There
  // is no return value node; the write value names a pooled parameter
  // reference rather than a literal. Member, place, receiver, and
  // parameter facts are validated exactly like the write-read shape.
  if (methodReceiver == zc::none) { return invalidFact(); }
  const auto& voidReceiver = ZC_ASSERT_NONNULL(methodReceiver);
  const ast::NodeId writeStatement = shape.receiverWriteStatement;
  const ast::NodeId writeAssignment = shape.receiverWriteAssignment;
  const ast::NodeId writeTarget(
      tree.node(writeAssignment).payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId writeRhs = shape.receiverWriteValue;
  const ast::NodeId writeObject(
      tree.node(writeTarget).payload.words[ast::kMemberExpressionObjectWord]);
  auto thisTypeIndex = context.facts.nodeTypes().indexOf(writeObject);
  auto memberIndex = context.facts.members().indexOf(writeTarget);
  auto placeIndex = context.facts.places().indexOf(writeTarget);
  auto writeValueTypeIndex = context.facts.nodeTypes().indexOf(writeRhs);
  auto writeStatementSpan = context.compactRange(tree.node(writeStatement).range);
  auto writeValueSpan = context.compactRange(tree.node(writeRhs).range);
  if (thisTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none ||
      writeValueTypeIndex == zc::none || writeStatementSpan == zc::none ||
      writeValueSpan == zc::none) {
    return missingFact();
  }
  size_t thisTypeSlot = 0;
  size_t memberSlot = 0;
  size_t placeSlot = 0;
  size_t writeValueTypeSlot = 0;
  ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
  ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
  ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
  ZC_IF_SOME(index, writeValueTypeIndex) { writeValueTypeSlot = index; }
  const auto& voidMember = context.facts.members().entries()[memberSlot].value;
  const auto& voidPlace = context.facts.places().entries()[placeSlot].value;
  const auto& voidRoot = voidPlace.root.variant();
  if (voidMember.node != writeTarget ||
      context.facts.nodeTypes().entries()[thisTypeSlot].value != voidReceiver.type ||
      context.facts.nodeTypes().entries()[writeValueTypeSlot].value != voidMember.memberType ||
      voidPlace.type != voidMember.memberType || !voidPlace.movable ||
      !voidRoot.is<checker::checked::CallableParameterPlaceRoot>() ||
      voidPlace.projections.size() != 1 ||
      !voidPlace.projections[0].variant().is<checker::checked::FieldProjection>() ||
      voidPlace.projections[0].variant().get<checker::checked::FieldProjection>().field !=
          voidMember.member ||
      !typeExists(voidMember.receiverType, context.checkedTypes)) {
    return invalidFact();
  }
  auto voidRootAuthority = context.registries.callableParameter(
      voidRoot.get<checker::checked::CallableParameterPlaceRoot>().parameter);
  if (voidRootAuthority == zc::none ||
      ZC_ASSERT_NONNULL(voidRootAuthority).key() != voidReceiver.key) {
    return invalidFact();
  }
  auto voidReceiverLookup = context.checkedTypes.get(voidReceiver.type);
  if (!voidReceiverLookup.is<type::SemanticTypeLookup>() ||
      !voidReceiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::ReferenceTypeData>() ||
      voidReceiverLookup.get<type::SemanticTypeLookup>()
              .data()
              .get<type::semantic::ReferenceTypeData>()
              .referent != voidMember.receiverType ||
      voidReceiverLookup.get<type::SemanticTypeLookup>()
              .data()
              .get<type::semantic::ReferenceTypeData>()
              .mutability != type::semantic::Mutability::Mutable) {
    return invalidFact();
  }
  auto writeParameter = resolvedCallableParameter(context.bound.bindings(), writeRhs);
  if (writeParameter == zc::none) { return missingFact(); }
  identity::CallableParameterId writeParameterHandle;
  ZC_IF_SOME(handle, writeParameter) { writeParameterHandle = handle; }
  auto writeParameterAuthority = context.registries.callableParameter(writeParameterHandle);
  if (writeParameterAuthority == zc::none) { return missingFact(); }
  zc::Maybe<HirParameterReferenceExpression> parameterFieldWriteParameter;
  ZC_IF_SOME(entry, writeParameterAuthority) {
    bool parameterMatches = false;
    for (const auto& candidate : parameters) {
      if (candidate.key == entry.key() && candidate.type == voidMember.memberType) {
        parameterMatches = true;
      }
    }
    if (!parameterMatches) { return invalidFact(); }
    parameterFieldWriteParameter =
        HirParameterReferenceExpression{HirNodeId(), entry.key().clone(), voidMember.memberType,
                                        HirValueCategory::Place, ZC_ASSERT_NONNULL(writeValueSpan)};
  }
  zc::Maybe<HirParameterFieldWriteStatement> parameterFieldWrite =
      HirParameterFieldWriteStatement{HirNodeId(),
                                      voidReceiver.key.clone(),
                                      voidMember.receiverType,
                                      voidMember.member,
                                      voidMember.memberType,
                                      HirNodeId(),
                                      ZC_ASSERT_NONNULL(writeStatementSpan),
                                      ZC_ASSERT_NONNULL(writeValueSpan)};
  return publish(VoidMutatingMethod{zc::mv(ZC_ASSERT_NONNULL(parameterFieldWrite)),
                                    zc::mv(ZC_ASSERT_NONNULL(parameterFieldWriteParameter))});
}

}  // namespace zomlang::compiler::hir::detail
