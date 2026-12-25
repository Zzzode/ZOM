# Native Task Runtime ABI

This non-normative note describes the runtime archive and the task operations
that reach it. [Concurrency](../../spec/chapters/15-concurrency.md) defines
the language semantics, and [RFC 0060](../../rfc/0060-concurrent-task-spawn-runtime.md)
describes the admitted task product.

## Compiler and loader boundaries

The admitted call-form spawn creates a single `i64` task and passes one
`i64` argument to a callable. A nullary callable uses an adapter. Consuming
`Task<i64>::join` returns the result. The recursive MIR builder emits
`TaskSpawn` and `TaskJoin` with explicit normal edges. Ownership checks
operand use and the consuming handle. LIR lowers the operations to
`ExternCall` and interns these fixed C ABI declarations in its module:

- `int64_t __zom_task_spawn(int64_t (*entry)(int64_t), int64_t argument)`
- `int64_t __zom_task_join(int64_t handle)`

LIR independently checks the declaration, operands, result and continuation.
LLVM emits the calls using the target C calling convention. The session owns
the MIR publication. The CLI owns object emission, verified link and
execution. The entry object provides the hosted C `main(argc, argv, envp)`,
forwards them to the `i32(i32, ptr, ptr)` module initializer, and calls the
archive's `__zom_runtime_exit`. The linker selects referenced task members from
the same archive.

## Linux x86-64 and AArch64

The Linux task implementation uses raw Linux system calls and
target-specific clone trampolines. Each task owns a mapping with an
inaccessible guard at its low end and a downward-growing stack. The
trampoline consumes a two-word startup frame, enters a C wrapper that
registers the task's kernel TID in an intrusive registry, runs the thunk on the
task stack, unregisters the task, publishes the result and exits the child
thread. The parent joins on the kernel child-TID clear notification and
acquires the published result before unmapping the stack and control block.
Thread creation failure exits the process with status 70. Invalid handles are
outside the generated ABI contract. Raw-clone tasks share the creator's TLS
pointer, so the hosted managed allocator consults this registry and rejects
calls from a raw task before any libc allocation call; see
[Managed Allocator Runtime ABI](runtime-allocator-abi.md).

## macOS x86-64 and arm64

The runtime uses libSystem for guarded pthread stacks, thread lifecycle,
and process primitives. The C task symbols and one-use handles have the same
calling contract. Apple ld and the verified SDK stub construct the host
Mach-O image. The executable inspector uses the Mach-O spelling of the
runtime namespace.

## Panic and drop

The static archive is built from C and assembly and carries no C++ library
dependency. Under the abort panic strategy, `__zom_panic` and
`__zom_abort_panic` format one bounded single-line record
`zom: panic: <kind>: <file>:<line>:<column>: <detail>\n` into a fixed 8,192-byte
stack buffer under a process-wide static atomic spin lock (GCC/Clang atomic
exchange on Linux, macOS, and MinGW; MSVC `_InterlockedExchange` otherwise),
write it to standard error, and terminate with exit code `101` without
unwinding or running user cleanup. The file component is bounded to 1,024
output bytes and the detail component to 7,104 output bytes. On Linux, stderr
is written with the direct raw `write(2)` syscall and
termination uses `zomExitGroup(101)` (`exit_group(101)`) for the main thread and
raw-clone tasks alike, so a raw-clone panic touches no libc TLS, `errno`, stdio,
or profile state and terminates the whole process rather than a single thread.
The Linux raw path blocks `SIGPIPE` for the panicking thread with the raw
signal-mask syscall before writing; non-Linux POSIX ignores `SIGPIPE`, so a
closed stderr yields `EPIPE` and the exit code remains `101` rather than signal
exit. Non-Linux POSIX uses `write` and `_Exit(101)`; Windows uses `_write` and
`_exit(101)`. The panic entry point and its lock are non-reentrant and not
async-signal-safe; signal handlers and fault contexts must not call them. The
runtime archive provides no drop entry; normal-path drop cleanup is
compiler-side structured glue or a module-local vtable drop thunk. The abort
path runs none of that cleanup, including declared `deinit` bodies (RFC 0069
G4). Unwind remains outside this runtime slice; any future unwind strategy
reuses the same G4 normal-path drop actions.

## Verification

- `runtime-c-abi` links as C and exercises the runtime archive.
- The Linux privileged task suite verifies stack alignment, guard faults,
  consuming joins, injected allocation failures, and whole-process exit `101`
  with one canonical stderr record when a raw-clone task panics.
- `alloc-test` verifies that a raw Linux task calling the hosted allocator
  terminates with the fixed raw-task abort status.
- `native-run-cli` and `native-backend-cli` execute generated task programs.
  The latter exercises both the build and installed runtime archive.
