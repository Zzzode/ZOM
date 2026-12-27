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

// Bounded CBMC harness for the size overflow guards and page-rounding
// arithmetic in runtime/freestanding-alloc.c. TCB boundaries: the Linux
// syscall stub, the bounded mapping pool, and the fail-closed unknown syscall
// path. The page-rounded boundary allocation intentionally reaches the bounded
// stub's large-length failure response.

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The freestanding allocator limits harness requires ZOM_CBMC_CASE."
#endif

static const char kCbmcOverflowMessage[] = "zom: freestanding allocation failed: size overflow\n";
static const char kCbmcOomMessage[] = "zom: freestanding allocation failed: out of memory\n";
static _Alignas(16) unsigned char cbmc_fs_scalar_buffer[32];
static int cbmc_fs_overflow_tag;

void __zom_cbmc_on_futex_wait(uint32_t* lock) {
  (void)lock;
  __CPROVER_assert(0, "overflow scenario must not wait on the refill futex");
  __CPROVER_assume(0);
}

void __zom_cbmc_on_exit_group(int64_t status) {
  (void)status;
  if (cbmc_fs_overflow_tag == 4) {
    __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "page boundary allocation makes one mmap");
    __CPROVER_assert(zom_cbmc_fs_mmap_fail_calls == 1, "page boundary mapping fails in the stub");
    __CPROVER_assert(zom_cbmc_fs_allow_large_mmap_fail == 1,
                     "page boundary scenario enables the bounded large failure response");
  } else {
    __CPROVER_assert(zom_cbmc_fs_mmap_calls == 0, "overflow abort precedes any mapping attempt");
  }
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 0, "overflow abort never unmaps");
#if ZOM_CBMC_CASE == 0
  ZOM_COVER(cbmc_fs_overflow_tag == 0 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_overflow_tag == 1 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_overflow_tag == 2 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_overflow_tag == 3 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_overflow_tag == 4 && zom_cbmc_fs_mmap_fail_calls == 1);
  ZOM_COVER(cbmc_fs_overflow_tag == 5 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_overflow_tag == 6 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_overflow_tag == 7 && zom_cbmc_fs_mmap_calls == 0);
  ZOM_COVER(cbmc_fs_overflow_tag == 8 && zom_cbmc_fs_mmap_calls == 0);
#endif
}

#if ZOM_CBMC_CASE == 0
int cbmc_fs_alloc_overflow_modes(void) {
  int mode;
  __CPROVER_assume(mode >= 0 && mode <= 8);
  cbmc_fs_overflow_tag = mode;
  zom_cbmc_fs_abort_expected = 1;
  if (mode == 0) {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    void* const pointer = __zom_alloc(UINT64_MAX);
    (void)pointer;
  } else if (mode == 1) {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    void* const pointer = __zom_alloc(UINT64_MAX - 8);
    (void)pointer;
  } else if (mode == 2) {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    void* const pointer = __zom_alloc((uint64_t)INT64_MAX);
    (void)pointer;
  } else if (mode == 3) {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    void* const pointer = __zom_alloc((uint64_t)INT64_MAX - 4094);
    (void)pointer;
  } else if (mode == 4) {
    zom_cbmc_fs_allow_large_mmap_fail = 1;
    zom_cbmc_fs_expected_abort_message = kCbmcOomMessage;
    void* const pointer = __zom_alloc((uint64_t)INT64_MAX - 4095);
    (void)pointer;
  } else if (mode == 5) {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    __zom_free(cbmc_fs_scalar_buffer, UINT64_MAX);
  } else if (mode == 6) {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    const uint64_t pageLength = zomRoundUpPage(UINT64_MAX);
    (void)pageLength;
  } else if (mode == 7) {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    const uint64_t pageLength = zomRoundUpPage(UINT64_MAX - 8);
    (void)pageLength;
  } else {
    zom_cbmc_fs_expected_abort_message = kCbmcOverflowMessage;
    __zom_free(cbmc_fs_scalar_buffer, (uint64_t)INT64_MAX);
  }
  __CPROVER_assert(0, "overflow allocation, free, or page rounding must abort");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_fs_page_rounding(void) {
  __CPROVER_assert(zomRoundUpBlockSize(1) == 16, "block rounding one byte yields 16");
  __CPROVER_assert(zomRoundUpBlockSize(16) == 16, "block rounding aligned size is unchanged");
  __CPROVER_assert(zomRoundUpBlockSize(17) == 32, "block rounding 17 bytes yields 32");
  __CPROVER_assert(zomRoundUpBlockSize(4096) == 4096,
                   "block rounding the largest class is unchanged");
  __CPROVER_assert(zomRoundUpPage(4096) == 4096, "page rounding a full page is unchanged");
  __CPROVER_assert(zomRoundUpPage(4097) == 8192, "page rounding 4097 bytes yields 8192");
  __CPROVER_assert(zomRoundUpPage(8192) == 8192, "page rounding two pages is unchanged");

  uint64_t size;
  __CPROVER_assume(size >= 1 && size <= UINT64_MAX - (uint64_t)(kPageBytes - 1));
  const uint64_t pageLength = zomRoundUpPage(size);
  __CPROVER_assert(pageLength >= size, "page rounding never shrinks the requested size");
  __CPROVER_assert(pageLength - size < (uint64_t)kPageBytes, "page rounding overhang is bounded");
  __CPROVER_assert((pageLength % (uint64_t)kPageBytes) == 0,
                   "page rounded length is a 4 KiB multiple");

  uint64_t blockSize;
  __CPROVER_assume(blockSize >= 1 && blockSize <= UINT64_MAX - (uint64_t)(kBlockAlignment - 1));
  const uint64_t rounded = zomRoundUpBlockSize(blockSize);
  __CPROVER_assert(rounded >= blockSize, "block rounding never shrinks the requested size");
  __CPROVER_assert(rounded - blockSize < (uint64_t)kBlockAlignment,
                   "block rounding overhang is bounded");
  __CPROVER_assert((rounded % (uint64_t)kBlockAlignment) == 0,
                   "block rounded size is a 16-byte multiple");
  ZOM_COVER(size == 4097 && pageLength == 8192);
  ZOM_COVER(blockSize == 4097 && rounded == 4112);
  return 0;
}
#endif
