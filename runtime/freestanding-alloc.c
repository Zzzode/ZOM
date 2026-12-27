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

#include <stddef.h>
#include <stdint.h>

#ifdef ZOM_FORMAL_CBMC
// CBMC's conversion check rejects the signed-to-unsigned conversion in the
// header sentinel expression `(0 - 16)`. UINTPTR_MAX - 15 is the identical
// 16-byte-aligned bit pattern; non-CBMC builds keep the header definition.
#undef ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL
#define ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL \
  ((void*)(uintptr_t)(UINTPTR_MAX - (uintptr_t)(kBlockAlignment - 1)))
#endif

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define ZOM_FREESTANDING_LINUX 1
#include "runtime/syscall/syscall.h"
#elif defined(__APPLE__)
#define ZOM_FREESTANDING_DARWIN 1
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#else
#error "Unsupported freestanding allocator platform"
#endif

enum {
  // The kernel rounds mmap and munmap lengths to its page size, which is a
  // multiple of 4 KiB on every supported target, so 4 KiB arithmetic matches
  // the mapped extent for 4, 16, and 64 KiB page kernels.
  kPageBytes = 4096,
  kBlockAlignment = 16,
  kMaxSizeClass = 4096,
  kSizeClassCount = kMaxSizeClass / kBlockAlignment,
#ifdef ZOM_FORMAL_CBMC
  // CBMC harnesses bound the refill carve with an explicit reduced chunk size
  // so the carving loop stays inside the manifest unwinding limit. Production
  // and every non-CBMC build always use the 64 KiB chunk.
  kChunkBytes = ZOM_FORMAL_CBMC_CHUNK_BYTES,
#else
  kChunkBytes = 64 * 1024,
#endif
};

#if defined(ZOM_FREESTANDING_LINUX)
enum {
  kProtRead = 1,
  kProtWrite = 2,
  kMapPrivate = 0x02,
  kMapAnonymous = 0x20,
  kFutexWaitPrivate = 128,
  kFutexWakePrivate = 129,
};
#endif

// A Treiber-stack head packed into one 128-bit double-width CAS word. The
// pointer and tag are updated together so a pop/push cycle that reuses the
// same block always changes the tag and cannot cause an ABA match.
typedef struct ZomFreeHead {
  _Alignas(16) uint64_t pointer;
  uint64_t tag;
} ZomFreeHead;

_Static_assert(sizeof(ZomFreeHead) == 16, "Treiber head must be one 128-bit word");
_Static_assert(_Alignof(ZomFreeHead) == 16, "Treiber head must be 16-byte aligned");

typedef struct ZomSizeClass {
  ZomFreeHead head;
#if defined(ZOM_FREESTANDING_LINUX)
  uint32_t refillLock;
#endif
} ZomSizeClass;

static ZomSizeClass gSizeClasses[kSizeClassCount];

#if defined(ZOM_FREESTANDING_DARWIN)
// Darwin uses a POSIX mutex for the infrequent page-refill path. A single
// mutex keeps the slow path simple while every common free-list operation
// remains lock-free.
static pthread_mutex_t gRefillMutex = PTHREAD_MUTEX_INITIALIZER;
#endif

static inline uint64_t zomAtomicLoad(uint64_t* address) {
  return __atomic_load_n(address, __ATOMIC_ACQUIRE);
}

// The first 8 bytes of a free block link it into its size-class free list.
static inline uint64_t zomLoadBlockLink(uint64_t blockAddress) {
  return __atomic_load_n((const uint64_t*)(uintptr_t)blockAddress, __ATOMIC_RELAXED);
}

static inline void zomStoreBlockLink(uint64_t blockAddress, uint64_t nextAddress) {
  __atomic_store_n((uint64_t*)(uintptr_t)blockAddress, nextAddress, __ATOMIC_RELAXED);
}

