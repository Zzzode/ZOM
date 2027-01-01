// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/constant-evaluation.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts-fwd.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/identity/brand.h"
#include "compiler/identity/key/crate-key.h"
#include "compiler/identity/semantic/context-fingerprint.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/common.h"
#include "zc/core/memory.h"
#include "zc/core/one-of.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::core {

class VerifiedCoreStandardMarkerAuthority;

}  // namespace zomlang::compiler::checker::core

namespace zomlang::compiler::ownership {

class AdmittedBoundModule;

}  // namespace zomlang::compiler::ownership

namespace zomlang::compiler::checker::body {

/// \brief How one checked-fact family enters the generated body requirement inventory.
enum class BodyFactRequirementOrigin : uint8_t {
  Syntax = 0x01,
  Binding = 0x02,
  SemanticAnalysis = 0x03
};

/// \brief One closed coverage row for a checked-facts family.
struct BodyFactFamilyCoverage final {
  checked::CheckedFactGroup group;
  BodyFactRequirementOrigin origin;
};

/// \brief Generated and verified exact requirements for one bound module body.
class VerifiedBodyFactRequirementInventory final {
public:
  ~VerifiedBodyFactRequirementInventory() noexcept(false);
  VerifiedBodyFactRequirementInventory(VerifiedBodyFactRequirementInventory&&) noexcept;
  VerifiedBodyFactRequirementInventory& operator=(VerifiedBodyFactRequirementInventory&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedBodyFactRequirementInventory);

  ZC_NODISCARD identity::SemanticContextBrand semanticContext() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD const identity::Sha256Digest& sourceContentDigest() const noexcept;
  ZC_NODISCARD const binder::ParsedModuleReceipt& parsedModuleReceipt() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const BodyFactFamilyCoverage> familyCoverage() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const checked::NodeFactRequirement> nodeRequirements() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const checked::DefinitionFactRequirement> definitionRequirements()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const checked::CaptureFactRequirement> captureRequirements()
      const noexcept;

private:
  struct Impl;
  explicit VerifiedBodyFactRequirementInventory(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
  friend class BodyFactRequirementInventoryBuilder;
  friend class BodyChecker;
};

using BodyFactRequirementInventoryBuildResult =
    zc::OneOf<VerifiedBodyFactRequirementInventory, checked::CheckedFactsInvariantRejected>;

/// \brief Inputs for body fact requirement inventory construction.
struct BodyFactRequirementInventoryBuildInput final {
  const CheckerBoundModuleView& boundModule;
  const CheckerIdentityAuthority& identities;
  type::SemanticTypeStore& semanticTypes;
  /// \brief Optional published signature facts used to recognize RFC 0066 task
  /// intrinsic calls (spawn/join). Null when the caller cannot supply them; in
  /// that case no Spawn/Join requirement is generated.
  const signature::VerifiedSignatureFacts* signatureFacts = nullptr;
  /// \brief Optional requester-scoped imported signature view. Supplies the
  /// nominal and method signatures of an imported handle type (for example the
  /// core `Task<i64>` move-self `join`) whose definitions are absent from the
  /// module's own signature facts. Null in focused tests that use only local
  /// definitions.
  const cross_module::ImportedSignatureView* importedSignatures = nullptr;
  /// \brief Session-scoped role -> intrinsic DefId registry. Lets a user-module
  /// `spawn` keyword resolve to the core task_spawn intrinsic through compiler
  /// metadata rather than a user-visible name. Null in tests that drive the
  /// inventory without a session.
  const signature::IntrinsicRoleRegistry* intrinsicRoleRegistry = nullptr;
};

/// \brief Walks the verified AST and binder publication to generate exact fact requirements.
class BodyFactRequirementInventoryBuilder final {
public:
  ZC_NODISCARD static BodyFactRequirementInventoryBuildResult build(
      const BodyFactRequirementInventoryBuildInput& input);
};

/// \brief Complete capability input for production body checking.
struct BodyCheckingInput final {
  CheckerBoundModuleView boundModule;
  const CheckerIdentityAuthority& identities;
  const signature::VerifiedMarkerPolicyRegistry& markerPolicies;
  const core::VerifiedCoreStandardMarkerAuthority& standardMarkers;
  const signature::VerifiedSignatureFacts& signatureFacts;
  const cross_module::ImportedSignatureView& importedSignatures;
  const coherence::FrozenCoherenceView& coherence;
  type::SemanticTypeStore& semanticTypes;
  const VerifiedBodyFactRequirementInventory& requirements;
  const identity::SemanticCompilerOptionsKey& semanticOptions;
  /// \brief Session-scoped role -> intrinsic DefId registry used to resolve a
  /// user `spawn` keyword to the core task_spawn intrinsic without a
  /// user-visible name. Null in focused tests that construct the input directly.
  const signature::IntrinsicRoleRegistry* intrinsicRoleRegistry = nullptr;
  /// \brief Deterministic constant-evaluation and dependency-graph budgets.
  constant_evaluation::EvaluationLimits constantEvaluationLimits =
      constant_evaluation::EvaluationLimits::defaults();
  /// \brief True when any module in the owning crate contains a supported task
  /// construct (spawn, join, or scope). Immutable module `let` reads and shared
  /// borrows then require a positive `T: Sync` marker proof.
  bool crateTaskCapable = false;
};

struct BodyTypeAnnotationsRejected final {
  zc::Vector<signature::SignatureSourceFailureRef> failures;
};

using BodyCheckingResult =
    zc::OneOf<checked::CheckedFactsCandidate, BodyTypeAnnotationsRejected,
              checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>;

/// \brief Computes crate-level task capability from supported task constructs
/// (spawn/join requirements and scope expressions) for every module.
ZC_NODISCARD zc::Vector<bool> computeCrateTaskCapabilityByModule(
    const CheckerIdentityAuthority& identities,
    zc::ArrayPtr<const ownership::AdmittedBoundModule> modules,
    zc::ArrayPtr<const size_t> factModuleIndices,
    zc::ArrayPtr<const signature::VerifiedSignatureFacts> signatureFacts,
    zc::ArrayPtr<const cross_module::ImportedSignatureView> importedSignatures,
    type::SemanticTypeStore& semanticTypes,
    const signature::IntrinsicRoleRegistry* intrinsicRoleRegistry);

/// \brief Fail-closed RFC 0005 body fact producer; never constructs verified checked facts.
class BodyChecker final {
public:
  BodyChecker();
  ~BodyChecker() noexcept(false);
  ZC_DISALLOW_COPY_AND_MOVE(BodyChecker);

  ZC_NODISCARD BodyCheckingResult check(const BodyCheckingInput& input,
                                        const identity::RegistryBrandIssuer& factStoreBrands);

private:
  struct Impl;
  zc::Own<Impl> impl;
};

}  // namespace zomlang::compiler::checker::body
