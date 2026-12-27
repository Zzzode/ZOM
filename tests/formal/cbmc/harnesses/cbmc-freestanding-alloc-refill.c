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

// Bounded CBMC harness for zomRefillClass carving, the Linux futex refill lock,
// the double-checked pop under the lock, and refill out-of-memory abort in
// runtime/freestanding-alloc.c. TCB boundaries: the sequential 128-bit CAS
// model, the reduced CBMC refill chunk size, the bounded mapping pool, and the
// futex wait model where a peer release makes the contended lock progress.

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The freestanding allocator refill harness requires ZOM_CBMC_CASE."
#endif

enum {
  kCbmcChunkBlocks = ZOM_FORMAL_CBMC_CHUNK_BYTES / 16,
  kCbmcChunkPushes = kCbmcChunkBlocks - 1,
  kCbmcClassOneBlocks = ZOM_FORMAL_CBMC_CHUNK_BYTES / 32,
  kCbmcClassOnePushes = kCbmcClassOneBlocks - 1,
};

static const char kCbmcOomMessage[] = "zom: freestanding allocation failed: out of memory\n";

static _Alignas(16) unsigned char cbmc_fs_peer_block[16];

void __zom_cbmc_on_futex_wait(uint32_t* lock) {
#if ZOM_CBMC_CASE == 1
  __CPROVER_assert(lock == &gSizeClasses[0].refillLock, "contended wait targets class zero");
  *lock = 0;
#elif ZOM_CBMC_CASE == 2
  __CPROVER_assert(lock == &gSizeClasses[0].refillLock, "contended wait targets class zero");
  zomPushBlock(0, cbmc_fs_peer_block);
  *lock = 0;
#else
  (void)lock;
  __CPROVER_assert(0, "refill carve and OOM paths must not sleep on the refill futex");
  __CPROVER_assume(0);
#endif
}

void __zom_cbmc_on_exit_group(int64_t status) {
#if ZOM_CBMC_CASE == 3
  (void)status;
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "refill OOM makes one mmap attempt");
  __CPROVER_assert(zom_cbmc_fs_mmap_fail_calls == 1, "refill OOM sees the failed mapping");
  __CPROVER_assert(zom_cbmc_fs_munmap_calls == 0, "refill OOM never unmaps");
  __CPROVER_assert(gSizeClasses[0].head.pointer == 0, "refill OOM pushes no free block");
  __CPROVER_assert(gSizeClasses[0].head.tag == 0, "refill OOM leaves the ABA tag untouched");
  __CPROVER_assert(gSizeClasses[0].refillLock == 1, "refill OOM aborts while holding the lock");
  ZOM_COVER(zom_cbmc_fs_mmap_fail_calls == 1 && gSizeClasses[0].refillLock == 1 &&
            gSizeClasses[0].head.pointer == 0);
#else
  (void)status;
  __CPROVER_assert(0, "unexpected freestanding allocator abort in the refill scenario");
  __CPROVER_assume(0);
#endif
}

