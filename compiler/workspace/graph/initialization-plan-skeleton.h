// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/identity/initialization-plan.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"
#include "zc/core/common.h"

namespace zomlang::compiler::workspace {

/// \brief Build the crate-level initialization skeleton from the verified module graph.
///
/// Every module in the crate becomes one plan node, and every intra-crate
/// import, foreign re-export, or module-alias request contributes one edge.
/// The resulting plan carries no binding records yet and is ordered by the
/// canonical ModuleKey byte-order tie-break.
ZC_NODISCARD zc::Maybe<identity::InitializationPlan> buildCrateInitializationSkeleton(
    const identity::CrateKey& crate, const module_graph_query::MaterializedModuleGraph& graph);

}  // namespace zomlang::compiler::workspace
