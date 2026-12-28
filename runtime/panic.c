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
#include <stddef.h>
#include <stdlib.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include "runtime/host-coverage.h"

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define ZOM_PANIC_LINUX_RAW 1
#include "runtime/syscall/syscall.h"
#include "runtime/task/task.h"
#elif defined(_WIN32)
#include <io.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

enum {
  kPanicBufferSize = 8192,
  kPanicReservedNewlineBytes = 1,
  kPanicFileOutputLimit = 1024,
  kPanicDetailInputLimit = 4096,
  kMaxDetailOutputBytes = 7104,
  kPanicExitStatus = 101,
};

static const char kPanicDetailUnavailable[] = "<panic payload unavailable>";

// The fixed skeleton including the reserved newline is at most 64 output
// bytes: prefix (12), longest kind token (14), ": " (2), line and column
// (24), longest detail prefix (11), and the newline (1).
static const char* const kPanicKindTokens[] = {
    [ZOM_PANIC_FORCED_UNWRAP] = "forced-unwrap", [ZOM_PANIC_EXPLICIT] = "explicit-panic",
    [ZOM_PANIC_UNREACHABLE] = "unreachable",     [ZOM_PANIC_TODO] = "todo",
    [ZOM_PANIC_ASSERTION] = "assertion",         [ZOM_PANIC_BOUNDS] = "bounds",
    [ZOM_PANIC_OVERFLOW] = "overflow",           [ZOM_PANIC_RUNTIME] = "runtime",
    [ZOM_PANIC_FORCED_CAST] = "forced-cast",
};

// Returns the byte length of the valid UTF-8 scalar at `bytes`, or 0 when the
// input is truncated or malformed. Reading stops at the terminating NUL because
// a NUL byte is never a valid continuation byte.
static size_t utf8ScalarLength(const unsigned char* bytes) {
  const unsigned char lead = bytes[0];
  if (lead == 0) { return 0; }
  if (lead < 0x80) { return 1; }
  size_t length = 0;
  unsigned char secondMin = 0x80;
  unsigned char secondMax = 0xBF;
  if (lead >= 0xC2 && lead <= 0xDF) {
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
    return 0;
  }
  if (bytes[1] < secondMin || bytes[1] > secondMax) { return 0; }
  for (size_t index = 2; index < length; ++index) {
    if ((bytes[index] & 0xC0) != 0x80) { return 0; }
  }
  return length;
}

// Appends one complete UTF-8 scalar when its escaped form fits within `limit`.
// CR and LF expand to two output bytes atomically; no scalar or escape is split.
static int appendEscapedScalar(char* output, size_t* outputLength, size_t limit,
                               const unsigned char* bytes, size_t scalarLength) {
  if (scalarLength == 1 && bytes[0] == '\r') {
    if (*outputLength + 2 > limit) { return 0; }
    output[(*outputLength)++] = '\\';
    output[(*outputLength)++] = 'r';
    return 1;
  }
  if (scalarLength == 1 && bytes[0] == '\n') {
    if (*outputLength + 2 > limit) { return 0; }
    output[(*outputLength)++] = '\\';
    output[(*outputLength)++] = 'n';
    return 1;
  }
  if (*outputLength + scalarLength > limit) { return 0; }
  for (size_t index = 0; index < scalarLength; ++index) {
#ifdef ZOM_FORMAL_CBMC
    // CBMC's conversion check rejects signed-char casts of valid UTF-8 bytes;
    // the union preserves the exact byte bit pattern without a conversion.
    union {
      unsigned char unsignedByte;
      char signedByte;
    } pending;
    pending.unsignedByte = bytes[index];
    output[(*outputLength)++] = pending.signedByte;
#else
    output[(*outputLength)++] = (char)bytes[index];
#endif
  }
  return 1;
}

static size_t appendLiteral(char* output, size_t outputLength, const char* text) {
  while (text[0] != '\0') { output[outputLength++] = *text++; }
  return outputLength;
}

static size_t appendUnsigned(char* output, size_t outputLength, uint32_t value) {
  char digits[10];
  size_t count = 0;
  do {
    digits[count++] = (char)('0' + value % 10);
    value /= 10;
  } while (value != 0);
  while (count != 0) { output[outputLength++] = digits[--count]; }
  return outputLength;
}

// Copies at most `inputLimit` source bytes of complete UTF-8 scalars, escaping
// CR/LF, while keeping the escaped output within `outputLimit`.
static size_t appendEscaped(char* output, size_t outputLength, const char* text, size_t inputLimit,
                            size_t outputLimit) {
  size_t scanned = 0;
  while (scanned < inputLimit && text[scanned] != '\0') {
    const unsigned char* const bytes = (const unsigned char*)text + scanned;
    const size_t scalarLength = utf8ScalarLength(bytes);
    if (scalarLength == 0 || scanned + scalarLength > inputLimit) { break; }
    if (!appendEscapedScalar(output, &outputLength, outputLimit, bytes, scalarLength)) { break; }
    scanned += scalarLength;
  }
  return outputLength;
}

