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

#include "runtime/syscall/syscall.h"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

int zom_cbmc_write_calls = 0;
int64_t zom_cbmc_write_total = 0;
int zom_cbmc_sigprocmask_calls = 0;
int64_t zom_cbmc_exit_group_calls = 0;
int64_t zom_cbmc_exit_group_status = -1;
int zom_cbmc_write_script = 0;
int zom_cbmc_first_write_byte = -1;
int zom_cbmc_last_write_byte = -1;
int64_t zom_cbmc_sequence = 0;
int64_t zom_cbmc_sigprocmask_sequence = 0;
int64_t zom_cbmc_first_write_sequence = 0;
static int zom_cbmc_partial_taken = 0;

static uintptr_t zom_cbmc_pointer_bits(int64_t value) {
  union {
    int64_t signed_bits;
    uintptr_t pointer_bits;
  } view;
  view.signed_bits = value;
  return view.pointer_bits;
}

// TCB boundary: the Linux raw syscall ABI is replaced by an explicit decision
// table. Every recognized syscall validates its arguments and records ordered
// observations; an unrecognized syscall fails closed.
int64_t __zom_cbmc_syscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                            int64_t fourth, int64_t fifth, int64_t sixth) {
  (void)fifth;
  (void)sixth;
  if (number == ZOM_SYS_WRITE) {
    const int64_t fd = first;
    const int64_t address = second;
    const int64_t count = third;
    zom_cbmc_write_calls++;
    if (zom_cbmc_write_calls == 1) { zom_cbmc_first_write_sequence = ++zom_cbmc_sequence; }
    __CPROVER_assert(fd == 2, "panic writes to stderr");
    __CPROVER_assert(address != 0, "panic write buffer present");
    __CPROVER_assert(count > 0 && count <= 8192, "panic write count bounded");
    const unsigned char* data = (const unsigned char*)zom_cbmc_pointer_bits(address);
    if (zom_cbmc_write_script == 1 && zom_cbmc_write_calls == 1) { return -ZOM_EINTR; }
    if (zom_cbmc_write_script == 2 && !zom_cbmc_partial_taken && count > 1) {
      zom_cbmc_partial_taken = 1;
      const int64_t partial = count / 2;
      zom_cbmc_write_total += partial;
      if (zom_cbmc_first_write_byte < 0) { zom_cbmc_first_write_byte = data[0]; }
      zom_cbmc_last_write_byte = data[partial - 1];
      return partial;
    }
    if (zom_cbmc_write_script == 3) { return -1; }
    if (zom_cbmc_first_write_byte < 0) { zom_cbmc_first_write_byte = data[0]; }
    zom_cbmc_last_write_byte = data[count - 1];
    zom_cbmc_write_total += count;
    return count;
  }
  if (number == ZOM_SYS_SIGPROCMASK) {
    zom_cbmc_sigprocmask_calls++;
    zom_cbmc_sigprocmask_sequence = ++zom_cbmc_sequence;
    __CPROVER_assert(first == 0, "SIGPROCMASK uses SIG_BLOCK");
    __CPROVER_assert(fourth == 8, "SIGPROCMASK sigsetsize is eight");
    __CPROVER_assert(second != 0, "SIGPROCMASK set pointer present");
    __CPROVER_assert(third == 0, "SIGPROCMASK oldset is null");
    const uint64_t mask = *(const uint64_t*)zom_cbmc_pointer_bits(second);
    __CPROVER_assert((mask & ((uint64_t)1 << 12)) != 0, "SIGPIPE bit set");
    return 0;
  }
  if (number == ZOM_SYS_EXIT_GROUP) {
    zom_cbmc_exit_group_calls++;
    zom_cbmc_exit_group_status = first;
    zom_cbmc_sequence++;
    __zom_cbmc_on_exit_group(first);
    __CPROVER_assume(0);
  }
  __CPROVER_assert(0, "unknown syscall number reached the fail-closed stub");
  __CPROVER_assume(0);
}