#ifdef ZOM_FORMAL_CBMC
// CBMC cannot parse the inline-assembly 128-bit compare-and-exchange. This
// sequential-consistency model compares and updates the pointer and tag as one
// atomic unit; the hardware lock cmpxchg16b and ldaxp/stlxp equivalence is a
// declared TCB assumption, and weak-memory ordering is deferred to Layer 2.
static inline int zomCompareExchangeHead(ZomFreeHead* head, uint64_t expectedPointer,
                                         uint64_t expectedTag, uint64_t desiredPointer,
                                         uint64_t desiredTag) {
  int matched = 0;
  __CPROVER_atomic_begin();
  if (head->pointer == expectedPointer && head->tag == expectedTag) {
    head->pointer = desiredPointer;
    head->tag = desiredTag;
    matched = 1;
  }
  __CPROVER_atomic_end();
  return matched;
}
#elif defined(__x86_64__)
static inline int zomCompareExchangeHead(ZomFreeHead* head, uint64_t expectedPointer,
                                         uint64_t expectedTag, uint64_t desiredPointer,
                                         uint64_t desiredTag) {
  uint64_t observedPointer = expectedPointer;
  uint64_t observedTag = expectedTag;
  unsigned char matched = 0;
  __asm__ volatile("lock cmpxchg16b %1\n\tsete %0"
                   : "=q"(matched), "+m"(*head), "+a"(observedPointer), "+d"(observedTag)
                   : "b"(desiredPointer), "c"(desiredTag)
                   : "memory", "cc");
  return matched != 0;
}
#elif defined(__aarch64__)
static inline int zomCompareExchangeHead(ZomFreeHead* head, uint64_t expectedPointer,
                                         uint64_t expectedTag, uint64_t desiredPointer,
                                         uint64_t desiredTag) {
  uint64_t observedPointer;
  uint64_t observedTag;
  uint32_t status;
  __asm__ volatile(
      "mov %w[status], #1\n\t"
      "1:\n\t"
      "ldaxp %[observedPointer], %[observedTag], [%[head]]\n\t"
      "cmp %[observedPointer], %[expectedPointer]\n\t"
      "ccmp %[observedTag], %[expectedTag], #0, eq\n\t"
      "b.ne 2f\n\t"
      "stlxp %w[status], %[desiredPointer], %[desiredTag], [%[head]]\n\t"
      "cbnz %w[status], 1b\n\t"
      "2:"
      : [observedPointer] "=&r"(observedPointer), [observedTag] "=&r"(observedTag),
        [status] "=&r"(status)
      : [head] "r"(head), [expectedPointer] "r"(expectedPointer), [expectedTag] "r"(expectedTag),
        [desiredPointer] "r"(desiredPointer), [desiredTag] "r"(desiredTag)
      : "memory", "cc");
  return status == 0;
}
#else
#error "Unsupported freestanding allocator architecture"
#endif

static _Noreturn void zomAbortText(const char* message, uint64_t size) {
  zomFreestandingAllocAbort(message, size);
}

#define ZOM_ABORT_LITERAL(text) zomAbortText(text, (uint64_t)(sizeof(text) - 1))

#if defined(ZOM_FREESTANDING_LINUX)
_Noreturn void zomFreestandingAllocAbort(const char* message, uint64_t size) {
  while (size != 0) {
    const int64_t count = zomSyscall3(ZOM_SYS_WRITE, 2, (intptr_t)message, (int64_t)size);
    if (count == -ZOM_EINTR) { continue; }
    if (count <= 0) { break; }
    message += (size_t)count;
    size -= (uint64_t)count;
  }
  zomExitGroup(ZOM_FREESTANDING_ALLOC_ABORT_EXIT_STATUS);
}

static void* zomMapPages(uint64_t length) {
  const int64_t mapping = zomSyscall6(ZOM_SYS_MMAP, 0, (int64_t)length, kProtRead | kProtWrite,
                                      kMapPrivate | kMapAnonymous, -1, 0);
  if (mapping < 0) { return NULL; }
  return (void*)(intptr_t)mapping;
}

