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

#ifndef ZOM_RUNTIME_ALLOC_H
#define ZOM_RUNTIME_ALLOC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Hosted managed heap allocation ABI. Sizes and alignments are explicit
// 64-bit unsigned values so every call site records the exact layout of the
// object. This hosted C11 family uses the __zom_heap_* names and deliberately
// does not claim the __zom_alloc(size) and __zom_free(ptr, size) entries
// reserved by RFC 0063/0064 for the freestanding concurrency allocator.
//
// Alignment must be a nonzero power of two; a zero or non-power-of-two
// alignment, a size-arithmetic overflow, or an allocation failure panics
// through __zom_panic instead of returning null. Calls are restricted to
// threads initialized by the hosted C runtime: a Linux raw-clone runtime task
// (which has no TLS) is rejected before any host allocation call.
//
// A zero-size request never calls the host allocator. It returns the canonical
// non-null negative sentinel (void*)(uintptr_t)(0 - alignment), which is
// aligned for the requested alignment and must be released with the same size
// and alignment. The sentinel is never dereferenced or passed to free.
//
// Pointer precondition for realloc and dealloc: `pointer` must be null, the
// canonical sentinel for `alignment`, or a live allocation produced by this
// ABI with the exact recorded `size` and `alignment`. Passing a foreign,
// interior, freed, or otherwise non-live pointer violates the caller contract;
// layout validation is limited to the metadata header when it is readable and
// cannot prove liveness without dereferencing the supplied address. Alignment,
// sentinel-shape, and low-address checks run before any metadata read.

/// Allocates `size` bytes aligned to `alignment`.
/// \param size Requested byte count; zero returns the canonical sentinel.
/// \param alignment Nonzero power-of-two alignment.
/// \return Non-null aligned storage, or the zero-size sentinel.
void* __zom_heap_alloc(uint64_t size, uint64_t alignment);

/// Allocates `size` zeroed bytes aligned to `alignment`.
/// \param size Requested byte count; zero returns the canonical sentinel.
/// \param alignment Nonzero power-of-two alignment.
/// \return Non-null aligned zeroed storage, or the zero-size sentinel.
void* __zom_heap_alloc_zeroed(uint64_t size, uint64_t alignment);

/// Resizes an allocation while preserving the common prefix and alignment.
/// `pointer` must be null, the canonical sentinel for `alignment`, or a live
/// allocation with the recorded `oldSize` and `alignment`. A zero `newSize`
/// releases the old allocation and returns the canonical sentinel.
/// \param pointer Existing allocation, null, or canonical zero-size sentinel.
/// \param oldSize Recorded byte count of `pointer`; zero for null or sentinel.
/// \param newSize Requested byte count; zero releases the allocation.
/// \param alignment Nonzero power-of-two alignment of both layouts.
/// \return Non-null aligned storage or the zero-size sentinel.
void* __zom_heap_realloc(void* pointer, uint64_t oldSize, uint64_t newSize, uint64_t alignment);

/// Releases an allocation previously produced by this ABI.
/// Null with a zero size is accepted as a no-op. A zero-size allocation must
/// be the canonical sentinel for `alignment`; a nonzero-size allocation must be
/// a live pointer matching the recorded size and alignment.
/// \param pointer Allocation, null, or canonical zero-size sentinel.
/// \param size Recorded byte count; zero for null or sentinel.
/// \param alignment Nonzero power-of-two alignment of the allocation.
void __zom_heap_dealloc(void* pointer, uint64_t size, uint64_t alignment);

#ifdef __cplusplus
}
#endif

#endif  // ZOM_RUNTIME_ALLOC_H
