// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/interface/interface-source.h"
#include "zc/core/array.h"
#include "zc/core/common.h"

namespace zomlang::compiler::ownership {
class AdmittedBoundModule;
}

namespace zomlang::compiler::interface {

namespace detail {

bool isDirectModuleImport(const binder::ImportBindingFact& import,
                          const binder::VerifiedExportSurface& source);
bool importsConfiguredPrelude(const ownership::AdmittedBoundModule& requester,
                              const binder::VerifiedExportSurface& source);
zc::Maybe<binder::BindingNameKey> moduleAliasName(const checker::CheckerBoundModuleView& requester,
                                                  const binder::ModuleAliasBindingFact& alias);

}  // namespace detail

/// \brief Projects the exact requester-visible signature capability from prior interfaces.
class ImportedSignatureViewProjector final {
public:
  ZC_NODISCARD static zc::Maybe<checker::cross_module::ImportedSignatureView> build(
      const ownership::AdmittedBoundModule& requester,
      zc::ArrayPtr<const VerifiedInterfaceSource> dependencyInterfaces,
      const type::SemanticTypeStore& semanticTypes,
      const checker::CheckerIdentityAuthority& identities);
};

}  // namespace zomlang::compiler::interface
