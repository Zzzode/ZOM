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
#include <stdio.h>
#include <stdlib.h>
#if !_WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "zc/core/exception.h"
#include "zc/core/io.h"
#include "zc/core/memory.h"
#include "zc/core/miniposix.h"
#include "zc/core/thread.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace runtime {

namespace {

#if !_WIN32
using PanicEntry = void (*)(const ZomPanicInfo*);

constexpr int kPanicExitStatus = 101;
constexpr size_t kPanicBufferSize = 8192;
constexpr size_t kFileOutputLimit = 1024;
constexpr size_t kDetailInputLimit = 4096;

// Forks a child with stderr redirected to a pipe, runs `fn` in the child, and
// returns the captured stderr text after waiting for the child.
template <typename Fn>
zc::String captureStderrChild(Fn&& fn, int* statusOut) {
  int pipeFds[2]{};
  ZC_SYSCALL(zc::miniposix::pipe(pipeFds));

  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    zc::miniposix::close(pipeFds[0]);
    if (dup2(pipeFds[1], STDERR_FILENO) < 0) { _exit(127); }
    zc::miniposix::close(pipeFds[1]);
    fn();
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
  *statusOut = status;
  return zc::str(stderrOutput.getArray().asChars());
}

template <typename Setup>
bool panicEntryExitsWithRecord(PanicEntry entry, const ZomPanicInfo* info, zc::StringPtr expected,
                               Setup&& setup) {
  int status = 0;
  const zc::String actual = captureStderrChild(
      [&] {
        setup();
        entry(info);
      },
      &status);
  const bool exited = WIFEXITED(status) && WEXITSTATUS(status) == kPanicExitStatus;
  ZC_EXPECT(exited);
  ZC_EXPECT(actual == expected);
  return exited && actual == expected;
}

bool panicEntryExitsWithRecord(PanicEntry entry, const ZomPanicInfo* info, zc::StringPtr expected) {
  return panicEntryExitsWithRecord(entry, info, expected, [] {});
}

bool panicEntryExitsWithRecord(PanicEntry entry, const ZomPanicInfo& info, zc::StringPtr expected) {
  return panicEntryExitsWithRecord(entry, &info, expected);
}

template <typename Fn>
int captureChildStatus(Fn&& fn) {
  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    fn();
    _exit(0);
  }
  int status;
  ZC_SYSCALL(waitpid(child, &status, 0));
  return status;
}

bool isValidUtf8(zc::StringPtr text) {
  const auto bytes = text.asBytes();
  size_t index = 0;
  while (index < bytes.size()) {
    const unsigned char lead = static_cast<unsigned char>(bytes[index]);
    size_t length = 0;
    unsigned char secondMin = 0x80;
    unsigned char secondMax = 0xBF;
    if (lead < 0x80) {
      length = 1;
    } else if (lead >= 0xC2 && lead <= 0xDF) {
      length = 2;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
      length = 3;
      if (lead == 0xE0) {
        secondMin = 0xA0;
      } else if (lead == 0xED) {
        secondMax = 0x9F;
      }
    } else if (lead >= 0xF0 && lead <= 0xF4) {
      length = 4;
      if (lead == 0xF0) {
        secondMin = 0x90;
      } else if (lead == 0xF4) {
        secondMax = 0x8F;
      }
    } else {
      return false;
    }
    if (index + length > bytes.size()) { return false; }
    if (length > 1) {
      const unsigned char second = static_cast<unsigned char>(bytes[index + 1]);
      if (second < secondMin || second > secondMax) { return false; }
      for (size_t offset = 2; offset < length; ++offset) {
        if ((static_cast<unsigned char>(bytes[index + offset]) & 0xC0) != 0x80) { return false; }
      }
    }
    index += length;
  }
  return true;
}

bool splitRecord(zc::StringPtr record, zc::StringPtr prefix, zc::StringPtr suffix,
                 zc::ArrayPtr<const char>* before, zc::ArrayPtr<const char>* after) {
  if (!record.startsWith(prefix) || !record.endsWith("\n"_zc)) { return false; }
  ZC_IF_SOME(position, record.find(suffix)) {
    if (position < prefix.size()) { return false; }
    *before = record.slice(prefix.size(), position);
    *after = record.slice(position + suffix.size(), record.size() - 1);
    return true;
  } else {
    return false;
  }
}