#if ZOM_CBMC_CASE == 0
int cbmc_fs_refill_carving(void) {
  void* const first = __zom_alloc(32);
  __CPROVER_assert(first != NULL, "class-one allocation returns the mapped chunk");
  __CPROVER_assert(((uintptr_t)first & (uintptr_t)(kBlockAlignment - 1)) == 0,
                   "class-one chunk is 16-byte aligned");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "first class-one allocation refills once");
  __CPROVER_assert(zom_cbmc_fs_last_mmap_length == ZOM_FORMAL_CBMC_CHUNK_BYTES,
                   "refill maps the bounded chunk length");
  ZomFreeHead* const head = &gSizeClasses[1].head;
  const uint64_t base = (uintptr_t)first;
  __CPROVER_assert(head->pointer == base + (uint64_t)kCbmcClassOnePushes * 32,
                   "class-one refill carves the last block to the head");
  __CPROVER_assert(head->tag == (uint64_t)kCbmcClassOnePushes,
                   "class-one refill increments the tag for each carved block");
  ZOM_COVER(head->tag == (uint64_t)kCbmcClassOnePushes &&
            head->pointer == base + (uint64_t)kCbmcClassOnePushes * 32);

  void* const second = __zom_alloc(32);
  void* const third = __zom_alloc(32);
  void* const fourth = __zom_alloc(32);
  __CPROVER_assert(second == (void*)(base + (uint64_t)kCbmcClassOnePushes * 32),
                   "first class-one pop returns the carved head");
  __CPROVER_assert(third == (void*)(base + (uint64_t)(kCbmcClassOnePushes - 1) * 32),
                   "second class-one pop returns the next carved block");
  __CPROVER_assert(fourth == (void*)(base + (uint64_t)(kCbmcClassOnePushes - 2) * 32),
                   "third class-one pop returns the last carved block");
  __CPROVER_assert(first != second && first != third && first != fourth && second != third &&
                       second != fourth && third != fourth,
                   "carved live blocks do not alias");
  __CPROVER_assert(head->pointer == 0, "class-one free list drains after carving");
  __CPROVER_assert(head->tag == (uint64_t)(kCbmcClassOnePushes + 3),
                   "class-one pops advance the tag once per block");
  __CPROVER_assert(
      zomLoadBlockLink((uintptr_t)second) == base + (uint64_t)(kCbmcClassOnePushes - 1) * 32,
      "class-one first carved link points to the next block");
  __CPROVER_assert(zomLoadBlockLink((uintptr_t)fourth) == 0,
                   "class-one last carved link terminates the list");
  ZOM_COVER(head->pointer == 0 && head->tag == (uint64_t)(kCbmcClassOnePushes + 3));

  void* const refilled = __zom_alloc(32);
  __CPROVER_assert(refilled != NULL, "empty class-one list triggers a second refill");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 2, "second refill maps another chunk");
  __CPROVER_assert(refilled != first, "second refill returns a distinct chunk mapping");
  __CPROVER_assert(((uintptr_t)refilled & (uintptr_t)(kBlockAlignment - 1)) == 0,
                   "second refill chunk is 16-byte aligned");
  __CPROVER_assert(head->pointer == (uintptr_t)refilled + (uint64_t)kCbmcClassOnePushes * 32,
                   "second refill carves the new chunk head");
  __CPROVER_assert(head->tag == (uint64_t)(kCbmcClassOnePushes * 2 + 3),
                   "second refill continues the monotonic tag sequence");
  __CPROVER_assert(zom_cbmc_fs_futex_wait_calls == 0 && zom_cbmc_fs_futex_wake_calls == 0,
                   "uncontended refill uses neither futex wait nor wake");
  __CPROVER_assert(gSizeClasses[1].refillLock == 0, "uncontended refill releases the lock");
  ZOM_COVER(zom_cbmc_fs_mmap_calls == 2 && refilled != first &&
            head->tag == (uint64_t)(kCbmcClassOnePushes * 2 + 3));
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_fs_refill_lock_contended(void) {
  gSizeClasses[0].refillLock = 1;
  zom_cbmc_fs_allow_futex_wait = 1;
  void* const block = __zom_alloc(16);
  __CPROVER_assert(block != NULL, "contended refill still returns a block");
  __CPROVER_assert(((uintptr_t)block & (uintptr_t)(kBlockAlignment - 1)) == 0,
                   "contended refill block is 16-byte aligned");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 1, "contended refill maps one chunk");
  __CPROVER_assert(zom_cbmc_fs_futex_wait_calls == 1, "contended refill waits on the futex once");
  __CPROVER_assert(zom_cbmc_fs_futex_wake_calls == 1, "contended refill wakes one waiter");
  __CPROVER_assert(gSizeClasses[0].refillLock == 0, "contended refill releases the lock word");
  ZomFreeHead* const head = &gSizeClasses[0].head;
  __CPROVER_assert(head->tag == (uint64_t)kCbmcChunkPushes,
                   "contended refill carves and tags the chunk");
  __CPROVER_assert(head->pointer == (uintptr_t)block + (uint64_t)kCbmcChunkPushes * 16,
                   "contended refill carves the last block to the head");
  ZOM_COVER(zom_cbmc_fs_futex_wait_calls == 1 && zom_cbmc_fs_futex_wake_calls == 1 &&
            gSizeClasses[0].refillLock == 0 && head->tag == (uint64_t)kCbmcChunkPushes);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 2
int cbmc_fs_refill_lock_double_check_pop(void) {
  gSizeClasses[0].refillLock = 2;
  zom_cbmc_fs_allow_futex_wait = 1;
  void* const block = __zom_alloc(16);
  __CPROVER_assert(block == (void*)cbmc_fs_peer_block,
                   "double-checked pop returns the peer-pushed block");
  __CPROVER_assert(zom_cbmc_fs_mmap_calls == 0,
                   "double-checked pop avoids refilling after the peer pushed a block");
  __CPROVER_assert(zom_cbmc_fs_futex_wait_calls == 2,
                   "contended wait observes one EAGAIN probe and one sleeping wait");
  __CPROVER_assert(zom_cbmc_fs_futex_wake_calls == 1, "contended refill wakes one waiter");
  __CPROVER_assert(gSizeClasses[0].refillLock == 0, "double-checked pop releases the lock");
  __CPROVER_assert(gSizeClasses[0].head.pointer == 0,
                   "double-checked pop drains the peer free-list entry");
  __CPROVER_assert(gSizeClasses[0].head.tag == 2,
                   "double-checked pop advances the ABA tag from the peer push and pop");
  ZOM_COVER(block == (void*)cbmc_fs_peer_block && zom_cbmc_fs_mmap_calls == 0 &&
            zom_cbmc_fs_futex_wait_calls == 2 && zom_cbmc_fs_futex_wake_calls == 1);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 3
int cbmc_fs_refill_oom_abort(void) {
  zom_cbmc_fs_mmap_fail = 1;
  zom_cbmc_fs_abort_expected = 1;
  zom_cbmc_fs_expected_abort_message = kCbmcOomMessage;
  void* const block = __zom_alloc(16);
  (void)block;
  __CPROVER_assert(0, "refill out of memory must abort");
  return 0;
}
#endif
