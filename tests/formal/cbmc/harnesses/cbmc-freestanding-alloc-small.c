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

// Bounded CBMC harness for the lock-free Treiber free list and size-class
// arithmetic in runtime/freestanding-alloc.c. TCB boundaries: the sequential
// 128-bit CAS model, the reduced CBMC refill chunk size, and the Linux syscall
// and bounded mapping stub. Weak-memory concurrency is deferred to Layer 2.

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The freestanding allocator small harness requires ZOM_CBMC_CASE."
#endif

enum {
  kCbmcChunkBlocks = ZOM_FORMAL_CBMC_CHUNK_BYTES / 16,
  kCbmcChunkPushes = kCbmcChunkBlocks - 1,
};

#if ZOM_CBMC_CASE == 1
static _Alignas(16) unsigned char cbmc_fs_class_size_one[16];
static _Alignas(16) unsigned char cbmc_fs_class_size_seventeen[16];
static _Alignas(16) unsigned char cbmc_fs_class_size_4095[16];
static _Alignas(16) unsigned char cbmc_fs_class_size_4096[16];
#endif

void __zom_cbmc_on_futex_wait(uint32_t* lock) {
  (void)lock;
  __CPROVER_assert(0, "small free-list scenario must not wait on the refill futex");
  __CPROVER_assume(0);
}

void __zom_cbmc_on_exit_group(int64_t status) {
  (void)status;
  __CPROVER_assert(0, "small free-list scenario must not abort");
  __CPROVER_assume(0);
}

