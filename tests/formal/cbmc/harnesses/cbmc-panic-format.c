// Copyright (c) 2026 Zode.Z. All rights reserved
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
// See the License for the specific language governing permissions and
// limitations under the License.

// Bounded CBMC harness for the panic record formatter in runtime/panic.c.
// Inputs are fixed concrete fixture strings declared in this file; the bounds
// below select the file, detail-input, detail-output, and 8192-byte record
// limits exercised by Stage 1a-0. TCB boundaries: the syscall stub boundary is
// compiled but formatter verification never executes a syscall.

#include <stddef.h>
#include <stdint.h>

#include "runtime/panic.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#define ZOM_E1 "\xF0\x9F\x98\x80"
#define ZOM_E2 ZOM_E1 ZOM_E1
#define ZOM_E4 ZOM_E2 ZOM_E2
#define ZOM_E8 ZOM_E4 ZOM_E4
#define ZOM_E16 ZOM_E8 ZOM_E8
#define ZOM_E32 ZOM_E16 ZOM_E16
#define ZOM_E64 ZOM_E32 ZOM_E32
#define ZOM_E128 ZOM_E64 ZOM_E64
#define ZOM_E256 ZOM_E128 ZOM_E128
#define ZOM_E512 ZOM_E256 ZOM_E256
#define ZOM_E1024 ZOM_E512 ZOM_E512

#define ZOM_N1 "\n"
#define ZOM_N2 ZOM_N1 ZOM_N1
#define ZOM_N4 ZOM_N2 ZOM_N2
#define ZOM_N8 ZOM_N4 ZOM_N4
#define ZOM_N16 ZOM_N8 ZOM_N8
#define ZOM_N32 ZOM_N16 ZOM_N16
#define ZOM_N64 ZOM_N32 ZOM_N32
#define ZOM_N128 ZOM_N64 ZOM_N64
#define ZOM_N256 ZOM_N128 ZOM_N128
#define ZOM_N512 ZOM_N256 ZOM_N256
#define ZOM_N1024 ZOM_N512 ZOM_N512
#define ZOM_N2048 ZOM_N1024 ZOM_N1024
#define ZOM_N4096 ZOM_N2048 ZOM_N2048

static const char kFileLong[] = ZOM_E512;
static const char kDetailUtf8[] = ZOM_E1024 ZOM_E256 ZOM_E16 ZOM_E4;
static const char kDetailNewlines[] = ZOM_N4096;

static int cbmc_byte_is(const char* bytes, size_t index, unsigned char expected) {
  union {
    char signedByte;
    unsigned char unsignedByte;
  } value;
  value.signedByte = bytes[index];
  return value.unsignedByte == expected;
}

static int cbmc_bytes_equal(const char* left, const char* right, size_t count) {
  for (size_t index = 0; index < count; ++index) {
    if (left[index] != right[index]) { return 0; }
  }
  return 1;
}

// TCB boundary: the syscall stub is linked so the panic unit is complete, but
// formatPanic is a pure formatter and must never reach the exit path.
void __zom_cbmc_on_exit_group(int64_t status) {
  (void)status;
  __CPROVER_assert(0, "formatter must not call exit group");
  __CPROVER_assume(0);
}

