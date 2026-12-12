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

#include "compiler/ownership/facts/loans.h"
#include "zc/core/function.h"

namespace zomlang::compiler::ownership::facts::reference_detail {

struct ReferenceUse final {
  mir::MirBlockId block;
  uint32_t statementLimit;
  mir::MirLocalId local;
  zc::Maybe<uint32_t> field = zc::none;
  zc::ArrayPtr<const mir::MirProjection> projections{};

  bool operator==(const ReferenceUse& other) const noexcept {
    // Projections are interned in the traversal before it enters the worklist.
    return block == other.block && statementLimit == other.statementLimit && local == other.local &&
           field == other.field;
  }
};

enum class LoanTrace { Origin, Immediate, Ancestry };

struct LoanUse final {
  MirEventKey issue;
  MirEventKey use;
  ir::CompactSpan sourceSpan;
};

enum class UseKind { Read, Move, Lineage };

using BlockPredecessors = zc::Array<zc::Vector<mir::MirBlockId>>;
using ReferenceUseVisitor = zc::FunctionParam<void(ReferenceUse, const MirEventKey&,
                                                   ir::CompactSpan, const mir::MirPlace&, UseKind)>;

BlockPredecessors predecessorsOf(const mir::MirFunction& function);

/// \brief Follows reaching reference definitions with the requested borrow ancestry.
zc::Vector<MirEventKey> reachingLoans(
    const mir::MirFunction& function, const BlockPredecessors& predecessors, ReferenceUse start,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence, LoanTrace trace);

void visitReferenceUses(const mir::MirFunction& function, ReferenceUseVisitor observe);

zc::Vector<LoanUse> loanUses(const mir::MirFunction& function,
                             const BlockPredecessors& predecessors,
                             const checker::CheckerIdentityAuthority& identities,
                             const interface::borrow_evidence::VerifiedBorrowEvidence& evidence);

struct BorrowedArgument final {
  const mir::MirOperand& operand;
  uint32_t ordinal;
};

zc::Maybe<BorrowedArgument> borrowedArgument(
    const mir::MirCallTerminator& call, const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence);
zc::Maybe<BorrowedArgument> borrowedArgument(
    const mir::MirIndirectCallTerminator& call,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence);

}  // namespace zomlang::compiler::ownership::facts::reference_detail
