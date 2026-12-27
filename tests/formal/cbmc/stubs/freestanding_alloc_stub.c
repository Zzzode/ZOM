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
#include "runtime/syscall/syscall.h"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#ifndef ZOM_FORMAL_CBMC_CHUNK_BYTES
#error "freestanding allocator stub requires ZOM_FORMAL_CBMC_CHUNK_BYTES"
#endif

enum {
  ZOM_CBMC_FS_CHUNK_SLOTS = 2,
  ZOM_CBMC_FS_PAGE_SLOTS = 2,
  ZOM_CBMC_FS_PAGE_STORAGE_BYTES = 12288,
  ZOM_CBMC_FS_PAGE_8192_BYTES = 8192,
  ZOM_CBMC_FS_PAGE_12288_BYTES = 12288,
  ZOM_CBMC_FS_MESSAGE_LIMIT = 64,
};

int zom_cbmc_fs_mmap_calls = 0;
int zom_cbmc_fs_mmap_fail_calls = 0;
int64_t zom_cbmc_fs_last_mmap_length = 0;
int64_t zom_cbmc_fs_last_mmap_pointer = 0;
int zom_cbmc_fs_munmap_calls = 0;
int zom_cbmc_fs_munmap_fail_calls = 0;
int64_t zom_cbmc_fs_last_munmap_length = 0;
int64_t zom_cbmc_fs_last_munmap_pointer = 0;
int zom_cbmc_fs_mmap_fail = 0;
int zom_cbmc_fs_munmap_fail = 0;
int zom_cbmc_fs_allow_large_mmap_fail = 0;
int zom_cbmc_fs_futex_wait_calls = 0;
int zom_cbmc_fs_futex_wake_calls = 0;
int zom_cbmc_fs_exit_group_calls = 0;
int64_t zom_cbmc_fs_exit_group_status = -1;
int zom_cbmc_fs_write_calls = 0;
int64_t zom_cbmc_fs_write_total = 0;
int64_t zom_cbmc_fs_last_write_pointer = 0;
int64_t zom_cbmc_fs_last_write_length = 0;
int zom_cbmc_fs_abort_expected = 0;
const char* zom_cbmc_fs_expected_abort_message = NULL;
int zom_cbmc_fs_allow_futex_wait = 0;

static _Alignas(4096) unsigned char zom_cbmc_fs_chunk_storage[ZOM_CBMC_FS_CHUNK_SLOTS]
                                                             [ZOM_FORMAL_CBMC_CHUNK_BYTES];
static _Alignas(4096) unsigned char zom_cbmc_fs_page_storage[ZOM_CBMC_FS_PAGE_SLOTS]
                                                            [ZOM_CBMC_FS_PAGE_STORAGE_BYTES];
static int zom_cbmc_fs_chunk_mapped[ZOM_CBMC_FS_CHUNK_SLOTS];
static int zom_cbmc_fs_page_mapped[ZOM_CBMC_FS_PAGE_SLOTS];
static int64_t zom_cbmc_fs_page_length[ZOM_CBMC_FS_PAGE_SLOTS];

static void* zom_cbmc_fs_pointer_from_bits(int64_t value) { return (void*)(intptr_t)value; }

static int64_t zom_cbmc_fs_pointer_to_bits(const void* pointer) {
  return (int64_t)(intptr_t)pointer;
}

static int zom_cbmc_fs_message_matches(const char* expected) {
  if (expected == NULL) { return 0; }
  if (zom_cbmc_fs_last_write_length <= 0 ||
      zom_cbmc_fs_last_write_length > ZOM_CBMC_FS_MESSAGE_LIMIT) {
    return 0;
  }
  const char* const text =
      (const char*)zom_cbmc_fs_pointer_from_bits(zom_cbmc_fs_last_write_pointer);
  for (int64_t index = 0; index < ZOM_CBMC_FS_MESSAGE_LIMIT; ++index) {
    if (index == zom_cbmc_fs_last_write_length) { return expected[index] == '\0'; }
    if (expected[index] == '\0') { return 0; }
    if (expected[index] != text[index]) { return 0; }
  }
  return 0;
}

