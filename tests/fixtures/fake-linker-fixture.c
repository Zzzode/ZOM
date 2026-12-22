/* Copyright (c) 2026 Zode.Z. All rights reserved
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* A real compiled-ELF fake linker driver for the RFC 0043 D3b InvokeLinker test.
 *
 * The D3b path execs the linker driver by a snapshot file descriptor
 * (execveat AT_EMPTY_PATH), which a `#!`-script fd cannot satisfy, so the fake
 * driver must be a real ELF. This program is a normal, dynamically linked libc
 * program (execveat on such an ELF works, as /bin/true demonstrates); it needs
 * no freestanding tricks because it runs as an ordinary child, not inside a
 * sandbox.
 *
 * The behavior is selected at COMPILE TIME via -DZOM_FAKE_LINKER_MODE=<n>, so the
 * production link plan carries no mode token and there is no free-text argument
 * surface at all. The test builds native fixture variants and picks the driver
 * for each case.
 *
 * It does three things the test relies on:
 *   1. Verifies the invocation shape it received: argv must be
 *        <driver> <target flags> -o <out> -e <entry> <inputs...>
 *      and the environment must be empty (the Empty env policy). A structural
 *      violation exits with a distinct code so the test proves argv/env, not
 *      merely "a file was written".
 *   2. Records the full invocation into a sibling "<out>.args" file: an "argc="
 *      line, then every raw token as "arg[<i>]=<token>", then every input path
 *      argument again as "input[<i>] path=<p> size=<n>" (the byte count observed
 *      at exec time). The test rebuilds the exact expected vector and
 *      compares it index by index, and reads the input sizes to prove the
 *      snapshots held the expected bytes.
 *   3. Emulates the compile-time-selected outcome: write a native executable and
 *      exit 0, write a partial output then exit 3, or exit 0 writing no output.
 *
 * Before structural validation, as soon as the output path is
 * available it creates a sibling "<out>.started" marker. The test asserts this
 * marker's ABSENCE to prove the driver was never spawned on the input-revision-
 * mismatch paths (absence of "<out>.args" alone is insufficient, since a process
 * that started but failed a later env/flag check would also leave no ".args").
 * The marker is written before the environment/argc/flag/entry checks precisely
 * so an env or flag regression cannot manufacture a false "never spawned"
 * reading.
 */

/* symlink()/mkdir()/link() (used by the D4 output-invariant variants, modes 3,
 * 5, 6) are POSIX, not ISO C11; request the POSIX surface before any system
 * header. */
#if ZOM_FAKE_LINKER_MODE == 3 || ZOM_FAKE_LINKER_MODE == 5 || ZOM_FAKE_LINKER_MODE == 6
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Modes 3/5/6 exercise the D4 output structural invariants (symlink / directory /
 * hardlink) and need POSIX calls (symlink/mkdir/link) that are not ISO C11. */
#if ZOM_FAKE_LINKER_MODE == 3 || ZOM_FAKE_LINKER_MODE == 5 || ZOM_FAKE_LINKER_MODE == 6
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Compile-time behavior selector. 0 = success, 1 = partial-then-exit-3,
 * 2 = clean exit with no output, 3 = symlink at the output path, 4 = empty
 * regular file, 5 = directory at the output path, 6 = hardlinked regular file
 * (st_nlink > 1). Modes 3-6 exercise the D4 no-follow / regular / non-empty /
 * single-link output invariants. */
#ifndef ZOM_FAKE_LINKER_MODE
#error \
    "ZOM_FAKE_LINKER_MODE must be defined (0=success,1=partial,2=no-output,3=symlink,4=empty,5=dir,6=hardlink,7=invalid-image)"
#endif

