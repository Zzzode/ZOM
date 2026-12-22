/* Copyright (c) 2026 Zode.Z. All rights reserved
 * Licensed under the Apache License, Version 2.0.
 */

#include "runtime/syscall/syscall.h"

.text
.globl zomCloneTask
.hidden zomCloneTask

/* clone returns only in the parent. In the child the stack points to two
 * words, [thunk, argument], followed immediately by the task control block.
 * Publish its result at byte 8 before exit lets the kernel clear childTid.
 */
#if defined(__x86_64__)
.type zomCloneTask,@function
zomCloneTask:
  movl $ZOM_SYS_CLONE, %eax
  movq %rdx, %r10             /* child_tid */
  xorl %edx, %edx             /* parent_tid */
  xorl %r8d, %r8d             /* tls */
  syscall
  testq %rax, %rax
  jnz .Lparent
  xorl %ebp, %ebp
  leaq 16(%rsp), %r12         /* task control block */
  popq %rsi                   /* user entry thunk */
  popq %rdi                   /* argument */
  movq %r12, %rdx             /* task control block */
  call zomRunRawTask
  movq %rax, 8(%r12)
  mfence
  movl $ZOM_SYS_EXIT, %eax
  xorl %edi, %edi
  syscall
  ud2
.Lparent:
  ret
#elif defined(__aarch64__)
.type zomCloneTask,%function
zomCloneTask:
  mov x8, #ZOM_SYS_CLONE
  mov x4, x2                  /* child_tid */
  mov x2, xzr                 /* parent_tid */
  mov x3, xzr                 /* tls */
  svc #0
  cbnz x0, .Lparent
  mov x29, xzr
  ldp x9, x0, [sp], #16
  mov x19, sp                 /* task control block */
  mov x1, x9                  /* user entry thunk */
  mov x2, x19                 /* task control block */
  bl zomRunRawTask
  str x0, [x19, #8]
  dmb ish
  mov x8, #ZOM_SYS_EXIT
  mov x0, xzr
  svc #0
  brk #0
.Lparent:
  ret
#endif
.size zomCloneTask, .-zomCloneTask

.section .note.GNU-stack,"",%progbits