bool isEscapedPairArray(zc::ArrayPtr<const char> bytes, char escapeLetter) {
  if (bytes.size() % 2 != 0) { return false; }
  for (size_t index = 0; index < bytes.size(); index += 2) {
    if (bytes[index] != '\\' || bytes[index + 1] != escapeLetter) { return false; }
  }
  return true;
}

bool isAlternatingCrLfArray(zc::ArrayPtr<const char> bytes) {
  if (bytes.size() % 4 != 0) { return false; }
  for (size_t index = 0; index < bytes.size(); index += 4) {
    if (bytes[index] != '\\' || bytes[index + 1] != 'r' || bytes[index + 2] != '\\' ||
        bytes[index + 3] != 'n') {
      return false;
    }
  }
  return true;
}

void atexitSentinelHandler() {
  static const char message[] = "atexit-sentinel\n";
  const ssize_t ignored = write(STDERR_FILENO, message, sizeof(message) - 1);
  (void)ignored;
}

void concurrentPanicEntry(size_t worker) {
  static const char* const messages[] = {"writer-0", "writer-1", "writer-2", "writer-3",
                                         "writer-4", "writer-5", "writer-6", "writer-7"};
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_RUNTIME;
  info.span.file = "concurrent.zom";
  info.span.line = 7;
  info.span.column = 3;
  info.message = messages[worker];
  __zom_panic(&info);
}
#endif

}  // namespace

ZC_TEST("Runtime.PanicKindDiscriminantsAreStable") {
  static_assert(sizeof(ZomPanicKind) == 1);
  static_assert(ZOM_PANIC_FORCED_CAST == 8);
  ZC_EXPECT(ZOM_PANIC_FORCED_UNWRAP == 0);
  ZC_EXPECT(ZOM_PANIC_EXPLICIT == 1);
  ZC_EXPECT(ZOM_PANIC_UNREACHABLE == 2);
  ZC_EXPECT(ZOM_PANIC_TODO == 3);
  ZC_EXPECT(ZOM_PANIC_ASSERTION == 4);
  ZC_EXPECT(ZOM_PANIC_BOUNDS == 5);
  ZC_EXPECT(ZOM_PANIC_OVERFLOW == 6);
  ZC_EXPECT(ZOM_PANIC_RUNTIME == 7);
  ZC_EXPECT(ZOM_PANIC_FORCED_CAST == 8);
}

#if !_WIN32
ZC_TEST("Runtime.PanicKindTokensAreStable") {
  const struct {
    ZomPanicKind kind;
    zc::StringPtr token;
    zc::StringPtr detail;
  } cases[] = {
      {ZOM_PANIC_FORCED_UNWRAP, "forced-unwrap"_zc, "residual = <panic payload unavailable>"_zc},
      {ZOM_PANIC_EXPLICIT, "explicit-panic"_zc, "<panic payload unavailable>"_zc},
      {ZOM_PANIC_UNREACHABLE, "unreachable"_zc, "<panic payload unavailable>"_zc},
      {ZOM_PANIC_TODO, "todo"_zc, "<panic payload unavailable>"_zc},
      {ZOM_PANIC_ASSERTION, "assertion"_zc, "<panic payload unavailable>"_zc},
      {ZOM_PANIC_BOUNDS, "bounds"_zc, "<panic payload unavailable>"_zc},
      {ZOM_PANIC_OVERFLOW, "overflow"_zc, "<panic payload unavailable>"_zc},
      {ZOM_PANIC_RUNTIME, "runtime"_zc, "<panic payload unavailable>"_zc},
      {ZOM_PANIC_FORCED_CAST, "forced-cast"_zc, "cast <panic payload unavailable>"_zc},
      {UINT8_MAX, "runtime"_zc, "<panic payload unavailable>"_zc},
  };
  for (const auto& item : cases) {
    ZomPanicInfo info{};
    info.kind = item.kind;
    const zc::String expected =
        zc::str("zom: panic: ", item.token, ": <unknown>:0:0: ", item.detail, "\n");
    ZC_EXPECT(panicEntryExitsWithRecord(__zom_panic, info, expected));
  }
}

