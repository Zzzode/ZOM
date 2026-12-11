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
    } else {
      auto& error = value.shape.get<PendingErrorReturn>();
      zc::Maybe<identity::SemanticTypeId> tagType;
      zc::Maybe<identity::SemanticTypeId> boolType;
      if (error.unwrap) {
        tagType = internPrimitiveType(semanticTypes, type::semantic::PrimitiveKind::I32);
        boolType = internPrimitiveType(semanticTypes, type::semantic::PrimitiveKind::Bool);
        if (tagType == zc::none || boolType == zc::none) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, value.sourceNode.value);
        }
      }
      const auto function = fnCtx.allocNode(value.sourceNode);
      const auto body = fnCtx.allocNode(value.bodyNode);
      const auto ret = fnCtx.allocNode(value.returnNode);
      const auto call = fnCtx.allocNode(value.returnValueNode);
      fnCtx.add(HirFunctionDeclaration{
          function, value.definition, value.resultType, zc::mv(value.parameters),
          zc::mv(value.receiver), zc::mv(value.visibility), value.linkage, value.declarationSpan,
          body, zc::none, error.unwrap, zc::mv(tagType), zc::mv(boolType)});
      zc::Vector<HirNodeId> statements;
      statements.add(ret);
      fnCtx.add(HirBlockStatement{body, zc::mv(statements), value.bodySpan});
      error.call.node = call;
      fnCtx.add(zc::mv(error.call));
      fnCtx.add(HirReturnStatement{ret, value.resultType, call, value.returnSpan});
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
