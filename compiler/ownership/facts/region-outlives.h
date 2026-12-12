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

#include "compiler/ownership/facts/region-key.h"
#include "compiler/ownership/facts/region-membership.h"
#include "zc/core/memory.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::ownership::facts {

/// \brief One region outlives relation: `from` outlives `to`.
///
/// The orientation is exact: `from` outlives `to` when every ownership point
/// carrying `to` also carries `from`, i.e. the live-point set of `to` is a
/// subset of the live-point set of `from`.
struct RegionOutlivesFact final {
  RegionKey from;
  RegionKey to;
};

/// \brief Immutable region-outlives inventory bound to one verified ownership input snapshot.
class VerifiedRegionOutlives final {
public:
  ~VerifiedRegionOutlives() noexcept(false);
  VerifiedRegionOutlives(VerifiedRegionOutlives&&) noexcept;
  VerifiedRegionOutlives& operator=(VerifiedRegionOutlives&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedRegionOutlives);

  ZC_NODISCARD identity::SemanticContextBrand semanticContext() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& contextFingerprint() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD const mir::MirRevisionId& builtRevision() const noexcept;
  ZC_NODISCARD const EventOverlayRevision& overlayRevision() const noexcept;
  ZC_NODISCARD const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const RegionOutlivesFact> outlives() const noexcept;

private:
  struct Impl;
  explicit VerifiedRegionOutlives(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;

  friend class RegionOutlivesBuilder;
};

/// \brief Derives the region outlives relation from verified region memberships.
///
/// Within a function, R1 outlives R2 when they are distinct regions and
/// the points carrying R2 are a subset of the points carrying R1.
/// Input regions are live from entry and outlive the function's loans.
/// A Static region that is live at every point outlives every other
/// region in its function.
class RegionOutlivesBuilder final {
public:
  /// \brief Derives the primitive outlives relation from membership rows.
  ///
  /// Pure function over the function-local live-point sets. Exposed so the subset
  /// semantics can be unit-tested for region kinds the production membership
  /// dataflow does not seed yet (for example Static regions).
  /// \param memberships The region-liveness membership inventory.
  /// \return The canonically sorted outlives facts.
  ZC_NODISCARD static zc::Vector<RegionOutlivesFact> derive(
      zc::ArrayPtr<const RegionMembership> memberships);

  ZC_NODISCARD static ir::IrOperationResult<VerifiedRegionOutlives> build(
      const VerifiedRegionMemberships& memberships, const mir::VerifiedBuiltMir& builtMir,
      const VerifiedOwnershipEventOverlay& overlay);
};

}  // namespace zomlang::compiler::ownership::facts
