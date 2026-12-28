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

#ifndef ZOM_FORMAL_STUBS_H
#define ZOM_FORMAL_STUBS_H

#include <stddef.h>
#include <stdint.h>

#include "runtime/task/task.h"

// Cover goals only exist in the CBMC --cover pass. Pass 1 compiles them out so
// the same harness source file supports both required passes.
#ifdef ZOM_CBMC_COVER_PASS
#define ZOM_COVER(condition) __CPROVER_cover(condition)
#else
#define ZOM_COVER(condition) ((void)0)
#endif

// Shared models of the runtime TCB boundaries. Every stub lives in
// tests/formal/cbmc/stubs/ and records observed calls for harness assertions.

// Reference count stubs (freestanding allocator abort and free boundary).
extern int zom_cbmc_abort_expected;
extern int zom_cbmc_abort_tag;
extern int zom_cbmc_abort_calls;
extern int zom_cbmc_free_calls;
extern void* zom_cbmc_freed_pointer;
extern uint64_t zom_cbmc_freed_size;
extern const char* zom_cbmc_expected_abort_message;

// Syscall stub boundary for the panic write, signal mask, and exit paths.
extern int zom_cbmc_write_calls;
extern int64_t zom_cbmc_write_total;
extern int zom_cbmc_sigprocmask_calls;
extern int64_t zom_cbmc_exit_group_calls;
extern int64_t zom_cbmc_exit_group_status;
extern int zom_cbmc_write_script;
extern int zom_cbmc_first_write_byte;
extern int zom_cbmc_last_write_byte;
extern int64_t zom_cbmc_sequence;
extern int64_t zom_cbmc_sigprocmask_sequence;
extern int64_t zom_cbmc_first_write_sequence;

// Panic abort harness coverage-flush and raw-thread boundary.
extern int zom_cbmc_raw_thread;
extern int zom_cbmc_flush_calls;
extern int zom_cbmc_exit_hook_calls;
extern int zom_cbmc_scenario_tag;
extern int zom_cbmc_expected_length;

// Host allocator stubs (malloc/free replacement, panic, raw task rejection).
extern int zom_cbmc_malloc_calls;
extern int zom_cbmc_free_calls;
extern int zom_cbmc_malloc_fail;
extern int zom_cbmc_malloc_overflow_address;
extern void* zom_cbmc_live[8];
extern int zom_cbmc_live_count;
extern int zom_cbmc_panic_expected;
extern int zom_cbmc_panic_calls;
extern const char* zom_cbmc_expected_panic_message;
extern const char* zom_cbmc_panic_message;
extern int zom_cbmc_reject_raw_calls;
extern int zom_cbmc_alloc_tag;
void* __zom_cbmc_malloc(size_t size);
void __zom_cbmc_free(void* pointer);
void* __zom_cbmc_memcpy(void* destination, const void* source, size_t count);
void* __zom_cbmc_memset(void* destination, int value, size_t count);

// Entry and process stubs (module init, coverage flush, host exit).
extern int zom_cbmc_module_init_calls;
extern int32_t zom_cbmc_module_init_argc;
extern char** zom_cbmc_module_init_argv;
extern char** zom_cbmc_module_init_envp;
extern int32_t zom_cbmc_module_init_result;
extern int32_t zom_cbmc_expected_argc;
extern char** zom_cbmc_expected_argv;
extern char** zom_cbmc_expected_envp;
extern int32_t zom_cbmc_expected_status;
extern int zom_cbmc_entry_flush_calls;
extern int zom_cbmc_entry_exit_calls;
extern int32_t zom_cbmc_entry_exit_status;

// Harness-side callbacks invoked by stubs before an abort or exit path ends.
void __zom_cbmc_on_exit_group(int64_t status);
void __zom_cbmc_entry_on_exit(int32_t status);

// Freestanding allocator stubs (Linux syscall decision table, bounded mapping
// pool, and futex refill lock wait/wake model).
extern int zom_cbmc_fs_mmap_calls;
extern int zom_cbmc_fs_mmap_fail_calls;
extern int64_t zom_cbmc_fs_last_mmap_length;
extern int64_t zom_cbmc_fs_last_mmap_pointer;
extern int zom_cbmc_fs_munmap_calls;
extern int zom_cbmc_fs_munmap_fail_calls;
extern int64_t zom_cbmc_fs_last_munmap_length;
extern int64_t zom_cbmc_fs_last_munmap_pointer;
extern int zom_cbmc_fs_mmap_fail;
extern int zom_cbmc_fs_munmap_fail;
extern int zom_cbmc_fs_allow_large_mmap_fail;
extern int zom_cbmc_fs_futex_wait_calls;
extern int zom_cbmc_fs_futex_wake_calls;
extern int zom_cbmc_fs_exit_group_calls;
extern int64_t zom_cbmc_fs_exit_group_status;
extern int zom_cbmc_fs_write_calls;
extern int64_t zom_cbmc_fs_write_total;
extern int64_t zom_cbmc_fs_last_write_pointer;
extern int64_t zom_cbmc_fs_last_write_length;
extern int zom_cbmc_fs_abort_expected;
extern const char* zom_cbmc_fs_expected_abort_message;
extern int zom_cbmc_fs_allow_futex_wait;
void __zom_cbmc_on_futex_wait(uint32_t* lock);

