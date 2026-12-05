// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

namespace {

/// Compiler-generated conjunction: every Maybe argument is zc::none.
/// Replaces hand-written 10+ field `== zc::none` chains in shape guards.
template <typename... Ts>
constexpr bool allNone(const Ts&... maybes) {
  return (... && (maybes == zc::none));
}

/// Compiler-generated conjunction: every Vector argument is empty.
template <typename... Ts>
constexpr bool allEmpty(const Ts&... vectors) {
  return (... && (vectors.size() == 0));
}

checker::PrimitiveOperation reverseComparison(checker::PrimitiveOperation operation) {
  using Operation = checker::PrimitiveOperation;
  switch (operation) {
    case Operation::Lt:
      return Operation::Gt;
    case Operation::Le:
      return Operation::Ge;
    case Operation::Gt:
      return Operation::Lt;
    case Operation::Ge:
      return Operation::Le;
    default:
      return operation;
  }
}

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
}  // namespace

zc::OneOf<PendingScopedBody, HirBuildResult> HirBuildContext::collectScopedBody(
    const SequentialLocalShape& shape, uint32_t ordinal) {
  const auto& tree = bound.tree();
  PendingScopedBody body;
  zc::HashMap<uint32_t, size_t> scopeIndices;
  const auto reject = [&] {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  };
  const auto addScope = [&](ast::NodeId node, zc::Maybe<size_t> resultBinding) {
    ZC_IF_SOME(span, compactRange(tree.node(node).range)) {
      scopeIndices.insert(node.value, body.scopes.size());
      body.scopes.add(PendingSequentialScope{node, span, {}, resultBinding});
      return true;
    }
    return false;
  };
  for (const auto scope : shape.statementScopes) {
    if (!addScope(scope, zc::none)) return reject();
  }
  for (size_t index = 0; index < shape.bindings.size(); ++index) {
    const auto declarator = shape.bindings[index].declarator;
    if (!tree.contains(declarator) ||
        tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const auto initializer =
        ast::NodeId(tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (tree.contains(initializer) &&
        tree.node(initializer).kind == ast::SyntaxKind::ScopeExpression &&
        !addScope(initializer, index)) {
      return reject();
    }
  }
  if (body.scopes.empty()) return body;

  struct OrderedStatement {
    ast::NodeId node;
    uint32_t preorder;
    PendingScopedStatement statement;
  };
  zc::Vector<OrderedStatement> ordered;
  const auto append = [&](ast::NodeId node, SequentialStatementKind kind, size_t index) {
    ZC_IF_SOME(preorder, tree.schemaPreorder(node)) {
      ordered.add(OrderedStatement{node, preorder, {kind, index}});
      return true;
    }
    return false;
  };
  for (size_t index = 0; index < shape.bindings.size(); ++index) {
    if (!append(shape.bindings[index].declarator, SequentialStatementKind::Binding, index)) {
      return reject();
    }
  }
  for (size_t index = 0; index < shape.localWrites.size(); ++index) {
    if (!append(shape.localWrites[index].statement, SequentialStatementKind::Write, index)) {
      return reject();
    }
  }
  for (size_t index = 0; index < shape.statementScopes.size(); ++index) {
    if (!append(body.scopes[index].node, SequentialStatementKind::Scope, index)) {
      return reject();
    }
  }

  basic::stableSort(ordered.asPtr(), [](const auto& left, const auto& right) {
    return left.preorder < right.preorder;
  });
  const auto enclosingStatements =
      [&](ast::NodeId statement) -> zc::Vector<PendingScopedStatement>& {
    for (auto node = tree.parentOf(statement); node; node = tree.parentOf(node)) {
      ZC_IF_SOME(index, scopeIndices.find(node.value)) { return body.scopes[index].statements; }
    }
    return body.statements;
  };
  for (const auto& entry : ordered) enclosingStatements(entry.node).add(entry.statement);
  return body;
}

HirFactCollection HirBuildContext::collectCallable(const CallableSite& site) {
  auto task = collectTaskInvocation(site);
  if (task.is<HirBuildResult>()) return zc::mv(task).get<HirBuildResult>();
  if (task.is<CollectedHirFacts>()) return CollectedHirFacts{};

  auto indirect = collectClosureInvocation(site);
  if (indirect.is<HirBuildResult>()) return zc::mv(indirect).get<HirBuildResult>();
  if (indirect.is<CollectedHirFacts>()) return CollectedHirFacts{};

  auto expression = collectExpressionReturn(site);
  if (expression.is<HirBuildResult>()) return zc::mv(expression).get<HirBuildResult>();
  if (expression.is<CollectedHirFacts>()) return CollectedHirFacts{};

  const auto& definition = site.definition;
  const auto& shape = site.shape;
  const auto& signaturePtr = site.signature;
  const auto ordinal = site.ordinal;
  const auto rootSlot = site.rootSlot;
  const bool isMethod = site.isMethod;
  const auto& tree = bound.tree();
  auto nodeTypeIndex = facts.nodeTypes().indexOf(shape.value);
  auto bodySpan = compactRange(tree.node(shape.body).range);
  auto returnSpan = shape.isVoidBody ? zc::Maybe<ir::CompactSpan>(zc::none)
                                     : compactRange(tree.node(shape.returnStatement).range);
  auto valueSpan = shape.isVoidBody ? zc::Maybe<ir::CompactSpan>(zc::none)
                                    : compactRange(tree.node(shape.value).range);
  if ((!shape.isVoidBody &&
       (nodeTypeIndex == zc::none || returnSpan == zc::none || valueSpan == zc::none)) ||
      bodySpan == zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  zc::Maybe<ir::CompactSpan> unsafeBlockSpan;
  ZC_IF_SOME(unsafeNode, shape.unsafeBlock) {
    auto unsafeSpan = compactRange(tree.node(unsafeNode).range);
    if (unsafeSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    ZC_IF_SOME(span, unsafeSpan) { unsafeBlockSpan = span; }
  }
  size_t nodeTypeSlot = 0;
  ZC_IF_SOME(index, nodeTypeIndex) { nodeTypeSlot = index; }
  const auto& signature = ZC_ASSERT_NONNULL(signaturePtr);
  // A void body consumes no return-value node-type fact and continues on
  // its own branch before any read of this entry; non-void paths index the
  // verified return-value fact below.
  const auto& nodeType = facts.nodeTypes().entries()[nodeTypeSlot];
  if (!signature.payload.variant().is<checker::signature::CallableSignature>()) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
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
      methodSelfType = parametricSelfType(scope.owner, semanticTypes, localSignatures);
      methodScopeVisibility = memberVisibility(scope.visibility, module);
    } else if (signature.scope.variant().is<checker::signature::EnclosedSignatureScope>()) {
      const auto owner =
          signature.scope.variant().get<checker::signature::EnclosedSignatureScope>().owner;
      methodSelfDefinition = owner;
      methodSelfType = parametricSelfType(owner, semanticTypes, localSignatures);
      methodScopeVisibility = HirVisibility::external();
    } else if (signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
      // Impl methods in standalone impl blocks get a
      // ModuleDefinitionSignatureScope from the signature facts because
      // their enclosing owner is an impl, not a definition. Resolve the
      // concrete self type from the verified impl heads.
      auto self = implMethodSelf(definition, registries, signatureFacts.implHeads());
      if (self == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      methodSelfType = ZC_ASSERT_NONNULL(self).type;
      methodSelfDefinition = ZC_ASSERT_NONNULL(self).nominalDefinition;
      methodScopeVisibility = HirVisibility::external();
    } else {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
  } else if (!signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
  // An ordinary function has no receiver; an inherent method must have one.
  if (callable.receiver == zc::none) {
    if (isMethod) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
  } else if (!isMethod) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  zc::Maybe<HirVisibility> functionVisibility;
  if (isMethod) {
    ZC_IF_SOME(vis, methodScopeVisibility) { functionVisibility = zc::mv(vis); }
  } else {
    const auto& root = signatures.roots[rootSlot];
    functionVisibility = visibility(root.visibility);
  }
  auto functionLinkage = linkage(callable);
  const bool moduleMembershipValid =
      isMethod ? definitionBelongsToModule(definition, bound.definitions())
               : (signatures.roots[rootSlot].sourceModule == module &&
                  signatures.roots[rootSlot].canonicalDefinition == definition.definition);
  // A void body structurally matches a resultless field-write method but
  // declares a non-Unit result: the lowering does not admit that shape, so
  // drain it as the ZOM4099 capability code rather than an invalid-fact
  // invariant.
  if (shape.isVoidBody && !isUnitSemanticType(checkedTypes, callable.success)) {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  }
  // For an error-operator return (`return f()?!;` or `return f()!!;`),
  // the return-value node is the operand call whose type is the error
  // union, not the success type. The call's successType is verified
  // against callable.success in the direct-call assembly path below.
  const bool successTypeValid = shape.isVoidBody || callable.success == nodeType.value ||
                                shape.returnsErrorPropagateCall || shape.returnsErrorUnwrapCall ||
                                shape.returnsAggregateConstruction;
  if (functionVisibility == zc::none || functionLinkage == zc::none ||
      signature.definitionKind !=
          (isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function) ||
      !moduleMembershipValid || !successTypeValid ||
      !(signature.declarationSpan == definition.source)) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  const auto paramsWord = isMethod ? ast::kMethodDeclParamsIdWord : ast::kFunctionDeclParamsIdWord;
  const ast::NodeId parameterListNode(tree.node(definition.node).payload.words[paramsWord]);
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
  // A method's AST parameter list may lead with the implicit `this`
  // receiver, which is carried separately and never enters `parameters`.
  if (!tree.contains(parameterNodes) || parameterNodes.size < callable.parameters.size()) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  const size_t receiverCount = parameterNodes.size - callable.parameters.size();
  if ((!isMethod && receiverCount != 0) || (isMethod && receiverCount > 1)) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  zc::Vector<HirParameter> parameters(callable.parameters.size());
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    const auto parameterNode = tree.list(parameterNodes)[receiverCount + index];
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
  zc::Maybe<HirParameter> methodReceiver;
  if (isMethod) {
    ZC_IF_SOME(receiver, callable.receiver) {
      if (methodSelfType == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // A nominal self type may not be the method's own definition. A
      // primitive self type has no definition to compare against.
      ZC_IF_SOME(selfDefinition, methodSelfDefinition) {
        if (selfDefinition == definition.definition) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
      }
      auto built =
          buildMethodReceiverParameter(definition, ZC_ASSERT_NONNULL(methodSelfType), receiver,
                                       bound, sourceFiles, registries, semanticTypes);
      if (built == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      methodReceiver = zc::mv(built);
    }
    if (methodReceiver == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
  }
  if (!typeExists(callable.success, checkedTypes) ||
      (methodReceiver != zc::none &&
       !typeExists(ZC_ASSERT_NONNULL(methodReceiver).type, checkedTypes))) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  if (isExistentialSemanticType(checkedTypes, callable.success) &&
      !shape.returnsAggregateConstruction) {
    return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   definition.source.clone());
  }
  HirVisibility visibilityValue = HirVisibility::external();
  HirLinkage linkageValue = HirLinkage::Internal;
  ir::CompactSpan bodySpanValue = compactSpan(definition.source);
  ir::CompactSpan returnSpanValue = compactSpan(definition.source);
  ir::CompactSpan valueSpanValue = compactSpan(definition.source);
  zc::Array<uint8_t> orderingKey;
  ZC_IF_SOME(value, functionVisibility) { visibilityValue = zc::mv(value); }
  ZC_IF_SOME(value, functionLinkage) { linkageValue = value; }
  ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
  ZC_IF_SOME(value, returnSpan) { returnSpanValue = value; }
  ZC_IF_SOME(value, valueSpan) { valueSpanValue = value; }
  orderingKey = definition.key.encode();
  if (shape.returnsArrayElement) {
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, callable.success, zc::mv(parameters),
        zc::mv(methodReceiver), zc::mv(visibilityValue), linkageValue,
        compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
        zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value,
        zc::mv(unsafeBlockSpan),
        FixedArrayBody{shape.localPattern, ZC_ASSERT_NONNULL(shape.localInitializer),
                       shape.localWrites}});
    return CollectedHirFacts{};
  }
  if (shape.isVoidBody) {
    // Void mutating-method shape: the sole statement is
    // `this.<field> = <ordinary-parameter>;` and the result is Unit. There
    // is no return value node; the write value names a pooled parameter
    // reference rather than a literal. Member, place, receiver, and
    // parameter facts are validated exactly like the write-read shape.
    if (methodReceiver == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& voidReceiver = ZC_ASSERT_NONNULL(methodReceiver);
    const ast::NodeId writeStatement = shape.receiverWriteStatement;
    const ast::NodeId writeAssignment = shape.receiverWriteAssignment;
    const ast::NodeId writeTarget(
        tree.node(writeAssignment).payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId writeRhs = shape.receiverWriteValue;
    const ast::NodeId writeObject(
        tree.node(writeTarget).payload.words[ast::kMemberExpressionObjectWord]);
    auto thisTypeIndex = facts.nodeTypes().indexOf(writeObject);
    auto memberIndex = facts.members().indexOf(writeTarget);
    auto placeIndex = facts.places().indexOf(writeTarget);
    auto writeValueTypeIndex = facts.nodeTypes().indexOf(writeRhs);
    auto writeStatementSpan = compactRange(tree.node(writeStatement).range);
    auto writeValueSpan = compactRange(tree.node(writeRhs).range);
    if (thisTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none ||
        writeValueTypeIndex == zc::none || writeStatementSpan == zc::none ||
        writeValueSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t thisTypeSlot = 0;
    size_t memberSlot = 0;
    size_t placeSlot = 0;
    size_t writeValueTypeSlot = 0;
    ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
    ZC_IF_SOME(index, writeValueTypeIndex) { writeValueTypeSlot = index; }
    const auto& voidMember = facts.members().entries()[memberSlot].value;
    const auto& voidPlace = facts.places().entries()[placeSlot].value;
    const auto& voidRoot = voidPlace.root.variant();
    if (voidMember.node != writeTarget ||
        facts.nodeTypes().entries()[thisTypeSlot].value != voidReceiver.type ||
        facts.nodeTypes().entries()[writeValueTypeSlot].value != voidMember.memberType ||
        voidPlace.type != voidMember.memberType || !voidPlace.movable ||
        !voidRoot.is<checker::checked::CallableParameterPlaceRoot>() ||
        voidPlace.projections.size() != 1 ||
        !voidPlace.projections[0].variant().is<checker::checked::FieldProjection>() ||
        voidPlace.projections[0].variant().get<checker::checked::FieldProjection>().field !=
            voidMember.member ||
        !typeExists(voidMember.receiverType, checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto voidRootAuthority = registries.callableParameter(
        voidRoot.get<checker::checked::CallableParameterPlaceRoot>().parameter);
    if (voidRootAuthority == zc::none ||
        ZC_ASSERT_NONNULL(voidRootAuthority).key() != voidReceiver.key) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto voidReceiverLookup = checkedTypes.get(voidReceiver.type);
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
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto writeParameter = resolvedCallableParameter(bound.bindings(), writeRhs);
    if (writeParameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    identity::CallableParameterId writeParameterHandle;
    ZC_IF_SOME(handle, writeParameter) { writeParameterHandle = handle; }
    auto writeParameterAuthority = registries.callableParameter(writeParameterHandle);
    if (writeParameterAuthority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    zc::Maybe<HirParameterReferenceExpression> parameterFieldWriteParameter;
    ZC_IF_SOME(entry, writeParameterAuthority) {
      bool parameterMatches = false;
      for (const auto& candidate : parameters) {
        if (candidate.key == entry.key() && candidate.type == voidMember.memberType) {
          parameterMatches = true;
        }
      }
      if (!parameterMatches) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      parameterFieldWriteParameter = HirParameterReferenceExpression{
          HirNodeId(), entry.key().clone(), voidMember.memberType, HirValueCategory::Place,
          ZC_ASSERT_NONNULL(writeValueSpan)};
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
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, callable.success, zc::mv(parameters),
        zc::mv(methodReceiver), zc::mv(visibilityValue), linkageValue,
        compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
        zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value,
        zc::mv(unsafeBlockSpan),
        VoidMutatingMethod{zc::mv(ZC_ASSERT_NONNULL(parameterFieldWrite)),
                           zc::mv(ZC_ASSERT_NONNULL(parameterFieldWriteParameter))}});
    return CollectedHirFacts{};
  }
  zc::Maybe<checker::checked::CanonicalConstValue> literal;
  zc::Maybe<HirDirectCallExpression> call;
  zc::Maybe<HirReceiverCallExpression> receiverCall;
  zc::Maybe<identity::CallableParameterKey> receiverCallParameterKey;
  zc::Maybe<ir::CompactSpan> receiverCallParameterSpan;
  zc::Maybe<HirLocalBinding> local;
  zc::Maybe<HirNominalAggregateExpression> aggregate;
  zc::Maybe<HirDirectCallExpression> initializerCall;
  bool aggregateIsEnumConstruction = false;
  zc::Maybe<HirErasureRecord> returnErasure;
  zc::Vector<HirLocalWriteStatement> localWrites;
  zc::Vector<PendingLocalWriteValue> localWriteValues;
  zc::Maybe<HirLocalReferenceExpression> localReference;
  zc::Maybe<PendingEqualityCondition> comparisonReturn;
  zc::Maybe<HirLocalFieldProjectionExpression> localFieldProjection;
  zc::Maybe<HirParameterFieldProjectionExpression> parameterFieldProjection;
  bool byValueParameterField = false;
  zc::Maybe<HirParameterFieldWriteStatement> parameterFieldWrite;
  zc::Maybe<checker::checked::CanonicalConstValue> parameterFieldWriteLiteral;
  zc::Maybe<HirReceiverCallExpression> receiverSelfCall;
  zc::Maybe<PendingReceiverFieldArithmetic> receiverFieldArithmetic;
  zc::Maybe<HirReceiverCallExpression> statementReceiverCall;
  zc::Maybe<HirLocalReferenceExpression> statementReceiverReference;
  bool voidBody = false;
  bool returnsStaticLength = false;
  zc::Maybe<HirParameterReferenceExpression> parameterReference;
  zc::Maybe<HirParameterReborrowExpression> parameterReborrow;
  zc::Maybe<HirParameterReferenceExpression> rawDereferenceSource;
  zc::Maybe<HirRawPointerWriteStatement> rawDereferenceWrite;
  zc::Maybe<ir::CompactSpan> writeUnsafeBlockSpan;
  zc::Maybe<checker::checked::CanonicalConstValue> rawDereferenceWriteLiteral;
  zc::Maybe<HirLocalBorrowExpression> localBorrow;
  zc::Maybe<PendingDynFieldAccessReturn> dynFieldAccessReturn;
  zc::Vector<SequentialLocalBinding> deadBindings;
  if (shape.isSequentialLocalReturn) {
    auto sequentialShapeMaybe = sequentialLocalShape(tree, shape.body);
    if (sequentialShapeMaybe == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    SequentialLocalShape sequentialShape{};
    ZC_IF_SOME(value, sequentialShapeMaybe) { sequentialShape = zc::mv(value); }
    // Dead-erase slice: skip the erasure cone (the erased local and its
    // transitively-dead concrete source) so only scalar locals reach
    // MIR/LIR. Unrelated dead scalar locals stay in the shape. The
    // verifier performs the same filter, guaranteeing one identical
    // node-id layout. A filtered shape with zero bindings has no
    // initializer to lower and is rejected.
    {
      const auto dead = deadSequentialBindings(tree, sequentialShape);
      const auto removed =
          erasureRelatedDeadBindings(tree, sequentialShape, dead, deadEraseInitializers);
      bool anyRemoved = false;
      for (const bool isRemoved : removed) {
        if (isRemoved) anyRemoved = true;
      }
      if (anyRemoved) {
        // Collect removed bindings for the fact count validation. The
        // checker produces facts for every binding; the filter skips
        // removed ones, so the count validation must add their
        // contributions back.
        for (size_t i = 0; i < sequentialShape.bindings.size(); ++i) {
          if (removed[i]) deadBindings.add(sequentialShape.bindings[i]);
        }
        auto filtered = filterDeadSequentialBindings(sequentialShape, removed);
        if (filtered.bindings.empty()) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        sequentialShape = zc::mv(filtered);
      }
    }
    const auto returnTypeIndex = facts.nodeTypes().indexOf(sequentialShape.returnValue);
    if (returnTypeIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t returnTypeSlot = 0;
    ZC_IF_SOME(index, returnTypeIndex) { returnTypeSlot = index; }
    const auto sequentialType = facts.nodeTypes().entries()[returnTypeSlot].value;
    if (sequentialType != callable.success || !typeExists(sequentialType, checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Vector<PendingSequentialBinding> pendingBindings;
    zc::Vector<binder::OwnerLocalBindingId> localBindingIds;
    bool hasDirectCallBinding = false;
    bool rejected = false;
    // Set only when a binding's checked aggregate fact is a non-nominal
    // form (array or tuple literal) that has no HIR initializer carrier
    // yet. That is a capability boundary, so it drains as ZOM4099 instead
    // of reaching the incident rail. Every other `rejected` cause in this
    // loop is a genuine fact mismatch and keeps the incident rail.
    bool unsupportedAggregateInitializer = false;
    // An identifier-inner integer cast whose source and target integer
    // types differ is a widening/narrowing conversion the LIR slice has no
    // operation for; it is valid source the body cannot lower, so it drains
    // as the per-definition capability code (ZOM4099), not an invariant.
    bool unsupportedWideningCast = false;
    for (size_t bindingIndex = 0; bindingIndex < sequentialShape.bindings.size(); ++bindingIndex) {
      const auto& binding = sequentialShape.bindings[bindingIndex];
      auto ownerBinding = ownerLocalBindingForPattern(bound.definitions(), binding.pattern, tree);
      auto patternSpan = compactRange(tree.node(binding.pattern).range);
      auto initializerSpan = compactRange(tree.node(binding.initializer).range);
      auto initializerTypeIndex = facts.nodeTypes().indexOf(binding.initializer);
      if (ownerBinding == zc::none || patternSpan == zc::none || initializerSpan == zc::none ||
          initializerTypeIndex == zc::none ||
          !ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(ownerBinding), binding.pattern,
                             tree)) {
        rejected = true;
        break;
      }
      // Every binding shares the function result type in this slice.
      size_t initializerTypeSlot = 0;
      ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
      // Each leading local keeps its own declared type (the initializer's
      // node-type fact, which the checker has already verified matches the
      // binding pattern's annotation); only the returned local must match
      // the function result type, checked separately above.
      const identity::SemanticTypeId bindingType =
          facts.nodeTypes().entries()[initializerTypeSlot].value;
      if (!typeExists(bindingType, checkedTypes)) {
        rejected = true;
        break;
      }
      // A live enum tuple-variant construction in a sequential binding is
      // not lowered yet; reject the owning definition as a capability
      // rejection (ZOM4099) rather than falling through to the count
      // validation.
      if (binding.initializerKind == SequentialInitializerKind::EnumVariantConstruction) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      // A direct-call initializer (`let x = callee();`) resolves the checked
      // call fact and its dispatch fact into a zero-argument HirDirectCall
      // expression carried as this binding's initializer. This site decides
      // only whether the checked call can be *represented* as such a record:
      // a plain, zero-argument, monomorphic, non-raising direct call. It
      // cannot see the enclosing body, so it deliberately does not decide
      // whether the body is lowerable. That decision belongs to the
      // whole-body gate after materialization, which calls the same
      // predicate the MIR strategy calls. Failing here is a capability
      // rejection (ZOM4099), never an invariant: every condition below is
      // ordinary source the pipeline does not lower yet.
      zc::Maybe<HirDirectCallExpression> bindingCall;
      if (binding.initializerKind == SequentialInitializerKind::DirectCall) {
        auto callIndex = facts.calls().indexOf(binding.initializer);
        auto callKey = checkedNodeKey(tree, binding.initializer);
        if (callIndex == zc::none || callKey == zc::none) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        auto dispatchIndex = findDispatchFact(ZC_ASSERT_NONNULL(callKey));
        const ast::NodeId callCalleeNode(
            tree.node(binding.initializer).payload.words[ast::kCallExpressionCalleeWord]);
        auto callCallee = tree.contains(callCalleeNode)
                              ? resolvedDefinition(bound.bindings(), callCalleeNode)
                              : zc::Maybe<identity::DefId>(zc::none);
        if (dispatchIndex == zc::none || callCallee == zc::none) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        size_t callSlot = 0;
        size_t dispatchSlot = 0;
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
        const auto& checkedCall = facts.calls().entries()[callSlot].value;
        const auto& invocation = checkedCall.invocation;
        const auto& selected = invocation.selected.variant();
        const auto& dispatch = dispatchRows[dispatchSlot];
        const auto& dispatchTarget = dispatch.fact.target.variant();
        const auto& dispatchTransform = dispatch.fact.resultTransform.variant();
        bool dispatchOwnerMatches = false;
        ZC_IF_SOME(owner, dispatch.owner) { dispatchOwnerMatches = owner == definition.definition; }
        if (!selected.is<checker::checked::DirectCallable>() ||
            selected.get<checker::checked::DirectCallable>().callee !=
                ZC_ASSERT_NONNULL(callCallee) ||
            invocation.resultType != bindingType || invocation.successType != bindingType ||
            invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
            invocation.receiverAdjustment != zc::none || invocation.arguments.size() != 0 ||
            invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
            invocation.raises != zc::none ||
            !spanMatches(checkedCall.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
            !dispatchOwnerMatches || !dispatchTarget.is<checker::dispatch::DirectTarget>() ||
            dispatchTarget.get<checker::dispatch::DirectTarget>().callee !=
                ZC_ASSERT_NONNULL(callCallee) ||
            !dispatchTransform.is<checker::dispatch::IdentityResultTransform>() ||
            dispatch.fact.receiver != zc::none || dispatch.fact.arguments.size() != 0 ||
            dispatch.fact.successType != bindingType || dispatch.fact.resultType != bindingType ||
            dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
            dispatch.fact.raises != zc::none ||
            !spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        zc::Vector<HirDirectCallArgument> noArguments;
        bindingCall = HirDirectCallExpression{HirNodeId(),
                                              ZC_ASSERT_NONNULL(callCallee),
                                              invocation.calleeType,
                                              bindingType,
                                              zc::mv(noArguments),
                                              zc::none,
                                              zc::none,
                                              ZC_ASSERT_NONNULL(initializerSpan)};
        hasDirectCallBinding = true;
      }
      // Locals must be distinct bindings.
      for (const auto existing : localBindingIds) {
        if (existing == ZC_ASSERT_NONNULL(ownerBinding)) rejected = true;
      }
      if (rejected) break;
      localBindingIds.add(ZC_ASSERT_NONNULL(ownerBinding));
      zc::Maybe<checker::checked::CanonicalConstValue> bindingLiteral;
      zc::Maybe<HirNominalAggregateExpression> bindingAggregate;
      zc::Maybe<identity::CallableParameterKey> bindingParameter;
      zc::Maybe<checker::PrimitiveOperation> bindingOperation;
      identity::SemanticTypeId bindingOperandType = bindingType;
      zc::Maybe<PendingSequentialBinaryOperand> bindingLeftOperand;
      zc::Maybe<PendingSequentialBinaryOperand> bindingRightOperand;
      bool bindingIsUnaryDesugar = false;
      zc::Maybe<identity::CallableParameterKey> bindingTernaryConditionParameter;
      bool bindingTernaryConditionIsLocal = false;
      size_t bindingTernaryConditionLocal = 0;
      bool bindingTernaryConditionIsLiteral = false;
      identity::SemanticTypeId bindingTernaryConditionType = bindingType;
      zc::Maybe<checker::checked::CanonicalConstValue> bindingTernaryConditionLiteral;
      zc::Maybe<checker::checked::CanonicalConstValue> bindingTernaryThenLiteral;
      zc::Maybe<checker::checked::CanonicalConstValue> bindingTernaryElseLiteral;
      zc::Maybe<ir::CompactSpan> bindingTernaryConditionSpan;
      zc::Maybe<ir::CompactSpan> bindingTernaryThenSpan;
      zc::Maybe<ir::CompactSpan> bindingTernaryElseSpan;
      if (binding.initializerKind == SequentialInitializerKind::Literal) {
        auto literalIndex = facts.literals().indexOf(binding.initializer);
        if (literalIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        if (literalFact.type != bindingType ||
            !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          rejected = true;
          break;
        }
        bindingLiteral = literalFact.literal.clone();
      } else if (binding.initializerKind == SequentialInitializerKind::StaticStringLength) {
        bindingLiteral = lowerStaticLength(binding.initializer, binding.lengthSourcePattern,
                                           binding.lengthSourceInitializer, bindingType);
        if (bindingLiteral == zc::none) {
          rejected = true;
          break;
        }
      } else if (binding.initializerKind == SequentialInitializerKind::LiteralStringConcat) {
        bindingLiteral = lowerLiteralConcatenation(binding.initializer, bindingType);
        if (bindingLiteral == zc::none) {
          rejected = true;
          break;
        }
      } else if (binding.initializerKind == SequentialInitializerKind::EnumVariant) {
        // The enum variant's checked literal is its discriminant.
        auto literalIndex = facts.literals().indexOf(binding.initializer);
        if (literalIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        if (literalFact.type != bindingType ||
            !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          rejected = true;
          break;
        }
        bindingLiteral = literalFact.literal.clone();
      } else if (binding.initializerKind == SequentialInitializerKind::Cast) {
        // An integer `as` cast. A scalar-literal inner lowers to the folded
        // constant with the cast result type. An identifier inner is a copy
        // of a parameter or earlier binding; it is admitted only for an
        // identity conversion (source and target the same integer type),
        // since the LIR slice has no widening/narrowing operation.
        auto castIndex = facts.casts().indexOf(binding.initializer);
        if (castIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t castSlot = 0;
        ZC_IF_SOME(index, castIndex) { castSlot = index; }
        const auto& castFact = facts.casts().entries()[castSlot].value;
        if (castFact.node != binding.initializer || castFact.result != bindingType ||
            castFact.target != bindingType) {
          rejected = true;
          break;
        }
        const bool castInnerIsIdent =
            binding.castInnerIsLocal ||
            tree.node(binding.castInnerNode).kind == ast::SyntaxKind::IdentExpr;
        if (castInnerIsIdent) {
          // An identifier inner copies an existing value; only an identity
          // conversion (source == target) has a LIR operation. Widen and
          // narrow casts are valid source this body cannot lower yet.
          if (castFact.source != castFact.target) {
            unsupportedWideningCast = true;
            rejected = true;
            break;
          }
          if (binding.castInnerIsLocal) {
            auto referenceBinding = resolvedOwnerLocal(bound.bindings(), binding.castInnerNode);
            if (referenceBinding == zc::none ||
                binding.castReferencedLocal >= localBindingIds.size() ||
                ZC_ASSERT_NONNULL(referenceBinding) !=
                    localBindingIds[binding.castReferencedLocal]) {
              rejected = true;
              break;
            }
          } else {
            auto parameterHandle =
                resolvedCallableParameter(bound.bindings(), binding.castInnerNode);
            if (parameterHandle == zc::none) {
              rejected = true;
              break;
            }
            zc::Maybe<identity::CallableParameterKey> resolvedKey;
            ZC_IF_SOME(handle, parameterHandle) {
              auto authority = registries.callableParameter(handle);
              ZC_IF_SOME(entry, authority) { resolvedKey = entry.key().clone(); }
            }
            if (resolvedKey == zc::none) {
              rejected = true;
              break;
            }
            bindingParameter = zc::mv(resolvedKey);
          }
        } else {
          auto literalIndex = facts.literals().indexOf(binding.castInnerNode);
          if (literalIndex == zc::none) {
            rejected = true;
            break;
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          if (literalFact.type != bindingType) {
            rejected = true;
            break;
          }
          bindingLiteral = literalFact.literal.clone();
        }
      } else if (binding.initializerKind == SequentialInitializerKind::Aggregate) {
        auto aggregateIndex = facts.aggregates().indexOf(binding.initializer);
        if (aggregateIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t aggregateSlot = 0;
        ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
        const auto& sourceAggregate = facts.aggregates().entries()[aggregateSlot].value;
        if (sourceAggregate.node != binding.initializer ||
            sourceAggregate.resultType != bindingType ||
            !spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          rejected = true;
          break;
        }
        // An array or tuple literal is a checked aggregate too, but it is
        // not a *nominal* one: it carries ArrayAggregate / TupleAggregate
        // and has no nominal definition or per-field keys. This binding
        // form simply has no HIR carrier yet, which is a capability
        // boundary rather than a broken fact. Reporting it through the
        // incident rail turned valid source into "internal compiler error,
        // phase: ir" (incident 95eaea1e7d70f823bda9c065af855866).
        if (!sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>()) {
          unsupportedAggregateInitializer = true;
          rejected = true;
          break;
        }
        zc::Vector<HirNominalAggregateElement> elements;
        for (const auto& sourceElement : sourceAggregate.elements) {
          if (sourceElement.field == zc::none ||
              sourceElement.sourceType != sourceElement.destinationType ||
              sourceElement.adjustment != zc::none) {
            rejected = true;
            break;
          }
          auto elementLiteral = facts.literals().indexOf(sourceElement.sourceNode);
          auto elementSpan = compactRange(tree.node(sourceElement.sourceNode).range);
          if (elementLiteral == zc::none || elementSpan == zc::none) {
            rejected = true;
            break;
          }
          size_t elementSlot = 0;
          ZC_IF_SOME(index, elementLiteral) { elementSlot = index; }
          const auto& literalFact = facts.literals().entries()[elementSlot].value;
          if (literalFact.type != sourceElement.destinationType ||
              !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
            rejected = true;
            break;
          }
          ZC_IF_SOME(field, sourceElement.field) {
            elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                                    literalFact.literal.clone(),
                                                    ZC_ASSERT_NONNULL(elementSpan)});
          }
        }
        if (rejected) break;
        bindingAggregate = HirNominalAggregateExpression{
            HirNodeId(),
            sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
            bindingType,
            zc::mv(elements),
            HirValueCategory::Value,
            ZC_ASSERT_NONNULL(initializerSpan)};
      } else if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
        // A reference to an earlier local must resolve to that owner binding.
        auto referenceBinding = resolvedOwnerLocal(bound.bindings(), binding.initializer);
        if (referenceBinding == zc::none ||
            ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[binding.referencedLocal]) {
          rejected = true;
          break;
        }
      } else if (binding.initializerKind == SequentialInitializerKind::PrimitiveUnary) {
        // A primitive unary initializer desugars to an equivalent binary
        // with a synthetic constant operand. Validate the checked call
        // fact, resolve the real operand, and build the synthetic operand.
        if (binding.unaryOperation == zc::none || binding.unaryOperand == zc::none) {
          rejected = true;
          break;
        }
        auto callIndex = facts.calls().indexOf(binding.initializer);
        if (callIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t callSlot = 0;
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        const auto& callFact = facts.calls().entries()[callSlot].value;
        const auto& call = callFact.invocation;
        const auto& selected = call.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>()) {
          rejected = true;
          break;
        }
        const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
        const auto unaryOperandType =
            call.arguments.size() == 1 ? call.arguments[0].sourceType : bindingType;
        const ast::NodeId unaryOperandNode(
            tree.node(binding.initializer).payload.words[ast::kUnaryExpressionOperandWord]);
        if (!isScalarUnaryOperation(operation) ||
            operation != ZC_ASSERT_NONNULL(binding.unaryOperation) ||
            callFact.node != binding.initializer || call.calleeType != unaryOperandType ||
            call.receiver != zc::none || call.receiverMode != zc::none ||
            call.receiverAdjustment != zc::none || call.arguments.size() != 1 ||
            call.arguments[0].sourceNode != unaryOperandNode ||
            call.arguments[0].sourceType != unaryOperandType || call.successType != bindingType ||
            call.resultType != bindingType || call.substitutions != zc::none ||
            call.witnesses != zc::none || call.raises != zc::none) {
          rejected = true;
          break;
        }
        auto operandKind = primitiveKindOf(checkedTypes, unaryOperandType);
        if (operandKind == zc::none) {
          rejected = true;
          break;
        }
        auto desugar = desugarPrimitiveUnary(operation, ZC_ASSERT_NONNULL(operandKind));
        if (desugar == zc::none) {
          rejected = true;
          break;
        }
        // Resolve the real operand: a parameter reference or a reference to
        // an earlier local. The operand's source span is the identifier's
        // span, not the enclosing unary expression's span.
        const auto& classified = ZC_ASSERT_NONNULL(binding.unaryOperand);
        auto operandSpan = compactRange(tree.node(classified.node).range);
        if (operandSpan == zc::none) {
          rejected = true;
          break;
        }
        zc::Maybe<PendingSequentialBinaryOperand> resolvedReal;
        zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
        zc::Maybe<identity::CallableParameterKey> noParameter;
        zc::Maybe<checker::PrimitiveOperation> noNested;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
        if (classified.kind == SequentialBinaryOperandKind::LocalReference) {
          if (classified.referencedLocal >= localBindingIds.size()) {
            rejected = true;
            break;
          }
          auto referenceBinding = resolvedOwnerLocal(bound.bindings(), classified.node);
          if (referenceBinding == zc::none ||
              ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[classified.referencedLocal]) {
            rejected = true;
            break;
          }
          resolvedReal = PendingSequentialBinaryOperand{SequentialBinaryOperandKind::LocalReference,
                                                        unaryOperandType,
                                                        ZC_ASSERT_NONNULL(operandSpan),
                                                        zc::mv(noLiteral),
                                                        zc::mv(noParameter),
                                                        classified.referencedLocal,
                                                        zc::mv(noNested),
                                                        zc::mv(noNestedLeft),
                                                        zc::mv(noNestedRight),
                                                        classified.node};
        } else if (classified.kind == SequentialBinaryOperandKind::ParameterReference) {
          auto parameterHandle = resolvedCallableParameter(bound.bindings(), classified.node);
          if (parameterHandle == zc::none) {
            rejected = true;
            break;
          }
          zc::Maybe<identity::CallableParameterKey> resolvedKey;
          ZC_IF_SOME(handle, parameterHandle) {
            auto authority = registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) {
              for (const auto& parameter : parameters) {
                if (parameter.key == entry.key() && parameter.type == unaryOperandType) {
                  resolvedKey = entry.key().clone();
                }
              }
            }
          }
          if (resolvedKey == zc::none) {
            rejected = true;
            break;
          }
          resolvedReal =
              PendingSequentialBinaryOperand{SequentialBinaryOperandKind::ParameterReference,
                                             unaryOperandType,
                                             ZC_ASSERT_NONNULL(operandSpan),
                                             zc::mv(noLiteral),
                                             zc::mv(resolvedKey),
                                             0,
                                             zc::mv(noNested),
                                             zc::mv(noNestedLeft),
                                             zc::mv(noNestedRight),
                                             classified.node};
        } else if (classified.kind == SequentialBinaryOperandKind::Literal) {
          const auto fact = facts.literals().entryFor(classified.node);
          if (fact == zc::none || ZC_ASSERT_NONNULL(fact).value.type != unaryOperandType) {
            rejected = true;
            break;
          }
          resolvedReal =
              PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                             unaryOperandType,
                                             ZC_ASSERT_NONNULL(operandSpan),
                                             ZC_ASSERT_NONNULL(fact).value.literal.clone(),
                                             zc::none,
                                             0,
                                             zc::none,
                                             zc::none,
                                             zc::none,
                                             classified.node};
        } else {
          rejected = true;
          break;
        }
        // Build the synthetic constant operand.
        zc::Maybe<checker::checked::CanonicalConstValue> noLiteral2;
        zc::Maybe<identity::CallableParameterKey> noParameter2;
        zc::Maybe<checker::PrimitiveOperation> noNested2;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft2;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight2;
        auto syntheticValue = ZC_ASSERT_NONNULL(desugar).syntheticValue.clone();
        auto syntheticOperand = PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                                               unaryOperandType,
                                                               ZC_ASSERT_NONNULL(initializerSpan),
                                                               zc::mv(syntheticValue),
                                                               zc::mv(noParameter2),
                                                               0,
                                                               zc::mv(noNested2),
                                                               zc::mv(noNestedLeft2),
                                                               zc::mv(noNestedRight2)};
        if (ZC_ASSERT_NONNULL(desugar).syntheticOnLeft) {
          bindingLeftOperand = zc::mv(syntheticOperand);
          bindingRightOperand = zc::mv(ZC_ASSERT_NONNULL(resolvedReal));
        } else {
          bindingLeftOperand = zc::mv(ZC_ASSERT_NONNULL(resolvedReal));
          bindingRightOperand = zc::mv(syntheticOperand);
        }
        bindingOperation = ZC_ASSERT_NONNULL(desugar).binaryOperation;
        bindingOperandType = unaryOperandType;
        bindingIsUnaryDesugar = true;
      } else if (binding.initializerKind == SequentialInitializerKind::Increment) {
        // A prefix increment/decrement initializer (`let y = ++x;`)
        // desugars to a binary write (`x = x +/- 1`) followed by a
        // local-reference initializer. Validate the checked call fact,
        // resolve the operand local, and build the synthetic literal 1.
        if (binding.unaryOperation == zc::none || binding.unaryOperand == zc::none) {
          rejected = true;
          break;
        }
        auto callIndex = facts.calls().indexOf(binding.initializer);
        if (callIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t callSlot = 0;
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        const auto& callFact = facts.calls().entries()[callSlot].value;
        const auto& call = callFact.invocation;
        const auto& selected = call.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>()) {
          rejected = true;
          break;
        }
        const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
        if (operation != checker::PrimitiveOperation::PreIncrement &&
            operation != checker::PrimitiveOperation::PreDecrement) {
          rejected = true;
          break;
        }
        const auto binaryOperation = operation == checker::PrimitiveOperation::PreIncrement
                                         ? checker::PrimitiveOperation::Add
                                         : checker::PrimitiveOperation::Sub;
        const auto unaryOperandType =
            call.arguments.size() == 1 ? call.arguments[0].sourceType : bindingType;
        const ast::NodeId unaryOperandNode(
            tree.node(binding.initializer).payload.words[ast::kUnaryExpressionOperandWord]);
        if (callFact.node != binding.initializer || call.calleeType != unaryOperandType ||
            call.receiver != zc::none || call.receiverMode != zc::none ||
            call.receiverAdjustment != zc::none || call.arguments.size() != 1 ||
            call.arguments[0].sourceNode != unaryOperandNode ||
            call.arguments[0].sourceType != unaryOperandType || call.successType != bindingType ||
            call.resultType != bindingType || call.substitutions != zc::none ||
            call.witnesses != zc::none || call.raises != zc::none) {
          rejected = true;
          break;
        }
        // The operand must be an earlier local (never a parameter).
        const auto& classified = ZC_ASSERT_NONNULL(binding.unaryOperand);
        if (classified.kind != SequentialBinaryOperandKind::LocalReference ||
            classified.referencedLocal >= localBindingIds.size()) {
          rejected = true;
          break;
        }
        auto referenceBinding = resolvedOwnerLocal(bound.bindings(), classified.node);
        if (referenceBinding == zc::none ||
            ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[classified.referencedLocal]) {
          rejected = true;
          break;
        }
        auto operandSpan = compactRange(tree.node(classified.node).range);
        if (operandSpan == zc::none) {
          rejected = true;
          break;
        }
        zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
        zc::Maybe<identity::CallableParameterKey> noParameter;
        zc::Maybe<checker::PrimitiveOperation> noNested;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
        auto resolvedReal =
            PendingSequentialBinaryOperand{SequentialBinaryOperandKind::LocalReference,
                                           unaryOperandType,
                                           ZC_ASSERT_NONNULL(operandSpan),
                                           zc::mv(noLiteral),
                                           zc::mv(noParameter),
                                           classified.referencedLocal,
                                           zc::mv(noNested),
                                           zc::mv(noNestedLeft),
                                           zc::mv(noNestedRight),
                                           classified.node};
        auto unitMagnitude = zc::heapArray<uint8_t>(1);
        unitMagnitude[0] = 1;
        auto syntheticOne =
            checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
        zc::Maybe<checker::checked::CanonicalConstValue> syntheticLiteral = zc::mv(syntheticOne);
        zc::Maybe<identity::CallableParameterKey> noParameter2;
        zc::Maybe<checker::PrimitiveOperation> noNested2;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft2;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight2;
        auto syntheticOperand = PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                                               unaryOperandType,
                                                               ZC_ASSERT_NONNULL(initializerSpan),
                                                               zc::mv(syntheticLiteral),
                                                               zc::mv(noParameter2),
                                                               0,
                                                               zc::mv(noNested2),
                                                               zc::mv(noNestedLeft2),
                                                               zc::mv(noNestedRight2),
                                                               ast::NodeId()};
        bindingLeftOperand = zc::mv(resolvedReal);
        bindingRightOperand = zc::mv(syntheticOperand);
        bindingOperation = binaryOperation;
        bindingOperandType = unaryOperandType;
        bindingIsUnaryDesugar = true;
      } else if (binding.initializerKind == SequentialInitializerKind::PostfixIncrement) {
        // A postfix increment/decrement initializer (`let y = x++;`)
        // desugars to a local-reference initializer (reading the old
        // value) followed by a binary write (`x = x +/- 1`). Validate the
        // checked call fact, resolve the operand local, and build the
        // synthetic literal 1. The write follows the binding, the reverse
        // of the prefix form.
        if (binding.unaryOperation == zc::none || binding.unaryOperand == zc::none) {
          rejected = true;
          break;
        }
        auto callIndex = facts.calls().indexOf(binding.initializer);
        if (callIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t callSlot = 0;
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        const auto& callFact = facts.calls().entries()[callSlot].value;
        const auto& call = callFact.invocation;
        const auto& selected = call.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>()) {
          rejected = true;
          break;
        }
        const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
        if (operation != checker::PrimitiveOperation::PostIncrement &&
            operation != checker::PrimitiveOperation::PostDecrement) {
          rejected = true;
          break;
        }
        const auto binaryOperation = operation == checker::PrimitiveOperation::PostIncrement
                                         ? checker::PrimitiveOperation::Add
                                         : checker::PrimitiveOperation::Sub;
        const auto unaryOperandType =
            call.arguments.size() == 1 ? call.arguments[0].sourceType : bindingType;
        const ast::NodeId unaryOperandNode(
            tree.node(binding.initializer).payload.words[ast::kPostfixExpressionOperandWord]);
        if (callFact.node != binding.initializer || call.calleeType != unaryOperandType ||
            call.receiver != zc::none || call.receiverMode != zc::none ||
            call.receiverAdjustment != zc::none || call.arguments.size() != 1 ||
            call.arguments[0].sourceNode != unaryOperandNode ||
            call.arguments[0].sourceType != unaryOperandType || call.successType != bindingType ||
            call.resultType != bindingType || call.substitutions != zc::none ||
            call.witnesses != zc::none || call.raises != zc::none) {
          rejected = true;
          break;
        }
        // The operand must be an earlier local (never a parameter).
        const auto& classified = ZC_ASSERT_NONNULL(binding.unaryOperand);
        if (classified.kind != SequentialBinaryOperandKind::LocalReference ||
            classified.referencedLocal >= localBindingIds.size()) {
          rejected = true;
          break;
        }
        auto referenceBinding = resolvedOwnerLocal(bound.bindings(), classified.node);
        if (referenceBinding == zc::none ||
            ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[classified.referencedLocal]) {
          rejected = true;
          break;
        }
        auto operandSpan = compactRange(tree.node(classified.node).range);
        if (operandSpan == zc::none) {
          rejected = true;
          break;
        }
        zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
        zc::Maybe<identity::CallableParameterKey> noParameter;
        zc::Maybe<checker::PrimitiveOperation> noNested;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
        auto resolvedReal =
            PendingSequentialBinaryOperand{SequentialBinaryOperandKind::LocalReference,
                                           unaryOperandType,
                                           ZC_ASSERT_NONNULL(operandSpan),
                                           zc::mv(noLiteral),
                                           zc::mv(noParameter),
                                           classified.referencedLocal,
                                           zc::mv(noNested),
                                           zc::mv(noNestedLeft),
                                           zc::mv(noNestedRight),
                                           classified.node};
        auto unitMagnitude = zc::heapArray<uint8_t>(1);
        unitMagnitude[0] = 1;
        auto syntheticOne =
            checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
        zc::Maybe<checker::checked::CanonicalConstValue> syntheticLiteral = zc::mv(syntheticOne);
        zc::Maybe<identity::CallableParameterKey> noParameter2;
        zc::Maybe<checker::PrimitiveOperation> noNested2;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft2;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight2;
        auto syntheticOperand = PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                                               unaryOperandType,
                                                               ZC_ASSERT_NONNULL(initializerSpan),
                                                               zc::mv(syntheticLiteral),
                                                               zc::mv(noParameter2),
                                                               0,
                                                               zc::mv(noNested2),
                                                               zc::mv(noNestedLeft2),
                                                               zc::mv(noNestedRight2),
                                                               ast::NodeId()};
        bindingLeftOperand = zc::mv(resolvedReal);
        bindingRightOperand = zc::mv(syntheticOperand);
        bindingOperation = binaryOperation;
        bindingOperandType = unaryOperandType;
        bindingIsUnaryDesugar = true;
      } else if (binding.initializerKind == SequentialInitializerKind::PrimitiveBinary) {
        // A primitive binary initializer: validate its checked call fact and
        // resolve each operand to a literal, a parameter, or an earlier local.
        auto callIndex = facts.calls().indexOf(binding.initializer);
        if (callIndex == zc::none || binding.leftOperand == zc::none ||
            binding.rightOperand == zc::none) {
          rejected = true;
          break;
        }
        size_t callSlot = 0;
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        const auto& callFact = facts.calls().entries()[callSlot].value;
        const auto& call = callFact.invocation;
        const auto& selected = call.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>()) {
          rejected = true;
          break;
        }
        const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
        const bool comparison = isScalarComparisonOperation(operation);
        const bool arithmetic = isScalarArithmeticOperation(operation);
        // The operand type is the shared argument type; a comparison yields
        // a bool result while an arithmetic operator yields its operand
        // type. The binding (result) type is the local's own declared type.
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
            call.arguments[1].sourceType != binaryOperandType || call.successType != bindingType ||
            call.resultType != bindingType || call.substitutions != zc::none ||
            call.witnesses != zc::none || call.raises != zc::none) {
          rejected = true;
          break;
        }
        // Resolve each classified operand into a materializable operand. A
        // leaf resolver builds a literal/parameter/local operand; the operand
        // resolver additionally handles a nested one-level binary by
        // validating its own checked call fact keyed on the operand node.
        auto resolveLeaf = [&](const SequentialBinaryLeafOperand& leaf,
                               identity::SemanticTypeId leafType)
            -> zc::Maybe<PendingSequentialBinaryLeafOperand> {
          auto leafSpan = compactRange(tree.node(leaf.node).range);
          if (leafSpan == zc::none) return zc::none;
          if (leaf.kind == SequentialBinaryOperandKind::Literal) {
            auto leafLiteral = facts.literals().indexOf(leaf.node);
            if (leafLiteral == zc::none) return zc::none;
            size_t leafLiteralSlot = 0;
            ZC_IF_SOME(index, leafLiteral) { leafLiteralSlot = index; }
            const auto& literalFact = facts.literals().entries()[leafLiteralSlot].value;
            if (literalFact.type != leafType) return zc::none;
            zc::Maybe<checker::checked::CanonicalConstValue> literalValue =
                literalFact.literal.clone();
            zc::Maybe<identity::CallableParameterKey> noParameter;
            return PendingSequentialBinaryLeafOperand{SequentialBinaryOperandKind::Literal,
                                                      leafType,
                                                      ZC_ASSERT_NONNULL(leafSpan),
                                                      zc::mv(literalValue),
                                                      zc::mv(noParameter),
                                                      0,
                                                      leaf.node};
          }
          if (leaf.kind == SequentialBinaryOperandKind::LocalReference) {
            if (leaf.referencedLocal >= localBindingIds.size()) return zc::none;
            auto referenceBinding = resolvedOwnerLocal(bound.bindings(), leaf.node);
            if (referenceBinding == zc::none ||
                ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[leaf.referencedLocal]) {
              return zc::none;
            }
            zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
            zc::Maybe<identity::CallableParameterKey> noParameter;
            return PendingSequentialBinaryLeafOperand{SequentialBinaryOperandKind::LocalReference,
                                                      leafType,
                                                      ZC_ASSERT_NONNULL(leafSpan),
                                                      zc::mv(noLiteral),
                                                      zc::mv(noParameter),
                                                      leaf.referencedLocal,
                                                      leaf.node};
          }
          auto parameterHandle = resolvedCallableParameter(bound.bindings(), leaf.node);
          if (parameterHandle == zc::none) return zc::none;
          zc::Maybe<identity::CallableParameterKey> resolvedKey;
          ZC_IF_SOME(handle, parameterHandle) {
            auto authority = registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) {
              for (const auto& parameter : parameters) {
                if (parameter.key == entry.key() && parameter.type == leafType) {
                  resolvedKey = entry.key().clone();
                }
              }
            }
          }
          if (resolvedKey == zc::none) return zc::none;
          zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
          return PendingSequentialBinaryLeafOperand{SequentialBinaryOperandKind::ParameterReference,
                                                    leafType,
                                                    ZC_ASSERT_NONNULL(leafSpan),
                                                    zc::mv(noLiteral),
                                                    zc::mv(resolvedKey),
                                                    0,
                                                    leaf.node};
        };
        auto resolveOperand = [&](const SequentialBinaryOperand& operand)
            -> zc::Maybe<PendingSequentialBinaryOperand> {
          auto operandSpan = compactRange(tree.node(operand.node).range);
          if (operandSpan == zc::none) return zc::none;
          zc::Maybe<checker::PrimitiveOperation> noNestedOperation;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
          if (operand.kind == SequentialBinaryOperandKind::NestedBinary) {
            // A nested one-level binary carries its own checked call fact keyed
            // on the operand node; validate it as a same-typed arithmetic (or
            // comparison agreeing on type) binary of two same-typed leaves.
            auto nestedCallIndex = facts.calls().indexOf(operand.node);
            if (nestedCallIndex == zc::none || operand.nestedLeft == zc::none ||
                operand.nestedRight == zc::none || operand.nestedOperation == zc::none) {
              return zc::none;
            }
            size_t nestedCallSlot = 0;
            ZC_IF_SOME(index, nestedCallIndex) { nestedCallSlot = index; }
            const auto& nestedFact = facts.calls().entries()[nestedCallSlot].value;
            const auto& nestedCall = nestedFact.invocation;
            const auto& nestedSelected = nestedCall.selected.variant();
            if (!nestedSelected.is<checker::checked::PrimitiveCallable>()) return zc::none;
            const auto nestedOp =
                nestedSelected.get<checker::checked::PrimitiveCallable>().operation;
            const bool nestedComparison = isScalarComparisonOperation(nestedOp);
            const bool nestedArithmetic = isScalarArithmeticOperation(nestedOp);
            const auto nestedOperandType = nestedCall.arguments.size() == 2
                                               ? nestedCall.arguments[0].sourceType
                                               : binaryOperandType;
            // The nested result feeds the parent operand slot, so its result
            // type must equal the parent operand type; a comparison result
            // (bool) can only agree when the parent operand type is bool.
            const bool nestedSupported =
                (nestedArithmetic && nestedOperandType == binaryOperandType) ||
                (nestedComparison && binaryOperandType == nestedCall.resultType);
            const ast::NodeId nestedLeftNode(
                tree.node(operand.node).payload.words[ast::kBinaryExprLhsWord]);
            const ast::NodeId nestedRightNode(
                tree.node(operand.node).payload.words[ast::kBinaryExprRhsWord]);
            if (!nestedSupported || nestedOp != ZC_ASSERT_NONNULL(operand.nestedOperation) ||
                nestedFact.node != operand.node || nestedCall.calleeType != nestedOperandType ||
                nestedCall.receiver != zc::none || nestedCall.receiverMode != zc::none ||
                nestedCall.receiverAdjustment != zc::none || nestedCall.arguments.size() != 2 ||
                nestedCall.arguments[0].sourceNode != nestedLeftNode ||
                nestedCall.arguments[0].sourceType != nestedOperandType ||
                nestedCall.arguments[1].sourceNode != nestedRightNode ||
                nestedCall.arguments[1].sourceType != nestedOperandType ||
                nestedCall.resultType != binaryOperandType ||
                nestedCall.substitutions != zc::none || nestedCall.witnesses != zc::none ||
                nestedCall.raises != zc::none) {
              return zc::none;
            }
            zc::Maybe<PendingSequentialBinaryLeafOperand> resolvedNestedLeft;
            zc::Maybe<PendingSequentialBinaryLeafOperand> resolvedNestedRight;
            ZC_IF_SOME(leaf, operand.nestedLeft) {
              resolvedNestedLeft = resolveLeaf(leaf, nestedOperandType);
            }
            ZC_IF_SOME(leaf, operand.nestedRight) {
              resolvedNestedRight = resolveLeaf(leaf, nestedOperandType);
            }
            if (resolvedNestedLeft == zc::none || resolvedNestedRight == zc::none) {
              return zc::none;
            }
            zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
            zc::Maybe<identity::CallableParameterKey> noParameter;
            zc::Maybe<checker::PrimitiveOperation> nestedOperation = nestedOp;
            return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::NestedBinary,
                                                  binaryOperandType,
                                                  ZC_ASSERT_NONNULL(operandSpan),
                                                  zc::mv(noLiteral),
                                                  zc::mv(noParameter),
                                                  0,
                                                  zc::mv(nestedOperation),
                                                  zc::mv(resolvedNestedLeft),
                                                  zc::mv(resolvedNestedRight),
                                                  operand.node};
          }
          if (operand.kind == SequentialBinaryOperandKind::Literal) {
            auto operandLiteral = facts.literals().indexOf(operand.node);
            if (operandLiteral == zc::none) return zc::none;
            size_t operandLiteralSlot = 0;
            ZC_IF_SOME(index, operandLiteral) { operandLiteralSlot = index; }
            const auto& literalFact = facts.literals().entries()[operandLiteralSlot].value;
            if (literalFact.type != binaryOperandType) return zc::none;
            zc::Maybe<checker::checked::CanonicalConstValue> literalValue =
                literalFact.literal.clone();
            zc::Maybe<identity::CallableParameterKey> noParameter;
            return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                                  binaryOperandType,
                                                  ZC_ASSERT_NONNULL(operandSpan),
                                                  zc::mv(literalValue),
                                                  zc::mv(noParameter),
                                                  0,
                                                  zc::mv(noNestedOperation),
                                                  zc::mv(noNestedLeft),
                                                  zc::mv(noNestedRight),
                                                  operand.node};
          }
          if (operand.kind == SequentialBinaryOperandKind::LocalReference) {
            if (operand.referencedLocal >= localBindingIds.size()) return zc::none;
            auto referenceBinding = resolvedOwnerLocal(bound.bindings(), operand.node);
            if (referenceBinding == zc::none ||
                ZC_ASSERT_NONNULL(referenceBinding) != localBindingIds[operand.referencedLocal]) {
              return zc::none;
            }
            zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
            zc::Maybe<identity::CallableParameterKey> noParameter;
            return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::LocalReference,
                                                  binaryOperandType,
                                                  ZC_ASSERT_NONNULL(operandSpan),
                                                  zc::mv(noLiteral),
                                                  zc::mv(noParameter),
                                                  operand.referencedLocal,
                                                  zc::mv(noNestedOperation),
                                                  zc::mv(noNestedLeft),
                                                  zc::mv(noNestedRight),
                                                  operand.node};
          }
          auto parameterHandle = resolvedCallableParameter(bound.bindings(), operand.node);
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
          zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
          return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::ParameterReference,
                                                binaryOperandType,
                                                ZC_ASSERT_NONNULL(operandSpan),
                                                zc::mv(noLiteral),
                                                zc::mv(resolvedKey),
                                                0,
                                                zc::mv(noNestedOperation),
                                                zc::mv(noNestedLeft),
                                                zc::mv(noNestedRight),
                                                operand.node};
        };
        ZC_IF_SOME(leftClassified, binding.leftOperand) {
          ZC_IF_SOME(rightClassified, binding.rightOperand) {
            auto resolvedLeft = resolveOperand(leftClassified);
            auto resolvedRight = resolveOperand(rightClassified);
            if (resolvedLeft == zc::none || resolvedRight == zc::none) {
              rejected = true;
            } else {
              bindingOperation = operation;
              bindingOperandType = binaryOperandType;
              bindingLeftOperand = zc::mv(resolvedLeft);
              bindingRightOperand = zc::mv(resolvedRight);
            }
          }
        }
        if (rejected) break;
      } else if (binding.initializerKind == SequentialInitializerKind::Ternary) {
        // A ternary conditional expression `cond ? then : else`. The
        // condition is a bool IdentExpr naming a parameter or an earlier
        // local; both branches are scalar literals of the same type.
        auto condSpan = compactRange(tree.node(binding.ternaryCondNode).range);
        auto thenSpan = compactRange(tree.node(binding.ternaryThenNode).range);
        auto elseSpan = compactRange(tree.node(binding.ternaryElseNode).range);
        if (condSpan == zc::none || thenSpan == zc::none || elseSpan == zc::none) {
          rejected = true;
          break;
        }
        // Resolve the condition to a bool literal, a parameter, or an
        // earlier local.
        if (binding.ternaryConditionIsLiteral) {
          bindingTernaryConditionIsLiteral = true;
          auto condLiteralIndex = facts.literals().indexOf(binding.ternaryCondNode);
          if (condLiteralIndex == zc::none) {
            rejected = true;
            break;
          }
          size_t condLiteralSlot = 0;
          ZC_IF_SOME(index, condLiteralIndex) { condLiteralSlot = index; }
          const auto& condLiteralFact = facts.literals().entries()[condLiteralSlot].value;
          bindingTernaryConditionLiteral = condLiteralFact.literal.clone();
        } else if (binding.ternaryConditionIsLocal) {
          bindingTernaryConditionIsLocal = true;
          for (size_t earlier = 0; earlier < bindingIndex; ++earlier) {
            if (matchesLocalReference(tree, sequentialShape.bindings[earlier].pattern,
                                      binding.ternaryCondNode)) {
              bindingTernaryConditionLocal = earlier;
              break;
            }
          }
        } else {
          auto parameterHandle =
              resolvedCallableParameter(bound.bindings(), binding.ternaryCondNode);
          if (parameterHandle == zc::none) {
            rejected = true;
            break;
          }
          zc::Maybe<identity::CallableParameterKey> resolvedKey;
          ZC_IF_SOME(handle, parameterHandle) {
            auto authority = registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) {
              for (const auto& parameter : parameters) {
                if (parameter.key == entry.key()) { resolvedKey = entry.key().clone(); }
              }
            }
          }
          if (resolvedKey == zc::none) {
            rejected = true;
            break;
          }
          bindingTernaryConditionParameter = zc::mv(resolvedKey);
        }
        // The condition type is bool.
        auto condTypeIndex = facts.nodeTypes().indexOf(binding.ternaryCondNode);
        if (condTypeIndex == zc::none) {
          rejected = true;
          break;
        }
        size_t condTypeSlot = 0;
        ZC_IF_SOME(index, condTypeIndex) { condTypeSlot = index; }
        bindingTernaryConditionType = facts.nodeTypes().entries()[condTypeSlot].value;
        // Both branches are scalar literals; fetch their literal facts.
        for (const auto* branchNode : {&binding.ternaryThenNode, &binding.ternaryElseNode}) {
          auto literalIndex = facts.literals().indexOf(*branchNode);
          if (literalIndex == zc::none) {
            rejected = true;
            break;
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          if (literalFact.type != bindingType) {
            rejected = true;
            break;
          }
          if (branchNode == &binding.ternaryThenNode) {
            bindingTernaryThenLiteral = literalFact.literal.clone();
          } else {
            bindingTernaryElseLiteral = literalFact.literal.clone();
          }
        }
        if (rejected) break;
        bindingTernaryConditionSpan = ZC_ASSERT_NONNULL(condSpan);
        bindingTernaryThenSpan = ZC_ASSERT_NONNULL(thenSpan);
        bindingTernaryElseSpan = ZC_ASSERT_NONNULL(elseSpan);
      } else if (binding.initializerKind == SequentialInitializerKind::DirectCall) {
        // The payload was resolved with the call fact above; the initializer
        // is a HirDirectCallExpression and carries no further operand.
        if (bindingCall == zc::none) {
          rejected = true;
          break;
        }
      } else {
        // A reference to a parameter must resolve to a declared parameter.
        auto parameterHandle = resolvedCallableParameter(bound.bindings(), binding.initializer);
        if (parameterHandle == zc::none) {
          rejected = true;
          break;
        }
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
        if (resolvedKey == zc::none) {
          rejected = true;
          break;
        }
        bindingParameter = zc::mv(resolvedKey);
      }
      pendingBindings.add(PendingSequentialBinding{
          bindingType,
          ZC_ASSERT_NONNULL(patternSpan),
          ZC_ASSERT_NONNULL(initializerSpan),
          binding.initializerKind,
          zc::mv(bindingLiteral),
          zc::mv(bindingAggregate),
          zc::mv(bindingCall),
          zc::mv(bindingParameter),
          binding.initializerKind == SequentialInitializerKind::Cast ? binding.castReferencedLocal
                                                                     : binding.referencedLocal,
          zc::mv(bindingOperation),
          bindingOperandType,
          zc::mv(bindingLeftOperand),
          zc::mv(bindingRightOperand),
          bindingIsUnaryDesugar,
          zc::mv(bindingTernaryConditionParameter),
          bindingTernaryConditionIsLocal,
          bindingTernaryConditionLocal,
          bindingTernaryConditionIsLiteral,
          bindingTernaryConditionType,
          zc::mv(bindingTernaryConditionLiteral),
          zc::mv(bindingTernaryThenLiteral),
          zc::mv(bindingTernaryElseLiteral),
          zc::mv(bindingTernaryConditionSpan),
          zc::mv(bindingTernaryThenSpan),
          zc::mv(bindingTernaryElseSpan),
          tree.node(binding.initializer).kind == ast::SyntaxKind::MatchExpr,
          binding.matchHasDefaultArm,
          binding.declarator,
          binding.initializer,
          binding.castInnerIsLocal});
    }
    if (rejected) {
      // A non-nominal aggregate initializer (array or tuple literal) is a
      // valid binding form with no HIR carrier yet, so it drains as a
      // capability rejection (ZOM4099). Any other cause is a fact the
      // verifier should have established, and stays on the incident rail.
      if (unsupportedAggregateInitializer || unsupportedWideningCast) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // The returned value names a parameter, one of the declared locals, is
    // one primitive binary over those bindings and scalar literals, or is a
    // scalar literal independent of every binding.
    zc::Maybe<identity::CallableParameterKey> returnParameter;
    zc::Maybe<PendingSequentialBinding> returnBinary;
    zc::Maybe<checker::checked::CanonicalConstValue> returnLiteral;
    size_t returnLocal = 0;
    ZC_IF_SOME(index, sequentialShape.returnsLocal) { returnLocal = index; }
    const bool returnsPrimitiveBinary =
        sequentialShape.returnsLocal == zc::none && tree.contains(sequentialShape.returnValue) &&
        tree.node(sequentialShape.returnValue).kind == ast::SyntaxKind::BinaryExpr;
    if (returnsPrimitiveBinary) {
      // A trailing binary reuses the binding-initializer contract exactly:
      // one checked scalar call over two leaf operands, each a literal or
      // one of the leading bindings.
      const ast::NodeId binaryNode = sequentialShape.returnValue;
      auto binaryCallIndex = facts.calls().indexOf(binaryNode);
      auto binaryTypeIndex = facts.nodeTypes().indexOf(binaryNode);
      if (binaryCallIndex == zc::none || binaryTypeIndex == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t binaryCallSlot = 0;
      size_t binaryTypeSlot = 0;
      ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
      ZC_IF_SOME(index, binaryTypeIndex) { binaryTypeSlot = index; }
      const auto& binaryCallFact = facts.calls().entries()[binaryCallSlot].value;
      const auto& binaryCall = binaryCallFact.invocation;
      const auto& binarySelected = binaryCall.selected.variant();
      const auto binaryNodeType = facts.nodeTypes().entries()[binaryTypeSlot].value;
      if (!binarySelected.is<checker::checked::PrimitiveCallable>() ||
          binaryCallFact.node != binaryNode || binaryCall.arguments.size() != 2 ||
          binaryCall.receiver != zc::none || binaryCall.receiverMode != zc::none ||
          binaryCall.receiverAdjustment != zc::none || binaryCall.substitutions != zc::none ||
          binaryCall.witnesses != zc::none || binaryCall.raises != zc::none ||
          binaryNodeType != sequentialType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto binaryOperation =
          binarySelected.get<checker::checked::PrimitiveCallable>().operation;
      const bool binaryComparison = isScalarComparisonOperation(binaryOperation);
      const bool binaryArithmetic = isScalarArithmeticOperation(binaryOperation);
      const auto binaryOperandType = binaryCall.arguments[0].sourceType;
      if (!(binaryComparison || (binaryArithmetic && sequentialType == binaryOperandType)) ||
          binaryCall.calleeType != binaryOperandType ||
          binaryCall.arguments[1].sourceType != binaryOperandType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // Each operand is a scalar literal, one of the leading bindings, or a
      // one-level nested primitive binary over those same leaves. The
      // nested form mirrors the binding-initializer rail exactly, so the
      // two positions share one leaf contract.
      auto resolveTrailingLeaf =
          [&](ast::NodeId operandNode) -> zc::Maybe<PendingSequentialBinaryOperand> {
        auto operandSpan = compactRange(tree.node(operandNode).range);
        if (operandSpan == zc::none) { return zc::none; }
        zc::Maybe<zc::Maybe<identity::CallableParameterKey>> noParameter;
        if (tree.node(operandNode).kind == ast::SyntaxKind::BinaryExpr) {
          // A nested one-level binary carries its own checked call fact keyed
          // on the operand node; it must be a same-typed arithmetic (or a
          // comparison agreeing with the parent operand slot) over two
          // literal/binding leaves.
          auto nestedCallIndex = facts.calls().indexOf(operandNode);
          if (nestedCallIndex == zc::none) { return zc::none; }
          size_t nestedCallSlot = 0;
          ZC_IF_SOME(index, nestedCallIndex) { nestedCallSlot = index; }
          const auto& nestedFact = facts.calls().entries()[nestedCallSlot].value;
          const auto& nestedCall = nestedFact.invocation;
          const auto& nestedSelected = nestedCall.selected.variant();
          if (!nestedSelected.is<checker::checked::PrimitiveCallable>()) { return zc::none; }
          const auto nestedOp = nestedSelected.get<checker::checked::PrimitiveCallable>().operation;
          const bool nestedComparison = isScalarComparisonOperation(nestedOp);
          const bool nestedArithmetic = isScalarArithmeticOperation(nestedOp);
          if (nestedCall.arguments.size() != 2) { return zc::none; }
          const auto nestedOperandType = nestedCall.arguments[0].sourceType;
          const bool nestedSupported =
              (nestedArithmetic && nestedOperandType == binaryOperandType) ||
              (nestedComparison && binaryOperandType == nestedCall.resultType);
          const ast::NodeId nestedLeftNode(
              tree.node(operandNode).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId nestedRightNode(
              tree.node(operandNode).payload.words[ast::kBinaryExprRhsWord]);
          if (!nestedSupported || nestedFact.node != operandNode ||
              nestedCall.calleeType != nestedOperandType || nestedCall.receiver != zc::none ||
              nestedCall.receiverMode != zc::none || nestedCall.receiverAdjustment != zc::none ||
              nestedCall.arguments[0].sourceNode != nestedLeftNode ||
              nestedCall.arguments[0].sourceType != nestedOperandType ||
              nestedCall.arguments[1].sourceNode != nestedRightNode ||
              nestedCall.arguments[1].sourceType != nestedOperandType ||
              nestedCall.resultType != binaryOperandType || nestedCall.substitutions != zc::none ||
              nestedCall.witnesses != zc::none || nestedCall.raises != zc::none) {
            return zc::none;
          }
          // The inner leaves are literal or leading-binding references; a
          // further binary nesting stays unclaimed.
          auto resolveNestedLeaf =
              [&](ast::NodeId leafNode) -> zc::Maybe<PendingSequentialBinaryLeafOperand> {
            auto leafSpan = compactRange(tree.node(leafNode).range);
            if (leafSpan == zc::none) { return zc::none; }
            if (isScalarLiteral(tree.node(leafNode).kind)) {
              auto leafLiteral = facts.literals().indexOf(leafNode);
              if (leafLiteral == zc::none) { return zc::none; }
              size_t leafLiteralSlot = 0;
              ZC_IF_SOME(index, leafLiteral) { leafLiteralSlot = index; }
              const auto& literalFact = facts.literals().entries()[leafLiteralSlot].value;
              if (literalFact.type != nestedOperandType) { return zc::none; }
              zc::Maybe<identity::CallableParameterKey> noLeafParameter;
              zc::Maybe<checker::checked::CanonicalConstValue> leafLiteralValue =
                  literalFact.literal.clone();
              return PendingSequentialBinaryLeafOperand{SequentialBinaryOperandKind::Literal,
                                                        nestedOperandType,
                                                        ZC_ASSERT_NONNULL(leafSpan),
                                                        zc::mv(leafLiteralValue),
                                                        zc::mv(noLeafParameter),
                                                        0,
                                                        leafNode};
            }
            if (tree.node(leafNode).kind != ast::SyntaxKind::IdentExpr) { return zc::none; }
            for (size_t index = 0; index < sequentialShape.bindings.size(); ++index) {
              if (!matchesLocalReference(tree, sequentialShape.bindings[index].pattern, leafNode)) {
                continue;
              }
              zc::Maybe<checker::checked::CanonicalConstValue> noLeafLiteral;
              zc::Maybe<identity::CallableParameterKey> noLeafParameter;
              return PendingSequentialBinaryLeafOperand{SequentialBinaryOperandKind::LocalReference,
                                                        nestedOperandType,
                                                        ZC_ASSERT_NONNULL(leafSpan),
                                                        zc::mv(noLeafLiteral),
                                                        zc::mv(noLeafParameter),
                                                        index,
                                                        leafNode};
            }
            return zc::none;
          };
          auto nestedLeft = resolveNestedLeaf(nestedLeftNode);
          auto nestedRight = resolveNestedLeaf(nestedRightNode);
          if (nestedLeft == zc::none || nestedRight == zc::none) { return zc::none; }
          zc::Maybe<checker::PrimitiveOperation> nestedOperation = nestedOp;
          zc::Maybe<checker::checked::CanonicalConstValue> noNestedLiteral;
          zc::Maybe<identity::CallableParameterKey> noNestedParameter;
          return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::NestedBinary,
                                                binaryOperandType,
                                                ZC_ASSERT_NONNULL(operandSpan),
                                                zc::mv(noNestedLiteral),
                                                zc::mv(noNestedParameter),
                                                0,
                                                zc::mv(nestedOperation),
                                                zc::mv(nestedLeft),
                                                zc::mv(nestedRight),
                                                operandNode};
        }
        if (isScalarLiteral(tree.node(operandNode).kind)) {
          auto literalIndex = facts.literals().indexOf(operandNode);
          if (literalIndex == zc::none) { return zc::none; }
          size_t literalSlot = 0;
          ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          if (literalFact.type != binaryOperandType) { return zc::none; }
          zc::Maybe<checker::PrimitiveOperation> noNestedOperation;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
          return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                                binaryOperandType,
                                                ZC_ASSERT_NONNULL(operandSpan),
                                                literalFact.literal.clone(),
                                                zc::Maybe<identity::CallableParameterKey>(),
                                                0,
                                                zc::mv(noNestedOperation),
                                                zc::mv(noNestedLeft),
                                                zc::mv(noNestedRight),
                                                operandNode};
        }
        if (tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) { return zc::none; }
        size_t referencedLocal = 0;
        bool found = false;
        for (size_t index = 0; index < sequentialShape.bindings.size(); ++index) {
          if (matchesLocalReference(tree, sequentialShape.bindings[index].pattern, operandNode)) {
            referencedLocal = index;
            found = true;
            break;
          }
        }
        if (found) {
          zc::Maybe<checker::PrimitiveOperation> noNestedOperation;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
          return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::LocalReference,
                                                binaryOperandType,
                                                ZC_ASSERT_NONNULL(operandSpan),
                                                zc::Maybe<checker::checked::CanonicalConstValue>(),
                                                zc::Maybe<identity::CallableParameterKey>(),
                                                referencedLocal,
                                                zc::mv(noNestedOperation),
                                                zc::mv(noNestedLeft),
                                                zc::mv(noNestedRight),
                                                operandNode};
        }
        // A trailing binary leaf may also read a callable parameter, but
        // only on the write-plus-binary rail (`mut s = 1; s = 2; return
        // z + s;`): a parameter leaf beside a mere binding and no write
        // (`let x = 2; return a < x;`) stays on the capability drain.
        if (sequentialShape.localWrites.empty()) { return zc::none; }
        auto trailingParameterHandle = resolvedCallableParameter(bound.bindings(), operandNode);
        if (trailingParameterHandle == zc::none) { return zc::none; }
        zc::Maybe<identity::CallableParameterKey> trailingParameter;
        ZC_IF_SOME(handle, trailingParameterHandle) {
          auto authority = registries.callableParameter(handle);
          ZC_IF_SOME(entry, authority) {
            for (const auto& parameter : parameters) {
              if (parameter.key == entry.key() && parameter.type == binaryOperandType) {
                trailingParameter = entry.key().clone();
              }
            }
          }
        }
        if (trailingParameter == zc::none) { return zc::none; }
        {
          zc::Maybe<checker::PrimitiveOperation> noNestedOperation;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
          zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
          return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::ParameterReference,
                                                binaryOperandType,
                                                ZC_ASSERT_NONNULL(operandSpan),
                                                zc::Maybe<checker::checked::CanonicalConstValue>(),
                                                zc::mv(trailingParameter),
                                                0,
                                                zc::mv(noNestedOperation),
                                                zc::mv(noNestedLeft),
                                                zc::mv(noNestedRight),
                                                operandNode};
        }
      };
      const ast::NodeId binaryLeft(tree.node(binaryNode).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(binaryNode).payload.words[ast::kBinaryExprRhsWord]);
      auto trailingLeft = resolveTrailingLeaf(binaryLeft);
      auto trailingRight = resolveTrailingLeaf(binaryRight);
      if (trailingLeft == zc::none || trailingRight == zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      auto trailingSpan = compactRange(tree.node(binaryNode).range);
      if (trailingSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      returnBinary = PendingSequentialBinding{sequentialType,
                                              ZC_ASSERT_NONNULL(trailingSpan),
                                              ZC_ASSERT_NONNULL(trailingSpan),
                                              SequentialInitializerKind::PrimitiveBinary,
                                              zc::Maybe<checker::checked::CanonicalConstValue>(),
                                              zc::Maybe<HirNominalAggregateExpression>(),
                                              zc::Maybe<HirDirectCallExpression>(),
                                              zc::Maybe<identity::CallableParameterKey>(),
                                              0,
                                              binaryOperation,
                                              binaryOperandType,
                                              zc::mv(trailingLeft),
                                              zc::mv(trailingRight),
                                              /*isUnaryDesugar=*/false,
                                              zc::Maybe<identity::CallableParameterKey>(),
                                              /*ternaryConditionIsLocal=*/false,
                                              /*ternaryConditionLocal=*/0,
                                              /*ternaryConditionIsLiteral=*/false,
                                              sequentialType,
                                              zc::Maybe<checker::checked::CanonicalConstValue>(),
                                              zc::Maybe<checker::checked::CanonicalConstValue>(),
                                              zc::Maybe<checker::checked::CanonicalConstValue>(),
                                              zc::Maybe<ir::CompactSpan>(),
                                              zc::Maybe<ir::CompactSpan>(),
                                              zc::Maybe<ir::CompactSpan>(),
                                              /*isMatchExpr=*/false,
                                              /*matchHasDefaultArm=*/false,
                                              /*declaratorNode=*/ast::NodeId(),
                                              /*initializerNode=*/binaryNode};
    } else if (sequentialShape.returnsLiteral) {
      // A scalar-literal return independent of the leading bindings
      // (`let b = 7; return 2;`). The literal fact carries the returned
      // constant; the bindings lower but never feed the return.
      auto literalIndex = facts.literals().indexOf(sequentialShape.returnValue);
      if (literalIndex == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      if (literalFact.node != sequentialShape.returnValue || literalFact.type != sequentialType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      returnLiteral = literalFact.literal.clone();
    } else if (sequentialShape.returnsLocal == zc::none) {
      auto parameterHandle =
          resolvedCallableParameter(bound.bindings(), sequentialShape.returnValue);
      if (parameterHandle == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      ZC_IF_SOME(handle, parameterHandle) {
        auto authority = registries.callableParameter(handle);
        ZC_IF_SOME(entry, authority) {
          for (const auto& parameter : parameters) {
            if (parameter.key == entry.key() && parameter.type == sequentialType) {
              returnParameter = entry.key().clone();
            }
          }
        }
      }
      if (returnParameter == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
    }
    auto returnValueSpan = compactRange(tree.node(sequentialShape.returnValue).range);
    if (returnValueSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    // Resolve each trailing write's value payload from the checker facts.
    zc::Vector<PendingSequentialLocalWrite> pendingWrites;
    for (const auto& write : sequentialShape.localWrites) {
      PendingSequentialLocalWrite pendingWrite{};
      pendingWrite.targetBinding = write.targetBinding;
      pendingWrite.valueKind = write.valueKind;
      if (write.valueKind == SequentialInitializerKind::Literal) {
        auto literalIndex = facts.literals().indexOf(write.value);
        if (literalIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        pendingWrite.literal = facts.literals().entries()[literalSlot].value.literal.clone();
      } else if (write.valueKind == SequentialInitializerKind::ParameterReference) {
        auto parameterHandle = resolvedCallableParameter(bound.bindings(), write.value);
        if (parameterHandle == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        ZC_IF_SOME(handle, parameterHandle) {
          auto authority = registries.callableParameter(handle);
          ZC_IF_SOME(entry, authority) { pendingWrite.parameter = entry.key().clone(); }
        }
        if (pendingWrite.parameter == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
      } else if (write.valueKind == SequentialInitializerKind::LocalReference) {
        // A copy of an earlier binding resolves to that owner local, the
        // same contract a LocalReference binding initializer applies.
        if (write.referencedBinding >= localBindingIds.size()) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto sourceBinding = resolvedOwnerLocal(bound.bindings(), write.value);
        if (sourceBinding == zc::none ||
            ZC_ASSERT_NONNULL(sourceBinding) != localBindingIds[write.referencedBinding]) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        pendingWrite.referencedBinding = write.referencedBinding;
      }
      pendingWrites.add(zc::mv(pendingWrite));
    }
    auto scopedBody = collectScopedBody(sequentialShape, ordinal);
    if (scopedBody.is<HirBuildResult>()) return zc::mv(scopedBody).get<HirBuildResult>();
    auto scopes = zc::mv(scopedBody).get<PendingScopedBody>();
    if (hasDirectCallBinding && scopes.scopes.empty()) {
      sequentialCallDefinitions.add(definition.definition);
    }
    PendingSequentialLocalReturn sequential{zc::mv(pendingBindings),
                                            zc::mv(pendingWrites),
                                            zc::mv(returnBinary),
                                            sequentialType,
                                            zc::mv(returnParameter),
                                            returnLocal,
                                            ZC_ASSERT_NONNULL(returnValueSpan),
                                            zc::mv(returnLiteral),
                                            zc::mv(deadBindings),
                                            zc::mv(scopes)};
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, callable.success, zc::mv(parameters), zc::none,
        zc::mv(visibilityValue), linkageValue, compactSpan(definition.source), bodySpanValue,
        returnSpanValue, valueSpanValue, zc::mv(orderingKey), shape.body, shape.returnStatement,
        shape.value, zc::mv(unsafeBlockSpan), SequentialLocalReturn{zc::mv(sequential)}});
    return CollectedHirFacts{};
  }
  if (shape.dynFieldAccessReturn) {
    // Three-statement dyn field-access shape:
    // `let zoo = Zoo { animal: Dog { .. } }; let a: dyn I = zoo.animal;
    //  return a.m();`
    // The aggregate carries a concrete-to-existential erasure on its
    // dyn-typed field; the field read copies the fat-pointer carrier into
    // the second local; the method call dispatches indirectly through the
    // vtable.
    const auto& block = tree.node(shape.body);
    const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                   block.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(statements) || statements.size != 3) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const ast::NodeId aggregateLetStmt = tree.list(statements)[0];
    const ast::NodeId fieldReadLetStmt = tree.list(statements)[1];
    auto aggregateDeclarator = localDeclarator(tree, aggregateLetStmt);
    auto fieldReadDeclarator = localDeclarator(tree, fieldReadLetStmt);
    if (aggregateDeclarator == zc::none || fieldReadDeclarator == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    ast::NodeId aggregateDecl;
    ZC_IF_SOME(v, aggregateDeclarator) { aggregateDecl = v; }
    ast::NodeId fieldReadDecl;
    ZC_IF_SOME(v, fieldReadDeclarator) { fieldReadDecl = v; }
    const ast::NodeId aggregatePattern(
        tree.node(aggregateDecl).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId aggregateInit(
        tree.node(aggregateDecl).payload.words[ast::kVariableDeclaratorInitWord]);
    const ast::NodeId fieldReadPattern(
        tree.node(fieldReadDecl).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId fieldReadInit(
        tree.node(fieldReadDecl).payload.words[ast::kVariableDeclaratorInitWord]);
    auto aggregateBinding =
        ownerLocalBindingForPattern(bound.definitions(), aggregatePattern, tree);
    auto fieldReadBinding =
        ownerLocalBindingForPattern(bound.definitions(), fieldReadPattern, tree);
    if (aggregateBinding == zc::none || fieldReadBinding == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    auto aggregateLetSpan = compactRange(tree.node(aggregateLetStmt).range);
    auto aggregateInitSpan = compactRange(tree.node(aggregateInit).range);
    auto fieldReadLetSpan = compactRange(tree.node(fieldReadLetStmt).range);
    auto fieldReadInitSpan = compactRange(tree.node(fieldReadInit).range);
    if (aggregateLetSpan == zc::none || aggregateInitSpan == zc::none ||
        fieldReadLetSpan == zc::none || fieldReadInitSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    auto aggregateTypeIndex = facts.nodeTypes().indexOf(aggregateInit);
    auto fieldReadTypeIndex = facts.nodeTypes().indexOf(fieldReadInit);
    if (aggregateTypeIndex == zc::none || fieldReadTypeIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t aggregateTypeSlot = 0;
    size_t fieldReadTypeSlot = 0;
    ZC_IF_SOME(index, aggregateTypeIndex) { aggregateTypeSlot = index; }
    ZC_IF_SOME(index, fieldReadTypeIndex) { fieldReadTypeSlot = index; }
    const auto aggregateType = facts.nodeTypes().entries()[aggregateTypeSlot].value;
    const auto fieldReadType = facts.nodeTypes().entries()[fieldReadTypeSlot].value;
    if (!typeExists(aggregateType, checkedTypes) || !typeExists(fieldReadType, checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    // Build the aggregate with per-field erasure.
    auto aggregateIndex = facts.aggregates().indexOf(aggregateInit);
    if (aggregateIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t aggregateSlot = 0;
    ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
    const auto& sourceAggregate = facts.aggregates().entries()[aggregateSlot].value;
    if (sourceAggregate.node != aggregateInit ||
        !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
        sourceAggregate.resultType != aggregateType ||
        !spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(aggregateInitSpan))) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Vector<HirNominalAggregateElement> elements;
    for (const auto& sourceElement : sourceAggregate.elements) {
      if (sourceElement.field == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto elementSpan = compactRange(tree.node(sourceElement.sourceNode).range);
      if (elementSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      zc::Maybe<HirErasureRecord> elementErasure;
      zc::Vector<HirConcreteAggregateElement> concreteElements;
      zc::Maybe<checker::checked::CanonicalConstValue> elementValue;
      if (sourceElement.sourceType != sourceElement.destinationType) {
        if (sourceElement.adjustment == zc::none ||
            !isSingleDynEraseAdjustment(ZC_ASSERT_NONNULL(sourceElement.adjustment))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& adj = ZC_ASSERT_NONNULL(sourceElement.adjustment);
        if (adj.site != checker::checked::CoercionSite::AggregateField ||
            adj.source != sourceElement.sourceType ||
            adj.destination != sourceElement.destinationType) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& eraseStep = adj.steps[0].variant().get<checker::checked::DynEraseStep>();
        auto innerIdx = facts.aggregates().indexOf(sourceElement.sourceNode);
        if (innerIdx == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t innerSlot = 0;
        ZC_IF_SOME(index, innerIdx) { innerSlot = index; }
        const auto& inner = facts.aggregates().entries()[innerSlot].value;
        if (!inner.kind.variant().is<checker::checked::NominalAggregate>()) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& innerNominal = inner.kind.variant().get<checker::checked::NominalAggregate>();
        elementErasure = HirErasureRecord{adj.source, adj.destination, eraseStep.impl,
                                          eraseStep.interface.interface, innerNominal.definition};
        for (const auto& ie : inner.elements) {
          auto litIdx = facts.literals().indexOf(ie.sourceNode);
          if (litIdx == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t litSlot = 0;
          ZC_IF_SOME(index, litIdx) { litSlot = index; }
          const auto& lit = facts.literals().entries()[litSlot].value;
          ZC_IF_SOME(f, ie.field) {
            concreteElements.add(HirConcreteAggregateElement{f, lit.type, lit.literal.clone()});
          }
        }
        elementValue = checker::checked::CanonicalConstValue::null();
      } else {
        if (sourceElement.adjustment != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto elementLiteral = facts.literals().indexOf(sourceElement.sourceNode);
        if (elementLiteral == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        if (literalFact.type != sourceElement.destinationType ||
            !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        elementValue = literalFact.literal.clone();
      }
      ZC_IF_SOME(field, sourceElement.field) {
        elements.add(HirNominalAggregateElement{
            field, sourceElement.destinationType, zc::mv(ZC_ASSERT_NONNULL(elementValue)),
            ZC_ASSERT_NONNULL(elementSpan), zc::mv(elementErasure), zc::mv(concreteElements)});
      }
    }
    HirNominalAggregateExpression aggregateExpr{
        HirNodeId(),
        sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
        aggregateType,
        zc::mv(elements),
        HirValueCategory::Value,
        ZC_ASSERT_NONNULL(aggregateInitSpan)};
    // Build the field projection (zoo.animal).
    auto memberIndex = facts.members().indexOf(fieldReadInit);
    auto placeIndex = facts.places().indexOf(fieldReadInit);
    if (memberIndex == zc::none || placeIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t memberSlot = 0;
    size_t placeSlot = 0;
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
    const auto& projMember = facts.members().entries()[memberSlot].value;
    const auto& projPlace = facts.places().entries()[placeSlot].value;
    const auto& projRoot = projPlace.root.variant();
    if (projMember.node != fieldReadInit || projMember.receiverType != aggregateType ||
        projMember.memberType != fieldReadType || projMember.adjustment != zc::none ||
        !projRoot.is<checker::checked::OwnerLocalPlaceRoot>() ||
        projRoot.get<checker::checked::OwnerLocalPlaceRoot>().binding !=
            ZC_ASSERT_NONNULL(aggregateBinding) ||
        projPlace.projections.size() != 1 ||
        !projPlace.projections[0].variant().is<checker::checked::FieldProjection>() ||
        projPlace.projections[0].variant().get<checker::checked::FieldProjection>().field !=
            projMember.member ||
        projPlace.type != fieldReadType || !projPlace.movable) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    HirLocalFieldProjectionExpression fieldProjection{HirNodeId(),
                                                      HirLocalId(),
                                                      projMember.member,
                                                      projMember.receiverType,
                                                      projMember.memberType,
                                                      HirValueCategory::Place,
                                                      ZC_ASSERT_NONNULL(fieldReadInitSpan)};
    // Build the receiver call (a.speak()).
    const ast::NodeId callNode = shape.value;
    const auto& sourceCall = tree.node(callNode);
    auto callSpan = compactRange(sourceCall.range);
    const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList typeArguments{
        sourceCall.payload.words[ast::kCallExpressionTypeArgsFirstWord],
        sourceCall.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList arguments{sourceCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                  sourceCall.payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(calleeNode) ||
        tree.node(calleeNode).kind != ast::SyntaxKind::MemberExpression ||
        static_cast<ast::MemberAccessKind>(
            tree.node(calleeNode).payload.words[ast::kMemberExpressionAccessWord]) !=
            ast::MemberAccessKind::Dot ||
        !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments) ||
        !arguments.empty() || callSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const ast::NodeId receiverNode(
        tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
    auto receiverTypeIndex = facts.nodeTypes().indexOf(receiverNode);
    auto calleeMemberIndex = facts.members().indexOf(calleeNode);
    auto calleeTypeIndex = facts.nodeTypes().indexOf(calleeNode);
    auto checkedCallIndex = facts.calls().indexOf(callNode);
    auto callKey = checkedNodeKey(tree, callNode);
    auto dispatchIndex =
        callKey == zc::none ? zc::none : findDispatchFact(ZC_ASSERT_NONNULL(callKey));
    if (!tree.contains(receiverNode) ||
        tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
        receiverTypeIndex == zc::none || calleeMemberIndex == zc::none ||
        calleeTypeIndex == zc::none || checkedCallIndex == zc::none || callKey == zc::none ||
        dispatchIndex == zc::none || callSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t receiverTypeSlot = 0;
    size_t calleeMemberSlot = 0;
    size_t calleeTypeSlot = 0;
    size_t checkedCallSlot = 0;
    size_t dispatchSlot = 0;
    ZC_IF_SOME(index, receiverTypeIndex) { receiverTypeSlot = index; }
    ZC_IF_SOME(index, calleeMemberIndex) { calleeMemberSlot = index; }
    ZC_IF_SOME(index, calleeTypeIndex) { calleeTypeSlot = index; }
    ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
    ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
    const auto& calleeMember = facts.members().entries()[calleeMemberSlot].value;
    const auto& invocation = facts.calls().entries()[checkedCallSlot].value.invocation;
    const auto& selected = invocation.selected.variant();
    const auto& dispatch = dispatchRows[dispatchSlot];
    const auto& target = dispatch.fact.target.variant();
    const auto& transform = dispatch.fact.resultTransform.variant();
    if (!selected.is<checker::checked::DynMethodCallable>() ||
        !target.is<checker::dispatch::DynMethodTarget>() ||
        !transform.is<checker::dispatch::IdentityResultTransform>() ||
        selected.get<checker::checked::DynMethodCallable>().method != calleeMember.member ||
        target.get<checker::dispatch::DynMethodTarget>().method != calleeMember.member ||
        calleeMember.node != calleeNode ||
        calleeMember.memberType != facts.nodeTypes().entries()[calleeTypeSlot].value ||
        calleeMember.adjustment != zc::none || invocation.calleeType != calleeMember.memberType ||
        invocation.successType != nodeType.value || invocation.resultType != nodeType.value ||
        invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
        invocation.receiverAdjustment == zc::none || invocation.arguments.size() != 0 ||
        invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
        invocation.raises != zc::none || dispatch.fact.receiver == zc::none ||
        dispatch.fact.arguments.size() != 0 || dispatch.fact.successType != nodeType.value ||
        dispatch.fact.resultType != nodeType.value || dispatch.fact.substitutions != zc::none ||
        dispatch.fact.witnesses != zc::none || dispatch.fact.raises != zc::none ||
        !spanMatches(facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                     ZC_ASSERT_NONNULL(callSpan)) ||
        !spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    ZC_IF_SOME(receiver, invocation.receiver) {
      ZC_IF_SOME(mode, invocation.receiverMode) {
        ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
          const bool sharedCall = mode == checker::checked::ReceiverMode::Shared;
          const auto expectedMutability =
              sharedCall ? type::semantic::Mutability::Const : type::semantic::Mutability::Mutable;
          const auto expectedMode = sharedCall ? checker::checked::ReceiverMode::Shared
                                               : checker::checked::ReceiverMode::Mutable;
          const auto expectedStep = sharedCall
                                        ? checker::checked::ReceiverAdjustmentStep::BorrowShared
                                        : checker::checked::ReceiverAdjustmentStep::BorrowMutable;
          if (mode != checker::checked::ReceiverMode::Shared &&
              mode != checker::checked::ReceiverMode::Mutable) {
            return rejectHirCapability<HirModuleCandidate>(
                definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
                sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
          }
          auto receiverParameter = checkedTypes.get(receiver.parameterType);
          if (!receiverParameter.is<type::SemanticTypeLookup>() ||
              !receiverParameter.get<type::SemanticTypeLookup>()
                   .data()
                   .is<type::semantic::ReferenceTypeData>() ||
              receiverParameter.get<type::SemanticTypeLookup>()
                      .data()
                      .get<type::semantic::ReferenceTypeData>()
                      .mutability != expectedMutability ||
              receiverParameter.get<type::SemanticTypeLookup>()
                      .data()
                      .get<type::semantic::ReferenceTypeData>()
                      .referent != receiver.sourceType) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          if (receiver.sourceNode != receiverNode ||
              receiver.sourceType != facts.nodeTypes().entries()[receiverTypeSlot].value ||
              receiver.adjustment != zc::none || mode != expectedMode ||
              adjustment.source != receiver.sourceType ||
              adjustment.destination != receiver.parameterType || adjustment.steps.size() != 1 ||
              adjustment.steps[0] != expectedStep) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          auto receiverSpan = compactRange(tree.node(receiverNode).range);
          if (receiverSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
          steps.add(expectedStep);
          HirLocalReferenceExpression receiverReference{HirNodeId(), HirLocalId(), fieldReadType,
                                                        HirValueCategory::Place,
                                                        ZC_ASSERT_NONNULL(receiverSpan)};
          HirReceiverCallExpression receiverCall{
              HirNodeId(),
              HirNodeId(),
              calleeMember.member,
              invocation.calleeType,
              receiver.sourceType,
              receiver.parameterType,
              mode,
              zc::mv(steps),
              invocation.resultType,
              zc::Vector<HirDirectCallArgument>{},
              ZC_ASSERT_NONNULL(callSpan),
              zc::Maybe<identity::DefId>(
                  selected.get<checker::checked::DynMethodCallable>().interface)};
          dynFieldAccessReturn = PendingDynFieldAccessReturn{
              HirLocalBinding{HirNodeId(), HirLocalId(), aggregateType, HirNodeId(),
                              ZC_ASSERT_NONNULL(aggregateLetSpan),
                              ZC_ASSERT_NONNULL(aggregateInitSpan)},
              zc::mv(aggregateExpr),
              HirLocalBinding{HirNodeId(), HirLocalId(), fieldReadType, HirNodeId(),
                              ZC_ASSERT_NONNULL(fieldReadLetSpan),
                              ZC_ASSERT_NONNULL(fieldReadInitSpan)},
              zc::mv(fieldProjection),
              zc::mv(receiverReference),
              zc::mv(receiverCall)};
        }
      }
    }
    if (dynFieldAccessReturn == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    pendingFunctions.add(PendingFunctionDeclaration{
        definition.definition, definition.node, callable.success, zc::mv(parameters),
        zc::mv(methodReceiver), zc::mv(visibilityValue), linkageValue,
        compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
        zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value,
        zc::mv(unsafeBlockSpan),
        DynFieldAccessReturn{zc::mv(ZC_ASSERT_NONNULL(dynFieldAccessReturn))}});
    return CollectedHirFacts{};
  }
  if (shape.returnsLocal) {  // A scalar-local method body is admitted only through a shared
                             // receiver.
    // A mutable receiver without an admitted receiver-field write is
    // well-formed source the current lowering does not emit; drain the
    // owning definition with the capability code rather than an invariant.
    if (methodReceiver != zc::none) {
      const auto& methodReceiverValue = ZC_ASSERT_NONNULL(methodReceiver);
      auto receiverTypeLookup = checkedTypes.get(methodReceiverValue.type);
      if (!receiverTypeLookup.is<type::SemanticTypeLookup>() ||
          !receiverTypeLookup.get<type::SemanticTypeLookup>()
               .data()
               .is<type::semantic::ReferenceTypeData>() ||
          receiverTypeLookup.get<type::SemanticTypeLookup>()
                  .data()
                  .get<type::semantic::ReferenceTypeData>()
                  .mutability != type::semantic::Mutability::Const) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
    }
    // Two-statement multi-field struct-literal local summed over two
    // fields: `let p: P = P { ..constants.. }; return p.x <op> p.y;`.
    // The aggregate initializer, the local binding, both field projections,
    // and the primitive binary are materialized. This branch is claimed
    // before the generic single-local path, which cannot represent a
    // binary return value.
    if (shape.returnsLocalFieldBinary) {
      auto localBinding =
          ownerLocalBindingForPattern(bound.definitions(), shape.localPattern, tree);
      auto patternSpan = compactRange(tree.node(shape.localPattern).range);
      ast::NodeId initializer;
      ZC_IF_SOME(value, shape.localInitializer) { initializer = value; }
      auto initializerTypeIndex = facts.nodeTypes().indexOf(initializer);
      auto aggregateIndex = facts.aggregates().indexOf(initializer);
      auto binaryCallIndex = facts.calls().indexOf(shape.value);
      auto initializerSpan = compactRange(tree.node(initializer).range);
      if (localBinding == zc::none || patternSpan == zc::none || initializerTypeIndex == zc::none ||
          aggregateIndex == zc::none || binaryCallIndex == zc::none ||
          initializerSpan == zc::none ||
          !ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
                             shape.localPattern, tree)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t initializerTypeSlot = 0;
      size_t aggregateSlot = 0;
      size_t binaryCallSlot = 0;
      ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
      ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
      ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
      const auto aggregateType = facts.nodeTypes().entries()[initializerTypeSlot].value;
      const auto& sourceAggregate = facts.aggregates().entries()[aggregateSlot].value;
      const auto& binaryCallFact = facts.calls().entries()[binaryCallSlot].value;
      const auto& binaryCall = binaryCallFact.invocation;
      const auto& binarySelected = binaryCall.selected.variant();
      const auto selectedOperation =
          binarySelected.is<checker::checked::PrimitiveCallable>()
              ? zc::Maybe<checker::PrimitiveOperation>(
                    binarySelected.get<checker::checked::PrimitiveCallable>().operation)
              : zc::Maybe<checker::PrimitiveOperation>(zc::none);
      if (sourceAggregate.node != initializer ||
          !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
          sourceAggregate.resultType != aggregateType ||
          !spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
          !typeExists(aggregateType, checkedTypes) || selectedOperation == zc::none ||
          (!isScalarArithmeticOperation(ZC_ASSERT_NONNULL(selectedOperation)) &&
           !isScalarComparisonOperation(ZC_ASSERT_NONNULL(selectedOperation))) ||
          binaryCallFact.node != shape.value || binaryCall.arguments.size() != 2 ||
          binaryCall.arguments[0].sourceNode != shape.localFieldBinaryLeft ||
          binaryCall.arguments[1].sourceNode != shape.localFieldBinaryRight ||
          binaryCall.arguments[0].sourceType != binaryCall.arguments[1].sourceType ||
          binaryCall.receiver != zc::none || binaryCall.receiverMode != zc::none ||
          binaryCall.receiverAdjustment != zc::none || binaryCall.resultType != nodeType.value ||
          binaryCall.substitutions != zc::none || binaryCall.witnesses != zc::none ||
          binaryCall.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const identity::SemanticTypeId operandType = binaryCall.arguments[0].sourceType;
      if ((isScalarArithmeticOperation(ZC_ASSERT_NONNULL(selectedOperation)) &&
           binaryCall.resultType != operandType) ||
          (isScalarComparisonOperation(ZC_ASSERT_NONNULL(selectedOperation)) &&
           !isBoolSemanticType(checkedTypes, binaryCall.resultType))) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // The struct-literal elements are constants of their field types.
      zc::Vector<HirNominalAggregateElement> elements;
      for (const auto& sourceElement : sourceAggregate.elements) {
        auto elementLiteral = facts.literals().indexOf(sourceElement.sourceNode);
        auto elementSpan = compactRange(tree.node(sourceElement.sourceNode).range);
        if (sourceElement.field == zc::none ||
            sourceElement.sourceType != sourceElement.destinationType ||
            sourceElement.adjustment != zc::none || elementLiteral == zc::none ||
            elementSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        if (literalFact.type != sourceElement.destinationType ||
            !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        ZC_IF_SOME(field, sourceElement.field) {
          elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                                  literalFact.literal.clone(),
                                                  ZC_ASSERT_NONNULL(elementSpan)});
        }
      }
      // Resolve one field operand: its member fact and its place fact must
      // both read the named field of the single aggregate local.
      auto resolveField = [&](ast::NodeId fieldNode,
                              zc::Maybe<HirLocalFieldProjectionExpression>& projection) -> bool {
        auto memberIndex = facts.members().indexOf(fieldNode);
        auto placeIndex = facts.places().indexOf(fieldNode);
        auto fieldSpan = compactRange(tree.node(fieldNode).range);
        if (memberIndex == zc::none || placeIndex == zc::none || fieldSpan == zc::none) {
          return false;
        }
        size_t memberSlot = 0;
        size_t placeSlot = 0;
        ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
        ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
        const auto& member = facts.members().entries()[memberSlot].value;
        const auto& place = facts.places().entries()[placeSlot].value;
        const auto& root = place.root.variant();
        if (member.node != fieldNode || member.receiverType != aggregateType ||
            member.memberType != operandType || member.adjustment != zc::none ||
            !root.is<checker::checked::OwnerLocalPlaceRoot>() ||
            root.get<checker::checked::OwnerLocalPlaceRoot>().binding !=
                ZC_ASSERT_NONNULL(localBinding) ||
            place.projections.size() != 1 ||
            !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
            place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
                member.member ||
            place.type != operandType || !place.movable) {
          return false;
        }
        projection = HirLocalFieldProjectionExpression{HirNodeId(),
                                                       hirLocalId(1),
                                                       member.member,
                                                       aggregateType,
                                                       operandType,
                                                       HirValueCategory::Place,
                                                       ZC_ASSERT_NONNULL(fieldSpan)};
        return true;
      };
      zc::Maybe<HirLocalFieldProjectionExpression> leftProjection;
      zc::Maybe<HirLocalFieldProjectionExpression> rightProjection;
      if (!resolveField(shape.localFieldBinaryLeft, leftProjection) ||
          !resolveField(shape.localFieldBinaryRight, rightProjection)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto binarySpan = compactRange(tree.node(shape.value).range);
      if (binarySpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      pendingFunctions.add(PendingFunctionDeclaration{
          definition.definition, definition.node, callable.success, zc::mv(parameters),
          zc::mv(methodReceiver), zc::mv(visibilityValue), linkageValue,
          compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
          zc::mv(orderingKey), shape.body, shape.returnStatement, shape.value,
          zc::mv(unsafeBlockSpan),
          LocalFieldBinaryReturn{
              HirNominalAggregateExpression{HirNodeId(),
                                            sourceAggregate.kind.variant()
                                                .get<checker::checked::NominalAggregate>()
                                                .definition,
                                            aggregateType, zc::mv(elements),
                                            HirValueCategory::Value,
                                            ZC_ASSERT_NONNULL(initializerSpan)},
              HirLocalBinding{HirNodeId(), HirLocalId(), aggregateType, HirNodeId(),
                              ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan)},
              zc::mv(ZC_ASSERT_NONNULL(leftProjection)), zc::mv(ZC_ASSERT_NONNULL(rightProjection)),
              operandType, nodeType.value, ZC_ASSERT_NONNULL(selectedOperation),
              ZC_ASSERT_NONNULL(binarySpan), shape.localFieldBinaryLeft,
              shape.localFieldBinaryRight, shape.value}});
      return CollectedHirFacts{};
    }
    auto localBinding = resolvedOwnerLocal(bound.bindings(), shape.localReference);
    auto patternSpan = compactRange(tree.node(shape.localPattern).range);
    if (localBinding == zc::none || patternSpan == zc::none ||
        !ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(localBinding), shape.localPattern,
                           tree)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    identity::SemanticTypeId localType = nodeType.value;
    if (shape.returnsLocalBorrow) {
      auto borrowTypeLookup = checkedTypes.get(nodeType.value);
      if (!borrowTypeLookup.is<type::SemanticTypeLookup>() ||
          !borrowTypeLookup.get<type::SemanticTypeLookup>()
               .data()
               .is<type::semantic::ReferenceTypeData>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      localType = borrowTypeLookup.get<type::SemanticTypeLookup>()
                      .data()
                      .get<type::semantic::ReferenceTypeData>()
                      .referent;
    }
    if (shape.returnsLocalField) {
      // A field projection on a call-initialized local
      // (`let q: P = make(); return q.x;`) is legal source no shape lowers:
      // the projection needs a place root, and the only roots this slice
      // builds are places already materialized by an aggregate or a
      // parameter. Drain it as the function-body capability code rather
      // than assembling a call record whose result type is the field type.
      if (shape.localInitializer != zc::none &&
          tree.node(ZC_ASSERT_NONNULL(shape.localInitializer)).kind ==
              ast::SyntaxKind::CallExpression) {
        auto initializerSpan =
            compactRange(tree.node(ZC_ASSERT_NONNULL(shape.localInitializer)).range);
        ir::CompactSpan failureSpan = initializerSpan != zc::none
                                          ? ZC_ASSERT_NONNULL(initializerSpan)
                                          : compactSpan(definition.source);
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(zc::mv(failureSpan)));
      }
      auto memberIndex = facts.members().indexOf(shape.value);
      if (memberIndex == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t memberSlot = 0;
      ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
      const auto& member = facts.members().entries()[memberSlot].value;
      if (member.node != shape.value || member.memberType != nodeType.value ||
          member.adjustment != zc::none || !typeExists(member.receiverType, checkedTypes)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      localType = member.receiverType;
    }
    zc::Maybe<HirNodeId> noInitializer;
    zc::Maybe<ir::CompactSpan> noInitializerSpan;
    local = HirLocalBinding{HirNodeId(),
                            HirLocalId(),
                            localType,
                            zc::mv(noInitializer),
                            ZC_ASSERT_NONNULL(patternSpan),
                            zc::mv(noInitializerSpan)};
    if (!shape.returnsLocalField && !shape.returnsLocalReborrow && !shape.returnsLocalBorrow &&
        !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
        !shape.returnsDirectExistentialCall && !shape.returnsStaticLength &&
        !shape.returnsPrimitiveUnary && !shape.returnsPrimitiveBinary) {
      localReference = HirLocalReferenceExpression{HirNodeId(), HirLocalId(), nodeType.value,
                                                   HirValueCategory::Place, valueSpanValue};
    }
    ZC_IF_SOME(initializer, shape.localInitializer) {
      auto initializerTypeIndex = facts.nodeTypes().indexOf(initializer);
      auto initializerSpan = compactRange(tree.node(initializer).range);
      if (initializerTypeIndex == zc::none || initializerSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t initializerTypeSlot = 0;
      ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
      const auto& initializerType = facts.nodeTypes().entries()[initializerTypeSlot].value;
      if ((!shape.returnsLocalField && !shape.returnsReceiverCall &&
           !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
           !shape.returnsDirectExistentialCall && !shape.returnsLocalBorrow &&
           !shape.returnsStaticLength && !shape.returnsPrimitiveUnary &&
           !shape.returnsPrimitiveBinary && initializerType != nodeType.value) ||
          (!shape.returnsLocalField && !shape.returnsReceiverCall &&
           !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
           !shape.returnsDirectExistentialCall && !shape.returnsLocalBorrow &&
           !shape.returnsStaticLength && !shape.returnsPrimitiveUnary &&
           !shape.returnsPrimitiveBinary && initializerType != callable.success) ||
          (shape.returnsLocalBorrow && initializerType != localType)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      zc::Maybe<HirNodeId> initializerNode;
      initializerNode = HirNodeId();
      zc::Maybe<ir::CompactSpan> initializerSource;
      ZC_IF_SOME(value, initializerSpan) { initializerSource = value; }
      // A call-argument-erase initializer carries a single DynErase
      // coercion: the binding stores the existential (destination) type
      // while the aggregate expression keeps the concrete (source) type.
      identity::SemanticTypeId bindingType = initializerType;
      zc::Maybe<HirErasureRecord> erasure;
      for (const auto& erased : callArgumentEraseInitializers) {
        if (erased != initializer) continue;
        auto coercionIndex = facts.coercions().indexOf(initializer);
        if (coercionIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        const auto& coercion = facts.coercions().entries()[ZC_ASSERT_NONNULL(coercionIndex)].value;
        if (!isSingleDynEraseAdjustment(coercion) || coercion.source != initializerType) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& eraseStep = coercion.steps[0].variant().get<checker::checked::DynEraseStep>();
        bindingType = coercion.destination;
        erasure = HirErasureRecord{coercion.source, coercion.destination, eraseStep.impl,
                                   eraseStep.interface.interface};
        break;
      }
      local = HirLocalBinding{HirNodeId(),
                              HirLocalId(),
                              bindingType,
                              zc::mv(initializerNode),
                              ZC_ASSERT_NONNULL(patternSpan),
                              zc::mv(initializerSource),
                              zc::mv(erasure)};
      if (!shape.returnsLocalField && !shape.returnsLocalReborrow && !shape.returnsLocalBorrow &&
          !shape.returnsDirectAggregateCall && !shape.returnsDirectScalarLocalCall &&
          !shape.returnsDirectExistentialCall && !shape.returnsStaticLength &&
          !shape.returnsPrimitiveUnary && !shape.returnsPrimitiveBinary) {
        ir::CompactSpan referenceSpan = valueSpanValue;
        if (shape.returnsReceiverCall) {
          const auto& sourceCall = tree.node(shape.value);
          const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
          const ast::NodeId receiverNode(
              tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
          auto receiverSpan = compactRange(tree.node(receiverNode).range);
          if (receiverSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          referenceSpan = ZC_ASSERT_NONNULL(receiverSpan);
        }
        localReference =
            HirLocalReferenceExpression{HirNodeId(), HirLocalId(), initializerType,
                                        HirValueCategory::Place, zc::mv(referenceSpan)};
      }
      if (isScalarLiteral(tree.node(initializer).kind)) {
        auto literalIndex = facts.literals().indexOf(initializer);
        if (literalIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& sourceLiteral = facts.literals().entries()[literalSlot].value;
        if (sourceLiteral.type != initializerType ||
            !spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        literal = sourceLiteral.literal.clone();
      } else if (tree.node(initializer).kind == ast::SyntaxKind::MemberExpression &&
                 static_cast<ast::MemberAccessKind>(
                     tree.node(initializer).payload.words[ast::kMemberExpressionAccessWord]) ==
                     ast::MemberAccessKind::Qualified) {
        // A qualified enum variant access (`Color::Red`) produces a scalar
        // literal fact (the discriminant) in the body checker, so the
        // receiver-call path lowers it exactly like a scalar literal.
        auto literalIndex = facts.literals().indexOf(initializer);
        if (literalIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& sourceLiteral = facts.literals().entries()[literalSlot].value;
        if (sourceLiteral.type != initializerType ||
            !spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        literal = sourceLiteral.literal.clone();
      } else if (tree.node(initializer).kind == ast::SyntaxKind::ArrayLiteral) {
        // Array literal initializer: the body checker produces an
        // ArrayAggregate fact. Validate the fact and the element literals;
        // the aggregate itself is not lowered to a HIR expression because
        // the return value is a folded constant index read.
        auto aggregateIndex = facts.aggregates().indexOf(initializer);
        if (aggregateIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t aggregateSlot = 0;
        ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
        const auto& sourceAggregate = facts.aggregates().entries()[aggregateSlot].value;
        if (sourceAggregate.node != initializer ||
            !sourceAggregate.kind.variant().is<checker::checked::ArrayAggregate>() ||
            sourceAggregate.resultType != initializerType ||
            !spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        for (const auto& sourceElement : sourceAggregate.elements) {
          if (sourceElement.field != zc::none ||
              sourceElement.sourceType != sourceElement.destinationType ||
              sourceElement.adjustment != zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          auto elementLiteral = facts.literals().indexOf(sourceElement.sourceNode);
          if (elementLiteral == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          if (literalFact.type != sourceElement.destinationType) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
        }
      } else if (tree.node(initializer).kind == ast::SyntaxKind::StructLiteralExpr ||
                 isEnumConstructionCall(tree, initializer)) {
        auto aggregateIndex = facts.aggregates().indexOf(initializer);
        if (aggregateIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t aggregateSlot = 0;
        ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
        const auto& sourceAggregate = facts.aggregates().entries()[aggregateSlot].value;
        if (sourceAggregate.node != initializer ||
            !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
            sourceAggregate.resultType != initializerType ||
            !spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        // The pure aggregate field-return and by-value aggregate-call
        // native slices admit i32 and i64 stored fields; every other
        // element type keeps the owning definition on the per-definition
        // capability drain (ZOM4099). The whole-aggregate return and the
        // field-overwrite arms accept a mixed-type aggregate through their
        // own construction and are not restricted here.
        if ((shape.returnsLocalField && shape.localWrites.size == 0) ||
            shape.returnsDirectAggregateCall) {
          for (const auto& sourceElement : sourceAggregate.elements) {
            if (!isI32SemanticType(checkedTypes, sourceElement.destinationType) &&
                !isI64SemanticType(checkedTypes, sourceElement.destinationType)) {
              return rejectHirCapability<HirModuleCandidate>(
                  definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
                  sourceFiles.expand(ZC_ASSERT_NONNULL(initializerSpan)));
            }
          }
        }
        zc::Vector<HirNominalAggregateElement> elements;
        for (const auto& sourceElement : sourceAggregate.elements) {
          if (sourceElement.field == zc::none ||
              sourceElement.sourceType != sourceElement.destinationType ||
              sourceElement.adjustment != zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          auto elementLiteral = facts.literals().indexOf(sourceElement.sourceNode);
          auto elementSpan = compactRange(tree.node(sourceElement.sourceNode).range);
          if (elementLiteral == zc::none || elementSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          if (literalFact.type != sourceElement.destinationType ||
              !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          ZC_IF_SOME(field, sourceElement.field) {
            elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                                    literalFact.literal.clone(),
                                                    ZC_ASSERT_NONNULL(elementSpan)});
          }
        }
        aggregate = HirNominalAggregateExpression{
            HirNodeId(),
            sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
            initializerType,
            zc::mv(elements),
            HirValueCategory::Value,
            ZC_ASSERT_NONNULL(initializerSpan)};
        aggregateIsEnumConstruction = isEnumConstructionCall(tree, initializer);
      } else if (shape.returnsDirectExistentialCall &&
                 tree.node(initializer).kind == ast::SyntaxKind::CallExpression) {
        // The existential-call initializer is a direct call returning the
        // existential type. The call already produces the fat-pointer
        // carrier, so no erasure coercion is needed.
        const auto& initCallNode = tree.node(initializer);
        const ast::NodeId initCalleeNode(
            initCallNode.payload.words[ast::kCallExpressionCalleeWord]);
        const ast::NodeList initTypeArguments{
            initCallNode.payload.words[ast::kCallExpressionTypeArgsFirstWord],
            initCallNode.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
        const ast::NodeList initArguments{
            initCallNode.payload.words[ast::kCallExpressionArgsFirstWord],
            initCallNode.payload.words[ast::kCallExpressionArgsSizeWord]};
        if (!tree.contains(initCalleeNode) ||
            tree.node(initCalleeNode).kind != ast::SyntaxKind::IdentExpr ||
            !tree.contains(initTypeArguments) || !initTypeArguments.empty() ||
            !tree.contains(initArguments) || tree.list(initArguments).size() != 0) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto initCallIndex = facts.calls().indexOf(initializer);
        auto initCalleeTypeIndex = facts.nodeTypes().indexOf(initCalleeNode);
        auto initCallKey = checkedNodeKey(tree, initializer);
        if (initCallIndex == zc::none || initCalleeTypeIndex == zc::none ||
            initCallKey == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto initDispatchIndex = findDispatchFact(ZC_ASSERT_NONNULL(initCallKey));
        auto initCallee = resolvedDefinition(bound.bindings(), initCalleeNode);
        if (initDispatchIndex == zc::none || initCallee == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t initCallSlot = 0;
        size_t initCalleeTypeSlot = 0;
        size_t initDispatchSlot = 0;
        ZC_IF_SOME(index, initCallIndex) { initCallSlot = index; }
        ZC_IF_SOME(index, initCalleeTypeIndex) { initCalleeTypeSlot = index; }
        ZC_IF_SOME(index, initDispatchIndex) { initDispatchSlot = index; }
        const auto& initCheckedCall = facts.calls().entries()[initCallSlot].value;
        const auto& initInvocation = initCheckedCall.invocation;
        const auto& initSelected = initInvocation.selected.variant();
        const auto& initDispatch = dispatchRows[initDispatchSlot];
        const auto& initTarget = initDispatch.fact.target.variant();
        const auto& initTransform = initDispatch.fact.resultTransform.variant();
        if (!initSelected.is<checker::checked::DirectCallable>() ||
            initSelected.get<checker::checked::DirectCallable>().callee !=
                ZC_ASSERT_NONNULL(initCallee) ||
            initInvocation.calleeType != facts.nodeTypes().entries()[initCalleeTypeSlot].value ||
            initInvocation.resultType != initializerType || initInvocation.receiver != zc::none ||
            initInvocation.receiverMode != zc::none ||
            initInvocation.receiverAdjustment != zc::none || initInvocation.arguments.size() != 0 ||
            initInvocation.substitutions != zc::none || initInvocation.witnesses != zc::none ||
            initInvocation.raises != zc::none ||
            !spanMatches(initCheckedCall.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
            !initTarget.is<checker::dispatch::DirectTarget>() ||
            initTarget.get<checker::dispatch::DirectTarget>().callee !=
                ZC_ASSERT_NONNULL(initCallee) ||
            !initTransform.is<checker::dispatch::IdentityResultTransform>() ||
            initDispatch.fact.receiver != zc::none || initDispatch.fact.arguments.size() != 0 ||
            initDispatch.fact.substitutions != zc::none ||
            initDispatch.fact.witnesses != zc::none || initDispatch.fact.raises != zc::none ||
            !spanMatches(initDispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
            !isExistentialSemanticType(checkedTypes, initializerType)) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        zc::Vector<HirDirectCallArgument> noArgs;
        initializerCall = HirDirectCallExpression{HirNodeId(),
                                                  ZC_ASSERT_NONNULL(initCallee),
                                                  initInvocation.calleeType,
                                                  initializerType,
                                                  zc::mv(noArgs),
                                                  zc::none,
                                                  zc::none,
                                                  ZC_ASSERT_NONNULL(initializerSpan)};
      } else if (tree.node(initializer).kind == ast::SyntaxKind::IdentExpr) {
        auto parameter = resolvedCallableParameter(bound.bindings(), initializer);
        if (parameter == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        ZC_IF_SOME(handle, parameter) {
          auto authority = registries.callableParameter(handle);
          if (authority == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          ZC_IF_SOME(entry, authority) {
            bool matches = false;
            for (const auto& candidate : parameters) {
              if (candidate.key == entry.key() && candidate.type == initializerType) {
                matches = true;
              }
            }
            if (!matches) {
              return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                   ir::IrFailureKind::InvalidFact, module,
                                                   registries, ordinal + 2);
            }
            parameterReference = HirParameterReferenceExpression{
                HirNodeId(), entry.key().clone(), initializerType, HirValueCategory::Place,
                ZC_ASSERT_NONNULL(initializerSpan)};
          }
        }
      }
    }
    if (shape.returnsLocalField) {
      auto memberIndex = facts.members().indexOf(shape.value);
      auto placeIndex = facts.places().indexOf(shape.value);
      if (memberIndex == zc::none || placeIndex == zc::none || local == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t memberSlot = 0;
      size_t placeSlot = 0;
      ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
      ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
      const auto& member = facts.members().entries()[memberSlot].value;
      const auto& place = facts.places().entries()[placeSlot].value;
      const auto& root = place.root.variant();
      if (member.node != shape.value || member.receiverType != ZC_ASSERT_NONNULL(local).type ||
          member.memberType != nodeType.value || member.adjustment != zc::none ||
          !root.is<checker::checked::OwnerLocalPlaceRoot>() ||
          root.get<checker::checked::OwnerLocalPlaceRoot>().binding !=
              ZC_ASSERT_NONNULL(localBinding) ||
          place.projections.size() != 1 ||
          !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
          place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
              member.member ||
          place.type != nodeType.value || !place.movable) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      localFieldProjection = HirLocalFieldProjectionExpression{
          HirNodeId(),         HirLocalId(),      member.member,
          member.receiverType, member.memberType, HirValueCategory::Place,
          valueSpanValue};
    }
    for (size_t writeIndex = 0; writeIndex < shape.localWrites.size; ++writeIndex) {
      auto writeStatement = statementItem(tree, tree.list(shape.localWrites)[writeIndex]);
      if (writeStatement == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      ast::NodeId writeStatementNode;
      ZC_IF_SOME(value, writeStatement) { writeStatementNode = value; }
      const ast::NodeId write(
          tree.node(writeStatementNode).payload.words[ast::kExpressionStatementExpressionWord]);
      // A postfix increment/decrement (`x++` / `x--`) desugars to a binary
      // write (`x = x + 1` / `x = x - 1`). The PostfixExpression node
      // carries the call fact; the binary and its literal operand are
      // synthetic, so the write contributes two node-type facts (the
      // postfix node and its operand) instead of five and no literal fact.
      if (tree.node(write).kind == ast::SyntaxKind::PostfixExpression) {
        const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
            tree.node(write).payload.words[ast::kPostfixExpressionOpWord]);
        if (postfixOp != ast::PostfixOperatorKind::Increment &&
            postfixOp != ast::PostfixOperatorKind::Decrement) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const ast::NodeId postfixTarget(
            tree.node(write).payload.words[ast::kPostfixExpressionOperandWord]);
        auto postfixTypeIndex = facts.nodeTypes().indexOf(write);
        auto postfixTargetTypeIndex = facts.nodeTypes().indexOf(postfixTarget);
        auto postfixCallIndex = facts.calls().indexOf(write);
        auto postfixSpan = compactRange(tree.node(write).range);
        auto postfixTargetBinding = resolvedOwnerLocal(bound.bindings(), postfixTarget);
        auto postfixReturnBinding = resolvedOwnerLocal(bound.bindings(), shape.localReference);
        if (postfixTypeIndex == zc::none || postfixTargetTypeIndex == zc::none ||
            postfixCallIndex == zc::none || postfixSpan == zc::none ||
            postfixTargetBinding == zc::none || postfixReturnBinding == zc::none ||
            postfixTargetBinding != postfixReturnBinding) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t postfixTypeSlot = 0;
        size_t postfixTargetSlot = 0;
        ZC_IF_SOME(index, postfixTypeIndex) { postfixTypeSlot = index; }
        ZC_IF_SOME(index, postfixTargetTypeIndex) { postfixTargetSlot = index; }
        const auto& postfixType = facts.nodeTypes().entries()[postfixTypeSlot].value;
        const auto& postfixTargetType = facts.nodeTypes().entries()[postfixTargetSlot].value;
        if (local == zc::none || postfixType != postfixTargetType) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        size_t postfixCallSlot = 0;
        ZC_IF_SOME(index, postfixCallIndex) { postfixCallSlot = index; }
        const auto& postfixCallFact = facts.calls().entries()[postfixCallSlot].value;
        const auto& postfixCall = postfixCallFact.invocation;
        const auto& postfixSelected = postfixCall.selected.variant();
        if (!postfixSelected.is<checker::checked::PrimitiveCallable>() ||
            postfixCallFact.node != write || postfixCall.calleeType != postfixTargetType ||
            postfixCall.receiver != zc::none || postfixCall.receiverMode != zc::none ||
            postfixCall.receiverAdjustment != zc::none || postfixCall.arguments.size() != 1 ||
            postfixCall.arguments[0].sourceNode != postfixTarget ||
            postfixCall.arguments[0].sourceType != postfixTargetType ||
            postfixCall.successType != postfixTargetType ||
            postfixCall.resultType != postfixTargetType || postfixCall.substitutions != zc::none ||
            postfixCall.witnesses != zc::none || postfixCall.raises != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto postfixOperation =
            postfixSelected.get<checker::checked::PrimitiveCallable>().operation;
        if (postfixOperation != checker::PrimitiveOperation::PostIncrement &&
            postfixOperation != checker::PrimitiveOperation::PostDecrement) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto binaryOperation = postfixOperation == checker::PrimitiveOperation::PostIncrement
                                         ? checker::PrimitiveOperation::Add
                                         : checker::PrimitiveOperation::Sub;
        // The synthetic literal 1 of the operand's integer type. It has no
        // AST node and therefore no checked literal fact.
        auto unitMagnitude = zc::heapArray<uint8_t>(1);
        unitMagnitude[0] = 1;
        auto syntheticOne =
            checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
        auto postfixTargetSpan = compactRange(tree.node(postfixTarget).range);
        if (postfixTargetSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto leftReference = HirLocalReferenceExpression{HirNodeId(), hirLocalId(1),
                                                         postfixTargetType, HirValueCategory::Place,
                                                         ZC_ASSERT_NONNULL(postfixTargetSpan)};
        auto leftArm = PendingConditionalArm{zc::none,
                                             zc::none,
                                             zc::mv(leftReference),
                                             postfixTargetType,
                                             ZC_ASSERT_NONNULL(postfixTargetSpan),
                                             zc::none,
                                             postfixTarget};
        auto rightArm = PendingConditionalArm{zc::mv(syntheticOne), zc::none, zc::none,
                                              postfixTargetType, ZC_ASSERT_NONNULL(postfixSpan)};
        PendingLocalWriteValue postfixWriteValue;
        postfixWriteValue.binary = PendingLocalWriteBinary{zc::mv(leftArm),
                                                           zc::mv(rightArm),
                                                           postfixTargetType,
                                                           postfixTargetType,
                                                           binaryOperation,
                                                           ZC_ASSERT_NONNULL(postfixSpan),
                                                           false,
                                                           false,
                                                           write};
        ZC_ASSERT_NONNULL(postfixWriteValue.binary).isIncrementDesugar = true;
        localWrites.add(
            HirLocalWriteStatement{HirNodeId(), HirLocalId(), zc::none, postfixTargetType,
                                   HirNodeId(), HirLocalWriteKind::Overwrite,
                                   ZC_ASSERT_NONNULL(postfixSpan), ZC_ASSERT_NONNULL(postfixSpan)});
        localWriteValues.add(zc::mv(postfixWriteValue));
        continue;
      }
      // A prefix increment/decrement (`++x` / `--x`) desugars to a binary
      // write (`x = x + 1` / `x = x - 1`), the same as the postfix form.
      // The UnaryExpression node carries the call fact; the binary and its
      // literal operand are synthetic, so the write contributes two
      // node-type facts (the unary node and its operand) instead of five
      // and no literal fact.
      if (tree.node(write).kind == ast::SyntaxKind::UnaryExpression) {
        const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
            tree.node(write).payload.words[ast::kUnaryExpressionOpWord]);
        if (unaryOp != ast::UnaryOperatorKind::PreIncrement &&
            unaryOp != ast::UnaryOperatorKind::PreDecrement) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const ast::NodeId unaryTarget(
            tree.node(write).payload.words[ast::kUnaryExpressionOperandWord]);
        auto unaryTypeIndex = facts.nodeTypes().indexOf(write);
        auto unaryTargetTypeIndex = facts.nodeTypes().indexOf(unaryTarget);
        auto unaryCallIndex = facts.calls().indexOf(write);
        auto unarySpan = compactRange(tree.node(write).range);
        auto unaryTargetBinding = resolvedOwnerLocal(bound.bindings(), unaryTarget);
        auto unaryReturnBinding = resolvedOwnerLocal(bound.bindings(), shape.localReference);
        if (unaryTypeIndex == zc::none || unaryTargetTypeIndex == zc::none ||
            unaryCallIndex == zc::none || unarySpan == zc::none || unaryTargetBinding == zc::none ||
            unaryReturnBinding == zc::none || unaryTargetBinding != unaryReturnBinding) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t unaryTypeSlot = 0;
        size_t unaryTargetSlot = 0;
        ZC_IF_SOME(index, unaryTypeIndex) { unaryTypeSlot = index; }
        ZC_IF_SOME(index, unaryTargetTypeIndex) { unaryTargetSlot = index; }
        const auto& unaryType = facts.nodeTypes().entries()[unaryTypeSlot].value;
        const auto& unaryTargetType = facts.nodeTypes().entries()[unaryTargetSlot].value;
        if (local == zc::none || unaryType != unaryTargetType) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        size_t unaryCallSlot = 0;
        ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
        const auto& unaryCallFact = facts.calls().entries()[unaryCallSlot].value;
        const auto& unaryCall = unaryCallFact.invocation;
        const auto& unarySelected = unaryCall.selected.variant();
        if (!unarySelected.is<checker::checked::PrimitiveCallable>() ||
            unaryCallFact.node != write || unaryCall.calleeType != unaryTargetType ||
            unaryCall.receiver != zc::none || unaryCall.receiverMode != zc::none ||
            unaryCall.receiverAdjustment != zc::none || unaryCall.arguments.size() != 1 ||
            unaryCall.arguments[0].sourceNode != unaryTarget ||
            unaryCall.arguments[0].sourceType != unaryTargetType ||
            unaryCall.successType != unaryTargetType || unaryCall.resultType != unaryTargetType ||
            unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
            unaryCall.raises != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto unaryOperation =
            unarySelected.get<checker::checked::PrimitiveCallable>().operation;
        if (unaryOperation != checker::PrimitiveOperation::PreIncrement &&
            unaryOperation != checker::PrimitiveOperation::PreDecrement) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto binaryOperation = unaryOperation == checker::PrimitiveOperation::PreIncrement
                                         ? checker::PrimitiveOperation::Add
                                         : checker::PrimitiveOperation::Sub;
        // The synthetic literal 1 of the operand's integer type. It has no
        // AST node and therefore no checked literal fact.
        auto unitMagnitude = zc::heapArray<uint8_t>(1);
        unitMagnitude[0] = 1;
        auto syntheticOne =
            checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
        auto unaryTargetSpan = compactRange(tree.node(unaryTarget).range);
        if (unaryTargetSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto leftReference = HirLocalReferenceExpression{HirNodeId(), hirLocalId(1),
                                                         unaryTargetType, HirValueCategory::Place,
                                                         ZC_ASSERT_NONNULL(unaryTargetSpan)};
        auto leftArm = PendingConditionalArm{zc::none,
                                             zc::none,
                                             zc::mv(leftReference),
                                             unaryTargetType,
                                             ZC_ASSERT_NONNULL(unaryTargetSpan),
                                             zc::none,
                                             unaryTarget};
        auto rightArm = PendingConditionalArm{zc::mv(syntheticOne), zc::none, zc::none,
                                              unaryTargetType, ZC_ASSERT_NONNULL(unarySpan)};
        PendingLocalWriteValue unaryWriteValue;
        unaryWriteValue.binary = PendingLocalWriteBinary{zc::mv(leftArm),
                                                         zc::mv(rightArm),
                                                         unaryTargetType,
                                                         unaryTargetType,
                                                         binaryOperation,
                                                         ZC_ASSERT_NONNULL(unarySpan),
                                                         false,
                                                         false,
                                                         write};
        ZC_ASSERT_NONNULL(unaryWriteValue.binary).isIncrementDesugar = true;
        localWrites.add(HirLocalWriteStatement{HirNodeId(), HirLocalId(), zc::none, unaryTargetType,
                                               HirNodeId(), HirLocalWriteKind::Overwrite,
                                               ZC_ASSERT_NONNULL(unarySpan),
                                               ZC_ASSERT_NONNULL(unarySpan)});
        localWriteValues.add(zc::mv(unaryWriteValue));
        continue;
      }
      ast::NodeId target;
      ast::NodeId writeValue;
      target = ast::NodeId(tree.node(write).payload.words[ast::kAssignmentExprLhsWord]);
      writeValue = ast::NodeId(tree.node(write).payload.words[ast::kAssignmentExprRhsWord]);
      auto assignmentTypeIndex = facts.nodeTypes().indexOf(write);
      auto targetTypeIndex = facts.nodeTypes().indexOf(target);
      auto valueTypeIndex = facts.nodeTypes().indexOf(writeValue);
      auto assignmentSpan = compactRange(tree.node(write).range);
      auto valueSpan = compactRange(tree.node(writeValue).range);
      // A write value is a scalar literal, an identifier reference (a
      // parameter, resolved below), or a primitive binary operation. Only a
      // literal write consumes a checked literal fact; a reference or binary
      // write consumes none.
      const bool referenceValue = tree.node(writeValue).kind == ast::SyntaxKind::IdentExpr;
      const bool binaryWriteValue = tree.node(writeValue).kind == ast::SyntaxKind::BinaryExpr;
      auto literalIndex =
          (referenceValue || binaryWriteValue) ? zc::none : facts.literals().indexOf(writeValue);
      ast::NodeId targetReference = target;
      if (tree.node(target).kind == ast::SyntaxKind::MemberExpression) {
        targetReference =
            ast::NodeId(tree.node(target).payload.words[ast::kMemberExpressionObjectWord]);
      }
      auto targetBinding = resolvedOwnerLocal(bound.bindings(), targetReference);
      auto returnBinding = resolvedOwnerLocal(bound.bindings(), shape.localReference);
      if (assignmentTypeIndex == zc::none || targetTypeIndex == zc::none ||
          valueTypeIndex == zc::none ||
          (!referenceValue && !binaryWriteValue && literalIndex == zc::none) ||
          assignmentSpan == zc::none || valueSpan == zc::none || targetBinding == zc::none ||
          returnBinding == zc::none || targetBinding != returnBinding) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t assignmentSlot = 0;
      size_t targetSlot = 0;
      size_t valueSlot = 0;
      ZC_IF_SOME(index, assignmentTypeIndex) { assignmentSlot = index; }
      ZC_IF_SOME(index, targetTypeIndex) { targetSlot = index; }
      ZC_IF_SOME(index, valueTypeIndex) { valueSlot = index; }
      const auto& assignmentType = facts.nodeTypes().entries()[assignmentSlot].value;
      const auto& targetType = facts.nodeTypes().entries()[targetSlot].value;
      const auto& valueType = facts.nodeTypes().entries()[valueSlot].value;
      identity::SemanticTypeId writeType = targetType;
      zc::Maybe<identity::DefId> field;
      if (tree.node(target).kind == ast::SyntaxKind::MemberExpression) {
        auto memberIndex = facts.members().indexOf(target);
        auto placeIndex = facts.places().indexOf(target);
        if (memberIndex == zc::none || placeIndex == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t memberSlot = 0;
        size_t placeSlot = 0;
        ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
        ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
        const auto& member = facts.members().entries()[memberSlot].value;
        const auto& place = facts.places().entries()[placeSlot].value;
        if (member.node != target || member.memberType != targetType || place.node != target ||
            place.type != targetType || !place.mutablePlace || place.projections.size() != 1 ||
            !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
            place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
                member.member) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        field = member.member;
      }
      if (local == zc::none || assignmentType != writeType || targetType != writeType ||
          valueType != writeType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // A compound assignment (`x += 1`) desugars to a binary write
      // (`x = x + 1`). The AssignmentExpr node carries the target and value
      // node-type facts (three instead of five) and the binary operation
      // has no checked call fact, so the digest equations subtract two
      // node-type facts and one call fact per desugared write.
      const auto writeOp = static_cast<ast::AssignmentOperatorKind>(
          tree.node(write).payload.words[ast::kAssignmentExprOpWord]);
      auto compoundOperation = compoundAssignmentBinaryOperation(writeOp);
      // Build the per-write value: a scalar literal consumes its checked
      // literal fact; a parameter reference resolves the parameter and
      // matches its type; a primitive binary validates its own checked call
      // fact (keyed on the write value node) and builds its two operands,
      // exactly like the primitive-binary initializer path.
      PendingLocalWriteValue writeValueRecord;
      if (compoundOperation != zc::none) {
        if (field != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto targetSpan = compactRange(tree.node(target).range);
        if (targetSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto leftReference =
            HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), writeType,
                                        HirValueCategory::Place, ZC_ASSERT_NONNULL(targetSpan)};
        auto leftArm = PendingConditionalArm{
            zc::none, zc::none, zc::mv(leftReference), writeType, ZC_ASSERT_NONNULL(targetSpan),
            zc::none, target};
        zc::Maybe<PendingConditionalArm> rightArm;
        if (referenceValue) {
          auto parameter = resolvedCallableParameter(bound.bindings(), writeValue);
          if (parameter == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          ZC_IF_SOME(handle, parameter) {
            auto authority = registries.callableParameter(handle);
            if (authority == zc::none) {
              return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                   ir::IrFailureKind::MissingRequiredFact, module,
                                                   registries, ordinal + 2);
            }
            ZC_IF_SOME(entry, authority) {
              bool matches = false;
              for (const auto& candidate : parameters) {
                if (candidate.key == entry.key() && candidate.type == writeType) { matches = true; }
              }
              if (!matches) {
                return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                     ir::IrFailureKind::InvalidFact, module,
                                                     registries, ordinal + 2);
              }
              auto reference = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                               writeType, HirValueCategory::Place,
                                                               ZC_ASSERT_NONNULL(valueSpan)};
              rightArm = PendingConditionalArm{
                  zc::none, zc::mv(reference), zc::none, writeType, ZC_ASSERT_NONNULL(valueSpan),
                  zc::none, writeValue};
            }
          }
        } else {
          if (literalIndex == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t rhsLiteralSlot = 0;
          ZC_IF_SOME(index, literalIndex) { rhsLiteralSlot = index; }
          const auto& rhsLiteral = facts.literals().entries()[rhsLiteralSlot].value;
          if (rhsLiteral.type != writeType) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          rightArm =
              PendingConditionalArm{rhsLiteral.literal.clone(),   zc::none, zc::none,  writeType,
                                    ZC_ASSERT_NONNULL(valueSpan), zc::none, writeValue};
        }
        if (rightArm == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        writeValueRecord.binary = PendingLocalWriteBinary{zc::mv(leftArm),
                                                          zc::mv(ZC_ASSERT_NONNULL(rightArm)),
                                                          writeType,
                                                          writeType,
                                                          ZC_ASSERT_NONNULL(compoundOperation),
                                                          ZC_ASSERT_NONNULL(assignmentSpan),
                                                          false,
                                                          false,
                                                          write};
        ZC_ASSERT_NONNULL(writeValueRecord.binary).isCompoundAssignmentDesugar = true;
      } else if (binaryWriteValue) {
        if (field != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const ast::NodeId binaryLeft(tree.node(writeValue).payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId binaryRight(tree.node(writeValue).payload.words[ast::kBinaryExprRhsWord]);
        auto callIndex = facts.calls().indexOf(writeValue);
        auto leftSpan = compactRange(tree.node(binaryLeft).range);
        auto rightSpan = compactRange(tree.node(binaryRight).range);
        if (callIndex == zc::none || leftSpan == zc::none || rightSpan == zc::none ||
            !tree.contains(binaryLeft) || !tree.contains(binaryRight)) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t callSlot = 0;
        ZC_IF_SOME(index, callIndex) { callSlot = index; }
        const auto& callFact = facts.calls().entries()[callSlot].value;
        const auto& call = callFact.invocation;
        const auto& selected = call.selected.variant();
        if (!selected.is<checker::checked::PrimitiveCallable>()) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
        const bool comparison = isScalarComparisonOperation(operation);
        const bool arithmetic = isScalarArithmeticOperation(operation);
        // The operand type is the shared argument type; a comparison yields
        // the (bool) result while an arithmetic operator yields the operand
        // type. The write type is the target local type, so an arithmetic
        // write requires operandType == writeType.
        const auto binaryOperandType =
            call.arguments.size() == 2 ? call.arguments[0].sourceType : writeType;
        const bool operationSupported =
            comparison || (arithmetic && writeType == binaryOperandType);
        if (!operationSupported || callFact.node != writeValue ||
            call.calleeType != binaryOperandType || call.receiver != zc::none ||
            call.receiverMode != zc::none || call.receiverAdjustment != zc::none ||
            call.arguments.size() != 2 || call.arguments[0].sourceNode != binaryLeft ||
            call.arguments[0].sourceType != binaryOperandType ||
            call.arguments[1].sourceNode != binaryRight ||
            call.arguments[1].sourceType != binaryOperandType || call.successType != writeType ||
            call.resultType != writeType || call.substitutions != zc::none ||
            call.witnesses != zc::none || call.raises != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        // Build one binary operand recursively. A leaf operand is a scalar
        // literal, a resolved parameter, or the written user local
        // (`x = x + 1`). A nested binary operand (`x = (a + b) * c`)
        // validates its own call fact and recurses into its children,
        // producing a PendingConditionalArmBinary. Both operands share the
        // derived operand type; at least one is a non-literal (a
        // literal-vs-literal binary is rejected at admission).
        bool operandRejected = false;
        auto buildWriteOperandImpl =
            [&](auto&& self, ast::NodeId operandNode,
                const ir::CompactSpan& operandSpan) -> zc::Maybe<PendingConditionalArm> {
          const bool operandIsLiteral = isScalarLiteral(tree.node(operandNode).kind);
          if (!operandIsLiteral) {
            // A nested binary operand: validate its call fact and recurse
            // into its operands.
            if (tree.node(operandNode).kind == ast::SyntaxKind::BinaryExpr) {
              auto nestedCallIndex = facts.calls().indexOf(operandNode);
              if (nestedCallIndex == zc::none) {
                operandRejected = true;
                return zc::none;
              }
              size_t nestedCallSlot = 0;
              ZC_IF_SOME(index, nestedCallIndex) { nestedCallSlot = index; }
              const auto& nestedCallFact = facts.calls().entries()[nestedCallSlot].value;
              const auto& nestedCall = nestedCallFact.invocation;
              const auto& nestedSelected = nestedCall.selected.variant();
              if (!nestedSelected.is<checker::checked::PrimitiveCallable>()) {
                operandRejected = true;
                return zc::none;
              }
              const auto nestedOperation =
                  nestedSelected.get<checker::checked::PrimitiveCallable>().operation;
              const bool nestedComparison = isScalarComparisonOperation(nestedOperation);
              const bool nestedArithmetic = isScalarArithmeticOperation(nestedOperation);
              if (!nestedComparison && !nestedArithmetic) {
                operandRejected = true;
                return zc::none;
              }
              const auto nestedOperandType = nestedCall.arguments.size() == 2
                                                 ? nestedCall.arguments[0].sourceType
                                                 : binaryOperandType;
              const bool nestedOperationSupported =
                  nestedComparison || (nestedArithmetic && binaryOperandType == nestedOperandType);
              if (!nestedOperationSupported || nestedCallFact.node != operandNode ||
                  nestedCall.calleeType != nestedOperandType || nestedCall.receiver != zc::none ||
                  nestedCall.receiverMode != zc::none ||
                  nestedCall.receiverAdjustment != zc::none || nestedCall.arguments.size() != 2 ||
                  nestedCall.arguments[0].sourceType != nestedOperandType ||
                  nestedCall.arguments[1].sourceType != nestedOperandType ||
                  nestedCall.successType != binaryOperandType ||
                  nestedCall.resultType != binaryOperandType ||
                  nestedCall.substitutions != zc::none || nestedCall.witnesses != zc::none ||
                  nestedCall.raises != zc::none) {
                operandRejected = true;
                return zc::none;
              }
              const ast::NodeId nestedLeft(
                  tree.node(operandNode).payload.words[ast::kBinaryExprLhsWord]);
              const ast::NodeId nestedRight(
                  tree.node(operandNode).payload.words[ast::kBinaryExprRhsWord]);
              auto nestedLeftSpan = compactRange(tree.node(nestedLeft).range);
              auto nestedRightSpan = compactRange(tree.node(nestedRight).range);
              if (nestedLeftSpan == zc::none || nestedRightSpan == zc::none ||
                  !tree.contains(nestedLeft) || !tree.contains(nestedRight)) {
                operandRejected = true;
                return zc::none;
              }
              auto nestedLeftArm = self(self, nestedLeft, ZC_ASSERT_NONNULL(nestedLeftSpan));
              auto nestedRightArm = self(self, nestedRight, ZC_ASSERT_NONNULL(nestedRightSpan));
              if (operandRejected || nestedLeftArm == zc::none || nestedRightArm == zc::none) {
                operandRejected = true;
                return zc::none;
              }
              auto nestedBinary = PendingConditionalArmBinary{
                  zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(nestedLeftArm))),
                  zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(nestedRightArm))),
                  nestedOperandType, nestedOperation};
              return PendingConditionalArm{zc::none,          zc::none,    zc::none,
                                           binaryOperandType, operandSpan, zc::mv(nestedBinary),
                                           operandNode};
            }
            auto parameter = resolvedCallableParameter(bound.bindings(), operandNode);
            if (parameter != zc::none) {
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
                  if (parameterCandidate.key == entry.key() &&
                      parameterCandidate.type == binaryOperandType) {
                    matches = true;
                  }
                }
                if (!matches) {
                  operandRejected = true;
                } else {
                  auto reference = HirParameterReferenceExpression{
                      HirNodeId(), entry.key().clone(), binaryOperandType, HirValueCategory::Place,
                      operandSpan};
                  built = PendingConditionalArm{zc::none,          zc::mv(reference), zc::none,
                                                binaryOperandType, operandSpan,       zc::none,
                                                operandNode};
                }
              }
              return built;
            }
            // A non-literal, non-parameter, non-binary operand resolves to
            // the written user local (`x = x + 1`): build a local-reference
            // arm.
            auto ownerBinding = resolvedOwnerLocal(bound.bindings(), operandNode);
            if (ownerBinding != zc::none &&
                ZC_ASSERT_NONNULL(ownerBinding) == ZC_ASSERT_NONNULL(targetBinding)) {
              auto reference =
                  HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), binaryOperandType,
                                              HirValueCategory::Place, operandSpan};
              return PendingConditionalArm{zc::none,          zc::none,    zc::mv(reference),
                                           binaryOperandType, operandSpan, zc::none,
                                           operandNode};
            }
            operandRejected = true;
            return zc::none;
          }
          auto operandLiteralIndex = facts.literals().indexOf(operandNode);
          if (operandLiteralIndex == zc::none) {
            operandRejected = true;
            return zc::none;
          }
          size_t operandLiteralSlot = 0;
          ZC_IF_SOME(index, operandLiteralIndex) { operandLiteralSlot = index; }
          const auto& literalFact = facts.literals().entries()[operandLiteralSlot].value;
          if (literalFact.type != binaryOperandType) {
            operandRejected = true;
            return zc::none;
          }
          return PendingConditionalArm{literalFact.literal.clone(),
                                       zc::none,
                                       zc::none,
                                       binaryOperandType,
                                       operandSpan,
                                       zc::none,
                                       operandNode};
        };
        auto buildWriteOperand = [&](ast::NodeId node, const ir::CompactSpan& span) {
          return buildWriteOperandImpl(buildWriteOperandImpl, node, span);
        };
        auto leftOperand = buildWriteOperand(binaryLeft, ZC_ASSERT_NONNULL(leftSpan));
        auto rightOperand = buildWriteOperand(binaryRight, ZC_ASSERT_NONNULL(rightSpan));
        if (operandRejected || leftOperand == zc::none || rightOperand == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        writeValueRecord.binary = PendingLocalWriteBinary{zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                                          zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                                                          binaryOperandType,
                                                          writeType,
                                                          operation,
                                                          ZC_ASSERT_NONNULL(valueSpan),
                                                          false,
                                                          false,
                                                          writeValue};
      } else if (referenceValue) {
        auto parameter = resolvedCallableParameter(bound.bindings(), writeValue);
        if (parameter == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        ZC_IF_SOME(handle, parameter) {
          auto authority = registries.callableParameter(handle);
          if (authority == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          ZC_IF_SOME(entry, authority) {
            bool matches = false;
            for (const auto& candidate : parameters) {
              if (candidate.key == entry.key() && candidate.type == writeType) { matches = true; }
            }
            if (!matches) {
              return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                   ir::IrFailureKind::InvalidFact, module,
                                                   registries, ordinal + 2);
            }
            writeValueRecord.parameter = HirParameterReferenceExpression{
                HirNodeId(), entry.key().clone(), writeType, HirValueCategory::Place,
                ZC_ASSERT_NONNULL(valueSpan)};
          }
        }
      } else {
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& sourceLiteral = facts.literals().entries()[literalSlot].value;
        if (sourceLiteral.type != writeType ||
            !spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(valueSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        writeValueRecord.literal = sourceLiteral.literal.clone();
      }
      bool firstFieldWrite = false;
      ZC_IF_SOME(currentField, field) {
        firstFieldWrite = true;
        for (const auto& previous : localWrites) {
          ZC_IF_SOME(previousField, previous.field) {
            if (previousField == currentField) {
              firstFieldWrite = false;
              break;
            }
          }
        }
      }
      const auto kind = shape.localInitializer == zc::none
                            ? (field != zc::none ? (firstFieldWrite ? HirLocalWriteKind::Initialize
                                                                    : HirLocalWriteKind::Overwrite)
                                                 : (writeIndex == 0 ? HirLocalWriteKind::Initialize
                                                                    : HirLocalWriteKind::Overwrite))
                            : HirLocalWriteKind::Overwrite;
      localWrites.add(HirLocalWriteStatement{HirNodeId(), HirLocalId(), zc::mv(field), writeType,
                                             HirNodeId(), kind, ZC_ASSERT_NONNULL(assignmentSpan),
                                             ZC_ASSERT_NONNULL(valueSpan)});
      localWriteValues.add(zc::mv(writeValueRecord));
    }
    // A prefix increment/decrement in return position (`return ++x;`)
    // desugars to a binary write (`x = x +/- 1`) followed by a local
    // reference return. The UnaryExpression node carries the call fact;
    // the binary and its literal operand are synthetic, so the write
    // pools into the same increment-write digest as the
    // expression-statement form.
    if (shape.returnsLocalIncrement) {
      const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
          tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]);
      if (unaryOp != ast::UnaryOperatorKind::PreIncrement &&
          unaryOp != ast::UnaryOperatorKind::PreDecrement) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const ast::NodeId unaryTarget(
          tree.node(shape.value).payload.words[ast::kUnaryExpressionOperandWord]);
      auto unaryTypeIndex = facts.nodeTypes().indexOf(shape.value);
      auto unaryTargetTypeIndex = facts.nodeTypes().indexOf(unaryTarget);
      auto unaryCallIndex = facts.calls().indexOf(shape.value);
      auto unarySpan = compactRange(tree.node(shape.value).range);
      auto unaryTargetBinding = resolvedOwnerLocal(bound.bindings(), unaryTarget);
      auto unaryReturnBinding = resolvedOwnerLocal(bound.bindings(), shape.localReference);
      if (unaryTypeIndex == zc::none || unaryTargetTypeIndex == zc::none ||
          unaryCallIndex == zc::none || unarySpan == zc::none || unaryTargetBinding == zc::none ||
          unaryReturnBinding == zc::none || unaryTargetBinding != unaryReturnBinding) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t unaryTypeSlot = 0;
      size_t unaryTargetSlot = 0;
      ZC_IF_SOME(index, unaryTypeIndex) { unaryTypeSlot = index; }
      ZC_IF_SOME(index, unaryTargetTypeIndex) { unaryTargetSlot = index; }
      const auto& unaryType = facts.nodeTypes().entries()[unaryTypeSlot].value;
      const auto& unaryTargetType = facts.nodeTypes().entries()[unaryTargetSlot].value;
      if (local == zc::none || unaryType != unaryTargetType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      size_t unaryCallSlot = 0;
      ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
      const auto& unaryCallFact = facts.calls().entries()[unaryCallSlot].value;
      const auto& unaryCall = unaryCallFact.invocation;
      const auto& unarySelected = unaryCall.selected.variant();
      if (!unarySelected.is<checker::checked::PrimitiveCallable>() ||
          unaryCallFact.node != shape.value || unaryCall.calleeType != unaryTargetType ||
          unaryCall.receiver != zc::none || unaryCall.receiverMode != zc::none ||
          unaryCall.receiverAdjustment != zc::none || unaryCall.arguments.size() != 1 ||
          unaryCall.arguments[0].sourceNode != unaryTarget ||
          unaryCall.arguments[0].sourceType != unaryTargetType ||
          unaryCall.successType != unaryTargetType || unaryCall.resultType != unaryTargetType ||
          unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
          unaryCall.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto unaryOperation =
          unarySelected.get<checker::checked::PrimitiveCallable>().operation;
      if (unaryOperation != checker::PrimitiveOperation::PreIncrement &&
          unaryOperation != checker::PrimitiveOperation::PreDecrement) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto binaryOperation = unaryOperation == checker::PrimitiveOperation::PreIncrement
                                       ? checker::PrimitiveOperation::Add
                                       : checker::PrimitiveOperation::Sub;
      auto unitMagnitude = zc::heapArray<uint8_t>(1);
      unitMagnitude[0] = 1;
      auto syntheticOne =
          checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
              checker::signature::IntegerSign::NonNegative, zc::mv(unitMagnitude)});
      auto unaryTargetSpan = compactRange(tree.node(unaryTarget).range);
      if (unaryTargetSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      auto leftReference =
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), unaryTargetType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(unaryTargetSpan)};
      auto leftArm = PendingConditionalArm{zc::none,
                                           zc::none,
                                           zc::mv(leftReference),
                                           unaryTargetType,
                                           ZC_ASSERT_NONNULL(unaryTargetSpan),
                                           zc::none,
                                           unaryTarget};
      auto rightArm = PendingConditionalArm{zc::mv(syntheticOne), zc::none, zc::none,
                                            unaryTargetType, ZC_ASSERT_NONNULL(unarySpan)};
      PendingLocalWriteValue unaryWriteValue;
      unaryWriteValue.binary =
          PendingLocalWriteBinary{zc::mv(leftArm), zc::mv(rightArm),
                                  unaryTargetType, unaryTargetType,
                                  binaryOperation, ZC_ASSERT_NONNULL(unarySpan),
                                  false,           false,
                                  shape.value};
      ZC_ASSERT_NONNULL(unaryWriteValue.binary).isIncrementDesugar = true;
      localWrites.add(HirLocalWriteStatement{HirNodeId(), HirLocalId(), zc::none, unaryTargetType,
                                             HirNodeId(), HirLocalWriteKind::Overwrite,
                                             ZC_ASSERT_NONNULL(unarySpan),
                                             ZC_ASSERT_NONNULL(unarySpan)});
      localWriteValues.add(zc::mv(unaryWriteValue));
    }
    // A postfix increment/decrement in return position (`return x++;`)
    // returns the old value. The increment write is dead (the local is
    // destroyed after return) and elides to a local reference return. The
    // PostfixExpression node carries the call fact; validate it without
    // emitting a write.
    if (shape.returnsLocalPostfixIncrement) {
      const auto postfixOp = static_cast<ast::PostfixOperatorKind>(
          tree.node(shape.value).payload.words[ast::kPostfixExpressionOpWord]);
      if (postfixOp != ast::PostfixOperatorKind::Increment &&
          postfixOp != ast::PostfixOperatorKind::Decrement) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const ast::NodeId postfixTarget(
          tree.node(shape.value).payload.words[ast::kPostfixExpressionOperandWord]);
      auto postfixTypeIndex = facts.nodeTypes().indexOf(shape.value);
      auto postfixTargetTypeIndex = facts.nodeTypes().indexOf(postfixTarget);
      auto postfixCallIndex = facts.calls().indexOf(shape.value);
      auto postfixSpan = compactRange(tree.node(shape.value).range);
      auto postfixTargetBinding = resolvedOwnerLocal(bound.bindings(), postfixTarget);
      auto postfixReturnBinding = resolvedOwnerLocal(bound.bindings(), shape.localReference);
      if (postfixTypeIndex == zc::none || postfixTargetTypeIndex == zc::none ||
          postfixCallIndex == zc::none || postfixSpan == zc::none ||
          postfixTargetBinding == zc::none || postfixReturnBinding == zc::none ||
          postfixTargetBinding != postfixReturnBinding) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t postfixTypeSlot = 0;
      size_t postfixTargetSlot = 0;
      ZC_IF_SOME(index, postfixTypeIndex) { postfixTypeSlot = index; }
      ZC_IF_SOME(index, postfixTargetTypeIndex) { postfixTargetSlot = index; }
      const auto& postfixType = facts.nodeTypes().entries()[postfixTypeSlot].value;
      const auto& postfixTargetType = facts.nodeTypes().entries()[postfixTargetSlot].value;
      if (local == zc::none || postfixType != postfixTargetType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      size_t postfixCallSlot = 0;
      ZC_IF_SOME(index, postfixCallIndex) { postfixCallSlot = index; }
      const auto& postfixCallFact = facts.calls().entries()[postfixCallSlot].value;
      const auto& postfixCall = postfixCallFact.invocation;
      const auto& postfixSelected = postfixCall.selected.variant();
      if (!postfixSelected.is<checker::checked::PrimitiveCallable>() ||
          postfixCallFact.node != shape.value || postfixCall.calleeType != postfixTargetType ||
          postfixCall.receiver != zc::none || postfixCall.receiverMode != zc::none ||
          postfixCall.receiverAdjustment != zc::none || postfixCall.arguments.size() != 1 ||
          postfixCall.arguments[0].sourceNode != postfixTarget ||
          postfixCall.arguments[0].sourceType != postfixTargetType ||
          postfixCall.successType != postfixTargetType ||
          postfixCall.resultType != postfixTargetType || postfixCall.substitutions != zc::none ||
          postfixCall.witnesses != zc::none || postfixCall.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto postfixOperation =
          postfixSelected.get<checker::checked::PrimitiveCallable>().operation;
      if (postfixOperation != checker::PrimitiveOperation::PostIncrement &&
          postfixOperation != checker::PrimitiveOperation::PostDecrement) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
    }
    // A primitive unary return (`return !x;` / `return +x;` / etc.)
    // desugars to an equivalent binary with a synthetic constant operand
    // (e.g. `!x` -> `x == false`). The UnaryExpression node carries the
    // call fact; the binary and its synthetic operand have no AST nodes.
    // The return value is the desugared binary, not a local reference.
    if (shape.returnsPrimitiveUnary) {
      auto unaryTypeIndex = facts.nodeTypes().indexOf(shape.value);
      auto unaryCallIndex = facts.calls().indexOf(shape.value);
      auto unarySpan = compactRange(tree.node(shape.value).range);
      if (unaryTypeIndex == zc::none || unaryCallIndex == zc::none || unarySpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t unaryTypeSlot = 0;
      ZC_IF_SOME(index, unaryTypeIndex) { unaryTypeSlot = index; }
      const auto& unaryType = facts.nodeTypes().entries()[unaryTypeSlot].value;
      size_t unaryCallSlot = 0;
      ZC_IF_SOME(index, unaryCallIndex) { unaryCallSlot = index; }
      const auto& unaryCallFact = facts.calls().entries()[unaryCallSlot].value;
      const auto& unaryCall = unaryCallFact.invocation;
      const auto& unarySelected = unaryCall.selected.variant();
      if (!unarySelected.is<checker::checked::PrimitiveCallable>() ||
          unaryCallFact.node != shape.value || unaryCall.receiver != zc::none ||
          unaryCall.receiverMode != zc::none || unaryCall.receiverAdjustment != zc::none ||
          unaryCall.arguments.size() != 1 ||
          unaryCall.arguments[0].sourceNode != shape.localReference ||
          unaryCall.successType != unaryType || unaryCall.resultType != unaryType ||
          unaryCall.substitutions != zc::none || unaryCall.witnesses != zc::none ||
          unaryCall.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto unaryOperation =
          unarySelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarUnaryOperation(unaryOperation)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto operandKind = primitiveKindOf(checkedTypes, unaryType);
      if (operandKind == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto desugar = desugarPrimitiveUnary(unaryOperation, ZC_ASSERT_NONNULL(operandKind));
      if (desugar == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto operandSpan = compactRange(tree.node(shape.localReference).range);
      if (operandSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      auto localArm = PendingConditionalArm{
          zc::none,
          zc::none,
          HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), unaryType,
                                      HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)},
          unaryType,
          ZC_ASSERT_NONNULL(operandSpan),
          zc::none,
          shape.localReference};
      auto syntheticArm =
          PendingConditionalArm{ZC_ASSERT_NONNULL(desugar).syntheticValue.clone(), zc::none,
                                zc::none, unaryType, ZC_ASSERT_NONNULL(unarySpan)};
      if (ZC_ASSERT_NONNULL(desugar).syntheticOnLeft) {
        comparisonReturn = PendingEqualityCondition{zc::mv(syntheticArm),
                                                    zc::mv(localArm),
                                                    unaryType,
                                                    unaryType,
                                                    ZC_ASSERT_NONNULL(desugar).binaryOperation,
                                                    ZC_ASSERT_NONNULL(unarySpan),
                                                    true,
                                                    ast::NodeId()};
      } else {
        comparisonReturn = PendingEqualityCondition{zc::mv(localArm),
                                                    zc::mv(syntheticArm),
                                                    unaryType,
                                                    unaryType,
                                                    ZC_ASSERT_NONNULL(desugar).binaryOperation,
                                                    ZC_ASSERT_NONNULL(unarySpan),
                                                    true,
                                                    ast::NodeId()};
      }
    }
    if (shape.returnsPrimitiveBinary) {
      // Explicit primitive binary return: `let x: T = <lit>;
      // return x <op> <operand>;`. The two operands are real AST nodes, so
      // both carry checker-produced node-type facts. The operation comes
      // from the binary's own checked call fact, the same source the unary
      // desugar uses, but no synthetic operand is fabricated here.
      auto binaryTypeIndex = facts.nodeTypes().indexOf(shape.value);
      auto binaryCallIndex = facts.calls().indexOf(shape.value);
      auto binarySpan = compactRange(tree.node(shape.value).range);
      if (binaryTypeIndex == zc::none || binaryCallIndex == zc::none || binarySpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t binaryTypeSlot = 0;
      ZC_IF_SOME(index, binaryTypeIndex) { binaryTypeSlot = index; }
      const auto& binaryType = facts.nodeTypes().entries()[binaryTypeSlot].value;
      size_t binaryCallSlot = 0;
      ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
      const auto& binaryCallFact = facts.calls().entries()[binaryCallSlot].value;
      const auto& binaryCall = binaryCallFact.invocation;
      const auto& binarySelected = binaryCall.selected.variant();
      if (!binarySelected.is<checker::checked::PrimitiveCallable>() ||
          binaryCallFact.node != shape.value || binaryCall.receiver != zc::none ||
          binaryCall.receiverMode != zc::none || binaryCall.receiverAdjustment != zc::none ||
          binaryCall.arguments.size() != 2 ||
          binaryCall.arguments[0].sourceNode != shape.primitiveBinaryLeft ||
          binaryCall.arguments[1].sourceNode != shape.primitiveBinaryRight ||
          binaryCall.successType != binaryType || binaryCall.resultType != binaryType ||
          binaryCall.substitutions != zc::none || binaryCall.witnesses != zc::none ||
          binaryCall.raises != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto binaryOperation =
          binarySelected.get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(binaryOperation)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // Classifies one operand leaf as a scalar literal or the declared
      // local; the shape layer already settled that every identifier
      // operand names the local.
      const auto classifyOperand =
          [&](ast::NodeId operandNode) -> zc::Maybe<PendingConditionalArm> {
        auto operandSpan = compactRange(tree.node(operandNode).range);
        auto operandTypeIndex = facts.nodeTypes().indexOf(operandNode);
        if (operandSpan == zc::none || operandTypeIndex == zc::none) { return zc::none; }
        size_t operandTypeSlot = 0;
        ZC_IF_SOME(index, operandTypeIndex) { operandTypeSlot = index; }
        const auto& operandType = facts.nodeTypes().entries()[operandTypeSlot].value;
        if (isScalarLiteral(tree.node(operandNode).kind)) {
          auto literalIndex = facts.literals().indexOf(operandNode);
          if (literalIndex == zc::none) { return zc::none; }
          size_t literalSlot = 0;
          ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          if (literalFact.type != operandType ||
              !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(operandSpan))) {
            return zc::none;
          }
          return PendingConditionalArm{
              literalFact.literal.clone(),    zc::none, zc::none,   operandType,
              ZC_ASSERT_NONNULL(operandSpan), zc::none, operandNode};
        }
        if (tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) { return zc::none; }
        if (shape.localPattern == ast::NodeId() ||
            !matchesLocalReference(tree, shape.localPattern, operandNode)) {
          return zc::none;
        }
        return PendingConditionalArm{
            zc::none,
            zc::none,
            HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), operandType,
                                        HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)},
            operandType,
            ZC_ASSERT_NONNULL(operandSpan),
            zc::none,
            operandNode};
      };
      auto leftArm = classifyOperand(shape.primitiveBinaryLeft);
      auto rightArm = classifyOperand(shape.primitiveBinaryRight);
      if (leftArm == zc::none || rightArm == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      // Every admitted operator returns its operand type, so the callee's
      // parameter type and the binary's checked type agree here.
      const auto binaryOperandType = binaryCall.calleeType;
      ZC_IF_SOME(left, leftArm) {
        ZC_IF_SOME(right, rightArm) {
          comparisonReturn =
              PendingEqualityCondition{zc::mv(left), zc::mv(right),   binaryOperandType,
                                       binaryType,   binaryOperation, ZC_ASSERT_NONNULL(binarySpan),
                                       false,        shape.value};
          ZC_IREQUIRE(binaryOperandType == binaryType,
                      "an admitted primitive arithmetic operator returns its operand type");
        }
      }
    }
    if (shape.returnsStaticLength) {
      ZC_IF_SOME(initializer, shape.localInitializer) {
        literal = lowerStaticLength(shape.value, shape.localPattern, initializer, nodeType.value);
      }
      if (literal == zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(valueSpanValue));
      }
      returnsStaticLength = true;
    }
  } else if (shape.returnsEnumConstruction) {
    // Single-statement enum construction return: `return Result::Ok(41);`.
    // The body checker produces an aggregate fact for the construction;
    // build the HirNominalAggregateExpression wired directly to the return
    // value (no intermediate local).
    auto aggregateIndex = facts.aggregates().indexOf(shape.value);
    if (aggregateIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t aggregateSlot = 0;
    ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
    const auto& sourceAggregate = facts.aggregates().entries()[aggregateSlot].value;
    if (sourceAggregate.node != shape.value ||
        !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
        sourceAggregate.resultType != nodeType.value ||
        !spanMatches(sourceAggregate.sourceSpan, valueSpanValue)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Vector<HirNominalAggregateElement> elements;
    for (const auto& sourceElement : sourceAggregate.elements) {
      if (sourceElement.field == zc::none ||
          sourceElement.sourceType != sourceElement.destinationType ||
          sourceElement.adjustment != zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto elementLiteral = facts.literals().indexOf(sourceElement.sourceNode);
      auto elementSpan = compactRange(tree.node(sourceElement.sourceNode).range);
      if (elementLiteral == zc::none || elementSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
      const auto& literalFact = facts.literals().entries()[literalSlot].value;
      if (literalFact.type != sourceElement.destinationType ||
          !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      ZC_IF_SOME(field, sourceElement.field) {
        elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                                literalFact.literal.clone(),
                                                ZC_ASSERT_NONNULL(elementSpan)});
      }
    }
    aggregate = HirNominalAggregateExpression{
        HirNodeId(),
        sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
        nodeType.value,
        zc::mv(elements),
        HirValueCategory::Value,
        valueSpanValue};
    aggregateIsEnumConstruction = true;
  } else if (shape.returnsAggregateConstruction) {
    // Single-statement aggregate construction return:
    // `fn f() -> dyn I { return P { ..constants.. }; }`. The body checker
    // produces an aggregate fact for the construction and a DynErase
    // coercion from the concrete type to the existential return type.
    // Build the HirNominalAggregateExpression and attach a
    // HirErasureRecord to the function declaration.
    auto aggregateIndex = facts.aggregates().indexOf(shape.value);
    if (aggregateIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t aggregateSlot = 0;
    ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
    const auto& sourceAggregate = facts.aggregates().entries()[aggregateSlot].value;
    if (sourceAggregate.node != shape.value ||
        !sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>() ||
        sourceAggregate.resultType != nodeType.value ||
        !spanMatches(sourceAggregate.sourceSpan, valueSpanValue)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Vector<HirNominalAggregateElement> elements;
    for (const auto& sourceElement : sourceAggregate.elements) {
      if (sourceElement.field == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto elementSpan = compactRange(tree.node(sourceElement.sourceNode).range);
      if (elementSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      zc::Maybe<HirErasureRecord> elementErasure;
      zc::Vector<HirConcreteAggregateElement> concreteElements;
      zc::Maybe<checker::checked::CanonicalConstValue> elementValue;
      if (sourceElement.sourceType != sourceElement.destinationType) {
        // DynErase element: a concrete value erased to an existential
        // field type. The adjustment carries the witness-backed coercion.
        if (sourceElement.adjustment == zc::none ||
            !isSingleDynEraseAdjustment(ZC_ASSERT_NONNULL(sourceElement.adjustment))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& adj = ZC_ASSERT_NONNULL(sourceElement.adjustment);
        if (adj.site != checker::checked::CoercionSite::AggregateField ||
            adj.source != sourceElement.sourceType ||
            adj.destination != sourceElement.destinationType) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& eraseStep = adj.steps[0].variant().get<checker::checked::DynEraseStep>();
        // Look up the inner aggregate fact (the concrete value's own
        // aggregate) so the MIR builder can construct the concrete
        // temporary without the semantic type store.
        auto innerIdx = facts.aggregates().indexOf(sourceElement.sourceNode);
        if (innerIdx == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t innerSlot = 0;
        ZC_IF_SOME(index, innerIdx) { innerSlot = index; }
        const auto& inner = facts.aggregates().entries()[innerSlot].value;
        if (!inner.kind.variant().is<checker::checked::NominalAggregate>()) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& innerNominal = inner.kind.variant().get<checker::checked::NominalAggregate>();
        elementErasure = HirErasureRecord{adj.source, adj.destination, eraseStep.impl,
                                          eraseStep.interface.interface, innerNominal.definition};
        for (const auto& ie : inner.elements) {
          auto litIdx = facts.literals().indexOf(ie.sourceNode);
          if (litIdx == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t litSlot = 0;
          ZC_IF_SOME(index, litIdx) { litSlot = index; }
          const auto& lit = facts.literals().entries()[litSlot].value;
          ZC_IF_SOME(f, ie.field) {
            concreteElements.add(HirConcreteAggregateElement{f, lit.type, lit.literal.clone()});
          }
        }
        elementValue = checker::checked::CanonicalConstValue::null();
      } else {
        if (sourceElement.adjustment != zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto elementLiteral = facts.literals().indexOf(sourceElement.sourceNode);
        if (elementLiteral == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, elementLiteral) { literalSlot = index; }
        const auto& literalFact = facts.literals().entries()[literalSlot].value;
        if (literalFact.type != sourceElement.destinationType ||
            !spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        elementValue = literalFact.literal.clone();
      }
      ZC_IF_SOME(field, sourceElement.field) {
        elements.add(HirNominalAggregateElement{
            field, sourceElement.destinationType, zc::mv(ZC_ASSERT_NONNULL(elementValue)),
            ZC_ASSERT_NONNULL(elementSpan), zc::mv(elementErasure), zc::mv(concreteElements)});
      }
    }
    aggregate = HirNominalAggregateExpression{
        HirNodeId(),
        sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
        nodeType.value,
        zc::mv(elements),
        HirValueCategory::Value,
        valueSpanValue};
    // Only existential returns require a return-site DynErase coercion.
    // Concrete aggregate returns (e.g. Zoo containing an erased field)
    // carry per-field erasures on the elements themselves.
    if (isExistentialSemanticType(checkedTypes, callable.success)) {
      auto coercionIndex = facts.coercions().indexOf(shape.value);
      if (coercionIndex == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t coercionSlot = 0;
      ZC_IF_SOME(index, coercionIndex) { coercionSlot = index; }
      const auto& coercion = facts.coercions().entries()[coercionSlot].value;
      if (!isSingleDynEraseAdjustment(coercion) ||
          coercion.site != checker::checked::CoercionSite::Return ||
          coercion.source != nodeType.value || coercion.destination != callable.success) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto& eraseStep = coercion.steps[0].variant().get<checker::checked::DynEraseStep>();
      returnErasure = HirErasureRecord{coercion.source, coercion.destination, eraseStep.impl,
                                       eraseStep.interface.interface};
    }
  } else if (shape.returnsLiteralStringConcat) {
    literal = lowerLiteralConcatenation(shape.value, nodeType.value);
    if (literal == zc::none) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     sourceFiles.expand(valueSpanValue));
    }
  } else if (shape.returnsLiteralFloatCast) {
    literal = lowerLiteralFloatCast(shape.value, nodeType.value);
    if (literal == zc::none) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     sourceFiles.expand(valueSpanValue));
    }
  } else if (isScalarLiteral(tree.node(shape.value).kind)) {
    auto literalIndex = facts.literals().indexOf(shape.value);
    if (literalIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& sourceLiteral = facts.literals().entries()[literalSlot].value;
    if (sourceLiteral.type != nodeType.value ||
        !spanMatches(sourceLiteral.sourceSpan, valueSpanValue)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    literal = sourceLiteral.literal.clone();
    returnsStaticLength = shape.returnsStaticLength;
  } else if (shape.returnsRawDereference) {
    // Raw-pointer dereference return: `return unsafe { *ptr };` where
    // `ptr` is a raw-pointer parameter. The operand resolves to a callable
    // parameter whose type is a raw pointer whose pointee matches the
    // dereference result type. The lowering function allocates a parameter
    // reference wrapped in a trailing unsafe block.
    auto parameter = resolvedCallableParameter(bound.bindings(), shape.rawDereferenceOperand);
    if (parameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    ZC_IF_SOME(handle, parameter) {
      auto authority = registries.callableParameter(handle);
      if (authority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        identity::SemanticTypeId parameterType;
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key()) {
            matches = true;
            parameterType = candidate.type;
            break;
          }
        }
        if (!matches) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        // The parameter must carry a raw-pointer type whose pointee matches
        // the dereference result type.
        auto parameterLookup = checkedTypes.get(parameterType);
        if (!parameterLookup.is<type::SemanticTypeLookup>() ||
            !parameterLookup.get<type::SemanticTypeLookup>()
                 .data()
                 .is<type::semantic::RawPointerTypeData>() ||
            parameterLookup.get<type::SemanticTypeLookup>()
                    .data()
                    .get<type::semantic::RawPointerTypeData>()
                    .pointee != nodeType.value) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto operandSpan = compactRange(tree.node(shape.rawDereferenceOperand).range);
        if (operandSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        rawDereferenceSource = HirParameterReferenceExpression{
            HirNodeId(), entry.key().clone(), parameterType, HirValueCategory::Place,
            ZC_ASSERT_NONNULL(operandSpan)};
      }
    }
    // Raw-pointer write-read shape: additionally populate the write side
    // (the `unsafe { *ptr = <lit>; };` statement that precedes the
    // trailing raw-deref return).
    if (shape.writesRawDereference) {
      const ast::NodeId writeLhs(tree.node(shape.rawDereferenceWriteAssignment)
                                     .payload.words[ast::kAssignmentExprLhsWord]);
      if (!tree.contains(writeLhs) ||
          tree.node(writeLhs).kind != ast::SyntaxKind::UnaryExpression) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const ast::NodeId writeOperand(
          tree.node(writeLhs).payload.words[ast::kUnaryExpressionOperandWord]);
      auto writeParam = resolvedCallableParameter(bound.bindings(), writeOperand);
      if (writeParam == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      ZC_IF_SOME(writeHandle, writeParam) {
        auto writeAuthority = registries.callableParameter(writeHandle);
        if (writeAuthority == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        ZC_IF_SOME(writeEntry, writeAuthority) {
          bool writeMatches = false;
          identity::SemanticTypeId writeParamType;
          for (const auto& candidate : parameters) {
            if (candidate.key == writeEntry.key()) {
              writeMatches = true;
              writeParamType = candidate.type;
              break;
            }
          }
          if (!writeMatches) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          auto writeParamLookup = checkedTypes.get(writeParamType);
          if (!writeParamLookup.is<type::SemanticTypeLookup>() ||
              !writeParamLookup.get<type::SemanticTypeLookup>()
                   .data()
                   .is<type::semantic::RawPointerTypeData>() ||
              writeParamLookup.get<type::SemanticTypeLookup>()
                      .data()
                      .get<type::semantic::RawPointerTypeData>()
                      .pointee != nodeType.value) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          const ast::NodeId writeValueNode(tree.node(shape.rawDereferenceWriteAssignment)
                                               .payload.words[ast::kAssignmentExprRhsWord]);
          auto writeLiteralIndex = facts.literals().indexOf(writeValueNode);
          if (writeLiteralIndex == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t writeLiteralSlot = 0;
          ZC_IF_SOME(index, writeLiteralIndex) { writeLiteralSlot = index; }
          const auto& writeLiteralFact = facts.literals().entries()[writeLiteralSlot].value;
          if (writeLiteralFact.type != nodeType.value) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          rawDereferenceWriteLiteral = writeLiteralFact.literal.clone();
          auto writeStmtSpan = compactRange(tree.node(shape.rawDereferenceWriteStatement).range);
          if (writeStmtSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          auto writeValueSpan = compactRange(tree.node(writeValueNode).range);
          if (writeValueSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          auto writeUnsafeSpan =
              compactRange(tree.node(shape.rawDereferenceWriteUnsafeBlock).range);
          if (writeUnsafeSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          writeUnsafeBlockSpan = ZC_ASSERT_NONNULL(writeUnsafeSpan);
          rawDereferenceWrite = HirRawPointerWriteStatement{HirNodeId(),
                                                            writeEntry.key().clone(),
                                                            writeParamType,
                                                            nodeType.value,
                                                            HirNodeId(),
                                                            ZC_ASSERT_NONNULL(writeStmtSpan),
                                                            ZC_ASSERT_NONNULL(writeValueSpan)};
        }
      }
    }
  } else if (!shape.isForLoopAccumulator && !shape.isNestedForLoopAccumulator &&
             !shape.isForInLoopAccumulator &&
             tree.node(shape.value).kind == ast::SyntaxKind::IdentExpr) {
    auto parameter = resolvedCallableParameter(bound.bindings(), shape.value);
    if (parameter == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    ZC_IF_SOME(handle, parameter) {
      auto authority = registries.callableParameter(handle);
      if (authority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key() && candidate.type == nodeType.value) { matches = true; }
        }
        if (!matches) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        parameterReference =
            HirParameterReferenceExpression{HirNodeId(), entry.key().clone(), nodeType.value,
                                            HirValueCategory::Place, valueSpanValue};
      }
    }
  } else if (shape.returnsParameterField) {
    const ast::NodeId object(
        tree.node(shape.value).payload.words[ast::kMemberExpressionObjectWord]);
    auto objectTypeIndex = facts.nodeTypes().indexOf(object);
    auto memberIndex = facts.members().indexOf(shape.value);
    auto placeIndex = facts.places().indexOf(shape.value);
    if (objectTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t objectTypeSlot = 0;
    size_t memberSlot = 0;
    size_t placeSlot = 0;
    ZC_IF_SOME(index, objectTypeIndex) { objectTypeSlot = index; }
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
    const auto& member = facts.members().entries()[memberSlot].value;
    const auto& place = facts.places().entries()[placeSlot].value;
    const auto& root = place.root.variant();
    if (member.node != shape.value || member.memberType != nodeType.value ||
        member.adjustment != zc::none ||
        facts.nodeTypes().entries()[objectTypeSlot].value != member.receiverType ||
        place.type != nodeType.value || !place.movable ||
        !root.is<checker::checked::CallableParameterPlaceRoot>() || place.projections.size() != 1 ||
        !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
        place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
            member.member ||
        !typeExists(member.receiverType, checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& parameterRoot = root.get<checker::checked::CallableParameterPlaceRoot>();
    auto rootAuthority = registries.callableParameter(parameterRoot.parameter);
    if (rootAuthority == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    ZC_IF_SOME(entry, rootAuthority) {
      bool matches = false;
      for (const auto& candidate : parameters) {
        if (candidate.key == entry.key() && candidate.type == member.receiverType) {
          matches = true;
        }
      }
      if (!matches) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // A by-value struct parameter is a nominal, not a reference.
      auto parameterLookup = checkedTypes.get(member.receiverType);
      if (!parameterLookup.is<type::SemanticTypeLookup>() ||
          !parameterLookup.get<type::SemanticTypeLookup>()
               .data()
               .is<type::semantic::NominalTypeData>()) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(valueSpanValue));
      }
      parameterFieldProjection = HirParameterFieldProjectionExpression{
          HirNodeId(),    entry.key().clone(),     member.receiverType, member.member,
          nodeType.value, HirValueCategory::Place, valueSpanValue};
      byValueParameterField = true;
    }
  } else if (shape.returnsReceiverField) {
    const ast::NodeId object(
        tree.node(shape.value).payload.words[ast::kMemberExpressionObjectWord]);
    auto thisTypeIndex = facts.nodeTypes().indexOf(object);
    auto memberIndex = facts.members().indexOf(shape.value);
    auto placeIndex = facts.places().indexOf(shape.value);
    if (thisTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none ||
        methodReceiver == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t thisTypeSlot = 0;
    size_t memberSlot = 0;
    size_t placeSlot = 0;
    ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
    const auto& receiver = ZC_ASSERT_NONNULL(methodReceiver);
    const auto& member = facts.members().entries()[memberSlot].value;
    const auto& place = facts.places().entries()[placeSlot].value;
    const auto& root = place.root.variant();
    if (member.node != shape.value || member.memberType != nodeType.value ||
        member.adjustment != zc::none ||
        facts.nodeTypes().entries()[thisTypeSlot].value != receiver.type ||
        place.type != nodeType.value || !place.movable ||
        !root.is<checker::checked::CallableParameterPlaceRoot>() || place.projections.size() != 1 ||
        !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
        place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
            member.member ||
        !typeExists(member.receiverType, checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto rootAuthority = registries.callableParameter(
        root.get<checker::checked::CallableParameterPlaceRoot>().parameter);
    if (rootAuthority == zc::none || ZC_ASSERT_NONNULL(rootAuthority).key() != receiver.key) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto receiverLookup = checkedTypes.get(receiver.type);
    if (!receiverLookup.is<type::SemanticTypeLookup>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
    // A Move receiver parameter is the by-value self nominal; a borrowed
    // receiver is a reference whose referent is the field's receiver type.
    const bool moveReceiverParam = receiverData.is<type::semantic::NominalTypeData>();
    if (moveReceiverParam) {
      if (receiver.type != member.receiverType) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
    } else if (!receiverData.is<type::semantic::ReferenceTypeData>() ||
               receiverData.get<type::semantic::ReferenceTypeData>().referent !=
                   member.receiverType) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    parameterFieldProjection = HirParameterFieldProjectionExpression{
        HirNodeId(),    receiver.key.clone(),    member.receiverType, member.member,
        nodeType.value, HirValueCategory::Place, valueSpanValue};
    if (shape.writesReceiverField) {
      if (!moveReceiverParam && (receiverData.get<type::semantic::ReferenceTypeData>().mutability ==
                                 type::semantic::Mutability::Mutable) != true) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto writeLiteralIndex = facts.literals().indexOf(shape.receiverWriteValue);
      auto writeNodeTypeIndex = facts.nodeTypes().indexOf(shape.receiverWriteValue);
      auto writeStatementSpan = compactRange(tree.node(shape.receiverWriteStatement).range);
      auto writeValueSpan = compactRange(tree.node(shape.receiverWriteValue).range);
      if (writeLiteralIndex == zc::none || writeNodeTypeIndex == zc::none ||
          writeStatementSpan == zc::none || writeValueSpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t writeLiteralSlot = 0;
      size_t writeTypeSlot = 0;
      ZC_IF_SOME(index, writeLiteralIndex) { writeLiteralSlot = index; }
      ZC_IF_SOME(index, writeNodeTypeIndex) { writeTypeSlot = index; }
      const auto& writeLiteral = facts.literals().entries()[writeLiteralSlot].value;
      if (writeLiteral.type != nodeType.value ||
          facts.nodeTypes().entries()[writeTypeSlot].value != nodeType.value ||
          !spanMatches(writeLiteral.sourceSpan, ZC_ASSERT_NONNULL(writeValueSpan))) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      parameterFieldWrite = HirParameterFieldWriteStatement{HirNodeId(),
                                                            receiver.key.clone(),
                                                            member.receiverType,
                                                            member.member,
                                                            nodeType.value,
                                                            HirNodeId(),
                                                            ZC_ASSERT_NONNULL(writeStatementSpan),
                                                            ZC_ASSERT_NONNULL(writeValueSpan)};
      parameterFieldWriteLiteral = writeLiteral.literal.clone();
    }
    // A field READ copies the projected value out through the receiver
    // pointer and is sound for both shared and mutable receivers. The write
    // arm above is the only mutability gate on this shape.
  } else if (shape.returnsReceiverSelfCall) {
    // Shared-receiver self-call: `return this.<method>();` forwards the
    // implicit receiver parameter to a zero-argument method of the same
    // owner. Unlike the owner-local receiver call there is no binding and
    // no aggregate; the receiver is a header parameter and the adjustment
    // is a shared reborrow rather than a fresh borrow temporary.
    const ast::NodeId callNode = shape.value;
    const ast::NodeId calleeNode(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList selfTypeArguments{
        tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsFirstWord],
        tree.node(callNode).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList selfArguments{
        tree.node(callNode).payload.words[ast::kCallExpressionArgsFirstWord],
        tree.node(callNode).payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(calleeNode) ||
        tree.node(calleeNode).kind != ast::SyntaxKind::MemberExpression ||
        static_cast<ast::MemberAccessKind>(
            tree.node(calleeNode).payload.words[ast::kMemberExpressionAccessWord]) !=
            ast::MemberAccessKind::Dot ||
        !tree.contains(selfTypeArguments) || !selfTypeArguments.empty() ||
        !tree.contains(selfArguments) || !selfArguments.empty()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const ast::NodeId selfNode(
        tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
    auto thisTypeIndex = facts.nodeTypes().indexOf(selfNode);
    auto memberIndex = facts.members().indexOf(calleeNode);
    auto checkedCallIndex = facts.calls().indexOf(callNode);
    auto callKey = checkedNodeKey(tree, callNode);
    auto callSpan = compactRange(tree.node(callNode).range);
    auto dispatchIndex =
        callKey == zc::none ? zc::none : findDispatchFact(ZC_ASSERT_NONNULL(callKey));
    if (!tree.contains(selfNode) || tree.node(selfNode).kind != ast::SyntaxKind::ThisExpr ||
        thisTypeIndex == zc::none || memberIndex == zc::none || checkedCallIndex == zc::none ||
        callKey == zc::none || dispatchIndex == zc::none || callSpan == zc::none ||
        methodReceiver == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t thisTypeSlot = 0;
    size_t memberSlot = 0;
    size_t checkedCallSlot = 0;
    size_t dispatchSlot = 0;
    ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
    ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
    const auto& receiver = ZC_ASSERT_NONNULL(methodReceiver);
    const auto& member = facts.members().entries()[memberSlot].value;
    const auto& invocation = facts.calls().entries()[checkedCallSlot].value.invocation;
    const auto& selected = invocation.selected.variant();
    const auto& dispatch = dispatchRows[dispatchSlot];
    const auto& target = dispatch.fact.target.variant();
    const auto& transform = dispatch.fact.resultTransform.variant();
    bool dispatchOwnerMatches = false;
    ZC_IF_SOME(owner, dispatch.owner) { dispatchOwnerMatches = owner == definition.definition; }
    // A self-call resolves to either a concrete method or a devirtualized
    // impl method; both lower through the same direct-call carrier.
    const auto selfSelectedMethod = [&]() -> identity::DefId {
      if (selected.is<checker::checked::ConcreteMethodCallable>()) {
        return selected.get<checker::checked::ConcreteMethodCallable>().method;
      }
      return selected.get<checker::checked::ImplMethodCallable>().method;
    };
    const auto selfTargetMethod = [&]() -> identity::DefId {
      if (target.is<checker::dispatch::ConcreteMethodTarget>()) {
        return target.get<checker::dispatch::ConcreteMethodTarget>().method;
      }
      return target.get<checker::dispatch::ImplMethodTarget>().method;
    };
    if (facts.nodeTypes().entries()[thisTypeSlot].value != receiver.type ||
        !(selected.is<checker::checked::ConcreteMethodCallable>() ||
          selected.is<checker::checked::ImplMethodCallable>()) ||
        selfSelectedMethod() != member.member ||
        !(target.is<checker::dispatch::ConcreteMethodTarget>() ||
          target.is<checker::dispatch::ImplMethodTarget>()) ||
        selfTargetMethod() != member.member ||
        !transform.is<checker::dispatch::IdentityResultTransform>() || member.node != calleeNode ||
        member.receiverType != receiver.type || member.memberType != invocation.calleeType ||
        member.adjustment != zc::none || invocation.successType != nodeType.value ||
        invocation.resultType != nodeType.value || invocation.arguments.size() != 0 ||
        invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
        invocation.raises != zc::none || !dispatchOwnerMatches ||
        dispatch.fact.receiver == zc::none || dispatch.fact.arguments.size() != 0 ||
        dispatch.fact.successType != nodeType.value || dispatch.fact.resultType != nodeType.value ||
        dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
        dispatch.fact.raises != zc::none ||
        !spanMatches(facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                     ZC_ASSERT_NONNULL(callSpan)) ||
        !spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    ZC_IF_SOME(callReceiver, invocation.receiver) {
      ZC_IF_SOME(mode, invocation.receiverMode) {
        ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
          if (callReceiver.sourceNode != selfNode || callReceiver.sourceType != receiver.type ||
              callReceiver.parameterType != receiver.type || callReceiver.adjustment != zc::none ||
              mode != checker::checked::ReceiverMode::Shared ||
              adjustment.source != receiver.type || adjustment.destination != receiver.type ||
              adjustment.steps.size() != 1 ||
              adjustment.steps[0] != checker::checked::ReceiverAdjustmentStep::ReborrowShared) {
            return rejectHirCapability<HirModuleCandidate>(
                definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
                sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
          }
          zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
          steps.add(checker::checked::ReceiverAdjustmentStep::ReborrowShared);
          zc::Vector<HirDirectCallArgument> callArguments;
          receiverSelfCall = HirReceiverCallExpression{HirNodeId(),
                                                       HirNodeId(),
                                                       member.member,
                                                       invocation.calleeType,
                                                       receiver.type,
                                                       receiver.type,
                                                       mode,
                                                       zc::mv(steps),
                                                       invocation.resultType,
                                                       zc::mv(callArguments),
                                                       ZC_ASSERT_NONNULL(callSpan),
                                                       zc::Maybe<identity::DefId>()};
        }
      }
    }
    if (receiverSelfCall == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
  } else if (shape.returnsReceiverFieldArithmetic) {
    // Receiver-field arithmetic: `return this.<field> OP <literal>;`
    // (or the mirrored operand order). The binary result type is the field
    // type. The field operand reuses the receiver-field projection facts;
    // the literal operand consumes its checked literal fact and the binary
    // its checked primitive-arithmetic call fact. Both shared and mutable
    // receivers are admitted: the body only reads the field, so the
    // receiver mutability does not affect the arithmetic lowering.
    const bool fieldIsLeft = !shape.comparisonLeftIsLiteral;
    const ast::NodeId fieldNode = fieldIsLeft ? shape.comparisonLeft : shape.comparisonRight;
    const ast::NodeId literalNode = fieldIsLeft ? shape.comparisonRight : shape.comparisonLeft;
    const ast::NodeId fieldObject(
        tree.node(fieldNode).payload.words[ast::kMemberExpressionObjectWord]);
    auto thisTypeIndex = facts.nodeTypes().indexOf(fieldObject);
    auto memberIndex = facts.members().indexOf(fieldNode);
    auto placeIndex = facts.places().indexOf(fieldNode);
    auto binaryCallIndex = facts.calls().indexOf(shape.value);
    auto literalIndex = facts.literals().indexOf(literalNode);
    auto literalTypeIndex = facts.nodeTypes().indexOf(literalNode);
    auto fieldSpan = compactRange(tree.node(fieldNode).range);
    auto literalSpan = compactRange(tree.node(literalNode).range);
    if (thisTypeIndex == zc::none || memberIndex == zc::none || placeIndex == zc::none ||
        binaryCallIndex == zc::none || literalIndex == zc::none || literalTypeIndex == zc::none ||
        fieldSpan == zc::none || literalSpan == zc::none || methodReceiver == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t thisTypeSlot = 0;
    size_t memberSlot = 0;
    size_t placeSlot = 0;
    size_t binaryCallSlot = 0;
    size_t literalSlot = 0;
    size_t literalTypeSlot = 0;
    ZC_IF_SOME(index, thisTypeIndex) { thisTypeSlot = index; }
    ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
    ZC_IF_SOME(index, placeIndex) { placeSlot = index; }
    ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    ZC_IF_SOME(index, literalTypeIndex) { literalTypeSlot = index; }
    const auto& receiver = ZC_ASSERT_NONNULL(methodReceiver);
    const auto& member = facts.members().entries()[memberSlot].value;
    const auto& place = facts.places().entries()[placeSlot].value;
    const auto& root = place.root.variant();
    const auto& literalFact = facts.literals().entries()[literalSlot].value;
    const auto& binaryCallFact = facts.calls().entries()[binaryCallSlot].value;
    const auto& binaryCall = binaryCallFact.invocation;
    const auto& binarySelected = binaryCall.selected.variant();
    const auto operation =
        binarySelected.is<checker::checked::PrimitiveCallable>()
            ? zc::Maybe<checker::PrimitiveOperation>(
                  binarySelected.get<checker::checked::PrimitiveCallable>().operation)
            : zc::Maybe<checker::PrimitiveOperation>(zc::none);
    bool operationIsArithmetic = false;
    ZC_IF_SOME(op, operation) { operationIsArithmetic = isScalarArithmeticOperation(op); }
    if (member.node != fieldNode || member.memberType != nodeType.value ||
        member.adjustment != zc::none ||
        facts.nodeTypes().entries()[thisTypeSlot].value != receiver.type ||
        place.type != nodeType.value || !place.movable ||
        !root.is<checker::checked::CallableParameterPlaceRoot>() || place.projections.size() != 1 ||
        !place.projections[0].variant().is<checker::checked::FieldProjection>() ||
        place.projections[0].variant().get<checker::checked::FieldProjection>().field !=
            member.member ||
        !typeExists(member.receiverType, checkedTypes) || literalFact.node != literalNode ||
        literalFact.type != nodeType.value ||
        facts.nodeTypes().entries()[literalTypeSlot].value != nodeType.value ||
        binaryCallFact.node != shape.value || !operationIsArithmetic ||
        binaryCall.calleeType != nodeType.value || binaryCall.receiver != zc::none ||
        binaryCall.receiverMode != zc::none || binaryCall.receiverAdjustment != zc::none ||
        binaryCall.arguments.size() != 2 ||
        binaryCall.arguments[0].sourceNode != shape.comparisonLeft ||
        binaryCall.arguments[0].sourceType != nodeType.value ||
        binaryCall.arguments[1].sourceNode != shape.comparisonRight ||
        binaryCall.arguments[1].sourceType != nodeType.value ||
        binaryCall.successType != nodeType.value || binaryCall.resultType != nodeType.value ||
        binaryCall.substitutions != zc::none || binaryCall.witnesses != zc::none ||
        binaryCall.raises != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto rootAuthority = registries.callableParameter(
        root.get<checker::checked::CallableParameterPlaceRoot>().parameter);
    if (rootAuthority == zc::none || ZC_ASSERT_NONNULL(rootAuthority).key() != receiver.key) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto receiverLookup = checkedTypes.get(receiver.type);
    if (!receiverLookup.is<type::SemanticTypeLookup>() ||
        !receiverLookup.get<type::SemanticTypeLookup>()
             .data()
             .is<type::semantic::ReferenceTypeData>() ||
        receiverLookup.get<type::SemanticTypeLookup>()
                .data()
                .get<type::semantic::ReferenceTypeData>()
                .referent != member.receiverType) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    auto fieldProjection = HirParameterFieldProjectionExpression{
        HirNodeId(),    receiver.key.clone(),    member.receiverType,         member.member,
        nodeType.value, HirValueCategory::Place, ZC_ASSERT_NONNULL(fieldSpan)};
    receiverFieldArithmetic = PendingReceiverFieldArithmetic{zc::mv(fieldProjection),
                                                             literalFact.literal.clone(),
                                                             nodeType.value,
                                                             ZC_ASSERT_NONNULL(operation),
                                                             ZC_ASSERT_NONNULL(literalSpan),
                                                             ZC_ASSERT_NONNULL(fieldSpan),
                                                             valueSpanValue,
                                                             fieldIsLeft,
                                                             fieldNode,
                                                             literalNode,
                                                             shape.value};
  }
  if (!shape.returnsLocalBorrow &&
      tree.node(shape.value).kind == ast::SyntaxKind::UnaryExpression &&
      (static_cast<ast::UnaryOperatorKind>(
           tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]) ==
           ast::UnaryOperatorKind::Ref ||
       static_cast<ast::UnaryOperatorKind>(
           tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]) ==
           ast::UnaryOperatorKind::RefMut)) {
    const ast::NodeId dereference(
        tree.node(shape.value).payload.words[ast::kUnaryExpressionOperandWord]);
    if (!tree.contains(dereference) ||
        tree.node(dereference).kind != ast::SyntaxKind::UnaryExpression ||
        static_cast<ast::UnaryOperatorKind>(
            tree.node(dereference).payload.words[ast::kUnaryExpressionOpWord]) !=
            ast::UnaryOperatorKind::Deref) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    const ast::NodeId parameter(
        tree.node(dereference).payload.words[ast::kUnaryExpressionOperandWord]);
    auto parameterTypeIndex = facts.nodeTypes().indexOf(parameter);
    auto dereferenceTypeIndex = facts.nodeTypes().indexOf(dereference);
    auto parameterHandle = resolvedCallableParameter(bound.bindings(), parameter);
    zc::Maybe<HirLocalId> sourceAlias;
    if (parameterHandle == zc::none && shape.returnsLocalReborrow) {
      auto alias = resolvedOwnerLocal(bound.bindings(), parameter);
      auto localRoot = resolvedOwnerLocal(bound.bindings(), shape.localReference);
      if (alias == zc::none || localRoot == zc::none || local == zc::none ||
          shape.localInitializer == zc::none ||
          ZC_ASSERT_NONNULL(alias) != ZC_ASSERT_NONNULL(localRoot)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      ZC_IF_SOME(initializer, shape.localInitializer) {
        parameterHandle = resolvedCallableParameter(bound.bindings(), initializer);
      }
      if (parameterHandle == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      sourceAlias = HirLocalId();
    }
    if (!tree.contains(parameter) || tree.node(parameter).kind != ast::SyntaxKind::IdentExpr ||
        parameterTypeIndex == zc::none || dereferenceTypeIndex == zc::none ||
        parameterHandle == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t parameterTypeSlot = 0;
    size_t dereferenceTypeSlot = 0;
    ZC_IF_SOME(index, parameterTypeIndex) { parameterTypeSlot = index; }
    ZC_IF_SOME(index, dereferenceTypeIndex) { dereferenceTypeSlot = index; }
    const auto sourceType = facts.nodeTypes().entries()[parameterTypeSlot].value;
    const auto referentType = facts.nodeTypes().entries()[dereferenceTypeSlot].value;
    const auto operation = static_cast<ast::UnaryOperatorKind>(
        tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]);
    const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                        ? type::semantic::Mutability::Const
                                        : type::semantic::Mutability::Mutable;
    auto typeLookup = checkedTypes.get(sourceType);
    if (!typeLookup.is<type::SemanticTypeLookup>() ||
        !typeLookup.get<type::SemanticTypeLookup>()
             .data()
             .is<type::semantic::ReferenceTypeData>() ||
        typeLookup.get<type::SemanticTypeLookup>()
                .data()
                .get<type::semantic::ReferenceTypeData>()
                .mutability != expectedMutability ||
        typeLookup.get<type::SemanticTypeLookup>()
                .data()
                .get<type::semantic::ReferenceTypeData>()
                .referent != referentType ||
        sourceType != nodeType.value) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    ZC_IF_SOME(handle, parameterHandle) {
      auto authority = registries.callableParameter(handle);
      if (authority == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key() && candidate.type == sourceType) { matches = true; }
        }
        if (!matches) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        if (sourceAlias != zc::none) {
          ast::NodeId initializer;
          ZC_IF_SOME(value, shape.localInitializer) { initializer = value; }
          auto initializerTypeIndex = facts.nodeTypes().indexOf(initializer);
          auto initializerSpan = compactRange(tree.node(initializer).range);
          if (initializerTypeIndex == zc::none || initializerSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t initializerTypeSlot = 0;
          ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
          if (facts.nodeTypes().entries()[initializerTypeSlot].value != sourceType) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          parameterReference = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                               sourceType, HirValueCategory::Place,
                                                               ZC_ASSERT_NONNULL(initializerSpan)};
        }
        parameterReborrow = HirParameterReborrowExpression{
            HirNodeId(),    entry.key().clone(), zc::mv(sourceAlias), sourceType,
            nodeType.value, expectedMutability,  valueSpanValue};
      }
    }
  }
  if (shape.returnsLocalBorrow) {
    auto sourceTypeIndex = facts.nodeTypes().indexOf(shape.localReference);
    if (sourceTypeIndex == zc::none || local == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    size_t sourceTypeSlot = 0;
    ZC_IF_SOME(index, sourceTypeIndex) { sourceTypeSlot = index; }
    const auto sourceType = facts.nodeTypes().entries()[sourceTypeSlot].value;
    const auto operation = static_cast<ast::UnaryOperatorKind>(
        tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]);
    const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                        ? type::semantic::Mutability::Const
                                        : type::semantic::Mutability::Mutable;
    auto borrowTypeLookup = checkedTypes.get(nodeType.value);
    if (!borrowTypeLookup.is<type::SemanticTypeLookup>() ||
        !borrowTypeLookup.get<type::SemanticTypeLookup>()
             .data()
             .is<type::semantic::ReferenceTypeData>() ||
        borrowTypeLookup.get<type::SemanticTypeLookup>()
                .data()
                .get<type::semantic::ReferenceTypeData>()
                .mutability != expectedMutability ||
        borrowTypeLookup.get<type::SemanticTypeLookup>()
                .data()
                .get<type::semantic::ReferenceTypeData>()
                .referent != sourceType ||
        ZC_ASSERT_NONNULL(local).type != sourceType) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    localBorrow = HirLocalBorrowExpression{HirNodeId(),    HirLocalId(),       sourceType,
                                           nodeType.value, expectedMutability, valueSpanValue};
  }
  ast::NodeId callNode = shape.value;
  if (!shape.returnsReceiverCall && !shape.returnsDirectAggregateCall &&
      !shape.returnsDirectScalarLocalCall && !shape.returnsDirectExistentialCall) {
    ZC_IF_SOME(initializer, shape.localInitializer) { callNode = initializer; }
  }
  if (!tree.contains(callNode)) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }
  // The receiver self-call branch already assembles its call record from
  // the implicit header receiver; it must not re-enter the owner-local call
  // machinery below. An enum tuple-variant construction has no Call fact
  // (the constructor is not invoked); its aggregate is already built above,
  // so it skips the call machinery as well.
  if (!shape.returnsReceiverSelfCall && !isEnumConstructionCall(tree, callNode) &&
      tree.node(callNode).kind == ast::SyntaxKind::CallExpression) {
    const auto& sourceCall = tree.node(callNode);
    auto callSpan = compactRange(sourceCall.range);
    const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList typeArguments{
        sourceCall.payload.words[ast::kCallExpressionTypeArgsFirstWord],
        sourceCall.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList arguments{sourceCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                  sourceCall.payload.words[ast::kCallExpressionArgsSizeWord]};
    auto calleeTypeIndex = facts.nodeTypes().indexOf(calleeNode);
    auto checkedCallIndex = facts.calls().indexOf(callNode);
    auto callKey = checkedNodeKey(tree, callNode);
    // RFC 0066 step-6 B2: the checker admits a Move-receiver self call,
    // but the HIR builder lowers only a narrow by-value carrier: a Move
    // call whose receiver is an initialized owner local consumed as the
    // direct value of a return. That shape branches through the receiver
    // materialization below carrying one MoveValue step. Every other Move
    // position (an uninitialized local, a discarded statement, a
    // parameter receiver) has no Move carrier and fails closed here as a
    // capability drain (ZOM4099) instead of collapsing into an
    // InvalidFact invariant in the borrowed-reference rails.
    ZC_IF_SOME(callSlot, checkedCallIndex) {
      const auto& moveInvocation = facts.calls().entries()[callSlot].value.invocation;
      if (moveInvocation.receiverMode != zc::none &&
          ZC_ASSERT_NONNULL(moveInvocation.receiverMode) == checker::checked::ReceiverMode::Move &&
          !(shape.returnsReceiverCall && shape.localInitializer != zc::none)) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
      }
    }
    if (shape.returnsReceiverCall || shape.returnsParameterReceiverCall) {
      if (!shape.returnsParameterReceiverCall) {
        const ast::NodeId receiverNode(
            tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
        auto receiverTypeIndex = facts.nodeTypes().indexOf(receiverNode);
        auto memberIndex = facts.members().indexOf(calleeNode);
        auto receiverBinding = resolvedOwnerLocal(bound.bindings(), receiverNode);
        auto dispatchIndex = findDispatchFact(ZC_ASSERT_NONNULL(callKey));
        // A devirtualized-erase local carries the concrete type as its
        // initializer type, while the receiver IdentExpr reads the erased
        // `dyn Interface` type. The type-match guard below verifies
        // local-vs-receiver type identity for ordinary receiver calls; skip
        // it for devirtualized erases where the two types differ by design.
        bool devirtualizedErase = false;
        ZC_IF_SOME(initializer, shape.localInitializer) {
          for (const auto& erased : devirtualizedEraseInitializers) {
            if (erased == initializer) {
              devirtualizedErase = true;
              break;
            }
          }
        }
        if (!tree.contains(calleeNode) ||
            tree.node(calleeNode).kind != ast::SyntaxKind::MemberExpression ||
            static_cast<ast::MemberAccessKind>(
                tree.node(calleeNode).payload.words[ast::kMemberExpressionAccessWord]) !=
                ast::MemberAccessKind::Dot ||
            !tree.contains(receiverNode) ||
            tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
            receiverTypeIndex == zc::none || memberIndex == zc::none ||
            receiverBinding == zc::none || calleeTypeIndex == zc::none ||
            checkedCallIndex == zc::none || callKey == zc::none || dispatchIndex == zc::none ||
            callSpan == zc::none || local == zc::none ||
            (!devirtualizedErase &&
             ZC_ASSERT_NONNULL(local).type !=
                 facts.nodeTypes().entries()[ZC_ASSERT_NONNULL(receiverTypeIndex)].value)) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t receiverTypeSlot = 0;
        size_t memberSlot = 0;
        size_t calleeTypeSlot = 0;
        size_t checkedCallSlot = 0;
        size_t dispatchSlot = 0;
        ZC_IF_SOME(index, receiverTypeIndex) { receiverTypeSlot = index; }
        ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
        ZC_IF_SOME(index, calleeTypeIndex) { calleeTypeSlot = index; }
        ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
        ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
        const auto& member = facts.members().entries()[memberSlot].value;
        const auto& invocation = facts.calls().entries()[checkedCallSlot].value.invocation;
        const auto& selected = invocation.selected.variant();
        const auto& dispatch = dispatchRows[dispatchSlot];
        const auto& target = dispatch.fact.target.variant();
        const auto& transform = dispatch.fact.resultTransform.variant();
        // A receiver call selects either an inherent method
        // (ConcreteMethodCallable) or a devirtualized impl method
        // (ImplMethodCallable). Both lower through the same direct-call
        // carrier; only the method definition is needed.
        const auto selectedMethod = [&]() -> identity::DefId {
          if (selected.is<checker::checked::ConcreteMethodCallable>()) {
            return selected.get<checker::checked::ConcreteMethodCallable>().method;
          }
          if (selected.is<checker::checked::DynMethodCallable>()) {
            return selected.get<checker::checked::DynMethodCallable>().method;
          }
          return selected.get<checker::checked::ImplMethodCallable>().method;
        };
        const auto targetMethod = [&]() -> identity::DefId {
          if (target.is<checker::dispatch::ConcreteMethodTarget>()) {
            return target.get<checker::dispatch::ConcreteMethodTarget>().method;
          }
          if (target.is<checker::dispatch::DynMethodTarget>()) {
            return target.get<checker::dispatch::DynMethodTarget>().method;
          }
          return target.get<checker::dispatch::ImplMethodTarget>().method;
        };
        // A live-erase receiver carries the existential type rather than the
        // concrete type, so the same type-identity guards that
        // devirtualizedErase skips must also be skipped here.
        const bool liveErase = selected.is<checker::checked::DynMethodCallable>();
        const bool erasedReceiver = devirtualizedErase || liveErase;
        bool dispatchOwnerMatches = false;
        ZC_IF_SOME(owner, dispatch.owner) { dispatchOwnerMatches = owner == definition.definition; }
        if (!(selected.is<checker::checked::ConcreteMethodCallable>() ||
              selected.is<checker::checked::ImplMethodCallable>() ||
              selected.is<checker::checked::DynMethodCallable>()) ||
            !(target.is<checker::dispatch::ConcreteMethodTarget>() ||
              target.is<checker::dispatch::ImplMethodTarget>() ||
              target.is<checker::dispatch::DynMethodTarget>()) ||
            !transform.is<checker::dispatch::IdentityResultTransform>() ||
            selectedMethod() != member.member || targetMethod() != member.member ||
            member.node != calleeNode ||
            (!erasedReceiver &&
             member.receiverType != facts.nodeTypes().entries()[receiverTypeSlot].value) ||
            member.memberType != facts.nodeTypes().entries()[calleeTypeSlot].value ||
            member.adjustment != zc::none || invocation.calleeType != member.memberType ||
            invocation.successType != nodeType.value || invocation.resultType != nodeType.value ||
            invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
            invocation.receiverAdjustment == zc::none ||
            invocation.arguments.size() != arguments.size || invocation.substitutions != zc::none ||
            invocation.witnesses != zc::none || invocation.raises != zc::none ||
            !dispatchOwnerMatches || dispatch.fact.receiver == zc::none ||
            dispatch.fact.arguments.size() != arguments.size ||
            dispatch.fact.successType != nodeType.value ||
            dispatch.fact.resultType != nodeType.value || dispatch.fact.substitutions != zc::none ||
            dispatch.fact.witnesses != zc::none || dispatch.fact.raises != zc::none ||
            !spanMatches(facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                         ZC_ASSERT_NONNULL(callSpan)) ||
            !spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        ZC_IF_SOME(receiver, invocation.receiver) {
          ZC_IF_SOME(mode, invocation.receiverMode) {
            ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
              if (mode == checker::checked::ReceiverMode::Move) {
                // RFC 0066 step-6 B2: a Move receiver is consumed by
                // value, so the parameter is the ground nominal itself
                // rather than a borrowed reference. The early guard
                // admits only an inherent method on an initialized owner
                // local; every other Move position drained before
                // reaching this block. The keystone carrier takes no
                // explicit call arguments, so an argument-bearing Move
                // call stays on the capability drain.
                if (!selected.is<checker::checked::ConcreteMethodCallable>() ||
                    !arguments.empty()) {
                  return rejectHirCapability<HirModuleCandidate>(
                      definition.definition, registries,
                      ir::IrFailureKind::UnsupportedSourceConstruct,
                      sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
                }
                if (receiver.sourceNode != receiverNode ||
                    (!erasedReceiver &&
                     receiver.sourceType != facts.nodeTypes().entries()[receiverTypeSlot].value) ||
                    receiver.adjustment != zc::none || adjustment.source != receiver.sourceType ||
                    adjustment.destination != receiver.parameterType ||
                    adjustment.steps.size() != 1 ||
                    adjustment.steps[0] != checker::checked::ReceiverAdjustmentStep::MoveValue) {
                  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                       ir::IrFailureKind::InvalidFact, module,
                                                       registries, ordinal + 2);
                }
                auto moveParameter = checkedTypes.get(receiver.parameterType);
                if (!moveParameter.is<type::SemanticTypeLookup>() ||
                    !moveParameter.get<type::SemanticTypeLookup>()
                         .data()
                         .is<type::semantic::NominalTypeData>() ||
                    receiver.parameterType != receiver.sourceType) {
                  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                       ir::IrFailureKind::InvalidFact, module,
                                                       registries, ordinal + 2);
                }
                zc::Vector<checker::checked::ReceiverAdjustmentStep> moveSteps;
                moveSteps.add(checker::checked::ReceiverAdjustmentStep::MoveValue);
                zc::Vector<HirDirectCallArgument> moveArguments;
                receiverCall = HirReceiverCallExpression{HirNodeId(),
                                                         HirNodeId(),
                                                         member.member,
                                                         invocation.calleeType,
                                                         receiver.sourceType,
                                                         receiver.parameterType,
                                                         mode,
                                                         zc::mv(moveSteps),
                                                         invocation.resultType,
                                                         zc::mv(moveArguments),
                                                         ZC_ASSERT_NONNULL(callSpan),
                                                         zc::Maybe<identity::DefId>()};
              } else {
                // Both receiver modes lower through the same carrier: a
                // shared call borrows a shared reference into the receiver
                // temporary and leaves it unactivated; a mutable call borrows
                // a mutable reference and activates the temporary.
                const bool sharedCall = mode == checker::checked::ReceiverMode::Shared;
                const auto expectedMutability = sharedCall ? type::semantic::Mutability::Const
                                                           : type::semantic::Mutability::Mutable;
                const auto expectedMode = sharedCall ? checker::checked::ReceiverMode::Shared
                                                     : checker::checked::ReceiverMode::Mutable;
                const auto expectedStep =
                    sharedCall ? checker::checked::ReceiverAdjustmentStep::BorrowShared
                               : checker::checked::ReceiverAdjustmentStep::BorrowMutable;
                if (mode != checker::checked::ReceiverMode::Shared &&
                    mode != checker::checked::ReceiverMode::Mutable) {
                  return rejectHirCapability<HirModuleCandidate>(
                      definition.definition, registries,
                      ir::IrFailureKind::UnsupportedSourceConstruct,
                      sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
                }
                auto receiverParameter = checkedTypes.get(receiver.parameterType);
                if (!receiverParameter.is<type::SemanticTypeLookup>() ||
                    !receiverParameter.get<type::SemanticTypeLookup>()
                         .data()
                         .is<type::semantic::ReferenceTypeData>() ||
                    receiverParameter.get<type::SemanticTypeLookup>()
                            .data()
                            .get<type::semantic::ReferenceTypeData>()
                            .mutability != expectedMutability ||
                    (!erasedReceiver && receiverParameter.get<type::SemanticTypeLookup>()
                                                .data()
                                                .get<type::semantic::ReferenceTypeData>()
                                                .referent != receiver.sourceType)) {
                  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                       ir::IrFailureKind::InvalidFact, module,
                                                       registries, ordinal + 2);
                }
                if (receiver.sourceNode != receiverNode ||
                    (!erasedReceiver &&
                     receiver.sourceType != facts.nodeTypes().entries()[receiverTypeSlot].value) ||
                    receiver.adjustment != zc::none || mode != expectedMode ||
                    adjustment.source != receiver.sourceType ||
                    adjustment.destination != receiver.parameterType ||
                    adjustment.steps.size() != 1 || adjustment.steps[0] != expectedStep) {
                  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                       ir::IrFailureKind::InvalidFact, module,
                                                       registries, ordinal + 2);
                }
                zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
                steps.add(expectedStep);
                zc::Vector<HirDirectCallArgument> callArguments;
                const auto argumentNodes = tree.list(arguments);
                for (size_t index = 0; index < argumentNodes.size(); ++index) {
                  const auto argument = argumentNodes[index];
                  auto argumentTypeIndex = facts.nodeTypes().indexOf(argument);
                  auto literalIndex = facts.literals().indexOf(argument);
                  auto argumentSpan = compactRange(tree.node(argument).range);
                  // A field-projection argument on the receiver local
                  // (`cell.echo(cell.value)`) lowers through a local+field
                  // carrier rather than a literal constant. The two `cell`
                  // identifiers are distinct AST nodes, so the match is by
                  // owner-local binding, not by NodeId.
                  const ast::NodeId argumentObject(
                      tree.node(argument).payload.words[ast::kMemberExpressionObjectWord]);
                  const bool isReceiverFieldArgument =
                      tree.contains(argument) &&
                      tree.node(argument).kind == ast::SyntaxKind::MemberExpression &&
                      resolvedOwnerLocal(bound.bindings(), argumentObject) == receiverBinding;
                  if (isReceiverFieldArgument) {
                    auto argumentMemberIndex = facts.members().indexOf(argument);
                    if (argumentTypeIndex == zc::none || argumentMemberIndex == zc::none ||
                        argumentSpan == zc::none) {
                      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                           ir::IrFailureKind::MissingRequiredFact,
                                                           module, registries, ordinal + 2);
                    }
                    size_t argumentTypeSlot = 0;
                    size_t argumentMemberSlot = 0;
                    ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
                    ZC_IF_SOME(value, argumentMemberIndex) { argumentMemberSlot = value; }
                    const auto argumentType = facts.nodeTypes().entries()[argumentTypeSlot].value;
                    const auto& argumentMember =
                        facts.members().entries()[argumentMemberSlot].value;
                    const auto& checkedArgument = invocation.arguments[index];
                    if (checkedArgument.sourceNode != argument ||
                        checkedArgument.sourceType != argumentType ||
                        checkedArgument.parameterType != argumentType ||
                        checkedArgument.adjustment != zc::none || argumentMember.node != argument ||
                        argumentMember.memberType != argumentType ||
                        argumentMember.receiverType != receiver.sourceType ||
                        argumentMember.adjustment != zc::none) {
                      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                           ir::IrFailureKind::InvalidFact, module,
                                                           registries, ordinal + 2);
                    }
                    zc::Maybe<checker::checked::CanonicalConstValue> noValue;
                    zc::Maybe<identity::CallableParameterKey> noParameter;
                    zc::Maybe<HirLocalId> receiverLocal = hirLocalId(1);
                    callArguments.add(HirDirectCallArgument{
                        argumentType, zc::mv(noValue), zc::mv(noParameter), zc::mv(receiverLocal),
                        argumentMember.member, zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
                    continue;
                  }
                  // A field-comparison argument on the receiver local
                  // (`cell.compare(cell.value > 0)`) lowers through a
                  // local+field+operator+literal carrier: the caller computes
                  // the comparison at runtime and passes the bool result.
                  if (tree.contains(argument) &&
                      tree.node(argument).kind == ast::SyntaxKind::BinaryExpr) {
                    const auto syntaxOp = static_cast<ast::BinaryOperatorKind>(
                        tree.node(argument).payload.words[ast::kBinaryExprOpWord]);
                    auto operatorKind = checker::OperatorKind::fromBinary(syntaxOp);
                    if (operatorKind != zc::none) {
                      const auto& variant = ZC_ASSERT_NONNULL(operatorKind).variant();
                      if (variant.is<checker::PrimitiveOperation>()) {
                        const auto operation = variant.get<checker::PrimitiveOperation>();
                        if (operation == checker::PrimitiveOperation::Eq ||
                            operation == checker::PrimitiveOperation::Ne ||
                            operation == checker::PrimitiveOperation::Lt ||
                            operation == checker::PrimitiveOperation::Le ||
                            operation == checker::PrimitiveOperation::Gt ||
                            operation == checker::PrimitiveOperation::Ge) {
                          const ast::NodeId left(
                              tree.node(argument).payload.words[ast::kBinaryExprLhsWord]);
                          const ast::NodeId right(
                              tree.node(argument).payload.words[ast::kBinaryExprRhsWord]);
                          if (tree.contains(left) && tree.contains(right)) {
                            auto isReceiverField = [&](ast::NodeId operand) {
                              if (!tree.contains(operand) ||
                                  tree.node(operand).kind != ast::SyntaxKind::MemberExpression) {
                                return false;
                              }
                              const ast::NodeId fieldObject(
                                  tree.node(operand)
                                      .payload.words[ast::kMemberExpressionObjectWord]);
                              return resolvedOwnerLocal(bound.bindings(), fieldObject) ==
                                     receiverBinding;
                            };
                            const bool leftField = isReceiverField(left);
                            const bool rightField = isReceiverField(right);
                            if (leftField != rightField) {
                              const ast::NodeId fieldOperand = leftField ? left : right;
                              const ast::NodeId literalOperand = leftField ? right : left;
                              if (isScalarLiteral(tree.node(literalOperand).kind)) {
                                auto argumentMemberIndex = facts.members().indexOf(fieldOperand);
                                auto comparisonLiteralIndex =
                                    facts.literals().indexOf(literalOperand);
                                if (argumentTypeIndex != zc::none &&
                                    argumentMemberIndex != zc::none &&
                                    comparisonLiteralIndex != zc::none &&
                                    argumentSpan != zc::none) {
                                  size_t argumentTypeSlot = 0;
                                  size_t argumentMemberSlot = 0;
                                  size_t comparisonLiteralSlot = 0;
                                  ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
                                  ZC_IF_SOME(value, argumentMemberIndex) {
                                    argumentMemberSlot = value;
                                  }
                                  ZC_IF_SOME(value, comparisonLiteralIndex) {
                                    comparisonLiteralSlot = value;
                                  }
                                  const auto comparisonType =
                                      facts.nodeTypes().entries()[argumentTypeSlot].value;
                                  const auto& comparisonMember =
                                      facts.members().entries()[argumentMemberSlot].value;
                                  const auto& comparisonLiteral =
                                      facts.literals().entries()[comparisonLiteralSlot].value;
                                  const auto& checkedArgument = invocation.arguments[index];
                                  if (checkedArgument.sourceNode == argument &&
                                      checkedArgument.sourceType == comparisonType &&
                                      checkedArgument.parameterType == comparisonType &&
                                      checkedArgument.adjustment == zc::none &&
                                      comparisonMember.node == fieldOperand &&
                                      comparisonMember.receiverType == receiver.sourceType &&
                                      comparisonMember.adjustment == zc::none &&
                                      comparisonMember.memberType == comparisonLiteral.type &&
                                      comparisonLiteral.node == literalOperand) {
                                    zc::Maybe<identity::CallableParameterKey> noParameter;
                                    zc::Maybe<HirLocalId> receiverLocal = hirLocalId(1);
                                    callArguments.add(HirDirectCallArgument{
                                        comparisonType, comparisonLiteral.literal.clone(),
                                        zc::mv(noParameter), zc::mv(receiverLocal),
                                        comparisonMember.member,
                                        leftField ? operation : reverseComparison(operation),
                                        ZC_ASSERT_NONNULL(argumentSpan),
                                        comparisonMember.memberType});
                                    continue;
                                  }
                                }
                              }
                            }
                          }
                        }
                      }
                    }
                  }
                  if (!tree.contains(argument) || !isScalarLiteral(tree.node(argument).kind) ||
                      argumentTypeIndex == zc::none || literalIndex == zc::none ||
                      argumentSpan == zc::none) {
                    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                         ir::IrFailureKind::MissingRequiredFact,
                                                         module, registries, ordinal + 2);
                  }
                  size_t argumentTypeSlot = 0;
                  size_t literalSlot = 0;
                  ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
                  ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
                  const auto argumentType = facts.nodeTypes().entries()[argumentTypeSlot].value;
                  const auto& checkedArgument = invocation.arguments[index];
                  const auto& literal = facts.literals().entries()[literalSlot].value;
                  if (checkedArgument.sourceNode != argument ||
                      checkedArgument.sourceType != argumentType ||
                      checkedArgument.parameterType != argumentType ||
                      checkedArgument.adjustment != zc::none || literal.node != argument ||
                      literal.type != argumentType ||
                      !spanMatches(literal.sourceSpan, ZC_ASSERT_NONNULL(argumentSpan))) {
                    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                         ir::IrFailureKind::InvalidFact, module,
                                                         registries, ordinal + 2);
                  }
                  callArguments.add(
                      HirDirectCallArgument{argumentType, literal.literal.clone(),
                                            zc::Maybe<identity::CallableParameterKey>(), zc::none,
                                            zc::none, zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
                }
                receiverCall = HirReceiverCallExpression{
                    HirNodeId(),
                    HirNodeId(),
                    member.member,
                    invocation.calleeType,
                    receiver.sourceType,
                    receiver.parameterType,
                    mode,
                    zc::mv(steps),
                    invocation.resultType,
                    zc::mv(callArguments),
                    ZC_ASSERT_NONNULL(callSpan),
                    liveErase ? zc::Maybe<identity::DefId>(
                                    selected.get<checker::checked::DynMethodCallable>().interface)
                              : zc::Maybe<identity::DefId>()};
              }
            }
          }
        }
      }  // end !returnsParameterReceiverCall guard
      if (shape.returnsParameterReceiverCall) {
        // Single-statement dyn-trait method call on a callable parameter:
        // `fn f(a: dyn I) -> T { return a.m(); }`. The receiver is a
        // parameter whose declared type is existential; the concrete type
        // is not statically known, so the call dispatches indirectly
        // through a vtable at runtime.
        const ast::NodeId receiverNode(
            tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
        auto receiverTypeIndex = facts.nodeTypes().indexOf(receiverNode);
        auto memberIndex = facts.members().indexOf(calleeNode);
        auto dispatchIndex = findDispatchFact(ZC_ASSERT_NONNULL(callKey));
        if (!tree.contains(calleeNode) ||
            tree.node(calleeNode).kind != ast::SyntaxKind::MemberExpression ||
            static_cast<ast::MemberAccessKind>(
                tree.node(calleeNode).payload.words[ast::kMemberExpressionAccessWord]) !=
                ast::MemberAccessKind::Dot ||
            !tree.contains(receiverNode) ||
            tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
            receiverTypeIndex == zc::none || memberIndex == zc::none ||
            calleeTypeIndex == zc::none || checkedCallIndex == zc::none || callKey == zc::none ||
            dispatchIndex == zc::none || callSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t receiverTypeSlot = 0;
        size_t memberSlot = 0;
        size_t calleeTypeSlot = 0;
        size_t checkedCallSlot = 0;
        size_t dispatchSlot = 0;
        ZC_IF_SOME(index, receiverTypeIndex) { receiverTypeSlot = index; }
        ZC_IF_SOME(index, memberIndex) { memberSlot = index; }
        ZC_IF_SOME(index, calleeTypeIndex) { calleeTypeSlot = index; }
        ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
        ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
        const auto& member = facts.members().entries()[memberSlot].value;
        const auto& invocation = facts.calls().entries()[checkedCallSlot].value.invocation;
        const auto& selected = invocation.selected.variant();
        const auto& dispatch = dispatchRows[dispatchSlot];
        const auto& target = dispatch.fact.target.variant();
        const auto& transform = dispatch.fact.resultTransform.variant();
        if (!selected.is<checker::checked::DynMethodCallable>() ||
            !target.is<checker::dispatch::DynMethodTarget>() ||
            !transform.is<checker::dispatch::IdentityResultTransform>() ||
            selected.get<checker::checked::DynMethodCallable>().method != member.member ||
            target.get<checker::dispatch::DynMethodTarget>().method != member.member ||
            member.node != calleeNode ||
            member.memberType != facts.nodeTypes().entries()[calleeTypeSlot].value ||
            member.adjustment != zc::none || invocation.calleeType != member.memberType ||
            invocation.successType != nodeType.value || invocation.resultType != nodeType.value ||
            invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
            invocation.receiverAdjustment == zc::none ||
            invocation.arguments.size() != arguments.size || invocation.substitutions != zc::none ||
            invocation.witnesses != zc::none || invocation.raises != zc::none ||
            dispatch.fact.receiver == zc::none ||
            dispatch.fact.arguments.size() != arguments.size ||
            dispatch.fact.successType != nodeType.value ||
            dispatch.fact.resultType != nodeType.value || dispatch.fact.substitutions != zc::none ||
            dispatch.fact.witnesses != zc::none || dispatch.fact.raises != zc::none ||
            !spanMatches(facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                         ZC_ASSERT_NONNULL(callSpan)) ||
            !spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        ZC_IF_SOME(receiver, invocation.receiver) {
          ZC_IF_SOME(mode, invocation.receiverMode) {
            ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
              const bool sharedCall = mode == checker::checked::ReceiverMode::Shared;
              const auto expectedMutability = sharedCall ? type::semantic::Mutability::Const
                                                         : type::semantic::Mutability::Mutable;
              const auto expectedMode = sharedCall ? checker::checked::ReceiverMode::Shared
                                                   : checker::checked::ReceiverMode::Mutable;
              const auto expectedStep =
                  sharedCall ? checker::checked::ReceiverAdjustmentStep::BorrowShared
                             : checker::checked::ReceiverAdjustmentStep::BorrowMutable;
              if (mode != checker::checked::ReceiverMode::Shared &&
                  mode != checker::checked::ReceiverMode::Mutable) {
                return rejectHirCapability<HirModuleCandidate>(
                    definition.definition, registries,
                    ir::IrFailureKind::UnsupportedSourceConstruct,
                    sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
              }
              auto receiverParameter = checkedTypes.get(receiver.parameterType);
              if (!receiverParameter.is<type::SemanticTypeLookup>() ||
                  !receiverParameter.get<type::SemanticTypeLookup>()
                       .data()
                       .is<type::semantic::ReferenceTypeData>() ||
                  receiverParameter.get<type::SemanticTypeLookup>()
                          .data()
                          .get<type::semantic::ReferenceTypeData>()
                          .mutability != expectedMutability) {
                return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                     ir::IrFailureKind::InvalidFact, module,
                                                     registries, ordinal + 2);
              }
              if (receiver.sourceNode != receiverNode ||
                  receiver.sourceType != facts.nodeTypes().entries()[receiverTypeSlot].value ||
                  receiver.adjustment != zc::none || mode != expectedMode ||
                  adjustment.source != receiver.sourceType ||
                  adjustment.destination != receiver.parameterType ||
                  adjustment.steps.size() != 1 || adjustment.steps[0] != expectedStep) {
                return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                     ir::IrFailureKind::InvalidFact, module,
                                                     registries, ordinal + 2);
              }
              zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
              steps.add(expectedStep);
              zc::Vector<HirDirectCallArgument> callArguments;
              const auto argumentNodes = tree.list(arguments);
              for (size_t index = 0; index < argumentNodes.size(); ++index) {
                const auto argument = argumentNodes[index];
                auto argumentTypeIndex = facts.nodeTypes().indexOf(argument);
                auto literalIndex = facts.literals().indexOf(argument);
                auto argumentSpan = compactRange(tree.node(argument).range);
                if (argumentTypeIndex == zc::none || literalIndex == zc::none ||
                    argumentSpan == zc::none) {
                  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                       ir::IrFailureKind::MissingRequiredFact,
                                                       module, registries, ordinal + 2);
                }
                size_t argumentTypeSlot = 0;
                size_t literalSlot = 0;
                ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
                ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
                const auto argumentType = facts.nodeTypes().entries()[argumentTypeSlot].value;
                const auto& checkedArgument = invocation.arguments[index];
                const auto& literal = facts.literals().entries()[literalSlot].value;
                if (checkedArgument.sourceNode != argument ||
                    checkedArgument.sourceType != argumentType ||
                    checkedArgument.parameterType != argumentType ||
                    checkedArgument.adjustment != zc::none || literal.node != argument ||
                    literal.type != argumentType ||
                    !spanMatches(literal.sourceSpan, ZC_ASSERT_NONNULL(argumentSpan))) {
                  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                       ir::IrFailureKind::InvalidFact, module,
                                                       registries, ordinal + 2);
                }
                callArguments.add(HirDirectCallArgument{argumentType, literal.literal.clone(),
                                                        zc::Maybe<identity::CallableParameterKey>(),
                                                        zc::none, zc::none, zc::none,
                                                        ZC_ASSERT_NONNULL(argumentSpan)});
              }
              receiverCall = HirReceiverCallExpression{
                  HirNodeId(),
                  HirNodeId(),
                  member.member,
                  invocation.calleeType,
                  receiver.sourceType,
                  receiver.parameterType,
                  mode,
                  zc::mv(steps),
                  invocation.resultType,
                  zc::mv(callArguments),
                  ZC_ASSERT_NONNULL(callSpan),
                  zc::Maybe<identity::DefId>(
                      selected.get<checker::checked::DynMethodCallable>().interface)};
              // Resolve the receiver parameter key so the lowering function
              // can allocate a parameter reference node for the receiver.
              auto receiverParameterHandle =
                  resolvedCallableParameter(bound.bindings(), receiverNode);
              if (receiverParameterHandle == zc::none) {
                return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                     ir::IrFailureKind::MissingRequiredFact, module,
                                                     registries, ordinal + 2);
              }
              ZC_IF_SOME(handle, receiverParameterHandle) {
                auto authority = registries.callableParameter(handle);
                ZC_IF_SOME(entry, authority) {
                  for (const auto& parameter : parameters) {
                    if (parameter.key == entry.key() && parameter.type == receiver.sourceType) {
                      receiverCallParameterKey = entry.key().clone();
                    }
                  }
                }
              }
              if (receiverCallParameterKey == zc::none) {
                return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                     ir::IrFailureKind::InvalidFact, module,
                                                     registries, ordinal + 2);
              }
              auto receiverSpan = compactRange(tree.node(receiverNode).range);
              if (receiverSpan == zc::none) {
                return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                     ir::IrFailureKind::MissingRequiredFact, module,
                                                     registries, ordinal + 2);
              }
              receiverCallParameterSpan = ZC_ASSERT_NONNULL(receiverSpan);
            }
          }
        }
      }
      if (receiverCall == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      if (shape.hasDiscardedReceiverCallStatement &&
          ZC_ASSERT_NONNULL(receiverCall).receiverMode == checker::checked::ReceiverMode::Mutable) {
        // The discarded-call composition lowers a mutable statement call
        // followed only by a SHARED trailing borrow. A mutating trailing
        // call is well-formed source outside this slice; drain the owner
        // definition with the capability code here, in the builder, so the
        // shared-only verifier and MIR gates below never see it and fail it
        // as an invalid-fact invariant.
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      if (shape.hasDiscardedReceiverCallStatement) {
        // The middle statement is a second, discarded owner-local receiver
        // call (`cell.set(42);`): a mutable borrow, one scalar-literal
        // argument, and a Unit result. Its node id lands directly in the
        // block statement list; it shares the owner local with the trailing
        // get call but has its own receiver source node and span.
        const ast::NodeId statementNode = shape.discardedCallStatement;
        const ast::NodeId statementCall(
            tree.node(statementNode).payload.words[ast::kExpressionStatementExpressionWord]);
        if (!tree.contains(statementCall) ||
            tree.node(statementCall).kind != ast::SyntaxKind::CallExpression) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& statementSourceCall = tree.node(statementCall);
        auto statementCallSpan = compactRange(statementSourceCall.range);
        const ast::NodeId statementCallee(
            statementSourceCall.payload.words[ast::kCallExpressionCalleeWord]);
        const ast::NodeList statementTypeArguments{
            statementSourceCall.payload.words[ast::kCallExpressionTypeArgsFirstWord],
            statementSourceCall.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
        const ast::NodeList statementArguments{
            statementSourceCall.payload.words[ast::kCallExpressionArgsFirstWord],
            statementSourceCall.payload.words[ast::kCallExpressionArgsSizeWord]};
        if (!tree.contains(statementCallee) ||
            tree.node(statementCallee).kind != ast::SyntaxKind::MemberExpression ||
            static_cast<ast::MemberAccessKind>(
                tree.node(statementCallee).payload.words[ast::kMemberExpressionAccessWord]) !=
                ast::MemberAccessKind::Dot ||
            !tree.contains(statementTypeArguments) || !statementTypeArguments.empty() ||
            !tree.contains(statementArguments) || statementCallSpan == zc::none ||
            local == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const ast::NodeId statementReceiverNode(
            tree.node(statementCallee).payload.words[ast::kMemberExpressionObjectWord]);
        const ast::NodeId trailingCallee(
            tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
        const ast::NodeId trailingReceiverNode(
            tree.node(trailingCallee).payload.words[ast::kMemberExpressionObjectWord]);
        auto statementReceiverTypeIndex = facts.nodeTypes().indexOf(statementReceiverNode);
        auto statementCalleeTypeIndex = facts.nodeTypes().indexOf(statementCallee);
        auto statementMemberIndex = facts.members().indexOf(statementCallee);
        auto statementCallIndex = facts.calls().indexOf(statementCall);
        auto statementCallKey = checkedNodeKey(tree, statementCall);
        auto statementReceiverBinding = resolvedOwnerLocal(bound.bindings(), statementReceiverNode);
        auto trailingReceiverBinding = resolvedOwnerLocal(bound.bindings(), trailingReceiverNode);
        auto statementDispatchIndex = statementCallKey == zc::none
                                          ? zc::none
                                          : findDispatchFact(ZC_ASSERT_NONNULL(statementCallKey));
        // A devirtualized-erase local carries the concrete type as its
        // initializer type, while the statement receiver IdentExpr reads
        // the erased `dyn Interface` type. The type-match guard below
        // verifies local-vs-receiver type identity for ordinary receiver
        // calls; skip it for devirtualized erases where the two types
        // differ by design.
        bool stmtDevirtualizedErase = false;
        ZC_IF_SOME(initializer, shape.localInitializer) {
          for (const auto& erased : devirtualizedEraseInitializers) {
            if (erased == initializer) {
              stmtDevirtualizedErase = true;
              break;
            }
          }
        }
        if (!tree.contains(statementReceiverNode) ||
            tree.node(statementReceiverNode).kind != ast::SyntaxKind::IdentExpr ||
            statementReceiverTypeIndex == zc::none || statementCalleeTypeIndex == zc::none ||
            statementMemberIndex == zc::none || statementCallIndex == zc::none ||
            statementCallKey == zc::none || statementDispatchIndex == zc::none ||
            statementReceiverBinding == zc::none || trailingReceiverBinding == zc::none ||
            ZC_ASSERT_NONNULL(statementReceiverBinding) !=
                ZC_ASSERT_NONNULL(trailingReceiverBinding) ||
            !ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(statementReceiverBinding),
                               shape.localPattern, tree) ||
            (!stmtDevirtualizedErase &&
             ZC_ASSERT_NONNULL(local).type !=
                 facts.nodeTypes()
                     .entries()[ZC_ASSERT_NONNULL(statementReceiverTypeIndex)]
                     .value)) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        size_t statementReceiverTypeSlot = 0;
        size_t statementCalleeTypeSlot = 0;
        size_t statementMemberSlot = 0;
        size_t statementCallSlot = 0;
        size_t statementDispatchSlot = 0;
        ZC_IF_SOME(index, statementReceiverTypeIndex) { statementReceiverTypeSlot = index; }
        ZC_IF_SOME(index, statementCalleeTypeIndex) { statementCalleeTypeSlot = index; }
        ZC_IF_SOME(index, statementMemberIndex) { statementMemberSlot = index; }
        ZC_IF_SOME(index, statementCallIndex) { statementCallSlot = index; }
        ZC_IF_SOME(index, statementDispatchIndex) { statementDispatchSlot = index; }
        const auto& statementMember = facts.members().entries()[statementMemberSlot].value;
        const auto& statementInvocation =
            facts.calls().entries()[statementCallSlot].value.invocation;
        const auto& statementSelected = statementInvocation.selected.variant();
        const auto& statementDispatch = dispatchRows[statementDispatchSlot];
        const auto& statementTarget = statementDispatch.fact.target.variant();
        const auto& statementTransform = statementDispatch.fact.resultTransform.variant();
        // Slice capability gate: a discarded statement-position receiver
        // call is lowered in one of two shapes. The first is a
        // one-literal-argument mutable call whose result is Unit. The
        // second is a devirtualized-erase shared, zero-argument,
        // value-returning call whose result is discarded into a dead
        // temporary. Every other well-formed discarded call (a non-Unit
        // result on a concrete receiver, a shared receiver with arguments,
        // a different arity, or a non-literal argument) is valid source
        // outside this slice, so it drains as the user-facing capability
        // code instead of an invalid-fact invariant. The checker already
        // drains arity, identifier-argument, and argument-type errors
        // earlier; this guards the result kind and receiver mode that a
        // discarded-call position otherwise lets through.
        bool statementArgumentAdmitted = statementArguments.size == 1;
        if (statementArgumentAdmitted) {
          const ast::NodeId onlyArgument = tree.list(statementArguments)[0];
          statementArgumentAdmitted =
              tree.contains(onlyArgument) && isScalarLiteral(tree.node(onlyArgument).kind);
        }
        const bool statementModeMutable = statementInvocation.receiverMode != zc::none &&
                                          ZC_ASSERT_NONNULL(statementInvocation.receiverMode) ==
                                              checker::checked::ReceiverMode::Mutable;
        const bool statementResultUnit =
            isUnitSemanticType(checkedTypes, statementInvocation.successType) &&
            isUnitSemanticType(checkedTypes, statementInvocation.resultType) &&
            isUnitSemanticType(checkedTypes, statementDispatch.fact.successType) &&
            isUnitSemanticType(checkedTypes, statementDispatch.fact.resultType);
        const bool statementSharedDevirt = stmtDevirtualizedErase &&
                                           statementInvocation.receiverMode != zc::none &&
                                           ZC_ASSERT_NONNULL(statementInvocation.receiverMode) ==
                                               checker::checked::ReceiverMode::Shared &&
                                           statementArguments.size == 0 && !statementResultUnit;
        if ((!statementArgumentAdmitted || !statementModeMutable || !statementResultUnit) &&
            !statementSharedDevirt) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              sourceFiles.expand(ZC_ASSERT_NONNULL(statementCallSpan)));
        }
        bool statementDispatchOwnerMatches = false;
        ZC_IF_SOME(owner, statementDispatch.owner) {
          statementDispatchOwnerMatches = owner == definition.definition;
        }
        // A statement-level receiver call resolves to either a concrete
        // method or a devirtualized impl method; both lower through the
        // same direct-call carrier.
        const auto stmtSelectedMethod = [&]() -> identity::DefId {
          if (statementSelected.is<checker::checked::ConcreteMethodCallable>()) {
            return statementSelected.get<checker::checked::ConcreteMethodCallable>().method;
          }
          if (statementSelected.is<checker::checked::DynMethodCallable>()) {
            return statementSelected.get<checker::checked::DynMethodCallable>().method;
          }
          return statementSelected.get<checker::checked::ImplMethodCallable>().method;
        };
        const auto stmtTargetMethod = [&]() -> identity::DefId {
          if (statementTarget.is<checker::dispatch::ConcreteMethodTarget>()) {
            return statementTarget.get<checker::dispatch::ConcreteMethodTarget>().method;
          }
          if (statementTarget.is<checker::dispatch::DynMethodTarget>()) {
            return statementTarget.get<checker::dispatch::DynMethodTarget>().method;
          }
          return statementTarget.get<checker::dispatch::ImplMethodTarget>().method;
        };
        const bool stmtLiveErase = statementSelected.is<checker::checked::DynMethodCallable>();
        const bool stmtErasedReceiver = stmtDevirtualizedErase || stmtLiveErase;
        if (!(statementSelected.is<checker::checked::ConcreteMethodCallable>() ||
              statementSelected.is<checker::checked::ImplMethodCallable>() ||
              statementSelected.is<checker::checked::DynMethodCallable>()) ||
            !(statementTarget.is<checker::dispatch::ConcreteMethodTarget>() ||
              statementTarget.is<checker::dispatch::ImplMethodTarget>() ||
              statementTarget.is<checker::dispatch::DynMethodTarget>()) ||
            !statementTransform.is<checker::dispatch::IdentityResultTransform>() ||
            stmtSelectedMethod() != statementMember.member ||
            stmtTargetMethod() != statementMember.member ||
            statementMember.node != statementCallee ||
            (!stmtErasedReceiver &&
             statementMember.receiverType !=
                 facts.nodeTypes().entries()[statementReceiverTypeSlot].value) ||
            statementMember.memberType !=
                facts.nodeTypes().entries()[statementCalleeTypeSlot].value ||
            statementMember.adjustment != zc::none ||
            statementInvocation.calleeType != statementMember.memberType ||
            (!statementSharedDevirt &&
             (!isUnitSemanticType(checkedTypes, statementInvocation.successType) ||
              !isUnitSemanticType(checkedTypes, statementInvocation.resultType) ||
              statementInvocation.arguments.size() != 1)) ||
            statementInvocation.receiver == zc::none ||
            statementInvocation.receiverMode == zc::none ||
            statementInvocation.receiverAdjustment == zc::none ||
            statementInvocation.arguments.size() != statementArguments.size ||
            statementInvocation.substitutions != zc::none ||
            statementInvocation.witnesses != zc::none || statementInvocation.raises != zc::none ||
            !statementDispatchOwnerMatches || statementDispatch.fact.receiver == zc::none ||
            statementDispatch.fact.arguments.size() != statementArguments.size ||
            (!statementSharedDevirt &&
             (!isUnitSemanticType(checkedTypes, statementDispatch.fact.successType) ||
              !isUnitSemanticType(checkedTypes, statementDispatch.fact.resultType))) ||
            statementDispatch.fact.substitutions != zc::none ||
            statementDispatch.fact.witnesses != zc::none ||
            statementDispatch.fact.raises != zc::none ||
            !spanMatches(facts.calls().entries()[statementCallSlot].value.sourceSpan,
                         ZC_ASSERT_NONNULL(statementCallSpan)) ||
            !spanMatches(statementDispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(statementCallSpan))) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        const auto& statementCheckedReceiver = ZC_ASSERT_NONNULL(statementInvocation.receiver);
        const auto stmtExpectedMode = statementSharedDevirt
                                          ? checker::checked::ReceiverMode::Shared
                                          : checker::checked::ReceiverMode::Mutable;
        const auto stmtExpectedStep = statementSharedDevirt
                                          ? checker::checked::ReceiverAdjustmentStep::BorrowShared
                                          : checker::checked::ReceiverAdjustmentStep::BorrowMutable;
        if (statementCheckedReceiver.sourceNode != statementReceiverNode ||
            (!stmtDevirtualizedErase &&
             statementCheckedReceiver.sourceType !=
                 facts.nodeTypes().entries()[statementReceiverTypeSlot].value) ||
            statementCheckedReceiver.adjustment != zc::none ||
            statementInvocation.receiverMode == zc::none ||
            ZC_ASSERT_NONNULL(statementInvocation.receiverMode) != stmtExpectedMode ||
            statementInvocation.receiverAdjustment == zc::none ||
            ZC_ASSERT_NONNULL(statementInvocation.receiverAdjustment).source !=
                statementCheckedReceiver.sourceType ||
            ZC_ASSERT_NONNULL(statementInvocation.receiverAdjustment).destination !=
                statementCheckedReceiver.parameterType ||
            ZC_ASSERT_NONNULL(statementInvocation.receiverAdjustment).steps.size() != 1 ||
            ZC_ASSERT_NONNULL(statementInvocation.receiverAdjustment).steps[0] !=
                stmtExpectedStep) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto statementReceiverParameter = checkedTypes.get(statementCheckedReceiver.parameterType);
        const auto stmtExpectedMutability = statementSharedDevirt
                                                ? type::semantic::Mutability::Const
                                                : type::semantic::Mutability::Mutable;
        if (!statementReceiverParameter.is<type::SemanticTypeLookup>() ||
            !statementReceiverParameter.get<type::SemanticTypeLookup>()
                 .data()
                 .is<type::semantic::ReferenceTypeData>() ||
            statementReceiverParameter.get<type::SemanticTypeLookup>()
                    .data()
                    .get<type::semantic::ReferenceTypeData>()
                    .mutability != stmtExpectedMutability ||
            (!stmtDevirtualizedErase && statementReceiverParameter.get<type::SemanticTypeLookup>()
                                                .data()
                                                .get<type::semantic::ReferenceTypeData>()
                                                .referent != statementCheckedReceiver.sourceType)) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        auto statementReceiverSpan = compactRange(tree.node(statementReceiverNode).range);
        if (statementReceiverSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        statementReceiverReference = HirLocalReferenceExpression{
            HirNodeId(), HirLocalId(), ZC_ASSERT_NONNULL(local).type, HirValueCategory::Place,
            ZC_ASSERT_NONNULL(statementReceiverSpan)};
        zc::Vector<checker::checked::ReceiverAdjustmentStep> statementSteps;
        statementSteps.add(stmtExpectedStep);
        zc::Vector<HirDirectCallArgument> statementCallArguments;
        for (size_t argumentIndex = 0; argumentIndex < statementArguments.size; ++argumentIndex) {
          const auto argument = tree.list(statementArguments)[argumentIndex];
          auto argumentTypeIndex = facts.nodeTypes().indexOf(argument);
          auto literalIndex = facts.literals().indexOf(argument);
          auto argumentSpan = compactRange(tree.node(argument).range);
          if (!tree.contains(argument) || !isScalarLiteral(tree.node(argument).kind) ||
              argumentTypeIndex == zc::none || literalIndex == zc::none ||
              argumentSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t argumentTypeSlot = 0;
          size_t literalSlot = 0;
          ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
          ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
          const auto argumentType = facts.nodeTypes().entries()[argumentTypeSlot].value;
          const auto& checkedArgument = statementInvocation.arguments[argumentIndex];
          const auto& literal = facts.literals().entries()[literalSlot].value;
          if (checkedArgument.sourceNode != argument ||
              checkedArgument.sourceType != argumentType ||
              checkedArgument.parameterType != argumentType ||
              checkedArgument.adjustment != zc::none || literal.node != argument ||
              literal.type != argumentType ||
              !spanMatches(literal.sourceSpan, ZC_ASSERT_NONNULL(argumentSpan))) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          statementCallArguments.add(HirDirectCallArgument{
              argumentType, literal.literal.clone(), zc::Maybe<identity::CallableParameterKey>(),
              zc::none, zc::none, zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
        }
        statementReceiverCall = HirReceiverCallExpression{
            HirNodeId(),
            HirNodeId(),
            statementMember.member,
            statementInvocation.calleeType,
            statementCheckedReceiver.sourceType,
            statementCheckedReceiver.parameterType,
            stmtExpectedMode,
            zc::mv(statementSteps),
            statementInvocation.resultType,
            zc::mv(statementCallArguments),
            ZC_ASSERT_NONNULL(statementCallSpan),
            stmtLiveErase
                ? zc::Maybe<identity::DefId>(
                      statementSelected.get<checker::checked::DynMethodCallable>().interface)
                : zc::Maybe<identity::DefId>()};
      }
    } else {
      // RFC 0056 stage 4: a checker-resolved generic call is admitted into
      // HIR in two scalar monomorphization positions: the function's direct
      // return value (no enclosing initializer local), or the initializer
      // of the single local that is then returned (a free direct call with
      // identity result transform, no receiver or raises, and a ground
      // carrier). The initializer position is gated narrowly on this call
      // being exactly that local's initializer with every other direct-call
      // classification clear; generic calls in statement, condition,
      // error-operator, receiver, and projected positions keep the stage-2
      // capability drain (ZOM4099/ZOM4098).
      auto genericCallIndex = facts.calls().indexOf(callNode);
      bool isGenericCall = false;
      if (genericCallIndex != zc::none) {
        const auto& genericInvocation =
            facts.calls().entries()[ZC_ASSERT_NONNULL(genericCallIndex)].value.invocation;
        isGenericCall = genericInvocation.substitutions != zc::none;
      }
      const bool genericDirectReturnAdmitted = isGenericCall && local == zc::none &&
                                               !shape.returnsErrorPropagateCall &&
                                               !shape.returnsErrorUnwrapCall;
      const bool genericInitializerReturnAdmitted =
          isGenericCall && local != zc::none && shape.localInitializer != zc::none &&
          callNode == shape.localInitializer && !shape.returnsDirectScalarLocalCall &&
          !shape.returnsDirectAggregateCall && !shape.returnsDirectExistentialCall &&
          !shape.returnsReceiverCall && !shape.returnsReceiverSelfCall &&
          !shape.returnsLocalField && !shape.returnsLocalReborrow && !shape.returnsLocalBorrow &&
          !shape.returnsErrorPropagateCall && !shape.returnsErrorUnwrapCall;
      const bool genericReturnAdmitted =
          genericDirectReturnAdmitted || genericInitializerReturnAdmitted;
      if (isGenericCall && !genericReturnAdmitted) {
        auto genericSpan = compactRange(tree.node(callNode).range);
        if (genericSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(ZC_ASSERT_NONNULL(genericSpan)));
      }
      if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(typeArguments) || !tree.contains(arguments) ||
          (!isGenericCall && !typeArguments.empty()) || calleeTypeIndex == zc::none ||
          checkedCallIndex == zc::none || callKey == zc::none) {
        if (isGenericCall) {
          auto genericSpan = compactRange(tree.node(callNode).range);
          if (genericSpan == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              sourceFiles.expand(ZC_ASSERT_NONNULL(genericSpan)));
        }
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      auto dispatchIndex = findDispatchFact(ZC_ASSERT_NONNULL(callKey));
      auto callee = resolvedDefinition(bound.bindings(), calleeNode);
      // RFC 0057 slice 1: a callee naming an owner local initialized by a
      // zero-capture closure literal resolves directly to that anonymous
      // closure definition; the alias carries no slot.
      if (callee == zc::none && shape.returnsClosureAliasCall) {
        callee = resolveClosureAliasCallee(tree, bound.definitions(), bound.bindings(), calleeNode);
      }
      if (dispatchIndex == zc::none || callee == zc::none) {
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
      // Generic evidence must be present on both evidence streams and agree,
      // carry no raises or error-operator shape, and bind a ground scalar
      // carrier. The checker applied the same carrier gate first; this is
      // the HIR-level independent re-check.
      const bool genericEvidenceConsistent =
          !isGenericCall ||
          (invocation.substitutions != zc::none && invocation.witnesses != zc::none &&
           dispatch.fact.substitutions == invocation.substitutions &&
           dispatch.fact.witnesses == invocation.witnesses && invocation.raises == zc::none &&
           dispatch.fact.raises == zc::none && !shape.returnsErrorPropagateCall &&
           !shape.returnsErrorUnwrapCall &&
           (isI32SemanticType(checkedTypes, nodeType.value) ||
            isI64SemanticType(checkedTypes, nodeType.value) ||
            isBoolSemanticType(checkedTypes, nodeType.value)));
      if (!selected.is<checker::checked::DirectCallable>() ||
          selected.get<checker::checked::DirectCallable>().callee != ZC_ASSERT_NONNULL(callee) ||
          invocation.calleeType != facts.nodeTypes().entries()[calleeTypeSlot].value ||
          (invocation.successType != nodeType.value &&
           (!shape.returnsErrorPropagateCall || invocation.successType != callable.success) &&
           (!shape.returnsErrorUnwrapCall || invocation.successType != callable.success)) ||
          (invocation.resultType != nodeType.value && !shape.returnsErrorUnwrapCall) ||
          invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
          invocation.receiverAdjustment != zc::none ||
          invocation.arguments.size() != arguments.size ||
          (!isGenericCall &&
           (invocation.substitutions != zc::none || invocation.witnesses != zc::none)) ||
          (invocation.raises != zc::none && !shape.returnsErrorPropagateCall &&
           !shape.returnsErrorUnwrapCall) ||
          callSpan == zc::none ||
          !spanMatches(checkedCall.sourceSpan, ZC_ASSERT_NONNULL(callSpan)) ||
          !dispatchOwnerMatches || !target.is<checker::dispatch::DirectTarget>() ||
          target.get<checker::dispatch::DirectTarget>().callee != ZC_ASSERT_NONNULL(callee) ||
          !transform.is<checker::dispatch::IdentityResultTransform>() ||
          dispatch.fact.receiver != zc::none || dispatch.fact.arguments.size() != arguments.size ||
          (dispatch.fact.successType != nodeType.value && !shape.returnsErrorPropagateCall &&
           (!shape.returnsErrorUnwrapCall || dispatch.fact.successType != callable.success)) ||
          (dispatch.fact.resultType != nodeType.value && !shape.returnsErrorUnwrapCall) ||
          (!isGenericCall &&
           (dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none)) ||
          (dispatch.fact.raises != zc::none && !shape.returnsErrorPropagateCall &&
           !shape.returnsErrorUnwrapCall) ||
          !spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan)) ||
          !typeExists(invocation.calleeType, checkedTypes) || !genericEvidenceConsistent) {
        if (isGenericCall) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
        }
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      zc::Vector<HirDirectCallArgument> callArguments;
      const auto argumentNodes = tree.list(arguments);
      for (size_t index = 0; index < argumentNodes.size(); ++index) {
        const auto argument = argumentNodes[index];
        auto argumentTypeIndex = facts.nodeTypes().indexOf(argument);
        auto argumentKey = checkedNodeKey(tree, argument);
        auto argumentSpan = compactRange(tree.node(argument).range);
        const bool isLiteralArgument =
            tree.contains(argument) && isScalarLiteral(tree.node(argument).kind);
        const bool isParameterArgument =
            tree.contains(argument) && tree.node(argument).kind == ast::SyntaxKind::IdentExpr;
        // A qualified enum variant access (`Color::Red`) is a MemberExpression
        // whose checker-produced Literal fact carries the variant discriminant.
        // It lowers through the same literal-carrier path as a scalar literal.
        const bool isEnumVariantArgument =
            tree.contains(argument) &&
            tree.node(argument).kind == ast::SyntaxKind::MemberExpression &&
            facts.literals().indexOf(argument) != zc::none;
        // A receiver-field argument (`this.<field>`) on the
        // returnsReceiverFieldCall shape: a dot projection off the implicit
        // receiver parameter, resolved through the checker member and place
        // facts and lowered as a parameter place-use with one field
        // projection. It is neither an identifier nor a literal carrier.
        const bool isReceiverFieldArgument =
            shape.returnsReceiverFieldCall && tree.contains(argument) &&
            tree.node(argument).kind == ast::SyntaxKind::MemberExpression &&
            static_cast<ast::MemberAccessKind>(
                tree.node(argument).payload.words[ast::kMemberExpressionAccessWord]) ==
                ast::MemberAccessKind::Dot &&
            tree.contains(
                ast::NodeId(tree.node(argument).payload.words[ast::kMemberExpressionObjectWord])) &&
            tree.node(ast::NodeId(
                          tree.node(argument).payload.words[ast::kMemberExpressionObjectWord]))
                    .kind == ast::SyntaxKind::ThisExpr;
        if ((!isLiteralArgument && !isParameterArgument && !isEnumVariantArgument &&
             !isReceiverFieldArgument) ||
            argumentTypeIndex == zc::none || argumentKey == zc::none || argumentSpan == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        if (isReceiverFieldArgument) {
          // Materialize `this.<field>` as a parameter place-use with one
          // field projection. The checker place fact roots at the receiver
          // callable parameter and the member fact names the projected
          // field; the argument carrier pairs the receiver parameter key
          // with that field.
          auto memberIndex = facts.members().indexOf(argument);
          auto placeIndex = facts.places().indexOf(argument);
          if (memberIndex == zc::none || placeIndex == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t memberSlot = 0;
          size_t placeSlot = 0;
          ZC_IF_SOME(value, memberIndex) { memberSlot = value; }
          ZC_IF_SOME(value, placeIndex) { placeSlot = value; }
          const auto& memberFact = facts.members().entries()[memberSlot].value;
          const auto& placeFact = facts.places().entries()[placeSlot].value;
          if (memberFact.node != argument || memberFact.adjustment != zc::none ||
              !placeFact.root.variant().is<checker::checked::CallableParameterPlaceRoot>() ||
              placeFact.projections.size() != 1 ||
              !placeFact.projections[0].variant().is<checker::checked::FieldProjection>() ||
              placeFact.projections[0].variant().get<checker::checked::FieldProjection>().field !=
                  memberFact.member) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          auto rootAuthority =
              registries.callableParameter(placeFact.root.variant()
                                               .get<checker::checked::CallableParameterPlaceRoot>()
                                               .parameter);
          if (rootAuthority == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          size_t receiverFieldTypeSlot = 0;
          ZC_IF_SOME(value, argumentTypeIndex) { receiverFieldTypeSlot = value; }
          const auto receiverFieldType = facts.nodeTypes().entries()[receiverFieldTypeSlot].value;
          const auto& checkedReceiverArgument = invocation.arguments[index];
          const auto& dispatchReceiverArgument = dispatch.fact.arguments[index];
          if (checkedReceiverArgument.sourceNode != argument ||
              checkedReceiverArgument.sourceType != receiverFieldType ||
              checkedReceiverArgument.parameterType != receiverFieldType ||
              checkedReceiverArgument.adjustment != zc::none ||
              !sameNodeKey(dispatchReceiverArgument.sourceNode, ZC_ASSERT_NONNULL(argumentKey)) ||
              dispatchReceiverArgument.sourceType != receiverFieldType ||
              dispatchReceiverArgument.parameterType != receiverFieldType ||
              dispatchReceiverArgument.adjustment != zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          zc::Maybe<checker::checked::CanonicalConstValue> noValue;
          zc::Maybe<HirLocalId> noLocal;
          zc::Maybe<checker::PrimitiveOperation> noComparison;
          callArguments.add(HirDirectCallArgument{
              receiverFieldType, zc::mv(noValue), ZC_ASSERT_NONNULL(rootAuthority).key().clone(),
              zc::mv(noLocal), memberFact.member, zc::mv(noComparison),
              ZC_ASSERT_NONNULL(argumentSpan)});
          continue;
        }
        size_t argumentTypeSlot = 0;
        ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
        const auto& checkedArgument = invocation.arguments[index];
        const auto& dispatchArgument = dispatch.fact.arguments[index];
        const auto argumentType = facts.nodeTypes().entries()[argumentTypeSlot].value;
        // A DynErase argument adjustment (concrete-to-dyn) is admitted by
        // the coercion validation above. The source type matches the
        // argument expression; the parameter type is the erased existential
        // type and the adjustment records the erasure, so both are exempt
        // from the identity checks that apply to non-erased arguments.
        const bool argumentErased =
            checkedArgument.adjustment != zc::none &&
            isSingleDynEraseAdjustment(ZC_ASSERT_NONNULL(checkedArgument.adjustment));
        const bool dispatchErased =
            dispatchArgument.adjustment != zc::none &&
            isSingleDynEraseAdjustment(ZC_ASSERT_NONNULL(dispatchArgument.adjustment));
        if (checkedArgument.sourceNode != argument || checkedArgument.sourceType != argumentType ||
            (!argumentErased && checkedArgument.parameterType != argumentType) ||
            (!argumentErased && checkedArgument.adjustment != zc::none) ||
            !sameNodeKey(dispatchArgument.sourceNode, ZC_ASSERT_NONNULL(argumentKey)) ||
            dispatchArgument.sourceType != argumentType ||
            (!dispatchErased && dispatchArgument.parameterType != argumentType) ||
            (!dispatchErased && dispatchArgument.adjustment != zc::none)) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        if (isLiteralArgument || isEnumVariantArgument) {
          auto literalIndex = facts.literals().indexOf(argument);
          if (literalIndex == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
          const auto& literal = facts.literals().entries()[literalSlot].value;
          if (literal.node != argument || literal.type != argumentType ||
              !spanMatches(literal.sourceSpan, ZC_ASSERT_NONNULL(argumentSpan))) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          zc::Maybe<identity::CallableParameterKey> noParameter;
          callArguments.add(HirDirectCallArgument{argumentType, literal.literal.clone(),
                                                  zc::mv(noParameter), zc::none, zc::none, zc::none,
                                                  ZC_ASSERT_NONNULL(argumentSpan)});
          continue;
        }
        // A by-value aggregate call passes the single aggregate-initialized
        // owner local as the sole argument. The local is the body's one and
        // only binding; its field types were checked with the aggregate
        // initializer above. Every other owner-local argument keeps the
        // parameter-key rejection below.
        if (shape.returnsDirectAggregateCall && local != zc::none) {
          auto localBinding = resolvedOwnerLocal(bound.bindings(), argument);
          if (localBinding != zc::none &&
              ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
                                shape.localPattern, tree) &&
              argumentType == ZC_ASSERT_NONNULL(local).type) {
            zc::Maybe<checker::checked::CanonicalConstValue> noValue;
            zc::Maybe<identity::CallableParameterKey> noParameter;
            zc::Maybe<HirLocalId> argumentLocal = hirLocalId(1);
            callArguments.add(HirDirectCallArgument{
                argumentType, zc::mv(noValue), zc::mv(noParameter), zc::mv(argumentLocal), zc::none,
                zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
            continue;
          }
        }
        // An existential call passes the single call-initialized existential
        // owner local as the sole argument, copied by value through local 1.
        // The call already produced the fat-pointer carrier, so no erasure
        // is needed.
        if (shape.returnsDirectExistentialCall && local != zc::none) {
          auto localBinding = resolvedOwnerLocal(bound.bindings(), argument);
          if (localBinding != zc::none &&
              ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
                                shape.localPattern, tree) &&
              argumentType == ZC_ASSERT_NONNULL(local).type) {
            zc::Maybe<checker::checked::CanonicalConstValue> noValue;
            zc::Maybe<identity::CallableParameterKey> noParameter;
            zc::Maybe<HirLocalId> argumentLocal = hirLocalId(1);
            callArguments.add(HirDirectCallArgument{
                argumentType, zc::mv(noValue), zc::mv(noParameter), zc::mv(argumentLocal), zc::none,
                zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
            continue;
          }
        }
        // A scalar-local call passes the single literal-initialized i32 or
        // bool owner local as the sole argument, copied by value through
        // local 1.
        if (shape.returnsDirectScalarLocalCall && local != zc::none) {
          auto localBinding = resolvedOwnerLocal(bound.bindings(), argument);
          if (localBinding != zc::none &&
              ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
                                shape.localPattern, tree) &&
              (isI32SemanticType(checkedTypes, argumentType) ||
               isBoolSemanticType(checkedTypes, argumentType)) &&
              argumentType == ZC_ASSERT_NONNULL(local).type) {
            zc::Maybe<checker::checked::CanonicalConstValue> noValue;
            zc::Maybe<identity::CallableParameterKey> noParameter;
            zc::Maybe<HirLocalId> argumentLocal = hirLocalId(1);
            callArguments.add(HirDirectCallArgument{
                argumentType, zc::mv(noValue), zc::mv(noParameter), zc::mv(argumentLocal), zc::none,
                zc::none, ZC_ASSERT_NONNULL(argumentSpan)});
            continue;
          }
        }
        // Any other owner-local carrier (an identifier- or call-initialized
        // local, a mixed carrier pair, a non-i32 scalar the checker left on
        // another rail) is well-formed source the direct-call lowering does
        // not emit; drain the owning definition with the capability code
        // instead of collapsing to an invalid-fact invariant.
        if (resolvedOwnerLocal(bound.bindings(), argument) != zc::none) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              sourceFiles.expand(ZC_ASSERT_NONNULL(argumentSpan)));
        }
        auto parameter = resolvedCallableParameter(bound.bindings(), argument);
        zc::Maybe<identity::CallableParameterKey> parameterKey;
        ZC_IF_SOME(handle, parameter) {
          auto authority = registries.callableParameter(handle);
          ZC_IF_SOME(entry, authority) {
            for (const auto& candidate : parameters) {
              if (candidate.key == entry.key() && candidate.type == argumentType) {
                parameterKey = entry.key().clone();
              }
            }
          }
        }
        if (parameterKey == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::InvalidFact, module, registries,
                                               ordinal + 2);
        }
        zc::Maybe<checker::checked::CanonicalConstValue> noValue;
        callArguments.add(HirDirectCallArgument{argumentType, zc::mv(noValue), zc::mv(parameterKey),
                                                zc::none, zc::none, zc::none,
                                                ZC_ASSERT_NONNULL(argumentSpan)});
      }
      // For an error-propagate return (`return f()?!;`), the `?!` operator
      // unwraps the call's error union to the success type.  The HIR call
      // expression carries the unwrapped (success) type so that it matches
      // the enclosing function's result type.
      const identity::SemanticTypeId callResultType =
          shape.returnsErrorPropagateCall ? callable.success : invocation.resultType;
      call = HirDirectCallExpression{
          HirNodeId(),
          ZC_ASSERT_NONNULL(callee),
          invocation.calleeType,
          callResultType,
          zc::mv(callArguments),
          isGenericCall ? zc::Maybe<checker::checked::CanonicalSubstitutionId>(
                              ZC_ASSERT_NONNULL(invocation.substitutions))
                        : zc::Maybe<checker::checked::CanonicalSubstitutionId>(),
          isGenericCall ? zc::Maybe<checker::checked::WitnessArgumentsId>(
                              ZC_ASSERT_NONNULL(invocation.witnesses))
                        : zc::Maybe<checker::checked::WitnessArgumentsId>(),
          ZC_ASSERT_NONNULL(callSpan)};
    }
  } else if (!shape.isForLoopAccumulator && !shape.isNestedForLoopAccumulator &&
             literal == zc::none && aggregate == zc::none && parameterReference == zc::none &&
             localReference == zc::none && initializerCall == zc::none &&
             shape.localInitializer != zc::none) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::MissingRequiredFact, module, registries,
                                         ordinal + 2);
  }

  auto loopResult = collectLoopFacts(site, callable.success, parameters.asPtr());
  if (loopResult.is<HirBuildResult>()) return zc::mv(loopResult).get<HirBuildResult>();
  auto& loops = loopResult.get<LoopFacts>();

  // operator unwraps the call's error union to the success type, so the
  // enclosing function's result type matches the success type, not the
  // call's error-union result type.
  const identity::SemanticTypeId functionResultType = callable.success;
  // Classify the body shape into a tagged-union variant. The lambda
  // mirrors the dispatch guard order below; each branch moves only the
  // fields its variant carries. Fields always zc::none on this path
  // (conditionalReturn, loopReturn, sequentialLocalReturn, etc.) are
  // skipped because the specialized construction sites already handle them. Negative field-clear
  // conjunctions are compiler-generated via allNone/allEmpty, never hand-written. Set inside
  // selectShape when the diamond guard hits a missing/invalid checker fact; the rejection is
  // emitted after the lambda returns because the lambda itself can only yield a
  // PendingFunctionShape.
  bool diamondFactReject = false;
  // Set inside selectShape when the source is a conditional-local-write
  // diamond the recognizer claims but this transaction cannot lower (a
  // condition that reads the written local, a non-scalar arm leaf). The HIR
  // verifier re-derives the diamond from the AST alone, so falling through
  // to the generic materializer would emit a different node set and become
  // an internal error. Drain it as the function-body capability code.
  bool diamondLoweringUnsupported = false;
  zc::Maybe<ir::CompactSpan> diamondLoweringSpan;
  auto selectShape = [&]() -> PendingFunctionShape {
    // Shared carrier-clear predicates, mirroring the guard chain.
    const bool callFieldsClear =
        allEmpty(localWrites, localWriteValues) &&
        allNone(localFieldProjection, parameterReborrow, localBorrow, statementReceiverCall,
                statementReceiverReference, comparisonReturn, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan);
    const bool borrowCarriersClear =
        allNone(call, receiverCall, aggregate, localReference, localFieldProjection,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn) &&
        allEmpty(localWrites, localWriteValues);
    // By-value struct parameter field return.
    if (byValueParameterField && parameterFieldProjection != zc::none &&
        allNone(methodReceiver, parameterFieldWrite, statementReceiverCall,
                statementReceiverReference, literal, call, receiverCall, local, aggregate,
                localReference, localFieldProjection, parameterReference, parameterReborrow,
                localBorrow, comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                receiverFieldArithmetic, receiverSelfCall, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues) && !voidBody) {
      return ByValueParameterFieldReturn{zc::mv(ZC_ASSERT_NONNULL(parameterFieldProjection))};
    }
    // Receiver field write return.
    if (parameterFieldProjection != zc::none && methodReceiver != zc::none &&
        parameterFieldWrite != zc::none && parameterFieldWriteLiteral != zc::none &&
        allNone(literal, call, receiverCall, local, aggregate, localReference, localFieldProjection,
                parameterReference, statementReceiverCall, statementReceiverReference,
                parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues) && !voidBody) {
      return ReceiverFieldWriteReturn{zc::mv(ZC_ASSERT_NONNULL(parameterFieldProjection)),
                                      zc::mv(ZC_ASSERT_NONNULL(parameterFieldWrite)),
                                      zc::mv(ZC_ASSERT_NONNULL(parameterFieldWriteLiteral))};
    }
    // Receiver field return.
    if (parameterFieldProjection != zc::none && methodReceiver != zc::none &&
        parameterFieldWrite == zc::none &&
        allNone(statementReceiverCall, statementReceiverReference, literal, call, receiverCall,
                local, aggregate, localReference, localFieldProjection, parameterReference,
                parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues) && !voidBody) {
      return ReceiverFieldReturn{zc::mv(ZC_ASSERT_NONNULL(parameterFieldProjection))};
    }
    // Empty-body void function.
    if (voidBody &&
        allNone(parameterFieldWrite, methodReceiver, parameterFieldProjection,
                parameterFieldWriteLiteral, literal, call, receiverCall, receiverSelfCall, local,
                aggregate, localReference, localFieldProjection, parameterReference,
                statementReceiverCall, statementReceiverReference, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                receiverFieldArithmetic, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return EmptyVoidBody{};
    }
    // Scalar leaf family: bare literal/parameter return, single
    // initialized local return, or a static length return.
    const bool hasScalarLeaf = (literal != zc::none) != (parameterReference != zc::none);
    const bool onlyScalarReturn =
        allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
                parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, loops.forLoopReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues);
    const bool singleInitializedLocal =
        !shape.isConditionalLocalWrite && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference != zc::none &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues);
    const bool staticLengthLocal =
        !shape.isConditionalLocalWrite && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && returnsStaticLength &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues);
    if (hasScalarLeaf && onlyScalarReturn) {
      if (literal != zc::none) { return ScalarLiteralReturn{zc::mv(ZC_ASSERT_NONNULL(literal))}; }
      return ParameterReferenceReturn{zc::mv(ZC_ASSERT_NONNULL(parameterReference))};
    }
    if (hasScalarLeaf && singleInitializedLocal) {
      return LocalReturn{zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal),
                         zc::mv(parameterReference), zc::mv(ZC_ASSERT_NONNULL(localReference))};
    }
    if (hasScalarLeaf && staticLengthLocal) {
      return StaticLengthReturn{zc::mv(ZC_ASSERT_NONNULL(local)),
                                zc::mv(ZC_ASSERT_NONNULL(literal))};
    }
    // Dyn field-access return.
    if (dynFieldAccessReturn != zc::none) {
      return DynFieldAccessReturn{zc::mv(ZC_ASSERT_NONNULL(dynFieldAccessReturn))};
    }
    // Comparison return (bare binary, no local).
    if (comparisonReturn != zc::none &&
        allNone(literal, call, receiverCall, aggregate, local, localReference, localFieldProjection,
                parameterReference, parameterReborrow, localBorrow, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return ComparisonReturn{zc::mv(ZC_ASSERT_NONNULL(comparisonReturn))};
    }
    // Primitive unary return (comparison + local + literal). The desugar
    // flag is the discriminator: a synthetic operand exists only on that
    // arm, so the explicit binary spelling must not fall through to it.
    if (comparisonReturn != zc::none && ZC_ASSERT_NONNULL(comparisonReturn).isUnaryDesugar &&
        local != zc::none && localReference == zc::none && literal != zc::none &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReference,
                parameterReborrow, localBorrow, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return PrimitiveUnaryReturn{zc::mv(ZC_ASSERT_NONNULL(comparisonReturn)),
                                  zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal)};
    }
    // Primitive binary return: both operands are real source nodes. The
    // carried literal is the local binding's initializer, the same field
    // the unary carrier uses; `isUnaryDesugar` is what tells the two apart.
    if (comparisonReturn != zc::none && !ZC_ASSERT_NONNULL(comparisonReturn).isUnaryDesugar &&
        local != zc::none && localReference == zc::none && literal != zc::none &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReference,
                parameterReborrow, localBorrow, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return PrimitiveBinaryReturn{zc::mv(ZC_ASSERT_NONNULL(comparisonReturn)),
                                   zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal)};
    }
    // Receiver field arithmetic return.
    if (receiverFieldArithmetic != zc::none &&
        allNone(literal, call, receiverCall, receiverSelfCall, local, aggregate, localReference,
                localFieldProjection, parameterFieldProjection, parameterReference,
                parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, parameterFieldWrite, parameterFieldWriteLiteral,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return ReceiverFieldArithmeticReturn{zc::mv(ZC_ASSERT_NONNULL(receiverFieldArithmetic))};
    }
    // Enum construction return.
    if (aggregate != zc::none && aggregateIsEnumConstruction && local == zc::none &&
        allNone(call, receiverCall, literal, parameterReference, localReference,
                localFieldProjection, parameterFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                loops.forLoopReturn, loops.forLoopAccumulatorReturn,
                loops.nestedForLoopAccumulatorReturn, loops.forInLoopAccumulatorReturn,
                parameterFieldWrite, parameterFieldWriteLiteral, receiverSelfCall,
                receiverFieldArithmetic, statementReceiverCall, statementReceiverReference,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues) && !voidBody && !byValueParameterField) {
      return EnumConstructionReturn{zc::mv(ZC_ASSERT_NONNULL(aggregate))};
    }
    // Direct aggregate construction return (non-existential, non-enum).
    if (aggregate != zc::none && !aggregateIsEnumConstruction && returnErasure == zc::none &&
        local == zc::none &&
        allNone(call, receiverCall, literal, parameterReference, localReference,
                localFieldProjection, parameterFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                loops.forLoopReturn, loops.forLoopAccumulatorReturn,
                loops.nestedForLoopAccumulatorReturn, loops.forInLoopAccumulatorReturn,
                parameterFieldWrite, parameterFieldWriteLiteral, receiverSelfCall,
                receiverFieldArithmetic, statementReceiverCall, statementReceiverReference,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues) && !voidBody && !byValueParameterField) {
      return AggregateReturn{zc::mv(ZC_ASSERT_NONNULL(aggregate))};
    }
    // Existential aggregate construction return.
    if (aggregate != zc::none && returnErasure != zc::none && !aggregateIsEnumConstruction &&
        local == zc::none &&
        allNone(call, receiverCall, literal, parameterReference, localReference,
                localFieldProjection, parameterFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                loops.forLoopReturn, loops.forLoopAccumulatorReturn,
                loops.nestedForLoopAccumulatorReturn, loops.forInLoopAccumulatorReturn,
                parameterFieldWrite, parameterFieldWriteLiteral, receiverSelfCall,
                receiverFieldArithmetic, statementReceiverCall, statementReceiverReference,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues) && !voidBody && !byValueParameterField) {
      return ExistentialReturn{zc::mv(ZC_ASSERT_NONNULL(aggregate)),
                               zc::mv(ZC_ASSERT_NONNULL(returnErasure))};
    }
    // Aggregate field projection return.
    if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
        aggregate != zc::none && localFieldProjection != zc::none && localReference != zc::none &&
        allNone(call, receiverCall, literal, parameterReference, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return AggregateFieldProjectionReturn{zc::mv(ZC_ASSERT_NONNULL(aggregate)),
                                            zc::mv(ZC_ASSERT_NONNULL(local)),
                                            zc::mv(ZC_ASSERT_NONNULL(localFieldProjection)),
                                            zc::mv(ZC_ASSERT_NONNULL(localReference))};
    }
    // Conditional-local-write definite-assignment diamond:
    // `let v: T; if (c) { v = a; } else { v = b; } return v;`, or the same
    // diamond over a binding that already holds a value
    // (`mut v: T = 10; if (v < 20) { v = a; } else { v = b; } return v;`),
    // where both arm writes are per-path Overwrite. The flat write list is
    // empty either way (the arm writes are nested in the IfStmt and carried
    // on dedicated shape fields), so it cannot reach the flat
    // LocalWriteReturn guard. This transaction lowers literal/parameter arm
    // values and a bare-bool-parameter or foldable scalar-comparison
    // condition; any other admitted-but-unlowered leaf falls through to the
    // capability drain (ZOM4099), never an incident.
    if (shape.isConditionalLocalWrite && local != zc::none && localReference != zc::none &&
        localWrites.size() == 0 && localWriteValues.size() == 0 &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                unsafeBlockSpan)) {
      const identity::SemanticTypeId targetType = ZC_ASSERT_NONNULL(local).type;
      struct DiamondArm {
        HirLocalWriteStatement write;
        PendingLocalWriteValue value;
      };
      bool diamondSkip = false;
      bool diamondReject = false;
      // Resolve one arm assignment to an Initialize write plus a literal or
      // parameter copy value. diamondSkip means the leaf is valid source the
      // lowering does not emit yet (fall through to ZOM4099); diamondReject
      // means a required checker fact was missing (internal invalid fact).
      auto resolveDiamondArm = [&](ast::NodeId assignmentNode) -> zc::Maybe<DiamondArm> {
        const auto& assignment = tree.node(assignmentNode);
        const ast::NodeId rhsNode(assignment.payload.words[ast::kAssignmentExprRhsWord]);
        auto assignmentSpan = compactRange(assignment.range);
        auto valueSpan = compactRange(tree.node(rhsNode).range);
        if (assignmentSpan == zc::none || valueSpan == zc::none) {
          diamondReject = true;
          return zc::none;
        }
        PendingLocalWriteValue writeValue;
        if (isScalarLiteral(tree.node(rhsNode).kind)) {
          auto literalIndex = facts.literals().indexOf(rhsNode);
          if (literalIndex == zc::none) {
            diamondReject = true;
            return zc::none;
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
          const auto& sourceLiteral = facts.literals().entries()[literalSlot].value;
          if (sourceLiteral.type != targetType ||
              !spanMatches(sourceLiteral.sourceSpan, ZC_ASSERT_NONNULL(valueSpan))) {
            diamondReject = true;
            return zc::none;
          }
          writeValue.literal = sourceLiteral.literal.clone();
        } else if (tree.node(rhsNode).kind == ast::SyntaxKind::IdentExpr) {
          auto parameter = resolvedCallableParameter(bound.bindings(), rhsNode);
          if (parameter == zc::none) {
            // An identifier that is not a parameter is the target local or
            // an earlier local this transaction does not lower.
            diamondSkip = true;
            return zc::none;
          }
          identity::CallableParameterId handle;
          ZC_IF_SOME(value, parameter) { handle = value; }
          auto authority = registries.callableParameter(handle);
          if (authority == zc::none) {
            diamondReject = true;
            return zc::none;
          }
          bool parameterMatches = false;
          ZC_IF_SOME(entry, authority) {
            for (const auto& candidate : parameters) {
              if (candidate.key == entry.key() && candidate.type == targetType) {
                parameterMatches = true;
              }
            }
            if (parameterMatches) {
              writeValue.parameter = HirParameterReferenceExpression{
                  HirNodeId(), entry.key().clone(), targetType, HirValueCategory::Place,
                  ZC_ASSERT_NONNULL(valueSpan)};
            }
          }
          if (!parameterMatches) {
            diamondReject = true;
            return zc::none;
          }
        } else {
          diamondSkip = true;
          return zc::none;
        }
        // A binding that already has an initializer is overwritten on each
        // path; the late-init form performs the first write on each path.
        const auto writeKind = shape.conditionalLocalWriteOverwrites
                                   ? HirLocalWriteKind::Overwrite
                                   : HirLocalWriteKind::Initialize;
        DiamondArm arm{HirLocalWriteStatement{
                           HirNodeId(), hirLocalId(1), zc::none, targetType, HirNodeId(), writeKind,
                           ZC_ASSERT_NONNULL(assignmentSpan), ZC_ASSERT_NONNULL(valueSpan)},
                       zc::mv(writeValue)};
        return arm;
      };
      auto resolveIfPresent = [&](bool present,
                                  ast::NodeId assignmentNode) -> zc::Maybe<DiamondArm> {
        if (!present) return zc::none;
        return resolveDiamondArm(assignmentNode);
      };
      auto thenArm = resolveIfPresent(!shape.thenArmMissing, shape.thenAssignment);
      auto elseArm = resolveIfPresent(!shape.elseArmMissing, shape.elseAssignment);
      const bool thenPresent = !shape.thenArmMissing;
      const bool elsePresent = !shape.elseArmMissing;
      zc::Maybe<HirParameterReferenceExpression> conditionParameter;
      zc::Maybe<PendingEqualityCondition> conditionComparison;
      zc::Maybe<ir::CompactSpan> conditionalSpan;
      if (!diamondSkip && !diamondReject) {
        const ast::NodeId condNode = shape.conditionalCondition;
        auto condSpan = compactRange(tree.node(shape.conditionalStatement).range);
        if (condSpan == zc::none) {
          diamondReject = true;
        } else {
          conditionalSpan = ZC_ASSERT_NONNULL(condSpan);
        }
        if (!diamondReject && tree.node(condNode).kind == ast::SyntaxKind::IdentExpr) {
          auto parameter = resolvedCallableParameter(bound.bindings(), condNode);
          auto condTypeIndex = facts.nodeTypes().indexOf(condNode);
          if (parameter == zc::none || condTypeIndex == zc::none) {
            diamondSkip = true;
          } else {
            identity::CallableParameterId handle;
            ZC_IF_SOME(value, parameter) { handle = value; }
            auto authority = registries.callableParameter(handle);
            size_t condTypeSlot = 0;
            ZC_IF_SOME(index, condTypeIndex) { condTypeSlot = index; }
            const auto condType = facts.nodeTypes().entries()[condTypeSlot].value;
            bool parameterMatches = false;
            ZC_IF_SOME(entry, authority) {
              for (const auto& candidate : parameters) {
                if (candidate.key == entry.key() && candidate.type == condType) {
                  parameterMatches = true;
                }
              }
              if (parameterMatches && isBoolSemanticType(checkedTypes, condType)) {
                auto conditionReferenceSpan = compactRange(tree.node(condNode).range);
                if (conditionReferenceSpan == zc::none) {
                  diamondReject = true;
                } else {
                  conditionParameter = HirParameterReferenceExpression{
                      HirNodeId(), entry.key().clone(), condType, HirValueCategory::Place,
                      ZC_ASSERT_NONNULL(conditionReferenceSpan)};
                }
              }
            }
            if (conditionParameter == zc::none) diamondSkip = true;
          }
        } else if (!diamondReject && tree.node(condNode).kind == ast::SyntaxKind::BinaryExpr) {
          const auto& condBinary = tree.node(condNode);
          const ast::NodeId condLhs(condBinary.payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId condRhs(condBinary.payload.words[ast::kBinaryExprRhsWord]);
          auto condResultTypeIndex = facts.nodeTypes().indexOf(condNode);
          auto condCallIndex = facts.calls().indexOf(condNode);
          auto condLhsTypeIndex = facts.nodeTypes().indexOf(condLhs);
          auto condRhsTypeIndex = facts.nodeTypes().indexOf(condRhs);
          if (condResultTypeIndex == zc::none || condCallIndex == zc::none ||
              condLhsTypeIndex == zc::none || condRhsTypeIndex == zc::none ||
              !tree.contains(condLhs) || !tree.contains(condRhs)) {
            diamondReject = true;
          } else {
            size_t resultSlot = 0;
            size_t callSlot = 0;
            size_t lhsTypeSlot = 0;
            size_t rhsTypeSlot = 0;
            ZC_IF_SOME(index, condResultTypeIndex) { resultSlot = index; }
            ZC_IF_SOME(index, condCallIndex) { callSlot = index; }
            ZC_IF_SOME(index, condLhsTypeIndex) { lhsTypeSlot = index; }
            ZC_IF_SOME(index, condRhsTypeIndex) { rhsTypeSlot = index; }
            const auto resultType = facts.nodeTypes().entries()[resultSlot].value;
            const auto lhsType = facts.nodeTypes().entries()[lhsTypeSlot].value;
            const auto rhsType = facts.nodeTypes().entries()[rhsTypeSlot].value;
            const auto& selected =
                facts.calls().entries()[callSlot].value.invocation.selected.variant();
            if (!selected.is<checker::checked::PrimitiveCallable>()) {
              diamondReject = true;
            } else {
              const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
              // Resolve one comparison leaf: literal or parameter only.
              auto resolveCondLeaf =
                  [&](ast::NodeId leafNode,
                      identity::SemanticTypeId leafType) -> zc::Maybe<PendingConditionalArm> {
                auto leafSpan = compactRange(tree.node(leafNode).range);
                if (leafSpan == zc::none) {
                  diamondReject = true;
                  return zc::none;
                }
                if (isScalarLiteral(tree.node(leafNode).kind)) {
                  auto leafLiteralIndex = facts.literals().indexOf(leafNode);
                  if (leafLiteralIndex == zc::none) {
                    diamondReject = true;
                    return zc::none;
                  }
                  size_t leafSlot = 0;
                  ZC_IF_SOME(index, leafLiteralIndex) { leafSlot = index; }
                  const auto& leafLiteral = facts.literals().entries()[leafSlot].value;
                  if (leafLiteral.type != leafType) {
                    diamondReject = true;
                    return zc::none;
                  }
                  return PendingConditionalArm{
                      leafLiteral.literal.clone(), zc::none, zc::none, leafType,
                      ZC_ASSERT_NONNULL(leafSpan), zc::none, leafNode};
                }
                if (tree.node(leafNode).kind == ast::SyntaxKind::IdentExpr) {
                  auto parameter = resolvedCallableParameter(bound.bindings(), leafNode);
                  if (parameter == zc::none) {
                    // A condition leaf may also read the diamond's own
                    // target local (`if (s < 20) { s = 41; }`), which is
                    // already live on every path that reaches the test.
                    auto targetLocal = resolvedOwnerLocal(bound.bindings(), leafNode);
                    if (targetLocal == zc::none) {
                      diamondSkip = true;
                      return zc::none;
                    }
                    if (ZC_ASSERT_NONNULL(targetLocal) !=
                        resolvedOwnerLocal(bound.bindings(), shape.value)) {
                      diamondSkip = true;
                      return zc::none;
                    }
                    // Reading the target in the condition is only sound when
                    // the binding already holds a value. In the late-init
                    // form this test reads an unassigned slot, which the
                    // definite-assignment rail owns; this transaction does
                    // not emit it, so it declines rather than building a
                    // reference to a dead local.
                    if (!shape.conditionalLocalWriteOverwrites) {
                      diamondSkip = true;
                      return zc::none;
                    }
                    return PendingConditionalArm{
                        zc::none,
                        zc::none,
                        HirLocalReferenceExpression{HirNodeId(), hirLocalId(1), leafType,
                                                    HirValueCategory::Place,
                                                    ZC_ASSERT_NONNULL(leafSpan)},
                        leafType,
                        ZC_ASSERT_NONNULL(leafSpan),
                        zc::none,
                        leafNode};
                  }
                  identity::CallableParameterId leafHandle;
                  ZC_IF_SOME(value, parameter) { leafHandle = value; }
                  auto leafAuthority = registries.callableParameter(leafHandle);
                  zc::Maybe<PendingConditionalArm> leafArm;
                  ZC_IF_SOME(entry, leafAuthority) {
                    bool leafMatches = false;
                    for (const auto& candidate : parameters) {
                      if (candidate.key == entry.key() && candidate.type == leafType) {
                        leafMatches = true;
                      }
                    }
                    if (leafMatches) {
                      auto reference = HirParameterReferenceExpression{
                          HirNodeId(), entry.key().clone(), leafType, HirValueCategory::Place,
                          ZC_ASSERT_NONNULL(leafSpan)};
                      leafArm =
                          PendingConditionalArm{zc::none, zc::mv(reference),           zc::none,
                                                leafType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                                                leafNode};
                    }
                  }
                  if (leafArm == zc::none) diamondReject = true;
                  return leafArm;
                }
                diamondSkip = true;
                return zc::none;
              };
              auto leftLeaf = resolveCondLeaf(condLhs, lhsType);
              auto rightLeaf = resolveCondLeaf(condRhs, rhsType);
              if (!diamondSkip && !diamondReject && leftLeaf != zc::none && rightLeaf != zc::none &&
                  isScalarComparisonOperation(operation) &&
                  isBoolSemanticType(checkedTypes, resultType) && lhsType == rhsType) {
                auto comparisonSpan = compactRange(tree.node(condNode).range);
                if (comparisonSpan == zc::none) {
                  diamondReject = true;
                } else {
                  conditionComparison =
                      PendingEqualityCondition{zc::mv(ZC_ASSERT_NONNULL(leftLeaf)),
                                               zc::mv(ZC_ASSERT_NONNULL(rightLeaf)),
                                               lhsType,
                                               resultType,
                                               operation,
                                               ZC_ASSERT_NONNULL(comparisonSpan),
                                               false,
                                               condNode};
                }
              } else if (!diamondReject) {
                diamondSkip = true;
              }
            }
          }
        } else if (!diamondReject) {
          diamondSkip = true;
        }
      }
      if (diamondReject) {
        diamondFactReject = true;
        return GenericShape{};
      }
      if (!diamondSkip && (thenArm != zc::none || elseArm != zc::none) &&
          (thenPresent == (thenArm != zc::none)) && (elsePresent == (elseArm != zc::none)) &&
          ((conditionParameter != zc::none) != (conditionComparison != zc::none)) &&
          conditionalSpan != zc::none) {
        return ConditionalLocalWriteReturn{
            zc::mv(ZC_ASSERT_NONNULL(local)),
            thenPresent
                ? zc::Maybe<HirLocalWriteStatement>(zc::mv(ZC_ASSERT_NONNULL(thenArm).write))
                : zc::none,
            elsePresent
                ? zc::Maybe<HirLocalWriteStatement>(zc::mv(ZC_ASSERT_NONNULL(elseArm).write))
                : zc::none,
            thenPresent
                ? zc::Maybe<PendingLocalWriteValue>(zc::mv(ZC_ASSERT_NONNULL(thenArm).value))
                : zc::none,
            elsePresent
                ? zc::Maybe<PendingLocalWriteValue>(zc::mv(ZC_ASSERT_NONNULL(elseArm).value))
                : zc::none,
            zc::mv(ZC_ASSERT_NONNULL(localReference)),
            zc::mv(conditionParameter),
            zc::mv(conditionComparison),
            thenPresent,
            elsePresent,
            shape.conditionalLocalWriteOverwrites
                ? zc::mv(literal)
                : zc::Maybe<checker::checked::CanonicalConstValue>{},
            shape.thenAssignment,
            shape.elseAssignment,
            shape.thenValue,
            shape.elseValue,
            shape.conditionalStatement,
            zc::mv(ZC_ASSERT_NONNULL(conditionalSpan))};
      }
      // The recognizer claims this diamond but the lowering above did not
      // produce a carrier. The verifier re-derives the diamond from syntax,
      // so a generic fallthrough is an internal error, not a drain.
      diamondLoweringUnsupported = true;
      ZC_IF_SOME(candidateSpan, compactRange(tree.node(shape.conditionalStatement).range)) {
        diamondLoweringSpan = candidateSpan;
      }
    }
    // Local write return.
    if (local != zc::none && localWrites.size() != 0 &&
        localWrites.size() == localWriteValues.size() && localReference != zc::none &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                unsafeBlockSpan)) {
      bool writesArePlain = true;
      for (const auto& write : localWrites) {
        if (write.field != zc::none) writesArePlain = false;
      }
      const bool bindingInitialized = ZC_ASSERT_NONNULL(local).initializer != zc::none;
      const bool initializerIsLiteral = literal != zc::none && parameterReference == zc::none;
      const bool initializerIsParameter = literal == zc::none && parameterReference != zc::none;
      // An initializer-less binding is initialized by its first write.
      // Slice 1 admits only scalar (literal/parameter) write values on that
      // path; a binary write would read the uninitialized target and stays
      // on the fail-closed GenericShape drain.
      bool lateWritesAreScalar = false;
      if (!bindingInitialized) {
        lateWritesAreScalar = true;
        for (const auto& writeValue : localWriteValues) {
          if (writeValue.literal == zc::none && writeValue.parameter == zc::none) {
            lateWritesAreScalar = false;
            break;
          }
        }
      }
      const bool literalInitializerFamily = bindingInitialized && initializerIsLiteral;
      const bool parameterInitializerFamily = bindingInitialized && initializerIsParameter;
      const bool lateInitializerFamily = !bindingInitialized && lateWritesAreScalar;
      if (writesArePlain &&
          (literalInitializerFamily || parameterInitializerFamily || lateInitializerFamily)) {
        return LocalWriteReturn{
            zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal),
            zc::mv(parameterReference),       zc::mv(localWrites),
            zc::mv(localWriteValues),         zc::mv(ZC_ASSERT_NONNULL(localReference))};
      }
    }
    // Local field projection return (aggregate field-write family).
    if (local != zc::none && localWrites.size() != 0 &&
        localWrites.size() == localWriteValues.size() && localFieldProjection != zc::none &&
        localReference == zc::none &&
        allNone(call, receiverCall, parameterReborrow, localBorrow, comparisonReturn,
                loops.loopBodyReturn, loops.comparisonLoopBodyReturn, unsafeBlockSpan)) {
      const bool initializedByAggregate = ZC_ASSERT_NONNULL(local).initializer != zc::none &&
                                          aggregate != zc::none && literal == zc::none &&
                                          parameterReference == zc::none;
      const bool uninitializedLocal = ZC_ASSERT_NONNULL(local).initializer == zc::none &&
                                      aggregate == zc::none && literal == zc::none &&
                                      parameterReference == zc::none;
      bool writesAreLiteralFields = initializedByAggregate || uninitializedLocal;
      if (writesAreLiteralFields) {
        for (size_t index = 0; index < localWrites.size(); ++index) {
          const auto& write = localWrites[index];
          const auto& writeValue = localWriteValues[index];
          if (write.field == zc::none || writeValue.literal == zc::none ||
              writeValue.parameter != zc::none || writeValue.binary != zc::none) {
            writesAreLiteralFields = false;
            break;
          }
        }
      }
      if (writesAreLiteralFields) {
        return LocalFieldProjectionReturn{zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(aggregate),
                                          zc::mv(localWrites), zc::mv(localWriteValues),
                                          zc::mv(ZC_ASSERT_NONNULL(localFieldProjection))};
      }
    }
    // Direct call family.
    if (call != zc::none && literal != zc::none && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference == zc::none &&
        aggregate == zc::none && allNone(receiverCall, receiverSelfCall, parameterReference) &&
        callFieldsClear) {
      return DirectScalarLocalCallReturn{zc::mv(ZC_ASSERT_NONNULL(call)),
                                         zc::mv(ZC_ASSERT_NONNULL(literal)),
                                         zc::mv(ZC_ASSERT_NONNULL(local))};
    }
    if (call != zc::none && aggregate != zc::none && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference == zc::none &&
        receiverCall == zc::none && receiverSelfCall == zc::none && literal == zc::none &&
        parameterReference == zc::none && callFieldsClear) {
      return DirectAggregateCallReturn{zc::mv(ZC_ASSERT_NONNULL(call)),
                                       zc::mv(ZC_ASSERT_NONNULL(aggregate)),
                                       zc::mv(ZC_ASSERT_NONNULL(local))};
    }
    if (call != zc::none && initializerCall != zc::none && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference == zc::none &&
        aggregate == zc::none &&
        allNone(receiverCall, receiverSelfCall, literal, parameterReference) && callFieldsClear) {
      return DirectExistentialCallReturn{zc::mv(ZC_ASSERT_NONNULL(call)),
                                         zc::mv(ZC_ASSERT_NONNULL(initializerCall)),
                                         zc::mv(ZC_ASSERT_NONNULL(local))};
    }
    if (call != zc::none && local == zc::none &&
        allNone(receiverCall, aggregate, localReference, literal, parameterReference) &&
        callFieldsClear) {
      if (shape.returnsErrorPropagateCall) {
        return ErrorPropagateCallReturn{zc::mv(ZC_ASSERT_NONNULL(call))};
      }
      if (shape.returnsErrorUnwrapCall) {
        return ErrorUnwrapCallReturn{zc::mv(ZC_ASSERT_NONNULL(call)), zc::none, zc::none};
      }
      return DirectCallReturn{zc::mv(ZC_ASSERT_NONNULL(call))};
    }
    if (call != zc::none && local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
        localReference != zc::none &&
        allNone(receiverCall, aggregate, literal, parameterReference) && callFieldsClear) {
      return DirectCallInitializerReturn{zc::mv(ZC_ASSERT_NONNULL(call)),
                                         zc::mv(ZC_ASSERT_NONNULL(local)),
                                         zc::mv(ZC_ASSERT_NONNULL(localReference))};
    }
    // Discarded receiver call + trailing receiver call return.
    if (statementReceiverCall != zc::none && statementReceiverReference != zc::none &&
        receiverCall != zc::none && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && aggregate != zc::none &&
        localReference != zc::none &&
        allNone(call, literal, parameterReference, parameterFieldWrite) &&
        allEmpty(localWrites, localWriteValues) &&
        allNone(localFieldProjection, parameterReborrow, localBorrow, comparisonReturn,
                loops.loopBodyReturn, loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        !voidBody) {
      return DiscardedReceiverCall{zc::mv(ZC_ASSERT_NONNULL(statementReceiverCall)),
                                   zc::mv(ZC_ASSERT_NONNULL(statementReceiverReference)),
                                   zc::mv(ZC_ASSERT_NONNULL(receiverCall)),
                                   zc::mv(ZC_ASSERT_NONNULL(local)),
                                   zc::mv(ZC_ASSERT_NONNULL(aggregate)),
                                   zc::mv(ZC_ASSERT_NONNULL(localReference))};
    }
    // Receiver call return.
    if (receiverCall != zc::none && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference != zc::none &&
        (aggregate != zc::none) != (literal != zc::none) &&
        allNone(call, parameterReference, statementReceiverCall, statementReceiverReference) &&
        callFieldsClear) {
      return ReceiverCallReturn{zc::mv(ZC_ASSERT_NONNULL(receiverCall)),
                                zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(aggregate),
                                zc::mv(literal), zc::mv(ZC_ASSERT_NONNULL(localReference))};
    }
    // Receiver self call return.
    if (receiverSelfCall != zc::none && methodReceiver != zc::none &&
        allNone(local, localReference, aggregate, call, receiverCall, literal, parameterReference,
                parameterFieldProjection, parameterFieldWrite, parameterFieldWriteLiteral) &&
        callFieldsClear) {
      return ReceiverSelfCallReturn{zc::mv(ZC_ASSERT_NONNULL(receiverSelfCall))};
    }
    // Parameter receiver call return.
    if (receiverCall != zc::none && receiverCallParameterKey != zc::none &&
        receiverCallParameterSpan != zc::none &&
        ZC_ASSERT_NONNULL(receiverCall).interface != zc::none &&
        allNone(local, localReference, aggregate, literal, call, methodReceiver, receiverSelfCall,
                parameterReference) &&
        callFieldsClear) {
      return ParameterReceiverCallReturn{zc::mv(ZC_ASSERT_NONNULL(receiverCall)),
                                         zc::mv(ZC_ASSERT_NONNULL(receiverCallParameterKey)),
                                         zc::mv(ZC_ASSERT_NONNULL(receiverCallParameterSpan))};
    }
    // Loop body return.
    if (loops.loopBodyReturn != zc::none && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && localWrites.size() != 0 &&
        localWrites.size() == localWriteValues.size() && localReference != zc::none &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.comparisonLoopBodyReturn, unsafeBlockSpan)) {
      bool loopWritesArePlain = true;
      for (const auto& write : localWrites) {
        if (write.field != zc::none) loopWritesArePlain = false;
      }
      const bool loopInitializedByLeaf = (literal != zc::none) != (parameterReference != zc::none);
      if (loopWritesArePlain && loopInitializedByLeaf) {
        return LoopBodyReturn{zc::mv(ZC_ASSERT_NONNULL(loops.loopBodyReturn)),
                              zc::mv(ZC_ASSERT_NONNULL(local)),
                              zc::mv(literal),
                              zc::mv(parameterReference),
                              zc::mv(localWrites),
                              zc::mv(localWriteValues),
                              zc::mv(ZC_ASSERT_NONNULL(localReference))};
      }
    }
    // Comparison loop body return.
    if (loops.comparisonLoopBodyReturn != zc::none && local != zc::none &&
        ZC_ASSERT_NONNULL(local).initializer != zc::none && localWrites.size() != 0 &&
        localWrites.size() == localWriteValues.size() && localReference != zc::none &&
        allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, unsafeBlockSpan)) {
      bool loopWritesArePlain = true;
      for (const auto& write : localWrites) {
        if (write.field != zc::none) loopWritesArePlain = false;
      }
      const bool loopInitializedByLeaf = (literal != zc::none) != (parameterReference != zc::none);
      if (loopWritesArePlain && loopInitializedByLeaf) {
        return ComparisonLoopBodyReturn{zc::mv(ZC_ASSERT_NONNULL(loops.comparisonLoopBodyReturn)),
                                        zc::mv(ZC_ASSERT_NONNULL(local)),
                                        zc::mv(literal),
                                        zc::mv(parameterReference),
                                        zc::mv(localWrites),
                                        zc::mv(localWriteValues),
                                        zc::mv(ZC_ASSERT_NONNULL(localReference))};
      }
    }
    // For-loop return.
    if (loops.forLoopReturn != zc::none &&
        allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
                parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return ForLoopReturn{zc::mv(ZC_ASSERT_NONNULL(loops.forLoopReturn)),
                           zc::mv(ZC_ASSERT_NONNULL(literal))};
    }
    // For-loop accumulator return.
    if (loops.forLoopAccumulatorReturn != zc::none &&
        allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
                parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                loops.forLoopReturn, loops.forInLoopAccumulatorReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return ForLoopAccumulatorReturn{zc::mv(ZC_ASSERT_NONNULL(loops.forLoopAccumulatorReturn))};
    }
    // Nested for-loop accumulator return.
    if (loops.nestedForLoopAccumulatorReturn != zc::none &&
        allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
                parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                loops.forLoopReturn, loops.forLoopAccumulatorReturn,
                loops.forInLoopAccumulatorReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return NestedForLoopAccumulatorReturn{
          zc::mv(ZC_ASSERT_NONNULL(loops.nestedForLoopAccumulatorReturn))};
    }
    // For-in loop accumulator return.
    if (loops.forInLoopAccumulatorReturn != zc::none &&
        allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
                parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
                loops.forLoopReturn, loops.forLoopAccumulatorReturn,
                loops.nestedForLoopAccumulatorReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return ForInLoopAccumulatorReturn{
          zc::mv(ZC_ASSERT_NONNULL(loops.forInLoopAccumulatorReturn))};
    }
    // Bare parameter reborrow return.
    if (parameterReborrow != zc::none && allNone(local, literal, parameterReference, localBorrow) &&
        borrowCarriersClear) {
      return ParameterReborrowReturn{zc::mv(ZC_ASSERT_NONNULL(parameterReborrow))};
    }
    // Unsafe-block-wrapped scalar literal return.
    if (literal != zc::none && unsafeBlockSpan != zc::none &&
        allNone(local, parameterReference, parameterReborrow, localBorrow) && borrowCarriersClear) {
      return UnsafeScalarReturn{zc::mv(ZC_ASSERT_NONNULL(literal))};
    }
    // Raw-pointer write-read return.
    if (rawDereferenceWrite != zc::none && rawDereferenceSource != zc::none &&
        unsafeBlockSpan != zc::none && writeUnsafeBlockSpan != zc::none &&
        rawDereferenceWriteLiteral != zc::none &&
        allNone(literal, local, parameterReference, parameterReborrow, localBorrow) &&
        borrowCarriersClear) {
      return RawPointerWriteReturn{zc::mv(ZC_ASSERT_NONNULL(rawDereferenceWrite)),
                                   zc::mv(ZC_ASSERT_NONNULL(writeUnsafeBlockSpan)),
                                   zc::mv(ZC_ASSERT_NONNULL(rawDereferenceWriteLiteral)),
                                   zc::mv(ZC_ASSERT_NONNULL(rawDereferenceSource))};
    }
    // Raw-pointer dereference return.
    if (rawDereferenceSource != zc::none && unsafeBlockSpan != zc::none &&
        allNone(literal, local, parameterReference, parameterReborrow, localBorrow) &&
        borrowCarriersClear) {
      return RawDereferenceReturn{zc::mv(ZC_ASSERT_NONNULL(rawDereferenceSource))};
    }
    // Local-alias reborrow return.
    if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
        parameterReference != zc::none && parameterReborrow != zc::none && literal == zc::none &&
        localBorrow == zc::none && borrowCarriersClear) {
      return LocalAliasReborrowReturn{zc::mv(ZC_ASSERT_NONNULL(local)),
                                      zc::mv(ZC_ASSERT_NONNULL(parameterReference)),
                                      zc::mv(ZC_ASSERT_NONNULL(parameterReborrow))};
    }
    // Local borrow return.
    if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
        localBorrow != zc::none && parameterReborrow == zc::none &&
        allNone(call, receiverCall, aggregate, localReference, localFieldProjection,
                comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn) &&
        allEmpty(localWrites, localWriteValues) &&
        ((literal != zc::none) != (parameterReference != zc::none))) {
      return LocalBorrowReturn{zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal),
                               zc::mv(parameterReference), zc::mv(ZC_ASSERT_NONNULL(localBorrow))};
    }
    // Uninitialized local reference return. The binding has no initializer;
    // the ownership checker rejects the read (ZOM4093), but HIR must still
    // construct the binding for the checker to validate.
    if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer == zc::none &&
        localReference != zc::none &&
        allNone(literal, call, receiverCall, aggregate, localFieldProjection, parameterReference,
                parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return UninitializedLocalReturn{zc::mv(ZC_ASSERT_NONNULL(local)),
                                      zc::mv(ZC_ASSERT_NONNULL(localReference))};
    }
    // Uninitialized local field projection return. Mirrors the
    // uninitialized local reference return for field projections.
    if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer == zc::none &&
        localFieldProjection != zc::none &&
        allNone(literal, call, receiverCall, aggregate, localReference, parameterReference,
                parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
                loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
        allEmpty(localWrites, localWriteValues)) {
      return UninitializedFieldProjectionReturn{zc::mv(ZC_ASSERT_NONNULL(local)),
                                                zc::mv(ZC_ASSERT_NONNULL(localFieldProjection))};
    }
    // Catch-all: generic materializer shape.
    return GenericShape{zc::mv(literal),
                        zc::mv(local),
                        zc::mv(aggregate),
                        zc::mv(localWrites),
                        zc::mv(localWriteValues),
                        zc::mv(localReference),
                        zc::mv(localFieldProjection),
                        zc::mv(parameterReference),
                        zc::mv(parameterReborrow),
                        zc::mv(localBorrow),
                        zc::mv(comparisonReturn),
                        shape.returnsErrorUnwrapCall};
  };
  // selectShape() reads methodReceiver, so it must run before the
  // PendingFunctionDeclaration constructor moves it. C++ argument
  // evaluation order is unspecified, so calling selectShape() inside the
  // constructor argument list would race with zc::mv(methodReceiver).
  auto selectedShape = selectShape();
  if (diamondFactReject) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         ordinal + 2);
  }
  if (diamondLoweringUnsupported) {
    return rejectHirCapability<HirModuleCandidate>(
        definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
        diamondLoweringSpan != zc::none ? sourceFiles.expand(ZC_ASSERT_NONNULL(diamondLoweringSpan))
                                        : definition.source.clone());
  }
  pendingFunctions.add(PendingFunctionDeclaration{
      definition.definition, definition.node, functionResultType, zc::mv(parameters),
      zc::mv(methodReceiver), zc::mv(visibilityValue), linkageValue, compactSpan(definition.source),
      bodySpanValue, returnSpanValue, valueSpanValue, zc::mv(orderingKey), shape.body,
      shape.returnStatement, shape.value, zc::mv(unsafeBlockSpan), zc::mv(selectedShape)});
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
