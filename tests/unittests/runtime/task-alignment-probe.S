/* Copyright (c) 2026 Zode.Z. All rights reserved
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 */

/*
 * Test-only alignment probe for the RFC 0060 trampoline. This function runs no
 * prologue: its first instruction samples rsp, which at a function entered by
 * `call` must be congruent to 8 modulo 16 under the SysV amd64 ABI. It returns
 * that congruence in rax so the joining thread can assert the trampoline set
 * up the entry alignment correctly, independent of compiler frame choices.
 */

.text
.globl zomProbeEntryAlignment
.type zomProbeEntryAlignment,@function
zomProbeEntryAlignment:
  movq %rsp, %rax
  andq $15, %rax
  ret
.size zomProbeEntryAlignment, .-zomProbeEntryAlignment

.section .note.GNU-stack,"",@progbits
