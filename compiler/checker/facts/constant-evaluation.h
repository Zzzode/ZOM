// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/inference/checked-facts.h"
#include "compiler/checker/operator-kind.h"

namespace zomlang::compiler::checker::constant_evaluation {

/// \brief Evaluates the verified scalar initializer of an explicit constant.
checked::ConstantFactMap::Entry evaluateScalar(identity::DefId definition, ast::NodeId expression,
                                               const checked::CheckedLiteralFact& literal);

/// \brief Detects zero divisors in a checked closed integer operation.
bool hasInvalidIntegerDivisor(PrimitiveOperation operation,
                              const checked::CanonicalConstValue& divisor);

}  // namespace zomlang::compiler::checker::constant_evaluation
