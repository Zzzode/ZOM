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
// See the License for the specific language governing permissions and limitations
// under the License.

#include "runtime/task/task.h"

#include <stdint.h>

#include "runtime/syscall/syscall.h"

// Raw clone wrapper defined in trampoline-x86_64.S. The parameter order follows
// the raw clone(2) syscall: parent_tid, then child_tid (moved into r10), then
// tls (already in r8). The parent gets the child tid, the child is redirected
// into __zom_task_trampoline with rsp already set to the pre-pushed child
// stack. Declared at global scope with C linkage so the name matches the
// assembly symbol exactly.
extern "C" int64_t __zom_clone_bridge(int64_t flags, int64_t childStack, int64_t parentTid,
                                      int64_t childTid, int64_t tls);

namespace zomlang {
namespace runtime {
namespace task {
namespace {

namespace sc = zomlang::runtime::syscall;

// Fixed abort text kept inside the freestanding TU so spawn failure needs no
// third runtime symbol and no hosted panic dependency.
constexpr char kSpawnAbortMessage[] = "zom: task spawn failed\n";

[[noreturn]] void abortSpawn() {
  sc::rawSyscall3(sc::kSysWrite, /*stderr=*/2, reinterpret_cast<int64_t>(kSpawnAbortMessage),
                  static_cast<int64_t>(sizeof(kSpawnAbortMessage) - 1));
  sc::rawSyscall3(sc::kSysExitGroup, kTaskSpawnAbortExitStatus, 0, 0);
  for (;;) {
    // Unreachable: exit_group does not return.
  }
}

uint64_t requiredCloneFlags() {
  return sc::kCloneVm | sc::kCloneFs | sc::kCloneFiles | sc::kCloneSigHand | sc::kCloneThread |
         sc::kCloneSysVSem | sc::kCloneChildSetTid | sc::kCloneChildClearTid;
}

}  // namespace

}  // namespace task
}  // namespace runtime
}  // namespace zomlang

namespace zt = zomlang::runtime::task;
namespace zsc = zomlang::runtime::syscall;

extern "C" int64_t __zom_task_spawn(zt::TaskEntryThunk entry, int64_t argument) {
  // One mapping for the guard, the usable stack, and the TCB. mmap starts the
  // whole region inaccessible; mprotect then opens every page above the guard.
  const int64_t mmapResult =
      zsc::rawSyscall6(zsc::kSysMmap, /*addr=*/0, zt::kTaskMappingSize, zsc::kProtNone,
                       zsc::kMapPrivate | zsc::kMapAnonymous, /*fd=*/-1, /*offset=*/0);
  if (mmapResult <= zsc::kRawSyscallErrorBound) { zt::abortSpawn(); }
  void* const mappingBase = reinterpret_cast<void*>(mmapResult);

  auto* const mappingBytes = static_cast<uint8_t*>(mappingBase);
  void* const usableBase = mappingBytes + zt::kPageSize;
  const size_t usableSize = zt::kTaskMappingSize - zt::kPageSize;
  if (zsc::rawSyscall3(zsc::kSysMprotect, reinterpret_cast<int64_t>(usableBase),
                       static_cast<int64_t>(usableSize), zsc::kProtRead | zsc::kProtWrite) < 0) {
    zsc::rawSyscall3(zsc::kSysMunmap, reinterpret_cast<int64_t>(mappingBase),
                     static_cast<int64_t>(zt::kTaskMappingSize), 0);
    zt::abortSpawn();
  }

  // The TCB sits at the high end, immediately below the page top. Its size is
  // 16-byte rounded, so the child stack boundary at the TCB address is aligned.
  auto* tcb = reinterpret_cast<zt::TaskControlBlock*>(mappingBytes + zt::kTaskMappingSize -
                                                      sizeof(zt::TaskControlBlock));
  // Seed the word before clone and never touch it afterwards: the kernel
  // SETTID overwrites the sentinel with the child tid, and CLEARTID clears it
  // to zero at exit. Writing it after clone would race those kernel stores.
  tcb->childTid = zt::kTaskTidSentinel;
  tcb->result = 0;
  tcb->mappingBase = mappingBase;
  tcb->mappingSize = zt::kTaskMappingSize;

  // Pre-push argument, thunk, then TCB. The last pushed word (TCB) is at the
  // lowest address, so the child enters 24 bytes below a 16-aligned boundary.
  auto* stackPointer = reinterpret_cast<uint64_t*>(tcb);
  *(--stackPointer) = static_cast<uint64_t>(argument);
  *(--stackPointer) = reinterpret_cast<uint64_t>(entry);
  *(--stackPointer) = reinterpret_cast<uint64_t>(tcb);

  const int64_t tidWord = reinterpret_cast<int64_t>(&tcb->childTid);
  const int64_t cloneResult =
      __zom_clone_bridge(static_cast<int64_t>(zt::requiredCloneFlags()),
                         reinterpret_cast<int64_t>(stackPointer), /*parentTid=*/0,
                         /*childTid=*/tidWord, /*tls=*/0);
  if (cloneResult < 0) {
    zsc::rawSyscall3(zsc::kSysMunmap, reinterpret_cast<int64_t>(mappingBase),
                     static_cast<int64_t>(zt::kTaskMappingSize), 0);
    zt::abortSpawn();
  }

  return reinterpret_cast<int64_t>(tcb);
}

extern "C" int64_t __zom_task_join(int64_t taskHandle) {
  auto* tcb = reinterpret_cast<zt::TaskControlBlock*>(taskHandle);

  // Wait on the kernel-cleared word. The observed value is passed as the futex
  // val so a wake that landed between the read and the wait cannot be lost.
  // EAGAIN and EINTR both simply re-read; EINTR is unreachable in the slice
  // because no signal handlers are installed, but the loop matches the shared
  // normative parking contract anyway.
  while (tcb->childTid != 0) {
    const int32_t observed = tcb->childTid;
    // SHARED wait: the kernel's CLONE_CHILD_CLEARTID wake in mm_release is a
    // non-private futex operation, so a private wait would miss it.
    zsc::rawSyscall6(zsc::kSysFutex, reinterpret_cast<int64_t>(&tcb->childTid),
                     zsc::kFutexWaitShared, observed, /*timeout=*/0,
                     /*uaddr2=*/0, /*val3=*/0);
  }

  // Acquire load paired with the trampoline's release: once the kernel-cleared
  // word is observed, this barrier guarantees the result store that preceded
  // it is also visible. Read every mapping field before the unmap invalidates
  // the TCB.
  asm volatile("lfence" ::: "memory");
  const int64_t result = tcb->result;
  void* const mappingBase = tcb->mappingBase;
  const size_t mappingSize = tcb->mappingSize;
  zsc::rawSyscall3(zsc::kSysMunmap, reinterpret_cast<int64_t>(mappingBase),
                   static_cast<int64_t>(mappingSize), 0);
  return result;
}
