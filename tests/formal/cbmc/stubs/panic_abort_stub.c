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

#include <stdint.h>

#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

int zom_cbmc_raw_thread = 0;
int zom_cbmc_flush_calls = 0;
int zom_cbmc_exit_hook_calls = 0;
int zom_cbmc_scenario_tag = 0;
int zom_cbmc_expected_length = 0;

// TCB boundary: raw-clone task identity belongs to the runtime task layer which
// is a deferred component in Stage 1a-0; the harness selects the thread kind.
int zomTaskCurrentThreadIsRaw(void) { return zom_cbmc_raw_thread; }

// TCB boundary: the clang profile-flush routine is modeled by a stub that
// records its position relative to the exit-group syscall.
int __llvm_profile_write_file(void) {
  zom_cbmc_flush_calls++;
  __CPROVER_assert(zom_cbmc_exit_group_calls == 0, "coverage flush before exit group");
  ZOM_COVER(zom_cbmc_flush_calls == 1 && zom_cbmc_exit_group_calls == 0);
  return 0;
}
