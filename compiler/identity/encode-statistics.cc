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

#include "compiler/identity/encode-statistics.h"

#include <atomic>

namespace zomlang::compiler::identity {

#ifndef NDEBUG
namespace {

// Function-local PODs: no static initializer runs and no behavior depends on
// this state. Only the debug-only regression guard reads it.
// zc has no scalar atomic. Concurrent query workers contribute to the count.
std::atomic<uint64_t>& missCounter() {
  static std::atomic<uint64_t> counter{0};
  return counter;
}

}  // namespace

void noteCanonicalEncodeMiss() noexcept { missCounter().fetch_add(1, std::memory_order_relaxed); }

uint64_t canonicalEncodeMissCount() noexcept {
  return missCounter().load(std::memory_order_relaxed);
}

void resetCanonicalEncodeMissCount() noexcept { missCounter().store(0, std::memory_order_relaxed); }
#endif

}  // namespace zomlang::compiler::identity
