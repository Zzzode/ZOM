// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mono/instance-set.h"

#include "zc/core/debug.h"

namespace zomlang::compiler::mono {

MonoInstanceSetCandidate::MonoInstanceSetCandidate(const ownership::CheckedMir& source,
                                                   zc::Vector<MonoInstance>&& instances) noexcept
    : source(source), instances(zc::mv(instances)) {}

struct VerifiedMonoInstanceSet::Impl final {
  Impl(identity::SemanticContextBrand semanticContext, identity::ModuleId module,
       const ir::SourceFileTable& sourceFiles, zc::Vector<MonoInstance>&& instances)
      : semanticContext(semanticContext),
        module(module),
        sourceFiles(sourceFiles),
        instances(zc::mv(instances)) {}

  identity::SemanticContextBrand semanticContext;
  identity::ModuleId module;
  ir::SourceFileTable sourceFiles;
  zc::Vector<MonoInstance> instances;
};

VerifiedMonoInstanceSet::VerifiedMonoInstanceSet(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedMonoInstanceSet::~VerifiedMonoInstanceSet() noexcept(false) = default;
VerifiedMonoInstanceSet::VerifiedMonoInstanceSet(VerifiedMonoInstanceSet&&) noexcept = default;
VerifiedMonoInstanceSet& VerifiedMonoInstanceSet::operator=(VerifiedMonoInstanceSet&&) noexcept =
    default;

identity::SemanticContextBrand VerifiedMonoInstanceSet::semanticContext() const noexcept {
  return impl->semanticContext;
}
identity::ModuleId VerifiedMonoInstanceSet::module() const noexcept { return impl->module; }
zc::ArrayPtr<const MonoInstance> VerifiedMonoInstanceSet::instances() const noexcept {
  return impl->instances.asPtr();
}

const ir::SourceFileTable& VerifiedMonoInstanceSet::sourceFiles() const noexcept {
  return impl->sourceFiles;
}

VerifiedMonoInstanceSet publishMonoInstanceSet(identity::SemanticContextBrand semanticContext,
                                               identity::ModuleId module,
                                               const ir::SourceFileTable& sourceFiles,
                                               zc::Vector<MonoInstance>&& instances) {
  auto impl = zc::heap<VerifiedMonoInstanceSet::Impl>(semanticContext, module, sourceFiles,
                                                      zc::mv(instances));
  return VerifiedMonoInstanceSet(zc::mv(impl));
}

}  // namespace zomlang::compiler::mono
