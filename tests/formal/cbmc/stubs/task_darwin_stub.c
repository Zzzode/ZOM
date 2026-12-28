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

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

#include "runtime/task/task.h"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

enum {
  ZOM_CBMC_DARWIN_TASK_BYTES = 32,
  ZOM_CBMC_DARWIN_SLOT_BYTES = 64,
  ZOM_CBMC_DARWIN_STACK_BYTES = 256 * 1024,
  ZOM_CBMC_DARWIN_MESSAGE_LIMIT = 64,
  ZOM_CBMC_DARWIN_ATTR_INIT_FAILURE = 12,
  ZOM_CBMC_DARWIN_ATTR_INVALID = 22,
  ZOM_CBMC_DARWIN_CREATE_FAILURE = 11,
  ZOM_CBMC_DARWIN_JOIN_FAILURE = 3,
  ZOM_CBMC_DARWIN_THREAD_ID = 0x5441534B,
};

int zom_cbmc_darwin_malloc_calls = 0;
int zom_cbmc_darwin_malloc_fail = 0;
int zom_cbmc_darwin_free_calls = 0;
int zom_cbmc_darwin_free_poisoned = 0;
int zom_cbmc_darwin_attr_init_calls = 0;
int zom_cbmc_darwin_attr_init_fail = 0;
int zom_cbmc_darwin_attr_setstacksize_calls = 0;
int zom_cbmc_darwin_attr_setstacksize_fail = 0;
int64_t zom_cbmc_darwin_attr_stacksize = 0;
int zom_cbmc_darwin_attr_destroy_calls = 0;
int zom_cbmc_darwin_create_calls = 0;
int zom_cbmc_darwin_create_fail = 0;
int zom_cbmc_darwin_create_attr_matched = 0;
int zom_cbmc_darwin_join_calls = 0;
int zom_cbmc_darwin_join_fail = 0;
int zom_cbmc_darwin_write_calls = 0;
int64_t zom_cbmc_darwin_write_total = 0;
int64_t zom_cbmc_darwin_write_start_pointer = 0;
int zom_cbmc_darwin_write_script = 0;
int zom_cbmc_darwin_exit_calls = 0;
int64_t zom_cbmc_darwin_exit_status = -1;
int zom_cbmc_darwin_abort_expected = 0;
const char* zom_cbmc_darwin_expected_abort_message = NULL;
void* (*zom_cbmc_darwin_start)(void*) = NULL;
void* zom_cbmc_darwin_context = NULL;
uintptr_t zom_cbmc_darwin_thread_id = 0;

static _Alignas(16) unsigned char zom_cbmc_darwin_slot[ZOM_CBMC_DARWIN_SLOT_BYTES];
static int zom_cbmc_darwin_slot_live = 0;
static pthread_attr_t* zom_cbmc_darwin_attr = NULL;
static int zom_cbmc_darwin_attr_initialized = 0;
static int zom_cbmc_darwin_stacksize_set = 0;
static int zom_cbmc_darwin_partial_taken = 0;

static int zom_cbmc_darwin_message_matches(const char* expected) {
  if (expected == NULL || zom_cbmc_darwin_write_start_pointer == 0) { return 0; }
  if (zom_cbmc_darwin_write_total <= 0 ||
      zom_cbmc_darwin_write_total > ZOM_CBMC_DARWIN_MESSAGE_LIMIT) {
    return 0;
  }
  const char* const text = (const char*)(intptr_t)zom_cbmc_darwin_write_start_pointer;
  for (int64_t index = 0; index < ZOM_CBMC_DARWIN_MESSAGE_LIMIT; ++index) {
    if (index == zom_cbmc_darwin_write_total) { return expected[index] == '\0'; }
    if (expected[index] == '\0') { return 0; }
    if (expected[index] != text[index]) { return 0; }
  }
  return 0;
}

// TCB boundary: malloc and free are modeled by one bounded 64-byte aligned task
// slot. Free poisons the entire slot so reading a field after free returns a
// visible poison marker instead of the published result.
void* __zom_cbmc_darwin_malloc(size_t size) {
  zom_cbmc_darwin_malloc_calls++;
  __CPROVER_assert(size == ZOM_CBMC_DARWIN_TASK_BYTES,
                   "darwin task control block allocation size is 32 bytes");
  if (size != ZOM_CBMC_DARWIN_TASK_BYTES) {
    __CPROVER_assume(0);
    return NULL;
  }
  if (zom_cbmc_darwin_malloc_fail) { return NULL; }
  __CPROVER_assert(zom_cbmc_darwin_slot_live == 0, "bounded darwin task slot is free");
  if (zom_cbmc_darwin_slot_live != 0) {
    __CPROVER_assume(0);
    return NULL;
  }
  zom_cbmc_darwin_slot_live = 1;
  return (void*)zom_cbmc_darwin_slot;
}