static size_t formatPanic(char* output, const ZomPanicInfo* info) {
  static const ZomPanicInfo fallback = {.kind = ZOM_PANIC_RUNTIME};
  if (info == NULL) { info = &fallback; }
  ZomPanicKind kind = info->kind;
  if (kind > ZOM_PANIC_FORCED_CAST) { kind = ZOM_PANIC_RUNTIME; }

  const size_t totalLimit = kPanicBufferSize - kPanicReservedNewlineBytes;
  size_t length = 0;
  length = appendLiteral(output, length, "zom: panic: ");
  length = appendLiteral(output, length, kPanicKindTokens[kind]);
  length = appendLiteral(output, length, ": ");

  const char* const file = info->span.file == NULL ? "<unknown>" : info->span.file;
  size_t fileLimit = length + kPanicFileOutputLimit;
  if (fileLimit > totalLimit) { fileLimit = totalLimit; }
#ifdef ZOM_FORMAL_CBMC
  // CBMC's conversion check rejects the implementation-defined signed-to-unsigned
  // sentinel `(size_t)-1`; SIZE_MAX is the identical unbounded input limit.
  length = appendEscaped(output, length, file, SIZE_MAX, fileLimit);
#else
  length = appendEscaped(output, length, file, (size_t)-1, fileLimit);
#endif

  output[length++] = ':';
  length = appendUnsigned(output, length, info->span.line);
  output[length++] = ':';
  length = appendUnsigned(output, length, info->span.column);
  length = appendLiteral(output, length, ": ");

  const char* detailPrefix = "";
  const char* detailSource = info->message;
  if (kind == ZOM_PANIC_FORCED_UNWRAP) {
    detailPrefix = "residual = ";
    detailSource = (const char*)info->payload;
  } else if (kind == ZOM_PANIC_FORCED_CAST) {
    detailPrefix = "cast ";
    detailSource = info->message;
  }
  length = appendLiteral(output, length, detailPrefix);
  if (detailSource == NULL || detailSource[0] == '\0') {
    length = appendLiteral(output, length, kPanicDetailUnavailable);
  } else {
    const size_t detailStartOffset = length;
    // Enforce the RFC's 7,104-byte detail share even when a shorter kind
    // token or absent prefix leaves unused bytes in the 64-byte skeleton cap.
    size_t detailLimit = detailStartOffset + kMaxDetailOutputBytes;
    if (detailLimit > totalLimit) { detailLimit = totalLimit; }
    length = appendEscaped(output, length, detailSource, kPanicDetailInputLimit, detailLimit);
  }
  output[length++] = '\n';
  return length;
}

static void writeStderr(const char* data, size_t size) {
#if defined(ZOM_PANIC_LINUX_RAW)
  // Block SIGPIPE for this thread with the raw syscall so a closed reader
  // yields EPIPE and the panic path still exits 101. The mask is not restored
  // because termination follows immediately.
  uint64_t blockedSignal = (uint64_t)1 << 12;
  (void)zomSyscall6(ZOM_SYS_SIGPROCMASK, 0, (int64_t)(intptr_t)&blockedSignal, 0, 8, 0, 0);
#elif !defined(_WIN32)
  (void)signal(SIGPIPE, SIG_IGN);
#endif
  while (size != 0) {
#if defined(ZOM_PANIC_LINUX_RAW)
    const int64_t count = zomSyscall3(ZOM_SYS_WRITE, 2, (int64_t)(intptr_t)data, (int64_t)size);
    if (count == -ZOM_EINTR) { continue; }
#elif defined(_WIN32)
    const int count = _write(2, data, (unsigned int)size);
    if (count < 0 && errno == EINTR) { continue; }
#else
    const ssize_t count = write(STDERR_FILENO, data, size);
    if (count < 0 && errno == EINTR) { continue; }
#endif
    if (count <= 0) { return; }
    data += count;
    size -= (size_t)count;
  }
}

// The first panicking thread writes and terminates the process without
// releasing the lock, so concurrent panics never interleave records.
#if defined(_MSC_VER)
static volatile long gPanicLock = 0;

static void panicLockAcquire(void) {
  while (_InterlockedExchange(&gPanicLock, 1) != 0) {
#if defined(_M_IX86) || defined(_M_X64)
    _mm_pause();
#elif defined(_M_ARM) || defined(_M_ARM64)
    __yield();
#endif
  }
}
#else
static int gPanicLock = 0;

#ifdef ZOM_FORMAL_GENMC
// GenMC skips inline assembly and cannot model the raw syscall ABI. The hook
// observes termination from the winning panic thread so losing threads stop
// spinning without acquiring the lock or writing a second record.
void __zom_genmc_panic_terminated(void);

static void panicLockAcquire(void) {
  while (__atomic_exchange_n(&gPanicLock, 1, __ATOMIC_ACQUIRE) != 0) {
    __zom_genmc_panic_terminated();
  }
}
#else
static void panicLockAcquire(void) {
  while (__atomic_exchange_n(&gPanicLock, 1, __ATOMIC_ACQUIRE) != 0) {
#if defined(__x86_64__)
    __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#endif
  }
}
#endif
#endif

_Noreturn void __zom_panic(const ZomPanicInfo* info) { __zom_abort_panic(info); }

_Noreturn void __zom_abort_panic(const ZomPanicInfo* info) {
  char buffer[kPanicBufferSize];
  const size_t length = formatPanic(buffer, info);
  panicLockAcquire();
  writeStderr(buffer, length);
#if defined(ZOM_RUNTIME_HOST_COVERAGE_TEST)
#if defined(ZOM_PANIC_LINUX_RAW)
  // Raw-clone tasks share the creator's TLS pointer; never touch libc profile,
  // stdio, or TLS state from one.
  if (!zomTaskCurrentThreadIsRaw()) { ZOM_FLUSH_HOST_COVERAGE(); }
#else
  ZOM_FLUSH_HOST_COVERAGE();
#endif
#endif
#if defined(ZOM_PANIC_LINUX_RAW)
  zomExitGroup(kPanicExitStatus);
#elif defined(_WIN32)
  _exit(kPanicExitStatus);
#else
  _Exit(kPanicExitStatus);
#endif
}
