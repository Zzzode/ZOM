// Copyright (c) 2025 Zode.Z. All rights reserved.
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
// See the License for the specific language governing permissions and limitations under
// the License.

#ifndef ZOM_RUNTIME_PANIC_H
#define ZOM_RUNTIME_PANIC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define ZOM_PANIC_NORETURN [[noreturn]]
#else
#define ZOM_PANIC_NORETURN _Noreturn
#endif

typedef uint8_t ZomPanicKind;
enum {
  ZOM_PANIC_FORCED_UNWRAP = 0,
  ZOM_PANIC_EXPLICIT = 1,
  ZOM_PANIC_UNREACHABLE = 2,
  ZOM_PANIC_TODO = 3,
  ZOM_PANIC_ASSERTION = 4,
  ZOM_PANIC_BOUNDS = 5,
  ZOM_PANIC_OVERFLOW = 6,
  ZOM_PANIC_RUNTIME = 7,
  ZOM_PANIC_FORCED_CAST = 8,
};

typedef struct ZomSourceSpan {
  const char* file;
  uint32_t line;
  uint32_t column;
  uint32_t byteStart;
  uint32_t byteEnd;
} ZomSourceSpan;

typedef struct ZomPanicInfo {
  ZomPanicKind kind;
  ZomSourceSpan span;
  const char* message;
  const void* payload;
  const void* backtrace;
  uint64_t taskId;
} ZomPanicInfo;

/// Reports panic metadata as one bounded single-line record to stderr and
/// terminates the process with exit code 101 without unwinding or running user
/// cleanup. The entry point and its process-wide lock are non-reentrant and not
/// async-signal-safe.
ZOM_PANIC_NORETURN void __zom_panic(const ZomPanicInfo* info);
ZOM_PANIC_NORETURN void __zom_abort_panic(const ZomPanicInfo* info);

#ifdef __cplusplus
}
#endif

#undef ZOM_PANIC_NORETURN

#endif  // ZOM_RUNTIME_PANIC_H
