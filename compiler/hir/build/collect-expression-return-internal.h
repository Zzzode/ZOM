// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/build/hir-build-context.h"

namespace zomlang::compiler::hir::detail {

struct HirBuildContext::ConditionalReturnState final {
  struct ExpressionCallable final {
    const checker::signature::CallableSignature& signature;
    zc::Vector<HirParameter> parameters;
    zc::Maybe<HirParameter> receiver;
    HirVisibility visibility;
    HirLinkage linkage;
  };

  static zc::OneOf<ExpressionCallable, HirBuildResult> collectCallable(
      HirBuildContext& context, const CallableSite& site,
      zc::Maybe<identity::SemanticTypeId> expectedResultType);

  const checker::signature::CallableSignature& callable;
  zc::Vector<HirParameter> parameters;
  zc::Maybe<HirParameter> conditionalReceiver;
  HirVisibility visibilityValue;
  HirLinkage linkageValue;
  ir::CompactSpan bodySpanValue;
  ir::CompactSpan returnSpanValue;
  ir::CompactSpan valueSpanValue;
  zc::Array<uint8_t> orderingKey;
  identity::SemanticTypeId conditionType;
  identity::SemanticTypeId thenType;
  identity::SemanticTypeId elseType;
  ir::CompactSpan conditionSpan;
  ir::CompactSpan thenSpan;
  ir::CompactSpan elseSpan;
};

}  // namespace zomlang::compiler::hir::detail
