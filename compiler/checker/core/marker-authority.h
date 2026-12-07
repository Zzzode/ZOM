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
// See the License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include <cstdint>

#include "compiler/checker/facts/signature-facts-fwd.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/identity/semantic/context-fingerprint.h"
#include "compiler/type/core-distribution.h"
#include "zc/core/memory.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::core {

/// \brief One standard marker discovered by name in the checked core modules.
struct CoreStandardMarkerBinding final {
  source::core::CoreSemanticRole role;
  identity::DefId definition;
  identity::DefinitionKey key;
};

/// \brief Final core-specific authority for the four standard concurrency and
/// ownership markers.
///
/// Constructed after core modules have been checked through the normal pipeline:
/// the `Copy`, `Linear`, `Send`, and `Sync` definition identities are discovered
/// by name in the checked core module interfaces, then sealed into this
/// role-keyed authority for the body checker and the ownership overlay.
class VerifiedCoreStandardMarkerAuthority final {
public:
  ~VerifiedCoreStandardMarkerAuthority() noexcept(false);
  VerifiedCoreStandardMarkerAuthority(VerifiedCoreStandardMarkerAuthority&&) noexcept;
  VerifiedCoreStandardMarkerAuthority& operator=(VerifiedCoreStandardMarkerAuthority&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedCoreStandardMarkerAuthority);

  /// \brief Seal one binding for each of the four standard roles.
  ///
  /// \return `zc::none` unless the bindings carry exactly `Copy`, `Linear`,
  ///         `Send`, and `Sync` once each, with valid and pairwise distinct
  ///         definition identities and keys.
  ZC_NODISCARD static zc::Maybe<VerifiedCoreStandardMarkerAuthority> from(
      identity::SemanticContextBrand context, identity::ContextFingerprint&& fingerprint,
      zc::Vector<CoreStandardMarkerBinding>&& bindings);

  ZC_NODISCARD identity::SemanticContextBrand context() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& fingerprint() const noexcept;

  /// \brief The definition identity sealed for one standard role.
  /// \pre `role` is one of the four standard roles.
  ZC_NODISCARD identity::DefId definition(source::core::CoreSemanticRole role) const noexcept;

  /// \brief The definition key sealed for one standard role.
  /// \pre `role` is one of the four standard roles.
  ZC_NODISCARD const identity::DefinitionKey& key(
      source::core::CoreSemanticRole role) const noexcept;

private:
  struct Impl;
  explicit VerifiedCoreStandardMarkerAuthority(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

/// \brief Builds the checker marker policy configuration from the core policy
/// template and the sealed standard-marker authority.
///
/// Each template entry contributes its role policy. The `Sync` policy is not a
/// separate template entry: it is derived from the `Send` policy with the marker
/// identity swapped, so a single rule governs both `&T: Send` and `&T: Sync`.
ZC_NODISCARD zc::Maybe<checker::signature::MarkerPolicyConfiguration>
buildMarkerPolicyConfiguration(const source::core::CoreStandardMarkerPolicyTemplate& policyTemplate,
                               const VerifiedCoreStandardMarkerAuthority& authority);

}  // namespace zomlang::compiler::checker::core
