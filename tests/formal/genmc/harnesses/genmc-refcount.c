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

// GenMC weakness-memory harness for runtime/refcount.h under RC11 and IMM.
//
// Scope: production runtime/refcount.h is included directly. Two reference
// owners are active from initialization: a producer thread that writes the
// non-atomic payload and drops its reference, and a retainer thread that
// performs retain and release operations and drops its initial reference. The
// final release must observe the payload through the release compare-exchange
// and acquire fence in zomRefCountRelease, run destroy once, and hand the
// payload to __zom_free once. Underflow and overflow abort paths must never
// execute.
//
// Bounds: threads are declared by ZOM_GENMC_TIER; tier0 uses one retain and
// release cycle, tier1 uses two. The harness has no spin loop and no bound
// loop except the constant retain cycle count. TCB boundaries: the allocator
// abort and free entry points in tests/formal/genmc/stubs/
// refcount_genmc_stub.c and the GenMC RC11 and IMM memory models.

#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "runtime/refcount.h"
#include "tests/formal/genmc/stubs/refcount_genmc_stub.c"

#ifndef ZOM_GENMC_TIER
#define ZOM_GENMC_TIER 0
#endif

#if ZOM_GENMC_TIER == 0
#define ZOM_GENMC_REFCOUNT_RETAIN_OPS 1
#elif ZOM_GENMC_TIER == 1
#define ZOM_GENMC_REFCOUNT_RETAIN_OPS 2
#else
#error "Unsupported ZOM_GENMC_TIER"
#endif

typedef struct GenmcPayload {
  uint64_t value;
  uint64_t guard;
} GenmcPayload;

static ZomRefCount gRef;
static GenmcPayload gPayload;
static int gFinalReleaseCalls = 0;
static int gDestroyCalls = 0;
static int gPayloadObservations = 0;
static int gRetainOpsDone = 0;

static void genmcDestroyPayload(void* payload) {
  GenmcPayload* const typed = (GenmcPayload*)payload;
  assert(typed == &gPayload);
  assert(typed->value == 42);
  assert(typed->guard == 0x5A5A5A5A5A5A5A5AULL);
  __atomic_fetch_add(&gDestroyCalls, 1, __ATOMIC_RELAXED);
}

static void genmcFinishRelease(void) {
  const int prior_final = __atomic_fetch_add(&gFinalReleaseCalls, 1, __ATOMIC_RELAXED);
  assert(prior_final == 0);
  assert(__atomic_load_n(&gRef.count, __ATOMIC_RELAXED) == 0);
  // The final decrement's acquire fence orders these payload reads after the
  // producer's plain writes and its release compare-exchange.
  assert(gPayload.value == 42);
  assert(gPayload.guard == 0x5A5A5A5A5A5A5A5AULL);
  __atomic_fetch_add(&gPayloadObservations, 1, __ATOMIC_RELAXED);
  genmcDestroyPayload(&gPayload);
  __zom_free(&gPayload, sizeof(gPayload));
}

static void* genmcProducerThread(void* argument) {
  (void)argument;
  gPayload.value = 42;
  gPayload.guard = 0x5A5A5A5A5A5A5A5AULL;
  if (zomRefCountRelease(&gRef)) { genmcFinishRelease(); }
  return NULL;
}

static void* genmcRetainerThread(void* argument) {
  (void)argument;
  for (int index = 0; index < ZOM_GENMC_REFCOUNT_RETAIN_OPS; ++index) {
    // The retainer still owns its initial reference here, so the count cannot
    // reach zero and retain cannot observe a dead control block.
    zomRefCountRetain(&gRef);
    __atomic_fetch_add(&gRetainOpsDone, 1, __ATOMIC_RELAXED);
    if (zomRefCountRelease(&gRef)) { genmcFinishRelease(); }
  }
  if (zomRefCountRelease(&gRef)) { genmcFinishRelease(); }
  return NULL;
}

int main(void) {
  gPayload.value = 0;
  gPayload.guard = 0;
  zomRefCountInit(&gRef, 2);
  pthread_t producer;
  pthread_t retainer;
  pthread_create(&producer, NULL, genmcProducerThread, NULL);
  pthread_create(&retainer, NULL, genmcRetainerThread, NULL);
  pthread_join(producer, NULL);
  pthread_join(retainer, NULL);
  assert(__atomic_load_n(&gFinalReleaseCalls, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&gDestroyCalls, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&gPayloadObservations, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&genmc_refcount_free_calls, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&genmc_refcount_abort_calls, __ATOMIC_RELAXED) == 0);
  assert(__atomic_load_n(&gRetainOpsDone, __ATOMIC_RELAXED) == ZOM_GENMC_REFCOUNT_RETAIN_OPS);
  assert(genmc_refcount_freed_pointer == (void*)&gPayload);
  assert(genmc_refcount_freed_size == sizeof(gPayload));
  assert(__atomic_load_n(&gRef.count, __ATOMIC_RELAXED) == 0);
  return 0;
}
