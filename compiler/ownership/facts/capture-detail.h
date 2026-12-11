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

#include "compiler/ownership/facts/capture.h"

namespace zomlang::compiler::ownership::facts::capture_detail {

struct LocalBorrow final {
  uint32_t ordinal;
  const mir::MirBorrowCreationStatement& value;
};

/// \brief Finds the defining borrow of a fresh reference temporary in this block.
zc::Maybe<LocalBorrow> localBorrow(const mir::MirBasicBlock& block, uint32_t limit,
                                   const mir::MirPlace& destination);

/// \brief Finds the environment borrow passed as the leading argument of a closure call.
zc::Maybe<LocalBorrow> callEnvironmentBorrow(const mir::MirFunction& function,
                                             const mir::MirBasicBlock& block);

}  // namespace zomlang::compiler::ownership::facts::capture_detail
