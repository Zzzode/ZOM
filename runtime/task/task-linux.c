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

#include <stddef.h>

#include "runtime/syscall/syscall.h"
#include "runtime/task/task.h"

enum {
#ifdef ZOM_FORMAL_CBMC
  // CBMC bounds the task mapping so the proof stays lightweight; production
  // and every non-CBMC build keep the full 256 KiB mapping. The bounded value
  // remains larger than the guard size and 16-byte aligned.
  kTaskMappingSize = ZOM_FORMAL_CBMC_TASK_MAPPING_SIZE,
#else
  kTaskMappingSize = 256 * 1024,
#endif
#ifdef ZOM_FORMAL_CBMC
  // CBMC bounds the guard boundary with the same mapping-size seam so the
  // proof stays lightweight; production keeps the architecture guard size.
  kGuardSize = ZOM_FORMAL_CBMC_TASK_GUARD_SIZE,
#elif defined(__aarch64__)
  // Linux AArch64 kernels support 4, 16 and 64 KiB pages. This boundary is
  // aligned for all three variants; the guard can span more than one page.
  kGuardSize = 64 * 1024,
#else
  kGuardSize = 4 * 1024,
#endif
  kProtNone = 0,
  kProtRead = 1,
  kProtWrite = 2,
  kMapPrivate = 0x02,
  kMapAnonymous = 0x20,
  kCloneVm = 0x00000100,
  kCloneFs = 0x00000200,
  kCloneFiles = 0x00000400,
  kCloneSigHand = 0x00000800,
  kCloneThread = 0x00010000,
  kCloneSysVSem = 0x00040000,
  kCloneChildClearTid = 0x00200000,
  kCloneChildSetTid = 0x01000000,
  kFutexWaitShared = 0,
  kTaskTidSentinel = -1,
};

typedef struct RawTaskRecord {
  int32_t tid;
  struct RawTaskRecord* next;
} RawTaskRecord;

typedef struct TaskControlBlock {
  int32_t childTid;
  int64_t result;
  void* mappingBase;
  size_t mappingSize;
  RawTaskRecord rawRecord;
} TaskControlBlock;

typedef struct TaskStartFrame {
  ZomTaskEntryThunk entry;
  int64_t argument;
} TaskStartFrame;

_Static_assert(sizeof(TaskControlBlock) % 16 == 0, "TCB boundary must be 16-byte aligned");
_Static_assert(offsetof(TaskControlBlock, childTid) == 0, "invalid clear-TID offset");
_Static_assert(offsetof(TaskControlBlock, result) == 8, "invalid result offset");
_Static_assert(offsetof(TaskControlBlock, rawRecord) == 32, "invalid raw-task record offset");
_Static_assert(sizeof(TaskStartFrame) == 16 && offsetof(TaskStartFrame, argument) == 8,
               "invalid trampoline frame layout");

// The assembly bridge returns only in the parent. The child's 16-byte frame
// starts immediately below the aligned TCB.
int64_t zomCloneTask(int64_t flags, TaskStartFrame* stack, int32_t* childTid);

_Noreturn static void abortTask(const char* message, size_t size) {
  while (size != 0) {
    const int64_t count = zomSyscall3(ZOM_SYS_WRITE, 2, (intptr_t)message, size);
    if (count == -ZOM_EINTR) { continue; }
    if (count <= 0) { break; }
    message += count;
    size -= (size_t)count;
  }
  zomExitGroup(ZOM_TASK_SPAWN_ABORT_EXIT_STATUS);
}

_Noreturn static void abortSpawn(void) {
  static const char message[] = "zom: task spawn failed\n";
  abortTask(message, sizeof(message) - 1);
}

_Noreturn static void abortJoin(void) {
  static const char message[] = "zom: task join failed\n";
  abortTask(message, sizeof(message) - 1);
}

// Raw-clone tasks share the creator's TLS pointer because clone does not set
// CLONE_SETTLS. Track their kernel TIDs in a lock-protected intrusive list so
// the hosted allocator can reject calls that would reach libc TLS state.
static RawTaskRecord* gRawTaskHead = NULL;
static int gRawTaskLock = 0;

static void rawTaskLockAcquire(void) {
  while (__atomic_exchange_n(&gRawTaskLock, 1, __ATOMIC_ACQUIRE) != 0) {
#if !defined(ZOM_FORMAL_CBMC)
#if defined(__x86_64__)
    __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#endif
#endif
  }
}

static void rawTaskLockRelease(void) { __atomic_store_n(&gRawTaskLock, 0, __ATOMIC_RELEASE); }

static void rawTaskRegister(RawTaskRecord* record) {
  record->tid = (int32_t)zomSyscall3(ZOM_SYS_GETTID, 0, 0, 0);
  rawTaskLockAcquire();
  record->next = __atomic_load_n(&gRawTaskHead, __ATOMIC_RELAXED);
  __atomic_store_n(&gRawTaskHead, record, __ATOMIC_RELEASE);
  rawTaskLockRelease();
}

