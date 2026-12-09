// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/build/hir-build-context.h"

namespace zomlang::compiler::hir::detail {

bool isUnitSemanticType(const type::SemanticTypeStore& store, identity::SemanticTypeId id);

class HirBuildContext::CallableBodyCollector final {
public:
  CallableBodyCollector(HirBuildContext& context, const CallableSite& site);
  HirFactCollection collect();
  HirFactCollection collectRecursive();
  HirFactCollection collectDynBody();

private:
  struct SequentialBindings {
    zc::Vector<PendingSequentialBinding> values;
    zc::Vector<binder::OwnerLocalBindingId> ids;
    bool hasDirectCall = false;
  };

  HirBuildResult missingFact() const;
  HirBuildResult invalidFact() const;
  HirBuildResult unsupportedBody() const;
  HirFactCollection publish(PendingFunctionShape bodyShape, bool recursiveBody = false);
  zc::Maybe<HirBuildResult> collectSignature(bool dynBody = false, bool recursiveBody = false);
  bool matchesErasure(const checker::checked::CoercionAdjustment& adjustment,
                      checker::checked::CoercionSite site,
                      const PendingDynExpression& expression) const;
  zc::Maybe<PendingDynWrite> collectDynWrite(
      ast::NodeId statement, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynConditionalWrite> collectDynConditionalWrite(
      ast::NodeId statement, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynExpression> collectDynExpression(
      ast::NodeId node, zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynExpression> collectDynBodyCall(
      ast::NodeId node, identity::SemanticTypeId type, ir::CompactSpan span,
      zc::ArrayPtr<const binder::OwnerLocalBindingId> bindingIds,
      zc::ArrayPtr<const PendingDynLocal> bindings);
  zc::Maybe<PendingDynExpression> collectDynBodyAggregate(ast::NodeId node,
                                                          identity::SemanticTypeId type,
                                                          ir::CompactSpan span) const;
  HirFactCollection collectVoidBody();
  HirFactCollection collectSequentialBody();
  zc::Maybe<HirBuildResult> collectSequentialBindings(const SequentialLocalShape& sequentialShape,
                                                      SequentialBindings& bindings);
  HirFactCollection collectDynamicFieldCall();
  zc::Maybe<HirBuildResult> checkLocalReceiver();
  HirFactCollection collectLocalFieldBinary();
  zc::Maybe<HirBuildResult> collectSingleLocal();
  zc::Maybe<HirBuildResult> collectLocalInitializer(ast::NodeId initializer,
                                                    ir::CompactSpan patternSpan,
                                                    identity::SemanticTypeId localType);
  zc::Maybe<HirBuildResult> collectLocalWrites();
  zc::Maybe<HirBuildResult> collectLocalReturnOperation();
  zc::Maybe<HirBuildResult> collectEnumReturn();
  zc::Maybe<HirBuildResult> collectAggregateReturn();
  zc::Maybe<HirBuildResult> collectRawPointerReturn();
  zc::Maybe<HirBuildResult> collectParameterFieldReturn();
  zc::Maybe<HirBuildResult> collectReceiverFieldReturn();
  zc::Maybe<HirBuildResult> collectReceiverSelfCall();
  zc::Maybe<HirBuildResult> collectReceiverFieldArithmetic();
  zc::Maybe<HirBuildResult> collectValueFacts();
  zc::Maybe<HirBuildResult> collectBorrowFacts();
  zc::Maybe<HirBuildResult> collectCallFacts();
  zc::Maybe<HirBuildResult> appendDynCallArgument(
      ast::NodeId argumentNode, const checker::checked::CheckedArgumentFact& argument,
      zc::Vector<HirDirectCallArgument>& lowered);
  zc::OneOf<PendingFunctionShape, HirBuildResult> selectShape(LoopFacts& loops);
  zc::OneOf<PendingFunctionShape, HirBuildResult> collectConditionalLocalWrite();

  HirBuildContext& context;
  const CallableSite& site;
  const binder::MaterializedDefinitionInventoryEntry& definition;
  const FunctionReturnShape& shape;
  uint32_t ordinal;
  const ast::Tree& tree;

  identity::SemanticTypeId resultType;
  identity::SemanticTypeId valueType;
  zc::Vector<HirParameter> parameters;
  zc::Maybe<HirParameter> methodReceiver;
  HirVisibility functionVisibility = HirVisibility::external();
  HirLinkage linkageValue = HirLinkage::Internal;
  ir::CompactSpan bodySpanValue;
  ir::CompactSpan returnSpanValue;
  ir::CompactSpan valueSpanValue;
  zc::Maybe<ir::CompactSpan> unsafeBlockSpan;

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
  bool returnsStaticLength = false;
  zc::Maybe<HirParameterReferenceExpression> parameterReference;
  zc::Maybe<HirParameterReborrowExpression> parameterReborrow;
  zc::Maybe<HirParameterReferenceExpression> rawDereferenceSource;
  zc::Maybe<HirRawPointerWriteStatement> rawDereferenceWrite;
  zc::Maybe<ir::CompactSpan> writeUnsafeBlockSpan;
  zc::Maybe<checker::checked::CanonicalConstValue> rawDereferenceWriteLiteral;
  zc::Maybe<HirLocalBorrowExpression> localBorrow;
};

}  // namespace zomlang::compiler::hir::detail
