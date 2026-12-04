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

#include "compiler/identity/crypto/sha256.h"
#include "compiler/identity/key/crate-key.h"
#include "zc/core/common.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::ir {
class TargetRegistrySnapshot;
}

namespace zomlang::compiler::driver::package {

enum class PackagePanicStrategy : uint8_t { Abort = 0x01, Unwind = 0x02 };

/// \brief Validated immutable registered-target profile name.
class RegisteredTargetProfileName final {
public:
  ZC_NODISCARD static zc::Maybe<RegisteredTargetProfileName> from(zc::StringPtr text);

  RegisteredTargetProfileName(RegisteredTargetProfileName&&) noexcept = default;
  RegisteredTargetProfileName& operator=(RegisteredTargetProfileName&&) noexcept = default;
  ZC_DISALLOW_COPY(RegisteredTargetProfileName);

  ZC_NODISCARD RegisteredTargetProfileName clone() const;
  ZC_NODISCARD zc::StringPtr text() const noexcept;
  void encode(identity::CanonicalEncoder& encoder) const;

private:
  explicit RegisteredTargetProfileName(zc::String&& value) noexcept;
  zc::String value;
};

/// \brief Package-layer token issued only by the immutable target registry.
class RegisteredTargetSelection final {
public:
  RegisteredTargetSelection(RegisteredTargetSelection&&) noexcept = default;
  RegisteredTargetSelection& operator=(RegisteredTargetSelection&&) noexcept = default;
  ZC_DISALLOW_COPY(RegisteredTargetSelection);

  ZC_NODISCARD RegisteredTargetSelection clone() const;
  ZC_NODISCARD const identity::Sha256Digest& registryRevision() const noexcept;
  ZC_NODISCARD zc::StringPtr profile() const noexcept;
  ZC_NODISCARD const identity::CanonicalTargetSpecificationKey& semanticProjection() const noexcept;
  ZC_NODISCARD PackagePanicStrategy panicStrategy() const noexcept;
  void encode(identity::CanonicalEncoder& encoder) const;

private:
  RegisteredTargetSelection(const identity::Sha256Digest& revision,
                            RegisteredTargetProfileName&& profile,
                            identity::CanonicalTargetSpecificationKey&& projection,
                            PackagePanicStrategy panic) noexcept;

  identity::Sha256Digest revisionValue;
  RegisteredTargetProfileName profileValue;
  identity::CanonicalTargetSpecificationKey projectionValue;
  PackagePanicStrategy panicValue;

  friend class RegisteredTargetService;
};

/// \brief One immutable target profile admitted during compiler construction.
class RegisteredTargetProfile final {
public:
  ZC_NODISCARD static RegisteredTargetProfile from(
      RegisteredTargetProfileName&& name,
      identity::CanonicalTargetSpecificationKey&& semanticProjection);

  RegisteredTargetProfile(RegisteredTargetProfile&&) noexcept = default;
  RegisteredTargetProfile& operator=(RegisteredTargetProfile&&) noexcept = default;
  ZC_DISALLOW_COPY(RegisteredTargetProfile);

  ZC_NODISCARD zc::StringPtr name() const noexcept;
  ZC_NODISCARD const identity::CanonicalTargetSpecificationKey& semanticProjection() const noexcept;

private:
  RegisteredTargetProfile(RegisteredTargetProfileName&& name,
                          identity::CanonicalTargetSpecificationKey&& projection) noexcept;
  RegisteredTargetProfileName nameValue;
  identity::CanonicalTargetSpecificationKey projectionValue;
  friend class RegisteredTargetService;
};

/// \brief Immutable profile lookup service with one compiler-owned host profile.
class RegisteredTargetService final {
public:
  RegisteredTargetService(RegisteredTargetService&&) noexcept = default;
  RegisteredTargetService& operator=(RegisteredTargetService&&) noexcept = default;
  ZC_DISALLOW_COPY(RegisteredTargetService);

  ZC_NODISCARD zc::Maybe<RegisteredTargetSelection> select(
      zc::Maybe<zc::StringPtr> requestedProfile, PackagePanicStrategy panic) const;
  ZC_NODISCARD const identity::Sha256Digest& revision() const noexcept;
  ZC_NODISCARD zc::StringPtr hostProfile() const noexcept;

private:
  ZC_NODISCARD static zc::Maybe<RegisteredTargetService> fromVerifiedRegistry(
      const identity::Sha256Digest& revision, RegisteredTargetProfileName&& hostProfile,
      zc::Vector<RegisteredTargetProfile>&& profiles);
  RegisteredTargetService(RegisteredTargetProfileName&& hostProfile,
                          zc::Vector<RegisteredTargetProfile>&& profiles,
                          const identity::Sha256Digest& revision) noexcept;
  RegisteredTargetProfileName hostProfileValue;
  zc::Vector<RegisteredTargetProfile> profileValues;
  identity::Sha256Digest revisionValue;
  friend class ::zomlang::compiler::ir::TargetRegistrySnapshot;
};

}  // namespace zomlang::compiler::driver::package
