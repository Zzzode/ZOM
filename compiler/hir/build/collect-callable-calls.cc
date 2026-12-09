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

namespace {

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

}  // namespace

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::appendDynCallArgument(
    ast::NodeId argumentNode, const checker::checked::CheckedArgumentFact& argument,
    zc::Vector<HirDirectCallArgument>& lowered) {
  const auto span = context.compactRange(tree.node(argumentNode).range);
  const auto type = context.facts.nodeTypes().entryFor(argumentNode);
  if (span == zc::none || type == zc::none) return missingFact();
  if (argument.sourceNode != argumentNode || argument.sourceType != ZC_ASSERT_NONNULL(type).value ||
      argument.parameterType != argument.sourceType || argument.adjustment != zc::none) {
    return invalidFact();
  }
  const auto sourceSpan = ZC_ASSERT_NONNULL(span);
  ZC_IF_SOME(literal, context.facts.literals().entryFor(argumentNode)) {
    if (literal.value.type != argument.sourceType ||
        !context.spanMatches(literal.value.sourceSpan, sourceSpan)) {
      return invalidFact();
    }
    lowered.add(HirDirectCallArgument{argument.sourceType, literal.value.literal.clone(), zc::none,
                                      zc::none, zc::none, zc::none, sourceSpan});
    return zc::none;
  }
  ZC_IF_SOME(handle, resolvedCallableParameter(context.bound.bindings(), argumentNode)) {
    ZC_IF_SOME(authority, context.registries.callableParameter(handle)) {
      for (const auto& parameter : parameters) {
        if (parameter.key == authority.key() && parameter.type == argument.sourceType) {
          lowered.add(HirDirectCallArgument{argument.sourceType, zc::none, authority.key().clone(),
                                            zc::none, zc::none, zc::none, sourceSpan});
          return zc::none;
        }
      }
    }
    return invalidFact();
  }
  return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                 ir::IrFailureKind::UnsupportedSourceConstruct,
                                                 context.sourceFiles.expand(sourceSpan));
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectCallFacts() {
  ast::NodeId callNode = shape.value;
  if (!shape.returnsReceiverCall && !shape.returnsDirectAggregateCall &&
      !shape.returnsDirectScalarLocalCall && !shape.returnsDirectExistentialCall) {
    ZC_IF_SOME(initializer, shape.localInitializer) { callNode = initializer; }
  }
  if (!tree.contains(callNode)) { return missingFact(); }
  // The receiver self-call branch already assembles its call record from
  // the implicit header receiver; it must not re-enter the owner-local call
  // machinery below. An enum tuple-variant construction has no Call fact
  // (the constructor is not invoked); its aggregate is already built above,
  // so it skips the call machinery as well.
  if (!shape.returnsReceiverSelfCall && !isEnumConstructionCall(tree, callNode) &&
      tree.node(callNode).kind == ast::SyntaxKind::CallExpression) {
    const auto& sourceCall = tree.node(callNode);
    auto callSpan = context.compactRange(sourceCall.range);
    const ast::NodeId calleeNode(sourceCall.payload.words[ast::kCallExpressionCalleeWord]);
    const ast::NodeList typeArguments{
        sourceCall.payload.words[ast::kCallExpressionTypeArgsFirstWord],
        sourceCall.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
    const ast::NodeList arguments{sourceCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                  sourceCall.payload.words[ast::kCallExpressionArgsSizeWord]};
    auto calleeTypeIndex = context.facts.nodeTypes().indexOf(calleeNode);
    auto checkedCallIndex = context.facts.calls().indexOf(callNode);
    auto callKey = context.checkedNodeKey(tree, callNode);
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
      const auto& moveInvocation = context.facts.calls().entries()[callSlot].value.invocation;
      if (moveInvocation.receiverMode != zc::none &&
          ZC_ASSERT_NONNULL(moveInvocation.receiverMode) == checker::checked::ReceiverMode::Move &&
          !(shape.returnsReceiverCall && shape.localInitializer != zc::none)) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, context.registries,
            ir::IrFailureKind::UnsupportedSourceConstruct,
            context.sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
      }
    }
    if (shape.returnsReceiverCall || shape.returnsParameterReceiverCall) {
      if (!shape.returnsParameterReceiverCall) {
        const ast::NodeId receiverNode(
            tree.node(calleeNode).payload.words[ast::kMemberExpressionObjectWord]);
        auto receiverTypeIndex = context.facts.nodeTypes().indexOf(receiverNode);
        auto memberIndex = context.facts.members().indexOf(calleeNode);
        auto receiverBinding = resolvedOwnerLocal(context.bound.bindings(), receiverNode);
        auto dispatchIndex = context.findDispatchFact(ZC_ASSERT_NONNULL(callKey));
        // A devirtualized-erase local carries the concrete type as its
        // initializer type, while the receiver IdentExpr reads the erased
        // `dyn Interface` type. The type-match guard below verifies
        // local-vs-receiver type identity for ordinary receiver calls; skip
        // it for devirtualized erases where the two types differ by design.
        bool devirtualizedErase = false;
        ZC_IF_SOME(initializer, shape.localInitializer) {
          for (const auto& erased : context.devirtualizedEraseInitializers) {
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
                 context.facts.nodeTypes().entries()[ZC_ASSERT_NONNULL(receiverTypeIndex)].value)) {
          return missingFact();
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
        const auto& member = context.facts.members().entries()[memberSlot].value;
        const auto& invocation = context.facts.calls().entries()[checkedCallSlot].value.invocation;
        const auto& selected = invocation.selected.variant();
        const auto& dispatch = context.dispatchRows[dispatchSlot];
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
             member.receiverType != context.facts.nodeTypes().entries()[receiverTypeSlot].value) ||
            member.memberType != context.facts.nodeTypes().entries()[calleeTypeSlot].value ||
            member.adjustment != zc::none || invocation.calleeType != member.memberType ||
            invocation.successType != valueType || invocation.resultType != valueType ||
            invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
            invocation.receiverAdjustment == zc::none ||
            invocation.arguments.size() != arguments.size || invocation.substitutions != zc::none ||
            invocation.witnesses != zc::none || invocation.raises != zc::none ||
            !dispatchOwnerMatches || dispatch.fact.receiver == zc::none ||
            dispatch.fact.arguments.size() != arguments.size ||
            dispatch.fact.successType != valueType || dispatch.fact.resultType != valueType ||
            dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
            dispatch.fact.raises != zc::none ||
            !context.spanMatches(context.facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                                 ZC_ASSERT_NONNULL(callSpan)) ||
            !context.spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
          return invalidFact();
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
                      definition.definition, context.registries,
                      ir::IrFailureKind::UnsupportedSourceConstruct,
                      context.sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
                }
                if (receiver.sourceNode != receiverNode ||
                    (!erasedReceiver &&
                     receiver.sourceType !=
                         context.facts.nodeTypes().entries()[receiverTypeSlot].value) ||
                    receiver.adjustment != zc::none || adjustment.source != receiver.sourceType ||
                    adjustment.destination != receiver.parameterType ||
                    adjustment.steps.size() != 1 ||
                    adjustment.steps[0] != checker::checked::ReceiverAdjustmentStep::MoveValue) {
                  return invalidFact();
                }
                auto moveParameter = context.checkedTypes.get(receiver.parameterType);
                if (!moveParameter.is<type::SemanticTypeLookup>() ||
                    !moveParameter.get<type::SemanticTypeLookup>()
                         .data()
                         .is<type::semantic::NominalTypeData>() ||
                    receiver.parameterType != receiver.sourceType) {
                  return invalidFact();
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
                      definition.definition, context.registries,
                      ir::IrFailureKind::UnsupportedSourceConstruct,
                      context.sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
                }
                auto receiverParameter = context.checkedTypes.get(receiver.parameterType);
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
                  return invalidFact();
                }
                if (receiver.sourceNode != receiverNode ||
                    (!erasedReceiver &&
                     receiver.sourceType !=
                         context.facts.nodeTypes().entries()[receiverTypeSlot].value) ||
                    receiver.adjustment != zc::none || mode != expectedMode ||
                    adjustment.source != receiver.sourceType ||
                    adjustment.destination != receiver.parameterType ||
                    adjustment.steps.size() != 1 || adjustment.steps[0] != expectedStep) {
                  return invalidFact();
                }
                zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
                steps.add(expectedStep);
                zc::Vector<HirDirectCallArgument> callArguments;
                const auto argumentNodes = tree.list(arguments);
                for (size_t index = 0; index < argumentNodes.size(); ++index) {
                  const auto argument = argumentNodes[index];
                  if (liveErase) {
                    ZC_IF_SOME(failure, appendDynCallArgument(argument, invocation.arguments[index],
                                                              callArguments)) {
                      return zc::mv(failure);
                    }
                    continue;
                  }
                  auto argumentTypeIndex = context.facts.nodeTypes().indexOf(argument);
                  auto literalIndex = context.facts.literals().indexOf(argument);
                  auto argumentSpan = context.compactRange(tree.node(argument).range);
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
                      resolvedOwnerLocal(context.bound.bindings(), argumentObject) ==
                          receiverBinding;
                  if (isReceiverFieldArgument) {
                    auto argumentMemberIndex = context.facts.members().indexOf(argument);
                    if (argumentTypeIndex == zc::none || argumentMemberIndex == zc::none ||
                        argumentSpan == zc::none) {
                      return missingFact();
                    }
                    size_t argumentTypeSlot = 0;
                    size_t argumentMemberSlot = 0;
                    ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
                    ZC_IF_SOME(value, argumentMemberIndex) { argumentMemberSlot = value; }
                    const auto argumentType =
                        context.facts.nodeTypes().entries()[argumentTypeSlot].value;
                    const auto& argumentMember =
                        context.facts.members().entries()[argumentMemberSlot].value;
                    const auto& checkedArgument = invocation.arguments[index];
                    if (checkedArgument.sourceNode != argument ||
                        checkedArgument.sourceType != argumentType ||
                        checkedArgument.parameterType != argumentType ||
                        checkedArgument.adjustment != zc::none || argumentMember.node != argument ||
                        argumentMember.memberType != argumentType ||
                        argumentMember.receiverType != receiver.sourceType ||
                        argumentMember.adjustment != zc::none) {
                      return invalidFact();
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
                              return resolvedOwnerLocal(context.bound.bindings(), fieldObject) ==
                                     receiverBinding;
                            };
                            const bool leftField = isReceiverField(left);
                            const bool rightField = isReceiverField(right);
                            if (leftField != rightField) {
                              const ast::NodeId fieldOperand = leftField ? left : right;
                              const ast::NodeId literalOperand = leftField ? right : left;
                              if (isScalarLiteral(tree.node(literalOperand).kind)) {
                                auto argumentMemberIndex =
                                    context.facts.members().indexOf(fieldOperand);
                                auto comparisonLiteralIndex =
                                    context.facts.literals().indexOf(literalOperand);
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
                                      context.facts.nodeTypes().entries()[argumentTypeSlot].value;
                                  const auto& comparisonMember =
                                      context.facts.members().entries()[argumentMemberSlot].value;
                                  const auto& comparisonLiteral =
                                      context.facts.literals()
                                          .entries()[comparisonLiteralSlot]
                                          .value;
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
                  if (!tree.contains(argument) || !isScalarLiteral(tree.node(argument).kind)) {
                    return unsupportedBody();
                  }
                  if (argumentTypeIndex == zc::none || literalIndex == zc::none ||
                      argumentSpan == zc::none) {
                    return missingFact();
                  }
                  size_t argumentTypeSlot = 0;
                  size_t literalSlot = 0;
                  ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
                  ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
                  const auto argumentType =
                      context.facts.nodeTypes().entries()[argumentTypeSlot].value;
                  const auto& checkedArgument = invocation.arguments[index];
                  const auto& literal = context.facts.literals().entries()[literalSlot].value;
                  if (checkedArgument.sourceNode != argument ||
                      checkedArgument.sourceType != argumentType ||
                      checkedArgument.parameterType != argumentType ||
                      checkedArgument.adjustment != zc::none || literal.node != argument ||
                      literal.type != argumentType ||
                      !context.spanMatches(literal.sourceSpan, ZC_ASSERT_NONNULL(argumentSpan))) {
                    return invalidFact();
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
        auto receiverTypeIndex = context.facts.nodeTypes().indexOf(receiverNode);
        auto memberIndex = context.facts.members().indexOf(calleeNode);
        auto dispatchIndex = context.findDispatchFact(ZC_ASSERT_NONNULL(callKey));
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
          return missingFact();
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
        const auto& member = context.facts.members().entries()[memberSlot].value;
        const auto& invocation = context.facts.calls().entries()[checkedCallSlot].value.invocation;
        const auto& selected = invocation.selected.variant();
        const auto& dispatch = context.dispatchRows[dispatchSlot];
        const auto& target = dispatch.fact.target.variant();
        const auto& transform = dispatch.fact.resultTransform.variant();
        if (!selected.is<checker::checked::DynMethodCallable>() ||
            !target.is<checker::dispatch::DynMethodTarget>() ||
            !transform.is<checker::dispatch::IdentityResultTransform>() ||
            selected.get<checker::checked::DynMethodCallable>().method != member.member ||
            target.get<checker::dispatch::DynMethodTarget>().method != member.member ||
            member.node != calleeNode ||
            member.memberType != context.facts.nodeTypes().entries()[calleeTypeSlot].value ||
            member.adjustment != zc::none || invocation.calleeType != member.memberType ||
            invocation.successType != valueType || invocation.resultType != valueType ||
            invocation.receiver == zc::none || invocation.receiverMode == zc::none ||
            invocation.receiverAdjustment == zc::none ||
            invocation.arguments.size() != arguments.size || invocation.substitutions != zc::none ||
            invocation.witnesses != zc::none || invocation.raises != zc::none ||
            dispatch.fact.receiver == zc::none ||
            dispatch.fact.arguments.size() != arguments.size ||
            dispatch.fact.successType != valueType || dispatch.fact.resultType != valueType ||
            dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
            dispatch.fact.raises != zc::none ||
            !context.spanMatches(context.facts.calls().entries()[checkedCallSlot].value.sourceSpan,
                                 ZC_ASSERT_NONNULL(callSpan)) ||
            !context.spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan))) {
          return invalidFact();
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
                    definition.definition, context.registries,
                    ir::IrFailureKind::UnsupportedSourceConstruct,
                    context.sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
              }
              auto receiverParameter = context.checkedTypes.get(receiver.parameterType);
              if (!receiverParameter.is<type::SemanticTypeLookup>() ||
                  !receiverParameter.get<type::SemanticTypeLookup>()
                       .data()
                       .is<type::semantic::ReferenceTypeData>() ||
                  receiverParameter.get<type::SemanticTypeLookup>()
                          .data()
                          .get<type::semantic::ReferenceTypeData>()
                          .mutability != expectedMutability) {
                return invalidFact();
              }
              if (receiver.sourceNode != receiverNode ||
                  receiver.sourceType !=
                      context.facts.nodeTypes().entries()[receiverTypeSlot].value ||
                  receiver.adjustment != zc::none || mode != expectedMode ||
                  adjustment.source != receiver.sourceType ||
                  adjustment.destination != receiver.parameterType ||
                  adjustment.steps.size() != 1 || adjustment.steps[0] != expectedStep) {
                return invalidFact();
              }
              zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
              steps.add(expectedStep);
              zc::Vector<HirDirectCallArgument> callArguments;
              const auto argumentNodes = tree.list(arguments);
              for (size_t index = 0; index < argumentNodes.size(); ++index) {
                ZC_IF_SOME(failure,
                           appendDynCallArgument(argumentNodes[index], invocation.arguments[index],
                                                 callArguments)) {
                  return zc::mv(failure);
                }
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
                  resolvedCallableParameter(context.bound.bindings(), receiverNode);
              if (receiverParameterHandle == zc::none) { return missingFact(); }
              ZC_IF_SOME(handle, receiverParameterHandle) {
                auto authority = context.registries.callableParameter(handle);
                ZC_IF_SOME(entry, authority) {
                  for (const auto& parameter : parameters) {
                    if (parameter.key == entry.key() && parameter.type == receiver.sourceType) {
                      receiverCallParameterKey = entry.key().clone();
                    }
                  }
                }
              }
              if (receiverCallParameterKey == zc::none) { return invalidFact(); }
              auto receiverSpan = context.compactRange(tree.node(receiverNode).range);
              if (receiverSpan == zc::none) { return missingFact(); }
              receiverCallParameterSpan = ZC_ASSERT_NONNULL(receiverSpan);
            }
          }
        }
      }
      if (receiverCall == zc::none) { return missingFact(); }
      if (shape.hasDiscardedReceiverCallStatement &&
          ZC_ASSERT_NONNULL(receiverCall).receiverMode == checker::checked::ReceiverMode::Mutable) {
        // The discarded-call composition lowers a mutable statement call
        // followed only by a SHARED trailing borrow. A mutating trailing
        // call is well-formed source outside this slice; drain the owner
        // definition with the capability code here, in the builder, so the
        // shared-only verifier and MIR gates below never see it and fail it
        // as an invalid-fact invariant.
        return unsupportedBody();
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
          return invalidFact();
        }
        const auto& statementSourceCall = tree.node(statementCall);
        auto statementCallSpan = context.compactRange(statementSourceCall.range);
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
          return invalidFact();
        }
        const ast::NodeId statementReceiverNode(
            tree.node(statementCallee).payload.words[ast::kMemberExpressionObjectWord]);
        const ast::NodeId trailingCallee(
            tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
        const ast::NodeId trailingReceiverNode(
            tree.node(trailingCallee).payload.words[ast::kMemberExpressionObjectWord]);
        auto statementReceiverTypeIndex = context.facts.nodeTypes().indexOf(statementReceiverNode);
        auto statementCalleeTypeIndex = context.facts.nodeTypes().indexOf(statementCallee);
        auto statementMemberIndex = context.facts.members().indexOf(statementCallee);
        auto statementCallIndex = context.facts.calls().indexOf(statementCall);
        auto statementCallKey = context.checkedNodeKey(tree, statementCall);
        auto statementReceiverBinding =
            resolvedOwnerLocal(context.bound.bindings(), statementReceiverNode);
        auto trailingReceiverBinding =
            resolvedOwnerLocal(context.bound.bindings(), trailingReceiverNode);
        auto statementDispatchIndex =
            statementCallKey == zc::none
                ? zc::none
                : context.findDispatchFact(ZC_ASSERT_NONNULL(statementCallKey));
        // A devirtualized-erase local carries the concrete type as its
        // initializer type, while the statement receiver IdentExpr reads
        // the erased `dyn Interface` type. The type-match guard below
        // verifies local-vs-receiver type identity for ordinary receiver
        // calls; skip it for devirtualized erases where the two types
        // differ by design.
        bool stmtDevirtualizedErase = false;
        ZC_IF_SOME(initializer, shape.localInitializer) {
          for (const auto& erased : context.devirtualizedEraseInitializers) {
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
            !ownerLocalMatches(context.bound.definitions(),
                               ZC_ASSERT_NONNULL(statementReceiverBinding), shape.localPattern,
                               tree) ||
            (!stmtDevirtualizedErase &&
             ZC_ASSERT_NONNULL(local).type !=
                 context.facts.nodeTypes()
                     .entries()[ZC_ASSERT_NONNULL(statementReceiverTypeIndex)]
                     .value)) {
          return missingFact();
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
        const auto& statementMember = context.facts.members().entries()[statementMemberSlot].value;
        const auto& statementInvocation =
            context.facts.calls().entries()[statementCallSlot].value.invocation;
        const auto& statementSelected = statementInvocation.selected.variant();
        const auto& statementDispatch = context.dispatchRows[statementDispatchSlot];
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
            isUnitSemanticType(context.checkedTypes, statementInvocation.successType) &&
            isUnitSemanticType(context.checkedTypes, statementInvocation.resultType) &&
            isUnitSemanticType(context.checkedTypes, statementDispatch.fact.successType) &&
            isUnitSemanticType(context.checkedTypes, statementDispatch.fact.resultType);
        const bool statementSharedDevirt = stmtDevirtualizedErase &&
                                           statementInvocation.receiverMode != zc::none &&
                                           ZC_ASSERT_NONNULL(statementInvocation.receiverMode) ==
                                               checker::checked::ReceiverMode::Shared &&
                                           statementArguments.size == 0 && !statementResultUnit;
        if ((!statementArgumentAdmitted || !statementModeMutable || !statementResultUnit) &&
            !statementSharedDevirt) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, context.registries,
              ir::IrFailureKind::UnsupportedSourceConstruct,
              context.sourceFiles.expand(ZC_ASSERT_NONNULL(statementCallSpan)));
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
                 context.facts.nodeTypes().entries()[statementReceiverTypeSlot].value) ||
            statementMember.memberType !=
                context.facts.nodeTypes().entries()[statementCalleeTypeSlot].value ||
            statementMember.adjustment != zc::none ||
            statementInvocation.calleeType != statementMember.memberType ||
            (!statementSharedDevirt &&
             (!isUnitSemanticType(context.checkedTypes, statementInvocation.successType) ||
              !isUnitSemanticType(context.checkedTypes, statementInvocation.resultType) ||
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
             (!isUnitSemanticType(context.checkedTypes, statementDispatch.fact.successType) ||
              !isUnitSemanticType(context.checkedTypes, statementDispatch.fact.resultType))) ||
            statementDispatch.fact.substitutions != zc::none ||
            statementDispatch.fact.witnesses != zc::none ||
            statementDispatch.fact.raises != zc::none ||
            !context.spanMatches(
                context.facts.calls().entries()[statementCallSlot].value.sourceSpan,
                ZC_ASSERT_NONNULL(statementCallSpan)) ||
            !context.spanMatches(statementDispatch.fact.sourceSpan,
                                 ZC_ASSERT_NONNULL(statementCallSpan))) {
          return invalidFact();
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
                 context.facts.nodeTypes().entries()[statementReceiverTypeSlot].value) ||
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
          return invalidFact();
        }
        auto statementReceiverParameter =
            context.checkedTypes.get(statementCheckedReceiver.parameterType);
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
          return invalidFact();
        }
        auto statementReceiverSpan = context.compactRange(tree.node(statementReceiverNode).range);
        if (statementReceiverSpan == zc::none) { return missingFact(); }
        statementReceiverReference = HirLocalReferenceExpression{
            HirNodeId(), HirLocalId(), ZC_ASSERT_NONNULL(local).type, HirValueCategory::Place,
            ZC_ASSERT_NONNULL(statementReceiverSpan)};
        zc::Vector<checker::checked::ReceiverAdjustmentStep> statementSteps;
        statementSteps.add(stmtExpectedStep);
        zc::Vector<HirDirectCallArgument> statementCallArguments;
        for (size_t argumentIndex = 0; argumentIndex < statementArguments.size; ++argumentIndex) {
          const auto argument = tree.list(statementArguments)[argumentIndex];
          auto argumentTypeIndex = context.facts.nodeTypes().indexOf(argument);
          auto literalIndex = context.facts.literals().indexOf(argument);
          auto argumentSpan = context.compactRange(tree.node(argument).range);
          if (!tree.contains(argument) || !isScalarLiteral(tree.node(argument).kind)) {
            return unsupportedBody();
          }
          if (argumentTypeIndex == zc::none || literalIndex == zc::none ||
              argumentSpan == zc::none) {
            return missingFact();
          }
          size_t argumentTypeSlot = 0;
          size_t literalSlot = 0;
          ZC_IF_SOME(value, argumentTypeIndex) { argumentTypeSlot = value; }
          ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
          const auto argumentType = context.facts.nodeTypes().entries()[argumentTypeSlot].value;
          const auto& checkedArgument = statementInvocation.arguments[argumentIndex];
          const auto& literal = context.facts.literals().entries()[literalSlot].value;
          if (checkedArgument.sourceNode != argument ||
              checkedArgument.sourceType != argumentType ||
              checkedArgument.parameterType != argumentType ||
              checkedArgument.adjustment != zc::none || literal.node != argument ||
              literal.type != argumentType ||
              !context.spanMatches(literal.sourceSpan, ZC_ASSERT_NONNULL(argumentSpan))) {
            return invalidFact();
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
      auto genericCallIndex = context.facts.calls().indexOf(callNode);
      bool isGenericCall = false;
      if (genericCallIndex != zc::none) {
        const auto& genericInvocation =
            context.facts.calls().entries()[ZC_ASSERT_NONNULL(genericCallIndex)].value.invocation;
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
        auto genericSpan = context.compactRange(tree.node(callNode).range);
        if (genericSpan == zc::none) { return missingFact(); }
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, context.registries,
            ir::IrFailureKind::UnsupportedSourceConstruct,
            context.sourceFiles.expand(ZC_ASSERT_NONNULL(genericSpan)));
      }
      if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
          !tree.contains(typeArguments) || !tree.contains(arguments) ||
          (!isGenericCall && !typeArguments.empty()) || calleeTypeIndex == zc::none ||
          checkedCallIndex == zc::none || callKey == zc::none) {
        if (isGenericCall) {
          auto genericSpan = context.compactRange(tree.node(callNode).range);
          if (genericSpan == zc::none) { return missingFact(); }
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, context.registries,
              ir::IrFailureKind::UnsupportedSourceConstruct,
              context.sourceFiles.expand(ZC_ASSERT_NONNULL(genericSpan)));
        }
        return missingFact();
      }
      auto dispatchIndex = context.findDispatchFact(ZC_ASSERT_NONNULL(callKey));
      auto callee = resolvedDefinition(context.bound.bindings(), calleeNode);
      // RFC 0057 slice 1: a callee naming an owner local initialized by a
      // zero-capture closure literal resolves directly to that anonymous
      // closure definition; the alias carries no slot.
      if (callee == zc::none && shape.returnsClosureAliasCall) {
        callee = resolveClosureAliasCallee(tree, context.bound.definitions(),
                                           context.bound.bindings(), calleeNode);
      }
      if (dispatchIndex == zc::none || callee == zc::none) { return missingFact(); }
      size_t calleeTypeSlot = 0;
      size_t checkedCallSlot = 0;
      size_t dispatchSlot = 0;
      ZC_IF_SOME(index, calleeTypeIndex) { calleeTypeSlot = index; }
      ZC_IF_SOME(index, checkedCallIndex) { checkedCallSlot = index; }
      ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
      const auto& checkedCall = context.facts.calls().entries()[checkedCallSlot].value;
      const auto& invocation = checkedCall.invocation;
      const auto& selected = invocation.selected.variant();
      const auto& dispatch = context.dispatchRows[dispatchSlot];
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
           (isI32SemanticType(context.checkedTypes, valueType) ||
            isI64SemanticType(context.checkedTypes, valueType) ||
            isBoolSemanticType(context.checkedTypes, valueType)));
      if (!selected.is<checker::checked::DirectCallable>() ||
          selected.get<checker::checked::DirectCallable>().callee != ZC_ASSERT_NONNULL(callee) ||
          invocation.calleeType != context.facts.nodeTypes().entries()[calleeTypeSlot].value ||
          (invocation.successType != valueType &&
           (!shape.returnsErrorPropagateCall || invocation.successType != resultType) &&
           (!shape.returnsErrorUnwrapCall || invocation.successType != resultType)) ||
          (invocation.resultType != valueType && !shape.returnsErrorUnwrapCall) ||
          invocation.receiver != zc::none || invocation.receiverMode != zc::none ||
          invocation.receiverAdjustment != zc::none ||
          invocation.arguments.size() != arguments.size ||
          (!isGenericCall &&
           (invocation.substitutions != zc::none || invocation.witnesses != zc::none)) ||
          (invocation.raises != zc::none && !shape.returnsErrorPropagateCall &&
           !shape.returnsErrorUnwrapCall) ||
          callSpan == zc::none ||
          !context.spanMatches(checkedCall.sourceSpan, ZC_ASSERT_NONNULL(callSpan)) ||
          !dispatchOwnerMatches || !target.is<checker::dispatch::DirectTarget>() ||
          target.get<checker::dispatch::DirectTarget>().callee != ZC_ASSERT_NONNULL(callee) ||
          !transform.is<checker::dispatch::IdentityResultTransform>() ||
          dispatch.fact.receiver != zc::none || dispatch.fact.arguments.size() != arguments.size ||
          (dispatch.fact.successType != valueType && !shape.returnsErrorPropagateCall &&
           (!shape.returnsErrorUnwrapCall || dispatch.fact.successType != resultType)) ||
          (dispatch.fact.resultType != valueType && !shape.returnsErrorUnwrapCall) ||
          (!isGenericCall &&
           (dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none)) ||
          (dispatch.fact.raises != zc::none && !shape.returnsErrorPropagateCall &&
           !shape.returnsErrorUnwrapCall) ||
          !context.spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(callSpan)) ||
          !typeExists(invocation.calleeType, context.checkedTypes) || !genericEvidenceConsistent) {
        if (isGenericCall) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, context.registries,
              ir::IrFailureKind::UnsupportedSourceConstruct,
              context.sourceFiles.expand(ZC_ASSERT_NONNULL(callSpan)));
        }
        return invalidFact();
      }
      zc::Vector<HirDirectCallArgument> callArguments;
      const auto argumentNodes = tree.list(arguments);
      for (size_t index = 0; index < argumentNodes.size(); ++index) {
        const auto argument = argumentNodes[index];
        auto argumentTypeIndex = context.facts.nodeTypes().indexOf(argument);
        auto argumentKey = context.checkedNodeKey(tree, argument);
        auto argumentSpan = context.compactRange(tree.node(argument).range);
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
            context.facts.literals().indexOf(argument) != zc::none;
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
        if (!isLiteralArgument && !isParameterArgument && !isEnumVariantArgument &&
            !isReceiverFieldArgument) {
          return unsupportedBody();
        }
        if (argumentTypeIndex == zc::none || argumentKey == zc::none || argumentSpan == zc::none) {
          return missingFact();
        }
        if (isReceiverFieldArgument) {
          // Materialize `this.<field>` as a parameter place-use with one
          // field projection. The checker place fact roots at the receiver
          // callable parameter and the member fact names the projected
          // field; the argument carrier pairs the receiver parameter key
          // with that field.
          auto memberIndex = context.facts.members().indexOf(argument);
          auto placeIndex = context.facts.places().indexOf(argument);
          if (memberIndex == zc::none || placeIndex == zc::none) { return missingFact(); }
          size_t memberSlot = 0;
          size_t placeSlot = 0;
          ZC_IF_SOME(value, memberIndex) { memberSlot = value; }
          ZC_IF_SOME(value, placeIndex) { placeSlot = value; }
          const auto& memberFact = context.facts.members().entries()[memberSlot].value;
          const auto& placeFact = context.facts.places().entries()[placeSlot].value;
          if (memberFact.node != argument || memberFact.adjustment != zc::none ||
              !placeFact.root.variant().is<checker::checked::CallableParameterPlaceRoot>() ||
              placeFact.projections.size() != 1 ||
              !placeFact.projections[0].variant().is<checker::checked::FieldProjection>() ||
              placeFact.projections[0].variant().get<checker::checked::FieldProjection>().field !=
                  memberFact.member) {
            return invalidFact();
          }
          auto rootAuthority = context.registries.callableParameter(
              placeFact.root.variant()
                  .get<checker::checked::CallableParameterPlaceRoot>()
                  .parameter);
          if (rootAuthority == zc::none) { return invalidFact(); }
          size_t receiverFieldTypeSlot = 0;
          ZC_IF_SOME(value, argumentTypeIndex) { receiverFieldTypeSlot = value; }
          const auto receiverFieldType =
              context.facts.nodeTypes().entries()[receiverFieldTypeSlot].value;
          const auto& checkedReceiverArgument = invocation.arguments[index];
          const auto& dispatchReceiverArgument = dispatch.fact.arguments[index];
          if (checkedReceiverArgument.sourceNode != argument ||
              checkedReceiverArgument.sourceType != receiverFieldType ||
              checkedReceiverArgument.parameterType != receiverFieldType ||
              checkedReceiverArgument.adjustment != zc::none ||
              !context.sameNodeKey(dispatchReceiverArgument.sourceNode,
                                   ZC_ASSERT_NONNULL(argumentKey)) ||
              dispatchReceiverArgument.sourceType != receiverFieldType ||
              dispatchReceiverArgument.parameterType != receiverFieldType ||
              dispatchReceiverArgument.adjustment != zc::none) {
            return invalidFact();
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
        const auto argumentType = context.facts.nodeTypes().entries()[argumentTypeSlot].value;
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
            !context.sameNodeKey(dispatchArgument.sourceNode, ZC_ASSERT_NONNULL(argumentKey)) ||
            dispatchArgument.sourceType != argumentType ||
            (!dispatchErased && dispatchArgument.parameterType != argumentType) ||
            (!dispatchErased && dispatchArgument.adjustment != zc::none)) {
          return invalidFact();
        }
        if (isLiteralArgument || isEnumVariantArgument) {
          auto literalIndex = context.facts.literals().indexOf(argument);
          if (literalIndex == zc::none) { return missingFact(); }
          size_t literalSlot = 0;
          ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
          const auto& literal = context.facts.literals().entries()[literalSlot].value;
          if (literal.node != argument || literal.type != argumentType ||
              !context.spanMatches(literal.sourceSpan, ZC_ASSERT_NONNULL(argumentSpan))) {
            return invalidFact();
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
          auto localBinding = resolvedOwnerLocal(context.bound.bindings(), argument);
          if (localBinding != zc::none &&
              ownerLocalMatches(context.bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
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
          auto localBinding = resolvedOwnerLocal(context.bound.bindings(), argument);
          if (localBinding != zc::none &&
              ownerLocalMatches(context.bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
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
          auto localBinding = resolvedOwnerLocal(context.bound.bindings(), argument);
          if (localBinding != zc::none &&
              ownerLocalMatches(context.bound.definitions(), ZC_ASSERT_NONNULL(localBinding),
                                shape.localPattern, tree) &&
              (isI32SemanticType(context.checkedTypes, argumentType) ||
               isBoolSemanticType(context.checkedTypes, argumentType)) &&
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
        if (resolvedOwnerLocal(context.bound.bindings(), argument) != zc::none) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, context.registries,
              ir::IrFailureKind::UnsupportedSourceConstruct,
              context.sourceFiles.expand(ZC_ASSERT_NONNULL(argumentSpan)));
        }
        auto parameter = resolvedCallableParameter(context.bound.bindings(), argument);
        zc::Maybe<identity::CallableParameterKey> parameterKey;
        ZC_IF_SOME(handle, parameter) {
          auto authority = context.registries.callableParameter(handle);
          ZC_IF_SOME(entry, authority) {
            for (const auto& candidate : parameters) {
              if (candidate.key == entry.key() && candidate.type == argumentType) {
                parameterKey = entry.key().clone();
              }
            }
          }
        }
        if (parameterKey == zc::none) { return invalidFact(); }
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
          shape.returnsErrorPropagateCall ? resultType : invocation.resultType;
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
    return missingFact();
  }
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