ZC_TEST("Runtime.PanicAbiWritesStableRecordAndExits101") {
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_ASSERTION;
  info.span = {"assert.zom", 8, 3, 40, 47};
  info.message = "assertion failed";
  info.taskId = 77;

  constexpr auto expected = "zom: panic: assertion: assert.zom:8:3: assertion failed\n"_zc;
  ZC_EXPECT(panicEntryExitsWithRecord(__zom_panic, info, expected));
  ZC_EXPECT(panicEntryExitsWithRecord(__zom_abort_panic, info, expected));
}

ZC_TEST("Runtime.PanicAcceptsNullMetadata") {
  constexpr auto expected = "zom: panic: runtime: <unknown>:0:0: <panic payload unavailable>\n"_zc;
  ZC_EXPECT(panicEntryExitsWithRecord(__zom_panic, nullptr, expected));
  ZC_EXPECT(panicEntryExitsWithRecord(__zom_abort_panic, nullptr, expected));
}

ZC_TEST("Runtime.PanicPrintsEmptyStringsAndUsesKindSpecificDetail") {
  int payload = 1;
  int backtrace = 2;
  ZomPanicInfo emptyStrings{};
  emptyStrings.kind = ZOM_PANIC_RUNTIME;
  emptyStrings.span.file = "";
  emptyStrings.message = "";
  emptyStrings.payload = &payload;
  emptyStrings.backtrace = &backtrace;
  ZC_EXPECT(panicEntryExitsWithRecord(
      __zom_panic, emptyStrings, "zom: panic: runtime: :0:0: <panic payload unavailable>\n"_zc));

  ZomPanicInfo forcedUnwrap{};
  forcedUnwrap.kind = ZOM_PANIC_FORCED_UNWRAP;
  forcedUnwrap.span.file = "unwrap.zom";
  forcedUnwrap.message = "ignored message";
  forcedUnwrap.payload = "boom";
  ZC_EXPECT(
      panicEntryExitsWithRecord(__zom_panic, forcedUnwrap,
                                "zom: panic: forced-unwrap: unwrap.zom:0:0: residual = boom\n"_zc));

  ZomPanicInfo forcedUnwrapEmpty{};
  forcedUnwrapEmpty.kind = ZOM_PANIC_FORCED_UNWRAP;
  forcedUnwrapEmpty.message = "ignored message";
  forcedUnwrapEmpty.payload = "";
  ZC_EXPECT(panicEntryExitsWithRecord(
      __zom_panic, forcedUnwrapEmpty,
      "zom: panic: forced-unwrap: <unknown>:0:0: residual = <panic payload unavailable>\n"_zc));

  ZomPanicInfo forcedCast{};
  forcedCast.kind = ZOM_PANIC_FORCED_CAST;
  forcedCast.span.file = "cast.zom";
  forcedCast.span.line = 4;
  forcedCast.span.column = 9;
  forcedCast.message = "i64 as! u8";
  forcedCast.payload = &payload;
  ZC_EXPECT(panicEntryExitsWithRecord(
      __zom_panic, forcedCast, "zom: panic: forced-cast: cast.zom:4:9: cast i64 as! u8\n"_zc));

  ZomPanicInfo forcedCastEmpty{};
  forcedCastEmpty.kind = ZOM_PANIC_FORCED_CAST;
  forcedCastEmpty.message = "";
  forcedCastEmpty.payload = &payload;
  ZC_EXPECT(panicEntryExitsWithRecord(
      __zom_panic, forcedCastEmpty,
      "zom: panic: forced-cast: <unknown>:0:0: cast <panic payload unavailable>\n"_zc));
}

