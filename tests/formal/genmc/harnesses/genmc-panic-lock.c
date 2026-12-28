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

// GenMC weak-memory harness for the runtime/panic.c panic spin lock under RC11
// and IMM.
//
// Production runtime/panic.c is included directly with ZOM_FORMAL_GENMC and
// compiled without the Linux raw syscall ABI on the POSIX branch so the
// signal, write, and process exit boundaries are modeled by the TCB stub in
// tests/formal/genmc/stubs/panic_genmc_stub.c. Concurrent panic entry threads
// contend on gPanicLock through production panicLockAcquire; exactly one
// winner acquires the lock, writes the complete record, and models process
// termination with exit status 101, while every losing thread observes the
// termination flag through the external hook and exits cleanly without
// writing, releasing the lock, or observing partial shared record state.
//
// Bounds: ZOM_GENMC_TIER selects two or three panic threads. Both tiers use
// GenMC default spin-assume handling and the spin loop is bounded by the
// termination observation hook.

#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#ifndef ZOM_GENMC_TIER
#define ZOM_GENMC_TIER 0
#endif

#if ZOM_GENMC_TIER == 0
#define ZOM_GENMC_PANIC_THREADS 2
#elif ZOM_GENMC_TIER == 1
#define ZOM_GENMC_PANIC_THREADS 3
#else
#error "Unsupported ZOM_GENMC_TIER"
#endif

#include "runtime/panic.c"
#include "tests/formal/genmc/stubs/panic_genmc_stub.c"

static void* genmcPanicWorker(void* argument) {
  (void)argument;
  ZomPanicInfo info;
  info.kind = ZOM_PANIC_EXPLICIT;
  info.span.file = "x.c";
  info.span.line = 7;
  info.span.column = 3;
  info.span.byteStart = 0;
  info.span.byteEnd = 0;
  info.message = "genmc panic";
  info.payload = NULL;
  info.backtrace = NULL;
  info.taskId = 0;
  __zom_abort_panic(&info);
}

int main(void) {
  pthread_t threads[ZOM_GENMC_PANIC_THREADS];
  for (int index = 0; index < ZOM_GENMC_PANIC_THREADS; ++index) {
    pthread_create(&threads[index], NULL, genmcPanicWorker, NULL);
  }
  for (int index = 0; index < ZOM_GENMC_PANIC_THREADS; ++index) {
    pthread_join(threads[index], NULL);
  }
  assert(__atomic_load_n(&gPanicLock, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&genmc_panic_signal_calls, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&genmc_panic_write_calls, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&genmc_panic_exit_calls, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&genmc_panic_loser_exits, __ATOMIC_RELAXED) ==
         ZOM_GENMC_PANIC_THREADS - 1);
  assert(__atomic_load_n(&genmc_panic_terminated_observations, __ATOMIC_RELAXED) ==
         ZOM_GENMC_PANIC_THREADS - 1);
  assert(genmc_panic_exit_status == 101);
  assert(genmc_panic_record_complete == 1);
  assert(genmc_panic_record_bytes > 0);
  assert(genmc_panic_record_first == 'z');
  assert(genmc_panic_record_last == '\n');
  assert(genmc_panic_record_mid != 0);
  return 0;
}
