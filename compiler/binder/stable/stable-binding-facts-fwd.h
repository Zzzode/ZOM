// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

namespace zomlang::compiler::binder {

class BinderKeyFailure;
class BoundModuleSkeleton;
class BoundOwnerBody;
class ModuleBindingAllocationPlan;
class StableBodyNodeScopeFact;
class StableBodyScopeFact;
class StableClosureFact;
class StableClosureFreeVariableFact;
class StableControlTransferFact;
class StableDeferredMemberFact;
class StableDefinitionHeader;
class StableDefinitionQueryKey;
class StableExplicitClosureCaptureFact;
class StableFailedControlTransferFact;
class StableFailedLookupFact;
class StableImplementationOccurrenceHeader;
class StableImplementationOccurrenceQueryKey;
class StableLabelFact;
class StableOwnerBodyQueryKey;
class StableOwnerLocalBindingFact;
class StableResolutionFact;
class StableScopeOwnerKey;
class StableSelfTypeFact;
class StableShadowTargetFact;
class StableThisBindingFact;

struct MaterializedFailedControlTransferFact;
struct MaterializedFailedLookupFact;

enum class DefinitionBodyDisposition : uint8_t;

template <typename T>
class CanonicalSequence;

}  // namespace zomlang::compiler::binder
