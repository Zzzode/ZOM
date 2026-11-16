/* Copyright (c) 2026 Zode.Z. All rights reserved
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Raw clone bridge and task entry trampoline for RFC 0060 (Linux x86-64).
 *
 * The parent pre-pushes three words onto the child stack, low to high:
 *   [TCB pointer][thunk pointer][user argument]
 * and passes the resulting 24-byte-lowered, 8-mod-16-aligned pointer as the
 * clone child stack. The raw clone syscall returns in both contexts: the
 * parent gets the child tid, the child gets zero with rsp set to that child
 * stack. The bridge redirects the child into the trampoline, which pops the
 * three words and makes an ordinary aligned call into the thunk.
 */

.text

/*
 * int64_t __zom_clone_bridge(int64_t flags, int64_t childStack,
 *                            int64_t parentTid, int64_t childTid, int64_t tls)
 *
 * All arguments are 8-byte syscall register values (addresses as integers).
 * The C ABI places them in rdi, rsi, rdx, rcx, r8, but the raw clone(2)
 * syscall order is (flags, child_stack, parent_tid, child_tid, tls) with the
 * fourth argument in r10, because the syscall instruction clobbers rcx. The
 * fifth C argument already arrives in r8, which is exactly the tls slot.
 */
.globl __zom_clone_bridge
.type __zom_clone_bridge,@function
__zom_clone_bridge:
  movl $56, %eax              /* SYS_clone */
  movq %rcx, %r10             /* arg4 child_tidptr: r10 */
  syscall
  testq %rax, %rax
  jnz .Lclone_parent          /* non-zero (and non-negative): parent path */
  xorl %ebp, %ebp             /* child: terminate the frame chain */
  jmp __zom_task_trampoline   /* rsp already equals the child stack */
.Lclone_parent:
  ret
.size __zom_clone_bridge, .-__zom_clone_bridge

/*
 * void __zom_task_trampoline()
 *
 * Entered with rsp pointing at the pre-pushed TCB word. On entry rsp % 16 == 8
 * because the parent pushed 24 bytes below a 16-aligned boundary.
 */
.globl __zom_task_trampoline
.type __zom_task_trampoline,@function
__zom_task_trampoline:
  popq %r12                   /* TCB pointer; rsp % 16 == 0 */
  popq %rax                   /* entry thunk; rsp % 16 == 8 */
  popq %rdi                   /* user argument (overrides inherited flags) */
  call *%rax                  /* push return address; thunk entry rsp % 16 == 8 */
  movq %rax, 8(%r12)          /* publish the result slot */
  /*
   * Release barrier so the result store is globally visible before the kernel
   * clears child_tid in mm_release (which the joiner waits on). Without it the
   * join side can observe the cleared word but still read the stale zero slot
   * under tight scheduling.
   */
  mfence
  movl $60, %eax              /* SYS_exit: terminate only this task */
  xorl %edi, %edi
  syscall
  ud2                         /* unreachable safety tail */
.size __zom_task_trampoline, .-__zom_task_trampoline

.section .note.GNU-stack,"",@progbits
