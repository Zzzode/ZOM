// Copyright (c) 2026 Zode.Zang. All rights reserved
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

#include "compiler/basic/incident/compiler-incident.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "zc/core/common.h"

namespace zomlang::compiler::lir {

/// \brief One closed result of attempting to publish an LIR verification
/// rejection to the internal incident rail.
struct RejectedLirVerification final {
  basic::BoundedIncidentSet incidents;
};

/// \brief Maps a structural-verifier finding to the internal compiler-incident
/// rail.
///
/// Structural findings are compiler self-consistency failures. Each finding
/// contributes one occurrence of `IrFailureKind::InvalidFact` at the
/// `IrFailurePhase::LirVerification` phase boundary. The incident carries the
/// phase, kind, and producer used for aggregation.
zc::Maybe<RejectedLirVerification> projectLirVerificationIncident(
    const LirVerificationFinding& finding) noexcept;

}  // namespace zomlang::compiler::lir
