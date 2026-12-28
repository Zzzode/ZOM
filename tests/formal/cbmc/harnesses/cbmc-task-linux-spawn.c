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

// Bounded CBMC harness for the Linux raw-clone task spawn path in
// runtime/task/task-linux.c. TCB boundaries: the Linux syscall stub, the
// bounded 256-byte task mapping with its 64-byte guard derived through the
// CBMC test macros from the production 256 KiB mapping and 4 KiB guard, and
// the trampoline-linux.S clone ABI contract modeled by the clone stub.

#include <stddef.h>
#include <stdint.h>

#include "runtime/task/task-linux.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The Linux task spawn harness requires ZOM_CBMC_CASE."
#endif

_Static_assert(sizeof(TaskControlBlock) == 48,
               "TaskControlBlock size must match trampoline-linux.S offsets");
_Static_assert(sizeof(TaskControlBlock) % 16 == 0, "TCB boundary alignment");
_Static_assert(offsetof(TaskControlBlock, childTid) == 0, "childTid offset");
_Static_assert(offsetof(TaskControlBlock, result) == 8, "result offset");
_Static_assert(offsetof(TaskControlBlock, rawRecord) == 32, "rawRecord offset");
_Static_assert(sizeof(TaskStartFrame) == 16, "TaskStartFrame size");
_Static_assert(offsetof(TaskStartFrame, entry) == 0, "frame entry offset");
_Static_assert(offsetof(TaskStartFrame, argument) == 8, "frame argument offset");
_Static_assert(kTaskMappingSize > kGuardSize, "mapping must have a guard page");
_Static_assert(kTaskMappingSize % 16 == 0, "mapping size must be 16-byte aligned");

static const char kSpawnMessage[] = "zom: task spawn failed\n";

static int64_t cbmc_spawn_entry(int64_t argument) { return argument; }

void __zom_cbmc_task_on_futex_wait(int64_t futex_pointer, int32_t observed) {
  (void)futex_pointer;
  (void)observed;
  __CPROVER_assert(0, "spawn scenarios must not wait on the task futex");
  __CPROVER_assume(0);
}

void __zom_cbmc_task_on_exit_group(int64_t status) {
#if ZOM_CBMC_CASE == 0
  __CPROVER_assert(status == 70, "mmap failure exits with status 70");
  __CPROVER_assert(zom_cbmc_task_mmap_calls == 1, "mmap failure attempts one mapping");
  __CPROVER_assert(zom_cbmc_task_mmap_fail_calls == 1, "mmap failure observes the error");
  __CPROVER_assert(zom_cbmc_task_mprotect_calls == 0, "mmap failure skips mprotect");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 0, "mmap failure skips munmap");
  __CPROVER_assert(zom_cbmc_task_clone_calls == 0, "mmap failure skips clone");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 0, "mmap failure leaves no live mapping");
  __CPROVER_assert(zom_cbmc_task_write_calls == 1 &&
                       zom_cbmc_task_write_total == (int64_t)(sizeof(kSpawnMessage) - 1),
                   "spawn abort writes the full diagnostic once");
  ZOM_COVER(zom_cbmc_task_mmap_fail_calls == 1 && zom_cbmc_task_mprotect_calls == 0 &&
            zom_cbmc_task_munmap_calls == 0 && zom_cbmc_task_clone_calls == 0 &&
            zom_cbmc_task_live_mappings == 0);
#elif ZOM_CBMC_CASE == 1
  __CPROVER_assert(status == 70, "mprotect failure exits with status 70");
  __CPROVER_assert(zom_cbmc_task_mmap_calls == 1, "mprotect failure maps once");
  __CPROVER_assert(zom_cbmc_task_mprotect_calls == 1, "mprotect failure attempts once");
  __CPROVER_assert(zom_cbmc_task_mprotect_fail_calls == 1, "mprotect failure observes the error");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 1, "mprotect failure cleans up once");
  __CPROVER_assert(zom_cbmc_task_munmap_fail_calls == 0, "mprotect cleanup unmaps cleanly");
  __CPROVER_assert(zom_cbmc_task_clone_calls == 0, "mprotect failure skips clone");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 0, "mprotect failure releases the task mapping");
  __CPROVER_assert(zom_cbmc_task_last_munmap_pointer == zom_cbmc_task_last_mmap_pointer,
                   "mprotect cleanup unmaps the mapped base");
  __CPROVER_assert(zom_cbmc_task_last_munmap_length == kTaskMappingSize,
                   "mprotect cleanup unmaps the full mapping");
  __CPROVER_assert(
      zom_cbmc_task_last_mprotect_pointer == zom_cbmc_task_last_mmap_pointer + kGuardSize,
      "mprotect starts after the guard region");
  __CPROVER_assert(zom_cbmc_task_last_mprotect_length == kTaskMappingSize - kGuardSize,
                   "mprotect covers the usable mapping");
  ZOM_COVER(zom_cbmc_task_mprotect_fail_calls == 1 && zom_cbmc_task_munmap_calls == 1 &&
            zom_cbmc_task_munmap_fail_calls == 0 && zom_cbmc_task_live_mappings == 0 &&
            zom_cbmc_task_last_munmap_pointer == zom_cbmc_task_last_mmap_pointer);