#define ZOM_FAKE_LINKER_MODE_SUCCESS 0
#define ZOM_FAKE_LINKER_MODE_PARTIAL 1
#define ZOM_FAKE_LINKER_MODE_NO_OUTPUT 2
#define ZOM_FAKE_LINKER_MODE_SYMLINK 3
#define ZOM_FAKE_LINKER_MODE_EMPTY 4
#define ZOM_FAKE_LINKER_MODE_DIRECTORY 5
#define ZOM_FAKE_LINKER_MODE_HARDLINK 6
#define ZOM_FAKE_LINKER_MODE_INVALID_IMAGE 7
#define ZOM_FAKE_LINKER_MODE_WRONG_INTERPRETER 8

/* The process environment, empty under the Empty subprocess env policy. */
extern char** environ;

/* Distinct, greppable exit codes for structural violations. */
enum {
  kExitOk = 0,
  kExitPartial = 3,
  kExitBadArgc = 40,
  kExitEnvNotEmpty = 41,
  kExitBadOutputFlag = 42,
  kExitBadEntryFlag = 43,
  kExitOutputOpenFailed = 44,
  kExitArgsOpenFailed = 45,
  kExitStartedOpenFailed = 46,
  kExitBadDynamicLinker = 47,
};

/* Creates the empty "<path>.started" spawn-evidence marker. Returns 0 on
 * success. Written as early as possible so its mere existence proves the driver
 * process ran, independent of whether it got far enough to write ".args". */
static int writeStartedMarker(const char* outputPath) {
  char startedPath[4096];
  int n = snprintf(startedPath, sizeof(startedPath), "%s.started", outputPath);
  if (n <= 0 || (size_t)n >= sizeof(startedPath)) { return -1; }
  FILE* marker = fopen(startedPath, "wb");
  if (marker == NULL) { return -1; }
  fclose(marker);
  return 0;
}

/* Keeps the plan's `zom` entry symbol in the success fixture's symbol table. */
#if ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_SUCCESS || \
    ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_WRONG_INTERPRETER
#if defined(__GNUC__) || defined(__clang__)
__attribute__((used, visibility("default")))
#endif
void zom(void) {
}

#if defined(__linux__)
static void put16le(unsigned char* image, size_t offset, unsigned int value) {
  image[offset] = (unsigned char)(value & 0xffu);
  image[offset + 1] = (unsigned char)((value >> 8) & 0xffu);
}

static void put32le(unsigned char* image, size_t offset, uint32_t value) {
  for (size_t index = 0; index < 4; ++index) {
    image[offset + index] = (unsigned char)((value >> (index * 8)) & 0xffu);
  }
}

static void put64le(unsigned char* image, size_t offset, uint64_t value) {
  for (size_t index = 0; index < 8; ++index) {
    image[offset + index] = (unsigned char)((value >> (index * 8)) & 0xffu);
  }
}

/* Reads the host machine word from an ELF64 little-endian header so the
 * synthetic success image matches the host architecture without hardcoding it. */
static int readOwnMachine(const char* selfPath, uint16_t* machine) {
  FILE* in = fopen(selfPath, "rb");
  if (in == NULL) { return -1; }
  unsigned char header[64];
  size_t got = fread(header, 1, sizeof(header), in);
  fclose(in);
  if (got != sizeof(header)) { return -1; }
  if (header[0] != 0x7f || header[1] != 'E' || header[2] != 'L' || header[3] != 'F') { return -1; }
  if (header[4] != 2 || header[5] != 1) { return -1; }
  *machine = (uint16_t)((unsigned int)header[18] | ((unsigned int)header[19] << 8));
  return 0;
}

/* Builds a bounded ELF64 success image with the requested entry symbol, the
 * actual --dynamic-linker path as PT_INTERP, an executable PT_LOAD covering a
 * SHT_PROGBITS/SHF_ALLOC/SHF_EXECINSTR .text section, and the host machine word. */
