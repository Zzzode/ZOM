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

#include <stddef.h>
#include <stdint.h>

#include "runtime/syscall/syscall.h"
#include "runtime/task/task.h"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

enum {
  ZOM_CBMC_TASK_MAPPING_BYTES = ZOM_FORMAL_CBMC_TASK_MAPPING_SIZE,
  ZOM_CBMC_TASK_GUARD_BYTES = ZOM_FORMAL_CBMC_TASK_GUARD_SIZE,
  ZOM_CBMC_TASK_BASE_OFFSET = 16,
  ZOM_CBMC_TASK_TCB_BYTES = 48,
  ZOM_CBMC_TASK_FRAME_BYTES = 16,
  ZOM_CBMC_TASK_TAIL_BYTES = ZOM_CBMC_TASK_TCB_BYTES + ZOM_CBMC_TASK_FRAME_BYTES,
  ZOM_CBMC_TASK_CLONE_FLAGS = 0x01250F00,
  ZOM_CBMC_TASK_MESSAGE_LIMIT = 64,
  ZOM_CBMC_TASK_FUTEX_INVALID = 22,
  ZOM_CBMC_TASK_WRITE_FAILURE = 1,
};

int zom_cbmc_task_mmap_calls = 0;
int zom_cbmc_task_mmap_fail_calls = 0;
int zom_cbmc_task_mprotect_calls = 0;
int zom_cbmc_task_mprotect_fail_calls = 0;
int64_t zom_cbmc_task_last_mmap_length = 0;
int64_t zom_cbmc_task_last_mmap_pointer = 0;
int64_t zom_cbmc_task_last_mprotect_pointer = 0;
int64_t zom_cbmc_task_last_mprotect_length = 0;
int64_t zom_cbmc_task_last_mprotect_protection = 0;
int zom_cbmc_task_munmap_calls = 0;
int zom_cbmc_task_munmap_fail_calls = 0;
int64_t zom_cbmc_task_last_munmap_pointer = 0;
int64_t zom_cbmc_task_last_munmap_length = 0;
int zom_cbmc_task_live_mappings = 0;
int zom_cbmc_task_unmap_poisoned = 0;
int zom_cbmc_task_mmap_fail = 0;
int zom_cbmc_task_mprotect_fail = 0;
int zom_cbmc_task_munmap_fail = 0;
int zom_cbmc_task_clone_calls = 0;
int zom_cbmc_task_clone_fail = 0;
int64_t zom_cbmc_task_clone_flags = 0;
ZomTaskEntryThunk zom_cbmc_task_clone_entry = NULL;
int64_t zom_cbmc_task_clone_argument = 0;
int64_t zom_cbmc_task_clone_stack = 0;
int64_t zom_cbmc_task_clone_child_tid_pointer = 0;
int32_t zom_cbmc_task_clone_child_tid_value = 0;
int zom_cbmc_task_gettid_calls = 0;
int32_t zom_cbmc_task_tid = 0;
int zom_cbmc_task_futex_wait_calls = 0;
int64_t zom_cbmc_task_last_futex_pointer = 0;
int32_t zom_cbmc_task_last_futex_observed = 0;
int zom_cbmc_task_futex_eagain_pending = 0;
int zom_cbmc_task_futex_eintr_pending = 0;
int zom_cbmc_task_futex_fatal = 0;
int zom_cbmc_task_futex_wake = 0;
int zom_cbmc_task_write_calls = 0;
int64_t zom_cbmc_task_write_total = 0;
int64_t zom_cbmc_task_write_start_pointer = 0;
int zom_cbmc_task_write_script = 0;
int zom_cbmc_task_exit_group_calls = 0;
int64_t zom_cbmc_task_exit_group_status = -1;
int zom_cbmc_task_abort_expected = 0;
const char* zom_cbmc_task_expected_abort_message = NULL;

// The mapping base sits 16 bytes into the storage object so its
// pointer-to-integer cast has a nonzero object offset. CBMC 6.11 simplifies
// signed comparisons of offset-zero pointer casts incorrectly. The bounded
// mapping size is declared through ZOM_FORMAL_CBMC_TASK_MAPPING_SIZE.
static _Alignas(4096) unsigned char zom_cbmc_task_mapping_storage[ZOM_CBMC_TASK_MAPPING_BYTES +
                                                                  ZOM_CBMC_TASK_BASE_OFFSET];
static int zom_cbmc_task_mapping_mapped = 0;
static int zom_cbmc_task_partial_taken = 0;

typedef struct TaskStartFrame {
  ZomTaskEntryThunk entry;
  int64_t argument;
} TaskStartFrame;