#elif ZOM_CBMC_CASE == 2
  __CPROVER_assert(status == 70, "clone failure exits with status 70");
  __CPROVER_assert(zom_cbmc_task_mmap_calls == 1, "clone failure maps once");
  __CPROVER_assert(zom_cbmc_task_mprotect_calls == 1, "clone failure enables the stack once");
  __CPROVER_assert(zom_cbmc_task_clone_calls == 1, "clone failure attempts clone once");
  __CPROVER_assert(zom_cbmc_task_clone_fail == 1, "clone failure scenario is selected");
  __CPROVER_assert(zom_cbmc_task_clone_flags == INT64_C(0x01250F00),
                   "clone uses the exact flag set before failure");
  __CPROVER_assert(zom_cbmc_task_clone_child_tid_value == -1,
                   "clone sees the child TID sentinel before failure");
  __CPROVER_assert(
      zom_cbmc_task_clone_stack == zom_cbmc_task_last_mmap_pointer + kTaskMappingSize - 64,
      "clone frame sits at the top of the mapping before the TCB");
  __CPROVER_assert(zom_cbmc_task_clone_child_tid_pointer ==
                       zom_cbmc_task_last_mmap_pointer + kTaskMappingSize - 48,
                   "clone child TID points at the TCB start");
  __CPROVER_assert(zom_cbmc_task_clone_entry == cbmc_spawn_entry,
                   "clone receives the harness entry thunk");
  __CPROVER_assert(zom_cbmc_task_clone_argument == INT64_C(0x1234),
                   "clone receives the forwarded argument");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 1, "clone failure cleans up once");
  __CPROVER_assert(zom_cbmc_task_munmap_fail_calls == 0, "clone cleanup unmaps cleanly");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 0, "clone failure releases the task mapping");
  __CPROVER_assert(zom_cbmc_task_last_munmap_pointer == zom_cbmc_task_last_mmap_pointer,
                   "clone cleanup unmaps the mapped base");
  ZOM_COVER(zom_cbmc_task_clone_calls == 1 && zom_cbmc_task_clone_fail == 1 &&
            zom_cbmc_task_munmap_calls == 1 && zom_cbmc_task_live_mappings == 0 &&
            zom_cbmc_task_clone_flags == INT64_C(0x01250F00));
#else
  (void)status;
  __CPROVER_assert(0, "spawn success must not abort");
  __CPROVER_assume(0);
#endif
  __CPROVER_assume(0);
}

