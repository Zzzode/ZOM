// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include "compiler/lir/mir-to-lir-internal.h"

namespace zomlang::compiler::lir {

/// \brief Test-only access to the private module-global lowering core.
///
/// The global fallback guards are not reachable through verified MIR globals
/// in this milestone, so unit tests drive them directly through this friend.
struct ModuleLowererTestAccess {
  static zc::HashMap<identity::DefId, detail::SourceGlobal>& sourceGlobals(
      detail::ModuleLowerer& lowerer) {
    return lowerer.sourceGlobals;
  }

  static zc::OneOf<Function, UnsupportedFeature, InvalidMir> buildGlobalFallback(
      detail::ModuleLowerer& lowerer, const mir::MirGlobalDeclaration& global) {
    return lowerer.buildGlobalFallback(global);
  }
};

}  // namespace zomlang::compiler::lir
