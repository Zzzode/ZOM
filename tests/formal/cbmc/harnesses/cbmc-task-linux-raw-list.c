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

// Bounded CBMC harness for the Linux raw-task predicate, raw task entry
// registration lifecycle, the multi-node intrusive raw-task list, and the
// managed-allocation rejection diagnostic in runtime/task/task-linux.c. TCB
// boundaries: the Linux syscall stub (gettid, write, and exit_group), the raw
// task lock atomic model, and the bounded diagnostic write script.

#include <stddef.h>
#include <stdint.h>

#include "runtime/task/task-linux.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The Linux raw-task list harness requires ZOM_CBMC_CASE."
#endif

static const char kRejectMessage[] = "zom: managed allocation is unavailable in a raw task\n";

static TaskControlBlock* cbmc_raw_current_task = NULL;
static int64_t cbmc_raw_entry_result = 0;

static int64_t cbmc_raw_entry(int64_t argument) {
  __CPROVER_assert(zomTaskCurrentThreadIsRaw() == 1, "entry observes the raw thread");
  __CPROVER_assert(cbmc_raw_current_task != NULL, "entry has a registered task context");
  if (cbmc_raw_current_task == NULL) {
    __CPROVER_assume(0);
    return 0;
  }
  __CPROVER_assert(gRawTaskHead == &cbmc_raw_current_task->rawRecord,
                   "entry observes the registered raw record at the head");
  __CPROVER_assert(gRawTaskHead->tid == zom_cbmc_task_tid, "raw record stores the registering TID");
  zom_cbmc_task_tid = 0x2222;
  __CPROVER_assert(zomTaskCurrentThreadIsRaw() == 0,
                   "non-matching TID observes the non-raw identity");
  zom_cbmc_task_tid = 0x1111;
  __CPROVER_assert(zomTaskCurrentThreadIsRaw() == 1, "restored TID observes the raw identity");
  cbmc_raw_entry_result = argument;
  return argument;
}

void __zom_cbmc_task_on_futex_wait(int64_t futex_pointer, int32_t observed) {
  (void)futex_pointer;
  (void)observed;
  __CPROVER_assert(0, "raw-task list scenarios must not wait on the task futex");
  __CPROVER_assume(0);
}

void __zom_cbmc_task_on_exit_group(int64_t status) {
#if ZOM_CBMC_CASE == 2 || ZOM_CBMC_CASE == 3
  __CPROVER_assert(status == 70, "raw allocation rejection exits with status 70");
  __CPROVER_assert(zom_cbmc_task_write_calls == 2,
                   "raw allocation rejection writes the diagnostic in two calls");
  __CPROVER_assert(zom_cbmc_task_write_total == (int64_t)(sizeof(kRejectMessage) - 1),
                   "raw allocation rejection writes the full diagnostic");
  __CPROVER_assert(zom_cbmc_task_mmap_calls == 0 && zom_cbmc_task_munmap_calls == 0,
                   "raw allocation rejection performs no mapping syscall");
  __CPROVER_assert(zom_cbmc_task_exit_group_calls == 1, "raw allocation rejection exits once");
#if ZOM_CBMC_CASE == 2
  ZOM_COVER(zom_cbmc_task_write_calls == 2 &&
            zom_cbmc_task_write_total == (int64_t)(sizeof(kRejectMessage) - 1) && status == 70);
#else
  ZOM_COVER(zom_cbmc_task_write_calls == 2 &&
            zom_cbmc_task_write_total == (int64_t)(sizeof(kRejectMessage) - 1) &&
            zom_cbmc_task_mmap_calls == 0 && status == 70);
#endif
#else
  (void)status;
  __CPROVER_assert(0, "unexpected raw-task abort in the lifecycle scenario");
  __CPROVER_assume(0);
#endif
  __CPROVER_assume(0);
}

