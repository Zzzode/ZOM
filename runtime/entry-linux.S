/* Copyright (c) 2026 Zode.Z. All rights reserved
 * Licensed under the Apache License, Version 2.0.
 */

.text
.globl _start
#if defined(__x86_64__)
.type _start,@function
_start:
  call zom.module_init
  movl %eax, %edi
  call __zom_runtime_exit
  ud2
#elif defined(__aarch64__)
.type _start,%function
_start:
  bl zom.module_init
  bl __zom_runtime_exit
  brk #0
#endif
.size _start, .-_start

.section .note.GNU-stack,"",%progbits
