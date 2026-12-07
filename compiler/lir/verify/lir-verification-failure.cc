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

#include "compiler/lir/verify/lir-verification-failure.h"

#include "compiler/ir/diagnostics/ir-diagnostic-projector.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::lir {

zc::Maybe<RejectedLirVerification> projectLirVerificationIncident(
    const LirVerificationFinding&) noexcept {
  // The incident groups structural failures by phase, kind, and producer.
  basic::BoundedIncidentSet incidents;
  ZC_REQUIRE(incidents.add(ir::IrDiagnosticProjector::projectLirVerificationFailure()),
             "LIR verification incident must fit the registered inventory");
  return RejectedLirVerification{zc::mv(incidents)};
}

}  // namespace zomlang::compiler::lir
