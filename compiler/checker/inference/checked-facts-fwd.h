// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/identity/handle.h"

namespace zomlang::compiler::checker::checked {

class CheckerDisplayArgument;
class VerifiedCheckedFacts;
struct CheckerFailureRef;
struct SubstitutionData;

struct CanonicalSubstitutionTag;
struct WitnessArgumentsTag;
using CanonicalSubstitutionId = identity::StoreHandle<CanonicalSubstitutionTag>;
using WitnessArgumentsId = identity::StoreHandle<WitnessArgumentsTag>;

}  // namespace zomlang::compiler::checker::checked
