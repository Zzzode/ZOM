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

// GenMC TCB stub for the refcount allocator boundary. runtime/refcount.h
// delegates panic aborts to zomFreestandingAllocAbort and final release
// deallocation to __zom_free; both are modeled here so the production header
// is included unchanged and no standard C atomics header is required.

#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

int genmc_refcount_abort_calls = 0;
int genmc_refcount_free_calls = 0;
void* genmc_refcount_freed_pointer = NULL;
uint64_t genmc_refcount_freed_size = 0;

_Noreturn void zomFreestandingAllocAbort(const char* message, uint64_t size) {
  (void)message;
  (void)size;
  __atomic_fetch_add(&genmc_refcount_abort_calls, 1, __ATOMIC_RELAXED);
  assert(0 && "unexpected reference count abort");
  __VERIFIER_thread_exit(NULL);
}

void __zom_free(void* pointer, uint64_t size) {
  const int prior_frees = __atomic_fetch_add(&genmc_refcount_free_calls, 1, __ATOMIC_RELAXED);
  assert(prior_frees == 0);
  assert(pointer != NULL);
  assert(size > 0);
  genmc_refcount_freed_pointer = pointer;
  genmc_refcount_freed_size = size;
  // Poison the freed storage so any use-after-free observation is visible.
  unsigned char* const bytes = (unsigned char*)pointer;
  const uint64_t poison_bytes = size < 8 ? size : 8;
  for (uint64_t index = 0; index < poison_bytes; ++index) { bytes[index] = 0xA5; }
}
