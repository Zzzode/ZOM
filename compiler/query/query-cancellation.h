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
// See the License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include "compiler/query/query-database-fwd.h"
#include "zc/core/memory.h"

namespace zomlang::compiler::query {

/// \brief Thread-safe cancellation authority for root demands.
class CancellationSource final {
public:
  CancellationSource();
  ~CancellationSource() noexcept(false);
  CancellationSource(CancellationSource&&) noexcept;
  CancellationSource& operator=(CancellationSource&&) noexcept;
  ZC_DISALLOW_COPY(CancellationSource);

  class Token;

  ZC_NODISCARD Token token() const;
  void cancel();

private:
  struct Impl;
  zc::Own<Impl> impl;
};

/// \brief Cloneable read-only view of a cancellation source.
class CancellationSource::Token final {
public:
  Token(Token&&) noexcept;
  Token& operator=(Token&&) noexcept;
  ~Token() noexcept(false);
  ZC_DISALLOW_COPY(Token);

  ZC_NODISCARD Token clone() const;
  ZC_NODISCARD bool isCancelled() const;

private:
  struct Impl;
  explicit Token(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;

  friend class CancellationSource;
  friend class QueryDatabase;
  friend class QuerySnapshot;
};

}  // namespace zomlang::compiler::query
