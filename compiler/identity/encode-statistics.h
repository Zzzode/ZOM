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

#include <cstdint>

#include "zc/core/common.h"

namespace zomlang::compiler::identity {

// Test-only accounting of canonical key encode cache misses. It exists only in
// builds without NDEBUG, is never consulted by production code, and is not a
// supported interface: it backs one regression guard that bounds how often the
// compiler re-encodes the same canonical key (see
// docs/dev/engineering-efficiency.md, "regression guard").

#ifndef NDEBUG

/// \brief Records one canonical key encode cache miss.
void noteCanonicalEncodeMiss() noexcept;

/// \brief Returns how many canonical key encode cache misses were recorded.
ZC_NODISCARD uint64_t canonicalEncodeMissCount() noexcept;

/// \brief Clears the canonical key encode cache miss count.
void resetCanonicalEncodeMissCount() noexcept;

#else

inline void noteCanonicalEncodeMiss() noexcept {}
ZC_NODISCARD inline uint64_t canonicalEncodeMissCount() noexcept { return 0; }
inline void resetCanonicalEncodeMissCount() noexcept {}

#endif

}  // namespace zomlang::compiler::identity
