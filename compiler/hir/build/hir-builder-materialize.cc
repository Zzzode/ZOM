// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/basic/sort.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/hir/build/lower-task-body.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"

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
    zc::Vector<HirConstantDependency> dependencies;
    for (const auto& dependency : value.dependencies) {
      dependencies.add(HirConstantDependency{dependency.definition, dependency.digest});
    }
    nodes.table.add(HirValueDeclaration{
        declarationId, value.definition, value.definitionKind, value.declaredType,
        value.inferredType, value.mutability, value.visibility.clone(), value.linkage,
        value.declarationSpan, patternId, initializerId, zc::mv(constant), zc::mv(dependencies),
        value.sourceOrdinal});
    nodes.table.add(HirBindingPattern{patternId, value.definition, value.inferredType,
                                      value.inferredType, true, value.patternSpan});
    if (value.runtimeInitialized) {
      nodes.table.add(HirRuntimeInitializerExpression{
          initializerId, value.inferredType, zc::mv(value.runtimeOperations), value.runtimeRoot,
          zc::mv(value.runtimeDependencies), value.initializerSpan});
    } else {
      nodes.table.add(HirScalarLiteralExpression{initializerId, value.inferredType,
                                                 value.literal.clone(), HirValueCategory::Value,
                                                 value.initializerSpan});
    }
  }
  for (auto& value : pendingFunctions) {
    HirFnCtx fnCtx(nodes);
    if (value.shape.is<PendingRecursiveBody>()) {
      auto lowered = lowerRecursiveBody(value, fnCtx);
      if (lowered.is<HirBuildResult>()) return zc::mv(lowered).get<HirBuildResult>();
    } else if (value.shape.is<DynCarrierBody>()) {
      lowerDynCarrierFunction(zc::mv(value), fnCtx);
    } else if (value.shape.is<TaskJoinInitializerReturn>()) {
      lowerTaskJoinInitializerFunction(zc::mv(value), fnCtx);
    } else if (value.shape.is<TaskSpawnInitializerReturn>()) {
      if (value.shape.get<TaskSpawnInitializerReturn>().joinPart != zc::none) {
        lowerCombinedTaskSpawnJoinFunction(zc::mv(value), fnCtx);
      } else {
        lowerTaskSpawnInitializerFunction(zc::mv(value), fnCtx);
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
  const auto checkTaskFacts = [&](const auto& entries,
                                  uint32_t invalidOrdinal) -> zc::Maybe<HirBuildResult> {
    for (const auto& entry : entries) {
      if (taskFactLowered(entry.value.node)) continue;
      const auto owner =
          enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.value.node);
      if (owner == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             invalidOrdinal);
      }
      return rejectHirCapability<HirModuleCandidate>(ZC_ASSERT_NONNULL(owner), registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     entry.value.sourceSpan.clone());
    }
    return zc::none;
  };
  ZC_IF_SOME(rejected, checkTaskFacts(facts.taskSpawns().entries(), 8)) { return zc::mv(rejected); }
  ZC_IF_SOME(rejected, checkTaskFacts(facts.taskJoins().entries(), 9)) { return zc::mv(rejected); }
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
