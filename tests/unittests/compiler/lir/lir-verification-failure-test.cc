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

// RFC 0053: structural verification findings project to the internal incident
// rail at IrFailurePhase::LirVerification.

#include "compiler/lir/verify/lir-verification-failure.h"

#include "compiler/ir/diagnostics/ir-diagnostic-projector.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

ZC_TEST("LIR structural finding projects to a LirVerification incident") {
  LirVerificationFinding finding{LirVerificationFaultKind::DanglingBlockTarget, 1, 2, 0};
  auto rejected = projectLirVerificationIncident(finding);
  const auto& findings = ZC_REQUIRE_NONNULL(rejected).incidents;
  ZC_REQUIRE(findings.size() == 1);
  const auto& incident = findings.descriptors()[0];
  ZC_EXPECT(incident.domain() == basic::CompilerIncidentDomain::Ir);
  ZC_EXPECT(incident.phase().tag() == static_cast<uint32_t>(ir::IrFailurePhase::LirVerification));
  ZC_EXPECT(incident.kind().tag() == static_cast<uint32_t>(ir::IrFailureKind::InvalidFact));
  ZC_EXPECT(incident.producer().tag() ==
            static_cast<uint32_t>(ir::IrIncidentProducer::PhaseBoundary));
  ZC_EXPECT(incident.occurrences() == 1);
}

ZC_TEST("LIR verification incidents group findings across fault tags and locations") {
  const LirVerificationFinding findings[] = {
      {LirVerificationFaultKind::DanglingBlockTarget, 1, 2, 0},
      {LirVerificationFaultKind::DanglingBlockTarget, 1, 7, 0},
      {LirVerificationFaultKind::CarrierMismatch, 5, 1, 17},
  };
  basic::BoundedIncidentSet merged;
  for (const auto& finding : findings) {
    const auto rejected = projectLirVerificationIncident(finding);
    ZC_REQUIRE(merged.merge(ZC_REQUIRE_NONNULL(rejected).incidents));
  }
  ZC_REQUIRE(merged.size() == 1);
  ZC_EXPECT(merged.descriptors()[0].occurrences() == 3);
}

}  // namespace
}  // namespace zomlang::compiler::lir
