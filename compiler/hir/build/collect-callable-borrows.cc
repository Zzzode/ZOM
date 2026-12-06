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

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectRawPointerReturn() {
  // Raw-pointer dereference return: `return unsafe { *ptr };` where
  // `ptr` is a raw-pointer parameter. The operand resolves to a callable
  // parameter whose type is a raw pointer whose pointee matches the
  // dereference result type. The lowering function allocates a parameter
  // reference wrapped in a trailing unsafe block.
  auto parameter = resolvedCallableParameter(context.bound.bindings(), shape.rawDereferenceOperand);
  if (parameter == zc::none) { return missingFact(); }
  ZC_IF_SOME(handle, parameter) {
    auto authority = context.registries.callableParameter(handle);
    if (authority == zc::none) { return missingFact(); }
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
      if (!matches) { return invalidFact(); }
      // The parameter must carry a raw-pointer type whose pointee matches
      // the dereference result type.
      auto parameterLookup = context.checkedTypes.get(parameterType);
      if (!parameterLookup.is<type::SemanticTypeLookup>() ||
          !parameterLookup.get<type::SemanticTypeLookup>()
               .data()
               .is<type::semantic::RawPointerTypeData>() ||
          parameterLookup.get<type::SemanticTypeLookup>()
                  .data()
                  .get<type::semantic::RawPointerTypeData>()
                  .pointee != valueType) {
        return invalidFact();
      }
      auto operandSpan = context.compactRange(tree.node(shape.rawDereferenceOperand).range);
      if (operandSpan == zc::none) { return missingFact(); }
      rawDereferenceSource =
          HirParameterReferenceExpression{HirNodeId(), entry.key().clone(), parameterType,
                                          HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)};
    }
  }
  // Raw-pointer write-read shape: additionally populate the write side
  // (the `unsafe { *ptr = <lit>; };` statement that precedes the
  // trailing raw-deref return).
  if (shape.writesRawDereference) {
    const ast::NodeId writeLhs(
        tree.node(shape.rawDereferenceWriteAssignment).payload.words[ast::kAssignmentExprLhsWord]);
    if (!tree.contains(writeLhs) || tree.node(writeLhs).kind != ast::SyntaxKind::UnaryExpression) {
      return invalidFact();
    }
    const ast::NodeId writeOperand(
        tree.node(writeLhs).payload.words[ast::kUnaryExpressionOperandWord]);
    auto writeParam = resolvedCallableParameter(context.bound.bindings(), writeOperand);
    if (writeParam == zc::none) { return missingFact(); }
    ZC_IF_SOME(writeHandle, writeParam) {
      auto writeAuthority = context.registries.callableParameter(writeHandle);
      if (writeAuthority == zc::none) { return missingFact(); }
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
        if (!writeMatches) { return invalidFact(); }
        auto writeParamLookup = context.checkedTypes.get(writeParamType);
        if (!writeParamLookup.is<type::SemanticTypeLookup>() ||
            !writeParamLookup.get<type::SemanticTypeLookup>()
                 .data()
                 .is<type::semantic::RawPointerTypeData>() ||
            writeParamLookup.get<type::SemanticTypeLookup>()
                    .data()
                    .get<type::semantic::RawPointerTypeData>()
                    .pointee != valueType) {
          return invalidFact();
        }
        const ast::NodeId writeValueNode(tree.node(shape.rawDereferenceWriteAssignment)
                                             .payload.words[ast::kAssignmentExprRhsWord]);
        auto writeLiteralIndex = context.facts.literals().indexOf(writeValueNode);
        if (writeLiteralIndex == zc::none) { return missingFact(); }
        size_t writeLiteralSlot = 0;
        ZC_IF_SOME(index, writeLiteralIndex) { writeLiteralSlot = index; }
        const auto& writeLiteralFact = context.facts.literals().entries()[writeLiteralSlot].value;
        if (writeLiteralFact.type != valueType) { return invalidFact(); }
        rawDereferenceWriteLiteral = writeLiteralFact.literal.clone();
        auto writeStmtSpan =
            context.compactRange(tree.node(shape.rawDereferenceWriteStatement).range);
        if (writeStmtSpan == zc::none) { return missingFact(); }
        auto writeValueSpan = context.compactRange(tree.node(writeValueNode).range);
        if (writeValueSpan == zc::none) { return missingFact(); }
        auto writeUnsafeSpan =
            context.compactRange(tree.node(shape.rawDereferenceWriteUnsafeBlock).range);
        if (writeUnsafeSpan == zc::none) { return missingFact(); }
        writeUnsafeBlockSpan = ZC_ASSERT_NONNULL(writeUnsafeSpan);
        rawDereferenceWrite = HirRawPointerWriteStatement{HirNodeId(),
                                                          writeEntry.key().clone(),
                                                          writeParamType,
                                                          valueType,
                                                          HirNodeId(),
                                                          ZC_ASSERT_NONNULL(writeStmtSpan),
                                                          ZC_ASSERT_NONNULL(writeValueSpan)};
      }
    }
  }
  return zc::none;
}

