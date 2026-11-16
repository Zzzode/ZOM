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

// Freestanding Linux x86-64 raw syscall stubs for the task runtime.
//
// This header is the promoted form of the raw-syscall pattern first proven in
// tests/fixtures/linux-sandbox-runtime-fixture.c. It includes no libc header
// and makes no libc call: every operation is an inline `syscall` instruction.
// The translation unit that includes it is compiled with -ffreestanding and
// -fno-builtin, so the compiler cannot outline an implicit libcall either.
// Only the Linux x86-64 task runtime build includes this header.

#ifndef ZOM_RUNTIME_SYSCALL_LINUX_X86_64_H
#define ZOM_RUNTIME_SYSCALL_LINUX_X86_64_H

#include <stdint.h>

namespace zomlang {
namespace runtime {
namespace syscall {

// Stable x86-64 syscall numbers (see arch/x86/entry/syscalls/syscall_64.tbl).
constexpr int64_t kSysRead = 0;
constexpr int64_t kSysWrite = 1;
constexpr int64_t kSysMmap = 9;
constexpr int64_t kSysMprotect = 10;
constexpr int64_t kSysMunmap = 11;
constexpr int64_t kSysClone = 56;
constexpr int64_t kSysExit = 60;
constexpr int64_t kSysFutex = 202;
constexpr int64_t kSysExitGroup = 231;

// Errno values returned as negative numbers by the raw syscall convention.
constexpr int64_t kEintr = 4;
constexpr int64_t kEagain = 11;

// mmap/mprotect protection and flag constants.
constexpr uint64_t kProtNone = 0;
constexpr uint64_t kProtRead = 1;
constexpr uint64_t kProtWrite = 2;
constexpr uint64_t kMapPrivate = 0x02;
constexpr uint64_t kMapAnonymous = 0x20;

// clone(2) flags used by the task runtime. CSIGNAL is left zero: under
// CLONE_THREAD the kernel ignores the termination signal, and the zero is
// stated explicitly rather than assumed.
constexpr uint64_t kCloneVm = 0x00000100;
constexpr uint64_t kCloneFs = 0x00000200;
constexpr uint64_t kCloneFiles = 0x00000400;
constexpr uint64_t kCloneSigHand = 0x00000800;
constexpr uint64_t kCloneThread = 0x00010000;
constexpr uint64_t kCloneSysVSem = 0x00040000;
constexpr uint64_t kCloneChildClearTid = 0x00200000;
constexpr uint64_t kCloneChildSetTid = 0x01000000;

// futex(2) operations. General userspace parking uses the private variants,
// but the task-join wait deliberately uses the SHARED FUTEX_WAIT: the
// CLEARTID wake issued by the kernel in mm_release is always a non-private
// futex operation, and private/shared waits live in separate futex hashes, so
// a private waiter would never be woken by the kernel's clear-TID wake.
constexpr uint64_t kFutexWaitShared = 0;
constexpr uint64_t kFutexWakePrivate = 1 | 128;

constexpr int64_t kRawSyscallErrorBound = -4095;

// Returns the raw syscall result; values in [-4095, -1] encode a negative
// errno, matching the kernel's syscall return convention.
inline int64_t rawSyscall3(int64_t number, int64_t first, int64_t second, int64_t third) {
  register int64_t result asm("rax") = number;
  register int64_t argument1 asm("rdi") = first;
  register int64_t argument2 asm("rsi") = second;
  register int64_t argument3 asm("rdx") = third;
  asm volatile("syscall"
               : "+r"(result)
               : "r"(argument1), "r"(argument2), "r"(argument3)
               : "rcx", "r11", "memory");
  return result;
}

inline int64_t rawSyscall5(int64_t number, int64_t first, int64_t second, int64_t third,
                           int64_t fourth, int64_t fifth) {
  register int64_t result asm("rax") = number;
  register int64_t argument1 asm("rdi") = first;
  register int64_t argument2 asm("rsi") = second;
  register int64_t argument3 asm("rdx") = third;
  register int64_t argument4 asm("r10") = fourth;
  register int64_t argument5 asm("r8") = fifth;
  asm volatile("syscall"
               : "+r"(result)
               : "r"(argument1), "r"(argument2), "r"(argument3), "r"(argument4), "r"(argument5)
               : "rcx", "r11", "memory");
  return result;
}

inline int64_t rawSyscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                           int64_t fourth, int64_t fifth, int64_t sixth) {
  register int64_t result asm("rax") = number;
  register int64_t argument1 asm("rdi") = first;
  register int64_t argument2 asm("rsi") = second;
  register int64_t argument3 asm("rdx") = third;
  register int64_t argument4 asm("r10") = fourth;
  register int64_t argument5 asm("r8") = fifth;
  register int64_t argument6 asm("r9") = sixth;
  asm volatile("syscall"
               : "+r"(result)
               : "r"(argument1), "r"(argument2), "r"(argument3), "r"(argument4), "r"(argument5),
                 "r"(argument6)
               : "rcx", "r11", "memory");
  return result;
}

}  // namespace syscall
}  // namespace runtime
}  // namespace zomlang

#endif  // ZOM_RUNTIME_SYSCALL_LINUX_X86_64_H
