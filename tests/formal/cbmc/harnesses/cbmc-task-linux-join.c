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

// Bounded CBMC harness for the Linux raw-clone task join path in
// runtime/task/task-linux.c. TCB boundaries: the Linux syscall stub, the
// bounded task mapping pool, the futex join wait model with EAGAIN and EINTR
// retries and a modeled child wake, and the unmap poison that observes result
// reads that occur after munmap.

#include <stddef.h>
#include <stdint.h>

#include "runtime/task/task-linux.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The Linux task join harness requires ZOM_CBMC_CASE."
#endif

static const char kJoinMessage[] = "zom: task join failed\n";

static TaskControlBlock* cbmc_join_task = NULL;
static int64_t cbmc_join_expected_result = 0;

static int64_t cbmc_join_entry(int64_t argument) { return argument; }

void __zom_cbmc_task_on_futex_wait(int64_t futex_pointer, int32_t observed) {
#if ZOM_CBMC_CASE == 1
  __CPROVER_assert(cbmc_join_task != NULL, "join futex wait has a task context");
  if (cbmc_join_task == NULL) {
    __CPROVER_assume(0);
    return;
  }
  __CPROVER_assert(futex_pointer == (int64_t)(intptr_t)&cbmc_join_task->childTid,
                   "futex wait targets the child TID word");
  __CPROVER_assert(observed == 4321, "futex wait observes the kernel TID");
  __CPROVER_assert(zom_cbmc_task_futex_wait_calls == 3,
                   "modeled child wake runs on the third wait");
  __CPROVER_assert(cbmc_join_task->childTid == 4321, "child TID is still set before the wake");
  cbmc_join_task->result = cbmc_join_expected_result;
  __atomic_store_n(&cbmc_join_task->childTid, 0, __ATOMIC_RELEASE);
  __CPROVER_assert(cbmc_join_task->childTid == 0, "modeled child wake clears the child TID");
#else
  (void)futex_pointer;
  (void)observed;
  __CPROVER_assert(0, "non-retry join scenario must not block on the futex");
  __CPROVER_assume(0);
#endif
}

void __zom_cbmc_task_on_exit_group(int64_t status) {
#if ZOM_CBMC_CASE == 2
  __CPROVER_assert(status == 70, "fatal futex error exits with status 70");
  __CPROVER_assert(zom_cbmc_task_futex_wait_calls == 1,
                   "fatal futex error observes one wait attempt");
  __CPROVER_assert(zom_cbmc_task_last_futex_observed == 4321,
                   "fatal futex error waits on the kernel TID");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 0,
                   "fatal futex error never unmaps the task mapping");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 1, "fatal futex error leaves the mapping live");
  __CPROVER_assert(zom_cbmc_task_unmap_poisoned == 0,
                   "fatal futex error does not poison the mapping");
  __CPROVER_assert(zom_cbmc_task_write_calls == 1,
                   "fatal futex error writes the join diagnostic once");
  __CPROVER_assert(zom_cbmc_task_write_total == (int64_t)(sizeof(kJoinMessage) - 1),
                   "fatal futex error writes the full join diagnostic");
  __CPROVER_assert(cbmc_join_task->childTid == 4321,
                   "fatal futex error leaves the child TID untouched");
  __CPROVER_assert(cbmc_join_task->result == cbmc_join_expected_result,
                   "fatal futex error leaves the published result untouched");
  ZOM_COVER(zom_cbmc_task_futex_wait_calls == 1 && zom_cbmc_task_munmap_calls == 0 &&
            zom_cbmc_task_live_mappings == 1 && status == 70);
#elif ZOM_CBMC_CASE == 3
  __CPROVER_assert(status == 70, "munmap failure exits with status 70");
  __CPROVER_assert(zom_cbmc_task_futex_wait_calls == 0, "munmap failure join does not block");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 1, "munmap failure attempts unmapping once");
  __CPROVER_assert(zom_cbmc_task_munmap_fail_calls == 1, "munmap failure observes the error");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 1, "munmap failure keeps the mapping live");
  __CPROVER_assert(zom_cbmc_task_unmap_poisoned == 0, "munmap failure does not poison the mapping");
  __CPROVER_assert(zom_cbmc_task_last_munmap_pointer == zom_cbmc_task_last_mmap_pointer,
                   "munmap failure unmaps the mapped base");
  __CPROVER_assert(zom_cbmc_task_last_munmap_length == kTaskMappingSize,
                   "munmap failure unmaps the full mapping");
  __CPROVER_assert(zom_cbmc_task_write_calls == 1,
                   "munmap failure writes the join diagnostic once");
  __CPROVER_assert(zom_cbmc_task_write_total == (int64_t)(sizeof(kJoinMessage) - 1),
                   "munmap failure writes the full join diagnostic");
  __CPROVER_assert(cbmc_join_task->result == cbmc_join_expected_result,
                   "munmap failure keeps the published result intact");
  ZOM_COVER(zom_cbmc_task_munmap_calls == 1 && zom_cbmc_task_munmap_fail_calls == 1 &&
            zom_cbmc_task_live_mappings == 1 && status == 70);
#else
  (void)status;
  __CPROVER_assert(0, "unexpected join abort in the success scenario");
  __CPROVER_assume(0);
#endif
  __CPROVER_assume(0);
}