static int writeElfSuccessImage(const char* outputPath, const char* entrySymbol,
                                const char* interpreterPath, uint16_t machine) {
  const size_t entryLength = strlen(entrySymbol) + 1;
  const size_t interpreterLength = strlen(interpreterPath) + 1;
  const size_t headerSize = 64;
  const size_t programHeaderSize = 56;
  const size_t programHeaderOffset = headerSize;
  const size_t programHeaderCount = 2;
  const size_t interpreterOffset = programHeaderOffset + programHeaderSize * programHeaderCount;
  const size_t symtabOffset = (interpreterOffset + interpreterLength + 7u) & ~(size_t)7u;
  const size_t symbolEntrySize = 24;
  const size_t symbolCount = 2;
  const size_t symtabSize = symbolEntrySize * symbolCount;
  const size_t textOffset = (symtabOffset + symtabSize + 7u) & ~(size_t)7u;
  const size_t textSize = 16;
  const uint64_t textAddress = 0x1000;
  const size_t strtabOffset = (textOffset + textSize + 7u) & ~(size_t)7u;
  const size_t strtabSize = 1 + entryLength;
  const size_t sectionHeaderOffset = (strtabOffset + strtabSize + 7u) & ~(size_t)7u;
  const size_t sectionHeaderSize = 64;
  const size_t sectionCount = 4;
  const size_t totalSize = sectionHeaderOffset + sectionHeaderSize * sectionCount;

  unsigned char* image = (unsigned char*)calloc(1, totalSize);
  if (image == NULL) { return -1; }

  image[0] = 0x7f;
  image[1] = 'E';
  image[2] = 'L';
  image[3] = 'F';
  image[4] = 2;          /* ELFCLASS64 */
  image[5] = 1;          /* ELFDATA2LSB */
  image[6] = 1;          /* EV_CURRENT */
  put16le(image, 16, 2); /* ET_EXEC */
  put16le(image, 18, machine);
  put32le(image, 20, 1); /* EV_CURRENT */
  put64le(image, 24, 0); /* e_entry */
  put64le(image, 32, programHeaderOffset);
  put64le(image, 40, sectionHeaderOffset);
  put32le(image, 48, 0);
  put16le(image, 52, headerSize);
  put16le(image, 54, programHeaderSize);
  put16le(image, 56, (unsigned int)programHeaderCount);
  put16le(image, 58, sectionHeaderSize);
  put16le(image, 60, (unsigned int)sectionCount);
  put16le(image, 62, 0); /* e_shstrndx */

  /* Program header 0: PT_INTERP. */
  put32le(image, programHeaderOffset + 0, 3); /* PT_INTERP */
  put32le(image, programHeaderOffset + 4, 4); /* PF_R */
  put64le(image, programHeaderOffset + 8, interpreterOffset);
  put64le(image, programHeaderOffset + 16, 0);
  put64le(image, programHeaderOffset + 24, 0);
  put64le(image, programHeaderOffset + 32, interpreterLength);
  put64le(image, programHeaderOffset + 40, interpreterLength);
  put64le(image, programHeaderOffset + 48, 1);
  memcpy(image + interpreterOffset, interpreterPath, interpreterLength);

  /* Program header 1: PT_LOAD covering the executable .text section. */
  const size_t loadHeader = programHeaderOffset + programHeaderSize;
  put32le(image, loadHeader + 0, 1); /* PT_LOAD */
  put32le(image, loadHeader + 4, 5); /* PF_R | PF_X */
  put64le(image, loadHeader + 8, textOffset);
  put64le(image, loadHeader + 16, textAddress);
  put64le(image, loadHeader + 24, textAddress);
  put64le(image, loadHeader + 32, textSize);
  put64le(image, loadHeader + 40, textSize);
  put64le(image, loadHeader + 48, 16);

  /* Symbol 0 is the reserved null symbol; symbol 1 is the defined global entry
   * symbol named by the actual -e argument in the executable .text section. */
  const size_t entrySymbolOffset = symtabOffset + symbolEntrySize;
  put32le(image, entrySymbolOffset + 0, 1);
  image[entrySymbolOffset + 4] = 0x12; /* STB_GLOBAL | STT_FUNC */
  image[entrySymbolOffset + 5] = 0;
  put16le(image, entrySymbolOffset + 6, 1);
  put64le(image, entrySymbolOffset + 8, textAddress);
  put64le(image, entrySymbolOffset + 16, textSize);
  memcpy(image + strtabOffset + 1, entrySymbol, entryLength - 1);

  /* Section 1: executable .text (SHT_PROGBITS | SHF_ALLOC | SHF_EXECINSTR). */
  const size_t textSection = sectionHeaderOffset + sectionHeaderSize;
  put32le(image, textSection + 4, 1);
  put64le(image, textSection + 8, 0x6);
  put64le(image, textSection + 16, textAddress);
  put64le(image, textSection + 24, textOffset);
  put64le(image, textSection + 32, textSize);
  put64le(image, textSection + 48, 16);

  /* Section 2: SYMTAB linked to section 3 (STRTAB). */
  const size_t symtabSection = sectionHeaderOffset + sectionHeaderSize * 2;
  put32le(image, symtabSection + 4, 2);
  put64le(image, symtabSection + 24, symtabOffset);
  put64le(image, symtabSection + 32, symtabSize);
  put32le(image, symtabSection + 40, 3);
  put32le(image, symtabSection + 44, 1);
  put64le(image, symtabSection + 48, 8);
  put64le(image, symtabSection + 56, symbolEntrySize);

  /* Section 3: STRTAB. */
  const size_t strtabSection = sectionHeaderOffset + sectionHeaderSize * 3;
  put32le(image, strtabSection + 4, 3);
  put64le(image, strtabSection + 24, strtabOffset);
  put64le(image, strtabSection + 32, strtabSize);
  put64le(image, strtabSection + 48, 1);

  FILE* out = fopen(outputPath, "wb");
  if (out == NULL) {
    free(image);
    return -1;
  }
  const int result = fwrite(image, 1, totalSize, out) == totalSize ? 0 : -1;
  fclose(out);
  free(image);
  return result;
}

