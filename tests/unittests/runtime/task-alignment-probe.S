/* Copyright (c) 2026 Zode.Z. All rights reserved
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 */

/*
 * Test-only alignment probe for the RFC 0060 trampoline. This function runs no
 * prologue and returns the initial stack pointer modulo 16. The SysV amd64
 * call pushes an eight-byte address, while AAPCS64 retains 16-byte alignment.
 */

.text
.globl zomProbeEntryAlignment
#if defined(__x86_64__)
.type zomProbeEntryAlignment,@function
zomProbeEntryAlignment:
  movq %rsp, %rax
  andq $15, %rax
  ret
#elif defined(__aarch64__)
.type zomProbeEntryAlignment,%function
zomProbeEntryAlignment:
  mov x0, sp
  and x0, x0, #15
  ret
#endif
.size zomProbeEntryAlignment, .-zomProbeEntryAlignment

.section .note.GNU-stack,"",%progbits