void __zom_cbmc_darwin_free(void* pointer) {
  zom_cbmc_darwin_free_calls++;
  __CPROVER_assert(pointer == (void*)zom_cbmc_darwin_slot,
                   "darwin free receives the bounded task slot");
  __CPROVER_assert(zom_cbmc_darwin_slot_live == 1, "darwin free releases a live task slot once");
  if (pointer != (void*)zom_cbmc_darwin_slot || zom_cbmc_darwin_slot_live != 1) {
    __CPROVER_assume(0);
    return;
  }
  zom_cbmc_darwin_slot_live = 0;
  uint64_t* const words = (uint64_t*)zom_cbmc_darwin_slot;
  const uint64_t poison = UINT64_C(0xA5A5A5A5A5A5A5A5);
  words[0] = poison;
  words[1] = poison;
  words[2] = poison;
  words[3] = poison;
  words[4] = poison;
  words[5] = poison;
  words[6] = poison;
  words[7] = poison;
  zom_cbmc_darwin_free_poisoned = 1;
}

// TCB boundary: libSystem pthread attribute construction is modeled by a
// single attribute object with explicit failure toggles and the production
// 256 KiB stack size contract.
int __zom_cbmc_darwin_pthread_attr_init(pthread_attr_t* attributes) {
  zom_cbmc_darwin_attr_init_calls++;
  __CPROVER_assert(attributes != NULL, "pthread_attr_init receives an attribute object");
  __CPROVER_assert(zom_cbmc_darwin_attr_initialized == 0, "pthread_attr_init runs once");
  if (attributes == NULL || zom_cbmc_darwin_attr_initialized != 0) {
    __CPROVER_assume(0);
    return ZOM_CBMC_DARWIN_ATTR_INVALID;
  }
  if (zom_cbmc_darwin_attr_init_fail) { return ZOM_CBMC_DARWIN_ATTR_INIT_FAILURE; }
  zom_cbmc_darwin_attr = attributes;
  zom_cbmc_darwin_attr_initialized = 1;
  return 0;
}

int __zom_cbmc_darwin_pthread_attr_setstacksize(pthread_attr_t* attributes, size_t stacksize) {
  zom_cbmc_darwin_attr_setstacksize_calls++;
  __CPROVER_assert(zom_cbmc_darwin_attr_initialized == 1 && attributes == zom_cbmc_darwin_attr,
                   "pthread_attr_setstacksize uses the initialized attribute");
  __CPROVER_assert(stacksize == (size_t)ZOM_CBMC_DARWIN_STACK_BYTES,
                   "darwin task stack size is 256 KiB");
  zom_cbmc_darwin_attr_stacksize = (int64_t)stacksize;
  if (zom_cbmc_darwin_attr_initialized != 1 || attributes != zom_cbmc_darwin_attr ||
      stacksize != (size_t)ZOM_CBMC_DARWIN_STACK_BYTES) {
    __CPROVER_assume(0);
    return ZOM_CBMC_DARWIN_ATTR_INVALID;
  }
  if (zom_cbmc_darwin_attr_setstacksize_fail) { return ZOM_CBMC_DARWIN_ATTR_INVALID; }
  zom_cbmc_darwin_stacksize_set = 1;
  return 0;
}

int __zom_cbmc_darwin_pthread_attr_destroy(pthread_attr_t* attributes) {
  zom_cbmc_darwin_attr_destroy_calls++;
  __CPROVER_assert(zom_cbmc_darwin_attr_initialized == 1 && attributes == zom_cbmc_darwin_attr,
                   "pthread_attr_destroy uses the initialized attribute");
  if (zom_cbmc_darwin_attr_initialized != 1 || attributes != zom_cbmc_darwin_attr) {
    __CPROVER_assume(0);
    return ZOM_CBMC_DARWIN_ATTR_INVALID;
  }
  zom_cbmc_darwin_attr_initialized = 0;
  return 0;
}

// TCB boundary: pthread_create records the start routine and context for the
// harness to execute deterministically; it validates the configured attribute
// and bounded task slot, and returns a synthetic thread identity.
int __zom_cbmc_darwin_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                     void* (*start)(void*), void* context) {
  zom_cbmc_darwin_create_calls++;
  __CPROVER_assert(thread != NULL, "pthread_create receives a thread identity pointer");
  __CPROVER_assert(attributes == zom_cbmc_darwin_attr && zom_cbmc_darwin_attr_initialized == 1 &&
                       zom_cbmc_darwin_stacksize_set == 1,
                   "pthread_create uses the configured attribute");
  __CPROVER_assert(start != NULL, "pthread_create receives a start routine");
  __CPROVER_assert(context == (void*)zom_cbmc_darwin_slot && zom_cbmc_darwin_slot_live == 1,
                   "pthread_create context is the live bounded task slot");
  zom_cbmc_darwin_create_attr_matched =
      (attributes == zom_cbmc_darwin_attr && zom_cbmc_darwin_attr_initialized == 1 &&
       zom_cbmc_darwin_stacksize_set == 1)
          ? 1
          : 0;
  if (thread == NULL || attributes != zom_cbmc_darwin_attr ||
      zom_cbmc_darwin_attr_initialized != 1 || zom_cbmc_darwin_stacksize_set != 1 ||
      start == NULL || context != (void*)zom_cbmc_darwin_slot || zom_cbmc_darwin_slot_live != 1) {
    __CPROVER_assume(0);
    return ZOM_CBMC_DARWIN_ATTR_INVALID;
  }
  if (zom_cbmc_darwin_create_fail) { return ZOM_CBMC_DARWIN_CREATE_FAILURE; }
  zom_cbmc_darwin_start = start;
  zom_cbmc_darwin_context = context;
  zom_cbmc_darwin_thread_id = (uintptr_t)ZOM_CBMC_DARWIN_THREAD_ID;
  *thread = (pthread_t)zom_cbmc_darwin_thread_id;
  return 0;
}

