// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/graph/module-graph-cycle-witness.h"
#include "compiler/query/query-database-fwd.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"

namespace zomlang::compiler::workspace::module_graph_query {

using ModuleGraphCycleProviderResult = query::CapabilityProviderResult<MaterializeModuleGraph>;

zc::OneOf<ModuleGraphSccRecord, query::QueryRuntimeFailure, binder::ModuleGraphCycleWitness>
verifyModuleGraphSccResult(const ModuleGraphRecord& graph,
                           const query::TypedQueryResult<ModuleGraphSccRecord>& sccResult,
                           zc::ArrayPtr<const identity::ModuleKey> modules);

ModuleGraphCycleProviderResult projectModuleGraphCycleRejection(
    query::CapabilityQueryContext<MaterializeModuleGraph>& context,
    const binder::ModuleGraphCycleWitness& witness);

}  // namespace zomlang::compiler::workspace::module_graph_query
