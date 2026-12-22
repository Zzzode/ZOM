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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "runtime/alloc.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "runtime/panic.h"
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#include "runtime/task/task.h"
#endif

#define ZOM_ALLOC_MESSAGE_ALIGNMENT "allocation alignment must be a nonzero power of two"
#define ZOM_ALLOC_MESSAGE_OVERFLOW "allocation size overflow"
#define ZOM_ALLOC_MESSAGE_OOM "allocation failed: out of memory"
#define ZOM_ALLOC_MESSAGE_LAYOUT "allocation pointer does not match its recorded layout"
#define ZOM_ALLOC_MESSAGE_POINTER_ALIGNMENT \
  "allocation pointer is not aligned to the requested alignment"
#define ZOM_ALLOC_HEADER_MAGIC UINT64_C(0x5a4f4d414c4c4f43)
#define ZOM_ALLOC_MIN_USER_ADDRESS ((uintptr_t)4096)

typedef struct AllocHeader {
  void* base;
  uint64_t size;
  uint64_t alignment;
  uint64_t magic;
} AllocHeader;

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
static void ensureHostedThread(void) {
  if (zomTaskCurrentThreadIsRaw()) { zomTaskRejectRawAllocation(); }
}
#else
static void ensureHostedThread(void) {}
#endif

static _Noreturn void panicAllocation(const char* message) {
  ZomPanicInfo info = {0};
  info.kind = ZOM_PANIC_RUNTIME;
  info.span.file = NULL;
  info.message = message;
  __zom_panic(&info);
}

static size_t checkedAlignment(uint64_t alignment) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    panicAllocation(ZOM_ALLOC_MESSAGE_ALIGNMENT);
  }
#if SIZE_MAX < UINT64_MAX
  if (alignment > (uint64_t)SIZE_MAX) { panicAllocation(ZOM_ALLOC_MESSAGE_OVERFLOW); }
#endif
  return (size_t)alignment;
}

static size_t checkedSize(uint64_t size) {
#if SIZE_MAX < UINT64_MAX
  if (size > (uint64_t)SIZE_MAX) { panicAllocation(ZOM_ALLOC_MESSAGE_OVERFLOW); }
#endif
  return (size_t)size;
}

static size_t checkedTotalSize(size_t size, size_t alignment) {
  // Reserve one alignment for rounding and a second alignment's worth of slack
  // so allocateStorage can skip a sentinel-shaped aligned address, plus the
  // metadata header stored immediately before the aligned user address.
  if (alignment - 1 > SIZE_MAX - alignment) { panicAllocation(ZOM_ALLOC_MESSAGE_OVERFLOW); }
  const size_t slack = alignment + (alignment - 1);
  if (slack > SIZE_MAX - size) { panicAllocation(ZOM_ALLOC_MESSAGE_OVERFLOW); }
  const size_t withSlack = size + slack;
  if (sizeof(AllocHeader) > SIZE_MAX - withSlack) { panicAllocation(ZOM_ALLOC_MESSAGE_OVERFLOW); }
  return withSlack + sizeof(AllocHeader);
}

static void* zeroSizeSentinel(size_t alignment) {
  // The two's-complement negative of a power of two is aligned to that power
  // of two and distinct for every alignment. On 32-bit 3G/1G user spaces the
  // values for alignments up to 2^30 land in the kernel range, so live user
  // pointers are not rejected by their top bit.
  return (void*)(uintptr_t)((uintptr_t)0 - (uintptr_t)alignment);
}

static int isSentinelShape(uintptr_t address) {
  const uintptr_t negative = (uintptr_t)0 - address;
  return negative != 0 && (negative & (negative - 1)) == 0;
}

static uintptr_t alignedUserAddress(uintptr_t baseAddress, size_t alignment, int* overflow) {
  *overflow = 0;
  if ((uintptr_t)sizeof(AllocHeader) > UINTPTR_MAX - baseAddress) {
    *overflow = 1;
    return 0;
  }
  const uintptr_t withHeader = baseAddress + (uintptr_t)sizeof(AllocHeader);
  if ((uintptr_t)(alignment - 1) > UINTPTR_MAX - withHeader) {
    *overflow = 1;
    return 0;
  }
  uintptr_t aligned = (withHeader + (uintptr_t)(alignment - 1)) & ~(uintptr_t)(alignment - 1);
  while (isSentinelShape(aligned)) {
    if ((uintptr_t)alignment > UINTPTR_MAX - aligned) {
      *overflow = 1;
      return 0;
    }
    aligned += (uintptr_t)alignment;
  }
  return aligned;
}

