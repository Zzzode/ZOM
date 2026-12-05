// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/checker-bound-module-view.h"

#include "compiler/parser/query/parse-source-query.h"

namespace zomlang::compiler::driver::module_graph_query {

struct CheckerBoundModuleView::Impl final {
  Impl(BoundModuleLease&& lease, identity::SourceFileId sourceFile,
       binder::CanonicalParsedModule&& parsedModule) noexcept
      : lease(zc::mv(lease)), sourceFile(sourceFile), parsedModule(zc::mv(parsedModule)) {}

  BoundModuleLease lease;
  identity::SourceFileId sourceFile;
  binder::CanonicalParsedModule parsedModule;
};

CheckerBoundModuleView::CheckerBoundModuleView(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
CheckerBoundModuleView::~CheckerBoundModuleView() noexcept(false) = default;
CheckerBoundModuleView::CheckerBoundModuleView(CheckerBoundModuleView&&) noexcept = default;
CheckerBoundModuleView& CheckerBoundModuleView::operator=(CheckerBoundModuleView&&) noexcept =
    default;

zc::Maybe<CheckerBoundModuleView> CheckerBoundModuleView::from(BoundModuleLease&& lease) {
  const auto& boundModule = lease.capability();
  if (lease.revision().value() < boundModule.revision().value() ||
      !boundModule.context().isValid() ||
      !boundModule.definitions().module().belongsTo(boundModule.context()) ||
      boundModule.definitions().semanticContext() != boundModule.context() ||
      boundModule.definitions().revision() != boundModule.revision() ||
      boundModule.bindings().semanticContext() != boundModule.context() ||
      boundModule.bindings().revision() != boundModule.revision() ||
      boundModule.bindings().fingerprint().digest() != boundModule.fingerprint().digest()) {
    return zc::none;
  }
  auto parsed = binder::CanonicalParsedModule::fromQueryResult(
      boundModule.parsedSourceLease().capability().clone());
  if (parsed == zc::none || ZC_ASSERT_NONNULL(parsed).source() != boundModule.source() ||
      ZC_ASSERT_NONNULL(parsed).contentDigest() !=
          boundModule.parsedSourceLease().capability().contentDigest()) {
    return zc::none;
  }
  zc::Maybe<identity::SourceFileId> sourceFile;
  for (const auto& entry : boundModule.graphLease().capability().sources()) {
    if (entry.key() != boundModule.source()) { continue; }
    if (sourceFile != zc::none) { return zc::none; }
    sourceFile = entry.handle();
  }
  if (sourceFile == zc::none || !ZC_ASSERT_NONNULL(sourceFile).belongsTo(boundModule.context())) {
    return zc::none;
  }
  return CheckerBoundModuleView(zc::heap<Impl>(zc::mv(lease), ZC_ASSERT_NONNULL(sourceFile),
                                               zc::mv(ZC_ASSERT_NONNULL(parsed))));
}

CheckerBoundModuleView CheckerBoundModuleView::retain() const {
  return CheckerBoundModuleView(
      zc::heap<Impl>(impl->lease.retain(), impl->sourceFile, impl->parsedModule.clone()));
}

identity::SemanticContextBrand CheckerBoundModuleView::semanticContext() const noexcept {
  return impl->lease.capability().context();
}

identity::CompilationUnitId CheckerBoundModuleView::compilationUnit() const noexcept {
  return impl->lease.capability().compilationUnit();
}

identity::CrateId CheckerBoundModuleView::crate() const noexcept {
  return impl->lease.capability().crate();
}

identity::ModuleId CheckerBoundModuleView::module() const noexcept {
  return impl->lease.capability().definitions().module();
}

identity::SourceFileId CheckerBoundModuleView::sourceFile() const noexcept {
  return impl->sourceFile;
}

const identity::ContextFingerprint& CheckerBoundModuleView::semanticFingerprint() const noexcept {
  return impl->lease.capability().fingerprint();
}

const ast::Tree& CheckerBoundModuleView::tree() const noexcept { return impl->parsedModule.tree(); }

const binder::CanonicalParsedModule& CheckerBoundModuleView::parsedModule() const noexcept {
  return impl->parsedModule;
}

const binder::ImmutableDefinitionInventory& CheckerBoundModuleView::definitions() const noexcept {
  return impl->lease.capability().definitions();
}

zc::ArrayPtr<const binder::MaterializedDependencyExportSurface>
CheckerBoundModuleView::dependencySurfaces() const noexcept {
  return impl->lease.capability().skeletonLease().capability().dependencySurfaces();
}

zc::Maybe<const binder::MaterializedDependencyExportSurface&>
CheckerBoundModuleView::preludeSurface() const noexcept {
  return impl->lease.capability().skeletonLease().capability().preludeSurface();
}

zc::ArrayPtr<const binder::ImportBindingFact> CheckerBoundModuleView::resolvedImports()
    const noexcept {
  return impl->lease.capability().bindings().imports();
}

zc::ArrayPtr<const binder::ModuleAliasBindingFact> CheckerBoundModuleView::resolvedModuleAliases()
    const noexcept {
  return impl->lease.capability().bindings().moduleAliases();
}

const binder::ImmutableBindingMetadata& CheckerBoundModuleView::bindings() const noexcept {
  return impl->lease.capability().bindings();
}

const binder::VerifiedExportSurface& CheckerBoundModuleView::bindingSurface() const noexcept {
  return impl->lease.capability().bindingSurface();
}

const CheckerBoundModuleView::BoundModuleLease& CheckerBoundModuleView::boundModuleLease()
    const noexcept {
  return impl->lease;
}
}  // namespace zomlang::compiler::driver::module_graph_query
