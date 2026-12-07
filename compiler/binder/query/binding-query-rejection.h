// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/stable/stable-binding-diagnostic-fact.h"
#include "compiler/binder/stable/stable-binding-facts.h"
#include "compiler/query/query-types.h"

namespace zomlang::compiler::binder {

template <typename Target, typename Source>
Target forwardBindingSourceRejection(const query::CapabilityDemandResult<Source>& source) {
  zc::Vector<diagnostics::DiagnosticFact> diagnostics(source.diagnostics().values().size());
  for (const auto& diagnostic : source.diagnostics().values()) {
    diagnostics.add(diagnostic.clone());
  }
  return Target::template sourceRejected<diagnostics::DiagnosticFact>(
      query::CanonicalNonEmptySequence<diagnostics::DiagnosticFact>::fromValues(
          zc::mv(diagnostics)));
}

template <typename Target, typename Source>
Target forwardBindingKeyRejection(const query::CapabilityDemandResult<Source>& source) {
  return Target::template keyRejected<BinderKeyFailure>(source.keyFailure().clone());
}

}  // namespace zomlang::compiler::binder