zc::Maybe<HirBuildResult> HirBuildContext::CallableBodyCollector::collectBorrowFacts() {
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
      return missingFact();
    }
    const ast::NodeId parameter(
        tree.node(dereference).payload.words[ast::kUnaryExpressionOperandWord]);
    auto parameterTypeIndex = context.facts.nodeTypes().indexOf(parameter);
    auto dereferenceTypeIndex = context.facts.nodeTypes().indexOf(dereference);
    auto parameterHandle = resolvedCallableParameter(context.bound.bindings(), parameter);
    zc::Maybe<HirLocalId> sourceAlias;
    if (parameterHandle == zc::none && shape.returnsLocalReborrow) {
      auto alias = resolvedOwnerLocal(context.bound.bindings(), parameter);
      auto localRoot = resolvedOwnerLocal(context.bound.bindings(), shape.localReference);
      if (alias == zc::none || localRoot == zc::none || local == zc::none ||
          shape.localInitializer == zc::none ||
          ZC_ASSERT_NONNULL(alias) != ZC_ASSERT_NONNULL(localRoot)) {
        return missingFact();
      }
      ZC_IF_SOME(initializer, shape.localInitializer) {
        parameterHandle = resolvedCallableParameter(context.bound.bindings(), initializer);
      }
      if (parameterHandle == zc::none) { return missingFact(); }
      sourceAlias = HirLocalId();
    }
    if (!tree.contains(parameter) || tree.node(parameter).kind != ast::SyntaxKind::IdentExpr ||
        parameterTypeIndex == zc::none || dereferenceTypeIndex == zc::none ||
        parameterHandle == zc::none) {
      return missingFact();
    }
    size_t parameterTypeSlot = 0;
    size_t dereferenceTypeSlot = 0;
    ZC_IF_SOME(index, parameterTypeIndex) { parameterTypeSlot = index; }
    ZC_IF_SOME(index, dereferenceTypeIndex) { dereferenceTypeSlot = index; }
    const auto sourceType = context.facts.nodeTypes().entries()[parameterTypeSlot].value;
    const auto referentType = context.facts.nodeTypes().entries()[dereferenceTypeSlot].value;
    const auto operation = static_cast<ast::UnaryOperatorKind>(
        tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]);
    const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                        ? type::semantic::Mutability::Const
                                        : type::semantic::Mutability::Mutable;
    auto typeLookup = context.checkedTypes.get(sourceType);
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
        sourceType != valueType) {
      return invalidFact();
    }
    ZC_IF_SOME(handle, parameterHandle) {
      auto authority = context.registries.callableParameter(handle);
      if (authority == zc::none) { return missingFact(); }
      ZC_IF_SOME(entry, authority) {
        bool matches = false;
        for (const auto& candidate : parameters) {
          if (candidate.key == entry.key() && candidate.type == sourceType) { matches = true; }
        }
        if (!matches) { return invalidFact(); }
        if (sourceAlias != zc::none) {
          ast::NodeId initializer;
          ZC_IF_SOME(value, shape.localInitializer) { initializer = value; }
          auto initializerTypeIndex = context.facts.nodeTypes().indexOf(initializer);
          auto initializerSpan = context.compactRange(tree.node(initializer).range);
          if (initializerTypeIndex == zc::none || initializerSpan == zc::none) {
            return missingFact();
          }
          size_t initializerTypeSlot = 0;
          ZC_IF_SOME(index, initializerTypeIndex) { initializerTypeSlot = index; }
          if (context.facts.nodeTypes().entries()[initializerTypeSlot].value != sourceType) {
            return invalidFact();
          }
          parameterReference = HirParameterReferenceExpression{HirNodeId(), entry.key().clone(),
                                                               sourceType, HirValueCategory::Place,
                                                               ZC_ASSERT_NONNULL(initializerSpan)};
        }
        parameterReborrow = HirParameterReborrowExpression{
            HirNodeId(), entry.key().clone(), zc::mv(sourceAlias), sourceType,
            valueType,   expectedMutability,  valueSpanValue};
      }
    }
  }
  if (shape.returnsLocalBorrow) {
    auto sourceTypeIndex = context.facts.nodeTypes().indexOf(shape.localReference);
    if (sourceTypeIndex == zc::none || local == zc::none) { return missingFact(); }
    size_t sourceTypeSlot = 0;
    ZC_IF_SOME(index, sourceTypeIndex) { sourceTypeSlot = index; }
    const auto sourceType = context.facts.nodeTypes().entries()[sourceTypeSlot].value;
    const auto operation = static_cast<ast::UnaryOperatorKind>(
        tree.node(shape.value).payload.words[ast::kUnaryExpressionOpWord]);
    const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                        ? type::semantic::Mutability::Const
                                        : type::semantic::Mutability::Mutable;
    auto borrowTypeLookup = context.checkedTypes.get(valueType);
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
      return invalidFact();
    }
    localBorrow = HirLocalBorrowExpression{HirNodeId(), HirLocalId(),       sourceType,
                                           valueType,   expectedMutability, valueSpanValue};
  }
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
