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
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once

#include "compiler/ownership/facts/reference-provenance.h"

namespace zomlang::compiler::ownership::facts::reference_detail {

struct ResolvedAccess final {
  mir::MirPlace place;
  zc::Vector<MirEventKey> throughLoans;
};

zc::Maybe<size_t> dereferenceIndex(const mir::MirPlace& place);

/// \brief Resolves a projected access at its use site and each reborrow at its issue site.
class LoanAccesses final {
public:
  LoanAccesses(const mir::MirFunction& body, const checker::CheckerIdentityAuthority& identities,
               const interface::borrow_evidence::VerifiedBorrowEvidence& evidence)
      : body(body),
        identities(identities),
        evidence(evidence),
        predecessors(predecessorsOf(body)) {}

  zc::Vector<ResolvedAccess> resolve(const mir::MirPlace& place, ReferenceUse site,
                                     zc::ArrayPtr<const MirEventKey> throughLoans = {}) const;

  zc::Vector<MirEventKey> moveOrigins(ReferenceUse site, zc::Vector<mir::MirLocalId>& inputs) const;

  bool conflicts(const LoanFact& loan, zc::ArrayPtr<const ResolvedAccess> requested) const;

private:
  const mir::MirFunction& body;
  const checker::CheckerIdentityAuthority& identities;
  const interface::borrow_evidence::VerifiedBorrowEvidence& evidence;
  BlockPredecessors predecessors;
};

}  // namespace zomlang::compiler::ownership::facts::reference_detail
