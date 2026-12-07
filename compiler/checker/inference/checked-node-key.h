// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/identity/key/source-key.h"

namespace zomlang::compiler::checker::checked {

struct CheckedNodeKey final {
  uint32_t syntaxKind;
  uint32_t schemaPreorder;
  identity::SourceSpan sourceSpan;
};

}  // namespace zomlang::compiler::checker::checked
