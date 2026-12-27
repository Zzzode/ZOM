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

#include <stddef.h>
#include <stdint.h>

#include "runtime/panic.h"
#include "runtime/task/task.h"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

int zom_cbmc_malloc_calls = 0;
int zom_cbmc_free_calls = 0;
int zom_cbmc_malloc_fail = 0;
int zom_cbmc_malloc_overflow_address = 0;
void* zom_cbmc_live[8];
int zom_cbmc_live_count = 0;
int zom_cbmc_panic_expected = 0;
int zom_cbmc_panic_calls = 0;
const char* zom_cbmc_expected_panic_message = NULL;
const char* zom_cbmc_panic_message = NULL;
int zom_cbmc_reject_raw_calls = 0;
int zom_cbmc_alloc_tag = 0;
int zom_cbmc_raw_thread = 0;

enum { ZOM_CBMC_SLOT_BYTES = 128 };
static unsigned char zom_cbmc_slot0[ZOM_CBMC_SLOT_BYTES];
static unsigned char zom_cbmc_slot1[ZOM_CBMC_SLOT_BYTES];
static unsigned char zom_cbmc_slot2[ZOM_CBMC_SLOT_BYTES];
static unsigned char zom_cbmc_slot3[ZOM_CBMC_SLOT_BYTES];

// TCB boundary: host memcpy and memset are renamed through harness-local
// macros to unrolled small-size models for the header copy and prefix copies
// used by the bounded allocator scenarios.
void* __zom_cbmc_memcpy(void* destination, const void* source, size_t count) {
  if (count == 32) {
    uint64_t* out = (uint64_t*)destination;
    const uint64_t* in = (const uint64_t*)source;
    out[0] = in[0];
    out[1] = in[1];
    out[2] = in[2];
    out[3] = in[3];
    return destination;
  }
  if (count == 4 || count == 8) {
    unsigned char* out = (unsigned char*)destination;
    const unsigned char* in = (const unsigned char*)source;
    out[0] = in[0];
    out[1] = in[1];
    out[2] = in[2];
    out[3] = in[3];
    if (count == 8) {
      out[4] = in[4];
      out[5] = in[5];
      out[6] = in[6];
      out[7] = in[7];
    }
    return destination;
  }
  __CPROVER_assert(0, "unexpected bounded memcpy size");
  __CPROVER_assume(0);
  return destination;
}

void* __zom_cbmc_memset(void* destination, int value, size_t count) {
  if (count == 4) {
    unsigned char* out = (unsigned char*)destination;
    out[0] = (unsigned char)value;
    out[1] = (unsigned char)value;
    out[2] = (unsigned char)value;
    out[3] = (unsigned char)value;
    return destination;
  }
  __CPROVER_assert(0, "unexpected bounded memset size");
  __CPROVER_assume(0);
  return destination;
}

// TCB boundary: malloc and free are renamed through harness-local macros so
// the host heap is modeled as a bounded aligned arena while the harness
// controls failure and overflow shapes.
void* __zom_cbmc_malloc(size_t size) {
  zom_cbmc_malloc_calls++;
  if (zom_cbmc_malloc_fail) { return NULL; }
  if (zom_cbmc_malloc_overflow_address) { return (void*)(uintptr_t)(UINTPTR_MAX - (uintptr_t)7); }
  void* pointer = NULL;
  if (size == 67) {
    pointer = zom_cbmc_slot0;
  } else if (size == 71) {
    pointer = zom_cbmc_slot1;
  } else if (size == 95) {
    pointer = zom_cbmc_slot2;
  } else if (size == 111) {
    pointer = zom_cbmc_slot3;
  } else {
    __CPROVER_assert(0, "unexpected bounded host allocation size");
    __CPROVER_assume(0);
    return NULL;
  }
  if (zom_cbmc_live_count < 8) { zom_cbmc_live[zom_cbmc_live_count++] = pointer; }
  return pointer;
}

