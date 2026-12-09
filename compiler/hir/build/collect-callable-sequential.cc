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

bool canElideErasureBinding(const ast::Tree& tree,
                            const checker::checked::VerifiedCheckedFacts& facts,
                            const SequentialLocalBinding& binding) {
  if (ast::NodeId(tree.node(binding.declarator).payload.words[ast::kVariableDeclaratorInitWord]) !=
      binding.initializer) {
    return false;
  }
  using Kind = SequentialInitializerKind;
  switch (binding.initializerKind) {
    case Kind::Literal:
    case Kind::EnumVariant:
    case Kind::LocalReference:
    case Kind::ParameterReference:
      return true;
    case Kind::Aggregate:
    case Kind::EnumVariantConstruction:
      ZC_IF_SOME(aggregate, facts.aggregates().entryFor(binding.initializer)) {
        for (const auto& element : aggregate.value.elements) {
          if (element.adjustment != zc::none ||
              facts.literals().indexOf(element.sourceNode) == zc::none) {
            return false;
          }
        }
        return true;
      }
      return false;
    default:
      return false;
  }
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

HirFactCollection HirBuildContext::CallableBodyCollector::collectSequentialBody() {
  zc::Vector<SequentialLocalBinding> deadBindings;
  auto sequentialShapeMaybe = sequentialLocalShape(tree, shape.body);
  if (sequentialShapeMaybe == zc::none) { return missingFact(); }
  SequentialLocalShape sequentialShape{};
  ZC_IF_SOME(value, sequentialShapeMaybe) { sequentialShape = zc::mv(value); }
  // Dead-erase slice: skip the erasure cone (the erased local and its
  // transitively-dead concrete source) so only scalar locals reach
  // MIR/LIR. Unrelated dead scalar locals stay in the shape.
  {
    const auto dead = deadSequentialBindings(tree, sequentialShape);
    const auto removed =
        erasureRelatedDeadBindings(tree, sequentialShape, dead, context.deadEraseInitializers);
    bool anyRemoved = false;
    for (const bool isRemoved : removed) {
      if (isRemoved) anyRemoved = true;
    }
    if (anyRemoved) {
      bool removedExtendedErasure = false;
      bool allRemovedBindingsCanElide = true;
      for (size_t i = 0; i < sequentialShape.bindings.size(); ++i) {
        if (!removed[i]) continue;
        const auto& binding = sequentialShape.bindings[i];
        deadBindings.add(binding);
        allRemovedBindingsCanElide &= canElideErasureBinding(tree, context.facts, binding);
        ZC_IF_SOME(coercion, context.facts.coercions().entryFor(binding.initializer)) {
          removedExtendedErasure |= context.isExtendedDynType(coercion.value.destination);
        }
      }
      auto filtered = filterDeadSequentialBindings(sequentialShape, removed);
      if (removedExtendedErasure && !allRemovedBindingsCanElide) return unsupportedBody();
      // An admitted extended erasure can leave just a literal return.
      if (filtered.bindings.empty() && !(removedExtendedErasure && filtered.returnsLiteral)) {
        return unsupportedBody();
      }
      sequentialShape = zc::mv(filtered);
    }
  }
  const auto returnTypeIndex = context.facts.nodeTypes().indexOf(sequentialShape.returnValue);
  if (returnTypeIndex == zc::none) { return missingFact(); }
  size_t returnTypeSlot = 0;
  ZC_IF_SOME(index, returnTypeIndex) { returnTypeSlot = index; }
  const auto sequentialType = context.facts.nodeTypes().entries()[returnTypeSlot].value;
  if (sequentialType != resultType || !typeExists(sequentialType, context.checkedTypes)) {
    return invalidFact();
  }

  SequentialBindings bindings;
  ZC_IF_SOME(failure, collectSequentialBindings(sequentialShape, bindings)) {
    return zc::mv(failure);
  }
  auto& localBindingIds = bindings.ids;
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
    auto binaryCallIndex = context.facts.calls().indexOf(binaryNode);
    auto binaryTypeIndex = context.facts.nodeTypes().indexOf(binaryNode);
    if (binaryCallIndex == zc::none || binaryTypeIndex == zc::none) { return missingFact(); }
    size_t binaryCallSlot = 0;
    size_t binaryTypeSlot = 0;
    ZC_IF_SOME(index, binaryCallIndex) { binaryCallSlot = index; }
    ZC_IF_SOME(index, binaryTypeIndex) { binaryTypeSlot = index; }
    const auto& binaryCallFact = context.facts.calls().entries()[binaryCallSlot].value;
    const auto& binaryCall = binaryCallFact.invocation;
    const auto& binarySelected = binaryCall.selected.variant();
    const auto binaryNodeType = context.facts.nodeTypes().entries()[binaryTypeSlot].value;
    if (!binarySelected.is<checker::checked::PrimitiveCallable>() ||
        binaryCallFact.node != binaryNode || binaryCall.arguments.size() != 2 ||
        binaryCall.receiver != zc::none || binaryCall.receiverMode != zc::none ||
        binaryCall.receiverAdjustment != zc::none || binaryCall.substitutions != zc::none ||
        binaryCall.witnesses != zc::none || binaryCall.raises != zc::none ||
        binaryNodeType != sequentialType) {
      return invalidFact();
    }
    const auto binaryOperation =
        binarySelected.get<checker::checked::PrimitiveCallable>().operation;
    const bool binaryComparison = isScalarComparisonOperation(binaryOperation);
    const bool binaryArithmetic = isScalarArithmeticOperation(binaryOperation);
    const auto binaryOperandType = binaryCall.arguments[0].sourceType;
    if (!(binaryComparison || (binaryArithmetic && sequentialType == binaryOperandType)) ||
        binaryCall.calleeType != binaryOperandType ||
        binaryCall.arguments[1].sourceType != binaryOperandType) {
      return invalidFact();
    }
    // Each operand is a scalar literal, one of the leading bindings, or a
    // one-level nested primitive binary over those same leaves. The
    // nested form mirrors the binding-initializer rail exactly, so the
    // two positions share one leaf contract.
    auto resolveTrailingLeaf =
        [&](ast::NodeId operandNode) -> zc::Maybe<PendingSequentialBinaryOperand> {
      auto operandSpan = context.compactRange(tree.node(operandNode).range);
      if (operandSpan == zc::none) { return zc::none; }
      zc::Maybe<zc::Maybe<identity::CallableParameterKey>> noParameter;
      if (tree.node(operandNode).kind == ast::SyntaxKind::BinaryExpr) {
        // A nested one-level binary carries its own checked call fact keyed
        // on the operand node; it must be a same-typed arithmetic (or a
        // comparison agreeing with the parent operand slot) over two
        // literal/binding leaves.
        auto nestedCallIndex = context.facts.calls().indexOf(operandNode);
        if (nestedCallIndex == zc::none) { return zc::none; }
        size_t nestedCallSlot = 0;
        ZC_IF_SOME(index, nestedCallIndex) { nestedCallSlot = index; }
        const auto& nestedFact = context.facts.calls().entries()[nestedCallSlot].value;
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
          auto leafSpan = context.compactRange(tree.node(leafNode).range);
          if (leafSpan == zc::none) { return zc::none; }
          if (isScalarLiteral(tree.node(leafNode).kind)) {
            auto leafLiteral = context.facts.literals().indexOf(leafNode);
            if (leafLiteral == zc::none) { return zc::none; }
            size_t leafLiteralSlot = 0;
            ZC_IF_SOME(index, leafLiteral) { leafLiteralSlot = index; }
            const auto& literalFact = context.facts.literals().entries()[leafLiteralSlot].value;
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
        auto literalIndex = context.facts.literals().indexOf(operandNode);
        if (literalIndex == zc::none) { return zc::none; }
        size_t literalSlot = 0;
        ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
        const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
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
      auto trailingParameterHandle =
          resolvedCallableParameter(context.bound.bindings(), operandNode);
      if (trailingParameterHandle == zc::none) { return zc::none; }
      zc::Maybe<identity::CallableParameterKey> trailingParameter;
      ZC_IF_SOME(handle, trailingParameterHandle) {
        auto authority = context.registries.callableParameter(handle);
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
    if (trailingLeft == zc::none || trailingRight == zc::none) { return unsupportedBody(); }
    auto trailingSpan = context.compactRange(tree.node(binaryNode).range);
    if (trailingSpan == zc::none) { return missingFact(); }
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
    auto literalIndex = context.facts.literals().indexOf(sequentialShape.returnValue);
    if (literalIndex == zc::none) { return missingFact(); }
    size_t literalSlot = 0;
    ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
    const auto& literalFact = context.facts.literals().entries()[literalSlot].value;
    if (literalFact.node != sequentialShape.returnValue || literalFact.type != sequentialType) {
      return invalidFact();
    }
    returnLiteral = literalFact.literal.clone();
  } else if (sequentialShape.returnsLocal == zc::none) {
    auto parameterHandle =
        resolvedCallableParameter(context.bound.bindings(), sequentialShape.returnValue);
    if (parameterHandle == zc::none) { return invalidFact(); }
    ZC_IF_SOME(handle, parameterHandle) {
      auto authority = context.registries.callableParameter(handle);
      ZC_IF_SOME(entry, authority) {
        for (const auto& parameter : parameters) {
          if (parameter.key == entry.key() && parameter.type == sequentialType) {
            returnParameter = entry.key().clone();
          }
        }
      }
    }
    if (returnParameter == zc::none) { return invalidFact(); }
  }
  auto returnValueSpan = context.compactRange(tree.node(sequentialShape.returnValue).range);
  if (returnValueSpan == zc::none) { return missingFact(); }
  // Resolve each trailing write's value payload from the checker facts.
  zc::Vector<PendingSequentialLocalWrite> pendingWrites;
  for (const auto& write : sequentialShape.localWrites) {
    PendingSequentialLocalWrite pendingWrite{};
    pendingWrite.targetBinding = write.targetBinding;
    pendingWrite.valueKind = write.valueKind;
    if (write.valueKind == SequentialInitializerKind::Literal) {
      auto literalIndex = context.facts.literals().indexOf(write.value);
      if (literalIndex == zc::none) { return missingFact(); }
      size_t literalSlot = 0;
      ZC_IF_SOME(index, literalIndex) { literalSlot = index; }
      pendingWrite.literal = context.facts.literals().entries()[literalSlot].value.literal.clone();
    } else if (write.valueKind == SequentialInitializerKind::ParameterReference) {
      auto parameterHandle = resolvedCallableParameter(context.bound.bindings(), write.value);
      if (parameterHandle == zc::none) { return missingFact(); }
      ZC_IF_SOME(handle, parameterHandle) {
        auto authority = context.registries.callableParameter(handle);
        ZC_IF_SOME(entry, authority) { pendingWrite.parameter = entry.key().clone(); }
      }
      if (pendingWrite.parameter == zc::none) { return invalidFact(); }
    } else if (write.valueKind == SequentialInitializerKind::LocalReference) {
      // A copy of an earlier binding resolves to that owner local, the
      // same contract a LocalReference binding initializer applies.
      if (write.referencedBinding >= localBindingIds.size()) { return invalidFact(); }
      auto sourceBinding = resolvedOwnerLocal(context.bound.bindings(), write.value);
      if (sourceBinding == zc::none ||
          ZC_ASSERT_NONNULL(sourceBinding) != localBindingIds[write.referencedBinding]) {
        return invalidFact();
      }
      pendingWrite.referencedBinding = write.referencedBinding;
    }
    pendingWrites.add(zc::mv(pendingWrite));
  }
  auto scopedBody = context.collectScopedBody(sequentialShape, ordinal);
  if (scopedBody.is<HirBuildResult>()) return zc::mv(scopedBody).get<HirBuildResult>();
  auto scopes = zc::mv(scopedBody).get<PendingScopedBody>();
  if (bindings.hasDirectCall && scopes.scopes.empty()) {
    context.sequentialCallDefinitions.add(definition.definition);
  }
  PendingSequentialLocalReturn sequential{zc::mv(bindings.values),
                                          zc::mv(pendingWrites),
                                          zc::mv(returnBinary),
                                          sequentialType,
                                          zc::mv(returnParameter),
                                          returnLocal,
                                          ZC_ASSERT_NONNULL(returnValueSpan),
                                          zc::mv(returnLiteral),
                                          zc::mv(deadBindings),
                                          zc::mv(scopes)};

  methodReceiver = zc::none;
  return publish(SequentialLocalReturn{zc::mv(sequential)});
}

}  // namespace zomlang::compiler::hir::detail
