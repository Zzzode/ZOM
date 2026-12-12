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

#pragma once

#include "compiler/ownership/facts/flow.h"
#include "compiler/ownership/facts/loans.h"

namespace zomlang::compiler::ownership::facts {

/// \brief Loan liveness over the event cutpoints of one verified flow function.
class LoanLiveness final {
public:
  LoanLiveness(const FlowFunction& flow, const mir::MirFunction& body,
               const FunctionEventOverlay& overlay,
               const checker::CheckerIdentityAuthority& identities,
               const interface::borrow_evidence::VerifiedBorrowEvidence& evidence);
  ~LoanLiveness() noexcept(false);
  ZC_DISALLOW_COPY(LoanLiveness);

  /// \brief Returns loan membership indexed by FlowFunction::points.
  ZC_NODISCARD zc::Array<bool> livePoints(const LoanFact& loan) const;
  ZC_NODISCARD bool liveAt(zc::ArrayPtr<const bool> live, const Point& point) const;

private:
  struct Impl;
  zc::Own<Impl> impl;
};

}  // namespace zomlang::compiler::ownership::facts
