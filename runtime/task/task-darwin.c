// Copyright (c) 2026 Zode.Z. All rights reserved.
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
// See the License for the specific language governing permissions and limitations
// under the License.

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

#include "runtime/task/task.h"

#ifdef ZOM_FORMAL_CBMC
// CBMC models the Darwin libSystem task boundary through explicit bounded TCB
// stubs in tests/formal/cbmc/stubs/. Redirect platform calls only under the
// CBMC seam so production includes and code remain unchanged.
void* __zom_cbmc_darwin_malloc(size_t size);
void __zom_cbmc_darwin_free(void* pointer);
int __zom_cbmc_darwin_pthread_attr_init(pthread_attr_t* attributes);
int __zom_cbmc_darwin_pthread_attr_setstacksize(pthread_attr_t* attributes, size_t stacksize);
int __zom_cbmc_darwin_pthread_attr_destroy(pthread_attr_t* attributes);
int __zom_cbmc_darwin_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                     void* (*start)(void*), void* context);
int __zom_cbmc_darwin_pthread_join(pthread_t thread, void** result);
ssize_t __zom_cbmc_darwin_write(int descriptor, const void* buffer, size_t size);
_Noreturn void __zom_cbmc_darwin_exit(int status);
#define malloc __zom_cbmc_darwin_malloc
#define free __zom_cbmc_darwin_free
#define pthread_attr_init __zom_cbmc_darwin_pthread_attr_init
#define pthread_attr_setstacksize __zom_cbmc_darwin_pthread_attr_setstacksize
#define pthread_attr_destroy __zom_cbmc_darwin_pthread_attr_destroy
#define pthread_create __zom_cbmc_darwin_pthread_create
#define pthread_join __zom_cbmc_darwin_pthread_join
#define write __zom_cbmc_darwin_write
#define _Exit __zom_cbmc_darwin_exit
#endif

typedef struct TaskControlBlock {
  pthread_t thread;
  ZomTaskEntryThunk entry;
  int64_t argument;
  int64_t result;
} TaskControlBlock;

_Noreturn static void abortTask(const char* message, size_t size) {
  while (size != 0) {
    const ssize_t count = write(STDERR_FILENO, message, size);
    if (count < 0 && errno == EINTR) { continue; }
    if (count <= 0) { break; }
    message += count;
    size -= (size_t)count;
  }
  _Exit(ZOM_TASK_SPAWN_ABORT_EXIT_STATUS);
}

_Noreturn static void abortSpawn(void) {
  static const char message[] = "zom: task spawn failed\n";
  abortTask(message, sizeof(message) - 1);
}

static void* runTask(void* context) {
  TaskControlBlock* const task = context;
  task->result = task->entry(task->argument);
  return NULL;
}

int64_t __zom_task_spawn(ZomTaskEntryThunk entry, int64_t argument) {
  TaskControlBlock* const task = malloc(sizeof(*task));
  if (task == NULL) { abortSpawn(); }
  task->entry = entry;
  task->argument = argument;

  pthread_attr_t attributes;
  if (pthread_attr_init(&attributes) != 0) {
    free(task);
    abortSpawn();
  }
  // libSystem supplies the stack and the default guard page.
  int status = pthread_attr_setstacksize(&attributes, 256 * 1024);
  if (status == 0) { status = pthread_create(&task->thread, &attributes, runTask, task); }
  pthread_attr_destroy(&attributes);
  if (status != 0) {
    free(task);
    abortSpawn();
  }
  return (intptr_t)task;
}

int64_t __zom_task_join(int64_t taskHandle) {
  TaskControlBlock* const task = (TaskControlBlock*)(intptr_t)taskHandle;
  if (pthread_join(task->thread, NULL) != 0) {
    static const char message[] = "zom: task join failed\n";
    abortTask(message, sizeof(message) - 1);
  }
  const int64_t result = task->result;
  free(task);
  return result;
}

#ifdef ZOM_FORMAL_CBMC
// Prevent the CBMC redirection macros from leaking into later includes.
#undef malloc
#undef free
#undef pthread_attr_init
#undef pthread_attr_setstacksize
#undef pthread_attr_destroy
#undef pthread_create
#undef pthread_join
#undef write
#undef _Exit
#endif
