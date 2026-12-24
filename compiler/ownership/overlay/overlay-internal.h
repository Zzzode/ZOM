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

#include "compiler/checker/body/marker-proof.h"
#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "zc/core/map.h"

namespace zomlang::compiler::ownership::overlay_detail {

struct CheckedUnsafeSite final {
  checker::checked::UnsafeOperation operation;
  zc::Maybe<ir::CompactSpan> enclosing;
};

using CheckedUnsafeSites = zc::HashMap<uint64_t, CheckedUnsafeSite>;

// Compact spans share one source file within this module.
inline uint64_t unsafeSourceKey(ir::CompactSpan span) {
  return (static_cast<uint64_t>(span.byteStart) << 32) | span.byteEnd;
}

zc::Maybe<CheckedUnsafeSites> checkedUnsafeSites(const EventOverlayInput& input);
bool verifyUnsafeSites(const FunctionEventOverlay& overlay, const mir::MirFunction& function,
                       const CheckedUnsafeSites& sites);

bool sameMirPlace(const mir::MirPlace& left, const mir::MirPlace& right);
bool isTypeChangingMove(const mir::MirAssignmentStatement& assignment);
zc::Maybe<VerifiedCastResourcePlanFact> buildCastResourcePlan(
    const mir::MirFunction& function, const mir::MirBasicBlock& block, uint32_t statementOrdinal,
    const mir::MirAssignmentStatement& assignment);

bool lessEventKey(const MirEventKey& left, const MirEventKey& right) noexcept;
void sortSlots(zc::Vector<MirEventSlot>& slots);
void sortDeferredActivations(zc::Vector<DeferredActivationFact>& activations);
bool sortMarkerUses(zc::Vector<MarkerUse>& uses,
                    const checker::CheckerIdentityAuthority& identities,
                    const type::SemanticTypeStore& semanticTypes);
bool sortLogicalDropPlans(zc::Vector<LogicalDropPlan>& plans,
                          const checker::CheckerIdentityAuthority& identities);
bool sortErasureSites(zc::Vector<ErasureSiteFact>& sites,
                      const checker::CheckerIdentityAuthority& identities);
bool sortFunctions(zc::Vector<FunctionEventOverlay>& functions,
                   const checker::CheckerIdentityAuthority& identities);
bool sortCastResourcePlans(zc::Vector<VerifiedCastResourcePlanFact>& plans,
                           const checker::CheckerIdentityAuthority& identities);

bool appendMarkerUse(zc::Vector<MarkerUse>& uses, checker::marker::MarkerProofEngine& proofs,
                     const EventOverlayInput& input, const MirEventKey& event,
                     identity::DefId marker, identity::SemanticTypeId subject);
bool appendLogicalDropPlan(zc::Vector<LogicalDropPlan>& plans, zc::Vector<MarkerUse>& markerUses,
                           checker::marker::MarkerProofEngine& proofs,
                           const EventOverlayInput& input, const MirEventKey& initialization,
                           const mir::MirPlace& root, identity::DefId copy, identity::DefId linear,
                           zc::Maybe<identity::SemanticTypeId> erasedConcreteType = zc::none);

zc::Maybe<zc::Vector<FunctionEventOverlay>> projectCandidateFunctions(
    const EventOverlayInput& input, const checker::CheckerIdentityAuthority& identities,
    checker::marker::MarkerProofEngine& proofs);
bool hasRawToReferenceCast(const VerifiedCastResourcePlanFact& plan,
                           const type::SemanticTypeStore& semanticTypes);

}  // namespace zomlang::compiler::ownership::overlay_detail
