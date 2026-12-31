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

#include "compiler/identity/key/source-key.h"
#include "compiler/identity/semantic/type-id.h"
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
struct MirGlobalDeclaration;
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

/// \brief Execution order of a native drop relative to its MIR operation.
enum class NativeDropKind : uint8_t { Logical, Overwrite };

/// \brief The declared destructor of a maximal owned component.
struct NativeDeclaredDrop final {
  identity::DefId deinitializer;
};

/// \brief Structural cleanup of one concrete owned type.
struct NativeBuiltinDrop final {
  identity::SemanticTypeId ownerType;
};

/// \brief Dynamic cleanup of one owned existential through its vtable drop slot.
struct NativeDynamicDrop final {
  identity::SemanticTypeId existentialType;
};

using NativeDropTarget = zc::OneOf<NativeDeclaredDrop, NativeBuiltinDrop, NativeDynamicDrop>;

/// \brief A verified destructor action at a lifetime boundary or destination write.
struct NativeDropAction final {
  NativeDropKind kind;
  identity::DefId owner;
  mir::MirBlockId block;
  zc::Maybe<uint32_t> beforeStatement;
  const mir::MirPlace& place;
  NativeDropTarget target;
  bool conditional;
};

/// \brief Verified source provenance and text for panic metadata.
///
/// Both views are borrowed and must outlive lowering. `name` is the logical
/// (path-independent) source file name; `text` is the complete verified module
/// source, used to derive the line and column of a panic span exactly as the
/// source manager does. A panic site requires both views and a valid range.
struct PanicSource final {
  zc::StringPtr name = {};
  zc::ArrayPtr<const char> text = {};
};

/// \brief Core marker roles in canonical definition-key order.
enum class CoreMarkerRole : uint8_t {
  Copy = 0x01,
  Linear = 0x02,
  Send = 0x03,
  Sync = 0x04,
};

/// \brief Closed three-state verified decision for one core marker query.
enum class CoreMarkerDecision : uint8_t {
  Positive = 0x01,
  Negative = 0x02,
  Unsatisfied = 0x03,
};

/// \brief One verified core-marker decision returned by the checker authority.
struct CoreMarkerResult final {
  CoreMarkerDecision decision = CoreMarkerDecision::Unsatisfied;
  identity::DefId marker{};
  zc::ArrayPtr<const uint8_t> factDigest = {};
  zc::ArrayPtr<const uint8_t> markerKey = {};
};

/// \brief Demand-driven authenticated marker proof provider used at lowering.
class MarkerDecisionProvider {
public:
  virtual ~MarkerDecisionProvider() noexcept(false) = default;
  ZC_NODISCARD virtual zc::Maybe<CoreMarkerResult> prove(
      CoreMarkerRole role, identity::SemanticTypeId subject) const = 0;
};

/// \brief Authenticated proof-snapshot and target-layout metadata.
struct LoweringAuthority final {
  identity::ModuleId requester{};
  const MarkerDecisionProvider* markers = nullptr;
  zc::ArrayPtr<const uint8_t> signatureFactsRevision = {};
  zc::ArrayPtr<const uint8_t> markerPolicyRevision = {};
  zc::ArrayPtr<const uint8_t> coherenceRevision = {};
  zc::ArrayPtr<const uint8_t> checkedFactsRevision = {};
  zc::ArrayPtr<const uint8_t> targetLayoutIdentity = {};
};

/// \brief One module-initialization target in canonical coordinator order.
struct ModuleInitializationTarget final {
  zc::String symbol;
  bool currentModule = false;
};

/// \brief Computes the domain-separated `zom.module.init.<sha256>` symbol.
ZC_NODISCARD zc::Maybe<zc::String> moduleInitializerSymbol(const identity::ModuleKey& moduleKey);

struct LoweringMetadata final {
  zc::ArrayPtr<const checker::signature::VerifiedSignatureFacts> signatures;
  zc::Maybe<const checker::CheckerIdentityAuthority&> identities;
  zc::Maybe<const checker::coherence::FrozenCoherenceView&> coherence;
  zc::ArrayPtr<const checker::cross_module::ImportedSignatureView> imports = {};
  zc::ArrayPtr<const NativeDropAction> nativeDrops = {};
  PanicSource panicSource = {};
  LoweringAuthority authority = {};
  /// \brief Whether a selected entry may synthesize the process `zom.module_init`.
  ///
  /// The crate root module sets this true; dependency module objects set it
  /// false so only the root object carries the runtime entry symbol.
  bool synthesizeProcessEntry = true;
  /// \brief Canonical module-init symbols in coordinator call order.
  ///
  /// The root coordinator calls each target once in this order before the
  /// process entry. Empty falls back to the current module's own dynamic
  /// initializer when one exists.
  zc::ArrayPtr<const ModuleInitializationTarget> moduleInitializationOrder = {};
  /// \brief Test-only runtime trace instrumentation for module initialization.
  ///
  /// Set only by the env-gated live-trace seam; default false emits an
  /// uninstrumented module with no trace symbols or calls.
  bool emitInitializationTrace = false;
  /// \brief Test-only panic fault injection target for this module.
  bool injectInitializationPanic = false;
  uint32_t initializationPanicSourceOrdinal = 0;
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
      zc::ArrayPtr<const InstanceBody> instances = {}, LoweringMetadata metadata = {},
      zc::ArrayPtr<const mir::MirGlobalDeclaration> globals = {});
};

}  // namespace zomlang::compiler::lir
