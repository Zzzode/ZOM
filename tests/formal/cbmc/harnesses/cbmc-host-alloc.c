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

// Bounded CBMC harness for runtime/alloc.c. TCB boundaries: host malloc/free
// are replaced through harness-local macro renaming so each allocation is a
// CBMC dynamic object with deterministic failure and overflow injection; the
// panic renderer and raw-task rejection are stub boundaries.

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

#define malloc __zom_cbmc_malloc
#define free __zom_cbmc_free
#define memcpy __zom_cbmc_memcpy
#define memset __zom_cbmc_memset
#include "runtime/alloc.c"
#undef malloc
#undef free
#undef memcpy
#undef memset

static int cbmc_all_zero4(const unsigned char* bytes) {
  return bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0;
}

static void cbmc_fill4(unsigned char* bytes) {
  bytes[0] = 1;
  bytes[1] = 2;
  bytes[2] = 3;
  bytes[3] = 4;
}

static void cbmc_fill8(unsigned char* bytes) {
  bytes[0] = 1;
  bytes[1] = 2;
  bytes[2] = 3;
  bytes[3] = 4;
  bytes[4] = 5;
  bytes[5] = 6;
  bytes[6] = 7;
  bytes[7] = 8;
}

static int cbmc_prefix4(const unsigned char* bytes) {
  return bytes[0] == 1 && bytes[1] == 2 && bytes[2] == 3 && bytes[3] == 4;
}

static void cbmc_expect_panic(int tag, const char* message) {
  zom_cbmc_panic_expected = 1;
  zom_cbmc_alloc_tag = tag;
  zom_cbmc_expected_panic_message = message;
}

#if !defined(ZOM_CBMC_CASE)
#error "The host allocator harness requires ZOM_CBMC_CASE to select one bounded scenario."
#endif

