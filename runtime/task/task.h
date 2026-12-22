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

#ifndef ZOM_RUNTIME_TASK_TASK_H
#define ZOM_RUNTIME_TASK_TASK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ZOM_TASK_SPAWN_ABORT_EXIT_STATUS = 70 };

#if defined(__cplusplus)
#define ZOM_TASK_NORETURN [[noreturn]]
#else
#define ZOM_TASK_NORETURN _Noreturn
#endif

/// A zero-argument callable's adapter ignores the incoming argument.
typedef int64_t (*ZomTaskEntryThunk)(int64_t);

/// Starts a physical task and returns its opaque handle. A resource failure
/// terminates the whole process with ZOM_TASK_SPAWN_ABORT_EXIT_STATUS.
int64_t __zom_task_spawn(ZomTaskEntryThunk entry, int64_t argument);

/// Consumes the handle after the task exits and returns its i64 result.
int64_t __zom_task_join(int64_t taskHandle);

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
/// \brief Reports whether the calling thread is a Linux raw-clone runtime task.
///
/// The raw task runtime does not initialize TLS, so a hosted libc allocator
/// cannot be called safely from one. This predicate is the runtime boundary
/// check used by the managed heap allocator before any host allocation call.
int zomTaskCurrentThreadIsRaw(void);

/// \brief Terminates the process from a raw task that attempted managed allocation.
ZOM_TASK_NORETURN void zomTaskRejectRawAllocation(void);
#endif

#ifdef __cplusplus
}
#endif

#undef ZOM_TASK_NORETURN

#endif  // ZOM_RUNTIME_TASK_TASK_H
