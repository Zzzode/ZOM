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

// Bounded CBMC harness for the Darwin hosted task path in
// runtime/task/task-darwin.c compiled against the bounded libSystem TCB stubs
// in tests/formal/cbmc/stubs/task_darwin_stub.c. TCB boundaries: the bounded
// task allocation slot, pthread attribute and thread boundary, diagnostic
// write script, and process exit model.

#include <stddef.h>
#include <stdint.h>

#include "runtime/task/task-darwin.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#if !defined(ZOM_CBMC_CASE)
#error "The Darwin task harness requires ZOM_CBMC_CASE."
#endif

_Static_assert(sizeof(TaskControlBlock) == 32,
               "Darwin TaskControlBlock size must match the bounded slot model");

static const char kSpawnMessage[] = "zom: task spawn failed\n";
static const char kJoinMessage[] = "zom: task join failed\n";

static int cbmc_darwin_entry_calls = 0;
static int64_t cbmc_darwin_entry_argument = 0;

static int64_t cbmc_darwin_entry(int64_t argument) {
  cbmc_darwin_entry_calls++;
  cbmc_darwin_entry_argument = argument;
  return argument;
}

void __zom_cbmc_darwin_on_exit(int64_t status) {
#if ZOM_CBMC_CASE == 0
  __CPROVER_assert(status == 70, "malloc failure exits with status 70");
  __CPROVER_assert(zom_cbmc_darwin_malloc_calls == 1,
                   "malloc failure attempts the task allocation once");
  __CPROVER_assert(zom_cbmc_darwin_malloc_fail == 1, "malloc failure scenario is selected");
  __CPROVER_assert(zom_cbmc_darwin_free_calls == 0, "malloc failure does not free");
  __CPROVER_assert(zom_cbmc_darwin_attr_init_calls == 0,
                   "malloc failure skips attribute initialization");
  __CPROVER_assert(zom_cbmc_darwin_attr_setstacksize_calls == 0,
                   "malloc failure skips attribute configuration");
  __CPROVER_assert(zom_cbmc_darwin_attr_destroy_calls == 0,
                   "malloc failure skips attribute destruction");
  __CPROVER_assert(zom_cbmc_darwin_create_calls == 0, "malloc failure skips thread creation");
  __CPROVER_assert(zom_cbmc_darwin_write_calls == 1 &&
                       zom_cbmc_darwin_write_total == (int64_t)(sizeof(kSpawnMessage) - 1),
                   "malloc failure writes the spawn diagnostic once");
  ZOM_COVER(zom_cbmc_darwin_malloc_fail == 1 && zom_cbmc_darwin_free_calls == 0 &&
            zom_cbmc_darwin_attr_init_calls == 0 && zom_cbmc_darwin_create_calls == 0 &&
            status == 70);
#elif ZOM_CBMC_CASE == 1
  __CPROVER_assert(status == 70, "attribute init failure exits with status 70");
  __CPROVER_assert(zom_cbmc_darwin_malloc_calls == 1, "attribute init failure allocates once");
  __CPROVER_assert(zom_cbmc_darwin_attr_init_calls == 1,
                   "attribute init failure attempts initialization once");
  __CPROVER_assert(zom_cbmc_darwin_attr_init_fail == 1,
                   "attribute init failure scenario is selected");
  __CPROVER_assert(zom_cbmc_darwin_free_calls == 1, "attribute init failure frees the task slot");
  __CPROVER_assert(zom_cbmc_darwin_attr_setstacksize_calls == 0,
                   "attribute init failure skips stack size configuration");
  __CPROVER_assert(zom_cbmc_darwin_attr_destroy_calls == 0,
                   "attribute init failure skips attribute destruction");
  __CPROVER_assert(zom_cbmc_darwin_create_calls == 0,
                   "attribute init failure skips thread creation");
  __CPROVER_assert(zom_cbmc_darwin_write_calls == 1 &&
                       zom_cbmc_darwin_write_total == (int64_t)(sizeof(kSpawnMessage) - 1),
                   "attribute init failure writes the spawn diagnostic once");
  ZOM_COVER(zom_cbmc_darwin_attr_init_calls == 1 && zom_cbmc_darwin_free_calls == 1 &&
            zom_cbmc_darwin_attr_setstacksize_calls == 0 && zom_cbmc_darwin_create_calls == 0 &&
            status == 70);
#elif ZOM_CBMC_CASE == 2
  __CPROVER_assert(status == 70, "stack size failure exits with status 70");
  __CPROVER_assert(zom_cbmc_darwin_malloc_calls == 1, "stack size failure allocates once");
  __CPROVER_assert(zom_cbmc_darwin_attr_init_calls == 1,
                   "stack size failure initializes the attribute once");
  __CPROVER_assert(zom_cbmc_darwin_attr_setstacksize_calls == 1,
                   "stack size failure attempts configuration once");
  __CPROVER_assert(zom_cbmc_darwin_attr_setstacksize_fail == 1,
                   "stack size failure scenario is selected");
  __CPROVER_assert(zom_cbmc_darwin_attr_stacksize == 256 * 1024,
                   "stack size failure requests 256 KiB");
  __CPROVER_assert(zom_cbmc_darwin_create_calls == 0, "stack size failure skips thread creation");
  __CPROVER_assert(zom_cbmc_darwin_attr_destroy_calls == 1,
                   "stack size failure destroys the attribute");
  __CPROVER_assert(zom_cbmc_darwin_free_calls == 1, "stack size failure frees the task slot");
  __CPROVER_assert(zom_cbmc_darwin_write_calls == 1 &&
                       zom_cbmc_darwin_write_total == (int64_t)(sizeof(kSpawnMessage) - 1),
                   "stack size failure writes the spawn diagnostic once");
  ZOM_COVER(zom_cbmc_darwin_attr_setstacksize_calls == 1 &&
            zom_cbmc_darwin_attr_destroy_calls == 1 && zom_cbmc_darwin_create_calls == 0 &&
            zom_cbmc_darwin_free_calls == 1 && status == 70);
#elif ZOM_CBMC_CASE == 3
  __CPROVER_assert(status == 70, "thread creation failure exits with status 70");
  __CPROVER_assert(zom_cbmc_darwin_malloc_calls == 1, "thread creation failure allocates once");
  __CPROVER_assert(zom_cbmc_darwin_attr_init_calls == 1,
                   "thread creation failure initializes the attribute once");
  __CPROVER_assert(zom_cbmc_darwin_attr_setstacksize_calls == 1,
                   "thread creation failure configures the stack once");
  __CPROVER_assert(zom_cbmc_darwin_create_calls == 1,
                   "thread creation failure attempts creation once");
  __CPROVER_assert(zom_cbmc_darwin_create_fail == 1,
                   "thread creation failure scenario is selected");
  __CPROVER_assert(zom_cbmc_darwin_create_attr_matched == 1,
                   "thread creation uses the configured attribute");
  __CPROVER_assert(zom_cbmc_darwin_attr_destroy_calls == 1,
                   "thread creation failure destroys the attribute");
  __CPROVER_assert(zom_cbmc_darwin_free_calls == 1, "thread creation failure frees the task slot");
  __CPROVER_assert(zom_cbmc_darwin_write_calls == 1 &&
                       zom_cbmc_darwin_write_total == (int64_t)(sizeof(kSpawnMessage) - 1),
                   "thread creation failure writes the spawn diagnostic once");
  ZOM_COVER(zom_cbmc_darwin_create_calls == 1 && zom_cbmc_darwin_create_attr_matched == 1 &&
            zom_cbmc_darwin_attr_destroy_calls == 1 && zom_cbmc_darwin_free_calls == 1 &&
            status == 70);
#elif ZOM_CBMC_CASE == 5
  __CPROVER_assert(status == 70, "pthread join failure exits with status 70");
  __CPROVER_assert(zom_cbmc_darwin_join_calls == 1, "pthread join failure attempts the join once");
  __CPROVER_assert(zom_cbmc_darwin_join_fail == 1, "pthread join failure scenario is selected");
  __CPROVER_assert(zom_cbmc_darwin_free_calls == 0,
                   "pthread join failure does not free the task slot");
  __CPROVER_assert(zom_cbmc_darwin_write_calls == 3,
                   "pthread join failure retries EINTR and partial writes");
  __CPROVER_assert(zom_cbmc_darwin_write_total == (int64_t)(sizeof(kJoinMessage) - 1),
                   "pthread join failure writes the full join diagnostic");
  ZOM_COVER(zom_cbmc_darwin_join_fail == 1 && zom_cbmc_darwin_write_calls == 3 &&
            zom_cbmc_darwin_free_calls == 0 && status == 70);
#else
  (void)status;
  __CPROVER_assert(0, "task success must not abort");
  __CPROVER_assume(0);
#endif
  __CPROVER_assume(0);
}