#if ZOM_CBMC_CASE == 0
int cbmc_task_raw_lifecycle(void) {
  __CPROVER_assert(gRawTaskHead == NULL, "raw task list starts empty");
  const int empty_result = zomTaskCurrentThreadIsRaw();
  __CPROVER_assert(empty_result == 0, "empty raw task list returns zero");
  __CPROVER_assert(zom_cbmc_task_gettid_calls == 0, "empty raw task list fast path skips gettid");
  ZOM_COVER(empty_result == 0 && zom_cbmc_task_gettid_calls == 0);

  int64_t argument;
  _Alignas(16) TaskControlBlock task = {0};
  cbmc_raw_current_task = &task;
  cbmc_raw_entry_result = 0;
  zom_cbmc_task_tid = 0x1111;
  const int64_t result = zomRunRawTask(argument, cbmc_raw_entry, &task);
  __CPROVER_assert(result == argument, "raw task run returns the entry result");
  __CPROVER_assert(cbmc_raw_entry_result == argument,
                   "raw task entry observed the forwarded argument");
  __CPROVER_assert(task.rawRecord.tid == 0x1111, "registered record stores the TID");
  __CPROVER_assert(gRawTaskHead == NULL, "raw task run unregisters the record");
  __CPROVER_assert(gRawTaskLock == 0, "raw task lock is released after unregister");
  __CPROVER_assert(zom_cbmc_task_gettid_calls == 4,
                   "register and three predicate checks perform four gettid calls");
  const int after_unregister = zomTaskCurrentThreadIsRaw();
  __CPROVER_assert(after_unregister == 0, "unregistered thread returns to the non-raw identity");
  __CPROVER_assert(zom_cbmc_task_gettid_calls == 4,
                   "empty fast path after unregister skips gettid");
  ZOM_COVER(result == argument && gRawTaskHead == NULL && gRawTaskLock == 0 &&
            zom_cbmc_task_gettid_calls == 4);
  ZOM_COVER(cbmc_raw_entry_result == argument && task.rawRecord.tid == 0x1111 &&
            after_unregister == 0);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_task_raw_list_integrity(void) {
  _Alignas(16) TaskControlBlock first = {0};
  _Alignas(16) TaskControlBlock second = {0};
  _Alignas(16) TaskControlBlock third = {0};
  RawTaskRecord* const first_record = &first.rawRecord;
  RawTaskRecord* const second_record = &second.rawRecord;
  RawTaskRecord* const third_record = &third.rawRecord;

  zom_cbmc_task_tid = 100;
  rawTaskRegister(first_record);
  __CPROVER_assert(gRawTaskLock == 0 && gRawTaskHead == first_record,
                   "first register pushes the head");
  __CPROVER_assert(first_record->tid == 100 && first_record->next == NULL,
                   "first record stores its TID and terminates the list");
  zom_cbmc_task_tid = 200;
  rawTaskRegister(second_record);
  __CPROVER_assert(gRawTaskHead == second_record && second_record->next == first_record &&
                       first_record->next == NULL,
                   "second register prepends before the first record");
  __CPROVER_assert(second_record->tid == 200 && first_record->tid == 100,
                   "second record stores its TID");
  zom_cbmc_task_tid = 300;
  rawTaskRegister(third_record);
  __CPROVER_assert(gRawTaskHead == third_record && third_record->next == second_record &&
                       second_record->next == first_record && first_record->next == NULL,
                   "third register builds the exact three-node chain");
  __CPROVER_assert(
      third_record->tid == 300 && second_record->tid == 200 && first_record->tid == 100,
      "three-node chain stores each registering TID");
  ZOM_COVER(gRawTaskHead == third_record && third_record->next == second_record &&
            second_record->next == first_record && first_record->next == NULL);

  zom_cbmc_task_tid = 200;
  __CPROVER_assert(zomTaskCurrentThreadIsRaw() == 1, "middle node TID observes the raw identity");
  zom_cbmc_task_tid = 999;
  __CPROVER_assert(zomTaskCurrentThreadIsRaw() == 0, "unknown TID observes the non-raw identity");
  ZOM_COVER(zom_cbmc_task_gettid_calls == 5);

  rawTaskUnregister(second_record);
  __CPROVER_assert(gRawTaskLock == 0, "non-head unregister releases the lock");
  __CPROVER_assert(gRawTaskHead == third_record && third_record->next == first_record &&
                       first_record->next == NULL,
                   "non-head unregister splices out only the middle node");
  __CPROVER_assert(gRawTaskHead != second_record && third_record->next != second_record &&
                       first_record->next != second_record,
                   "non-head unregister leaves no dangling reachable pointer");
  ZOM_COVER(gRawTaskHead == third_record && third_record->next == first_record &&
            first_record->next == NULL);
  zom_cbmc_task_tid = 200;
  __CPROVER_assert(zomTaskCurrentThreadIsRaw() == 0,
                   "removed middle TID no longer observes the raw identity");

  rawTaskUnregister(third_record);
  __CPROVER_assert(gRawTaskLock == 0 && gRawTaskHead == first_record && first_record->next == NULL,
                   "head unregister advances the head to the remaining node");
  ZOM_COVER(gRawTaskHead == first_record && first_record->next == NULL);

  rawTaskUnregister(first_record);
  __CPROVER_assert(gRawTaskLock == 0 && gRawTaskHead == NULL,
                   "final head unregister leaves the list empty");
  ZOM_COVER(gRawTaskHead == NULL && gRawTaskLock == 0);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 2
int cbmc_task_reject_raw_eintr(void) {
  zom_cbmc_task_write_script = 1;
  zom_cbmc_task_abort_expected = 1;
  zom_cbmc_task_expected_abort_message = kRejectMessage;
  zomTaskRejectRawAllocation();
  __CPROVER_assert(0, "raw allocation rejection must exit");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 3
int cbmc_task_reject_raw_partial(void) {
  zom_cbmc_task_write_script = 2;
  zom_cbmc_task_abort_expected = 1;
  zom_cbmc_task_expected_abort_message = kRejectMessage;
  zomTaskRejectRawAllocation();
  __CPROVER_assert(0, "raw allocation rejection must exit");
  return 0;
}
#endif