static void rawTaskUnregister(RawTaskRecord* record) {
  rawTaskLockAcquire();
  RawTaskRecord* node = __atomic_load_n(&gRawTaskHead, __ATOMIC_RELAXED);
  RawTaskRecord* previous = NULL;
  while (node != NULL) {
    if (node == record) {
      if (previous == NULL) {
        __atomic_store_n(&gRawTaskHead, node->next, __ATOMIC_RELEASE);
      } else {
        previous->next = node->next;
      }
      break;
    }
    previous = node;
    node = node->next;
  }
  rawTaskLockRelease();
}

int zomTaskCurrentThreadIsRaw(void) {
  if (__atomic_load_n(&gRawTaskHead, __ATOMIC_ACQUIRE) == NULL) { return 0; }
  const int32_t tid = (int32_t)zomSyscall3(ZOM_SYS_GETTID, 0, 0, 0);
  rawTaskLockAcquire();
  int found = 0;
  for (RawTaskRecord* node = __atomic_load_n(&gRawTaskHead, __ATOMIC_RELAXED); node != NULL;
       node = node->next) {
    if (node->tid == tid) {
      found = 1;
      break;
    }
  }
  rawTaskLockRelease();
  return found;
}

_Noreturn void zomTaskRejectRawAllocation(void) {
  static const char message[] = "zom: managed allocation is unavailable in a raw task\n";
  abortTask(message, sizeof(message) - 1);
}

// The assembly trampoline calls this wrapper with the user entry thunk and the
// task control block so registration happens before generated code runs.
int64_t zomRunRawTask(int64_t argument, ZomTaskEntryThunk entry, TaskControlBlock* task) {
  rawTaskRegister(&task->rawRecord);
  const int64_t result = entry(argument);
  rawTaskUnregister(&task->rawRecord);
  return result;
}

int64_t __zom_task_spawn(ZomTaskEntryThunk entry, int64_t argument) {
  const int64_t mapping =
      zomSyscall6(ZOM_SYS_MMAP, 0, kTaskMappingSize, kProtNone, kMapPrivate | kMapAnonymous, -1, 0);
  if (mapping < 0) { abortSpawn(); }
  char* const bytes = (char*)(intptr_t)mapping;
  if (zomSyscall3(ZOM_SYS_MPROTECT, (intptr_t)(bytes + kGuardSize), kTaskMappingSize - kGuardSize,
                  kProtRead | kProtWrite) < 0) {
    zomSyscall3(ZOM_SYS_MUNMAP, mapping, kTaskMappingSize, 0);
    abortSpawn();
  }

  TaskControlBlock* const task = (TaskControlBlock*)(bytes + kTaskMappingSize - sizeof(*task));
  // The kernel sets and clears this word. The parent must never write it once
  // the task has been created.
  task->childTid = kTaskTidSentinel;
  task->mappingBase = bytes;
  task->mappingSize = kTaskMappingSize;

  TaskStartFrame* const frame = (TaskStartFrame*)((char*)task - sizeof(*frame));
  frame->entry = entry;
  frame->argument = argument;
  const int64_t flags = kCloneVm | kCloneFs | kCloneFiles | kCloneSigHand | kCloneThread |
                        kCloneSysVSem | kCloneChildSetTid | kCloneChildClearTid;
  if (zomCloneTask(flags, frame, &task->childTid) < 0) {
    zomSyscall3(ZOM_SYS_MUNMAP, mapping, kTaskMappingSize, 0);
    abortSpawn();
  }
  return (intptr_t)task;
}

int64_t __zom_task_join(int64_t taskHandle) {
  TaskControlBlock* const task = (TaskControlBlock*)(intptr_t)taskHandle;
  for (;;) {
    // Use the same load for the exit test and the wait value so a concurrent
    // clear cannot leave us waiting forever on the already-zero TID.
    const int32_t observed = __atomic_load_n(&task->childTid, __ATOMIC_ACQUIRE);
    if (observed == 0) { break; }
    // The kernel clear-TID wake uses the shared futex queue.
    const int64_t status =
        zomSyscall6(ZOM_SYS_FUTEX, (intptr_t)&task->childTid, kFutexWaitShared, observed, 0, 0, 0);
    if (status < 0 && status != -ZOM_EAGAIN && status != -ZOM_EINTR) { abortJoin(); }
  }

  // The trampoline releases the result before asking the kernel to exit and
  // clear the TID. Retain the result before unmapping the stack and TCB.
  const int64_t result = task->result;
  if (zomSyscall3(ZOM_SYS_MUNMAP, (intptr_t)task->mappingBase, task->mappingSize, 0) < 0) {
    abortJoin();
  }
  return result;
}