#if ZOM_CBMC_CASE == 0
int cbmc_task_join_immediate(void) {
  const int64_t handle = __zom_task_spawn(cbmc_join_entry, INT64_C(0x55));
  __CPROVER_assert(handle != 0, "spawn returns a task handle");
  TaskControlBlock* const task = (TaskControlBlock*)(intptr_t)handle;
  int64_t expected;
  task->childTid = 0;
  task->result = expected;
  const int64_t joined = __zom_task_join(handle);
  __CPROVER_assert(joined == expected, "join returns the result captured before unmapping");
  __CPROVER_assert(zom_cbmc_task_futex_wait_calls == 0, "immediate join skips the futex wait");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 1, "immediate join unmaps the task mapping once");
  __CPROVER_assert(zom_cbmc_task_munmap_fail_calls == 0, "immediate join unmaps cleanly");
  __CPROVER_assert(zom_cbmc_task_last_munmap_pointer == zom_cbmc_task_last_mmap_pointer,
                   "immediate join unmaps the mapped base");
  __CPROVER_assert(zom_cbmc_task_last_munmap_length == kTaskMappingSize,
                   "immediate join unmaps the full mapping");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 0, "immediate join releases the bounded mapping");
  __CPROVER_assert(zom_cbmc_task_unmap_poisoned == 1,
                   "immediate join observes the unmap poison contract");
  __CPROVER_assert(zom_cbmc_task_clone_calls == 1, "join spawn path clones once");
  __CPROVER_assert(zom_cbmc_task_exit_group_calls == 0, "immediate join does not abort");
  ZOM_COVER(joined == expected && zom_cbmc_task_futex_wait_calls == 0 &&
            zom_cbmc_task_unmap_poisoned == 1 && zom_cbmc_task_live_mappings == 0);
  ZOM_COVER(zom_cbmc_task_munmap_calls == 1 &&
            zom_cbmc_task_last_munmap_pointer == zom_cbmc_task_last_mmap_pointer &&
            zom_cbmc_task_last_munmap_length == kTaskMappingSize);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_task_join_contended_retry(void) {
  const int64_t handle = __zom_task_spawn(cbmc_join_entry, INT64_C(0x66));
  __CPROVER_assert(handle != 0, "spawn returns a task handle");
  TaskControlBlock* const task = (TaskControlBlock*)(intptr_t)handle;
  cbmc_join_task = task;
  int64_t expected;
  cbmc_join_expected_result = expected;
  task->childTid = 4321;
  task->result = 0;
  zom_cbmc_task_futex_eagain_pending = 1;
  zom_cbmc_task_futex_eintr_pending = 1;
  zom_cbmc_task_futex_wake = 1;
  const int64_t joined = __zom_task_join(handle);
  __CPROVER_assert(joined == expected, "retried join returns the child result read before unmap");
  __CPROVER_assert(zom_cbmc_task_futex_wait_calls == 3,
                   "join retries EAGAIN and EINTR before the child wake");
  __CPROVER_assert(zom_cbmc_task_futex_eagain_pending == 0, "join consumed the EAGAIN retry");
  __CPROVER_assert(zom_cbmc_task_futex_eintr_pending == 0, "join consumed the EINTR retry");
  __CPROVER_assert(zom_cbmc_task_last_futex_pointer == (int64_t)(intptr_t)&task->childTid,
                   "join waits on the child TID word");
  __CPROVER_assert(zom_cbmc_task_last_futex_observed == 4321,
                   "join passes the observed child TID to futex wait");
  __CPROVER_assert(zom_cbmc_task_futex_wake == 1, "join observed the modeled child wake");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 1, "retried join unmaps the task mapping once");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 0, "retried join releases the bounded mapping");
  __CPROVER_assert(zom_cbmc_task_unmap_poisoned == 1,
                   "retried join observes the unmap poison contract");
  __CPROVER_assert(zom_cbmc_task_exit_group_calls == 0, "retried join does not abort");
  ZOM_COVER(joined == expected && zom_cbmc_task_futex_wait_calls == 3 &&
            zom_cbmc_task_futex_eagain_pending == 0 && zom_cbmc_task_futex_eintr_pending == 0);
  ZOM_COVER(joined == expected && zom_cbmc_task_unmap_poisoned == 1 &&
            zom_cbmc_task_munmap_calls == 1 && zom_cbmc_task_live_mappings == 0);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 2
int cbmc_task_join_fatal_futex_error(void) {
  const int64_t handle = __zom_task_spawn(cbmc_join_entry, INT64_C(0x77));
  TaskControlBlock* const task = (TaskControlBlock*)(intptr_t)handle;
  cbmc_join_task = task;
  int64_t expected;
  cbmc_join_expected_result = expected;
  task->childTid = 4321;
  task->result = expected;
  zom_cbmc_task_futex_fatal = 1;
  zom_cbmc_task_abort_expected = 1;
  zom_cbmc_task_expected_abort_message = kJoinMessage;
  const int64_t joined = __zom_task_join(handle);
  (void)joined;
  __CPROVER_assert(0, "fatal futex error must abort join");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 3
int cbmc_task_join_munmap_fail(void) {
  const int64_t handle = __zom_task_spawn(cbmc_join_entry, INT64_C(0x88));
  TaskControlBlock* const task = (TaskControlBlock*)(intptr_t)handle;
  cbmc_join_task = task;
  int64_t expected;
  cbmc_join_expected_result = expected;
  task->childTid = 0;
  task->result = expected;
  zom_cbmc_task_munmap_fail = 1;
  zom_cbmc_task_abort_expected = 1;
  zom_cbmc_task_expected_abort_message = kJoinMessage;
  const int64_t joined = __zom_task_join(handle);
  (void)joined;
  __CPROVER_assert(0, "munmap failure must abort join");
  return 0;
}
#endif
