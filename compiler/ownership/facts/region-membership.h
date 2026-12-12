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

#include "compiler/ownership/facts/flow.h"
#include "compiler/ownership/facts/loans.h"
#include "compiler/ownership/facts/region-key.h"
#include "zc/core/memory.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::ownership::facts {

/// \brief One region-liveness membership: region R is live at point P.
struct RegionMembership final {
  RegionKey region;
  Point point;
};

/// \brief Immutable region-membership inventory bound to one verified ownership input snapshot.
class VerifiedRegionMemberships final {
public:
  ~VerifiedRegionMemberships() noexcept(false);
  VerifiedRegionMemberships(VerifiedRegionMemberships&&) noexcept;
  VerifiedRegionMemberships& operator=(VerifiedRegionMemberships&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedRegionMemberships);

  ZC_NODISCARD identity::SemanticContextBrand semanticContext() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& contextFingerprint() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD const mir::MirRevisionId& builtRevision() const noexcept;
  ZC_NODISCARD const EventOverlayRevision& overlayRevision() const noexcept;
  ZC_NODISCARD const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const RegionMembership> memberships() const noexcept;

private:
  struct Impl;
  explicit VerifiedRegionMemberships(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;

  friend class RegionMembershipBuilder;
};

/// \brief Derives region liveness over the verified ownership flow graph.
///
/// Input regions cover every reachable point. Loan regions contain their
/// activation and the points that can reach a use of a loan carrier.
class RegionMembershipBuilder final {
public:
  ZC_NODISCARD static ir::IrOperationResult<VerifiedRegionMemberships> build(
      const VerifiedFlow& flow, const VerifiedLoanFacts& loans,
      const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay);
};

}  // namespace zomlang::compiler::ownership::facts
