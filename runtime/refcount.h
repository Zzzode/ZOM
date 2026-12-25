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

#ifndef ZOM_RUNTIME_REFCOUNT_H
#define ZOM_RUNTIME_REFCOUNT_H

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.h"

#ifdef __cplusplus
#define ZOM_REFCOUNT_NORETURN [[noreturn]]
#else
#define ZOM_REFCOUNT_NORETURN _Noreturn
#endif

// Header-only freestanding reference-count control-block primitive. The count
// is updated with compiler atomics on naturally aligned 64-bit words, so no
// libatomic runtime is required on the supported 64-bit targets. The final
// decrement executes an acquire fence after the count reaches zero and before
// the payload is destroyed or returned to the allocator pool. Overflow,
// underflow, and zero-count misuse abort through the raw panic path. These
// internal `zomRefCount*` names are not part of the `__zom_` LIR symbol set.
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZomRefCount {
  uint64_t count;
} ZomRefCount;

typedef void (*ZomRefCountDestroyFn)(void* payload);

ZOM_REFCOUNT_NORETURN static inline void zomRefCountPanic(const char* message, size_t size) {
  zomFreestandingAllocAbort(message, (uint64_t)size);
}

/// \brief Initializes a reference count to a nonzero value.
static inline void zomRefCountInit(ZomRefCount* ref, uint64_t initialCount) {
  if (initialCount == 0) {
    static const char message[] = "zom: reference count initialized to zero\n";
    zomRefCountPanic(message, sizeof(message) - 1);
  }
  __atomic_store_n(&ref->count, initialCount, __ATOMIC_RELAXED);
}

/// \brief Adds one reference to a live control block.
///
/// A count already at UINT64_MAX, or a count already at zero, aborts through
/// the raw panic path instead of wrapping or resurrecting a dead block.
static inline void zomRefCountRetain(ZomRefCount* ref) {
  uint64_t current = __atomic_load_n(&ref->count, __ATOMIC_RELAXED);
  for (;;) {
    if (current == UINT64_MAX) {
      static const char message[] = "zom: reference count overflow\n";
      zomRefCountPanic(message, sizeof(message) - 1);
    }
    if (current == 0) {
      static const char message[] = "zom: reference count is zero\n";
      zomRefCountPanic(message, sizeof(message) - 1);
    }
    if (__atomic_compare_exchange_n(&ref->count, &current, current + 1, 0 /* strong */,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      return;
    }
  }
}

/// \brief Drops one reference and reports whether it was the final reference.
///
/// Returns nonzero only when the count reached zero. That transition runs an
/// acquire fence after the decrement and before the caller may destroy the
/// payload and return the block to the pool, so no access can be reordered
/// after the memory is freed. A count already at zero aborts as underflow.
static inline int zomRefCountRelease(ZomRefCount* ref) {
  uint64_t current = __atomic_load_n(&ref->count, __ATOMIC_RELAXED);
  for (;;) {
    if (current == 0) {
      static const char message[] = "zom: reference count underflow\n";
      zomRefCountPanic(message, sizeof(message) - 1);
    }
    const uint64_t next = current - 1;
    if (__atomic_compare_exchange_n(&ref->count, &current, next, 0 /* strong */, __ATOMIC_RELEASE,
                                    __ATOMIC_RELAXED)) {
      if (next != 0) { return 0; }
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      return 1;
    }
  }
}

/// \brief Releases one reference, destroying and freeing the payload on the
///        final reference.
///
/// When the release reaches zero, the acquire fence inside
/// `zomRefCountRelease` has already executed; this helper then invokes
/// `destroy` when it is non-null and returns `payload` to the freestanding
/// pool with `__zom_free(payload, size)`.
static inline void zomRefCountReleaseAndFree(ZomRefCount* ref, ZomRefCountDestroyFn destroy,
                                             void* payload, uint64_t size) {
  if (!zomRefCountRelease(ref)) { return; }
  if (destroy != NULL) { destroy(payload); }
  __zom_free(payload, size);
}

#ifdef __cplusplus
}
#endif

#undef ZOM_REFCOUNT_NORETURN

#endif  // ZOM_RUNTIME_REFCOUNT_H
