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

#include "runtime/freestanding-alloc.h"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

int zom_cbmc_abort_expected = 0;
int zom_cbmc_abort_tag = 0;
int zom_cbmc_abort_calls = 0;
int zom_cbmc_free_calls = 0;
void* zom_cbmc_freed_pointer = NULL;
uint64_t zom_cbmc_freed_size = 0;
const char* zom_cbmc_expected_abort_message = NULL;

static int zom_cbmc_strings_equal(const char* left, const char* right) {
  for (size_t index = 0; index < 96; ++index) {
    if (left[index] != right[index]) { return 0; }
    if (left[index] == '\0') { return 1; }
  }
  return 0;
}

// TCB boundary: the freestanding allocator's raw abort path is not modeled in
// this refcount bundle; the freestanding allocator bundle models that path
// separately. This stub records the exact abort diagnostic and requires the
// harness to have predicted the abort before the call.
_Noreturn void zomFreestandingAllocAbort(const char* message, uint64_t size) {
  __CPROVER_assert(zom_cbmc_abort_expected == 1, "unexpected reference count abort");
  __CPROVER_assert(zom_cbmc_expected_abort_message != NULL, "expected abort message set");
  __CPROVER_assert(zom_cbmc_strings_equal(message, zom_cbmc_expected_abort_message),
                   "abort diagnostic matches the reference count guard");
  (void)size;
  zom_cbmc_abort_calls++;
  ZOM_COVER(zom_cbmc_abort_tag == 1);
  ZOM_COVER(zom_cbmc_abort_tag == 2);
  ZOM_COVER(zom_cbmc_abort_tag == 3);
  ZOM_COVER(zom_cbmc_abort_tag == 4);
  __CPROVER_assume(0);
}

// TCB boundary: the freestanding pool free path is modeled by the freestanding
// allocator bundle; this stub records each payload release for the
// final-release destroy-and-free-once property.
void __zom_free(void* pointer, uint64_t size) {
  zom_cbmc_free_calls++;
  zom_cbmc_freed_pointer = pointer;
  zom_cbmc_freed_size = size;
}
