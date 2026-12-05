// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/hir-node-table.h"

namespace zomlang::compiler::hir {

struct HirModuleCandidate::Impl final {
  Impl(VerifiedCheckedModule&& checkedModule, detail::HirNodeBuilder&& nodes,
       ir::SourceFileTable&& sourceFiles) noexcept
      : checkedModule(zc::mv(checkedModule)),
        nodes(zc::mv(nodes)),
        sourceFiles(zc::mv(sourceFiles)) {}

  VerifiedCheckedModule checkedModule;
  detail::HirNodeBuilder nodes;
  ir::SourceFileTable sourceFiles;
};

}  // namespace zomlang::compiler::hir