#if ZOM_CBMC_CASE == 0
int cbmc_alloc_success_sentinel(void) {
  void* zero16 = __zom_heap_alloc(0, 16);
  void* zero32 = __zom_heap_alloc_zeroed(0, 32);
  __CPROVER_assert(zero16 == (void*)((uintptr_t)0 - (uintptr_t)16),
                   "zero-size sentinel for alignment 16");
  __CPROVER_assert(zero32 == (void*)((uintptr_t)0 - (uintptr_t)32),
                   "zero-size sentinel for alignment 32");
  __zom_heap_dealloc(zero16, 0, 16);
  __zom_heap_dealloc(zero32, 0, 32);
  __zom_heap_dealloc(NULL, 0, 16);
  __CPROVER_assert(zom_cbmc_malloc_calls == 0, "zero-size allocation skips host malloc");
  __CPROVER_assert(zom_cbmc_free_calls == 0, "sentinel and null dealloc skip host free");
  ZOM_COVER(zero16 == (void*)((uintptr_t)0 - (uintptr_t)16) && zom_cbmc_malloc_calls == 0);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 1
int cbmc_alloc_success_alloc(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  __CPROVER_assert(pointer != NULL, "allocation returns non-null");
  __CPROVER_assert(((uintptr_t)pointer % 16) == 0, "allocation honors alignment");
  const AllocHeader* header = (const AllocHeader*)((const char*)pointer - sizeof(AllocHeader));
  __CPROVER_assert(header->magic == ZOM_ALLOC_HEADER_MAGIC, "allocation header magic stored");
  __CPROVER_assert(header->size == 32, "allocation header size stored");
  __CPROVER_assert(header->alignment == 16, "allocation header alignment stored");
  __CPROVER_assert(header->base != NULL, "allocation header base stored");
  __zom_heap_dealloc(pointer, 32, 16);
  __CPROVER_assert(zom_cbmc_malloc_calls == 1, "one host allocation");
  __CPROVER_assert(zom_cbmc_free_calls == 1, "one host free");
  ZOM_COVER(zom_cbmc_malloc_calls == 1 && zom_cbmc_free_calls == 1);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 2
int cbmc_alloc_success_zeroed(void) {
  void* pointer = __zom_heap_alloc_zeroed(4, 16);
  __CPROVER_assert(pointer != NULL, "zeroed allocation returns non-null");
  int zeroed = cbmc_all_zero4((const unsigned char*)pointer);
  __CPROVER_assert(zeroed, "zeroed allocation is zero");
  __CPROVER_assert(zom_cbmc_malloc_calls == 1 && zom_cbmc_free_calls == 0,
                   "zeroed allocation calls host malloc once");
  ZOM_COVER(zeroed && zom_cbmc_malloc_calls == 1);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 3
int cbmc_alloc_success_realloc_null(void) {
  void* pointer = __zom_heap_realloc(NULL, 0, 48, 16);
  __CPROVER_assert(pointer != NULL, "realloc null allocates");
  __CPROVER_assert(((uintptr_t)pointer % 16) == 0, "realloc null honors alignment");
  const AllocHeader* header = (const AllocHeader*)((const char*)pointer - sizeof(AllocHeader));
  __CPROVER_assert(header->size == 48, "realloc null stores new size");
  __CPROVER_assert(zom_cbmc_malloc_calls == 1 && zom_cbmc_free_calls == 0,
                   "realloc null calls host malloc once");
  ZOM_COVER(header->size == 48 && zom_cbmc_malloc_calls == 1);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 4
int cbmc_alloc_success_realloc_grow(void) {
  void* pointer = __zom_heap_alloc(4, 16);
  cbmc_fill4((unsigned char*)pointer);
  void* resized = __zom_heap_realloc(pointer, 4, 8, 16);
  __CPROVER_assert(resized != NULL, "realloc grow returns non-null");
  __CPROVER_assert(cbmc_prefix4((const unsigned char*)resized),
                   "realloc grow preserves the common prefix");
  __CPROVER_assert(zom_cbmc_malloc_calls == 2 && zom_cbmc_free_calls == 1,
                   "realloc grow allocates new and frees old once");
  ZOM_COVER(resized != NULL && zom_cbmc_free_calls == 1);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 5
int cbmc_alloc_success_realloc_shrink(void) {
  void* pointer = __zom_heap_alloc(8, 16);
  cbmc_fill8((unsigned char*)pointer);
  void* resized = __zom_heap_realloc(pointer, 8, 4, 16);
  __CPROVER_assert(resized != NULL, "realloc shrink returns non-null");
  __CPROVER_assert(cbmc_prefix4((const unsigned char*)resized),
                   "realloc shrink preserves the common prefix");
  __CPROVER_assert(zom_cbmc_malloc_calls == 2 && zom_cbmc_free_calls == 1,
                   "realloc shrink allocates new and frees old once");
  ZOM_COVER(resized != NULL && zom_cbmc_free_calls == 1);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 6
int cbmc_alloc_success_realloc_zero(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  void* result = __zom_heap_realloc(pointer, 32, 0, 16);
  __CPROVER_assert(result == (void*)((uintptr_t)0 - (uintptr_t)16),
                   "realloc to zero returns sentinel");
  __CPROVER_assert(zom_cbmc_malloc_calls == 1 && zom_cbmc_free_calls == 1,
                   "realloc to zero frees the live allocation once");
  ZOM_COVER(result == (void*)((uintptr_t)0 - (uintptr_t)16) && zom_cbmc_free_calls == 1);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 7
int cbmc_alloc_success_dealloc_null_sentinel(void) {
  void* sentinel = (void*)((uintptr_t)0 - (uintptr_t)32);
  __zom_heap_dealloc(NULL, 0, 16);
  __zom_heap_dealloc(sentinel, 0, 32);
  __CPROVER_assert(zom_cbmc_malloc_calls == 0 && zom_cbmc_free_calls == 0,
                   "null and sentinel dealloc are no-ops");
  ZOM_COVER(zom_cbmc_malloc_calls == 0 && zom_cbmc_free_calls == 0);

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 8
int cbmc_alloc_abort_align_zero(void) {
  cbmc_expect_panic(1, ZOM_ALLOC_MESSAGE_ALIGNMENT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 1);
  void* pointer = __zom_heap_alloc(32, 0);
  (void)pointer;
  __CPROVER_assert(0, "zero alignment must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 9
int cbmc_alloc_abort_align_non_power_two(void) {
  cbmc_expect_panic(1, ZOM_ALLOC_MESSAGE_ALIGNMENT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 1);
  void* pointer = __zom_heap_alloc(32, 6);
  (void)pointer;
  __CPROVER_assert(0, "non-power-of-two alignment must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 10
int cbmc_alloc_abort_raw_alloc(void) {
  zom_cbmc_raw_thread = 1;
  zom_cbmc_alloc_tag = 7;
  ZOM_COVER(zom_cbmc_raw_thread == 1 && zom_cbmc_alloc_tag == 7);
  void* pointer = __zom_heap_alloc(32, 16);
  (void)pointer;
  __CPROVER_assert(0, "raw task allocation must be rejected");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 11
int cbmc_alloc_abort_raw_alloc_zeroed(void) {
  zom_cbmc_raw_thread = 1;
  zom_cbmc_alloc_tag = 8;
  ZOM_COVER(zom_cbmc_raw_thread == 1 && zom_cbmc_alloc_tag == 8);
  void* pointer = __zom_heap_alloc_zeroed(32, 16);
  (void)pointer;
  __CPROVER_assert(0, "raw task zeroed allocation must be rejected");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 12
int cbmc_alloc_abort_raw_realloc(void) {
  zom_cbmc_raw_thread = 1;
  zom_cbmc_alloc_tag = 9;
  ZOM_COVER(zom_cbmc_raw_thread == 1 && zom_cbmc_alloc_tag == 9);
  void* pointer = __zom_heap_realloc(NULL, 0, 32, 16);
  (void)pointer;
  __CPROVER_assert(0, "raw task realloc must be rejected");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 13
int cbmc_alloc_abort_raw_dealloc(void) {
  zom_cbmc_raw_thread = 1;
  zom_cbmc_alloc_tag = 10;
  ZOM_COVER(zom_cbmc_raw_thread == 1 && zom_cbmc_alloc_tag == 10);
  __zom_heap_dealloc(NULL, 0, 16);
  __CPROVER_assert(0, "raw task dealloc must be rejected");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 14
int cbmc_alloc_abort_bad_magic(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  AllocHeader* header = (AllocHeader*)((char*)pointer - sizeof(AllocHeader));
  header->magic = 0;
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc(pointer, 32, 16);
  __CPROVER_assert(0, "bad magic must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 15
int cbmc_alloc_abort_bad_size(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc(pointer, 31, 16);
  __CPROVER_assert(0, "bad size must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 16
int cbmc_alloc_abort_bad_alignment_header(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  AllocHeader* header = (AllocHeader*)((char*)pointer - sizeof(AllocHeader));
  header->alignment = 32;
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc(pointer, 32, 16);
  __CPROVER_assert(0, "bad alignment header must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 17
int cbmc_alloc_abort_bad_base_null(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  AllocHeader* header = (AllocHeader*)((char*)pointer - sizeof(AllocHeader));
  header->base = NULL;
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc(pointer, 32, 16);
  __CPROVER_assert(0, "null base header must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 18
int cbmc_alloc_abort_low_address(void) {
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc((void*)(uintptr_t)16, 16, 16);
  __CPROVER_assert(0, "low address pointer must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 19
int cbmc_alloc_abort_misaligned_pointer(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  (void)pointer;
  cbmc_expect_panic(6, ZOM_ALLOC_MESSAGE_POINTER_ALIGNMENT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 6);
  __zom_heap_dealloc((void*)(uintptr_t)0x123456789abc0001ULL, 32, 16);
  __CPROVER_assert(0, "misaligned pointer must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 20
int cbmc_alloc_abort_null_pointer_nonzero_size(void) {
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc(NULL, 16, 16);
  __CPROVER_assert(0, "null pointer with nonzero size must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 21
int cbmc_alloc_abort_sentinel_wrong_alignment(void) {
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc((void*)((uintptr_t)0 - (uintptr_t)16), 0, 32);
  __CPROVER_assert(0, "sentinel for another alignment must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 22
int cbmc_alloc_abort_live_pointer_zero_size(void) {
  void* pointer = __zom_heap_alloc(32, 16);
  cbmc_expect_panic(5, ZOM_ALLOC_MESSAGE_LAYOUT);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 5);
  __zom_heap_dealloc(pointer, 0, 16);
  __CPROVER_assert(0, "live pointer with zero size must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 23
int cbmc_alloc_abort_size_overflow(void) {
  cbmc_expect_panic(3, ZOM_ALLOC_MESSAGE_OVERFLOW);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 3);
  void* pointer = __zom_heap_alloc(UINT64_MAX, 16);
  (void)pointer;
  __CPROVER_assert(0, "size overflow must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 24
int cbmc_alloc_abort_address_overflow(void) {
  zom_cbmc_malloc_overflow_address = 1;
  cbmc_expect_panic(4, ZOM_ALLOC_MESSAGE_OVERFLOW);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 4);
  void* pointer = __zom_heap_alloc(16, 16);
  (void)pointer;
  __CPROVER_assert(0, "address overflow must panic");

  return 0;
}
#endif

#if ZOM_CBMC_CASE == 25
int cbmc_alloc_abort_out_of_memory(void) {
  zom_cbmc_malloc_fail = 1;
  cbmc_expect_panic(2, ZOM_ALLOC_MESSAGE_OOM);
  ZOM_COVER(zom_cbmc_panic_expected == 1 && zom_cbmc_alloc_tag == 2);
  void* pointer = __zom_heap_alloc(32, 16);
  (void)pointer;
  __CPROVER_assert(0, "out of memory must panic");

  return 0;
}
#endif
