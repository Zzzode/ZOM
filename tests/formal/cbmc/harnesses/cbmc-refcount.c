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

// Bounded CBMC harness for runtime/refcount.h. Layer 1 models a single thread;
// weak-memory acquire/release ordering is a declared deferred obligation for
// Layer 2 GenMC. TCB boundaries: freestanding allocator abort and free stubs.

#include <stddef.h>
#include <stdint.h>

#include "runtime/refcount.h"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

static const char kInitZeroMessage[] = "zom: reference count initialized to zero\n";
static const char kOverflowMessage[] = "zom: reference count overflow\n";
static const char kZeroCountMessage[] = "zom: reference count is zero\n";
static const char kUnderflowMessage[] = "zom: reference count underflow\n";

int zom_cbmc_destroy_calls = 0;
static int zom_cbmc_destroy_value = 0;

static void cbmc_destroy(void* payload) {
  zom_cbmc_destroy_calls++;
  if (payload == &zom_cbmc_destroy_value) { zom_cbmc_destroy_value++; }
}

int cbmc_harness(void) {
  int mode;
  __CPROVER_assume(mode >= 0 && mode <= 10);
  ZomRefCount ref = {0};
  if (mode == 0) {
    zom_cbmc_abort_expected = 1;
    zom_cbmc_abort_tag = 1;
    zom_cbmc_expected_abort_message = kInitZeroMessage;
    zomRefCountInit(&ref, 0);
    __CPROVER_assert(0, "init zero must abort");
  } else if (mode == 1) {
    zomRefCountInit(&ref, 7);
    __CPROVER_assert(ref.count == 7, "init stores the nonzero count");
    ZOM_COVER(mode == 1 && ref.count == 7);
  } else if (mode == 2) {
    zomRefCountInit(&ref, 5);
    zomRefCountRetain(&ref);
    __CPROVER_assert(ref.count == 6, "retain increments by one");
    zomRefCountRetain(&ref);
    __CPROVER_assert(ref.count == 7, "repeated retain increments by one");
    ZOM_COVER(mode == 2 && ref.count == 7);
  } else if (mode == 3) {
    zomRefCountInit(&ref, UINT64_MAX);
    __CPROVER_assert(ref.count == UINT64_MAX, "maximum count stored");
    zom_cbmc_abort_expected = 1;
    zom_cbmc_abort_tag = 2;
    zom_cbmc_expected_abort_message = kOverflowMessage;
    zomRefCountRetain(&ref);
    __CPROVER_assert(0, "retain at UINT64_MAX must abort");
  } else if (mode == 4) {
    zomRefCountInit(&ref, 1);
    __CPROVER_assert(zomRefCountRelease(&ref) == 1, "final release returns one");
    __CPROVER_assert(ref.count == 0, "final release reaches zero");
    zom_cbmc_abort_expected = 1;
    zom_cbmc_abort_tag = 3;
    zom_cbmc_expected_abort_message = kZeroCountMessage;
    zomRefCountRetain(&ref);
    __CPROVER_assert(0, "retain on a zero count must abort");
  } else if (mode == 5) {
    zomRefCountInit(&ref, 3);
    __CPROVER_assert(zomRefCountRelease(&ref) == 0, "non-final release returns zero");
    __CPROVER_assert(ref.count == 2, "non-final release decrements");
    ZOM_COVER(mode == 5 && ref.count == 2);
  } else if (mode == 6) {
    zomRefCountInit(&ref, 1);
    __CPROVER_assert(zomRefCountRelease(&ref) == 1, "final release returns one");
    __CPROVER_assert(ref.count == 0, "final release reaches zero");
    ZOM_COVER(mode == 6 && ref.count == 0);
  } else if (mode == 7) {
    zom_cbmc_abort_expected = 1;
    zom_cbmc_abort_tag = 4;
    zom_cbmc_expected_abort_message = kUnderflowMessage;
    zomRefCountRelease(&ref);
    __CPROVER_assert(0, "release underflow must abort");
  } else if (mode == 8) {
    zom_cbmc_destroy_calls = 0;
    zom_cbmc_destroy_value = 41;
    zom_cbmc_free_calls = 0;
    zom_cbmc_freed_pointer = NULL;
    zom_cbmc_freed_size = 0;
    zomRefCountInit(&ref, 1);
    zomRefCountReleaseAndFree(&ref, cbmc_destroy, &zom_cbmc_destroy_value, 64);
    __CPROVER_assert(ref.count == 0, "release and free drains the count");
    __CPROVER_assert(zom_cbmc_destroy_calls == 1, "destroy runs once on the final reference");
    __CPROVER_assert(zom_cbmc_destroy_value == 42, "destroy received the payload");
    __CPROVER_assert(zom_cbmc_free_calls == 1, "free runs once on the final reference");
    __CPROVER_assert(zom_cbmc_freed_pointer == &zom_cbmc_destroy_value,
                     "free received the payload pointer");
    __CPROVER_assert(zom_cbmc_freed_size == 64, "free received the recorded size");
    ZOM_COVER(mode == 8 && zom_cbmc_destroy_calls == 1 && zom_cbmc_free_calls == 1);
  } else if (mode == 9) {
    int payload = 9;
    zom_cbmc_destroy_calls = 0;
    zom_cbmc_free_calls = 0;
    zomRefCountInit(&ref, 2);
    zomRefCountReleaseAndFree(&ref, cbmc_destroy, &payload, 32);
    __CPROVER_assert(ref.count == 1, "non-final release and free keeps one reference");
    __CPROVER_assert(zom_cbmc_destroy_calls == 0, "destroy skipped before the final reference");
    __CPROVER_assert(zom_cbmc_free_calls == 0, "free skipped before the final reference");
    ZOM_COVER(mode == 9 && ref.count == 1 && zom_cbmc_free_calls == 0);
  } else {
    int payload = 11;
    zom_cbmc_destroy_calls = 0;
    zom_cbmc_free_calls = 0;
    zomRefCountInit(&ref, 1);
    zomRefCountReleaseAndFree(&ref, NULL, &payload, 16);
    __CPROVER_assert(ref.count == 0, "null destroy still drains the count");
    __CPROVER_assert(zom_cbmc_destroy_calls == 0, "null destroy callback is skipped");
    __CPROVER_assert(zom_cbmc_free_calls == 1, "null destroy still frees once");
    __CPROVER_assert(zom_cbmc_freed_pointer == &payload, "free received the payload pointer");
    __CPROVER_assert(zom_cbmc_freed_size == 16, "free received the recorded size");
    ZOM_COVER(mode == 10 && zom_cbmc_free_calls == 1 && zom_cbmc_freed_size == 16);
  }
  return 0;
}
