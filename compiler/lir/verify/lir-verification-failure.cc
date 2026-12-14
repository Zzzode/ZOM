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
#include "compiler/ir/instance-identity.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::lir {
namespace {

identity::IdentityInvariant invalidIdentity() {
  zc::Maybe<zc::Array<uint8_t>> noKey;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto invariant = identity::IdentityInvariant::from(
      identity::IdentityInvariantKind::InvalidHandle, identity::IdentityAllocationPhase::Encoding,
      zc::mv(noKey), zc::mv(noRange), identity::IdentityApiSite::HandleLookup, 0);
  return zc::mv(ZC_ASSERT_NONNULL(invariant));
}

/// \brief Expands only the finding's own instance from its canonical frame.
///
/// Structural findings carry no identity registry. Their single instance and
/// its encoded frame are the complete expansion input, so any other expansion
/// request is rejected rather than guessed.
class FindingInstanceResolver final : public ir::IrFailureIdentityResolver {
public:
  explicit FindingInstanceResolver(const LirVerificationFinding& finding) noexcept
      : finding(finding) {}

  ir::ExpandedIrIdentityResult expand(identity::ModuleId) const override {
    return ir::RejectedIrIdentityValue{invalidIdentity()};
  }
  ir::ExpandedIrIdentityResult expand(identity::DefId) const override {
    return ir::RejectedIrIdentityValue{invalidIdentity()};
  }
  ir::ExpandedIrIdentityResult expand(ir::InstanceId instance) const override {
    if (finding.instance == zc::none || ZC_ASSERT_NONNULL(finding.instance) != instance ||
        ir::decodeInstanceIdentity(finding.instanceFrame) == zc::none) {
      return ir::RejectedIrIdentityValue{invalidIdentity()};
    }
    auto expanded = ir::ExpandedIrIdentity::from(zc::heapArray(finding.instanceFrame));
    ZC_IF_SOME(bytes, expanded) { return ir::ExpandedIrIdentityValue{zc::mv(bytes)}; }
    return ir::RejectedIrIdentityValue{invalidIdentity()};
  }

private:
  const LirVerificationFinding& finding;
};

}  // namespace

zc::Maybe<ir::IrFailureFact> admitLirVerificationFinding(const LirVerificationFinding& finding) {
  if (finding.instance == zc::none) { return zc::none; }
  const auto instance = ZC_ASSERT_NONNULL(finding.instance);
  if (!instance.isValid() || finding.instanceFrame.size() == 0) { return zc::none; }
  zc::Maybe<ir::IrFailureSite> site;
  if (finding.blockOrdinal != 0) {
    auto block = LirBlockId::fromOrdinal(finding.blockOrdinal);
    if (block == zc::none) { return zc::none; }
    zc::Maybe<uint32_t> instruction;
    if (finding.statementIndex != 0) { instruction = finding.statementIndex; }
    site = ir::IrFailureSite::lir(instance, ZC_ASSERT_NONNULL(block), zc::mv(instruction));
  }
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::LirVerification,
                                                     ir::IrFailureOwner::instance(instance));
  if (fallback == zc::none) { return zc::none; }
  zc::Maybe<identity::SourceSpan> noSpan;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, ir::IrFailurePhase::LirVerification,
      ir::IrFailureKind::InvalidFact, ir::IrFailureOwner::instance(instance), zc::mv(site),
      ir::IrFailureDetail::none(), zc::mv(noSpan), zc::Vector<uint32_t>(), finding.statementIndex);
  FindingInstanceResolver identities(finding);
  auto admitted =
      ir::IrFailureFactory::admit(zc::mv(descriptor), ZC_ASSERT_NONNULL(fallback), identities);
  if (!admitted.is<ir::AcceptedIrFailureDescriptor>()) { return zc::none; }
  return zc::mv(admitted.get<ir::AcceptedIrFailureDescriptor>().fact);
}

zc::Maybe<RejectedLirVerification> projectLirVerificationIncident(
    const LirVerificationFinding& finding) noexcept {
  basic::BoundedIncidentSet incidents;
  ZC_IF_SOME(fact, admitLirVerificationFinding(finding)) {
    ZC_REQUIRE(incidents.add(ir::IrDiagnosticProjector::projectFailureFact(fact)),
               "LIR verification incident must fit the registered inventory");
    return RejectedLirVerification{zc::mv(incidents)};
  }
  // The structural compiler-defect rail owns findings without an expandable
  // instance identity.
  ZC_REQUIRE(incidents.add(ir::IrDiagnosticProjector::projectLirVerificationFailure()),
             "LIR verification incident must fit the registered inventory");
  return RejectedLirVerification{zc::mv(incidents)};
}

}  // namespace zomlang::compiler::lir