#else
/* Copies the verified driver snapshot to `path`, producing a real
 * bounded executable image whose machine and symbol tables D5 can inspect. */
static int copyDriver(const char* driver, const char* path) {
  FILE* in = fopen(driver, "rb");
  if (in == NULL) { return -1; }
  FILE* out = fopen(path, "wb");
  if (out == NULL) {
    fclose(in);
    return -1;
  }
  unsigned char buffer[16384];
  int result = 0;
  for (;;) {
    size_t count = fread(buffer, 1, sizeof(buffer), in);
    if (count > 0 && fwrite(buffer, 1, count, out) != count) {
      result = -1;
      break;
    }
    if (count < sizeof(buffer)) {
      if (ferror(in)) { result = -1; }
      break;
    }
  }
  fclose(out);
  fclose(in);
  return result;
}
#endif
#endif

/* Writes the four-byte ELF magic used by the D4 hardlink-only rejection case. */
#if ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_HARDLINK
static int writeElfMagic(const char* path) {
  FILE* out = fopen(path, "wb");
  if (out == NULL) { return -1; }
  static const unsigned char kElfMagic[4] = {0x7f, 'E', 'L', 'F'};
  size_t wrote = fwrite(kElfMagic, 1, sizeof(kElfMagic), out);
  fclose(out);
  return wrote == sizeof(kElfMagic) ? 0 : -1;
}
#endif

/* Writes partial, non-ELF bytes to `path`. Returns 0 on success. Only the
 * partial variant links this. */
#if ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_PARTIAL || \
    ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_INVALID_IMAGE
static int writePartial(const char* path) {
  FILE* out = fopen(path, "wb");
  if (out == NULL) { return -1; }
  static const char kPartial[] = "partial";
  size_t wrote = fwrite(kPartial, 1, sizeof(kPartial) - 1, out);
  fclose(out);
  return wrote == sizeof(kPartial) - 1 ? 0 : -1;
}
#endif

