// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/common.h"
#include "zc/core/memory.h"
#include "zc/core/one-of.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::body {

struct BodyCheckingInput;

}  // namespace zomlang::compiler::checker::body

namespace zomlang::compiler::checker::marker {

struct MarkerProofPositive final {
  signature::MarkerFact proof;
};

struct MarkerProofNegative final {
  signature::MarkerFact explicitFact;
};

struct MarkerProofUnsatisfied final {};

struct MarkerProofInvariantRejected final {
  zc::Vector<signature::CheckerVerificationFailure> failures;
};

using MarkerProofResult = zc::OneOf<MarkerProofPositive, MarkerProofNegative,
                                    MarkerProofUnsatisfied, MarkerProofInvariantRejected>;

/// \brief Call-duration authority to intern canonical component types in one semantic store.
class SemanticTypeInterningCapability final {
public:
  ~SemanticTypeInterningCapability() noexcept(false);
  SemanticTypeInterningCapability(SemanticTypeInterningCapability&&) noexcept;
  SemanticTypeInterningCapability& operator=(SemanticTypeInterningCapability&&) noexcept;
  ZC_DISALLOW_COPY(SemanticTypeInterningCapability);

  ZC_NODISCARD type::SemanticTypeInternResult intern(type::semantic::CanonicalTypeData&& canonical);

private:
  struct Impl;
  explicit SemanticTypeInterningCapability(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
  friend class MarkerProofInput;
};

/// \brief Verified non-owning capability set for one marker-proof authority.
class MarkerProofInput final {
public:
  ~MarkerProofInput() noexcept(false);
  MarkerProofInput(MarkerProofInput&&) noexcept;
  MarkerProofInput& operator=(MarkerProofInput&&) noexcept;
  ZC_DISALLOW_COPY(MarkerProofInput);

  /// \brief Validate one exact body-checking lineage before constructing a proof engine.
  ZC_NODISCARD static zc::Maybe<MarkerProofInput> from(const body::BodyCheckingInput& bodyInput);

private:
  struct Impl;
  explicit MarkerProofInput(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
  friend class MarkerProofEngine;
};

/// \brief Recursive cleanup and Linear obligations of one closed concrete value type.
struct ConcreteDropClosure final {
  bool cleanup = false;
  bool linear = false;
};

/// \brief Stored fields of a closed value type, or its direct cleanup boundary.
struct OwnedStructure final {
  struct Field final {
    identity::DefId definition;
    identity::SemanticTypeId type;
    // Named fields use zero. Enum payloads name the variant and count from
    // one, immediately after the discriminant in a positional projection.
    uint32_t payloadIndex = 0;
  };

  zc::Maybe<identity::DefId> deinitializer;
  zc::Vector<Field> fields;
};

/// \brief Demand-driven explicit, builtin, and structural marker proof authority.
class MarkerProofEngine final {
public:
  explicit MarkerProofEngine(MarkerProofInput&& input);
  ~MarkerProofEngine() noexcept(false);
  ZC_DISALLOW_COPY_AND_MOVE(MarkerProofEngine);

  /// \brief Resolve and independently reconstruct one exact marker-subject proof query.
  ZC_NODISCARD MarkerProofResult prove(identity::DefId marker, identity::SemanticTypeId subject);

  /// \brief Resolve the owned fields of a nominal value with its exact type substitutions.
  ZC_NODISCARD zc::Maybe<OwnedStructure> ownedStructure(identity::SemanticTypeId subject);

  /// \brief Check for a deinitializer or a core Linear obligation in owned storage.
  ZC_NODISCARD zc::Maybe<bool> hasDropComponent(identity::SemanticTypeId subject);

  /// \brief Classify the complete recursive cleanup and Linear closure of a concrete type.
  /// \return The closure flags, or none when part of the type closure is unverified.
  ZC_NODISCARD zc::Maybe<ConcreteDropClosure> concreteDropClosure(identity::SemanticTypeId subject);

  /// \brief Collect explicit and inherited existential markers in canonical definition order.
  /// \param existential Canonical existential payload in this proof authority's context.
  /// \return Marker identities, or none if any interface lacks an authorized signature.
  ZC_NODISCARD zc::Maybe<zc::Vector<identity::DefId>> requiredExistentialMarkers(
      const type::semantic::ExistentialTypeData& existential) const;

private:
  struct Impl;
  zc::Own<Impl> impl;
};

}  // namespace zomlang::compiler::checker::marker
