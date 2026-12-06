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

const LoopContext& LoopContextStack::atDepth(size_t depth) const {
  ZC_IREQUIRE(depth < contexts.size(), "loop exit target must be active");
  return contexts[contexts.size() - 1 - depth];
}

}  // namespace zomlang::compiler::mir::detail
