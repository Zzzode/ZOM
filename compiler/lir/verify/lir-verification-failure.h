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
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "zc/core/common.h"

namespace zomlang::compiler::lir {

/// \brief One closed result of attempting to publish an LIR verification
/// rejection to the internal incident rail.
struct RejectedLirVerification final {
  basic::BoundedIncidentSet incidents;
};

/// \brief Admits one structural-verifier finding as a canonical IR failure fact.
///
/// A function-, block-, or statement-level finding that names a monomorphized
/// instance and carries its canonical identity frame becomes an instance-owned
/// `IrFailurePhase::LirVerification` / `IrFailureKind::InvalidFact` fact. A
/// block- or statement-level finding additionally carries an `IrFailureSite::lir`
/// site; a function-level finding carries no site. The fact is admitted through
/// `IrFailureFactory`, so shape legality, owner/site agreement, and canonical
/// identity expansion are all validated.
///
/// \param finding The structural finding to admit.
/// \return The admitted fact, or none when the finding has no instance, the
///         instance is invalid, or the encoded identity frame is missing or
///         malformed.
ZC_NODISCARD zc::Maybe<ir::IrFailureFact> admitLirVerificationFinding(
    const LirVerificationFinding& finding);

/// \brief Maps a structural-verifier finding to the internal compiler-incident
/// rail.
///
/// A finding without an instance is a session-owned compiler self-consistency
/// failure: each finding contributes one occurrence of
/// `IrFailureKind::InvalidFact` at the `IrFailurePhase::LirVerification` phase
/// boundary (`IrIncidentProducer::PhaseBoundary`).
///
/// A finding with an instance is admitted through `admitLirVerificationFinding`.
/// Its incident carries `IrIncidentProducer::Lir` when the finding has an LIR
/// site, and `IrIncidentProducer::PhaseBoundary` when it is function-level. A
/// finding whose instance cannot be expanded falls back to the session-owned
/// phase-boundary incident.
///
/// \param finding The structural finding to project.
/// \return The incident set, or none when the incident cannot be admitted.
ZC_NODISCARD zc::Maybe<RejectedLirVerification> projectLirVerificationIncident(
    const LirVerificationFinding& finding) noexcept;

}  // namespace zomlang::compiler::lir
