// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/module-initialization-analysis.h"
#include "compiler/checker/facts/signature-facts-fwd.h"
#include "compiler/checker/inference/checked-facts-fwd.h"
#include "compiler/diagnostics/fact/semantic-diagnostic-fact.h"
#include "compiler/type/semantic-type-store.h"
#include "compiler/workspace/graph/module-initialization-capability.h"
#include "zc/core/array.h"
#include "zc/core/string.h"

namespace zomlang::compiler::checker {

/// \brief Project signature-stage failures and advisories into immutable facts.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult projectSignatureSourceDiagnostics(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes,
    const signature::SignatureFactsSourceRejected& rejected);

/// \brief Project successful signature/coherence advisories for one module.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult projectSignatureAdvisories(
    identity::ModuleId module, const CheckerIdentityAuthority& identities,
    zc::ArrayPtr<const signature::SignatureAdvisoryRef> advisories);

/// \brief Project closed Checker source failures into immutable diagnostic facts.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult projectCheckedFactsSourceFailures(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes,
    zc::ArrayPtr<const checked::CheckerFailureRef> failures);

/// \brief Project checker-owned module initialization cycles into immutable facts.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult
projectInitializationDependencyCycleFailures(const CheckerBoundModuleView& boundModule,
                                             const CheckerIdentityAuthority& identities,
                                             const ModuleInitializationAnalysis& analysis);

/// \brief Project one module-system cross-crate initialization capability rejection.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult
projectCrossCrateInitializationFailure(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    const ModuleInitializationAnalysis& analysis,
    const workspace::CrossCrateInitializationCapability& capability);

/// \brief Project one mutable-global task-capability rejection.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult
projectMutableGlobalAcrossTasksFailure(const CheckerBoundModuleView& boundModule,
                                       const CheckerIdentityAuthority& identities,
                                       const ModuleInitializationAnalysis& analysis,
                                       const workspace::MutableGlobalCapability& capability);

/// \brief Project one verifier-admitted global coherence source failure.
ZC_NODISCARD diagnostics::SemanticDiagnosticBatchProjectionResult projectCoherenceSourceFailure(
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes,
    const coherence::CoherenceFailureRef& failure);

/// \brief Deterministically render one verifier-admitted structured diagnostic argument.
ZC_NODISCARD zc::String renderCheckerDisplayArgument(
    const checked::CheckerDisplayArgument& argument, const CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes);

}  // namespace zomlang::compiler::checker
