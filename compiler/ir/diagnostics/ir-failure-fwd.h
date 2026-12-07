// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

namespace zomlang::compiler::ir {

class IrFailureFact;
class SortedCapabilityFailureFacts;
class SortedIrInvariantFailureFacts;

enum class IrFailureKind : uint8_t;
enum class IrFailurePhase : uint8_t;

template <typename VerifiedValue>
class IrOperationResult;

}  // namespace zomlang::compiler::ir