static void* zom_cbmc_task_pointer_from_bits(int64_t value) { return (void*)(intptr_t)value; }

static int64_t zom_cbmc_task_pointer_to_bits(const void* pointer) {
  return (int64_t)(intptr_t)pointer;
}

static unsigned char* zom_cbmc_task_mapping_base(void) {
  return zom_cbmc_task_mapping_storage + ZOM_CBMC_TASK_BASE_OFFSET;
}

static int zom_cbmc_task_message_matches(const char* expected) {
  if (expected == NULL || zom_cbmc_task_write_start_pointer == 0) { return 0; }
  if (zom_cbmc_task_write_total <= 0 || zom_cbmc_task_write_total > ZOM_CBMC_TASK_MESSAGE_LIMIT) {
    return 0;
  }
  const char* const text =
      (const char*)zom_cbmc_task_pointer_from_bits(zom_cbmc_task_write_start_pointer);
  for (int64_t index = 0; index < ZOM_CBMC_TASK_MESSAGE_LIMIT; ++index) {
    if (index == zom_cbmc_task_write_total) { return expected[index] == '\0'; }
    if (expected[index] == '\0') { return 0; }
    if (expected[index] != text[index]) { return 0; }
  }
  return 0;
}

// TCB boundary: the Linux raw syscall ABI is replaced by an explicit decision
// table for write, mmap, mprotect, munmap, gettid, futex, and exit_group. The
// single bounded mapping slot models the bounded 256-byte task mapping with
// its 64-byte guard derived through the CBMC test macros from the production
// 256 KiB mapping and 4 KiB guard; futex wait models EAGAIN and EINTR retries
// and a child wake; every unrecognized syscall fails closed.
int64_t __zom_cbmc_syscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                            int64_t fourth, int64_t fifth, int64_t sixth) {
  if (number == ZOM_SYS_WRITE) {
    zom_cbmc_task_write_calls++;
    __CPROVER_assert(first == 2, "task abort writes to stderr");
    __CPROVER_assert(second != 0, "task abort buffer present");
    __CPROVER_assert(third > 0 && third <= ZOM_CBMC_TASK_MESSAGE_LIMIT,
                     "task abort write length bounded");
    if (first != 2 || second == 0 || third <= 0 || third > ZOM_CBMC_TASK_MESSAGE_LIMIT) {
      __CPROVER_assume(0);
      return -ZOM_CBMC_TASK_WRITE_FAILURE;
    }
    if (zom_cbmc_task_write_script == 1 && zom_cbmc_task_write_calls == 1) { return -ZOM_EINTR; }
    if (zom_cbmc_task_write_script == 3) { return -ZOM_CBMC_TASK_WRITE_FAILURE; }
    int64_t accepted = third;
    if (zom_cbmc_task_write_script == 2 && !zom_cbmc_task_partial_taken && third > 1) {
      zom_cbmc_task_partial_taken = 1;
      accepted = third / 2;
    }
    if (zom_cbmc_task_write_total == 0) { zom_cbmc_task_write_start_pointer = second; }
    __CPROVER_assert(second == zom_cbmc_task_write_start_pointer + zom_cbmc_task_write_total,
                     "task abort write continues at the next message byte");
    if (second != zom_cbmc_task_write_start_pointer + zom_cbmc_task_write_total) {
      __CPROVER_assume(0);
      return -ZOM_CBMC_TASK_WRITE_FAILURE;
    }
    zom_cbmc_task_write_total += accepted;
    return accepted;
  }
  if (number == ZOM_SYS_MMAP) {
    zom_cbmc_task_mmap_calls++;
    __CPROVER_assert(first == 0, "task mmap address hint is null");
    __CPROVER_assert(second == ZOM_CBMC_TASK_MAPPING_BYTES,
                     "task mmap length is the bounded 256-byte mapping");
    __CPROVER_assert(third == 0, "task mmap protection is none");
    __CPROVER_assert(fourth == 0x22, "task mmap flags are private and anonymous");
    __CPROVER_assert(fifth == -1, "task mmap file descriptor is minus one");
    __CPROVER_assert(sixth == 0, "task mmap offset is zero");
    zom_cbmc_task_last_mmap_length = second;
    if (first != 0 || second != ZOM_CBMC_TASK_MAPPING_BYTES || third != 0 || fourth != 0x22 ||
        fifth != -1 || sixth != 0) {
      __CPROVER_assume(0);
      return -12;
    }
    if (zom_cbmc_task_mmap_fail) {
      zom_cbmc_task_mmap_fail_calls++;
      zom_cbmc_task_last_mmap_pointer = 0;
      return -12;
    }
    __CPROVER_assert(zom_cbmc_task_mapping_mapped == 0, "bounded task mapping slot is free");
    if (zom_cbmc_task_mapping_mapped != 0) {
      __CPROVER_assume(0);
      return -12;
    }
    zom_cbmc_task_mapping_mapped = 1;
    zom_cbmc_task_live_mappings++;
    zom_cbmc_task_last_mmap_pointer = zom_cbmc_task_pointer_to_bits(zom_cbmc_task_mapping_base());
    return zom_cbmc_task_last_mmap_pointer;
  }
  if (number == ZOM_SYS_MPROTECT) {
    zom_cbmc_task_mprotect_calls++;
    zom_cbmc_task_last_mprotect_pointer = first;
    zom_cbmc_task_last_mprotect_length = second;
    zom_cbmc_task_last_mprotect_protection = third;
    __CPROVER_assert(first != 0, "task mprotect pointer is non-null");
    __CPROVER_assert(second > 0, "task mprotect length is positive");
    __CPROVER_assert(third == 3, "task mprotect protection is read and write");
    const int matched =
        zom_cbmc_task_mapping_mapped == 1 &&
        first == zom_cbmc_task_pointer_to_bits(zom_cbmc_task_mapping_base()) +
                     ZOM_CBMC_TASK_GUARD_BYTES &&
        second == (int64_t)(ZOM_CBMC_TASK_MAPPING_BYTES - ZOM_CBMC_TASK_GUARD_BYTES) && third == 3;
    __CPROVER_assert(matched, "task mprotect range matches a live mapping guard split");
    if (!matched) {
      __CPROVER_assume(0);
      return -1;
    }
    if (zom_cbmc_task_mprotect_fail) {
      zom_cbmc_task_mprotect_fail_calls++;
      return -1;
    }
    return 0;
  }
  if (number == ZOM_SYS_MUNMAP) {
    zom_cbmc_task_munmap_calls++;
    zom_cbmc_task_last_munmap_pointer = first;
    zom_cbmc_task_last_munmap_length = second;
    __CPROVER_assert(first != 0, "task munmap pointer is non-null");
    __CPROVER_assert(second > 0, "task munmap length is positive");
    __CPROVER_assert(third == 0, "task munmap third argument is zero");
    const int matched = zom_cbmc_task_mapping_mapped == 1 &&
                        first == zom_cbmc_task_pointer_to_bits(zom_cbmc_task_mapping_base()) &&
                        second == (int64_t)ZOM_CBMC_TASK_MAPPING_BYTES && third == 0;
    __CPROVER_assert(matched, "task munmap matches the live bounded mapping exactly");
    if (!matched) {
      __CPROVER_assume(0);
      return -1;
    }
    if (zom_cbmc_task_munmap_fail) {
      zom_cbmc_task_munmap_fail_calls++;
      return -1;
    }
    zom_cbmc_task_mapping_mapped = 0;
    zom_cbmc_task_live_mappings--;
    uint64_t* const tail = (uint64_t*)(zom_cbmc_task_mapping_base() + ZOM_CBMC_TASK_MAPPING_BYTES -
                                       ZOM_CBMC_TASK_TAIL_BYTES);
    const uint64_t poison = UINT64_C(0xA5A5A5A5A5A5A5A5);
    tail[0] = poison;
    tail[1] = poison;
    tail[2] = poison;
    tail[3] = poison;
    tail[4] = poison;
    tail[5] = poison;
    tail[6] = poison;
    tail[7] = poison;
    zom_cbmc_task_unmap_poisoned = 1;
    return 0;
  }
  if (number == ZOM_SYS_GETTID) {
    zom_cbmc_task_gettid_calls++;
    return (int64_t)zom_cbmc_task_tid;
  }
  if (number == ZOM_SYS_FUTEX) {
    __CPROVER_assert(first != 0, "task futex wait pointer is non-null");
    __CPROVER_assert(second == 0, "task futex wait uses the shared queue");
    __CPROVER_assert(fourth == 0 && fifth == 0 && sixth == 0,
                     "task futex wait trailing arguments are zero");
    if (first == 0 || second != 0 || fourth != 0 || fifth != 0 || sixth != 0) {
      __CPROVER_assume(0);
      return -1;
    }
    int32_t* const word = (int32_t*)zom_cbmc_task_pointer_from_bits(first);
    zom_cbmc_task_futex_wait_calls++;
    zom_cbmc_task_last_futex_pointer = first;
    zom_cbmc_task_last_futex_observed = (int32_t)third;
    __CPROVER_assert(*word == (int32_t)third, "task futex wait observes the loaded child TID");
    if (*word != (int32_t)third) {
      __CPROVER_assume(0);
      return -1;
    }
    if (zom_cbmc_task_futex_fatal) { return -ZOM_CBMC_TASK_FUTEX_INVALID; }
    if (zom_cbmc_task_futex_eagain_pending > 0) {
      zom_cbmc_task_futex_eagain_pending--;
      return -ZOM_EAGAIN;
    }
    if (zom_cbmc_task_futex_eintr_pending > 0) {
      zom_cbmc_task_futex_eintr_pending--;
      return -ZOM_EINTR;
    }
    __CPROVER_assert(zom_cbmc_task_futex_wake == 1,
                     "task futex wait requires a scenario that models a child wake");
    if (zom_cbmc_task_futex_wake != 1) {
      __CPROVER_assume(0);
      return -1;
    }
    __zom_cbmc_task_on_futex_wait(first, (int32_t)third);
    __CPROVER_assert(*word == 0, "modeled child wake clears the child TID");
    return 0;
  }
  if (number == ZOM_SYS_EXIT_GROUP) {
    zom_cbmc_task_exit_group_calls++;
    zom_cbmc_task_exit_group_status = first;
    __CPROVER_assert(first == ZOM_TASK_SPAWN_ABORT_EXIT_STATUS, "task abort exit status is 70");
    __CPROVER_assert(zom_cbmc_task_abort_expected == 1, "unexpected task abort");
    __CPROVER_assert(zom_cbmc_task_expected_abort_message != NULL,
                     "expected task abort message set");
    __CPROVER_assert(zom_cbmc_task_write_calls >= 1, "task abort writes a diagnostic before exit");
    __CPROVER_assert(zom_cbmc_task_message_matches(zom_cbmc_task_expected_abort_message),
                     "task abort diagnostic matches the expected message");
    __zom_cbmc_task_on_exit_group(first);
    __CPROVER_assume(0);
  }
  __CPROVER_assert(0, "unknown syscall number reached the fail-closed task stub");
  __CPROVER_assume(0);
  return -1;
}