void __zom_cbmc_free(void* pointer) {
  zom_cbmc_free_calls++;
  if (zom_cbmc_malloc_overflow_address) { return; }
  __CPROVER_assert(pointer != NULL, "host free receives a non-null base");
  int found = 0;
#define ZOM_CBMC_LIVE_SLOT(index)                                       \
  if (index < zom_cbmc_live_count && zom_cbmc_live[index] == pointer) { \
    zom_cbmc_live[index] = NULL;                                        \
    found = 1;                                                          \
  }
  ZOM_CBMC_LIVE_SLOT(0)
  ZOM_CBMC_LIVE_SLOT(1)
  ZOM_CBMC_LIVE_SLOT(2)
  ZOM_CBMC_LIVE_SLOT(3)
  ZOM_CBMC_LIVE_SLOT(4)
  ZOM_CBMC_LIVE_SLOT(5)
  ZOM_CBMC_LIVE_SLOT(6)
  ZOM_CBMC_LIVE_SLOT(7)
#undef ZOM_CBMC_LIVE_SLOT
  __CPROVER_assert(found, "host free matches a live allocation exactly once");
  if (!found) { __CPROVER_assume(0); }
}

// TCB boundary: the panic renderer and process termination are modeled by a
// stub that validates the panic record kind, file, and diagnostic identity.
_Noreturn void __zom_panic(const ZomPanicInfo* info) {
  __CPROVER_assert(zom_cbmc_panic_expected == 1, "unexpected allocation panic");
  __CPROVER_assert(info != NULL, "panic info present");
  __CPROVER_assert(info->kind == ZOM_PANIC_RUNTIME, "allocation panic kind is runtime");
  __CPROVER_assert(info->span.file == NULL, "allocation panic file is null");
  __CPROVER_assert(zom_cbmc_expected_panic_message != NULL, "expected panic message set");
  __CPROVER_assert(info->message == zom_cbmc_expected_panic_message,
                   "allocation panic diagnostic matches the failing guard");
  if (zom_cbmc_alloc_tag == 1) {
    __CPROVER_assert(zom_cbmc_malloc_calls == 0 && zom_cbmc_free_calls == 0,
                     "alignment abort precedes host allocation");
  } else if (zom_cbmc_alloc_tag == 2) {
    __CPROVER_assert(zom_cbmc_malloc_calls == 1 && zom_cbmc_free_calls == 0,
                     "out of memory abort does not free");
  } else if (zom_cbmc_alloc_tag == 3) {
    __CPROVER_assert(zom_cbmc_malloc_calls == 0 && zom_cbmc_free_calls == 0,
                     "size overflow abort precedes host allocation");
  } else if (zom_cbmc_alloc_tag == 4) {
    __CPROVER_assert(zom_cbmc_malloc_calls == 1 && zom_cbmc_free_calls == 1,
                     "address overflow abort frees the host base first");
  } else if (zom_cbmc_alloc_tag == 5) {
    __CPROVER_assert(zom_cbmc_free_calls == 0, "layout abort does not free");
  } else {
    __CPROVER_assert(zom_cbmc_malloc_calls == 1 && zom_cbmc_free_calls == 0,
                     "pointer alignment abort does not free");
  }
  zom_cbmc_panic_calls++;
  zom_cbmc_panic_message = info->message;
  __CPROVER_assume(0);
}

// TCB boundary: raw-clone task identity belongs to the deferred task layer;
// the harness selects the thread kind.
int zomTaskCurrentThreadIsRaw(void) { return zom_cbmc_raw_thread; }

// TCB boundary: raw-task allocation rejection is a deferred task-path
// termination; the stub records the call and ends the path.
_Noreturn void zomTaskRejectRawAllocation(void) {
  zom_cbmc_reject_raw_calls++;
  __CPROVER_assert(zom_cbmc_raw_thread == 1, "raw allocation rejection requires a raw thread");
  __CPROVER_assert(zom_cbmc_malloc_calls == 0 && zom_cbmc_free_calls == 0,
                   "raw task rejection precedes host allocation");
  __CPROVER_assume(0);
}