#if ZOM_CBMC_CASE == 0
int cbmc_fs_small_lifo_aba(void) {
  void* const first = __zom_alloc(1);
  __CPROVER_assert(first != NULL, "small allocation returns non-null");
  __CPROVER_assert(((uintptr_t)first & (uintptr_t)(kBlockAlignment - 1)) == 0,
                   "small allocation is 16-byte aligned");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "first small allocation refills once");
  __CPROVER_assert(zom_cbmc_fs_last_mmap_length == ZOM_FORMAL_CBMC_CHUNK_BYTES,
                   "refill maps the bounded chunk length");
  ZomFreeHead* const head = &gSizeClasses[0].head;
  const uint64_t base = (uintptr_t)first;
  __CPROVER_assert(head->pointer == base + (uint64_t)kCbmcChunkPushes * 16,
                   "refill carves the last block to the head");
  __CPROVER_assert(head->tag == (uint64_t)kCbmcChunkPushes,
                   "refill pushes increment the ABA tag once per block");
  ZOM_COVER(head->tag == (uint64_t)kCbmcChunkPushes &&
            head->pointer == base + (uint64_t)kCbmcChunkPushes * 16);

  void* const second = __zom_alloc(1);
  void* const third = __zom_alloc(1);
  __CPROVER_assert(second == (void*)(base + (uint64_t)kCbmcChunkPushes * 16),
                   "small fast path pops the carved head block");
  __CPROVER_assert(third == (void*)(base + (uint64_t)(kCbmcChunkPushes - 1) * 16),
                   "small fast path pops the next carved block");
  __CPROVER_assert(second != first && third != first && third != second,
                   "carved live blocks do not alias");
  __CPROVER_assert(head->tag == (uint64_t)(kCbmcChunkPushes + 2),
                   "each small pop increments the ABA tag");
  __CPROVER_assert(head->pointer == base + (uint64_t)(kCbmcChunkPushes - 2) * 16,
                   "small pop advances the free-list head");
  __CPROVER_assert(
      zomLoadBlockLink((uintptr_t)second) == base + (uint64_t)(kCbmcChunkPushes - 1) * 16,
      "pop observes the stored next link");
  ZOM_COVER(head->tag == (uint64_t)(kCbmcChunkPushes + 2) &&
            second == (void*)(base + (uint64_t)kCbmcChunkPushes * 16));

  __zom_free(second, 1);
  __CPROVER_assert(head->pointer == (uintptr_t)second, "small free pushes the block to the head");
  __CPROVER_assert(
      zomLoadBlockLink((uintptr_t)second) == base + (uint64_t)(kCbmcChunkPushes - 2) * 16,
      "small free stores the previous head as the link");
  __CPROVER_assert(head->tag == (uint64_t)(kCbmcChunkPushes + 3),
                   "small free increments the ABA tag");

  __zom_free(first, 16);
  __CPROVER_assert(head->pointer == (uintptr_t)first, "second small free pushes to the head");
  __CPROVER_assert(zomLoadBlockLink((uintptr_t)first) == (uintptr_t)second,
                   "second small free links the previous head");
  __CPROVER_assert(head->tag == (uint64_t)(kCbmcChunkPushes + 4),
                   "second small free increments the ABA tag");

  void* const reusedFirst = __zom_alloc(16);
  void* const reusedSecond = __zom_alloc(16);
  __CPROVER_assert(reusedFirst == first, "LIFO reuse returns the last freed block");
  __CPROVER_assert(reusedSecond == second, "LIFO reuse returns the next freed block");
  __CPROVER_assert(((uintptr_t)reusedFirst & (uintptr_t)(kBlockAlignment - 1)) == 0,
                   "reused block stays 16-byte aligned");
  __CPROVER_assert(head->tag == (uint64_t)(kCbmcChunkPushes + 6),
                   "reused pops advance the ABA tag");
  __CPROVER_assert(head->pointer == base + (uint64_t)(kCbmcChunkPushes - 2) * 16,
                   "reused pops restore the carved list head");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "fast-path reuse does not refill again");
  ZOM_COVER(reusedFirst == first && reusedSecond == second &&
            head->tag == (uint64_t)(kCbmcChunkPushes + 6));
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_fs_class_arithmetic(void) {
  __CPROVER_assert(kPageBytes == 4096, "page arithmetic constant is 4 KiB");
  __CPROVER_assert(kBlockAlignment == 16, "block alignment constant is 16 bytes");
  __CPROVER_assert(kMaxSizeClass == 4096, "largest size class is 4096 bytes");
  __CPROVER_assert(kSizeClassCount == 256, "size class count is 256");

  uint64_t size;
  __CPROVER_assume(size >= 1 && size <= (uint64_t)kMaxSizeClass);
  const uint64_t rounded = zomRoundUpBlockSize(size);
  __CPROVER_assert(rounded <= (uint64_t)kMaxSizeClass, "admitted block size rounds in range");
  __CPROVER_assert(rounded >= size, "rounding never shrinks the requested size");
  __CPROVER_assert(rounded - size < (uint64_t)kBlockAlignment, "rounding overhang is bounded");
  __CPROVER_assert((rounded % (uint64_t)kBlockAlignment) == 0, "rounded size is 16-byte aligned");
  const size_t classIndex = (size_t)(rounded / kBlockAlignment) - 1;
  __CPROVER_assert(classIndex < (size_t)kSizeClassCount,
                   "size class index stays below the class count");
  __CPROVER_assert((uint64_t)(classIndex + 1) * (uint64_t)kBlockAlignment == rounded,
                   "size class index maps back to the rounded size");
  __zom_free(cbmc_fs_class_size_one, 1);
  __CPROVER_assert(gSizeClasses[0].head.pointer == (uintptr_t)cbmc_fs_class_size_one,
                   "production free routes size 1 to class 0");
  __CPROVER_assert(gSizeClasses[0].head.tag == 1, "size 1 free increments class 0 tag");
  __zom_free(cbmc_fs_class_size_seventeen, 17);
  __CPROVER_assert(gSizeClasses[1].head.pointer == (uintptr_t)cbmc_fs_class_size_seventeen,
                   "production free routes size 17 to class 1");
  __CPROVER_assert(gSizeClasses[1].head.tag == 1, "size 17 free increments class 1 tag");
  __zom_free(cbmc_fs_class_size_4095, 4095);
  __CPROVER_assert(gSizeClasses[255].head.pointer == (uintptr_t)cbmc_fs_class_size_4095,
                   "production free routes size 4095 to class 255");
  __CPROVER_assert(gSizeClasses[255].head.tag == 1, "size 4095 free increments class 255 tag");
  __zom_free(cbmc_fs_class_size_4096, 4096);
  __CPROVER_assert(gSizeClasses[255].head.pointer == (uintptr_t)cbmc_fs_class_size_4096,
                   "production free routes size 4096 to class 255");
  __CPROVER_assert(gSizeClasses[255].head.tag == 2, "size 4096 free increments class 255 tag");
  __CPROVER_assert(
      zomLoadBlockLink((uintptr_t)cbmc_fs_class_size_4096) == (uintptr_t)cbmc_fs_class_size_4095,
      "class 255 free links the previous head");
  ZOM_COVER(size == 1 && classIndex == 0);
  ZOM_COVER(size == 4096 && classIndex == 255);

  uint64_t pageSize;
  __CPROVER_assume(pageSize >= 1 && pageSize <= UINT64_MAX - (uint64_t)(kPageBytes - 1));
  const uint64_t pageLength = zomRoundUpPage(pageSize);
  __CPROVER_assert(pageLength >= pageSize, "page rounding never shrinks the requested size");
  __CPROVER_assert(pageLength - pageSize < (uint64_t)kPageBytes,
                   "page rounding overhang is bounded");
  __CPROVER_assert((pageLength % (uint64_t)kPageBytes) == 0,
                   "page rounded length is a 4 KiB multiple");
  ZOM_COVER(pageSize == 4097 && pageLength == 8192);
  return 0;
}
#endif
