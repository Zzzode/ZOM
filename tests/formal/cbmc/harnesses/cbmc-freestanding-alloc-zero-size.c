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

// Bounded CBMC harness for the zero-size sentinel contract of
// runtime/freestanding-alloc.c. TCB boundaries: the Linux syscall stub and
// the bounded mapping pool in tests/formal/cbmc/stubs/freestanding_alloc_stub.c.

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The freestanding allocator zero-size harness requires ZOM_CBMC_CASE."
#endif

void __zom_cbmc_on_futex_wait(uint32_t* lock) {
  (void)lock;
  __CPROVER_assert(0, "zero-size scenario must not wait on the refill futex");
  __CPROVER_assume(0);
}

void __zom_cbmc_on_exit_group(int64_t status) {
  (void)status;
  __CPROVER_assert(0, "zero-size scenario must not abort");
  __CPROVER_assume(0);
}

#if ZOM_CBMC_CASE == 0
int cbmc_fs_zero_size_sentinel(void) {
  void* const zero = __zom_alloc(0);
  __CPROVER_assert(zero == ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL,
                   "zero-size allocation returns the canonical sentinel");
  // Compare against the independent bit pattern so a wrong CBMC seam value
  // cannot pass by matching a redefined macro in the same translation unit.
  __CPROVER_assert((uintptr_t)zero == UINTPTR_MAX - (uintptr_t)(kBlockAlignment - 1),
                   "zero-size sentinel has the canonical negative bit pattern");
  __CPROVER_assert(((uintptr_t)zero & (uintptr_t)(kBlockAlignment - 1)) == 0,
                   "zero-size sentinel is 16-byte aligned");
  __zom_free(zero, 0);
  __zom_free(NULL, 0);
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 0, "zero-size paths skip mmap");
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 0, "zero-size paths skip munmap");
  __CPROVER_assert(zom_cbmc_fs_exit_group_calls == 0, "zero-size paths do not abort");
  __CPROVER_assert(zom_cbmc_fs_write_calls == 0, "zero-size paths do not write diagnostics");
  ZOM_COVER(zero == ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL &&
            (uintptr_t)zero == UINTPTR_MAX - (uintptr_t)(kBlockAlignment - 1) &&
            zom_cbmc_fs_mmap_calls == 0);
  return 0;
}
#endif
