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

#pragma once

#include "compiler/ir/ir-identity.h"
#include "compiler/lir/lir-module.h"

namespace zomlang::compiler::checker {
class CheckerIdentityAuthority;
namespace coherence {
class FrozenCoherenceView;
}
namespace cross_module {
class ImportedSignatureView;
}
namespace signature {
class VerifiedSignatureFacts;
}
}  // namespace zomlang::compiler::checker

namespace zomlang::compiler::target {
class CanonicalTargetSpec;
}

namespace zomlang::compiler::mir {
struct MirFunction;
class MirPlace;
}  // namespace zomlang::compiler::mir

namespace zomlang::compiler::type {
class SemanticTypeStore;
}

namespace zomlang::compiler::lir {

/// \brief A concrete callable body published by monomorphization.
struct InstanceBody final {
  ir::InstanceId identity;
  const mir::MirFunction& body;
  zc::ArrayPtr<const uint8_t> identityFrame;
};

/// \brief A verified destructor action at a scope exit or function return.
struct ClosureDropAction final {
  identity::DefId owner;
  mir::MirBlockId block;
  zc::Maybe<uint32_t> beforeStatement;
  const mir::MirPlace& place;
  identity::DefId deinitializer;
  bool conditional;
};

/// \brief Verified declaration and implementation metadata used by ABI layout.
struct LoweringMetadata final {
  zc::ArrayPtr<const checker::signature::VerifiedSignatureFacts> signatures;
  zc::Maybe<const checker::CheckerIdentityAuthority&> identities;
  zc::Maybe<const checker::coherence::FrozenCoherenceView&> coherence;
  zc::ArrayPtr<const checker::cross_module::ImportedSignatureView> imports = {};
  zc::ArrayPtr<const ClosureDropAction> closureDrops = {};
};

struct UnsupportedFeature final {
  zc::String reason;
};

struct InvalidMir final {
  zc::String reason;
};

using LoweringResult = zc::OneOf<Module, UnsupportedFeature, InvalidMir>;

class MirToLirLowering final {
public:
  /// \brief Lowers a module's verified bodies and concrete instances to target LIR.
  ///
  /// Resolves all callable identities and owns all aggregate layouts in the result.
  /// The target-independent fixture ABI uses the compiler's 64-bit carriers.
  ZC_NODISCARD static LoweringResult lowerModule(
      zc::ArrayPtr<const mir::MirFunction> functions, const type::SemanticTypeStore& types,
      zc::Maybe<const target::CanonicalTargetSpec&> target,
      zc::ArrayPtr<const InstanceBody> instances = {}, LoweringMetadata metadata = {});
};

}  // namespace zomlang::compiler::lir
