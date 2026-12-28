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

// GenMC weak-memory harness for the runtime/freestanding-alloc.c Treiber
// free-list protocol under RC11 and IMM.
//
// Production zomPopBlock and zomPushBlock operate on a 128-bit tagged head
// with inline-assembly compare-and-exchange and cannot be compiled by GenMC.
// This closed contract model packs the monotonic tag and bounded slot index
// into one 64-bit atomic head word with the same operations: acquire head load,
// relaxed block link load and store, acquire-release compare-and-exchange on
// success with acquire failure ordering, and monotonic tag increment on every
// successful push and pop. Concurrent pop and push cycles exercise pop/pop,
// push/push, and pop/push interleavings and check exclusive ownership, block
// conservation, monotonic tag, and absence of use-after-free.
//
// Bounds: threads, bounded slots, and per-worker operations are selected by
// ZOM_GENMC_TIER (tier0: two slots, worker operations 2 and 1; tier1: three
// slots, worker operations 3 and 1). Compare-exchange retry loops are bounded
// by GenMC default spin-assume handling. TCB boundaries: the 128-bit hardware
// compare-and-exchange (x86-64 lock cmpxchg16b and AArch64 ldaxp/stlxp) is
// abstracted by the packed 64-bit head word, slot indices replace real block
// addresses, and the GenMC RC11 and IMM memory models are trusted.

#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#ifndef ZOM_GENMC_TIER
#define ZOM_GENMC_TIER 0
#endif

#if ZOM_GENMC_TIER == 0
#define ZOM_GENMC_TREIBER_THREADS 2
#define ZOM_GENMC_TREIBER_SLOTS 2
#define ZOM_GENMC_TREIBER_WORKER0_OPS 2
#define ZOM_GENMC_TREIBER_WORKER1_OPS 1
#elif ZOM_GENMC_TIER == 1
#define ZOM_GENMC_TREIBER_THREADS 2
#define ZOM_GENMC_TREIBER_SLOTS 3
#define ZOM_GENMC_TREIBER_WORKER0_OPS 3
#define ZOM_GENMC_TREIBER_WORKER1_OPS 1
#else
#error "Unsupported ZOM_GENMC_TIER"
#endif

#define ZOM_GENMC_SLOT_MASK 0xFFFFFFFFULL
#define ZOM_GENMC_TAG_SHIFT 32
#define ZOM_GENMC_SLOT_PAYLOAD_MAGIC 0x5A5A5A5A5A5A5A5AULL

typedef struct ZomModelSlot {
  uint64_t link;
  uint64_t payload;
  int owned;
} ZomModelSlot;

static ZomModelSlot gSlots[ZOM_GENMC_TREIBER_SLOTS + 1];
static uint64_t gHead = 0;
static int gStackOps = 0;
static int gCompletedWorkers = 0;

static inline uint64_t zomAtomicLoad(uint64_t* address) {
  return __atomic_load_n(address, __ATOMIC_ACQUIRE);
}

static inline uint64_t zomLoadBlockLink(uint32_t slotIndex) {
  return __atomic_load_n(&gSlots[slotIndex].link, __ATOMIC_RELAXED);
}

static inline void zomStoreBlockLink(uint32_t slotIndex, uint64_t nextSlot) {
  __atomic_store_n(&gSlots[slotIndex].link, nextSlot, __ATOMIC_RELAXED);
}

static inline int zomCompareExchangeHead(uint64_t expected, uint64_t desired) {
  return __atomic_compare_exchange_n(&gHead, &expected, desired, 0 /* strong */, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE);
}

static uint32_t zomPopBlock(void) {
  for (;;) {
    const uint64_t observed = zomAtomicLoad(&gHead);
    const uint32_t slotIndex = (uint32_t)(observed & ZOM_GENMC_SLOT_MASK);
    const uint32_t tag = (uint32_t)(observed >> ZOM_GENMC_TAG_SHIFT);
    if (slotIndex == 0) { return 0; }
    // Mirror production: the block link is read before the compare-exchange.
    // The acquire head load orders this read after the publishing push.
    const uint32_t nextSlot = (uint32_t)zomLoadBlockLink(slotIndex);
    const uint64_t desired = ((uint64_t)(tag + 1) << ZOM_GENMC_TAG_SHIFT) | (uint64_t)nextSlot;
    if (zomCompareExchangeHead(observed, desired)) {
      __atomic_fetch_add(&gStackOps, 1, __ATOMIC_RELAXED);
      return slotIndex;
    }
  }
}

