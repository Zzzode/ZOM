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

#include "compiler/ir/target/registered-target-selection.h"

#include "compiler/identity/canonical/canonical-encoder.h"

namespace zomlang::compiler::driver::package {
namespace {

bool validProfileCharacter(char value) {
  return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '.' ||
         value == '_' || value == '-';
}

bool digestIsZero(const identity::Sha256Digest& digest) {
  for (const auto value : digest.bytes()) {
    if (value != 0) { return false; }
  }
  return true;
}

void sortProfiles(zc::Vector<RegisteredTargetProfile>& profiles) {
  for (size_t index = 1; index < profiles.size(); ++index) {
    auto current = zc::mv(profiles[index]);
    size_t insertion = index;
    while (insertion != 0 && current.name() < profiles[insertion - 1].name()) {
      profiles[insertion] = zc::mv(profiles[insertion - 1]);
      --insertion;
    }
    profiles[insertion] = zc::mv(current);
  }
}

}  // namespace

RegisteredTargetProfileName::RegisteredTargetProfileName(zc::String&& input) noexcept
    : value(zc::mv(input)) {}

zc::Maybe<RegisteredTargetProfileName> RegisteredTargetProfileName::from(zc::StringPtr text) {
  if (text.size() == 0 || text.size() > 255) { return zc::none; }
  for (const auto value : text) {
    if (!validProfileCharacter(value)) { return zc::none; }
  }
  return RegisteredTargetProfileName(zc::str(text));
}

RegisteredTargetProfileName RegisteredTargetProfileName::clone() const {
  return RegisteredTargetProfileName(zc::str(value));
}

zc::StringPtr RegisteredTargetProfileName::text() const noexcept { return value; }

void RegisteredTargetProfileName::encode(identity::CanonicalEncoder& encoder) const {
  encoder.encodeByteString(value.asBytes());
}

RegisteredTargetSelection::RegisteredTargetSelection(
    const identity::Sha256Digest& revision, RegisteredTargetProfileName&& profile,
    identity::CanonicalTargetSpecificationKey&& projection, PackagePanicStrategy panic) noexcept
    : revisionValue(revision),
      profileValue(zc::mv(profile)),
      projectionValue(zc::mv(projection)),
      panicValue(panic) {}

RegisteredTargetSelection RegisteredTargetSelection::clone() const {
  return RegisteredTargetSelection(revisionValue, profileValue.clone(), projectionValue.clone(),
                                   panicValue);
}

const identity::Sha256Digest& RegisteredTargetSelection::registryRevision() const noexcept {
  return revisionValue;
}

zc::StringPtr RegisteredTargetSelection::profile() const noexcept { return profileValue.text(); }

const identity::CanonicalTargetSpecificationKey& RegisteredTargetSelection::semanticProjection()
    const noexcept {
  return projectionValue;
}

PackagePanicStrategy RegisteredTargetSelection::panicStrategy() const noexcept {
  return panicValue;
}

void RegisteredTargetSelection::encode(identity::CanonicalEncoder& encoder) const {
  encoder.encodeDigest(revisionValue);
  profileValue.encode(encoder);
  projectionValue.encode(encoder);
  encoder.encodeUint8(static_cast<uint8_t>(panicValue));
}

RegisteredTargetProfile::RegisteredTargetProfile(
    RegisteredTargetProfileName&& name,
    identity::CanonicalTargetSpecificationKey&& projection) noexcept
    : nameValue(zc::mv(name)), projectionValue(zc::mv(projection)) {}

RegisteredTargetProfile RegisteredTargetProfile::from(
    RegisteredTargetProfileName&& name,
    identity::CanonicalTargetSpecificationKey&& semanticProjection) {
  return RegisteredTargetProfile(zc::mv(name), zc::mv(semanticProjection));
}

zc::StringPtr RegisteredTargetProfile::name() const noexcept { return nameValue.text(); }

const identity::CanonicalTargetSpecificationKey& RegisteredTargetProfile::semanticProjection()
    const noexcept {
  return projectionValue;
}

RegisteredTargetService::RegisteredTargetService(RegisteredTargetProfileName&& hostProfile,
                                                 zc::Vector<RegisteredTargetProfile>&& profiles,
                                                 const identity::Sha256Digest& revision) noexcept
    : hostProfileValue(zc::mv(hostProfile)),
      profileValues(zc::mv(profiles)),
      revisionValue(revision) {}

zc::Maybe<RegisteredTargetService> RegisteredTargetService::fromVerifiedRegistry(
    const identity::Sha256Digest& revision, RegisteredTargetProfileName&& hostProfile,
    zc::Vector<RegisteredTargetProfile>&& profiles) {
  if (digestIsZero(revision) || profiles.size() == 0) { return zc::none; }
  sortProfiles(profiles);
  bool foundHost = false;
  for (size_t index = 0; index < profiles.size(); ++index) {
    if (index != 0 && profiles[index - 1].nameValue.text() == profiles[index].nameValue.text()) {
      return zc::none;
    }
    if (profiles[index].nameValue.text() == hostProfile.text()) { foundHost = true; }
  }
  if (!foundHost) { return zc::none; }
  return RegisteredTargetService(zc::mv(hostProfile), zc::mv(profiles), revision);
}

zc::Maybe<RegisteredTargetSelection> RegisteredTargetService::select(
    zc::Maybe<zc::StringPtr> requestedProfile, PackagePanicStrategy panic) const {
  if (panic != PackagePanicStrategy::Abort && panic != PackagePanicStrategy::Unwind) {
    return zc::none;
  }
  zc::StringPtr requested = hostProfileValue.text();
  ZC_IF_SOME(value, requestedProfile) { requested = value; }
  for (const auto& profile : profileValues) {
    if (profile.nameValue.text() == requested) {
      return RegisteredTargetSelection(revisionValue, profile.nameValue.clone(),
                                       profile.projectionValue.clone(), panic);
    }
  }
  return zc::none;
}

const identity::Sha256Digest& RegisteredTargetService::revision() const noexcept {
  return revisionValue;
}

zc::StringPtr RegisteredTargetService::hostProfile() const noexcept {
  return hostProfileValue.text();
}

}  // namespace zomlang::compiler::driver::package