static int zomUnmapPages(void* pointer, uint64_t length) {
  const int64_t result = zomSyscall3(ZOM_SYS_MUNMAP, (intptr_t)pointer, (int64_t)length, 0);
  return result < 0 ? -1 : 0;
}

static void zomRefillLock(size_t classIndex) {
  uint32_t* const lock = &gSizeClasses[classIndex].refillLock;
  uint32_t observed = __atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE);
  if (observed == 0) { return; }
  for (;;) {
    if (observed == 2) {
      // The kernel re-reads the word and refuses to sleep if it changed since
      // the observed contended value.
      (void)zomSyscall6(ZOM_SYS_FUTEX, (intptr_t)lock, kFutexWaitPrivate, 2, 0, 0, 0);
    }
    observed = __atomic_exchange_n(lock, 2, __ATOMIC_ACQUIRE);
    if (observed == 0) { return; }
  }
}

static void zomRefillUnlock(size_t classIndex) {
  uint32_t* const lock = &gSizeClasses[classIndex].refillLock;
  if (__atomic_exchange_n(lock, 0, __ATOMIC_RELEASE) == 2) {
    (void)zomSyscall6(ZOM_SYS_FUTEX, (intptr_t)lock, kFutexWakePrivate, 1, 0, 0, 0);
  }
}
#elif defined(ZOM_FREESTANDING_DARWIN)
_Noreturn void zomFreestandingAllocAbort(const char* message, uint64_t size) {
  while (size != 0) {
    const ssize_t count = write(STDERR_FILENO, message, (size_t)size);
    if (count < 0 && errno == EINTR) { continue; }
    if (count <= 0) { break; }
    message += (size_t)count;
    size -= (uint64_t)count;
  }
  _Exit(ZOM_FREESTANDING_ALLOC_ABORT_EXIT_STATUS);
}

