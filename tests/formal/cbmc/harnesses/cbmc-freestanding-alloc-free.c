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

// Bounded CBMC harness for the __zom_free zero-size, sentinel, and alignment
// validation paths in runtime/freestanding-alloc.c. TCB boundaries: the Linux
// syscall stub, the bounded mapping pool, and the fail-closed unknown syscall
// path.

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The freestanding allocator free harness requires ZOM_CBMC_CASE."
#endif

enum { kCbmcChunkPushes = ZOM_FORMAL_CBMC_CHUNK_BYTES / 16 - 1 };

static const char kCbmcInvalidFreeMessage[] =
    "zom: freestanding free failed: invalid pointer or size\n";
static _Alignas(16) unsigned char cbmc_fs_aligned_buffer[32];
static _Alignas(16) unsigned char cbmc_fs_unaligned_base[32];
static _Alignas(4096) unsigned char cbmc_fs_page_buffer[8192];
static int cbmc_fs_free_tag;

void __zom_cbmc_on_futex_wait(uint32_t* lock) {
  (void)lock;
  __CPROVER_assert(0, "free validation scenario must not wait on the refill futex");
  __CPROVER_assume(0);
}

void __zom_cbmc_on_exit_group(int64_t status) {
  (void)status;
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 0, "free validation abort never unmaps");
#if ZOM_CBMC_CASE == 0
  ZOM_COVER(cbmc_fs_free_tag == 2 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_free_tag == 3 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_free_tag == 4 && zom_cbmc_fs_mmap_calls == 0);
#elif ZOM_CBMC_CASE == 1
  ZOM_COVER(cbmc_fs_free_tag == 0 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_free_tag == 1 && zom_cbmc_fs_mmap_calls == 0);
#endif
}

#if ZOM_CBMC_CASE == 0
int cbmc_fs_free_zero_size_modes(void) {
  int mode;
  __CPROVER_assume(mode >= 0 && mode <= 4);
  cbmc_fs_free_tag = mode;
  if (mode == 0) {
    __zom_free(NULL, 0);
  } else if (mode == 1) {
    __zom_free(ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL, 0);
  } else if (mode == 2) {
    zom_cbmc_fs_abort_expected = 1;
    zom_cbmc_fs_expected_abort_message = kCbmcInvalidFreeMessage;
    __zom_free(NULL, 16);
    __CPROVER_assert(0, "null free with nonzero size must abort");
  } else if (mode == 3) {
    zom_cbmc_fs_abort_expected = 1;
    zom_cbmc_fs_expected_abort_message = kCbmcInvalidFreeMessage;
    __zom_free(ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL, 16);
    __CPROVER_assert(0, "sentinel free with nonzero size must abort");
  } else {
    zom_cbmc_fs_abort_expected = 1;
    zom_cbmc_fs_expected_abort_message = kCbmcInvalidFreeMessage;
    __zom_free(cbmc_fs_aligned_buffer, 0);
    __CPROVER_assert(0, "aligned live-shaped pointer with zero size must abort");
  }
  __CPROVER_assert(zom_cbmc_fs_exit_group_calls == 0, "accepted zero-size frees do not abort");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 0, "zero-size free modes skip mmap");
  __CPROVER_assert(zom_cbmc_fs_write_calls == 0, "zero-size free modes write no diagnostic");
  ZOM_COVER(mode == 0 && zom_cbmc_fs_exit_group_calls == 0);
  ZOM_COVER(mode == 1 && zom_cbmc_fs_exit_group_calls == 0);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_fs_free_alignment_modes(void) {
  int mode;
  __CPROVER_assume(mode >= 0 && mode <= 2);
  cbmc_fs_free_tag = mode;
  if (mode == 0) {
    zom_cbmc_fs_abort_expected = 1;
    zom_cbmc_fs_expected_abort_message = kCbmcInvalidFreeMessage;
    __zom_free(cbmc_fs_unaligned_base + 8, 16);
    __CPROVER_assert(0, "small unaligned free must abort");
  } else if (mode == 1) {
    zom_cbmc_fs_abort_expected = 1;
    zom_cbmc_fs_expected_abort_message = kCbmcInvalidFreeMessage;
    __zom_free(cbmc_fs_page_buffer + 16, 4097);
    __CPROVER_assert(0, "large unaligned free must abort");
  } else {
    void* const block = __zom_alloc(16);
    __CPROVER_assert(block != NULL, "valid small allocation returns a block");
    __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "valid small allocation refills a chunk");
    __zom_free(block, 16);
    __CPROVER_assert(zom_cbmc_fs_exit_group_calls == 0, "valid small free does not abort");
    __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "valid small free does not map again");
    __CPROVER_assert(zom_cbmc_fs_munmap_calls == 0, "valid small free does not unmap");
    __CPROVER_assert(gSizeClasses[0].head.pointer == (uintptr_t)block,
                     "valid small free pushes the aligned block");
    __CPROVER_assert(gSizeClasses[0].head.tag == (uint64_t)(kCbmcChunkPushes + 1),
                     "valid small free increments the ABA tag");
    __CPROVER_assert(
        zomLoadBlockLink((uintptr_t)block) == (uintptr_t)block + (uint64_t)kCbmcChunkPushes * 16,
        "valid small free links the carved head behind the released block");
    ZOM_COVER(mode == 2 && gSizeClasses[0].head.pointer == (uintptr_t)block &&
              gSizeClasses[0].head.tag == (uint64_t)(kCbmcChunkPushes + 1));
  }
  return 0;
}
#endif
