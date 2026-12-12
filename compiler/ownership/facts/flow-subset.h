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
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once

#include "compiler/mir/built-mir-fwd.h"

namespace zomlang::compiler::ownership::facts {

/// \brief Checks that a nonempty CFG is closed and every block is reachable from entry.
///
/// Return, Unreachable, Goto, SwitchInt, calls without unwind, TaskSpawn, and TaskJoin
/// are supported. Cycles may have any number of entry edges.
bool isAdmittedFlowSubset(const mir::MirFunction& function);

}  // namespace zomlang::compiler::ownership::facts
