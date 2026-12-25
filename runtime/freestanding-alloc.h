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

#ifndef ZOM_RUNTIME_FREESTANDING_ALLOC_H
#define ZOM_RUNTIME_FREESTANDING_ALLOC_H

#include <stdint.h>

#ifdef __cplusplus
#define ZOM_FREESTANDING_NORETURN [[noreturn]]
#else
#define ZOM_FREESTANDING_NORETURN _Noreturn
#endif

// RFC 0063 Slice 0 freestanding allocator ABI. The allocator services the
// freestanding concurrency runtime without libc, pthread, TLS, or libatomic.
// Every nonzero allocation is 16-byte aligned; size classes are multiples of
// 16 bytes and allocations larger than the largest size class are mapped
// directly at page granularity. Allocation failure and size overflow abort
// through the raw panic path and never return null.
//
// A zero-size request returns the canonical non-null negative sentinel
// (void*)(uintptr_t)(0 - 16), which is 16-byte aligned and must be released
// with a zero size. Null with a zero size is also accepted as a no-op.
#define ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL ((void*)(uintptr_t)(0 - 16))

// Process status used by the raw panic path. Linux exits through exit_group
// and Darwin through _Exit after writing the diagnostic to stderr.
enum {
  ZOM_FREESTANDING_ALLOC_ABORT_EXIT_STATUS = 70,
};

#ifdef __cplusplus
extern "C" {
#endif

/// \brief Allocates a 16-byte-aligned block of `size` bytes.
/// \param size Requested byte count; zero returns the canonical sentinel.
/// \return Non-null aligned storage, or the zero-size sentinel.
void* __zom_alloc(uint64_t size);

/// \brief Releases a block produced by `__zom_alloc`.
///
/// `pointer` must be null with a zero size, the canonical zero-size sentinel
/// with a zero size, or a live allocation with the exact recorded `size`.
/// \param pointer Allocation, null, or canonical zero-size sentinel.
/// \param size Recorded byte count of `pointer`; zero for null or sentinel.
void __zom_free(void* pointer, uint64_t size);

/// \brief Terminates the process through the allocator raw panic path.
///
/// This internal runtime entry carries diagnostics for the freestanding
/// allocator and the header-only reference-count primitives. It is not part
/// of the authenticated `__zom_` LIR runtime symbol closure.
/// \param message Diagnostic bytes written to stderr.
/// \param size Byte count of `message`.
ZOM_FREESTANDING_NORETURN void zomFreestandingAllocAbort(const char* message, uint64_t size);

#ifdef __cplusplus
}
#endif

#undef ZOM_FREESTANDING_NORETURN

#endif  // ZOM_RUNTIME_FREESTANDING_ALLOC_H
