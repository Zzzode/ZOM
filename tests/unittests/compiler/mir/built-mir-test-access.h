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

#include "compiler/mir/built-mir.h"

namespace zomlang::compiler::mir {

struct BuiltMirTestAccess {
  static zc::Vector<MirFunction>& functions(BuiltMirCandidate& candidate) {
    return candidate.builtFunctions;
  }

  static zc::Vector<MirGlobalDeclaration>& globals(BuiltMirCandidate& candidate) {
    return candidate.builtGlobals;
  }

  static void setRevision(BuiltMirCandidate& candidate, MirRevisionId revision) {
    candidate.revision = revision;
  }
};

}  // namespace zomlang::compiler::mir
