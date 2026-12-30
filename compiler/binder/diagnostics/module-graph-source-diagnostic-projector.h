// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/graph/module-dependency-requests.h"
#include "compiler/binder/graph/module-graph-cycle-witness.h"
#include "compiler/binder/graph/module-graph-source-failure.h"
#include "compiler/diagnostics/fact/semantic-diagnostic-fact.h"

namespace zomlang::compiler::binder {

/// \brief One current source site backing a canonical cycle witness edge.
class ModuleGraphCycleSite final {
public:
  ModuleGraphCycleSite(identity::ModuleKey&& requester, identity::ModuleResolutionKey&& request,
                       identity::SourceSpan&& span, uint32_t schemaPreorderOrdinal) noexcept;
  ModuleGraphCycleSite(ModuleGraphCycleSite&&) noexcept = default;
  ModuleGraphCycleSite& operator=(ModuleGraphCycleSite&&) noexcept = default;
  ZC_DISALLOW_COPY(ModuleGraphCycleSite);

  ZC_NODISCARD const identity::ModuleKey& requester() const noexcept;
  ZC_NODISCARD const identity::ModuleResolutionKey& request() const noexcept;
  ZC_NODISCARD const identity::SourceSpan& span() const noexcept;
  ZC_NODISCARD uint32_t schemaPreorderOrdinal() const noexcept;

private:
  identity::ModuleKey requesterValue;
  identity::ModuleResolutionKey requestValue;
  identity::SourceSpan spanValue;
  uint32_t schemaPreorderOrdinalValue;
};

/// \brief Projects one verified module-graph source failure to a canonical fact batch.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult projectModuleGraphSourceFailure(
    const VerifiedParsedModule& parsed, const ModuleGraphSourceFailure& failure);

/// \brief Projects an explicit root declaration that differs from its selected module path.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult
projectModuleDeclarationNameMismatch(const VerifiedParsedModule& parsed,
                                     const identity::ModuleKey& selectedModule);

/// \brief Rejects an extern block used as an exportable declaration.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult projectExternBlockExports(
    const VerifiedParsedModule& parsed, const identity::ModuleKey& selectedModule);

/// \brief Projects every retained site of one module-resolution failure.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult
projectModuleDependencyResolutionFailure(const VerifiedParsedModule& parsed,
                                         const ModuleDependencyRequest& request, bool ambiguous);

/// \brief Projects one canonical import or re-export cycle witness to a source fact batch.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult projectModuleGraphCycleFailure(
    const ModuleGraphCycleWitness& witness, zc::ArrayPtr<const ModuleGraphCycleSite> sites);

}  // namespace zomlang::compiler::binder