/* Appends "arg[<i>]=<token>\n" for a raw argv token (the test rebuilds the full
 * expected vector and compares by index). */
static void recordToken(FILE* dump, int index, const char* token) {
  fprintf(dump, "arg[%d]=%s\n", index, token);
}

/* Appends "input[<i>] path=<p> size=<n>\n" for an input path argument, opening
 * it to record the byte count the driver observed at exec time. A size of -1
 * means the path could not be opened. */
static void recordInput(FILE* dump, int index, const char* path) {
  long size = -1;
  FILE* in = fopen(path, "rb");
  if (in != NULL) {
    if (fseek(in, 0, SEEK_END) == 0) { size = ftell(in); }
    fclose(in);
  }
  fprintf(dump, "input[%d] path=%s size=%ld\n", index, path, size);
}

int main(int argc, char** argv) {
  /* Only the minimal check needed to obtain the output path runs before the
   * ".started" marker: a valid production invocation always has at least
   * <driver> <target flags> -o <out>, so once the process is entered with that shape
   * the marker is always created. Environment/flag/entry regressions are
   * validated AFTER the marker, so they can never manufacture a false "never
   * spawned" reading. */
  if (argc < 3) { return kExitBadArgc; }
  int outputFlag = 1;
  while (outputFlag < argc && strcmp(argv[outputFlag], "-o") != 0) { ++outputFlag; }
  if (outputFlag >= argc - 1) { return kExitBadOutputFlag; }
  const char* outputPath = argv[outputFlag + 1];

  /* Earliest spawn evidence available once the output path is known: create
   * "<out>.started". The test asserts this marker's absence to prove the driver
   * was never spawned on input-revision-mismatch paths, and its presence on the
   * success path to anchor that meaning. */
  if (writeStartedMarker(outputPath) != 0) { return kExitStartedOpenFailed; }

  /* Now the full structural validation, after the marker exists. */
  if (environ != NULL && environ[0] != NULL) { return kExitEnvNotEmpty; }
  if (argc < outputFlag + 4) { return kExitBadArgc; }
  if (strcmp(argv[outputFlag + 2], "-e") != 0) { return kExitBadEntryFlag; }

  const char* entrySymbol = argv[outputFlag + 3];
  const char* dynamicLinkerPath = NULL;
  for (int i = 1; i + 1 < argc; ++i) {
    if (strcmp(argv[i], "--dynamic-linker") == 0) { dynamicLinkerPath = argv[i + 1]; }
  }
  (void)dynamicLinkerPath;

  /* Record the full invocation the driver saw, for the test to verify the exact
   * argv. Every token is recorded by index (arg[0]..arg[argc-1]); the input path
   * arguments additionally get an "input[<i>]" line carrying the byte count
   * observed at exec time. Written as a sibling of the output. */
  char argsPath[4096];
  int n = snprintf(argsPath, sizeof(argsPath), "%s.args", outputPath);
  if (n <= 0 || (size_t)n >= sizeof(argsPath)) { return kExitArgsOpenFailed; }
  FILE* dump = fopen(argsPath, "wb");
  if (dump == NULL) { return kExitArgsOpenFailed; }
  fprintf(dump, "argc=%d\n", argc);
  for (int i = 0; i < argc; ++i) { recordToken(dump, i, argv[i]); }
  for (int i = outputFlag + 4; i < argc; ++i) { recordInput(dump, i - outputFlag - 4, argv[i]); }
  fclose(dump);

  (void)entrySymbol;

#if ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_PARTIAL
  if (writePartial(outputPath) != 0) { return kExitOutputOpenFailed; }
  return kExitPartial;
#elif ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_NO_OUTPUT
  return kExitOk;
#elif ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_INVALID_IMAGE
  if (writePartial(outputPath) != 0) { return kExitOutputOpenFailed; }
  return kExitOk;
#elif ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_SYMLINK
  /* Exit zero but make the output path a SYMLINK to a sibling regular file, so
   * the D4 no-follow output capture must refuse it (a symlink is not a regular
   * transaction-owned output). The link target is written first so a
   * symlink-following open would spuriously succeed; the no-follow open must
   * still reject. */
  {
    char targetPath[4096];
    int t = snprintf(targetPath, sizeof(targetPath), "%s.real", outputPath);
    if (t <= 0 || (size_t)t >= sizeof(targetPath)) { return kExitOutputOpenFailed; }
    FILE* target = fopen(targetPath, "wb");
    if (target == NULL) { return kExitOutputOpenFailed; }
    static const unsigned char kElfMagic[4] = {0x7f, 'E', 'L', 'F'};
    (void)fwrite(kElfMagic, 1, sizeof(kElfMagic), target);
    fclose(target);
    if (symlink(targetPath, outputPath) != 0) { return kExitOutputOpenFailed; }
    return kExitOk;
  }
#elif ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_EMPTY
  /* Exit zero but create an EMPTY regular file at the output path, so the D4
   * non-empty invariant must refuse it. (Distinct from mode 2, which writes no
   * output at all - here the entry exists but has zero bytes.) */
  {
    FILE* out = fopen(outputPath, "wb");
    if (out == NULL) { return kExitOutputOpenFailed; }
    fclose(out);
    return kExitOk;
  }
#elif ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_DIRECTORY
  /* Exit zero but create a DIRECTORY at the output path, so the D4 regular-file
   * invariant must refuse it. */
  if (mkdir(outputPath, 0700) != 0) { return kExitOutputOpenFailed; }
  return kExitOk;
#elif ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_HARDLINK
  /* Exit zero, write a regular ELF output, then create a second hard link to it
   * from a sibling path, so the output inode has st_nlink == 2. The D4 sole-link
   * invariant (st_nlink == 1) must refuse it: a multiply-linked inode could be
   * rewritten in place through the external link. */
  {
    if (writeElfMagic(outputPath) != 0) { return kExitOutputOpenFailed; }
    char linkPath[4096];
    int t = snprintf(linkPath, sizeof(linkPath), "%s.hardlink", outputPath);
    if (t <= 0 || (size_t)t >= sizeof(linkPath)) { return kExitOutputOpenFailed; }
    if (link(outputPath, linkPath) != 0) { return kExitOutputOpenFailed; }
    return kExitOk;
  }
#elif ZOM_FAKE_LINKER_MODE == ZOM_FAKE_LINKER_MODE_WRONG_INTERPRETER
  /* Success-like output whose ELF PT_INTERP deliberately disagrees with the
   * plan's verified --dynamic-linker path, so publication must reject it without
   * publishing either final artifact. */
#if defined(__linux__)
  {
    uint16_t machine = 0;
    if (readOwnMachine(argv[0], &machine) != 0 && readOwnMachine("/proc/self/exe", &machine) != 0) {
      return kExitOutputOpenFailed;
    }
    if (writeElfSuccessImage(outputPath, entrySymbol, "/wrong/ld.so", machine) != 0) {
      return kExitOutputOpenFailed;
    }
  }
#else
  if (copyDriver(argv[0], outputPath) != 0) { return kExitOutputOpenFailed; }
#endif
  return kExitOk;
#else
  /* Default success: produce a bounded executable image carrying the planned
   * entry symbol and program interpreter. */
#if defined(__linux__)
  if (dynamicLinkerPath == NULL) { return kExitBadDynamicLinker; }
  uint16_t machine = 0;
  if (readOwnMachine(argv[0], &machine) != 0 && readOwnMachine("/proc/self/exe", &machine) != 0) {
    return kExitOutputOpenFailed;
  }
  if (writeElfSuccessImage(outputPath, entrySymbol, dynamicLinkerPath, machine) != 0) {
    return kExitOutputOpenFailed;
  }
#else
  if (copyDriver(argv[0], outputPath) != 0) { return kExitOutputOpenFailed; }
#endif
  return kExitOk;
#endif
}
