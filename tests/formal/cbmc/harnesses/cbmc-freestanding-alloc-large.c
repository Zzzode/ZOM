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

// Bounded CBMC harness for large-allocation mmap and munmap routing, the
// largest small size class boundary, out-of-memory abort, and munmap failure
// abort in runtime/freestanding-alloc.c. TCB boundaries: the Linux syscall
// stub, the bounded mapping pool, and the reduced CBMC refill chunk size.

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The freestanding allocator large harness requires ZOM_CBMC_CASE."
#endif

static const char kCbmcOomMessage[] = "zom: freestanding allocation failed: out of memory\n";
static const char kCbmcInvalidFreeMessage[] =
    "zom: freestanding free failed: invalid pointer or size\n";

void __zom_cbmc_on_futex_wait(uint32_t* lock) {
  (void)lock;
  __CPROVER_assert(0, "large mapping scenario must not wait on the refill futex");
  __CPROVER_assume(0);
}

void __zom_cbmc_on_exit_group(int64_t status) {
  (void)status;
#if ZOM_CBMC_CASE == 1
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "large OOM makes one mmap attempt");
  __CPROVER_assert(zom_cbmc_fs_mmap_fail_calls == 1, "large OOM sees the failed mapping");
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 0, "large OOM never unmaps");
  ZOM_COVER(zom_cbmc_fs_mmap_fail_calls == 1 && zom_cbmc_fs_munmap_calls == 0 &&
            zom_cbmc_fs_last_mmap_length == 8192);
#elif ZOM_CBMC_CASE == 2
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "large munmap failure mapped once");
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 1, "large munmap failure attempts unmapping once");
  __CPROVER_assert(zom_cbmc_fs_munmap_fail_calls == 1, "large munmap failure observes the error");
  __CPROVER_assert(zom_cbmc_fs_last_munmap_length == 8192,
                   "large munmap failure uses the rounded page length");
  ZOM_COVER(zom_cbmc_fs_munmap_fail_calls == 1 && zom_cbmc_fs_last_munmap_length == 8192);
#else
  __CPROVER_assert(0, "large mapping success scenario must not abort");
  __CPROVER_assume(0);
#endif
}

#if ZOM_CBMC_CASE == 0
int cbmc_fs_large_alloc_free(void) {
  void* const large = __zom_alloc(4097);
  __CPROVER_assert(large != NULL, "large allocation returns a non-null mapping");
  __CPROVER_assert(((uintptr_t)large & (uintptr_t)(kPageBytes - 1)) == 0,
                   "large allocation is page aligned");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "large allocation maps once");
  __CPROVER_assert(zom_cbmc_fs_last_mmap_length == 8192,
                   "large allocation rounds 4097 bytes to two pages");
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 0, "large allocation does not unmap");
  ZOM_COVER(large != NULL && zom_cbmc_fs_last_mmap_length == 8192 && zom_cbmc_fs_munmap_calls == 0);

  __zom_free(large, 4097);
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 1, "large free unmaps once");
  __CPROVER_assert(zom_cbmc_fs_last_munmap_length == 8192,
                   "large free rounds 4097 bytes to two pages");
  __CPROVER_assert(zom_cbmc_fs_last_munmap_pointer == (int64_t)(intptr_t)large,
                   "large free unmaps the allocated mapping");
  __CPROVER_assert(zom_cbmc_fs_exit_group_calls == 0, "large free does not abort");
  ZOM_COVER(zom_cbmc_fs_munmap_calls == 1 && zom_cbmc_fs_last_munmap_length == 8192 &&
            zom_cbmc_fs_exit_group_calls == 0);

  void* const boundary = __zom_alloc(4096);
  __CPROVER_assert(boundary != NULL, "largest small class allocation returns a block");
  __CPROVER_assert(((uintptr_t)boundary & (uintptr_t)(kBlockAlignment - 1)) == 0,
                   "largest small class allocation is 16-byte aligned");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 2, "largest small class refills a chunk");
  __CPROVER_assert(zom_cbmc_fs_last_mmap_length == ZOM_FORMAL_CBMC_CHUNK_BYTES,
                   "largest small class uses the bounded refill chunk length");
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 1,
                   "largest small class does not call the unmapping path");
  __zom_free(boundary, 4096);
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 1,
                   "largest small class free does not call the unmapping path");
  __CPROVER_assert(gSizeClasses[kSizeClassCount - 1].head.pointer == (uintptr_t)boundary,
                   "largest small class free pushes into the last size class");
  __CPROVER_assert(gSizeClasses[kSizeClassCount - 1].head.tag == 1,
                   "largest small class free increments the last class tag");
  ZOM_COVER(zom_cbmc_fs_mmap_calls == 2 &&
            zom_cbmc_fs_last_mmap_length == ZOM_FORMAL_CBMC_CHUNK_BYTES &&
            gSizeClasses[kSizeClassCount - 1].head.tag == 1);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_fs_large_oom_abort(void) {
  zom_cbmc_fs_mmap_fail = 1;
  zom_cbmc_fs_abort_expected = 1;
  zom_cbmc_fs_expected_abort_message = kCbmcOomMessage;
  void* const large = __zom_alloc(4097);
  (void)large;
  __CPROVER_assert(0, "large allocation out of memory must abort");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 2
int cbmc_fs_large_munmap_fail_abort(void) {
  void* const large = __zom_alloc(4097);
  __CPROVER_assert(large != NULL, "large allocation succeeds before munmap failure");
  zom_cbmc_fs_munmap_fail = 1;
  zom_cbmc_fs_abort_expected = 1;
  zom_cbmc_fs_expected_abort_message = kCbmcInvalidFreeMessage;
  __zom_free(large, 4097);
  __CPROVER_assert(0, "large munmap failure must abort");
  return 0;
}
#endif