// TCB boundary: the assembly trampoline's parent-side clone syscall is modeled
// by a contract check over the exact clone flag set, the 16-byte start frame
// alignment, the frame/TCB adjacency, and the child TID sentinel. The child
// trampoline instructions and the mfence/dmb ish barriers are declared TCB.
int64_t zomCloneTask(int64_t flags, TaskStartFrame* stack, int32_t* childTid) {
  zom_cbmc_task_clone_calls++;
  zom_cbmc_task_clone_flags = flags;
  zom_cbmc_task_clone_stack = zom_cbmc_task_pointer_to_bits(stack);
  zom_cbmc_task_clone_child_tid_pointer = zom_cbmc_task_pointer_to_bits(childTid);
  __CPROVER_assert(flags == ZOM_CBMC_TASK_CLONE_FLAGS, "task clone uses the exact clone flag set");
  __CPROVER_assert(stack != NULL, "task clone start frame present");
  __CPROVER_assert(childTid != NULL, "task clone child TID pointer present");
  if (flags != ZOM_CBMC_TASK_CLONE_FLAGS || stack == NULL || childTid == NULL) {
    __CPROVER_assume(0);
    return -1;
  }
  __CPROVER_assert(((uintptr_t)stack & (uintptr_t)15) == 0,
                   "task clone start frame is 16-byte aligned");
  __CPROVER_assert((char*)childTid == (char*)stack + ZOM_CBMC_TASK_FRAME_BYTES,
                   "task clone start frame sits immediately before the TCB");
  const int matched =
      zom_cbmc_task_mapping_mapped == 1 &&
      stack == (TaskStartFrame*)(zom_cbmc_task_mapping_base() + ZOM_CBMC_TASK_MAPPING_BYTES -
                                 ZOM_CBMC_TASK_TAIL_BYTES) &&
      (char*)childTid == (char*)stack + ZOM_CBMC_TASK_FRAME_BYTES;
  __CPROVER_assert(matched, "task clone start frame sits at the top of a live task mapping");
  if (!matched || ((uintptr_t)stack & (uintptr_t)15) != 0) {
    __CPROVER_assume(0);
    return -1;
  }
  __CPROVER_assert(*childTid == -1, "task clone observes the child TID sentinel");
  if (*childTid != -1) {
    __CPROVER_assume(0);
    return -1;
  }
  zom_cbmc_task_clone_entry = stack->entry;
  zom_cbmc_task_clone_argument = stack->argument;
  zom_cbmc_task_clone_child_tid_value = *childTid;
  if (zom_cbmc_task_clone_fail) { return -1; }
  return 0;
}
