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

#include "runtime/freestanding-alloc.h"

#include <signal.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "runtime/task/task.h"
#include "tests/unittests/runtime/raw-exit-expect.h"
#include "zc/core/memory.h"
#include "zc/core/thread.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace runtime {
namespace {

void fillPattern(unsigned char* bytes, uint64_t size, uint64_t seed) {
  for (uint64_t index = 0; index < size; ++index) {
    bytes[index] = static_cast<unsigned char>((index * 37 + seed) & 0xff);
  }
}

bool checkPattern(const unsigned char* bytes, uint64_t size, uint64_t seed) {
  for (uint64_t index = 0; index < size; ++index) {
    if (bytes[index] != static_cast<unsigned char>((index * 37 + seed) & 0xff)) { return false; }
  }
  return true;
}

#if defined(__linux__)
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
#endif

ZC_TEST("FreestandingAlloc.SmallSizeClassesReturnAlignedWritableBlocks") {
  constexpr uint64_t kSizes[] = {1,  7,  15, 16,  17,  31,   32,   33,   47,
                                 48, 63, 64, 255, 256, 1024, 2048, 4080, 4096};
  for (const uint64_t size : kSizes) {
    unsigned char* block = static_cast<unsigned char*>(__zom_alloc(size));
    ZC_EXPECT(block != nullptr);
    ZC_EXPECT(reinterpret_cast<uintptr_t>(block) % 16 == 0);
    ZC_EXPECT(block != ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL);
    fillPattern(block, size, size);
    ZC_EXPECT(checkPattern(block, size, size));
    __zom_free(block, size);
  }
}

ZC_TEST("FreestandingAlloc.LiveBlocksAreIsolatedAcrossSizeClasses") {
  void* blocks[8]{};
  constexpr uint64_t kSizes[8] = {16, 32, 48, 64, 128, 256, 512, 1024};
  for (size_t index = 0; index < 8; ++index) {
    unsigned char* block = static_cast<unsigned char*>(__zom_alloc(kSizes[index]));
    ZC_EXPECT(block != nullptr);
    ZC_EXPECT(reinterpret_cast<uintptr_t>(block) % 16 == 0);
    fillPattern(block, kSizes[index], index + 1);
    blocks[index] = block;
  }
  for (size_t index = 0; index < 8; ++index) {
    ZC_EXPECT(checkPattern(static_cast<unsigned char*>(blocks[index]), kSizes[index], index + 1));
  }
  for (size_t index = 0; index < 8; ++index) { __zom_free(blocks[index], kSizes[index]); }
}

ZC_TEST("FreestandingAlloc.LargeBlocksUsePageGranularityMappings") {
  constexpr uint64_t kSizes[] = {4097, 8192, 12288, 65537, 1024 * 1024 + 13};
  for (const uint64_t size : kSizes) {
    unsigned char* block = static_cast<unsigned char*>(__zom_alloc(size));
    ZC_EXPECT(block != nullptr);
    ZC_EXPECT(reinterpret_cast<uintptr_t>(block) % 16 == 0);
    block[0] = static_cast<unsigned char>(size);
    block[size / 2] = static_cast<unsigned char>(size >> 8);
    block[size - 1] = static_cast<unsigned char>(size >> 16);
    ZC_EXPECT(block[0] == static_cast<unsigned char>(size));
    ZC_EXPECT(block[size / 2] == static_cast<unsigned char>(size >> 8));
    ZC_EXPECT(block[size - 1] == static_cast<unsigned char>(size >> 16));
    __zom_free(block, size);
  }
}

ZC_TEST("FreestandingAlloc.ZeroSizeReturnsSentinelAndFreeIsSymmetric") {
  void* const sentinel = __zom_alloc(0);
  ZC_EXPECT(sentinel != nullptr);
  ZC_EXPECT(sentinel == ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL);
  ZC_EXPECT(reinterpret_cast<uintptr_t>(sentinel) % 16 == 0);
  __zom_free(sentinel, 0);
  __zom_free(nullptr, 0);
  ZC_EXPECT(__zom_alloc(0) == sentinel);
}

ZC_TEST("FreestandingAlloc.InvalidFreePanicsThroughRawExitPath") {
  constexpr auto invalidMessage = "zom: freestanding free failed: invalid pointer or size\n"_zc;
  constexpr auto overflowMessage = "zom: freestanding allocation failed: size overflow\n"_zc;
  testing::expectRawExitWithMessage([] { __zom_free(nullptr, 16); }, invalidMessage);
  testing::expectRawExitWithMessage(
      [] { __zom_free(ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL, 16); }, invalidMessage);
  testing::expectRawExitWithMessage(
      [] {
        void* block = __zom_alloc(16);
        __zom_free(block, 0);
      },
      invalidMessage);
  testing::expectRawExitWithMessage(
      [] {
        alignas(16) unsigned char storage[32]{};
        __zom_free(storage + 8, 16);
      },
      invalidMessage);
  testing::expectRawExitWithMessage(
      [] {
        void* block = __zom_alloc(16);
        __zom_free(block, UINT64_MAX);
      },
      overflowMessage);
}

ZC_TEST("FreestandingAlloc.SizeOverflowPanicsThroughRawExitPath") {
  constexpr auto overflowMessage = "zom: freestanding allocation failed: size overflow\n"_zc;
  testing::expectRawExitWithMessage([] { (void)__zom_alloc(UINT64_MAX); }, overflowMessage);
  testing::expectRawExitWithMessage([] { (void)__zom_alloc(UINT64_MAX - 8); }, overflowMessage);
  testing::expectRawExitWithMessage([] { (void)__zom_alloc(UINT64_MAX - 4096); }, overflowMessage);
}

#if defined(__linux__)
ZC_TEST("FreestandingAlloc.OutOfMemoryPanicsThroughRawExitPath") {
  constexpr auto message = "zom: freestanding allocation failed: out of memory\n"_zc;
  testing::expectRawExitWithMessage(
      [] {
        const long vmSizeKb = currentVmSizeKb();
        if (vmSizeKb <= 0) { _exit(125); }
        rlimit limit{};
        limit.rlim_cur = static_cast<rlim_t>((vmSizeKb + 64) * 1024);
        limit.rlim_max = limit.rlim_cur;
        if (setrlimit(RLIMIT_AS, &limit) != 0) { _exit(124); }
        (void)__zom_alloc(1024 * 1024);
      },
      message);
}
#endif

ZC_TEST("FreestandingAlloc.MultithreadedStressKeepsTreiberListsConsistent") {
  constexpr size_t kThreadCount = 8;
  constexpr uint64_t kIterations = 3000;
  constexpr size_t kSlots = 6;
  uint32_t failures = 0;
  {
    zc::Own<zc::Thread> workers[kThreadCount];
    for (size_t worker = 0; worker < kThreadCount; ++worker) {
      workers[worker] = zc::heap<zc::Thread>([worker, &failures]() {
        for (uint64_t iteration = 0; iteration < kIterations; ++iteration) {
          void* blocks[kSlots]{};
          uint64_t sizes[kSlots]{};
          for (size_t slot = 0; slot < kSlots; ++slot) {
            if ((iteration + worker) % 97 == 0 && slot == 0) {
              sizes[slot] = 4097 + (iteration % 4) * 1024;
            } else {
              sizes[slot] = 16 * (((iteration + slot * 3 + worker * 5) % 16) + 1);
            }
            unsigned char* block = static_cast<unsigned char*>(__zom_alloc(sizes[slot]));
            if (block == nullptr || reinterpret_cast<uintptr_t>(block) % 16 != 0) {
              __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
              continue;
            }
            const unsigned char marker =
                static_cast<unsigned char>((iteration + slot + worker) & 0xff);
            block[0] = marker;
            block[sizes[slot] - 1] = static_cast<unsigned char>(marker ^ 0x5a);
            if (sizes[slot] >= 64) { block[sizes[slot] / 2] = marker; }
            blocks[slot] = block;
          }
          for (size_t slot = 0; slot < kSlots; ++slot) {
            if (blocks[slot] == nullptr) { continue; }
            const unsigned char marker =
                static_cast<unsigned char>((iteration + slot + worker) & 0xff);
            const unsigned char* block = static_cast<const unsigned char*>(blocks[slot]);
            if (block[0] != marker ||
                block[sizes[slot] - 1] != static_cast<unsigned char>(marker ^ 0x5a) ||
                (sizes[slot] >= 64 && block[sizes[slot] / 2] != marker)) {
              __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
            }
            __zom_free(blocks[slot], sizes[slot]);
          }
        }
      });
    }
  }
  ZC_EXPECT(__atomic_load_n(&failures, __ATOMIC_RELAXED) == 0);
}

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
extern "C" int64_t zomRawTaskFreestandingAllocProbe(int64_t);

ZC_TEST("FreestandingAlloc.RawCloneTaskWithoutTlsCanAllocate") {
  constexpr int64_t kArgument = 3;
  const int64_t expected = zomRawTaskFreestandingAllocProbe(kArgument);
  ZC_EXPECT(expected > 0);
  const int64_t task = __zom_task_spawn(zomRawTaskFreestandingAllocProbe, kArgument);
  ZC_EXPECT(task != 0);
  ZC_EXPECT(__zom_task_join(task) == expected);
}
#endif

}  // namespace
}  // namespace runtime
}  // namespace zomlang