#if ZOM_CBMC_CASE == 0
int cbmc_task_spawn_mmap_fail(void) {
  zom_cbmc_task_mmap_fail = 1;
  zom_cbmc_task_abort_expected = 1;
  zom_cbmc_task_expected_abort_message = kSpawnMessage;
  const int64_t handle = __zom_task_spawn(cbmc_spawn_entry, INT64_C(0x1234));
  (void)handle;
  __CPROVER_assert(0, "mmap failure must abort spawn");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_task_spawn_mprotect_fail(void) {
  zom_cbmc_task_mprotect_fail = 1;
  zom_cbmc_task_abort_expected = 1;
  zom_cbmc_task_expected_abort_message = kSpawnMessage;
  const int64_t handle = __zom_task_spawn(cbmc_spawn_entry, INT64_C(0x1234));
  (void)handle;
  __CPROVER_assert(0, "mprotect failure must abort spawn");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 2
int cbmc_task_spawn_clone_fail(void) {
  zom_cbmc_task_clone_fail = 1;
  zom_cbmc_task_abort_expected = 1;
  zom_cbmc_task_expected_abort_message = kSpawnMessage;
  const int64_t handle = __zom_task_spawn(cbmc_spawn_entry, INT64_C(0x1234));
  (void)handle;
  __CPROVER_assert(0, "clone failure must abort spawn");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 3
int cbmc_task_spawn_success(void) {
  int64_t argument;
  const int64_t handle = __zom_task_spawn(cbmc_spawn_entry, argument);
  TaskControlBlock* const task = (TaskControlBlock*)(intptr_t)handle;
  const int64_t mapping = zom_cbmc_task_last_mmap_pointer;
  TaskStartFrame* const frame = (TaskStartFrame*)((char*)task - sizeof(TaskStartFrame));

  __CPROVER_assert(handle != 0, "spawn returns a non-null handle");
  __CPROVER_assert(handle == mapping + kTaskMappingSize - (int64_t)sizeof(TaskControlBlock),
                   "handle points at the TCB at the top of the mapping");
  __CPROVER_assert(((uintptr_t)task & (uintptr_t)15) == 0, "TCB is 16-byte aligned");
  __CPROVER_assert((mapping & (int64_t)15) == 0, "task mapping base is 16-byte aligned");
  __CPROVER_assert(zom_cbmc_task_mmap_calls == 1, "spawn maps one task mapping");
  __CPROVER_assert(zom_cbmc_task_last_mmap_length == kTaskMappingSize,
                   "spawn maps the full task mapping length");
  __CPROVER_assert(zom_cbmc_task_mprotect_calls == 1, "spawn protects the usable range once");
  __CPROVER_assert(zom_cbmc_task_last_mprotect_pointer == mapping + kGuardSize,
                   "spawn mprotect starts at the guard boundary");
  __CPROVER_assert(zom_cbmc_task_last_mprotect_length == kTaskMappingSize - kGuardSize,
                   "spawn mprotect covers the mapping minus the guard");
  __CPROVER_assert(zom_cbmc_task_last_mprotect_protection == 3,
                   "spawn mprotect requests read and write");
  __CPROVER_assert(zom_cbmc_task_munmap_calls == 0, "successful spawn does not unmap");
  __CPROVER_assert(zom_cbmc_task_live_mappings == 1, "successful spawn keeps one mapping live");
  __CPROVER_assert(zom_cbmc_task_clone_calls == 1, "spawn clones once");
  __CPROVER_assert(zom_cbmc_task_clone_flags ==
                       (kCloneVm | kCloneFs | kCloneFiles | kCloneSigHand | kCloneThread |
                        kCloneSysVSem | kCloneChildSetTid | kCloneChildClearTid),
                   "spawn clone flags match the runtime contract");
  __CPROVER_assert(zom_cbmc_task_clone_flags == INT64_C(0x01250F00),
                   "spawn clone flags match the Linux clone ABI value");
  __CPROVER_assert(zom_cbmc_task_clone_child_tid_value == -1,
                   "clone observes the child TID sentinel");
  __CPROVER_assert(task->childTid == -1, "parent leaves the child TID sentinel unchanged");
  __CPROVER_assert(task->mappingBase == (void*)(intptr_t)mapping, "TCB records the mapping base");
  __CPROVER_assert(task->mappingSize == kTaskMappingSize, "TCB records the mapping size");
  __CPROVER_assert((char*)frame + sizeof(TaskStartFrame) == (char*)task,
                   "start frame sits immediately before the TCB");
  __CPROVER_assert(frame->entry == cbmc_spawn_entry, "start frame stores the entry thunk");
  __CPROVER_assert(frame->argument == argument, "start frame stores the argument");
  __CPROVER_assert(zom_cbmc_task_clone_stack == (int64_t)(intptr_t)frame,
                   "clone receives the start frame pointer");
  __CPROVER_assert(zom_cbmc_task_clone_child_tid_pointer == (int64_t)(intptr_t)&task->childTid,
                   "clone receives the TCB child TID pointer");
  __CPROVER_assert(zom_cbmc_task_clone_entry == cbmc_spawn_entry, "clone receives the entry thunk");
  __CPROVER_assert(zom_cbmc_task_clone_argument == argument,
                   "clone receives the forwarded argument");
  ZOM_COVER(zom_cbmc_task_clone_calls == 1 && zom_cbmc_task_clone_flags == INT64_C(0x01250F00) &&
            zom_cbmc_task_last_mprotect_pointer == mapping + kGuardSize &&
            zom_cbmc_task_last_mprotect_length == kTaskMappingSize - kGuardSize);
  ZOM_COVER(frame->entry == cbmc_spawn_entry && frame->argument == argument &&
            (char*)frame + 16 == (char*)task && task->childTid == -1);
  ZOM_COVER(handle == mapping + kTaskMappingSize - 48 &&
            task->mappingBase == (void*)(intptr_t)mapping &&
            task->mappingSize == kTaskMappingSize && zom_cbmc_task_live_mappings == 1);
  return 0;
}
#endif
