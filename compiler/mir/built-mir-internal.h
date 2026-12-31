// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/mir/built-mir.h"

namespace zomlang::compiler::mir::detail {

zc::Maybe<zc::Array<uint8_t>> encodeFunction(
    const MirFunction& function, identity::ModuleId module, const ir::SourceFileTable& sourceFiles,
    const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes,
    zc::Maybe<checker::checked::CheckedFactsRecordView> records);

zc::Maybe<zc::Array<uint8_t>> encodeGlobal(const MirGlobalDeclaration& global,
                                           identity::ModuleId module,
                                           const checker::CheckerIdentityAuthority& identities,
                                           const type::SemanticTypeStore& semanticTypes);

zc::Maybe<zc::Array<uint8_t>> encodeInitializationPlan(
    const identity::InitializationPlan& plan, const checker::CheckerIdentityAuthority& identities);

zc::Maybe<zc::Array<uint8_t>> encodeBuiltInitializationPlan(
    const hir::VerifiedHirModule& hirModule, const identity::ModuleKey& moduleKey,
    const identity::InitializationPlan* suppliedPlan,
    const checker::CheckerIdentityAuthority& identities);

bool verifyClosureBoundaries(const MirFunction& function, const hir::VerifiedHirModule& hir);

bool sameConstantValue(const checker::checked::CanonicalConstValue& left,
                       const checker::checked::CanonicalConstValue& right,
                       identity::ModuleId module,
                       const checker::CheckerIdentityAuthority& identities,
                       const type::SemanticTypeStore& semanticTypes);

bool populateRuntimeInitializer(const hir::HirRuntimeInitializerExpression& node,
                                identity::SemanticTypeId type, identity::DefId definition,
                                MirGlobalDeclaration& global);

bool runtimeInitializerMatches(const hir::HirRuntimeInitializerExpression& node,
                               const MirGlobalDeclaration& global, identity::ModuleId module,
                               const checker::CheckerIdentityAuthority& identities,
                               const type::SemanticTypeStore& semanticTypes);

bool globalDependenciesMatch(const hir::HirValueDeclaration& declaration,
                             const MirGlobalDeclaration& global);

bool verifyGlobalDeclaration(const hir::HirValueDeclaration& declaration,
                             const MirGlobalDeclaration& global,
                             const hir::VerifiedHirModule& hirModule, identity::ModuleId module,
                             const checker::CheckerIdentityAuthority& identities,
                             const type::SemanticTypeStore& semanticTypes);

bool validateModuleGlobalReferences(zc::ArrayPtr<const MirGlobalDeclaration> globals,
                                    const checker::CheckerIdentityAuthority& identities,
                                    identity::ModuleId module,
                                    const MirGlobalDeclaration* replacement = nullptr);

}  // namespace zomlang::compiler::mir::detail
