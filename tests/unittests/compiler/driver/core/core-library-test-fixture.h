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

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/driver/session/compiler-session.h"
#include "zc/core/string.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::driver::core_library_test {

/// \brief Returns the three core source inputs used by session tests.
inline zc::Vector<CoreSourceInput> coreSourceInputs() {
  zc::Vector<CoreSourceInput> inputs(3);
  inputs.add(CoreSourceInput{zc::heapString("core"_zc), zc::heapString("core.zom"_zc),
                             zc::heapArray<zc::byte>(zc::StringPtr("module core;\n").asBytes())});
  inputs.add(CoreSourceInput{
      zc::heapString("core.marker"_zc), zc::heapString("core/marker.zom"_zc),
      zc::heapArray<zc::byte>(
          zc::StringPtr("module marker;\n\nexport interface Copy {}\nexport interface Linear {}\n"
                        "export interface Send {}\nexport interface Sync {}\n")
              .asBytes())});
  inputs.add(CoreSourceInput{
      zc::heapString("core.prelude"_zc), zc::heapString("core/prelude.zom"_zc),
      zc::heapArray<zc::byte>(
          zc::StringPtr("module prelude;\n\nexport core::marker::{Copy, Linear, Send, Sync};\n")
              .asBytes())});
  return inputs;
}

/// \brief Installs the standard core sources into one session.
inline void installCoreSources(CompilerSession& session) {
  auto inputs = coreSourceInputs();
  ZC_REQUIRE(session.installCoreSources(zc::mv(inputs)));
}

/// \brief Seals the four standard marker definitions discovered by name in the
/// session's checked core modules.
///
/// \return `zc::none` when a name is missing or two definitions claim one name.
inline zc::Maybe<checker::core::VerifiedCoreStandardMarkerAuthority> standardMarkerAuthority(
    const checker::CheckerIdentityAuthority& identities, identity::SemanticContextBrand context,
    identity::ContextFingerprint&& fingerprint) {
  struct Slot final {
    source::core::CoreSemanticRole role;
    zc::StringPtr name;
    zc::Maybe<identity::DefId> definition;
    zc::Maybe<identity::DefinitionKey> key;
  };
  Slot slots[4] = {
      {source::core::CoreSemanticRole::Copy, "Copy"_zc, zc::none, zc::none},
      {source::core::CoreSemanticRole::Linear, "Linear"_zc, zc::none, zc::none},
      {source::core::CoreSemanticRole::Send, "Send"_zc, zc::none, zc::none},
      {source::core::CoreSemanticRole::Sync, "Sync"_zc, zc::none, zc::none},
  };
  for (const auto& boundModule : identities.modules()) {
    const auto crate = identities.crate(boundModule.crate());
    if (crate == zc::none ||
        ZC_ASSERT_NONNULL(crate).key().unit().kind() == identity::CompilationUnitKind::UserPackage)
      continue;
    for (const auto& definition : boundModule.definitions().definitions()) {
      for (auto& slot : slots) {
        if (definition.record.name() != slot.name) continue;
        if (slot.definition != zc::none) return zc::none;
        slot.definition = definition.definition;
        slot.key = definition.key.clone();
      }
    }
  }
  zc::Vector<checker::core::CoreStandardMarkerBinding> bindings(4);
  for (auto& slot : slots) {
    if (slot.definition == zc::none || slot.key == zc::none) return zc::none;
    bindings.add(checker::core::CoreStandardMarkerBinding{
        slot.role, ZC_ASSERT_NONNULL(slot.definition), zc::mv(ZC_ASSERT_NONNULL(slot.key))});
  }
  return checker::core::VerifiedCoreStandardMarkerAuthority::from(context, zc::mv(fingerprint),
                                                                  zc::mv(bindings));
}

/// \brief Returns the verified standard marker authority after successful checking.
inline zc::Maybe<const checker::core::VerifiedCoreStandardMarkerAuthority&> standardMarkerAuthority(
    CompilerSession& session) {
  return session.getStandardMarkerAuthority();
}

inline bool isUserPackageModule(const checker::CheckerIdentityAuthority& authority,
                                const checker::CheckerIdentityAuthority::BoundModuleView& module) {
  auto crate = authority.crate(module.crate());
  return crate != zc::none &&
         ZC_ASSERT_NONNULL(crate).key().unit().kind() == identity::CompilationUnitKind::UserPackage;
}

inline size_t userBoundModuleCount(const checker::CheckerIdentityAuthority& authority) {
  size_t count = 0;
  for (const auto& module : authority.modules()) {
    if (isUserPackageModule(authority, module)) { ++count; }
  }
  return count;
}

inline const checker::CheckerIdentityAuthority::BoundModuleView& soleUserBoundModule(
    const checker::CheckerIdentityAuthority& authority) {
  zc::Maybe<size_t> selected;
  const auto modules = authority.modules();
  for (size_t index = 0; index < modules.size(); ++index) {
    if (!isUserPackageModule(authority, modules[index])) { continue; }
    ZC_REQUIRE(selected == zc::none);
    selected = index;
  }
  return modules[ZC_REQUIRE_NONNULL(selected)];
}

}  // namespace zomlang::compiler::driver::core_library_test