static void zomPushBlock(uint32_t slotIndex) {
  for (;;) {
    const uint64_t observed = zomAtomicLoad(&gHead);
    const uint32_t headSlot = (uint32_t)(observed & ZOM_GENMC_SLOT_MASK);
    const uint32_t tag = (uint32_t)(observed >> ZOM_GENMC_TAG_SHIFT);
    zomStoreBlockLink(slotIndex, (uint64_t)headSlot);
    const uint64_t desired = ((uint64_t)(tag + 1) << ZOM_GENMC_TAG_SHIFT) | (uint64_t)slotIndex;
    if (zomCompareExchangeHead(observed, desired)) {
      __atomic_fetch_add(&gStackOps, 1, __ATOMIC_RELAXED);
      return;
    }
  }
}

static void* genmcTreiberWorker(void* argument) {
  const int worker_index = (int)(intptr_t)argument;
  const int worker_ops =
      worker_index == 0 ? ZOM_GENMC_TREIBER_WORKER0_OPS : ZOM_GENMC_TREIBER_WORKER1_OPS;
  for (int index = 0; index < worker_ops; ++index) {
    const uint32_t slotIndex = zomPopBlock();
    assert(slotIndex != 0);
    assert(slotIndex <= (uint32_t)ZOM_GENMC_TREIBER_SLOTS);
    const int prior_owner = __atomic_exchange_n(&gSlots[slotIndex].owned, 1, __ATOMIC_RELAXED);
    assert(prior_owner == 0);
    assert(gSlots[slotIndex].payload == ZOM_GENMC_SLOT_PAYLOAD_MAGIC);
    // Free the block within the same operation so total live holds stay below
    // the slot count while pop/pop and push/push interleavings remain reachable.
    const int prior_release = __atomic_exchange_n(&gSlots[slotIndex].owned, 0, __ATOMIC_RELAXED);
    assert(prior_release == 1);
    gSlots[slotIndex].payload = ZOM_GENMC_SLOT_PAYLOAD_MAGIC;
    zomPushBlock(slotIndex);
  }
  __atomic_fetch_add(&gCompletedWorkers, 1, __ATOMIC_RELAXED);
  return NULL;
}

int main(void) {
  for (int slot = 0; slot <= ZOM_GENMC_TREIBER_SLOTS; ++slot) {
    gSlots[slot].link = 0;
    gSlots[slot].payload = 0;
    gSlots[slot].owned = 0;
  }
  for (int slot = 1; slot <= ZOM_GENMC_TREIBER_SLOTS; ++slot) {
    gSlots[slot].payload = ZOM_GENMC_SLOT_PAYLOAD_MAGIC;
    zomPushBlock((uint32_t)slot);
  }

  pthread_t workers[ZOM_GENMC_TREIBER_THREADS];
  for (int index = 0; index < ZOM_GENMC_TREIBER_THREADS; ++index) {
    pthread_create(&workers[index], NULL, genmcTreiberWorker, (void*)(intptr_t)index);
  }
  for (int index = 0; index < ZOM_GENMC_TREIBER_THREADS; ++index) {
    pthread_join(workers[index], NULL);
  }
  assert(__atomic_load_n(&gCompletedWorkers, __ATOMIC_RELAXED) == ZOM_GENMC_TREIBER_THREADS);

  int seenMask = 0;
  for (int index = 0; index < ZOM_GENMC_TREIBER_SLOTS; ++index) {
    const uint32_t slotIndex = zomPopBlock();
    assert(slotIndex != 0);
    assert(slotIndex <= (uint32_t)ZOM_GENMC_TREIBER_SLOTS);
    assert((seenMask & (1 << slotIndex)) == 0);
    seenMask |= (1 << slotIndex);
    assert(__atomic_load_n(&gSlots[slotIndex].owned, __ATOMIC_RELAXED) == 0);
  }
  const uint64_t finalHead = __atomic_load_n(&gHead, __ATOMIC_ACQUIRE);
  assert((finalHead & ZOM_GENMC_SLOT_MASK) == 0);
  assert(seenMask == ((1 << (ZOM_GENMC_TREIBER_SLOTS + 1)) - 2));
  const uint32_t finalTag = (uint32_t)(finalHead >> ZOM_GENMC_TAG_SHIFT);
  const int stackOps = __atomic_load_n(&gStackOps, __ATOMIC_RELAXED);
  assert(finalTag == (uint32_t)stackOps);
  return 0;
}