static void* zomMapPages(uint64_t length) {
  void* const mapping =
      mmap(NULL, (size_t)length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (mapping == MAP_FAILED) { return NULL; }
  return mapping;
}

static int zomUnmapPages(void* pointer, uint64_t length) {
  return munmap(pointer, (size_t)length) == 0 ? 0 : -1;
}

static void zomRefillLock(size_t classIndex) {
  (void)classIndex;
  if (pthread_mutex_lock(&gRefillMutex) != 0) {
    ZOM_ABORT_LITERAL("zom: freestanding refill lock failed\n");
  }
}

static void zomRefillUnlock(size_t classIndex) {
  (void)classIndex;
  if (pthread_mutex_unlock(&gRefillMutex) != 0) {
    ZOM_ABORT_LITERAL("zom: freestanding refill lock failed\n");
  }
}
#endif

static void* zomPopBlock(size_t classIndex) {
  ZomFreeHead* const head = &gSizeClasses[classIndex].head;
  for (;;) {
    const uint64_t observedPointer = zomAtomicLoad(&head->pointer);
    const uint64_t observedTag = zomAtomicLoad(&head->tag);
    if (observedPointer == 0) { return NULL; }
    // The next link is read before the CAS. A concurrent pop or push changes
    // the tag, so a stale link can never win the CAS. The acquire loads above
    // order the link read after observing a published block.
    const uint64_t nextPointer = zomLoadBlockLink(observedPointer);
    if (zomCompareExchangeHead(head, observedPointer, observedTag, nextPointer, observedTag + 1)) {
      return (void*)(uintptr_t)observedPointer;
    }
  }
}

static void zomPushBlock(size_t classIndex, void* block) {
  ZomFreeHead* const head = &gSizeClasses[classIndex].head;
  const uint64_t blockAddress = (uintptr_t)block;
  for (;;) {
    const uint64_t observedPointer = zomAtomicLoad(&head->pointer);
    const uint64_t observedTag = zomAtomicLoad(&head->tag);
    zomStoreBlockLink(blockAddress, observedPointer);
    if (zomCompareExchangeHead(head, observedPointer, observedTag, blockAddress, observedTag + 1)) {
      return;
    }
  }
}

static void* zomRefillClass(size_t classIndex, uint64_t classSize) {
  void* const chunk = zomMapPages(kChunkBytes);
  if (chunk == NULL) { ZOM_ABORT_LITERAL("zom: freestanding allocation failed: out of memory\n"); }
  const uint64_t blockCount = (uint64_t)kChunkBytes / classSize;
  char* const bytes = (char*)chunk;
  for (uint64_t index = 1; index < blockCount; ++index) {
    zomPushBlock(classIndex, (void*)(bytes + index * classSize));
  }
  return chunk;
}

static void* zomAllocateSmall(size_t classIndex, uint64_t classSize) {
  void* block = zomPopBlock(classIndex);
  if (block != NULL) { return block; }
  // Page refill takes the short raw lock so its mmap and carving stay off the
  // common lock-free free-list path. Another thread may have refilled while
  // this thread waited for the lock, so re-check the free list first.
  zomRefillLock(classIndex);
  block = zomPopBlock(classIndex);
  if (block == NULL) { block = zomRefillClass(classIndex, classSize); }
  zomRefillUnlock(classIndex);
  return block;
}

static uint64_t zomRoundUpBlockSize(uint64_t size) {
  if (size > UINT64_MAX - (uint64_t)(kBlockAlignment - 1)) {
    ZOM_ABORT_LITERAL("zom: freestanding allocation failed: size overflow\n");
  }
  return (size + (uint64_t)(kBlockAlignment - 1)) & ~(uint64_t)(kBlockAlignment - 1);
}

static uint64_t zomRoundUpPage(uint64_t size) {
  if (size > UINT64_MAX - (uint64_t)(kPageBytes - 1)) {
    ZOM_ABORT_LITERAL("zom: freestanding allocation failed: size overflow\n");
  }
  return (size + (uint64_t)(kPageBytes - 1)) & ~(uint64_t)(kPageBytes - 1);
}

static _Noreturn void zomAbortInvalidFree(void) {
  ZOM_ABORT_LITERAL("zom: freestanding free failed: invalid pointer or size\n");
}

void* __zom_alloc(uint64_t size) {
  if (size == 0) { return ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL; }
  const uint64_t rounded = zomRoundUpBlockSize(size);
  if (rounded <= kMaxSizeClass) {
    const size_t classIndex = (size_t)(rounded / kBlockAlignment) - 1;
    return zomAllocateSmall(classIndex, rounded);
  }
  if (size > (uint64_t)INT64_MAX - (uint64_t)(kPageBytes - 1)) {
    ZOM_ABORT_LITERAL("zom: freestanding allocation failed: size overflow\n");
  }
  const uint64_t pageLength = zomRoundUpPage(size);
  void* const block = zomMapPages(pageLength);
  if (block == NULL) { ZOM_ABORT_LITERAL("zom: freestanding allocation failed: out of memory\n"); }
  return block;
}

void __zom_free(void* pointer, uint64_t size) {
  if (pointer == NULL) {
    if (size == 0) { return; }
    zomAbortInvalidFree();
  }
  if (size == 0) {
    if (pointer == ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL) { return; }
    zomAbortInvalidFree();
  }
  if (pointer == ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL) { zomAbortInvalidFree(); }
  if (((uintptr_t)pointer & (uintptr_t)(kBlockAlignment - 1)) != 0) { zomAbortInvalidFree(); }
  const uint64_t rounded = zomRoundUpBlockSize(size);
  if (rounded <= kMaxSizeClass) {
    const size_t classIndex = (size_t)(rounded / kBlockAlignment) - 1;
    zomPushBlock(classIndex, pointer);
    return;
  }
  if (size > (uint64_t)INT64_MAX - (uint64_t)(kPageBytes - 1)) {
    ZOM_ABORT_LITERAL("zom: freestanding allocation failed: size overflow\n");
  }
  if (((uintptr_t)pointer & (uintptr_t)(kPageBytes - 1)) != 0) { zomAbortInvalidFree(); }
  if (zomUnmapPages(pointer, zomRoundUpPage(size)) != 0) { zomAbortInvalidFree(); }
}
