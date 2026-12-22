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
// See the License for the specific language governing permissions and limitations under
// the License.

#include "runtime/alloc.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#if !_WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "runtime/panic.h"
#include "runtime/task/task.h"
#include "zc/core/exception.h"
#include "zc/core/io.h"
#include "zc/core/miniposix.h"
#include "zc/ztest/test.h"

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ZOM_ALLOC_TEST_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define ZOM_ALLOC_TEST_ASAN 1
#endif
#ifndef ZOM_ALLOC_TEST_ASAN
#define ZOM_ALLOC_TEST_ASAN 0
#endif

namespace zomlang {
namespace runtime {

namespace {

constexpr uint64_t kAlignments[] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096};

void* sentinelFor(uint64_t alignment) {
  return reinterpret_cast<void*>(static_cast<uintptr_t>(0) - static_cast<uintptr_t>(alignment));
}

bool isAligned(const void* pointer, uint64_t alignment) {
  return (reinterpret_cast<uintptr_t>(pointer) % alignment) == 0;
}

void fillPattern(void* pointer, uint64_t size, uint64_t seed) {
  auto* bytes = static_cast<unsigned char*>(pointer);
  for (uint64_t index = 0; index < size; ++index) {
    bytes[index] = static_cast<unsigned char>((index * 37 + seed) & 0xff);
  }
}

bool checkPattern(const void* pointer, uint64_t size, uint64_t seed) {
  const auto* bytes = static_cast<const unsigned char*>(pointer);
  for (uint64_t index = 0; index < size; ++index) {
    if (bytes[index] != static_cast<unsigned char>((index * 37 + seed) & 0xff)) { return false; }
  }
  return true;
}

bool checkZeroed(const void* pointer, uint64_t size) {
  const auto* bytes = static_cast<const unsigned char*>(pointer);
  for (uint64_t index = 0; index < size; ++index) {
    if (bytes[index] != 0) { return false; }
  }
  return true;
}

#if !_WIN32
template <typename Fn>
void expectAbortsWith(Fn&& fn, zc::StringPtr message) {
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
  const bool signaled = WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
  const auto actual = zc::str(stderrOutput.getArray().asChars());
  const auto expected =
      zc::str("panic(kind=runtime, file=<unknown>, line=0, column=0, bytes=0..0, message=", message,
              ", task=0)\n");
  ZC_EXPECT(signaled);
  ZC_EXPECT(actual == expected);
}
#endif

}  // namespace

ZC_TEST("Runtime.AllocReturnsAlignedWritableStorage") {
  for (const uint64_t alignment : kAlignments) {
    for (const uint64_t size :
         {uint64_t{1}, uint64_t{7}, uint64_t{16}, uint64_t{63}, uint64_t{255}, uint64_t{4096}}) {
      void* pointer = __zom_heap_alloc(size, alignment);
      ZC_EXPECT(pointer != nullptr);
      ZC_EXPECT(pointer != sentinelFor(alignment));
      ZC_EXPECT(isAligned(pointer, alignment));
      fillPattern(pointer, size, alignment + size);
      ZC_EXPECT(checkPattern(pointer, size, alignment + size));
      __zom_heap_dealloc(pointer, size, alignment);
    }
  }
}

ZC_TEST("Runtime.AllocZeroedReturnsWritableZeroedStorage") {
  for (const uint64_t alignment :
       {uint64_t{1}, uint64_t{8}, uint64_t{16}, uint64_t{64}, uint64_t{4096}}) {
    void* pointer = __zom_heap_alloc_zeroed(129, alignment);
    ZC_EXPECT(pointer != nullptr);
    ZC_EXPECT(pointer != sentinelFor(alignment));
    ZC_EXPECT(isAligned(pointer, alignment));
    ZC_EXPECT(checkZeroed(pointer, 129));
    fillPattern(pointer, 129, alignment);
    ZC_EXPECT(checkPattern(pointer, 129, alignment));
    __zom_heap_dealloc(pointer, 129, alignment);
  }
}

ZC_TEST("Runtime.ZeroSizeAllocationReturnsCanonicalSentinel") {
  for (const uint64_t alignment : kAlignments) {
    void* allocated = __zom_heap_alloc(0, alignment);
    void* zeroed = __zom_heap_alloc_zeroed(0, alignment);
    void* reallocatedFromNull = __zom_heap_realloc(nullptr, 0, 0, alignment);
    void* reallocatedFromSentinel = __zom_heap_realloc(sentinelFor(alignment), 0, 0, alignment);
    ZC_EXPECT(allocated == sentinelFor(alignment));
    ZC_EXPECT(zeroed == sentinelFor(alignment));
    ZC_EXPECT(reallocatedFromNull == sentinelFor(alignment));
    ZC_EXPECT(reallocatedFromSentinel == sentinelFor(alignment));
    ZC_EXPECT(isAligned(allocated, alignment));
    __zom_heap_dealloc(allocated, 0, alignment);
    __zom_heap_dealloc(zeroed, 0, alignment);
    __zom_heap_dealloc(nullptr, 0, alignment);
  }
}

ZC_TEST("Runtime.ReallocPreservesBytesAndAlignment") {
  for (const uint64_t alignment :
       {uint64_t{1}, uint64_t{8}, uint64_t{16}, uint64_t{64}, uint64_t{4096}}) {
    void* pointer = __zom_heap_alloc(64, alignment);
    ZC_EXPECT(isAligned(pointer, alignment));
    fillPattern(pointer, 64, 11);

    void* grown = __zom_heap_realloc(pointer, 64, 257, alignment);
    ZC_EXPECT(grown != nullptr);
    ZC_EXPECT(isAligned(grown, alignment));
    ZC_EXPECT(checkPattern(grown, 64, 11));
    fillPattern(grown, 257, 23);

    void* shrunk = __zom_heap_realloc(grown, 257, 17, alignment);
    ZC_EXPECT(shrunk != nullptr);
    ZC_EXPECT(isAligned(shrunk, alignment));
    ZC_EXPECT(checkPattern(shrunk, 17, 23));
    __zom_heap_dealloc(shrunk, 17, alignment);
  }
}

ZC_TEST("Runtime.ReallocHandlesNullSentinelAndZeroNewSize") {
  for (const uint64_t alignment : {uint64_t{8}, uint64_t{32}, uint64_t{4096}}) {
    void* fromNull = __zom_heap_realloc(nullptr, 0, 48, alignment);
    ZC_EXPECT(fromNull != nullptr);
    ZC_EXPECT(isAligned(fromNull, alignment));
    fillPattern(fromNull, 48, alignment);
    ZC_EXPECT(checkPattern(fromNull, 48, alignment));
    __zom_heap_dealloc(fromNull, 48, alignment);

    void* fromSentinel = __zom_heap_realloc(sentinelFor(alignment), 0, 48, alignment);
    ZC_EXPECT(fromSentinel != nullptr);
    ZC_EXPECT(isAligned(fromSentinel, alignment));
    fillPattern(fromSentinel, 48, alignment + 1);
    ZC_EXPECT(checkPattern(fromSentinel, 48, alignment + 1));
    void* released = __zom_heap_realloc(fromSentinel, 48, 0, alignment);
    ZC_EXPECT(released == sentinelFor(alignment));
    __zom_heap_dealloc(released, 0, alignment);
  }
}

#if !_WIN32
ZC_TEST("Runtime.AllocatorRejectsInvalidAlignment") {
  constexpr auto message = "allocation alignment must be a nonzero power of two"_zc;
  expectAbortsWith([] { (void)__zom_heap_alloc(16, 0); }, message);
  expectAbortsWith([] { (void)__zom_heap_alloc(16, 3); }, message);
  expectAbortsWith([] { (void)__zom_heap_alloc(16, 6); }, message);
  expectAbortsWith([] { (void)__zom_heap_alloc(16, 12); }, message);
  expectAbortsWith([] { (void)__zom_heap_alloc_zeroed(16, 3); }, message);
  expectAbortsWith([] { (void)__zom_heap_realloc(nullptr, 0, 16, 3); }, message);
  expectAbortsWith([] { __zom_heap_dealloc(nullptr, 0, 3); }, message);
}

ZC_TEST("Runtime.AllocatorRejectsInvalidLayout") {
  constexpr auto layoutMessage = "allocation pointer does not match its recorded layout"_zc;
  constexpr auto alignmentMessage =
      "allocation pointer is not aligned to the requested alignment"_zc;
  alignas(16) unsigned char storage[64]{};
  void* misaligned = storage + 1;
  void* sentinel = sentinelFor(16);
  void* otherSentinel = sentinelFor(32);
  void* lowPointer = reinterpret_cast<void*>(static_cast<uintptr_t>(32));

  // Limited validation rejects sentinel-shape, low-address, and misaligned
  // inputs before reading any metadata. A foreign aligned pointer is outside
  // the live-allocation precondition and is not probed.
  expectAbortsWith([sentinel] { __zom_heap_dealloc(sentinel, 16, 16); }, layoutMessage);
  expectAbortsWith([otherSentinel] { __zom_heap_dealloc(otherSentinel, 0, 16); }, layoutMessage);
  expectAbortsWith([otherSentinel] { __zom_heap_dealloc(otherSentinel, 16, 16); }, layoutMessage);
  expectAbortsWith([otherSentinel] { (void)__zom_heap_realloc(otherSentinel, 0, 32, 16); },
                   layoutMessage);
  expectAbortsWith([lowPointer] { __zom_heap_dealloc(lowPointer, 16, 16); }, layoutMessage);
  expectAbortsWith([lowPointer] { (void)__zom_heap_realloc(lowPointer, 16, 32, 16); },
                   layoutMessage);
  expectAbortsWith([] { __zom_heap_dealloc(nullptr, 16, 16); }, layoutMessage);
  expectAbortsWith([] { (void)__zom_heap_realloc(nullptr, 16, 32, 16); }, layoutMessage);
  expectAbortsWith([sentinel] { (void)__zom_heap_realloc(sentinel, 16, 32, 16); }, layoutMessage);
  expectAbortsWith([misaligned] { __zom_heap_dealloc(misaligned, 16, 16); }, alignmentMessage);
  expectAbortsWith([misaligned] { (void)__zom_heap_realloc(misaligned, 16, 32, 16); },
                   alignmentMessage);
  void* overAligned = __zom_heap_alloc(32, 4096);
  ZC_EXPECT(overAligned != nullptr);
  expectAbortsWith([overAligned] { __zom_heap_dealloc(overAligned, 32, 16); }, layoutMessage);
  expectAbortsWith([overAligned] { (void)__zom_heap_realloc(overAligned, 32, 64, 16); },
                   layoutMessage);
  expectAbortsWith([overAligned] { __zom_heap_dealloc(overAligned, 16, 4096); }, layoutMessage);
  __zom_heap_dealloc(overAligned, 32, 4096);
}

ZC_TEST("Runtime.AllocatorRejectsSizeOverflow") {
  constexpr auto message = "allocation size overflow"_zc;
  expectAbortsWith([] { (void)__zom_heap_alloc(UINT64_MAX, 4096); }, message);
  expectAbortsWith([] { (void)__zom_heap_alloc_zeroed(UINT64_MAX - 8, 4096); }, message);
  expectAbortsWith([] { (void)__zom_heap_realloc(nullptr, 0, UINT64_MAX, 4096); }, message);
}

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
extern "C" int64_t zomRawTaskAllocProbe(int64_t);

ZC_TEST("Runtime.AllocatorRejectsRawTaskThreads") {
  int pipeFds[2]{};
  ZC_SYSCALL(zc::miniposix::pipe(pipeFds));
  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    zc::miniposix::close(pipeFds[0]);
    if (dup2(pipeFds[1], STDERR_FILENO) < 0) { _exit(127); }
    zc::miniposix::close(pipeFds[1]);
    const int64_t task = __zom_task_spawn(zomRawTaskAllocProbe, 0);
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
  ZC_EXPECT(WEXITSTATUS(status) == ZOM_TASK_SPAWN_ABORT_EXIT_STATUS);
  ZC_EXPECT(zc::str(stderrOutput.getArray().asChars()) ==
            "zom: managed allocation is unavailable in a raw task\n"_zc);
}
#endif

#if !ZOM_ALLOC_TEST_ASAN
// AddressSanitizer intercepts an oversized allocation and terminates before
// the runtime can reach its OOM panic unless allocator_may_return_null is
// configured. Debug and release builds exercise the runtime panic path
// directly; sanitizer builds still cover every other allocator branch.
ZC_TEST("Runtime.AllocatorPanicsOnOutOfMemory") {
  constexpr auto message = "allocation failed: out of memory"_zc;
  // Leave room for the alignment slack and metadata header so the request
  // reaches the host allocator and fails there instead of tripping the
  // total-size overflow check on both 32-bit and 64-bit hosts.
  const uint64_t request = static_cast<uint64_t>(SIZE_MAX - 4096);
  expectAbortsWith([] { (void)__zom_heap_alloc(request, 16); }, message);
  expectAbortsWith([] { (void)__zom_heap_alloc_zeroed(request, 16); }, message);
  expectAbortsWith([] { (void)__zom_heap_realloc(nullptr, 0, request, 16); }, message);
}
#endif
#endif

}  // namespace runtime
}  // namespace zomlang
