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

// GenMC TCB stub for the panic external-termination boundary. This file is
// included into genmc-panic-lock.c after runtime/panic.c so the single GenMC
// translation unit executes production panic formatting, locking, and writing
// while the POSIX signal/write/_Exit boundary is modeled here.

#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

#ifndef ZOM_GENMC_PANIC_RECORD_CAPACITY
#define ZOM_GENMC_PANIC_RECORD_CAPACITY 256
#endif

// Atomic observation counters are updated through __atomic builtins; GenMC
// models the RMW order on each counter. The record fields and termination
// status are message-passed from the winning thread to losing threads through
// the release store and acquire load of genmc_panic_terminated.
int genmc_panic_signal_calls = 0;
int genmc_panic_write_calls = 0;
int genmc_panic_exit_calls = 0;
int genmc_panic_loser_exits = 0;
int genmc_panic_terminated_observations = 0;
int genmc_panic_terminated = 0;
int genmc_panic_record_bytes = 0;
int genmc_panic_record_complete = 0;
int genmc_panic_record_first = 0;
int genmc_panic_record_last = 0;
int genmc_panic_record_mid = 0;
int genmc_panic_exit_status = -1;

zom_genmc_sighandler_t signal(int signal_number, zom_genmc_sighandler_t handler) {
  assert(signal_number == SIGPIPE);
  assert(handler == SIG_IGN);
  __atomic_fetch_add(&genmc_panic_signal_calls, 1, __ATOMIC_RELAXED);
  return handler;
}

ssize_t write(int fd, const void* buffer, size_t count) {
  assert(fd == STDERR_FILENO);
  assert(count > 0);
  assert(count <= ZOM_GENMC_PANIC_RECORD_CAPACITY);
  const int prior_writers = __atomic_fetch_add(&genmc_panic_write_calls, 1, __ATOMIC_RELAXED);
  assert(prior_writers == 0);
  assert(__atomic_load_n(&gPanicLock, __ATOMIC_RELAXED) == 1);
  const char* const bytes = (const char*)buffer;
  assert(bytes[0] == 'z');
  assert(bytes[1] == 'o');
  assert(bytes[2] == 'm');
  assert(bytes[3] == ':');
  assert(bytes[4] == ' ');
  assert(bytes[5] == 'p');
  assert(bytes[6] == 'a');
  assert(bytes[7] == 'n');
  assert(bytes[8] == 'i');
  assert(bytes[9] == 'c');
  assert(bytes[10] == ':');
  assert(bytes[11] == ' ');
  assert(bytes[count - 1] == '\n');
  // The winning thread publishes a bounded shared summary of the completed
  // record. Losing threads never read it until the release termination signal.
  genmc_panic_record_first = bytes[0];
  genmc_panic_record_last = bytes[count - 1];
  genmc_panic_record_mid = bytes[count / 2];
  genmc_panic_record_bytes = (int)count;
  genmc_panic_record_complete = 1;
  return (ssize_t)count;
}

void __zom_genmc_panic_terminated(void) {
  if (__atomic_load_n(&genmc_panic_terminated, __ATOMIC_ACQUIRE) == 0) { return; }
  __atomic_fetch_add(&genmc_panic_terminated_observations, 1, __ATOMIC_RELAXED);
  // The acquire load above orders every observation of the published record
  // after the winner's release store, so a loser must observe the complete
  // record and the monitored exit status without any partial state.
  assert(genmc_panic_record_complete == 1);
  assert(genmc_panic_record_bytes > 0);
  assert(genmc_panic_exit_status == 101);
  assert(genmc_panic_record_first == 'z');
  assert(genmc_panic_record_last == '\n');
  assert(genmc_panic_record_mid != 0);
  assert(__atomic_load_n(&gPanicLock, __ATOMIC_RELAXED) == 1);
  __atomic_fetch_add(&genmc_panic_loser_exits, 1, __ATOMIC_RELAXED);
  __VERIFIER_thread_exit(NULL);
}

_Noreturn void _Exit(int status) {
  const int prior_exits = __atomic_fetch_add(&genmc_panic_exit_calls, 1, __ATOMIC_RELAXED);
  assert(prior_exits == 0);
  assert(status == 101);
  assert(__atomic_load_n(&gPanicLock, __ATOMIC_RELAXED) == 1);
  assert(__atomic_load_n(&genmc_panic_write_calls, __ATOMIC_RELAXED) == 1);
  assert(genmc_panic_record_complete == 1);
  genmc_panic_exit_status = status;
  // Model process termination as an external event: signal termination after
  // the complete record is published, then end the winning thread cleanly.
  // The panic lock is intentionally never released.
  __atomic_store_n(&genmc_panic_terminated, 1, __ATOMIC_RELEASE);
  __VERIFIER_thread_exit(NULL);
}
