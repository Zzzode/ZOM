// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/ir/ir-identity.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::mir::detail {

/// Targets for control transfer out of a loop body.
struct LoopContext final {
  MirBlockId exit;
  MirBlockId continueTarget;
  size_t lexicalDepth;
  size_t unsafeDepth;
  bool hasBreak = false;
  bool hasContinue = false;
};

/// Active loop destinations ordered from the outermost loop to the innermost.
class LoopContextStack final {
public:
  void push(LoopContext context);
  void pop() noexcept;
  LoopContext& atDepth(size_t depth, bool loopsOnly);

private:
  zc::Vector<LoopContext> contexts;
};

}  // namespace zomlang::compiler::mir::detail
