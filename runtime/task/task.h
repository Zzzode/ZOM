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

// Freestanding physical-task runtime C ABI (RFC 0060).
//
// The two exported symbols live in the canonical `__zom_` runtime domain and
// are the only runtime entry points the generated LIR ExternCall terminator
// may name. The handle returned by spawn and consumed by join is the TCB
// address carried in an i64; there is no global task registry. This header is
// freestanding and exposes a C ABI so the assembly trampoline and the LLVM
// extern declarations share one contract without depending on zc or libc.

#ifndef ZOM_RUNTIME_TASK_TASK_H
#define ZOM_RUNTIME_TASK_TASK_H

#include <stddef.h>
#include <stdint.h>

namespace zomlang {
namespace runtime {
namespace task {

// One page guard plus a fixed usable stack; the whole mapping size is
// kTaskMappingPages * kPageSize. The constants are named here rather than
// inferred so the assembly and tests share them.
constexpr size_t kPageSize = 4096;
constexpr size_t kTaskMappingPages = 64;  // one guard page + 63 usable pages.
constexpr size_t kTaskMappingSize = kTaskMappingPages * kPageSize;

// Fixed whole-process exit status used when spawn cannot publish a handle.
// Chosen in the conventional sysexits.h "internal software error" range; the
// privileged test asserts WEXITSTATUS against this exact value.
constexpr int kTaskSpawnAbortExitStatus = 70;

// Task entry thunk: a C-ABI i64(i64) function. A zero-argument callable
// ignores its incoming word; a one-argument callable receives it.
using TaskEntryThunk = int64_t (*)(int64_t);

// The task control block is placed at the high end of the per-task mapping.
// Its layout is part of the assembly contract: the clone SETTID/CLEARTID word
// is at offset 0 and the trampoline publishes the result at the offset used
// in trampoline-x86_64.S. The struct size is rounded to a multiple of 16 so
// the usable child stack boundary immediately below it is 16-byte aligned.
struct TaskControlBlock {
  // clone SETTID/CLEARTID word at offset 0. Initialized by the parent to a
  // non-zero SENTINEL before clone, then overwritten with the child tid by the
  // kernel (SETTID) and finally cleared to zero on task exit (CLEARTID). The
  // parent must never write this word after clone, or it would race the
  // kernel's SETTID/CLEARTID stores.
  volatile int32_t childTid;  // offset 0: kernel set/clear word.
  int32_t padding;
  int64_t result;  // offset 8: written once by the trampoline on normal return.
  void* mappingBase;
  size_t mappingSize;
};

// Distinct non-zero, non-tid seed written before clone. Any value the kernel
// would not place in the word keeps the three states distinguishable:
// sentinel (not yet started), positive tid (running), zero (exited).
constexpr int32_t kTaskTidSentinel = -1;

static_assert(sizeof(TaskControlBlock) % 16 == 0,
              "TCB size must be 16-byte rounded for the child stack boundary");
static_assert(offsetof(TaskControlBlock, childTid) == 0,
              "clone SETTID/CLEARTID word must be at TCB offset 0");
static_assert(offsetof(TaskControlBlock, result) == 8,
              "trampoline stores the result at TCB offset 8");

}  // namespace task
}  // namespace runtime
}  // namespace zomlang

extern "C" {

// Allocate the TCB-plus-stack mapping and clone a task running the thunk.
// The runtime symbol has one fixed signature: every call, including a
// zero-argument spawn, passes both words with `argument` zero when unused.
// On mmap/mprotect/clone failure this never returns: it writes a fixed abort
// message and terminates the whole process with kTaskSpawnAbortExitStatus.
// On success it returns the TCB address as an opaque i64 handle.
int64_t __zom_task_spawn(zomlang::runtime::task::TaskEntryThunk entry, int64_t argument);

// Wait on the kernel-cleared TID word, unmap the task's single mapping
// exactly once, and return the thunk's stored result. The result slot is only
// valid because the join waits for the kernel clear after mm_release.
int64_t __zom_task_join(int64_t taskHandle);

}  // extern "C"

#endif  // ZOM_RUNTIME_TASK_TASK_H
