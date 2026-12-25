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

#include "runtime/refcount.h"

#include <stdint.h>

#include "runtime/freestanding-alloc.h"
#include "tests/unittests/runtime/raw-exit-expect.h"
#include "zc/core/memory.h"
#include "zc/core/thread.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace runtime {
namespace {

uint64_t loadCount(const ZomRefCount* ref) {
  return __atomic_load_n(&ref->count, __ATOMIC_RELAXED);
}

struct DestroyRecorder {
  int calls;
  void* payload;
};

struct RefCountBlock {
  ZomRefCount ref;
  DestroyRecorder* recorder;
};

void destroyPayload(void* payload) {
  RefCountBlock* block = static_cast<RefCountBlock*>(payload);
  block->recorder->calls += 1;
  block->recorder->payload = payload;
  block->recorder->calls += 100;
}

ZC_TEST("RefCount.InitRetainReleaseTracksCount") {
  ZomRefCount ref{};
  zomRefCountInit(&ref, 3);
  ZC_EXPECT(loadCount(&ref) == 3);
  ZC_EXPECT(zomRefCountRelease(&ref) == 0);
  ZC_EXPECT(loadCount(&ref) == 2);
  zomRefCountRetain(&ref);
  ZC_EXPECT(loadCount(&ref) == 3);
  ZC_EXPECT(zomRefCountRelease(&ref) == 0);
  ZC_EXPECT(zomRefCountRelease(&ref) == 0);
  ZC_EXPECT(loadCount(&ref) == 1);
  ZC_EXPECT(zomRefCountRelease(&ref) == 1);
  ZC_EXPECT(loadCount(&ref) == 0);
}

ZC_TEST("RefCount.FinalReleaseDestroysPayloadAndReturnsBlockToPool") {
  DestroyRecorder recorder{0, nullptr};
  RefCountBlock* block = static_cast<RefCountBlock*>(__zom_alloc(sizeof(RefCountBlock)));
  ZC_EXPECT(block != nullptr);
  zomRefCountInit(&block->ref, 1);
  block->recorder = &recorder;
  zomRefCountRetain(&block->ref);
  ZC_EXPECT(zomRefCountRelease(&block->ref) == 0);
  ZC_EXPECT(recorder.calls == 0);
  zomRefCountReleaseAndFree(&block->ref, destroyPayload, block, sizeof(RefCountBlock));
  ZC_EXPECT(recorder.calls == 101);
  ZC_EXPECT(recorder.payload == block);

  // The pool is a LIFO free list: the just-returned block is the next block of
  // the same size class handed out.
  void* reused = __zom_alloc(sizeof(RefCountBlock));
  ZC_EXPECT(reused == block);
  __zom_free(reused, sizeof(RefCountBlock));
}

ZC_TEST("RefCount.OverflowUnderflowAndZeroMisusePanicThroughRawExitPath") {
  constexpr auto overflowMessage = "zom: reference count overflow\n"_zc;
  constexpr auto underflowMessage = "zom: reference count underflow\n"_zc;
  constexpr auto zeroMessage = "zom: reference count is zero\n"_zc;
  constexpr auto initMessage = "zom: reference count initialized to zero\n"_zc;
  testing::expectRawExitWithMessage(
      [] {
        ZomRefCount ref{};
        zomRefCountInit(&ref, 0);
      },
      initMessage);
  testing::expectRawExitWithMessage(
      [] {
        ZomRefCount ref{};
        zomRefCountInit(&ref, UINT64_MAX);
        zomRefCountRetain(&ref);
      },
      overflowMessage);
  testing::expectRawExitWithMessage(
      [] {
        ZomRefCount ref{};
        zomRefCountInit(&ref, 1);
        (void)zomRefCountRelease(&ref);
        zomRefCountRetain(&ref);
      },
      zeroMessage);
  testing::expectRawExitWithMessage(
      [] {
        ZomRefCount ref{};
        zomRefCountInit(&ref, 1);
        (void)zomRefCountRelease(&ref);
        (void)zomRefCountRelease(&ref);
      },
      underflowMessage);
}

ZC_TEST("RefCount.MultithreadedRetainReleaseBalancesToZero") {
  constexpr size_t kThreadCount = 8;
  constexpr uint64_t kIterations = 20000;
  ZomRefCount ref{};
  zomRefCountInit(&ref, 1);
  {
    zc::Own<zc::Thread> workers[kThreadCount];
    for (size_t worker = 0; worker < kThreadCount; ++worker) {
      workers[worker] = zc::heap<zc::Thread>([&ref]() {
        for (uint64_t iteration = 0; iteration < kIterations; ++iteration) {
          zomRefCountRetain(&ref);
          (void)zomRefCountRelease(&ref);
        }
      });
    }
  }
  ZC_EXPECT(loadCount(&ref) == 1);
  ZC_EXPECT(zomRefCountRelease(&ref) == 1);
  ZC_EXPECT(loadCount(&ref) == 0);
}

}  // namespace
}  // namespace runtime
}  // namespace zomlang
