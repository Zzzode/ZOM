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

#include <errno.h>
#include <signal.h>
#if !_WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "zc/core/exception.h"
#include "zc/core/io.h"
#include "zc/core/miniposix.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace runtime {

namespace {

#if !_WIN32
using PanicEntry = void (*)(const ZomPanicInfo*);

bool panicEntryWritesToStderrAndSignals(PanicEntry entry, const ZomPanicInfo* info,
                                        zc::StringPtr expected) {
  int pipeFds[2]{};
  ZC_SYSCALL(zc::miniposix::pipe(pipeFds));

  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    zc::miniposix::close(pipeFds[0]);
    if (dup2(pipeFds[1], STDERR_FILENO) < 0) { _exit(127); }
    zc::miniposix::close(pipeFds[1]);
    entry(info);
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
  auto actual = zc::str(stderrOutput.getArray().asChars());
  bool signaled = WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
  bool matches = actual == expected;
  ZC_EXPECT(signaled);
  ZC_EXPECT(matches);
  return signaled && matches;
}

bool panicEntryWritesToStderrAndSignals(PanicEntry entry, const ZomPanicInfo& info,
                                        zc::StringPtr expected) {
  return panicEntryWritesToStderrAndSignals(entry, &info, expected);
}
#endif

}  // namespace

ZC_TEST("Runtime.PanicKindDiscriminantsAreStable") {
  static_assert(sizeof(ZomPanicKind) == 1);
  ZC_EXPECT(ZOM_PANIC_FORCED_UNWRAP == 0);
  ZC_EXPECT(ZOM_PANIC_EXPLICIT == 1);
  ZC_EXPECT(ZOM_PANIC_UNREACHABLE == 2);
  ZC_EXPECT(ZOM_PANIC_TODO == 3);
  ZC_EXPECT(ZOM_PANIC_ASSERTION == 4);
  ZC_EXPECT(ZOM_PANIC_BOUNDS == 5);
  ZC_EXPECT(ZOM_PANIC_OVERFLOW == 6);
  ZC_EXPECT(ZOM_PANIC_RUNTIME == 7);
}

#if !_WIN32
ZC_TEST("Runtime.PanicKindNamesAreStable") {
  const struct {
    ZomPanicKind kind;
    zc::StringPtr name;
  } cases[] = {
      {ZOM_PANIC_FORCED_UNWRAP, "forced_unwrap"_zc},
      {ZOM_PANIC_EXPLICIT, "explicit_panic"_zc},
      {ZOM_PANIC_UNREACHABLE, "unreachable"_zc},
      {ZOM_PANIC_TODO, "todo"_zc},
      {ZOM_PANIC_ASSERTION, "assertion"_zc},
      {ZOM_PANIC_BOUNDS, "bounds"_zc},
      {ZOM_PANIC_OVERFLOW, "overflow"_zc},
      {ZOM_PANIC_RUNTIME, "runtime"_zc},
      {UINT8_MAX, "runtime"_zc},
  };
  for (const auto& item : cases) {
    ZomPanicInfo info{};
    info.kind = item.kind;
    ZC_EXPECT(panicEntryWritesToStderrAndSignals(
        __zom_panic, info,
        zc::str("panic(kind=", item.name,
                ", file=<unknown>, line=0, column=0, bytes=0..0, "
                "message=<none>, task=0)\n")));
  }
}

ZC_TEST("Runtime.PanicAbiWritesStableMetadataBeforeAbort") {
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_ASSERTION;
  info.span = {"assert.zom", 8, 3, 40, 47};
  info.message = "assertion failed";
  info.taskId = 77;

  constexpr auto expected =
      "panic(kind=assertion, file=assert.zom, line=8, column=3, bytes=40..47, "
      "message=assertion failed, task=77)\n"_zc;
  ZC_EXPECT(panicEntryWritesToStderrAndSignals(__zom_panic, info, expected));
  ZC_EXPECT(panicEntryWritesToStderrAndSignals(__zom_abort_panic, info, expected));
}

ZC_TEST("Runtime.PanicAcceptsNullMetadata") {
  constexpr auto expected =
      "panic(kind=runtime, file=<unknown>, line=0, column=0, bytes=0..0, "
      "message=<none>, task=0)\n"_zc;
  ZC_EXPECT(panicEntryWritesToStderrAndSignals(__zom_panic, nullptr, expected));
  ZC_EXPECT(panicEntryWritesToStderrAndSignals(__zom_abort_panic, nullptr, expected));
}

ZC_TEST("Runtime.PanicPrintsPresentEmptyStringsAndIgnoresOpaquePointers") {
  int payload = 1;
  int backtrace = 2;
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_RUNTIME;
  info.span.file = "";
  info.message = "";
  info.payload = &payload;
  info.backtrace = &backtrace;
  ZC_EXPECT(panicEntryWritesToStderrAndSignals(
      __zom_panic, info,
      "panic(kind=runtime, file=, line=0, column=0, bytes=0..0, message=, task=0)\n"_zc));
}

ZC_TEST("Runtime.PanicReportsUnsignedFieldsAndInvertedRanges") {
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_RUNTIME;
  info.span = {nullptr, UINT32_MAX, UINT32_MAX, UINT32_MAX, 5};
  info.taskId = UINT64_MAX;
  ZC_EXPECT(panicEntryWritesToStderrAndSignals(
      __zom_panic, info,
      "panic(kind=runtime, file=<unknown>, line=4294967295, column=4294967295, "
      "bytes=4294967295..5, message=<none>, task=18446744073709551615)\n"_zc));
}

void blockedAndIgnoredPanic(const ZomPanicInfo* info) {
  if (signal(SIGABRT, SIG_IGN) == SIG_ERR) _exit(127);
  sigset_t set;
  if (sigemptyset(&set) != 0 || sigaddset(&set, SIGABRT) != 0 ||
      sigprocmask(SIG_BLOCK, &set, nullptr) != 0) {
    _exit(127);
  }
  __zom_panic(info);
}

ZC_TEST("Runtime.PanicAbortsWhenAbortSignalIsBlockedAndIgnored") {
  ZC_EXPECT(panicEntryWritesToStderrAndSignals(
      blockedAndIgnoredPanic, nullptr,
      "panic(kind=runtime, file=<unknown>, line=0, column=0, bytes=0..0, message=<none>, task=0)\n"_zc));
}
#else
ZC_TEST("Runtime.PanicAbiEntrypointsAbort") {
  ZC_EXPECT_SIGNAL(SIGABRT, __zom_panic(nullptr));
  ZC_EXPECT_SIGNAL(SIGABRT, __zom_abort_panic(nullptr));
}
#endif

}  // namespace runtime
}  // namespace zomlang
