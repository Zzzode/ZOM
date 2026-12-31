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

#include "compiler/lir/mir-to-lir.h"

#include "compiler/artifact/target/host-execution-profile.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::lir {

zc::Maybe<zc::String> moduleInitializerSymbol(const identity::ModuleKey& moduleKey) {
  const auto encodedKey = moduleKey.encode();
  if (encodedKey.size() == 0) return zc::none;
  zc::Vector<uint8_t> preimage;
  preimage.addAll("zom.module.init"_zc.asBytes());
  preimage.add(0x00);
  preimage.addAll(encodedKey.asPtr());
  auto digest = identity::sha256(preimage.asPtr());
  if (digest == zc::none) return zc::none;
  auto hex = zc::encodeHex(ZC_ASSERT_NONNULL(digest).bytes());
  if (hex.size() != 64) return zc::none;
  return zc::str("zom.module.init."_zc, hex.asPtr());
}

LoweringResult MirToLirLowering::lowerModule(
    zc::ArrayPtr<const mir::MirFunction> functions, const type::SemanticTypeStore& types,
    zc::Maybe<const target::CanonicalTargetSpec&> target,
    zc::ArrayPtr<const InstanceBody> instances, LoweringMetadata metadata,
    zc::ArrayPtr<const mir::MirGlobalDeclaration> globals) {
  uint32_t pointerBytes = 8;
  ZC_IF_SOME(specification, target) {
    if (metadata.authority.targetLayoutIdentity.size() == 0) {
      metadata.authority.targetLayoutIdentity = specification.targetSpecId().bytes();
    }
    const auto profile = artifact::artifactExecutionProfileFromTargetSpec(specification);
    if (profile == zc::none) {
      return UnsupportedFeature{zc::str("no native ABI for target ", specification.triple())};
    }
    pointerBytes = ZC_ASSERT_NONNULL(profile).pointerWidthBits() / 8;
  }
  return detail::ModuleLowerer(types, metadata, pointerBytes).lower(functions, instances, globals);
}

}  // namespace zomlang::compiler::lir
