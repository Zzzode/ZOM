// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/constant-evaluation.h"

namespace zomlang::compiler::checker::constant_evaluation {

checked::ConstantFactMap::Entry evaluateScalar(identity::DefId definition, ast::NodeId expression,
                                               const checked::CheckedLiteralFact& literal) {
  using DependencyMap = checked::ImmutableFactMap<identity::DefId, identity::Sha256Digest>;
  return checked::ConstantFactMap::Entry{
      definition,
      checked::ConstantEvaluationFact{definition,
                                      expression,
                                      literal.literal.clone(),
                                      literal.type,
                                      DependencyMap::fromEntries({}),
                                      {}},
      {}};
}

bool hasInvalidIntegerDivisor(PrimitiveOperation operation,
                              const checked::CanonicalConstValue& divisor) {
  if (operation != PrimitiveOperation::Div && operation != PrimitiveOperation::Rem) return false;
  ZC_IF_SOME(integer, divisor.integerValue()) { return integer.magnitude.size() == 0; }
  return false;
}

}  // namespace zomlang::compiler::checker::constant_evaluation