#if ZOM_CBMC_CASE == 0
int cbmc_task_darwin_spawn_malloc_fail(void) {
  zom_cbmc_darwin_malloc_fail = 1;
  zom_cbmc_darwin_abort_expected = 1;
  zom_cbmc_darwin_expected_abort_message = kSpawnMessage;
  const int64_t handle = __zom_task_spawn(cbmc_darwin_entry, INT64_C(5));
  (void)handle;
  __CPROVER_assert(0, "malloc failure must abort spawn");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_task_darwin_spawn_attr_init_fail(void) {
  zom_cbmc_darwin_attr_init_fail = 1;
  zom_cbmc_darwin_abort_expected = 1;
  zom_cbmc_darwin_expected_abort_message = kSpawnMessage;
  const int64_t handle = __zom_task_spawn(cbmc_darwin_entry, INT64_C(6));
  (void)handle;
  __CPROVER_assert(0, "attribute init failure must abort spawn");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 2
int cbmc_task_darwin_spawn_stacksize_fail(void) {
  zom_cbmc_darwin_attr_setstacksize_fail = 1;
  zom_cbmc_darwin_abort_expected = 1;
  zom_cbmc_darwin_expected_abort_message = kSpawnMessage;
  const int64_t handle = __zom_task_spawn(cbmc_darwin_entry, INT64_C(7));
  (void)handle;
  __CPROVER_assert(0, "stack size failure must abort spawn");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 3
int cbmc_task_darwin_spawn_create_fail(void) {
  zom_cbmc_darwin_create_fail = 1;
  zom_cbmc_darwin_abort_expected = 1;
  zom_cbmc_darwin_expected_abort_message = kSpawnMessage;
  const int64_t handle = __zom_task_spawn(cbmc_darwin_entry, INT64_C(8));
  (void)handle;
  __CPROVER_assert(0, "thread creation failure must abort spawn");
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 4
int cbmc_task_darwin_spawn_join_success(void) {
  int64_t argument;
  const int64_t handle = __zom_task_spawn(cbmc_darwin_entry, argument);
  __CPROVER_assert(handle != 0, "spawn returns a non-null handle");
  __CPROVER_assert(zom_cbmc_darwin_malloc_calls == 1, "spawn allocates one task control block");
  __CPROVER_assert(zom_cbmc_darwin_attr_init_calls == 1,
                   "spawn initializes the pthread attribute once");
  __CPROVER_assert(zom_cbmc_darwin_attr_setstacksize_calls == 1,
                   "spawn configures the stack size once");
  __CPROVER_assert(zom_cbmc_darwin_attr_stacksize == 256 * 1024, "spawn requests a 256 KiB stack");
  __CPROVER_assert(zom_cbmc_darwin_create_calls == 1, "spawn creates one pthread");
  __CPROVER_assert(zom_cbmc_darwin_create_attr_matched == 1,
                   "spawn passes the configured attribute to pthread_create");
  __CPROVER_assert(zom_cbmc_darwin_attr_destroy_calls == 1,
                   "spawn destroys the attribute after creation");
  __CPROVER_assert(zom_cbmc_darwin_start == runTask, "pthread_create receives the runTask entry");
  __CPROVER_assert(zom_cbmc_darwin_context == (void*)(intptr_t)handle,
                   "pthread_create receives the task handle as context");
  __CPROVER_assert(zom_cbmc_darwin_free_calls == 0, "spawn leaves the task control block live");
  ZOM_COVER(zom_cbmc_darwin_create_calls == 1 && zom_cbmc_darwin_create_attr_matched == 1 &&
            zom_cbmc_darwin_attr_stacksize == 256 * 1024 && zom_cbmc_darwin_free_calls == 0);

  void* const child_result = runTask(zom_cbmc_darwin_context);
  __CPROVER_assert(child_result == NULL, "runTask returns null");
  __CPROVER_assert(cbmc_darwin_entry_calls == 1, "child runs the task entry thunk once");
  __CPROVER_assert(cbmc_darwin_entry_argument == argument,
                   "child observes the forwarded task argument");
  ZOM_COVER(cbmc_darwin_entry_calls == 1 && cbmc_darwin_entry_argument == argument &&
            zom_cbmc_darwin_free_calls == 0);

  const int64_t joined = __zom_task_join(handle);
  __CPROVER_assert(joined == argument, "join returns the result read before freeing the task");
  __CPROVER_assert(zom_cbmc_darwin_join_calls == 1, "join calls pthread_join once");
  __CPROVER_assert(zom_cbmc_darwin_free_calls == 1, "join frees the task control block once");
  __CPROVER_assert(zom_cbmc_darwin_free_poisoned == 1, "join observes the free poison contract");
  __CPROVER_assert(zom_cbmc_darwin_exit_calls == 0, "successful join does not abort");
  ZOM_COVER(joined == argument && zom_cbmc_darwin_free_calls == 1 &&
            zom_cbmc_darwin_free_poisoned == 1 && zom_cbmc_darwin_join_calls == 1);
  return 0;
}
#endif

#if ZOM_CBMC_CASE == 5
int cbmc_task_darwin_join_fail(void) {
  const int64_t handle = __zom_task_spawn(cbmc_darwin_entry, INT64_C(0x99));
  __CPROVER_assert(handle != 0, "spawn succeeds before join failure");
  void* const child_result = runTask(zom_cbmc_darwin_context);
  __CPROVER_assert(child_result == NULL, "runTask returns null before join failure");
  zom_cbmc_darwin_join_fail = 1;
  zom_cbmc_darwin_write_script = 3;
  zom_cbmc_darwin_abort_expected = 1;
  zom_cbmc_darwin_expected_abort_message = kJoinMessage;
  const int64_t joined = __zom_task_join(handle);
  (void)joined;
  __CPROVER_assert(0, "pthread join failure must abort join");
  return 0;
}
#endif
