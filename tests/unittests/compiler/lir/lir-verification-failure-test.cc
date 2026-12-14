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

// RFC 0053/0056: structural verification findings project to the internal
// incident rail at IrFailurePhase::LirVerification. A finding lowered from a
// monomorphized instance is admitted through IrFailureFactory as an
// instance-owned fact with an optional LIR site, and it projects with the LIR
// producer; a finding without an expandable instance stays at the phase
// boundary.

#include "compiler/lir/verify/lir-verification-failure.h"

#include "compiler/ir/diagnostics/ir-diagnostic-projector.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ir/instance-identity.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

constexpr char kGenericProgram[] = R"zom(
fn identity<T>(value: T) -> T { return value; }
fn entry() -> i32 { return identity(42); }
)zom";

/// \brief One published instance identity paired with its canonical frame.
struct PublishedInstance final {
  ir::InstanceId identity;
  zc::Array<uint8_t> frame;
};

PublishedInstance publishedInstance(const mir::MirPipelineFixture& fixture) {
  for (const auto& set : fixture.sessionRef().getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      return PublishedInstance{instance.identity, zc::heapArray(instance.identityFrame.asPtr())};
    }
  }
  ZC_FAIL_REQUIRE("generic fixture published no monomorphized instance");
}

uint32_t producerTag(const basic::CompilerIncidentDescriptor& incident) noexcept {
  return incident.producer().tag();
}

}  // namespace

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

ZC_TEST("LIR instance finding admits an instance-owned LirVerification fact with a LIR site") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  const LirVerificationFinding finding{LirVerificationFaultKind::CarrierMismatch,
                                       2,
                                       1,
                                       3,
                                       published.identity,
                                       published.frame.asPtr()};
  auto fact = admitLirVerificationFinding(finding);
  ZC_REQUIRE(fact != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(fact).phase() == ir::IrFailurePhase::LirVerification);
  ZC_EXPECT(ZC_ASSERT_NONNULL(fact).kind() == ir::IrFailureKind::InvalidFact);
  ZC_EXPECT(ZC_ASSERT_NONNULL(fact).branch() == ir::IrRejectedBranch::IrInvariantRejected);
  ZC_EXPECT(ZC_ASSERT_NONNULL(fact).owner().kind() == ir::IrFailureOwnerKind::Instance);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(ZC_ASSERT_NONNULL(fact).owner().instanceId()) == published.identity);
  ZC_REQUIRE(ZC_ASSERT_NONNULL(fact).site() != zc::none);
  const auto& site = ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(fact).site());
  ZC_EXPECT(site.kind() == ir::IrFailureSiteKind::Lir);
  ZC_EXPECT(site.lirValue().instance == published.identity);
  ZC_EXPECT(site.lirValue().block.ordinal() == 1);
  ZC_REQUIRE(site.lirValue().instruction != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(site.lirValue().instruction) == 3);
  const ir::IrFailureDescriptorShape shape{
      ZC_ASSERT_NONNULL(fact).branch(), ZC_ASSERT_NONNULL(fact).phase(),
      ZC_ASSERT_NONNULL(fact).kind(),   ZC_ASSERT_NONNULL(fact).owner().kind(),
      ir::IrFailureSiteKind::Lir,       ZC_ASSERT_NONNULL(fact).detail().kind()};
  ZC_EXPECT(ir::isLegalIrFailureShape(shape));
  const auto incident = ir::IrDiagnosticProjector::projectFailureFact(ZC_ASSERT_NONNULL(fact));
  ZC_EXPECT(incident.domain() == basic::CompilerIncidentDomain::Ir);
  ZC_EXPECT(incident.phase().tag() == static_cast<uint32_t>(ir::IrFailurePhase::LirVerification));
  ZC_EXPECT(incident.kind().tag() == static_cast<uint32_t>(ir::IrFailureKind::InvalidFact));
  ZC_EXPECT(producerTag(incident) == static_cast<uint32_t>(ir::IrIncidentProducer::Lir));
}

ZC_TEST("LIR function-level instance finding keeps the phase-boundary producer") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  const LirVerificationFinding finding{LirVerificationFaultKind::DuplicateInstanceId,
                                       2,
                                       0,
                                       0,
                                       published.identity,
                                       published.frame.asPtr()};
  auto fact = admitLirVerificationFinding(finding);
  ZC_REQUIRE(fact != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(fact).owner().kind() == ir::IrFailureOwnerKind::Instance);
  ZC_EXPECT(ZC_ASSERT_NONNULL(fact).site() == zc::none);
  const auto incident = ir::IrDiagnosticProjector::projectFailureFact(ZC_ASSERT_NONNULL(fact));
  ZC_EXPECT(producerTag(incident) == static_cast<uint32_t>(ir::IrIncidentProducer::PhaseBoundary));
}

ZC_TEST("LIR verification incident producers distinguish instance and session findings") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  const LirVerificationFinding instanceFinding{LirVerificationFaultKind::CarrierMismatch,
                                               2,
                                               1,
                                               0,
                                               published.identity,
                                               published.frame.asPtr()};
  const LirVerificationFinding sessionFinding{LirVerificationFaultKind::CarrierMismatch, 2, 0, 0};
  const auto instanceIncident = projectLirVerificationIncident(instanceFinding);
  const auto sessionIncident = projectLirVerificationIncident(sessionFinding);
  ZC_REQUIRE(instanceIncident != zc::none && sessionIncident != zc::none);
  ZC_EXPECT(producerTag(ZC_REQUIRE_NONNULL(instanceIncident).incidents.descriptors()[0]) ==
            static_cast<uint32_t>(ir::IrIncidentProducer::Lir));
  ZC_EXPECT(producerTag(ZC_REQUIRE_NONNULL(sessionIncident).incidents.descriptors()[0]) ==
            static_cast<uint32_t>(ir::IrIncidentProducer::PhaseBoundary));
}

ZC_TEST("LIR instance findings without an expandable frame fall back to the phase boundary") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  const LirVerificationFinding missingFrame{
      LirVerificationFaultKind::CarrierMismatch, 2, 1, 0, published.identity, {}};
  uint8_t malformed[] = {ir::kInstanceIdentityDomainTag, 0x01};
  const LirVerificationFinding malformedFrame{LirVerificationFaultKind::CarrierMismatch,
                                              2,
                                              1,
                                              0,
                                              published.identity,
                                              zc::arrayPtr(malformed, 2)};
  ZC_EXPECT(admitLirVerificationFinding(missingFrame) == zc::none);
  ZC_EXPECT(admitLirVerificationFinding(malformedFrame) == zc::none);
  const auto missingIncident = projectLirVerificationIncident(missingFrame);
  const auto malformedIncident = projectLirVerificationIncident(malformedFrame);
  ZC_REQUIRE(missingIncident != zc::none && malformedIncident != zc::none);
  ZC_EXPECT(producerTag(ZC_REQUIRE_NONNULL(missingIncident).incidents.descriptors()[0]) ==
            static_cast<uint32_t>(ir::IrIncidentProducer::PhaseBoundary));
  ZC_EXPECT(producerTag(ZC_REQUIRE_NONNULL(malformedIncident).incidents.descriptors()[0]) ==
            static_cast<uint32_t>(ir::IrIncidentProducer::PhaseBoundary));
}

}  // namespace zomlang::compiler::lir
