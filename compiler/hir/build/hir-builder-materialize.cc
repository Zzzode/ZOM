// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/basic/sort.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/hir/build/hir-pending.h"
#include "compiler/hir/build/lower-expr-aggregate.h"
#include "compiler/hir/build/lower-expr-binary.h"
#include "compiler/hir/build/lower-expr-borrow.h"
#include "compiler/hir/build/lower-expr-call.h"
#include "compiler/hir/build/lower-expr-field-arithmetic.h"
#include "compiler/hir/build/lower-generic.h"
#include "compiler/hir/build/lower-stmt-control.h"
#include "compiler/hir/build/lower-stmt-discarded-call.h"
#include "compiler/hir/build/lower-stmt-write.h"
#include "compiler/hir/hir-call-arithmetic.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

namespace {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

template <typename Declaration>
void sortPending(zc::Vector<Declaration>& values) {
  basic::stableSort(values.asPtr(), [](const auto& left, const auto& right) {
    return left.declarationSpan.byteStart < right.declarationSpan.byteStart ||
           (left.declarationSpan.byteStart == right.declarationSpan.byteStart &&
            lessBytes(left.orderingKey.asPtr(), right.orderingKey.asPtr()));
  });
}

// Interns a primitive type and returns its semantic id, or none when
// canonicalization or interning fails.  Used to resolve the i32 tag and bool
// comparison-result types for the forced-unwrap (`!!`) CFG.
zc::Maybe<identity::SemanticTypeId> internPrimitiveType(type::SemanticTypeStore& store,
                                                        type::semantic::PrimitiveKind kind) {
  auto canonical =
      store.canonicalizeClosed(type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = store.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

}  // namespace

HirFactCollection HirBuildContext::materialize(HirNodeBuilder& nodes) {
  sortPending(pending);
  sortPending(pendingFunctions);
  for (auto& value : pending) {
    const auto declarationId = nodes.allocateNode(value.declarationNode);
    const auto patternId = nodes.allocateNode(value.patternNode);
    const auto initializerId = nodes.allocateNode(value.initializerNode);
    zc::Maybe<checker::checked::CanonicalConstValue> constant;
    ZC_IF_SOME(constantValue, value.constant) { constant = constantValue.clone(); }
    nodes.table.add(HirValueDeclaration{
        declarationId, value.definition, value.definitionKind, value.declaredType,
        value.inferredType, value.mutability, value.visibility.clone(), value.linkage,
        value.declarationSpan, patternId, initializerId, zc::mv(constant)});
    nodes.table.add(HirBindingPattern{patternId, value.definition, value.inferredType,
                                      value.inferredType, true, value.patternSpan});
    nodes.table.add(HirScalarLiteralExpression{initializerId, value.inferredType,
                                               value.literal.clone(), HirValueCategory::Value,
                                               value.initializerSpan});
  }
  for (auto& value : pendingFunctions) {
    // Each pending body variant maps to exactly one lowering
    // helper. The variant type is the discriminant; no field-presence checks.
    HirFnCtx fnCtx(nodes);
    if (value.recursiveBody) {
      auto lowered = lowerRecursiveBody(value, fnCtx);
      if (lowered.is<HirBuildResult>()) {
        ZC_IF_SOME(prior, value.priorBodyRejection) {
          return HirBuildResult::capabilityRejected(zc::mv(prior));
        }
        return zc::mv(lowered).get<HirBuildResult>();
      }
      continue;
    }
    if (value.shape.is<DynCarrierBody>()) {
      lowerDynCarrierFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ByValueParameterFieldReturn>()) {
      lowerReceiverFieldReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverFieldWriteReturn>()) {
      lowerReceiverFieldWriteReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverFieldReturn>()) {
      lowerReceiverFieldReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<VoidLetBody>()) {
      lowerVoidLetBodyFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<EmptyVoidBody>() || value.shape.is<DestructorFieldWriteBody>() ||
        value.shape.is<DestructorMethodCallBody>()) {
      lowerEmptyBodyVoidFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<VoidMutatingMethod>()) {
      lowerVoidReceiverFieldWriteFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ScalarLiteralReturn>() || value.shape.is<ParameterReferenceReturn>()) {
      lowerScalarReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<FixedArrayBody>()) {
      const auto firstBodyNode = nodes.table.size();
      auto lowered = lowerFixedArrayBody(value, fnCtx);
      if (lowered.is<HirBuildResult>()) {
        auto rejection = zc::mv(lowered).get<HirBuildResult>();
        const auto& inventory = bound.definitions();
        const auto position = inventory.indexOf(value.definition);
        if (!isUnsupportedBody(rejection) || position == zc::none ||
            !isRecursiveBodyEligible(inventory.definitions()[ZC_ASSERT_NONNULL(position)],
                                     value.bodyNode, lookupSignature(value.definition))) {
          return rejection;
        }
        nodes.truncate(firstBodyNode);
        HirFnCtx recursiveContext(nodes);
        if (lowerRecursiveBody(value, recursiveContext).is<HirBuildResult>()) return rejection;
      }
      continue;
    }
    if (value.shape.is<LocalReturn>() || value.shape.is<StaticLengthReturn>()) {
      lowerLocalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<UninitializedLocalReturn>()) {
      lowerUninitializedLocalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<SequentialLocalReturn>()) {
      lowerSequentialLocalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DynFieldAccessReturn>()) {
      lowerDynFieldAccessReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ComparisonReturn>()) {
      lowerComparisonReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<PrimitiveBinaryReturn>()) {
      lowerPrimitiveBinaryReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<PrimitiveUnaryReturn>()) {
      lowerPrimitiveUnaryReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverFieldArithmeticReturn>()) {
      lowerReceiverFieldArithmeticFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<AggregateReturn>()) {
      lowerAggregateReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ExistentialReturn>()) {
      lowerExistentialReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<AggregateFieldProjectionReturn>()) {
      lowerAggregateFieldProjectionFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalFieldBinaryReturn>()) {
      lowerLocalFieldBinaryFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<UninitializedFieldProjectionReturn>()) {
      lowerUninitializedFieldProjectionReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalWriteReturn>()) {
      lowerLocalWriteFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalFieldProjectionReturn>()) {
      lowerLocalFieldWriteFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectScalarLocalCallReturn>()) {
      lowerDirectScalarLocalCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<CapturingClosureAliasCallReturn>()) {
      lowerCapturingClosureAliasCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ClosureValueCallReturn>()) {
      lowerClosureValueCallReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectAggregateCallReturn>()) {
      lowerDirectAggregateCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectExistentialCallReturn>()) {
      lowerDirectExistentialCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectCallReturn>() || value.shape.is<ErrorPropagateCallReturn>()) {
      lowerDirectCallReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ErrorUnwrapCallReturn>()) {
      // Compute the error-unwrap tag and bool types on the variant before
      // lowering, mirroring the old guard-side computation.
      auto& unwrap = value.shape.get<ErrorUnwrapCallReturn>();
      auto tagType = internPrimitiveType(semanticTypes, type::semantic::PrimitiveKind::I32);
      if (tagType == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             9001);
      }
      auto boolType = internPrimitiveType(semanticTypes, type::semantic::PrimitiveKind::Bool);
      if (boolType == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             9002);
      }
      unwrap.errorUnwrapTagType = zc::mv(tagType);
      unwrap.errorUnwrapBoolType = zc::mv(boolType);
      lowerDirectCallReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectCallInitializerReturn>()) {
      lowerDirectCallInitializerFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<TaskJoinInitializerReturn>()) {
      lowerTaskJoinInitializerFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<TaskSpawnInitializerReturn>()) {
      if (value.shape.get<TaskSpawnInitializerReturn>().joinPart != zc::none) {
        lowerCombinedTaskSpawnJoinFunction(zc::mv(value), fnCtx);
      } else {
        lowerTaskSpawnInitializerFunction(zc::mv(value), fnCtx);
      }
      continue;
    }
    if (value.shape.is<DiscardedReceiverCall>()) {
      lowerDiscardedReceiverCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverCallReturn>()) {
      lowerReceiverCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverSelfCallReturn>()) {
      lowerReceiverSelfCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ParameterReceiverCallReturn>()) {
      lowerParameterReceiverCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ConditionalReturn>()) {
      lowerConditionalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ChainedConditionalReturn>()) {
      lowerChainedConditionalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LeadingLocalConditionalReturn>()) {
      lowerLeadingLocalConditionalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LoopBodyReturn>()) {
      lowerLoopBodyReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ComparisonLoopBodyReturn>()) {
      lowerComparisonLoopBodyReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ConditionalLocalWriteReturn>()) {
      lowerConditionalLocalWriteReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ForLoopReturn>()) {
      lowerForLoopReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ForLoopAccumulatorReturn>()) {
      lowerForLoopAccumulatorReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<NestedForLoopAccumulatorReturn>()) {
      lowerNestedForLoopAccumulatorReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ForInLoopAccumulatorReturn>()) {
      lowerForInLoopAccumulatorReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ParameterReborrowReturn>()) {
      lowerParameterReborrowReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<UnsafeScalarReturn>()) {
      lowerUnsafeScalarReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<RawPointerWriteReturn>()) {
      lowerRawPointerWriteReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<RawDereferenceReturn>()) {
      lowerRawDereferenceReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalAliasReborrowReturn>()) {
      lowerLocalAliasReborrowReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalBorrowReturn>()) {
      lowerLocalBorrowReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    // Fail-closed net for residual parameter-initialized write shapes the
    // dedicated LocalWriteReturn arm does not claim (an unsafe block, a call
    // or aggregate in the body, a field projection, or a non-plain write).
    // The plain literal/parameter scalar families are intercepted above and
    // never reach GenericShape; only the unclaimed residuals drain as the
    // expression-statement capability code ZOM4098 rather than reaching the
    // generic materializer and failing downstream as an internal error.
    if (value.shape.is<GenericShape>()) {
      const auto& generic = value.shape.get<GenericShape>();
      if (generic.local != zc::none && ZC_ASSERT_NONNULL(generic.local).initializer != zc::none &&
          generic.parameterReference != zc::none && generic.localWrites.size() != 0 &&
          generic.localReference != zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            value.definition, registries, ir::IrFailureKind::UnsupportedExpressionStatement,
            sourceFiles.expand(generic.localWrites[0].sourceSpan));
      }
      // The generic materializer emits an initializer node only for a scalar
      // literal, a nominal aggregate, or a parameter reference. Every other
      // initializer form (`let p: P = make();`) leaves the declared
      // initializer node unclaimed, which the verifier reports as a missing
      // fact and turns an ordinary body into an internal error. Drain it as
      // the function-body capability code instead.
      if (generic.local != zc::none && ZC_ASSERT_NONNULL(generic.local).initializer != zc::none &&
          generic.literal == zc::none && generic.aggregate == zc::none &&
          generic.parameterReference == zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            value.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(
                ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(generic.local).initializerSpan)));
      }
    }
    // Generic catch-all: shapes no specialized guard claims land here.
    { lowerGenericFunction(zc::mv(value), fnCtx); }
  }
  // Whole-body admission for call-initialized sequential bodies.
  //
  // The per-binding loop above could only decide whether a checked call can be
  // represented as one HIR record. It cannot decide whether the enclosing body
  // is one the MIR and LIR lowerings emit, because it runs before any HIR
  // record exists. That decision is made here, on exactly the records the
  // lowering will read, by the same function the MIR strategy and the HIR
  // verifier call. A body outside the predicate drains as a capability
  // rejection (ZOM4099) instead of reaching a lowering that cannot emit it.
  zc::HashMap<identity::DefId, HirNodeId> callFunctions;
  if (!sequentialCallDefinitions.empty()) {
    for (const auto& function : nodes.table.functions()) {
      // An invalid ID marks an ambiguous definition, rejected by validation.
      if (callFunctions.find(function.definition) == zc::none) {
        callFunctions.insert(function.definition, function.node);
      } else {
        callFunctions.upsert(function.definition, HirNodeId{});
      }
    }
    for (const auto definition : sequentialCallDefinitions) {
      const auto functionNode = callFunctions.find(definition);
      if (functionNode == zc::none) continue;
      const auto function = nodes.table.functions(ZC_ASSERT_NONNULL(functionNode));
      if (function == zc::none) continue;
      const auto block = nodes.table.blocks(ZC_ASSERT_NONNULL(function).body);
      if (block == zc::none) continue;
      if (detail::matchCallThenLocalArithmetic(nodes.table, semanticTypes,
                                               ZC_ASSERT_NONNULL(function),
                                               ZC_ASSERT_NONNULL(block)) == zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(ZC_ASSERT_NONNULL(function).sourceSpan));
      }
    }
  }
  // RFC 0066 R7 residual guard: every checker task fact must have been lowered
  // into a task HIR pool. A fact whose call sits outside the supported
  // single-local initializer position was never classified, so reject its owner
  // as a capability drain (ZOM4099) rather than letting it pool as an ordinary
  // direct call or reach an internal invariant.
  const auto taskFactLowered = [&](ast::NodeId node) {
    for (const auto& lowered : loweredTaskCalls) {
      if (lowered == node) return true;
    }
    return false;
  };
  for (const auto& entry : facts.taskSpawns().entries()) {
    if (taskFactLowered(entry.value.node)) continue;
    const auto owner =
        enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.value.node);
    if (owner == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries, 8);
    }
    return rejectHirCapability<HirModuleCandidate>(ZC_ASSERT_NONNULL(owner), registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   entry.value.sourceSpan.clone());
  }
  for (const auto& entry : facts.taskJoins().entries()) {
    if (taskFactLowered(entry.value.node)) continue;
    const auto owner =
        enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.value.node);
    if (owner == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries, 9);
    }
    return rejectHirCapability<HirModuleCandidate>(ZC_ASSERT_NONNULL(owner), registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   entry.value.sourceSpan.clone());
  }
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