// Linux raw-clone task stubs (syscall decision table, bounded task mapping
// pool, clone and trampoline layout boundary, futex join wait model, and abort
// diagnostic writer).
extern int zom_cbmc_task_mmap_calls;
extern int zom_cbmc_task_mmap_fail_calls;
extern int zom_cbmc_task_mprotect_calls;
extern int zom_cbmc_task_mprotect_fail_calls;
extern int64_t zom_cbmc_task_last_mmap_length;
extern int64_t zom_cbmc_task_last_mmap_pointer;
extern int64_t zom_cbmc_task_last_mprotect_pointer;
extern int64_t zom_cbmc_task_last_mprotect_length;
extern int64_t zom_cbmc_task_last_mprotect_protection;
extern int zom_cbmc_task_munmap_calls;
extern int zom_cbmc_task_munmap_fail_calls;
extern int64_t zom_cbmc_task_last_munmap_pointer;
extern int64_t zom_cbmc_task_last_munmap_length;
extern int zom_cbmc_task_live_mappings;
extern int zom_cbmc_task_unmap_poisoned;
extern int zom_cbmc_task_mmap_fail;
extern int zom_cbmc_task_mprotect_fail;
extern int zom_cbmc_task_munmap_fail;
extern int zom_cbmc_task_clone_calls;
extern int zom_cbmc_task_clone_fail;
extern int64_t zom_cbmc_task_clone_flags;
extern ZomTaskEntryThunk zom_cbmc_task_clone_entry;
extern int64_t zom_cbmc_task_clone_argument;
extern int64_t zom_cbmc_task_clone_stack;
extern int64_t zom_cbmc_task_clone_child_tid_pointer;
extern int32_t zom_cbmc_task_clone_child_tid_value;
extern int zom_cbmc_task_gettid_calls;
extern int32_t zom_cbmc_task_tid;
extern int zom_cbmc_task_futex_wait_calls;
extern int64_t zom_cbmc_task_last_futex_pointer;
extern int32_t zom_cbmc_task_last_futex_observed;
extern int zom_cbmc_task_futex_eagain_pending;
extern int zom_cbmc_task_futex_eintr_pending;
extern int zom_cbmc_task_futex_fatal;
extern int zom_cbmc_task_futex_wake;
extern int zom_cbmc_task_write_calls;
extern int64_t zom_cbmc_task_write_total;
extern int64_t zom_cbmc_task_write_start_pointer;
extern int zom_cbmc_task_write_script;
extern int zom_cbmc_task_exit_group_calls;
extern int64_t zom_cbmc_task_exit_group_status;
extern int zom_cbmc_task_abort_expected;
extern const char* zom_cbmc_task_expected_abort_message;
void __zom_cbmc_task_on_futex_wait(int64_t futex_pointer, int32_t observed);
void __zom_cbmc_task_on_exit_group(int64_t status);

// Darwin hosted task stubs (bounded task slot, attribute and thread boundary,
// abort diagnostic writer, and process exit model).
extern int zom_cbmc_darwin_malloc_calls;
extern int zom_cbmc_darwin_malloc_fail;
extern int zom_cbmc_darwin_free_calls;
extern int zom_cbmc_darwin_free_poisoned;
extern int zom_cbmc_darwin_attr_init_calls;
extern int zom_cbmc_darwin_attr_init_fail;
extern int zom_cbmc_darwin_attr_setstacksize_calls;
extern int zom_cbmc_darwin_attr_setstacksize_fail;
extern int64_t zom_cbmc_darwin_attr_stacksize;
extern int zom_cbmc_darwin_attr_destroy_calls;
extern int zom_cbmc_darwin_create_calls;
extern int zom_cbmc_darwin_create_fail;
extern int zom_cbmc_darwin_create_attr_matched;
extern int zom_cbmc_darwin_join_calls;
extern int zom_cbmc_darwin_join_fail;
extern int zom_cbmc_darwin_write_calls;
extern int64_t zom_cbmc_darwin_write_total;
extern int64_t zom_cbmc_darwin_write_start_pointer;
extern int zom_cbmc_darwin_write_script;
extern int zom_cbmc_darwin_exit_calls;
extern int64_t zom_cbmc_darwin_exit_status;
extern int zom_cbmc_darwin_abort_expected;
extern const char* zom_cbmc_darwin_expected_abort_message;
extern void* (*zom_cbmc_darwin_start)(void*);
extern void* zom_cbmc_darwin_context;
extern uintptr_t zom_cbmc_darwin_thread_id;
void __zom_cbmc_darwin_on_exit(int64_t status);

#endif  // ZOM_FORMAL_STUBS_H
