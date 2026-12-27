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

// Bounded CBMC harness for the panic record writer and abort path in
// runtime/panic.c. The harness is compiled with ZOM_RUNTIME_HOST_COVERAGE_TEST
// and the CBMC frontend's missing __clang__ macro supplied so the real
// ZOM_FLUSH_HOST_COVERAGE macro calls the stubbed profile writer. TCB
// boundaries: the Linux syscall stub, raw-task thread predicate, profile writer
// stub, and the host coverage flush boundary.

#include <stddef.h>
#include <stdint.h>

#include "runtime/panic.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

static const char kPanicMessage[] = "cbmc bounded panic message";

void __zom_cbmc_on_exit_group(int64_t status) {
  zom_cbmc_exit_hook_calls++;
  __CPROVER_assert(status == 101, "panic exit group status is 101");
  __CPROVER_assert(gPanicLock == 1, "panic lock is held at exit");
  __CPROVER_assert(zom_cbmc_sigprocmask_calls == 1, "SIGPIPE mask blocked once");
  __CPROVER_assert(zom_cbmc_first_write_sequence > zom_cbmc_sigprocmask_sequence,
                   "SIGPROCMASK precedes the first write");
  __CPROVER_assert(zom_cbmc_exit_group_calls == 1, "exit group called once");
  if (zom_cbmc_raw_thread) {
    __CPROVER_assert(zom_cbmc_flush_calls == 0, "raw task skips host coverage flush");
  } else {
    __CPROVER_assert(zom_cbmc_flush_calls == 1, "host coverage flush runs before exit");
  }
  if (zom_cbmc_write_script == 0) {
    __CPROVER_assert(zom_cbmc_write_calls == 1, "full write completes in one call");
    __CPROVER_assert(zom_cbmc_write_total == (int64_t)zom_cbmc_expected_length,
                     "full write length matches the formatted record");
    __CPROVER_assert(zom_cbmc_first_write_byte == 'z', "record starts with zom prefix");
    __CPROVER_assert(zom_cbmc_last_write_byte == '\n', "record ends with newline");
  } else if (zom_cbmc_write_script == 1) {
    __CPROVER_assert(zom_cbmc_write_calls == 2, "EINTR retries the write once");
    __CPROVER_assert(zom_cbmc_write_total == (int64_t)zom_cbmc_expected_length,
                     "EINTR retry writes the full record length");
    __CPROVER_assert(zom_cbmc_last_write_byte == '\n', "EINTR retry ends with newline");
  } else if (zom_cbmc_write_script == 2) {
    __CPROVER_assert(zom_cbmc_write_calls == 2, "partial write loops for the remainder");
    __CPROVER_assert(zom_cbmc_write_total == (int64_t)zom_cbmc_expected_length,
                     "partial write length matches the formatted record");
    __CPROVER_assert(zom_cbmc_first_write_byte == 'z', "partial write starts with zom prefix");
    __CPROVER_assert(zom_cbmc_last_write_byte == '\n', "partial write ends with newline");
  } else {
    __CPROVER_assert(zom_cbmc_write_calls == 1, "write error stops after one call");
    __CPROVER_assert(zom_cbmc_write_total == 0, "write error writes no bytes");
    __CPROVER_assert(zom_cbmc_first_write_byte == -1 && zom_cbmc_last_write_byte == -1,
                     "write error records no bytes");
  }
  ZOM_COVER(zom_cbmc_scenario_tag == 0 &&
            zom_cbmc_write_total == (int64_t)zom_cbmc_expected_length);
  ZOM_COVER(zom_cbmc_scenario_tag == 1 && zom_cbmc_write_calls == 2);
  ZOM_COVER(zom_cbmc_scenario_tag == 2 && zom_cbmc_write_calls == 2 &&
            zom_cbmc_write_total == (int64_t)zom_cbmc_expected_length);
  ZOM_COVER(zom_cbmc_scenario_tag == 3 && zom_cbmc_write_total == 0);
  ZOM_COVER(zom_cbmc_scenario_tag == 4 && zom_cbmc_raw_thread == 1 && zom_cbmc_flush_calls == 0);
  __CPROVER_assume(0);
}

int cbmc_harness(void) {
  int mode;
  __CPROVER_assume(mode >= 0 && mode <= 4);
  ZomPanicInfo info = {0};
  info.kind = ZOM_PANIC_EXPLICIT;
  info.span.file = "x.c";
  info.span.line = 7;
  info.span.column = 3;
  info.message = kPanicMessage;
  zom_cbmc_scenario_tag = mode;
  zom_cbmc_expected_length = 64;
  zom_cbmc_write_script = mode == 1 ? 1 : (mode == 2 ? 2 : (mode == 3 ? 3 : 0));
  zom_cbmc_raw_thread = mode == 4 ? 1 : 0;
  __zom_abort_panic(&info);
  __CPROVER_assert(0, "abort panic must not return");
  return 0;
}
