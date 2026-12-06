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

#include "runtime/panic.h"

#include <stddef.h>

#include "runtime/host-coverage.h"

#if defined(ZOM_FREESTANDING_LINUX_RUNTIME)
#include "runtime/syscall/syscall.h"
#else
#include <errno.h>
#include <stdlib.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif
#endif

static void writeAll(const char* data, size_t size) {
  while (size != 0) {
#if defined(ZOM_FREESTANDING_LINUX_RUNTIME)
    const int64_t count = zomSyscall3(ZOM_SYS_WRITE, 2, (intptr_t)data, size);
    if (count == -ZOM_EINTR) { continue; }
#else
#if defined(_WIN32)
    const int count = _write(2, data, (unsigned int)size);
#else
    const ssize_t count = write(STDERR_FILENO, data, size);
#endif
    if (count < 0 && errno == EINTR) { continue; }
#endif
    if (count <= 0) { return; }
    data += count;
    size -= (size_t)count;
  }
}

static void writeString(const char* text) {
  size_t size = 0;
  while (text[size] != '\0') { ++size; }
  writeAll(text, size);
}

static void writeUint(uint64_t value) {
  char digits[20];
  char* const end = digits + sizeof(digits);
  char* next = end;
  do {
    *--next = (char)('0' + value % 10);
    value /= 10;
  } while (value != 0);
  writeAll(next, (size_t)(end - next));
}

static void reportPanic(const ZomPanicInfo* info) {
  static const ZomPanicInfo fallback = {.kind = ZOM_PANIC_RUNTIME};
  static const char kindNames[][16] = {
      [ZOM_PANIC_FORCED_UNWRAP] = "forced_unwrap", [ZOM_PANIC_EXPLICIT] = "explicit_panic",
      [ZOM_PANIC_UNREACHABLE] = "unreachable",     [ZOM_PANIC_TODO] = "todo",
      [ZOM_PANIC_ASSERTION] = "assertion",         [ZOM_PANIC_BOUNDS] = "bounds",
      [ZOM_PANIC_OVERFLOW] = "overflow",           [ZOM_PANIC_RUNTIME] = "runtime",
  };
  if (info == NULL) { info = &fallback; }
  const ZomPanicKind kind = info->kind <= ZOM_PANIC_RUNTIME ? info->kind : ZOM_PANIC_RUNTIME;
  writeString("panic(kind=");
  writeString(kindNames[kind]);
  writeString(", file=");
  writeString(info->span.file == NULL ? "<unknown>" : info->span.file);
  writeString(", line=");
  writeUint(info->span.line);
  writeString(", column=");
  writeUint(info->span.column);
  writeString(", bytes=");
  writeUint(info->span.byteStart);
  writeString("..");
  writeUint(info->span.byteEnd);
  writeString(", message=");
  writeString(info->message == NULL ? "<none>" : info->message);
  writeString(", task=");
  writeUint(info->taskId);
  writeString(")\n");
}

_Noreturn void __zom_panic(const ZomPanicInfo* info) { __zom_abort_panic(info); }

_Noreturn void __zom_abort_panic(const ZomPanicInfo* info) {
  reportPanic(info);
#if defined(ZOM_FREESTANDING_LINUX_RUNTIME)
  // Unblock SIGABRT for the current task before raising it. A handler inherited
  // by a hosted caller may return, in which case reset the disposition and
  // raise again. The kernel's default action terminates the whole process.
  enum { kAbortSignal = 6, kSignalUnblock = 1 };
  const uint64_t signalMask = UINT64_C(1) << (kAbortSignal - 1);
  const int64_t pid = zomSyscall3(ZOM_SYS_GETPID, 0, 0, 0);
  const int64_t tid = zomSyscall3(ZOM_SYS_GETTID, 0, 0, 0);
  const uint64_t defaultAction[4] = {0};  // handler, flags, restorer, mask.
  zomSyscall6(ZOM_SYS_SIGPROCMASK, kSignalUnblock, (intptr_t)&signalMask, 0, sizeof(signalMask), 0,
              0);
  ZOM_FLUSH_HOST_COVERAGE();
  zomSyscall3(ZOM_SYS_TGKILL, pid, tid, kAbortSignal);
  zomSyscall6(ZOM_SYS_SIGACTION, kAbortSignal, (intptr_t)&defaultAction, 0, sizeof(signalMask), 0,
              0);
  zomSyscall3(ZOM_SYS_TGKILL, pid, tid, kAbortSignal);
  zomExitGroup(128 + kAbortSignal);
#else
  ZOM_FLUSH_HOST_COVERAGE();
  abort();
#endif
}