static void* allocateStorage(size_t size, size_t alignment, int zeroed) {
  // aligned_alloc is not used: C11 requires size to be a multiple of alignment
  // and the macOS deployment surface lacks it. Store the malloc base pointer,
  // size, alignment, and magic in the padding immediately before the aligned
  // user address instead. The header makes dealloc and realloc reject a
  // mismatched layout before touching the host allocator.
  const size_t total = checkedTotalSize(size, alignment);
  void* base = malloc(total);
  if (base == NULL) { panicAllocation(ZOM_ALLOC_MESSAGE_OOM); }

  const uintptr_t raw = (uintptr_t)base;
  int overflow = 0;
  const uintptr_t alignedAddress = alignedUserAddress(raw, alignment, &overflow);
  if (overflow) {
    free(base);
    panicAllocation(ZOM_ALLOC_MESSAGE_OVERFLOW);
  }
  void* aligned = (void*)alignedAddress;
  AllocHeader header;
  header.base = base;
  header.size = (uint64_t)size;
  header.alignment = (uint64_t)alignment;
  header.magic = ZOM_ALLOC_HEADER_MAGIC;
  memcpy((void*)(alignedAddress - sizeof(AllocHeader)), &header, sizeof(header));
  if (zeroed) { memset(aligned, 0, size); }
  return aligned;
}

// Caller contract: `pointer` is null, the canonical sentinel, or a live
// allocation produced by this ABI. Alignment, sentinel-shape, and low-address
// checks run before this metadata read; the header check is limited layout
// validation for a live allocation and cannot prove liveness of a foreign
// address without dereferencing it.
static AllocHeader readValidatedHeader(const void* pointer, size_t size, size_t alignment) {
  const uintptr_t address = (uintptr_t)pointer;
  if (address < ZOM_ALLOC_MIN_USER_ADDRESS + (uintptr_t)sizeof(AllocHeader)) {
    panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT);
  }
  AllocHeader header;
  memcpy(&header, (const void*)(address - sizeof(AllocHeader)), sizeof(header));
  if (header.magic != ZOM_ALLOC_HEADER_MAGIC || header.base == NULL ||
      header.size != (uint64_t)size || header.alignment != (uint64_t)alignment) {
    panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT);
  }
  const uintptr_t baseAddress = (uintptr_t)header.base;
  if (baseAddress < ZOM_ALLOC_MIN_USER_ADDRESS) { panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT); }
  int overflow = 0;
  const uintptr_t derived = alignedUserAddress(baseAddress, alignment, &overflow);
  if (overflow || derived != address) { panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT); }
  return header;
}

static void checkLivePointer(void* pointer, size_t size, size_t alignment) {
  if (pointer == NULL) {
    if (size != 0) { panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT); }
    return;
  }
  if (pointer == zeroSizeSentinel(alignment)) {
    if (size != 0) { panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT); }
    return;
  }
  const uintptr_t address = (uintptr_t)pointer;
  if (isSentinelShape(address)) {
    // A sentinel for a different alignment; reject it without dereferencing.
    panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT);
  }
  if (size == 0) { panicAllocation(ZOM_ALLOC_MESSAGE_LAYOUT); }
  if ((address % alignment) != 0) { panicAllocation(ZOM_ALLOC_MESSAGE_POINTER_ALIGNMENT); }
}

void* __zom_heap_alloc(uint64_t size, uint64_t alignment) {
  ensureHostedThread();
  const size_t checkedAlign = checkedAlignment(alignment);
  const size_t checkedRequest = checkedSize(size);
  if (checkedRequest == 0) { return zeroSizeSentinel(checkedAlign); }
  return allocateStorage(checkedRequest, checkedAlign, 0);
}

void* __zom_heap_alloc_zeroed(uint64_t size, uint64_t alignment) {
  ensureHostedThread();
  const size_t checkedAlign = checkedAlignment(alignment);
  const size_t checkedRequest = checkedSize(size);
  if (checkedRequest == 0) { return zeroSizeSentinel(checkedAlign); }
  return allocateStorage(checkedRequest, checkedAlign, 1);
}

void* __zom_heap_realloc(void* pointer, uint64_t oldSize, uint64_t newSize, uint64_t alignment) {
  ensureHostedThread();
  const size_t checkedAlign = checkedAlignment(alignment);
  const size_t checkedOldSize = checkedSize(oldSize);
  const size_t checkedNewSize = checkedSize(newSize);
  checkLivePointer(pointer, checkedOldSize, checkedAlign);

  if (checkedNewSize == 0) {
    if (pointer != NULL && pointer != zeroSizeSentinel(checkedAlign)) {
      const AllocHeader header = readValidatedHeader(pointer, checkedOldSize, checkedAlign);
      free(header.base);
    }
    return zeroSizeSentinel(checkedAlign);
  }

  if (pointer == NULL || pointer == zeroSizeSentinel(checkedAlign)) {
    return allocateStorage(checkedNewSize, checkedAlign, 0);
  }

  const AllocHeader header = readValidatedHeader(pointer, checkedOldSize, checkedAlign);
  void* resized = allocateStorage(checkedNewSize, checkedAlign, 0);
  const size_t preserved = checkedOldSize < checkedNewSize ? checkedOldSize : checkedNewSize;
  memcpy(resized, pointer, preserved);
  free(header.base);
  return resized;
}

void __zom_heap_dealloc(void* pointer, uint64_t size, uint64_t alignment) {
  ensureHostedThread();
  const size_t checkedAlign = checkedAlignment(alignment);
  const size_t checkedBytes = checkedSize(size);
  checkLivePointer(pointer, checkedBytes, checkedAlign);
  if (pointer == NULL) { return; }
  if (checkedBytes == 0) { return; }
  const AllocHeader header = readValidatedHeader(pointer, checkedBytes, checkedAlign);
  free(header.base);
}
