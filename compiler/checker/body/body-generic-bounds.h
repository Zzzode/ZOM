// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/identity/handle.h"
#include "zc/core/common.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::body {

struct BodyCheckingInput;

namespace detail {

/// \brief Call-site outcome of the declared interface and marker bounds.
enum class GenericBoundsDisposition : uint8_t {
  Unbounded = 0x01,
  Satisfied = 0x02,
  MissingInterface = 0x03,
  MissingMarker = 0x04,
  Unsupported = 0x05
};

/// \brief Solved bound evidence for one admitted generic direct call.
struct GenericBoundsSolution final {
  GenericBoundsDisposition disposition = GenericBoundsDisposition::Unbounded;
  checked::WitnessArgumentsData witnesses;
  identity::DefId missingBound;
  identity::SemanticTypeId missingSubject;
};

/// \brief Solve the callee's declared bounds against the resolved ground
/// substitution. Returns none when an invariant blocks the solution; an
/// unsatisfied supported bound reports MissingInterface/MissingMarker, while a
/// shape outside this slice reports Unsupported.
ZC_NODISCARD zc::Maybe<GenericBoundsSolution> solveGenericCallBounds(
    const BodyCheckingInput& input, const signature::CallableSignature& callable,
    zc::ArrayPtr<const identity::SemanticTypeId> arguments);

}  // namespace detail
}  // namespace zomlang::compiler::checker::body
