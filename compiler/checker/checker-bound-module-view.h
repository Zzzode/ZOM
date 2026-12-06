// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/graph/parsed-module.h"
#include "compiler/workspace/materialization/verified-bound-module-query.h"

namespace zomlang::compiler::driver::module_graph_query {

/// \brief Checker handoff retaining one verified bound-module capability lease.
class CheckerBoundModuleView final {
public:
  using BoundModuleLease = query::QueryCapabilityLease<const VerifiedBoundModule>;

  ~CheckerBoundModuleView() noexcept(false);
  CheckerBoundModuleView(CheckerBoundModuleView&&) noexcept;
  CheckerBoundModuleView& operator=(CheckerBoundModuleView&&) noexcept;
  ZC_DISALLOW_COPY(CheckerBoundModuleView);

  ZC_NODISCARD static zc::Maybe<CheckerBoundModuleView> from(BoundModuleLease&& lease);
  ZC_NODISCARD CheckerBoundModuleView retain() const;
  ZC_NODISCARD identity::SemanticContextBrand semanticContext() const noexcept;
  ZC_NODISCARD identity::CompilationUnitId compilationUnit() const noexcept;
  ZC_NODISCARD identity::CrateId crate() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD identity::SourceFileId sourceFile() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& semanticFingerprint() const noexcept;
  ZC_NODISCARD const ast::Tree& tree() const noexcept;
  ZC_NODISCARD const binder::CanonicalParsedModule& parsedModule() const noexcept;
  ZC_NODISCARD const binder::ImmutableDefinitionInventory& definitions() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::MaterializedDependencyExportSurface> dependencySurfaces()
      const noexcept;
  ZC_NODISCARD zc::Maybe<const binder::MaterializedDependencyExportSurface&> preludeSurface()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ImportBindingFact> resolvedImports() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const binder::ModuleAliasBindingFact> resolvedModuleAliases()
      const noexcept;
  ZC_NODISCARD const binder::ImmutableBindingMetadata& bindings() const noexcept;
  ZC_NODISCARD const binder::VerifiedExportSurface& bindingSurface() const noexcept;
  ZC_NODISCARD const BoundModuleLease& boundModuleLease() const noexcept;

private:
  struct Impl;
  explicit CheckerBoundModuleView(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

}  // namespace zomlang::compiler::driver::module_graph_query