int cbmc_harness(void) {
  char buffer[8192];
  size_t length = 0;
  {
    ZomPanicInfo info = {0};
    length = formatPanic(buffer, NULL);
    static const char expected[] =
        "zom: panic: runtime: <unknown>:0:0: <panic payload unavailable>\n";
    __CPROVER_assert(length == 64, "null info length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 64), "null info content");
    ZOM_COVER(length == 64 && buffer[63] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_EXPLICIT;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message = NULL;
    length = formatPanic(buffer, &info);
    static const char expected[] =
        "zom: panic: explicit-panic: x.c:7:3: <panic payload unavailable>\n";
    __CPROVER_assert(length == 65, "null message length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 65), "null message content");
    ZOM_COVER(length == 65 && buffer[64] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_EXPLICIT;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message = "";
    length = formatPanic(buffer, &info);
    static const char expected[] =
        "zom: panic: explicit-panic: x.c:7:3: <panic payload unavailable>\n";
    __CPROVER_assert(length == 65, "empty message length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 65), "empty message content");
    ZOM_COVER(length == 65 && buffer[64] == '\n' && info.message[0] == '\0');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = 200;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message = "boom";
    length = formatPanic(buffer, &info);
    static const char expected[] = "zom: panic: runtime: x.c:7:3: boom\n";
    __CPROVER_assert(length == 35, "out of range kind length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 35), "out of range kind content");
    ZOM_COVER(length == 35 && buffer[34] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_FORCED_CAST;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message = "casted";
    length = formatPanic(buffer, &info);
    static const char expected[] = "zom: panic: forced-cast: x.c:7:3: cast casted\n";
    __CPROVER_assert(length == 46, "forced cast length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 46), "forced cast content");
    ZOM_COVER(length == 46 && buffer[45] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_FORCED_UNWRAP;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message = "ignored";
    info.payload = "payload-value";
    length = formatPanic(buffer, &info);
    static const char expected[] = "zom: panic: forced-unwrap: x.c:7:3: residual = payload-value\n";
    __CPROVER_assert(length == 61, "forced unwrap length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 61), "forced unwrap content");
    ZOM_COVER(length == 61 && buffer[60] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_TODO;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message = "a\r\nb";
    length = formatPanic(buffer, &info);
    static const char expected[] = "zom: panic: todo: x.c:7:3: a\\r\\nb\n";
    __CPROVER_assert(length == 34, "crlf length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 34), "crlf content");
    ZOM_COVER(length == 34 && buffer[33] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_TODO;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message = "a\r\nb\xE2\x82";
    length = formatPanic(buffer, &info);
    static const char expected[] = "zom: panic: todo: x.c:7:3: a\\r\\nb\n";
    __CPROVER_assert(length == 34, "truncated utf8 length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 34), "truncated utf8 content");
    ZOM_COVER(length == 34 && buffer[33] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_TODO;
    info.span.file = "x.c";
    info.span.line = 7;
    info.span.column = 3;
    info.message =
        "\x80"
        "bad";
    length = formatPanic(buffer, &info);
    static const char expected[] = "zom: panic: todo: x.c:7:3: \n";
    __CPROVER_assert(length == 28, "invalid lead length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 28), "invalid lead content");
    ZOM_COVER(length == 28 && buffer[27] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_TODO;
    info.span.file = "x.c";
    info.span.line = UINT32_MAX;
    info.span.column = UINT32_MAX;
    info.message = "x";
    length = formatPanic(buffer, &info);
    static const char expected[] = "zom: panic: todo: x.c:4294967295:4294967295: x\n";
    __CPROVER_assert(length == 47, "ten digit line and column length");
    __CPROVER_assert(cbmc_bytes_equal(buffer, expected, 47), "ten digit line and column content");
    ZOM_COVER(length == 47 && buffer[46] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_EXPLICIT;
    info.span.file = kFileLong;
    info.span.line = 1;
    info.span.column = 1;
    info.message = kDetailUtf8;
    length = formatPanic(buffer, &info);
    __CPROVER_assert(length == 5155, "file cap and detail input limit length");
    __CPROVER_assert(cbmc_byte_is(buffer, 28, 0xF0), "file utf8 scalar starts at offset 28");
    __CPROVER_assert(cbmc_byte_is(buffer, 1051, 0x80), "file keeps whole 1024-byte scalars");
    __CPROVER_assert(buffer[1052] == ':', "file cap closes with colon");
    __CPROVER_assert(cbmc_byte_is(buffer, 1058, 0xF0), "detail utf8 scalar starts at offset 1058");
    __CPROVER_assert(cbmc_byte_is(buffer, 5153, 0x80), "detail keeps whole 4096 input bytes");
    __CPROVER_assert(buffer[5154] == '\n', "detail input trailing newline");
    ZOM_COVER(length == 5155 && buffer[1052] == ':' && buffer[5154] == '\n');
  }
  {
    ZomPanicInfo info = {0};
    info.kind = ZOM_PANIC_FORCED_UNWRAP;
    info.span.file = kFileLong;
    info.span.line = UINT32_MAX;
    info.span.column = UINT32_MAX;
    info.message = "ignored";
    info.payload = kDetailNewlines;
    length = formatPanic(buffer, &info);
    __CPROVER_assert(length == 8191, "maximum record length");
    __CPROVER_assert(length <= 8192, "maximum record fits the buffer");
    __CPROVER_assert(buffer[1086] == '\\' && buffer[1087] == 'n', "detail starts at offset 1086");
    __CPROVER_assert(buffer[8188] == '\\' && buffer[8189] == 'n', "detail ends at cap");
    __CPROVER_assert(buffer[8190] == '\n', "maximum record trailing newline");
    ZOM_COVER(length == 8191 && buffer[8190] == '\n');
  }
  return 0;
}
