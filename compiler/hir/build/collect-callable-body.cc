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

  return CallableBodyCollector(*this, site).collect();
}

HirBuildContext::CallableBodyCollector::CallableBodyCollector(HirBuildContext& context,
                                                              const CallableSite& site)
    : context(context),
      site(site),
      definition(site.definition),
      shape(site.shape),
      ordinal(site.ordinal),
      tree(context.bound.tree()) {}

HirBuildResult HirBuildContext::CallableBodyCollector::missingFact() const {
  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                       ir::IrFailureKind::MissingRequiredFact, context.module,
                                       context.registries, ordinal + 2);
}

HirBuildResult HirBuildContext::CallableBodyCollector::invalidFact() const {
  return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                       ir::IrFailureKind::InvalidFact, context.module,
                                       context.registries, ordinal + 2);
}

HirBuildResult HirBuildContext::CallableBodyCollector::unsupportedBody() const {
  return rejectHirCapability<HirModuleCandidate>(definition.definition, context.registries,
                                                 ir::IrFailureKind::UnsupportedSourceConstruct,
                                                 definition.source.clone());
}

HirFactCollection HirBuildContext::CallableBodyCollector::publish(PendingFunctionShape bodyShape,
                                                                  bool recursiveBody) {
  context.pendingFunctions.add(PendingFunctionDeclaration{
      definition.definition, definition.node, resultType, zc::mv(parameters),
      zc::mv(methodReceiver), zc::mv(functionVisibility), linkageValue,
      context.compactSpan(definition.source), bodySpanValue, returnSpanValue, valueSpanValue,
      definition.key.encode(), shape.body, shape.returnStatement, shape.value,
      zc::mv(unsafeBlockSpan), zc::mv(bodyShape), recursiveBody});
  return CollectedHirFacts{};
}

HirFactCollection HirBuildContext::CallableBodyCollector::collect() {
  ZC_IF_SOME(failure, collectSignature()) { return zc::mv(failure); }
  if (shape.returnsArrayElement) {
    return publish(FixedArrayBody{shape.localPattern, ZC_ASSERT_NONNULL(shape.localInitializer),
                                  shape.localWrites});
  }
  if (shape.isVoidBody) return collectVoidBody();
  if (shape.isSequentialLocalReturn) return collectSequentialBody();
  if (shape.dynFieldAccessReturn) return collectDynamicFieldCall();
  if (shape.returnsLocal) {
    ZC_IF_SOME(failure, checkLocalReceiver()) { return zc::mv(failure); }
    if (shape.returnsLocalFieldBinary) return collectLocalFieldBinary();
    ZC_IF_SOME(failure, collectSingleLocal()) { return zc::mv(failure); }
  } else {
    ZC_IF_SOME(failure, collectValueFacts()) { return zc::mv(failure); }
  }
  ZC_IF_SOME(failure, collectBorrowFacts()) { return zc::mv(failure); }
  ZC_IF_SOME(failure, collectCallFacts()) { return zc::mv(failure); }

  auto loopResult = context.collectLoopFacts(site, resultType, parameters.asPtr());
  if (loopResult.is<HirBuildResult>()) return zc::mv(loopResult).get<HirBuildResult>();
  auto bodyShape = selectShape(loopResult.get<LoopFacts>());
  if (bodyShape.is<HirBuildResult>()) return zc::mv(bodyShape).get<HirBuildResult>();
  return publish(zc::mv(bodyShape).get<PendingFunctionShape>());
}

}  // namespace zomlang::compiler::hir::detail
