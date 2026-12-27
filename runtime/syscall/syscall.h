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

#ifndef ZOM_RUNTIME_SYSCALL_H
#define ZOM_RUNTIME_SYSCALL_H

// The freestanding Linux runtime has no dependency on system or libc headers
// beyond the compiler-provided fixed-width integer types. The syscall numbers
// follow arch/x86/entry/syscalls/syscall_64.tbl and asm-generic/unistd.h.
#define ZOM_EINTR 4
#define ZOM_EAGAIN 11

#if defined(__x86_64__)
#define ZOM_SYS_WRITE 1
#define ZOM_SYS_MMAP 9
#define ZOM_SYS_MPROTECT 10
#define ZOM_SYS_MUNMAP 11
#define ZOM_SYS_SIGACTION 13
#define ZOM_SYS_SIGPROCMASK 14
#define ZOM_SYS_GETPID 39
#define ZOM_SYS_CLONE 56
#define ZOM_SYS_EXIT 60
#define ZOM_SYS_GETTID 186
#define ZOM_SYS_FUTEX 202
#define ZOM_SYS_EXIT_GROUP 231
#define ZOM_SYS_TGKILL 234
#elif defined(__aarch64__)
#define ZOM_SYS_WRITE 64
#define ZOM_SYS_EXIT 93
#define ZOM_SYS_EXIT_GROUP 94
#define ZOM_SYS_FUTEX 98
#define ZOM_SYS_TGKILL 131
#define ZOM_SYS_SIGACTION 134
#define ZOM_SYS_SIGPROCMASK 135
#define ZOM_SYS_GETPID 172
#define ZOM_SYS_GETTID 178
#define ZOM_SYS_MUNMAP 215
#define ZOM_SYS_CLONE 220
#define ZOM_SYS_MMAP 222
#define ZOM_SYS_MPROTECT 226
#else
#error Unsupported freestanding Linux syscall ABI
#endif

#ifndef __ASSEMBLER__

#include <stdint.h>

#ifdef ZOM_FORMAL_CBMC
// CBMC cannot model the inline assembly syscall ABI. Formal harnesses route
// every syscall through the explicit stub boundary in tests/formal/cbmc/stubs/
// so the stub decision table, including its fail-closed unknown-syscall path,
// is the only modeled kernel interface.
int64_t __zom_cbmc_syscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                            int64_t fourth, int64_t fifth, int64_t sixth);

static inline int64_t zomSyscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                                  int64_t fourth, int64_t fifth, int64_t sixth) {
  return __zom_cbmc_syscall6(number, first, second, third, fourth, fifth, sixth);
}
#elif defined(__x86_64__)
static inline int64_t zomSyscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                                  int64_t fourth, int64_t fifth, int64_t sixth) {
  register int64_t argument4 __asm__("r10") = fourth;
  register int64_t argument5 __asm__("r8") = fifth;
  register int64_t argument6 __asm__("r9") = sixth;
  __asm__ volatile("syscall"
                   : "+a"(number)
                   : "D"(first), "S"(second), "d"(third), "r"(argument4), "r"(argument5),
                     "r"(argument6)
                   : "rcx", "r11", "memory");
  return number;
}
#elif defined(__aarch64__)
static inline int64_t zomSyscall6(int64_t number, int64_t first, int64_t second, int64_t third,
                                  int64_t fourth, int64_t fifth, int64_t sixth) {
  register int64_t argument0 __asm__("x0") = first;
  register int64_t argument1 __asm__("x1") = second;
  register int64_t argument2 __asm__("x2") = third;
  register int64_t argument3 __asm__("x3") = fourth;
  register int64_t argument4 __asm__("x4") = fifth;
  register int64_t argument5 __asm__("x5") = sixth;
  register int64_t syscallNumber __asm__("x8") = number;
  __asm__ volatile("svc #0"
                   : "+r"(argument0)
                   : "r"(argument1), "r"(argument2), "r"(argument3), "r"(argument4), "r"(argument5),
                     "r"(syscallNumber)
                   : "memory");
  return argument0;
}
#else
#error Unsupported freestanding Linux syscall ABI
#endif

static inline int64_t zomSyscall3(int64_t number, int64_t first, int64_t second, int64_t third) {
  return zomSyscall6(number, first, second, third, 0, 0, 0);
}

_Noreturn static inline void zomExitGroup(int status) {
  zomSyscall3(ZOM_SYS_EXIT_GROUP, status, 0, 0);
  __builtin_trap();
}

#endif  // __ASSEMBLER__

#endif  // ZOM_RUNTIME_SYSCALL_H
