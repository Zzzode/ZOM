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

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectSequentialBindings(
    const SequentialLocalShape& sequentialShape, SequentialBindings& bindings) {
  for (size_t bindingIndex = 0; bindingIndex < sequentialShape.bindings.size(); ++bindingIndex) {
    const auto& binding = sequentialShape.bindings[bindingIndex];
    auto ownerBinding =
        ownerLocalBindingForPattern(context.bound.definitions(), binding.pattern, tree);
    auto patternSpan = context.compactRange(tree.node(binding.pattern).range);
    auto initializerSpan = context.compactRange(tree.node(binding.initializer).range);
    auto initializerTypeIndex = context.facts.nodeTypes().indexOf(binding.initializer);
    if (ownerBinding == zc::none || patternSpan == zc::none || initializerSpan == zc::none ||
        initializerTypeIndex == zc::none ||
        !ownerLocalMatches(context.bound.definitions(), ZC_ASSERT_NONNULL(ownerBinding),
                           binding.pattern, tree)) {
      return invalidFact();
    }
    // Every binding shares the function result type in this slice.
    size_t initializerTypeSlot = 0;
    ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
    // Each leading local keeps its own declared type (the initializer's
    // node-type fact, which the checker has already verified matches the
    // binding pattern's annotation); only the returned local must match
    // the function result type, checked separately above.
    const identity::SemanticTypeId bindingType =
        context.facts.nodeTypes().entries()[initializerTypeSlot].value;
    if (!typeExists(bindingType, context.checkedTypes)) { return invalidFact(); }
    // A live enum tuple-variant construction in a sequential binding is
    // not lowered yet; reject the owning definition as a capability
    // rejection (ZOM4099) rather than falling through to the count
    // validation.
    if (binding.initializerKind == SequentialInitializerKind::EnumVariantConstruction) {
      return unsupportedBody();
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
      auto callIndex = context.facts.calls().indexOf(binding.initializer);
      auto callKey = context.checkedNodeKey(tree, binding.initializer);
      if (callIndex == zc::none || callKey == zc::none) { return unsupportedBody(); }
      auto dispatchIndex = context.findDispatchFact(ZC_ASSERT_NONNULL(callKey));
      const ast::NodeId callCalleeNode(
          tree.node(binding.initializer).payload.words[ast::kCallExpressionCalleeWord]);
      auto callCallee = tree.contains(callCalleeNode)
                            ? resolvedDefinition(context.bound.bindings(), callCalleeNode)
                            : zc::Maybe<identity::DefId>(zc::none);
      if (dispatchIndex == zc::none || callCallee == zc::none) { return unsupportedBody(); }
      size_t callSlot = 0;
      size_t dispatchSlot = 0;
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      ZC_IF_SOME(index, dispatchIndex) { dispatchSlot = index; }
      const auto& checkedCall = context.facts.calls().entries()[callSlot].value;
      const auto& invocation = checkedCall.invocation;
      const auto& selected = invocation.selected.variant();
      const auto& dispatch = context.dispatchRows[dispatchSlot];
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
          !context.spanMatches(checkedCall.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan)) ||
          !dispatchOwnerMatches || !dispatchTarget.is<checker::dispatch::DirectTarget>() ||
          dispatchTarget.get<checker::dispatch::DirectTarget>().callee !=
              ZC_ASSERT_NONNULL(callCallee) ||
          !dispatchTransform.is<checker::dispatch::IdentityResultTransform>() ||
          dispatch.fact.receiver != zc::none || dispatch.fact.arguments.size() != 0 ||
          dispatch.fact.successType != bindingType || dispatch.fact.resultType != bindingType ||
          dispatch.fact.substitutions != zc::none || dispatch.fact.witnesses != zc::none ||
          dispatch.fact.raises != zc::none ||
          !context.spanMatches(dispatch.fact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
        return unsupportedBody();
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
      bindings.hasDirectCall = true;
    }
    // Locals must be distinct bindings.
    for (const auto existing : bindings.ids) {
      if (existing == ZC_ASSERT_NONNULL(ownerBinding)) return invalidFact();
    }

    bindings.ids.add(ZC_ASSERT_NONNULL(ownerBinding));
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
      auto literalIndex = context.facts.literals().indexOf(binding.initializer);
      if (literalIndex == zc::none) { return invalidFact(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
      if (literalFact.type != bindingType ||
          !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
        return invalidFact();
      }
      bindingLiteral = literalFact.literal.clone();
    } else if (binding.initializerKind == SequentialInitializerKind::StaticStringLength) {
      bindingLiteral = context.lowerStaticLength(binding.initializer, binding.lengthSourcePattern,
                                                 binding.lengthSourceInitializer, bindingType);
      if (bindingLiteral == zc::none) { return invalidFact(); }
    } else if (binding.initializerKind == SequentialInitializerKind::LiteralStringConcat) {
      bindingLiteral = context.lowerLiteralConcatenation(binding.initializer, bindingType);
      if (bindingLiteral == zc::none) { return invalidFact(); }
    } else if (binding.initializerKind == SequentialInitializerKind::EnumVariant) {
      // The enum variant's checked literal is its discriminant.
      auto literalIndex = context.facts.literals().indexOf(binding.initializer);
      if (literalIndex == zc::none) { return invalidFact(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
      if (literalFact.type != bindingType ||
          !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
        return invalidFact();
      }
      bindingLiteral = literalFact.literal.clone();
    } else if (binding.initializerKind == SequentialInitializerKind::Cast) {
      // An integer `as` cast. A scalar-literal inner lowers to the folded
      // constant with the cast result type. An identifier inner is a copy
      // of a parameter or earlier binding; it is admitted only for an
      // identity conversion (source and target the same integer type),
      // since the LIR slice has no widening/narrowing operation.
      auto castIndex = context.facts.casts().indexOf(binding.initializer);
      if (castIndex == zc::none) { return invalidFact(); }
      size_t castSlot = 0;
      ZC_IF_SOME(index, castIndex) { castSlot = index; }
      const auto& castFact = context.facts.casts().entries()[castSlot].value;
      if (castFact.node != binding.initializer || castFact.result != bindingType ||
          castFact.target != bindingType) {
        return invalidFact();
      }
      const bool castInnerIsIdent =
          binding.castInnerIsLocal ||
          tree.node(binding.castInnerNode).kind == ast::SyntaxKind::IdentExpr;
      if (castInnerIsIdent) {
        // An identifier inner copies an existing value; only an identity
        // conversion (source == target) has a LIR operation. Widen and
        // narrow casts are valid source this body cannot lower yet.
        if (castFact.source != castFact.target) { return unsupportedBody(); }
        if (binding.castInnerIsLocal) {
          auto referenceBinding =
              resolvedOwnerLocal(context.bound.bindings(), binding.castInnerNode);
          if (referenceBinding == zc::none || binding.castReferencedLocal >= bindings.ids.size() ||
              ZC_ASSERT_NONNULL(referenceBinding) != bindings.ids[binding.castReferencedLocal]) {
            return invalidFact();
          }
        } else {
          auto parameterHandle =
              resolvedCallableParameter(context.bound.bindings(), binding.castInnerNode);
          if (parameterHandle == zc::none) { return invalidFact(); }
          zc::Maybe<identity::CallableParameterKey> resolvedKey;
          ZC_IF_SOME(handle, parameterHandle) {
            auto authority = context.registries.callableParameter(handle);
            ZC_IF_SOME(entry, authority) { resolvedKey = entry.key().clone(); }
          }
          if (resolvedKey == zc::none) { return invalidFact(); }
          bindingParameter = zc::mv(resolvedKey);
        }
      } else {
        auto literalIndex = context.facts.literals().indexOf(binding.castInnerNode);
        if (literalIndex == zc::none) { return invalidFact(); }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
        if (literalFact.type != bindingType) { return invalidFact(); }
        bindingLiteral = literalFact.literal.clone();
      }
    } else if (binding.initializerKind == SequentialInitializerKind::Aggregate) {
      auto aggregateIndex = context.facts.aggregates().indexOf(binding.initializer);
      if (aggregateIndex == zc::none) { return invalidFact(); }
      size_t aggregateSlot = 0;
      ZC_IF_SOME(index, aggregateIndex) { aggregateSlot = index; }
      const auto& sourceAggregate = context.facts.aggregates().entries()[aggregateSlot].value;
      if (sourceAggregate.node != binding.initializer ||
          sourceAggregate.resultType != bindingType ||
          !context.spanMatches(sourceAggregate.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
        return invalidFact();
      }
      // An array or tuple literal is a checked aggregate too, but it is
      // not a *nominal* one: it carries ArrayAggregate / TupleAggregate
      // and has no nominal definition or per-field keys. This binding
      // form simply has no HIR carrier yet, which is a capability
      // boundary rather than a broken fact. Reporting it through the
      // incident rail turned valid source into "internal compiler error,
      // phase: ir" (incident 95eaea1e7d70f823bda9c065af855866).
      if (!sourceAggregate.kind.variant().is<checker::checked::NominalAggregate>()) {
        return unsupportedBody();
      }
      zc::Vector<HirNominalAggregateElement> elements;
      for (const auto& sourceElement : sourceAggregate.elements) {
        if (sourceElement.field == zc::none ||
            sourceElement.sourceType != sourceElement.destinationType ||
            sourceElement.adjustment != zc::none) {
          return invalidFact();
        }
        auto elementLiteral = context.facts.literals().indexOf(sourceElement.sourceNode);
        auto elementSpan = context.compactRange(tree.node(sourceElement.sourceNode).range);
        if (elementLiteral == zc::none || elementSpan == zc::none) { return invalidFact(); }
        size_t elementSlot = 0;
        ZC_IF_SOME(index, elementLiteral) { elementSlot = index; }
        const auto& literalFact = context.facts.literals().entries()[elementSlot].value;
        if (literalFact.type != sourceElement.destinationType ||
            !context.spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(elementSpan))) {
          return invalidFact();
        }
        ZC_IF_SOME(field, sourceElement.field) {
          elements.add(HirNominalAggregateElement{field, sourceElement.destinationType,
                                                  literalFact.literal.clone(),
                                                  ZC_ASSERT_NONNULL(elementSpan)});
        }
      }

      bindingAggregate = HirNominalAggregateExpression{
          HirNodeId(),
          sourceAggregate.kind.variant().get<checker::checked::NominalAggregate>().definition,
          bindingType,
          zc::mv(elements),
          HirValueCategory::Value,
          ZC_ASSERT_NONNULL(initializerSpan)};
    } else if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
      // A reference to an earlier local must resolve to that owner binding.
      auto referenceBinding = resolvedOwnerLocal(context.bound.bindings(), binding.initializer);
      if (referenceBinding == zc::none ||
          ZC_ASSERT_NONNULL(referenceBinding) != bindings.ids[binding.referencedLocal]) {
        return invalidFact();
      }
    } else if (binding.initializerKind == SequentialInitializerKind::PrimitiveUnary) {
      // A primitive unary initializer desugars to an equivalent binary
      // with a synthetic constant operand. Validate the checked call
      // fact, resolve the real operand, and build the synthetic operand.
      if (binding.unaryOperation == zc::none || binding.unaryOperand == zc::none) {
        return invalidFact();
      }
      auto callIndex = context.facts.calls().indexOf(binding.initializer);
      if (callIndex == zc::none) { return invalidFact(); }
      size_t callSlot = 0;
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      const auto& callFact = context.facts.calls().entries()[callSlot].value;
      const auto& call = callFact.invocation;
      const auto& selected = call.selected.variant();
      if (!selected.is<checker::checked::PrimitiveCallable>()) { return invalidFact(); }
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
        return invalidFact();
      }
      auto operandKind = primitiveKindOf(context.checkedTypes, unaryOperandType);
      if (operandKind == zc::none) { return invalidFact(); }
      auto desugar = desugarPrimitiveUnary(operation, ZC_ASSERT_NONNULL(operandKind));
      if (desugar == zc::none) { return invalidFact(); }
      // Resolve the real operand: a parameter reference or a reference to
      // an earlier local. The operand's source span is the identifier's
      // span, not the enclosing unary expression's span.
      const auto& classified = ZC_ASSERT_NONNULL(binding.unaryOperand);
      auto operandSpan = context.compactRange(tree.node(classified.node).range);
      if (operandSpan == zc::none) { return invalidFact(); }
      zc::Maybe<PendingSequentialBinaryOperand> resolvedReal;
      zc::Maybe<checker::checked::CanonicalConstValue> noLiteral;
      zc::Maybe<identity::CallableParameterKey> noParameter;
      zc::Maybe<checker::PrimitiveOperation> noNested;
      zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
      zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
      if (classified.kind == SequentialBinaryOperandKind::LocalReference) {
        if (classified.referencedLocal >= bindings.ids.size()) { return invalidFact(); }
        auto referenceBinding = resolvedOwnerLocal(context.bound.bindings(), classified.node);
        if (referenceBinding == zc::none ||
            ZC_ASSERT_NONNULL(referenceBinding) != bindings.ids[classified.referencedLocal]) {
          return invalidFact();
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
        auto parameterHandle = resolvedCallableParameter(context.bound.bindings(), classified.node);
        if (parameterHandle == zc::none) { return invalidFact(); }
        zc::Maybe<identity::CallableParameterKey> resolvedKey;
        ZC_IF_SOME(handle, parameterHandle) {
          auto authority = context.registries.callableParameter(handle);
          ZC_IF_SOME(entry, authority) {
            for (const auto& parameter : parameters) {
              if (parameter.key == entry.key() && parameter.type == unaryOperandType) {
                resolvedKey = entry.key().clone();
              }
            }
          }
        }
        if (resolvedKey == zc::none) { return invalidFact(); }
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
        const auto fact = context.facts.literals().entryFor(classified.node);
        if (fact == zc::none || ZC_ASSERT_NONNULL(fact).value.type != unaryOperandType) {
          return invalidFact();
        }
        resolvedReal = PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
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
        return invalidFact();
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
        return invalidFact();
      }
      auto callIndex = context.facts.calls().indexOf(binding.initializer);
      if (callIndex == zc::none) { return invalidFact(); }
      size_t callSlot = 0;
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      const auto& callFact = context.facts.calls().entries()[callSlot].value;
      const auto& call = callFact.invocation;
      const auto& selected = call.selected.variant();
      if (!selected.is<checker::checked::PrimitiveCallable>()) { return invalidFact(); }
      const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
      if (operation != checker::PrimitiveOperation::PreIncrement &&
          operation != checker::PrimitiveOperation::PreDecrement) {
        return invalidFact();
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
        return invalidFact();
      }
      // The operand must be an earlier local (never a parameter).
      const auto& classified = ZC_ASSERT_NONNULL(binding.unaryOperand);
      if (classified.kind != SequentialBinaryOperandKind::LocalReference ||
          classified.referencedLocal >= bindings.ids.size()) {
        return invalidFact();
      }
      auto referenceBinding = resolvedOwnerLocal(context.bound.bindings(), classified.node);
      if (referenceBinding == zc::none ||
          ZC_ASSERT_NONNULL(referenceBinding) != bindings.ids[classified.referencedLocal]) {
        return invalidFact();
      }
      auto operandSpan = context.compactRange(tree.node(classified.node).range);
      if (operandSpan == zc::none) { return invalidFact(); }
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
        return invalidFact();
      }
      auto callIndex = context.facts.calls().indexOf(binding.initializer);
      if (callIndex == zc::none) { return invalidFact(); }
      size_t callSlot = 0;
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      const auto& callFact = context.facts.calls().entries()[callSlot].value;
      const auto& call = callFact.invocation;
      const auto& selected = call.selected.variant();
      if (!selected.is<checker::checked::PrimitiveCallable>()) { return invalidFact(); }
      const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
      if (operation != checker::PrimitiveOperation::PostIncrement &&
          operation != checker::PrimitiveOperation::PostDecrement) {
        return invalidFact();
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
        return invalidFact();
      }
      // The operand must be an earlier local (never a parameter).
      const auto& classified = ZC_ASSERT_NONNULL(binding.unaryOperand);
      if (classified.kind != SequentialBinaryOperandKind::LocalReference ||
          classified.referencedLocal >= bindings.ids.size()) {
        return invalidFact();
      }
      auto referenceBinding = resolvedOwnerLocal(context.bound.bindings(), classified.node);
      if (referenceBinding == zc::none ||
          ZC_ASSERT_NONNULL(referenceBinding) != bindings.ids[classified.referencedLocal]) {
        return invalidFact();
      }
      auto operandSpan = context.compactRange(tree.node(classified.node).range);
      if (operandSpan == zc::none) { return invalidFact(); }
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
      auto callIndex = context.facts.calls().indexOf(binding.initializer);
      if (callIndex == zc::none || binding.leftOperand == zc::none ||
          binding.rightOperand == zc::none) {
        return invalidFact();
      }
      size_t callSlot = 0;
      ZC_IF_SOME(index, callIndex) { callSlot = index; }
      const auto& callFact = context.facts.calls().entries()[callSlot].value;
      const auto& call = callFact.invocation;
      const auto& selected = call.selected.variant();
      if (!selected.is<checker::checked::PrimitiveCallable>()) { return invalidFact(); }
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
        return invalidFact();
      }
      // Resolve each classified operand into a materializable operand. A
      // leaf resolver builds a literal/parameter/local operand; the operand
      // resolver additionally handles a nested one-level binary by
      // validating its own checked call fact keyed on the operand node.
      auto resolveLeaf =
          [&](const SequentialBinaryLeafOperand& leaf,
              identity::SemanticTypeId leafType) -> zc::Maybe<PendingSequentialBinaryLeafOperand> {
        auto leafSpan = context.compactRange(tree.node(leaf.node).range);
        if (leafSpan == zc::none) return zc::none;
        if (leaf.kind == SequentialBinaryOperandKind::Literal) {
          auto leafLiteral = context.facts.literals().indexOf(leaf.node);
          if (leafLiteral == zc::none) return zc::none;
          size_t leafLiteralSlot = 0;
          ZC_IF_SOME(index, leafLiteral) { leafLiteralSlot = index; }
          const auto& literalFact = context.facts.literals().entries()[leafLiteralSlot].value;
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
          if (leaf.referencedLocal >= bindings.ids.size()) return zc::none;
          auto referenceBinding = resolvedOwnerLocal(context.bound.bindings(), leaf.node);
          if (referenceBinding == zc::none ||
              ZC_ASSERT_NONNULL(referenceBinding) != bindings.ids[leaf.referencedLocal]) {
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
        auto parameterHandle = resolvedCallableParameter(context.bound.bindings(), leaf.node);
        if (parameterHandle == zc::none) return zc::none;
        zc::Maybe<identity::CallableParameterKey> resolvedKey;
        ZC_IF_SOME(handle, parameterHandle) {
          auto authority = context.registries.callableParameter(handle);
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
      auto resolveOperand =
          [&](const SequentialBinaryOperand& operand) -> zc::Maybe<PendingSequentialBinaryOperand> {
        auto operandSpan = context.compactRange(tree.node(operand.node).range);
        if (operandSpan == zc::none) return zc::none;
        zc::Maybe<checker::PrimitiveOperation> noNestedOperation;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedLeft;
        zc::Maybe<PendingSequentialBinaryLeafOperand> noNestedRight;
        if (operand.kind == SequentialBinaryOperandKind::NestedBinary) {
          // A nested one-level binary carries its own checked call fact keyed
          // on the operand node; validate it as a same-typed arithmetic (or
          // comparison agreeing on type) binary of two same-typed leaves.
          auto nestedCallIndex = context.facts.calls().indexOf(operand.node);
          if (nestedCallIndex == zc::none || operand.nestedLeft == zc::none ||
              operand.nestedRight == zc::none || operand.nestedOperation == zc::none) {
            return zc::none;
          }
          size_t nestedCallSlot = 0;
          ZC_IF_SOME(index, nestedCallIndex) { nestedCallSlot = index; }
          const auto& nestedFact = context.facts.calls().entries()[nestedCallSlot].value;
          const auto& nestedCall = nestedFact.invocation;
          const auto& nestedSelected = nestedCall.selected.variant();
          if (!nestedSelected.is<checker::checked::PrimitiveCallable>()) return zc::none;
          const auto nestedOp = nestedSelected.get<checker::checked::PrimitiveCallable>().operation;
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
              nestedCall.resultType != binaryOperandType || nestedCall.substitutions != zc::none ||
              nestedCall.witnesses != zc::none || nestedCall.raises != zc::none) {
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
          auto operandLiteral = context.facts.literals().indexOf(operand.node);
          if (operandLiteral == zc::none) return zc::none;
          size_t operandLiteralSlot = 0;
          ZC_IF_SOME(index, operandLiteral) { operandLiteralSlot = index; }
          const auto& literalFact = context.facts.literals().entries()[operandLiteralSlot].value;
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
          if (operand.referencedLocal >= bindings.ids.size()) return zc::none;
          auto referenceBinding = resolvedOwnerLocal(context.bound.bindings(), operand.node);
          if (referenceBinding == zc::none ||
              ZC_ASSERT_NONNULL(referenceBinding) != bindings.ids[operand.referencedLocal]) {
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
        auto parameterHandle = resolvedCallableParameter(context.bound.bindings(), operand.node);
        if (parameterHandle == zc::none) return zc::none;
        zc::Maybe<identity::CallableParameterKey> resolvedKey;
        ZC_IF_SOME(handle, parameterHandle) {
          auto authority = context.registries.callableParameter(handle);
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
            return invalidFact();
          } else {
            bindingOperation = operation;
            bindingOperandType = binaryOperandType;
            bindingLeftOperand = zc::mv(resolvedLeft);
            bindingRightOperand = zc::mv(resolvedRight);
          }
        }
      }

    } else if (binding.initializerKind == SequentialInitializerKind::Ternary) {
      // A ternary conditional expression `cond ? then : else`. The
      // condition is a bool IdentExpr naming a parameter or an earlier
      // local; both branches are scalar literals of the same type.
      auto condSpan = context.compactRange(tree.node(binding.ternaryCondNode).range);
      auto thenSpan = context.compactRange(tree.node(binding.ternaryThenNode).range);
      auto elseSpan = context.compactRange(tree.node(binding.ternaryElseNode).range);
      if (condSpan == zc::none || thenSpan == zc::none || elseSpan == zc::none) {
        return invalidFact();
      }
      // Resolve the condition to a bool literal, a parameter, or an
      // earlier local.
      if (binding.ternaryConditionIsLiteral) {
        bindingTernaryConditionIsLiteral = true;
        auto condLiteralIndex = context.facts.literals().indexOf(binding.ternaryCondNode);
        if (condLiteralIndex == zc::none) { return invalidFact(); }
        size_t condLiteralSlot = 0;
        ZC_IF_SOME(index, condLiteralIndex) { condLiteralSlot = index; }
        const auto& condLiteralFact = context.facts.literals().entries()[condLiteralSlot].value;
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
            resolvedCallableParameter(context.bound.bindings(), binding.ternaryCondNode);
        if (parameterHandle == zc::none) { return invalidFact(); }
        zc::Maybe<identity::CallableParameterKey> resolvedKey;
        ZC_IF_SOME(handle, parameterHandle) {
          auto authority = context.registries.callableParameter(handle);
          ZC_IF_SOME(entry, authority) {
            for (const auto& parameter : parameters) {
              if (parameter.key == entry.key()) { resolvedKey = entry.key().clone(); }
            }
          }
        }
        if (resolvedKey == zc::none) { return invalidFact(); }
        bindingTernaryConditionParameter = zc::mv(resolvedKey);
      }
      // The condition type is bool.
      auto condTypeIndex = context.facts.nodeTypes().indexOf(binding.ternaryCondNode);
      if (condTypeIndex == zc::none) { return invalidFact(); }
      size_t condTypeSlot = 0;
      ZC_IF_SOME(index, condTypeIndex) { condTypeSlot = index; }
      bindingTernaryConditionType = context.facts.nodeTypes().entries()[condTypeSlot].value;
      // Both branches are scalar literals; fetch their literal facts.
      for (const auto* branchNode : {&binding.ternaryThenNode, &binding.ternaryElseNode}) {
        auto literalIndex = context.facts.literals().indexOf(*branchNode);
        if (literalIndex == zc::none) { return invalidFact(); }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
        if (literalFact.type != bindingType) { return invalidFact(); }
        if (branchNode == &binding.ternaryThenNode) {
          bindingTernaryThenLiteral = literalFact.literal.clone();
        } else {
          bindingTernaryElseLiteral = literalFact.literal.clone();
        }
      }

      bindingTernaryConditionSpan = ZC_ASSERT_NONNULL(condSpan);
      bindingTernaryThenSpan = ZC_ASSERT_NONNULL(thenSpan);
      bindingTernaryElseSpan = ZC_ASSERT_NONNULL(elseSpan);
    } else if (binding.initializerKind == SequentialInitializerKind::DirectCall) {
      // The payload was resolved with the call fact above; the initializer
      // is a HirDirectCallExpression and carries no further operand.
      if (bindingCall == zc::none) { return invalidFact(); }
    } else {
      // A reference to a parameter must resolve to a declared parameter.
      auto parameterHandle =
          resolvedCallableParameter(context.bound.bindings(), binding.initializer);
      if (parameterHandle == zc::none) { return invalidFact(); }
      zc::Maybe<identity::CallableParameterKey> resolvedKey;
      ZC_IF_SOME(handle, parameterHandle) {
        auto authority = context.registries.callableParameter(handle);
        ZC_IF_SOME(entry, authority) {
          for (const auto& parameter : parameters) {
            if (parameter.key == entry.key() && parameter.type == bindingType) {
              resolvedKey = entry.key().clone();
            }
          }
        }
      }
      if (resolvedKey == zc::none) { return invalidFact(); }
      bindingParameter = zc::mv(resolvedKey);
    }
    bindings.values.add(PendingSequentialBinding{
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
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