ZC_TEST("Runtime.PanicReportsUnsignedFieldsAndEscapesCrLf") {
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_RUNTIME;
  info.span = {nullptr, UINT32_MAX, UINT32_MAX, UINT32_MAX, 5};
  info.taskId = UINT64_MAX;
  ZC_EXPECT(panicEntryExitsWithRecord(
      __zom_panic, info,
      "zom: panic: runtime: <unknown>:4294967295:4294967295: <panic payload unavailable>\n"_zc));

  ZomPanicInfo escaped{};
  escaped.kind = ZOM_PANIC_RUNTIME;
  escaped.span = {"a\rb\nc", 1, 2, 0, 0};
  escaped.message = "x\ry\nz";
  ZC_EXPECT(panicEntryExitsWithRecord(__zom_panic, escaped,
                                      "zom: panic: runtime: a\\rb\\nc:1:2: x\\ry\\nz\n"_zc));
}

ZC_TEST("Runtime.PanicPreservesUtf8Scalars") {
  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_EXPLICIT;
  info.span = {"\xE8\xB7\xAF\xE5\xBE\x84/\xC3\xA9\xF0\x9F\x98\x80", 3, 1, 0, 0};
  info.message = "\xE6\xB6\x88\xE6\x81\xAF \xF0\x9F\x98\x80";
  ZC_EXPECT(panicEntryExitsWithRecord(
      __zom_panic, info,
      "zom: panic: explicit-panic: \xE8\xB7\xAF\xE5\xBE\x84/\xC3\xA9\xF0\x9F\x98\x80:3:1: "
      "\xE6\xB6\x88\xE6\x81\xAF \xF0\x9F\x98\x80\n"_zc));

  // Valid boundary scalars exercise the overlong, surrogate, and maximum
  // code point guards in the UTF-8 scanner.
  ZomPanicInfo boundaries{};
  boundaries.kind = ZOM_PANIC_EXPLICIT;
  boundaries.span.file = "\xE0\xA0\x80\xED\x9F\xBF";
  boundaries.message = "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF";
  ZC_EXPECT(panicEntryExitsWithRecord(__zom_panic, boundaries,
                                      "zom: panic: explicit-panic: \xE0\xA0\x80\xED\x9F\xBF:0:0: "
                                      "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF\n"_zc));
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

ZC_TEST("Runtime.PanicExits101WhenSigabrtIsBlockedAndIgnored") {
  ZC_EXPECT(panicEntryExitsWithRecord(
      blockedAndIgnoredPanic, nullptr,
      "zom: panic: runtime: <unknown>:0:0: <panic payload unavailable>\n"_zc));
}

ZC_TEST("Runtime.PanicBoundsFileAndCrLfExpansionWithinBuffer") {
  constexpr auto kPrefix = "zom: panic: forced-unwrap: "_zc;
  constexpr auto kMaxSuffix = ":4294967295:4294967295: residual = "_zc;

  char crPath[kFileOutputLimit + 1];
  for (size_t index = 0; index < kFileOutputLimit; ++index) { crPath[index] = '\r'; }
  crPath[kFileOutputLimit] = '\0';

  char crlfPath[kFileOutputLimit + 1];
  for (size_t index = 0; index < kFileOutputLimit; ++index) {
    crlfPath[index] = (index % 2 == 0) ? '\r' : '\n';
  }
  crlfPath[kFileOutputLimit] = '\0';

  char marginals[kDetailInputLimit + 1];
  for (size_t index = 0; index < kDetailInputLimit; ++index) {
    marginals[index] = (index % 2 == 0) ? '\r' : '\n';
  }
  marginals[kDetailInputLimit] = '\0';

  char allCr[kDetailInputLimit + 1];
  for (size_t index = 0; index < kDetailInputLimit; ++index) { allCr[index] = '\r'; }
  allCr[kDetailInputLimit] = '\0';

  char allLf[kDetailInputLimit + 1];
  for (size_t index = 0; index < kDetailInputLimit; ++index) { allLf[index] = '\n'; }
  allLf[kDetailInputLimit] = '\0';

  const size_t skeletonWithoutNewline = kPrefix.size() + kMaxSuffix.size();
  const size_t detailBudget = kPanicBufferSize - skeletonWithoutNewline - kFileOutputLimit - 1;
  const size_t maxEscapedDetail = (detailBudget / 2) * 2;

  const struct {
    const char* file;
    bool fileAlternating;
    const char* payload;
    bool detailAlternating;
    char detailLetter;
  } cases[] = {
      {crPath, false, marginals, true, 0}, {crPath, false, allCr, false, 'r'},
      {crPath, false, allLf, false, 'n'},  {crlfPath, true, marginals, true, 0},
      {crlfPath, true, allCr, false, 'r'}, {crlfPath, true, allLf, false, 'n'},
  };
  for (const auto& item : cases) {
    ZomPanicInfo info{};
    info.kind = ZOM_PANIC_FORCED_UNWRAP;
    info.span.file = item.file;
    info.span.line = UINT32_MAX;
    info.span.column = UINT32_MAX;
    info.payload = item.payload;
    int status = 0;
    const zc::String actual = captureStderrChild([&] { __zom_panic(&info); }, &status);
    ZC_EXPECT(WIFEXITED(status));
    ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
    ZC_EXPECT(actual.size() <= kPanicBufferSize);
    ZC_EXPECT(actual.endsWith("\n"_zc));
    for (size_t index = 0; index + 1 < actual.size(); ++index) { ZC_EXPECT(actual[index] != '\n'); }
    ZC_EXPECT(isValidUtf8(actual));

    zc::ArrayPtr<const char> fileOutput;
    zc::ArrayPtr<const char> detailOutput;
    ZC_EXPECT(splitRecord(actual, kPrefix, kMaxSuffix, &fileOutput, &detailOutput));
    ZC_EXPECT(fileOutput.size() == kFileOutputLimit);
    ZC_EXPECT(detailOutput.size() == maxEscapedDetail);
    if (item.fileAlternating) {
      ZC_EXPECT(isAlternatingCrLfArray(fileOutput));
    } else {
      ZC_EXPECT(isEscapedPairArray(fileOutput, 'r'));
    }
    if (item.detailAlternating) {
      ZC_EXPECT(isAlternatingCrLfArray(detailOutput));
    } else {
      ZC_EXPECT(isEscapedPairArray(detailOutput, item.detailLetter));
    }
  }
}

ZC_TEST("Runtime.PanicBoundsDetailOutputAt7104BytesAcrossKinds") {
  constexpr auto kPrefix = "zom: panic: explicit-panic: "_zc;
  constexpr auto kSuffix = ":4294967295:4294967295: "_zc;
  constexpr size_t kMaxDetailOutputBytes = 7104;

  char crlfPath[kFileOutputLimit + 1];
  for (size_t index = 0; index < kFileOutputLimit; ++index) {
    crlfPath[index] = (index % 2 == 0) ? '\r' : '\n';
  }
  crlfPath[kFileOutputLimit] = '\0';

  char crlfPayload[kDetailInputLimit + 1];
  for (size_t index = 0; index < kDetailInputLimit; ++index) {
    crlfPayload[index] = (index % 2 == 0) ? '\r' : '\n';
  }
  crlfPayload[kDetailInputLimit] = '\0';

  ZomPanicInfo info{};
  info.kind = ZOM_PANIC_EXPLICIT;
  info.span.file = crlfPath;
  info.span.line = UINT32_MAX;
  info.span.column = UINT32_MAX;
  info.message = crlfPayload;

  int status = 0;
  const zc::String actual = captureStderrChild([&] { __zom_panic(&info); }, &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  ZC_EXPECT(actual.size() <= kPanicBufferSize);
  ZC_EXPECT(actual.endsWith("\n"_zc));
  for (size_t index = 0; index + 1 < actual.size(); ++index) { ZC_EXPECT(actual[index] != '\n'); }
  ZC_EXPECT(isValidUtf8(actual));
  zc::ArrayPtr<const char> fileOutput;
  zc::ArrayPtr<const char> detailOutput;
  ZC_EXPECT(splitRecord(actual, kPrefix, kSuffix, &fileOutput, &detailOutput));
  ZC_EXPECT(fileOutput.size() == kFileOutputLimit);
  ZC_EXPECT(isAlternatingCrLfArray(fileOutput));
  ZC_EXPECT(detailOutput.size() == kMaxDetailOutputBytes);
  ZC_EXPECT(isAlternatingCrLfArray(detailOutput));

  // A three-byte scalar that would cross the 7,104-byte detail output cap is
  // never split; escaping stops before it.
  char scalarPayload[kDetailInputLimit + 1];
  size_t cursor = 0;
  for (size_t pair = 0; pair < 1775; ++pair) {
    scalarPayload[cursor++] = '\r';
    scalarPayload[cursor++] = '\n';
  }
  scalarPayload[cursor++] = '\r';
  scalarPayload[cursor++] = '\xE2';
  scalarPayload[cursor++] = '\x82';
  scalarPayload[cursor++] = '\xAC';
  scalarPayload[cursor] = '\0';

  ZomPanicInfo scalarInfo = info;
  scalarInfo.message = scalarPayload;
  const zc::String scalarActual = captureStderrChild([&] { __zom_panic(&scalarInfo); }, &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  ZC_EXPECT(scalarActual.size() <= kPanicBufferSize);
  ZC_EXPECT(scalarActual.endsWith("\n"_zc));
  for (size_t index = 0; index + 1 < scalarActual.size(); ++index) {
    ZC_EXPECT(scalarActual[index] != '\n');
  }
  ZC_EXPECT(isValidUtf8(scalarActual));
  ZC_EXPECT(splitRecord(scalarActual, kPrefix, kSuffix, &fileOutput, &detailOutput));
  ZC_EXPECT(fileOutput.size() == kFileOutputLimit);
  ZC_EXPECT(detailOutput.size() == kMaxDetailOutputBytes - 2);
  ZC_EXPECT(isAlternatingCrLfArray(detailOutput.first(detailOutput.size() - 2)));
  ZC_EXPECT(detailOutput[detailOutput.size() - 2] == '\\');
  ZC_EXPECT(detailOutput[detailOutput.size() - 1] == 'r');
}

ZC_TEST("Runtime.PanicStopsBeforeMalformedUtf8Bytes") {
  const struct {
    const char* message;
    const char* expectedRecord;
  } cases[] = {
      {"\x80tail", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xFE", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xFF", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xC0\xAF", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xC3", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xE2\x82", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xED\xA0\x80", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xF4\x90\x80\x80", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"\xF8\x80\x80\x80\x80", "zom: panic: runtime: bad.zom:2:3: \n"},
      {"ok\x80tail", "zom: panic: runtime: bad.zom:2:3: ok\n"},
      {"ok\xE2\x82", "zom: panic: runtime: bad.zom:2:3: ok\n"},
  };
  for (const auto& item : cases) {
    ZomPanicInfo info{};
    info.kind = ZOM_PANIC_RUNTIME;
    info.span = {"bad.zom", 2, 3, 0, 0};
    info.message = item.message;
    ZC_EXPECT(panicEntryExitsWithRecord(__zom_panic, info, zc::StringPtr(item.expectedRecord)));
  }

  ZomPanicInfo fileInfo{};
  fileInfo.kind = ZOM_PANIC_RUNTIME;
  fileInfo.span = {"ok\x80.zom", 1, 1, 0, 0};
  fileInfo.message = "detail";
  ZC_EXPECT(
      panicEntryExitsWithRecord(__zom_panic, fileInfo, "zom: panic: runtime: ok:1:1: detail\n"_zc));
}

ZC_TEST("Runtime.PanicBoundsUtf8ScalarsAtComponentAndInputLimits") {
  constexpr auto kPrefix = "zom: panic: forced-unwrap: "_zc;
  constexpr auto kSuffix = ":0:0: residual = "_zc;

  // A 1,200-byte path of 3-byte scalars truncates at 1,023 output bytes,
  // stopping before the scalar that would cross the 1,024-byte file budget.
  char threeBytePath[1200 + 1];
  const char threeByteScalar[] = "\xE2\x82\xAC";
  for (size_t index = 0; index < 400; ++index) {
    threeBytePath[index * 3] = threeByteScalar[0];
    threeBytePath[index * 3 + 1] = threeByteScalar[1];
    threeBytePath[index * 3 + 2] = threeByteScalar[2];
  }
  threeBytePath[1200] = '\0';

  ZomPanicInfo fileBound{};
  fileBound.kind = ZOM_PANIC_FORCED_UNWRAP;
  fileBound.span.file = threeBytePath;
  fileBound.payload = "ok";
  int status = 0;
  zc::String actual = captureStderrChild([&] { __zom_panic(&fileBound); }, &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  ZC_EXPECT(actual.size() <= kPanicBufferSize);
  zc::ArrayPtr<const char> fileOutput;
  zc::ArrayPtr<const char> detailOutput;
  ZC_EXPECT(splitRecord(actual, kPrefix, kSuffix, &fileOutput, &detailOutput));
  ZC_EXPECT(fileOutput.size() == 1023);
  ZC_EXPECT(isValidUtf8(actual));
  ZC_EXPECT(detailOutput.size() == 2);
  ZC_EXPECT(detailOutput[0] == 'o' && detailOutput[1] == 'k');

  // A 1,200-byte path of 4-byte scalars fills the 1,024-byte budget exactly.
  char fourBytePath[1200 + 1];
  const char fourByteScalar[] = "\xF0\x9F\x98\x80";
  for (size_t index = 0; index < 300; ++index) {
    for (size_t offset = 0; offset < 4; ++offset) {
      fourBytePath[index * 4 + offset] = fourByteScalar[offset];
    }
  }
  fourBytePath[1200] = '\0';
  ZomPanicInfo fourByteInfo{};
  fourByteInfo.kind = ZOM_PANIC_FORCED_UNWRAP;
  fourByteInfo.span.file = fourBytePath;
  fourByteInfo.payload = "ok";
  actual = captureStderrChild([&] { __zom_panic(&fourByteInfo); }, &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  ZC_EXPECT(splitRecord(actual, kPrefix, kSuffix, &fileOutput, &detailOutput));
  ZC_EXPECT(fileOutput.size() == kFileOutputLimit);
  ZC_EXPECT(isValidUtf8(actual));

  // The 4,096-byte input scan cap limits an ASCII payload to 4,096 bytes.
  char asciiPayload[kDetailInputLimit + 256 + 1];
  for (size_t index = 0; index < kDetailInputLimit + 256; ++index) { asciiPayload[index] = 'a'; }
  asciiPayload[kDetailInputLimit + 256] = '\0';
  ZomPanicInfo asciiInfo{};
  asciiInfo.kind = ZOM_PANIC_FORCED_UNWRAP;
  asciiInfo.payload = asciiPayload;
  actual = captureStderrChild([&] { __zom_panic(&asciiInfo); }, &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  ZC_EXPECT(splitRecord(actual, kPrefix, kSuffix, &fileOutput, &detailOutput));
  ZC_EXPECT(detailOutput.size() == kDetailInputLimit);
  ZC_EXPECT(isValidUtf8(actual));

  // A multi-byte scalar that would cross the 4,096-byte input cap is not split.
  char multiPayload[kDetailInputLimit + 4];
  for (size_t index = 0; index < 1365; ++index) {
    multiPayload[index * 3] = threeByteScalar[0];
    multiPayload[index * 3 + 1] = threeByteScalar[1];
    multiPayload[index * 3 + 2] = threeByteScalar[2];
  }
  multiPayload[4095] = '\xC3';
  multiPayload[4096] = '\xA9';
  multiPayload[4097] = '\0';
  ZomPanicInfo multiInfo{};
  multiInfo.kind = ZOM_PANIC_FORCED_UNWRAP;
  multiInfo.payload = multiPayload;
  actual = captureStderrChild([&] { __zom_panic(&multiInfo); }, &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  ZC_EXPECT(splitRecord(actual, kPrefix, kSuffix, &fileOutput, &detailOutput));
  ZC_EXPECT(detailOutput.size() == 4095);
  ZC_EXPECT(isValidUtf8(actual));
}

ZC_TEST("Runtime.ConcurrentPanicsWriteOneCompleteRecord") {
  constexpr size_t kThreadCount = 8;
  int ready = 0;
  int go = 0;
  int status = 0;
  const zc::String actual = captureStderrChild(
      [&] {
        zc::Own<zc::Thread> workers[kThreadCount];
        for (size_t worker = 0; worker < kThreadCount; ++worker) {
          workers[worker] = zc::heap<zc::Thread>([worker, &ready, &go] {
            __atomic_fetch_add(&ready, 1, __ATOMIC_RELEASE);
            while (__atomic_load_n(&go, __ATOMIC_ACQUIRE) == 0) {
#if defined(__x86_64__)
              __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__)
              __asm__ volatile("yield" ::: "memory");
#endif
            }
            concurrentPanicEntry(worker);
          });
        }
        while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != static_cast<int>(kThreadCount)) {
#if defined(__x86_64__)
          __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__)
          __asm__ volatile("yield" ::: "memory");
#endif
        }
        __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
        for (;;) {
#if defined(__x86_64__)
          __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__)
          __asm__ volatile("yield" ::: "memory");
#endif
        }
      },
      &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  bool matched = false;
  for (size_t worker = 0; worker < kThreadCount; ++worker) {
    const zc::String expected = zc::str("zom: panic: runtime: concurrent.zom:7:3: writer-",
                                        static_cast<uint64_t>(worker), "\n");
    matched = matched || actual == expected;
  }
  ZC_EXPECT(matched);
  ZC_EXPECT(actual.size() <= kPanicBufferSize);
  ZC_EXPECT(isValidUtf8(actual));
  size_t newlineCount = 0;
  for (size_t index = 0; index < actual.size(); ++index) {
    if (actual[index] == '\n') { ++newlineCount; }
  }
  ZC_EXPECT(newlineCount == 1);
  ZC_EXPECT(actual.endsWith("\n"_zc));
}

ZC_TEST("Runtime.PanicExits101WhenStderrWriteFailsWithEbadf") {
  const int status = captureChildStatus([] {
    zc::miniposix::close(STDERR_FILENO);
    __zom_panic(nullptr);
  });
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
}

ZC_TEST("Runtime.PanicExits101WhenStderrWriteFailsWithEpipe") {
  // Covers the EPIPE return path when SIGPIPE is already ignored by the host.
  int pipeFds[2]{};
  ZC_SYSCALL(zc::miniposix::pipe(pipeFds));
  const int writeFd = pipeFds[1];
  zc::miniposix::close(pipeFds[0]);
  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) { _exit(127); }
    if (dup2(writeFd, STDERR_FILENO) < 0) { _exit(127); }
    zc::miniposix::close(writeFd);
    __zom_panic(nullptr);
  }
  zc::miniposix::close(writeFd);
  int status;
  ZC_SYSCALL(waitpid(child, &status, 0));
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
}

ZC_TEST("Runtime.PanicExits101WithDefaultSigpipeDispositionOnBrokenPipe") {
  int pipeFds[2]{};
  ZC_SYSCALL(zc::miniposix::pipe(pipeFds));
  const int writeFd = pipeFds[1];
  zc::miniposix::close(pipeFds[0]);
  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    if (signal(SIGPIPE, SIG_DFL) == SIG_ERR) { _exit(127); }
    if (dup2(writeFd, STDERR_FILENO) < 0) { _exit(127); }
    zc::miniposix::close(writeFd);
    __zom_panic(nullptr);
  }
  zc::miniposix::close(writeFd);
  int status;
  ZC_SYSCALL(waitpid(child, &status, 0));
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
}

ZC_TEST("Runtime.PanicSkipsAtexitHandlersAndStdioBuffers") {
  char stdioBuffer[256];
  int status = 0;
  const zc::String actual = captureStderrChild(
      [&] {
        if (setvbuf(stderr, stdioBuffer, _IOFBF, sizeof(stdioBuffer)) != 0) { _exit(127); }
        if (atexit(atexitSentinelHandler) != 0) { _exit(127); }
        if (fputs("stdio-sentinel\n", stderr) == EOF) { _exit(127); }
        __zom_panic(nullptr);
      },
      &status);
  ZC_EXPECT(WIFEXITED(status));
  ZC_EXPECT(WEXITSTATUS(status) == kPanicExitStatus);
  ZC_EXPECT(actual == "zom: panic: runtime: <unknown>:0:0: <panic payload unavailable>\n"_zc);
}
#else
ZC_TEST("Runtime.PanicAbiEntrypointsExitWith101") {
  ZC_EXPECT_EXIT(101, __zom_panic(nullptr));
  ZC_EXPECT_EXIT(101, __zom_abort_panic(nullptr));
}
#endif

}  // namespace runtime
}  // namespace zomlang