// TCB boundary: the Linux raw syscall ABI is replaced by an explicit decision
// table. The mapping pool models only the bounded refill chunk and page lengths
// declared in the manifest; futex wait models a peer release of a contended
// refill lock; every unrecognized syscall fails closed.
int64_t __zom_cbmc_syscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                            int64_t fourth, int64_t fifth, int64_t sixth) {
  if (number == ZOM_SYS_WRITE) {
    __CPROVER_assert(first == 2, "freestanding abort writes to stderr");
    __CPROVER_assert(second != 0, "freestanding abort buffer present");
    __CPROVER_assert(third > 0 && third <= ZOM_CBMC_FS_MESSAGE_LIMIT,
                     "freestanding abort write length bounded");
    const char* text = (const char*)zom_cbmc_fs_pointer_from_bits(second);
    (void)text;
    zom_cbmc_fs_write_calls++;
    zom_cbmc_fs_last_write_pointer = second;
    zom_cbmc_fs_last_write_length = third;
    zom_cbmc_fs_write_total += third;
    return third;
  }
  if (number == ZOM_SYS_MMAP) {
    __CPROVER_assert(first == 0, "mmap address hint is null");
    __CPROVER_assert(third == 3, "mmap protection is read and write");
    __CPROVER_assert(fourth == 0x22, "mmap flags are private and anonymous");
    __CPROVER_assert(fifth == -1, "mmap file descriptor is minus one");
    __CPROVER_assert(sixth == 0, "mmap offset is zero");
    __CPROVER_assert(second > 0, "mmap length is positive");
    zom_cbmc_fs_mmap_calls++;
    zom_cbmc_fs_last_mmap_length = second;
    if (zom_cbmc_fs_mmap_fail) {
      zom_cbmc_fs_mmap_fail_calls++;
      zom_cbmc_fs_last_mmap_pointer = 0;
      return -12;
    }
    if (second == ZOM_FORMAL_CBMC_CHUNK_BYTES) {
      const int any_free = !zom_cbmc_fs_chunk_mapped[0] || !zom_cbmc_fs_chunk_mapped[1];
      __CPROVER_assert(any_free, "bounded refill chunk pool exhausted");
      __CPROVER_assume(any_free);
      int slot;
      __CPROVER_assume(slot >= 0 && slot < ZOM_CBMC_FS_CHUNK_SLOTS);
      __CPROVER_assume(!zom_cbmc_fs_chunk_mapped[slot]);
      zom_cbmc_fs_chunk_mapped[slot] = 1;
      const void* mapped = zom_cbmc_fs_chunk_storage[slot];
      zom_cbmc_fs_last_mmap_pointer = zom_cbmc_fs_pointer_to_bits(mapped);
      return zom_cbmc_fs_last_mmap_pointer;
    }
    if (second == ZOM_CBMC_FS_PAGE_8192_BYTES || second == ZOM_CBMC_FS_PAGE_12288_BYTES) {
      const int any_free = !zom_cbmc_fs_page_mapped[0] || !zom_cbmc_fs_page_mapped[1];
      __CPROVER_assert(any_free, "bounded large mapping pool exhausted");
      __CPROVER_assume(any_free);
      int slot;
      __CPROVER_assume(slot >= 0 && slot < ZOM_CBMC_FS_PAGE_SLOTS);
      __CPROVER_assume(!zom_cbmc_fs_page_mapped[slot]);
      zom_cbmc_fs_page_mapped[slot] = 1;
      zom_cbmc_fs_page_length[slot] = second;
      const void* mapped = zom_cbmc_fs_page_storage[slot];
      zom_cbmc_fs_last_mmap_pointer = zom_cbmc_fs_pointer_to_bits(mapped);
      return zom_cbmc_fs_last_mmap_pointer;
    }
    if (zom_cbmc_fs_allow_large_mmap_fail && second > ZOM_CBMC_FS_PAGE_12288_BYTES) {
      zom_cbmc_fs_mmap_fail_calls++;
      zom_cbmc_fs_last_mmap_pointer = 0;
      return -12;
    }
    __CPROVER_assert(0, "unexpected mmap length reached the fail-closed stub");
    __CPROVER_assume(0);
    return -12;
  }
  if (number == ZOM_SYS_MUNMAP) {
    __CPROVER_assert(third == 0, "munmap third argument is zero");
    __CPROVER_assert(first != 0, "munmap pointer is non-null");
    __CPROVER_assert(second > 0, "munmap length is positive");
    zom_cbmc_fs_munmap_calls++;
    zom_cbmc_fs_last_munmap_pointer = first;
    zom_cbmc_fs_last_munmap_length = second;
    int chunk_match = 0;
    int chunk_slot = -1;
    if (zom_cbmc_fs_chunk_mapped[0] &&
        first == zom_cbmc_fs_pointer_to_bits(zom_cbmc_fs_chunk_storage[0]) &&
        second == (int64_t)ZOM_FORMAL_CBMC_CHUNK_BYTES) {
      chunk_match = 1;
      chunk_slot = 0;
    }
    if (zom_cbmc_fs_chunk_mapped[1] &&
        first == zom_cbmc_fs_pointer_to_bits(zom_cbmc_fs_chunk_storage[1]) &&
        second == (int64_t)ZOM_FORMAL_CBMC_CHUNK_BYTES) {
      chunk_match = 1;
      chunk_slot = 1;
    }
    int page_match = 0;
    int page_slot = -1;
    if (zom_cbmc_fs_page_mapped[0] &&
        first == zom_cbmc_fs_pointer_to_bits(zom_cbmc_fs_page_storage[0]) &&
        second == zom_cbmc_fs_page_length[0]) {
      page_match = 1;
      page_slot = 0;
    }
    if (zom_cbmc_fs_page_mapped[1] &&
        first == zom_cbmc_fs_pointer_to_bits(zom_cbmc_fs_page_storage[1]) &&
        second == zom_cbmc_fs_page_length[1]) {
      page_match = 1;
      page_slot = 1;
    }
    const int matched = chunk_match || page_match;
    __CPROVER_assert(matched, "munmap matches a live bounded mapping exactly");
    if (!matched) { __CPROVER_assume(0); }
    if (zom_cbmc_fs_munmap_fail) {
      zom_cbmc_fs_munmap_fail_calls++;
      return -1;
    }
    if (chunk_match) { zom_cbmc_fs_chunk_mapped[chunk_slot] = 0; }
    if (page_match) { zom_cbmc_fs_page_mapped[page_slot] = 0; }
    return 0;
  }
  if (number == ZOM_SYS_FUTEX) {
    __CPROVER_assert(fourth == 0 && fifth == 0 && sixth == 0, "futex trailing arguments zero");
    if (second == 128) {
      __CPROVER_assert(third == 2, "futex wait expects contended state two");
      __CPROVER_assert(first != 0, "futex wait lock pointer present");
      uint32_t* lock = (uint32_t*)zom_cbmc_fs_pointer_from_bits(first);
      zom_cbmc_fs_futex_wait_calls++;
      if (*lock != 2) { return -ZOM_EAGAIN; }
      __CPROVER_assert(zom_cbmc_fs_allow_futex_wait == 1,
                       "futex wait requires a scenario that models a peer release");
      __zom_cbmc_on_futex_wait(lock);
      __CPROVER_assert(*lock == 0, "futex wait model observes the peer unlock");
      return 0;
    }
    if (second == 129) {
      __CPROVER_assert(third == 1, "futex wake wakes one waiter");
      __CPROVER_assert(first != 0, "futex wake lock pointer present");
      uint32_t* lock = (uint32_t*)zom_cbmc_fs_pointer_from_bits(first);
      zom_cbmc_fs_futex_wake_calls++;
      __CPROVER_assert(*lock == 0, "futex wake runs after the lock word stores zero");
      return 1;
    }
    __CPROVER_assert(0, "unknown futex operation reached the fail-closed stub");
    __CPROVER_assume(0);
    return -1;
  }
  if (number == ZOM_SYS_EXIT_GROUP) {
    zom_cbmc_fs_exit_group_calls++;
    zom_cbmc_fs_exit_group_status = first;
    __CPROVER_assert(first == ZOM_FREESTANDING_ALLOC_ABORT_EXIT_STATUS,
                     "freestanding allocator abort exit status is 70");
    __CPROVER_assert(zom_cbmc_fs_abort_expected == 1, "unexpected freestanding allocator abort");
    __CPROVER_assert(zom_cbmc_fs_expected_abort_message != NULL,
                     "expected freestanding abort message set");
    __CPROVER_assert(zom_cbmc_fs_write_calls >= 1, "abort writes a diagnostic before exit");
    __CPROVER_assert(zom_cbmc_fs_message_matches(zom_cbmc_fs_expected_abort_message),
                     "abort diagnostic matches the expected freestanding message");
    __zom_cbmc_on_exit_group(first);
    __CPROVER_assume(0);
  }
  __CPROVER_assert(0, "unknown syscall number reached the fail-closed stub");
  __CPROVER_assume(0);
}
