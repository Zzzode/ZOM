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

// Privileged integration test for the RFC 0060 freestanding task runtime.
//
// This is a hosted ztest that links the freestanding runtime archive
// and drives its two exported `__zom_` symbols directly. It exercises real
// clone/futex/mmap behavior, so it is registered only when
// ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS is ON. Death cases run in a forked
// child because the task runtime's fault and abort semantics terminate the
// whole process.
//
// The spawned thunks run on raw-clone threads that the sanitizer runtime does
// not register, so every thunk is marked no_sanitize and kept as a leaf: an
// instrumented access on such a thread would touch an unset shadow mapping and
// fault. The assertions over their results run in the original, registered
// joining thread.

#include <errno.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "runtime/panic.h"
#include "runtime/task/task.h"
#include "zc/core/exception.h"
#include "zc/core/function.h"
#include "zc/core/io.h"
#include "zc/core/miniposix.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace runtime {
namespace task {
namespace {

#if defined(__clang__)
#define ZOM_TASK_THUNK __attribute__((no_sanitize("address", "undefined")))
#else
#define ZOM_TASK_THUNK
#endif

// A one-argument thunk: doubles its input.
ZOM_TASK_THUNK int64_t doubleThunk(int64_t value) { return value * 2; }

// A zero-argument thunk: ignores its input and returns a constant.
ZOM_TASK_THUNK int64_t constantThunk(int64_t /*ignored*/) { return 42; }

// Defined in task-alignment-probe.S. Runs with no prologue at the function's
// first instruction and returns the stack pointer modulo 16, independently
// of any compiler prologue.
extern "C" int64_t zomProbeEntryAlignment(int64_t);

// Touches every usable stack page and keeps recursing so the task runs off the
// bottom into the PROT_NONE guard page, raising SIGSEGV. The unconditional
// self-call is the deliberate mechanism, so the infinite-recursion warning is
// suppressed locally for this helper.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winfinite-recursion"
[[noreturn]] ZOM_TASK_THUNK void overflowFrame() {
  volatile uint8_t sink[2048];
  sink[0] = static_cast<uint8_t>(sink[0] + 1);
  overflowFrame();
}
#pragma clang diagnostic pop

ZOM_TASK_THUNK int64_t guardPageThunk(int64_t /*ignored*/) {
  overflowFrame();
  return 0;  // Unreachable.
}

// Terminates the task by executing an illegal instruction (`ud2`). The trap is
// process-wide: the whole process dies by SIGILL before join can read the
// result slot, matching the guard-page fault contract.
ZOM_TASK_THUNK int64_t trapThunk(int64_t /*ignored*/) {
#if defined(__aarch64__)
  __asm__ volatile("udf #0");
#else
  __builtin_trap();
#endif
  return 0;  // Unreachable.
}

// Enters the abort panic renderer from a raw-clone task. Termination must use
// whole-process exit_group(101) so the joining thread never observes a result.
ZOM_TASK_THUNK int64_t panicThunk(int64_t /*ignored*/) {
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_FORCED_UNWRAP;
  info.span.file = "task-panic.zom";
  info.span.line = 4;
  info.span.column = 9;
  info.span.byteStart = 20;
  info.span.byteEnd = 22;
  __zom_panic(&info);
  return 0;  // Unreachable.
}

// Current virtual-memory footprint in KiB from /proc/self/status (VmSize).
// Returns 0 if the value cannot be read. Parsed line by line so a field count
// or unit change cannot desynchronize a fixed-arity fscanf loop.
long currentVmSizeKb() {
  FILE* status = fopen("/proc/self/status", "r");
  if (status == nullptr) { return 0; }
  long vmSizeKb = 0;
  char line[256];
  while (fgets(line, sizeof(line), status) != nullptr) {
    if (strncmp(line, "VmSize:", 7) == 0) {
      vmSizeKb = strtol(line + 7, nullptr, 10);
      break;
    }
  }
  fclose(status);
  return vmSizeKb;
}

ZC_TEST("TaskRuntime.SpawnJoinReturnsComputedResult") {
  const int64_t task = __zom_task_spawn(&doubleThunk, 21);
  ZC_EXPECT(task != 0);
  ZC_EXPECT(__zom_task_join(task) == 42);
}

ZC_TEST("TaskRuntime.ZeroArgumentSpawnStillPassesTwoWordAbi") {
  const int64_t task = __zom_task_spawn(&constantThunk, 0);
  ZC_EXPECT(__zom_task_join(task) == 42);
}

ZC_TEST("TaskRuntime.TrampolinePreservesTargetStackAlignment") {
  const int64_t task = __zom_task_spawn(&zomProbeEntryAlignment, 0);
#if defined(__aarch64__)
  ZC_EXPECT(__zom_task_join(task) == 0);
#else
  ZC_EXPECT(__zom_task_join(task) == 8);
#endif
}

ZC_TEST("TaskRuntime.MultipleTasksJoinDeterministically") {
  constexpr int kTaskCount = 8;
  int64_t tasks[kTaskCount];
  for (int i = 0; i < kTaskCount; ++i) {
    tasks[i] = __zom_task_spawn(&doubleThunk, static_cast<int64_t>(i));
  }
  for (int i = 0; i < kTaskCount; ++i) {
    ZC_EXPECT(__zom_task_join(tasks[i]) == static_cast<int64_t>(i) * 2);
  }
}

ZC_TEST("TaskRuntime.GuardPageFaultTerminatesTheProcess") {
  // The forked child faults off the guard page and the process dies by
  // SIGSEGV before join can return.
  ZC_EXPECT_SIGNAL(SIGSEGV, {
    const int64_t task = __zom_task_spawn(&guardPageThunk, 0);
    (void)__zom_task_join(task);
  });
}

ZC_TEST("TaskRuntime.TaskTrapTerminatesTheProcess") {
  // A task body that executes an illegal instruction kills the whole process by
  // SIGILL; the join never reads the result slot.
  ZC_EXPECT_SIGNAL(SIGILL, {
    const int64_t task = __zom_task_spawn(&trapThunk, 0);
    (void)__zom_task_join(task);
  });
}

ZC_TEST("TaskRuntime.TaskPanicExitsWholeProcessWithStatus101") {
  int pipeFds[2]{};
  ZC_SYSCALL(zc::miniposix::pipe(pipeFds));
  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    zc::miniposix::close(pipeFds[0]);
    if (dup2(pipeFds[1], STDERR_FILENO) < 0) { _exit(127); }
    zc::miniposix::close(pipeFds[1]);
    const int64_t task = __zom_task_spawn(&panicThunk, 0);
    (void)__zom_task_join(task);
    _exit(0);
  }
  zc::miniposix::close(pipeFds[1]);
  zc::VectorOutputStream stderrOutput;
  zc::byte buffer[256];
  for (;;) {
    zc::miniposix::ssize_t bytesRead = zc::miniposix::read(pipeFds[0], buffer, sizeof(buffer));
    if (bytesRead < 0 && errno == EINTR) continue;
    if (bytesRead <= 0) break;
    stderrOutput.write(zc::arrayPtr(buffer).first(static_cast<size_t>(bytesRead)));
  }
  zc::miniposix::close(pipeFds[0]);
  int status;
  ZC_SYSCALL(waitpid(child, &status, 0));
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == 101);
  ZC_EXPECT(zc::str(stderrOutput.getArray().asChars()) ==
            "zom: panic: forced-unwrap: task-panic.zom:4:9: "
            "residual = <panic payload unavailable>\n"_zc);
}

ZC_TEST("TaskRuntime.SpawnFailureAbortsWithFixedStatus") {
  // The rlimit is set inside the forked child, so it never constrains the
  // joining test process. A VmSize-relative ceiling keeps small runtime
  // allocations working but rejects the next 256 KiB task mapping, driving
  // spawn into its in-call abort path with the fixed exit status.
  ZC_EXPECT_EXIT(ZOM_TASK_SPAWN_ABORT_EXIT_STATUS, {
    const long vmSizeKb = currentVmSizeKb();
    ZC_EXPECT(vmSizeKb > 0);
    rlimit limit{};
    // Leave 64 KiB of headroom: enough for no further growth, but strictly
    // below the 256 KiB (64 pages) task mapping spawn is about to request, so
    // the mmap fails with ENOMEM and the in-call abort path runs.
    limit.rlim_cur = static_cast<rlim_t>((vmSizeKb + 64) * 1024);
    limit.rlim_max = limit.rlim_cur;
    ZC_EXPECT(setrlimit(RLIMIT_AS, &limit) == 0);
    (void)__zom_task_spawn(&constantThunk, 0);
  });
}

}  // namespace
}  // namespace task
}  // namespace runtime
}  // namespace zomlang
