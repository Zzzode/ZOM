// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/mir-loop-context.h"

namespace zomlang::compiler::mir::detail {

void LoopContextStack::push(LoopContext context) { contexts.add(context); }

void LoopContextStack::pop() noexcept {
  ZC_IREQUIRE(!contexts.empty(), "loop context stack must be active");
  contexts.removeLast();
}

LoopContext& LoopContextStack::atDepth(size_t depth, bool loopsOnly) {
  for (size_t index = contexts.size(); index != 0; --index) {
    auto& context = contexts[index - 1];
    if (loopsOnly && !context.continueTarget.isValid()) continue;
    if (depth == 0) return context;
    --depth;
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::mir::detail