int __zom_cbmc_darwin_pthread_join(pthread_t thread, void** result) {
  zom_cbmc_darwin_join_calls++;
  __CPROVER_assert(zom_cbmc_darwin_start != NULL && thread == (pthread_t)zom_cbmc_darwin_thread_id,
                   "pthread_join matches the created thread");
  __CPROVER_assert(result == NULL, "pthread_join requests no return value");
  if (zom_cbmc_darwin_start == NULL || thread != (pthread_t)zom_cbmc_darwin_thread_id ||
      result != NULL) {
    __CPROVER_assume(0);
    return ZOM_CBMC_DARWIN_JOIN_FAILURE;
  }
  if (zom_cbmc_darwin_join_fail) { return ZOM_CBMC_DARWIN_JOIN_FAILURE; }
  return 0;
}

// TCB boundary: libSystem stderr writes are modeled by an explicit script for
// normal writes, EINTR retry, and partial writes; the stub verifies that each
// accepted call continues at the next byte of the same diagnostic message.
ssize_t __zom_cbmc_darwin_write(int descriptor, const void* buffer, size_t size) {
  zom_cbmc_darwin_write_calls++;
  __CPROVER_assert(descriptor == 2, "darwin abort writes to stderr");
  __CPROVER_assert(buffer != NULL, "darwin abort buffer present");
  __CPROVER_assert(size > 0 && size <= ZOM_CBMC_DARWIN_MESSAGE_LIMIT,
                   "darwin abort write length bounded");
  if (descriptor != 2 || buffer == NULL || size == 0 || size > ZOM_CBMC_DARWIN_MESSAGE_LIMIT) {
    __CPROVER_assume(0);
    errno = EINVAL;
    return -1;
  }
  if ((zom_cbmc_darwin_write_script == 1 || zom_cbmc_darwin_write_script == 3) &&
      zom_cbmc_darwin_write_calls == 1) {
    errno = EINTR;
    return -1;
  }
  if (zom_cbmc_darwin_write_script == 4) {
    errno = EIO;
    return -1;
  }
  size_t accepted = size;
  if ((zom_cbmc_darwin_write_script == 2 || zom_cbmc_darwin_write_script == 3) &&
      !zom_cbmc_darwin_partial_taken && size > 1) {
    zom_cbmc_darwin_partial_taken = 1;
    accepted = size / 2;
  }
  const int64_t address = (int64_t)(intptr_t)buffer;
  if (zom_cbmc_darwin_write_total == 0) { zom_cbmc_darwin_write_start_pointer = address; }
  __CPROVER_assert(address == zom_cbmc_darwin_write_start_pointer + zom_cbmc_darwin_write_total,
                   "darwin abort write continues at the next message byte");
  if (address != zom_cbmc_darwin_write_start_pointer + zom_cbmc_darwin_write_total) {
    __CPROVER_assume(0);
    errno = EINVAL;
    return -1;
  }
  zom_cbmc_darwin_write_total += (int64_t)accepted;
  return (ssize_t)accepted;
}

_Noreturn void __zom_cbmc_darwin_exit(int status) {
  zom_cbmc_darwin_exit_calls++;
  zom_cbmc_darwin_exit_status = status;
  __CPROVER_assert(status == ZOM_TASK_SPAWN_ABORT_EXIT_STATUS,
                   "darwin task abort exit status is 70");
  __CPROVER_assert(zom_cbmc_darwin_abort_expected == 1, "unexpected darwin task abort");
  __CPROVER_assert(zom_cbmc_darwin_expected_abort_message != NULL,
                   "expected darwin task abort message set");
  __CPROVER_assert(zom_cbmc_darwin_write_calls >= 1,
                   "darwin task abort writes a diagnostic before exit");
  __CPROVER_assert(zom_cbmc_darwin_message_matches(zom_cbmc_darwin_expected_abort_message),
                   "darwin task abort diagnostic matches the expected message");
  __zom_cbmc_darwin_on_exit(status);
  __CPROVER_assume(0);
}
