# Freestanding Task Runtime ABI

This note explains the physical runtime a compiled spawn/join program binds to
on Linux x86-64, and the lowering chain that reaches it. It is non-normative.
The user-visible language contract is `docs/spec/chapters/15-concurrency.md`;
the approved compiler and runtime contract is RFC 0060 with its trackers. When
those disagree, the specification and the production compiler plus tests win.

## Scope

One form reaches this runtime: the admitted zero-modifier single-`i64`
call-form spawn joined once through `Task<i64>::join`. The runtime exposes two
`extern "C"` symbols in the canonical `__zom_` domain and nothing else:

- `int64_t __zom_task_spawn(int64_t (*entry)(int64_t), int64_t argument)`
- `int64_t __zom_task_join(int64_t handle)`

The handle is the task control block (TCB) address carried in an `i64`. There
is no global task registry, no TLS, and no dependency on `zc` or libc.

## Lowering chain to the runtime

- **Builder.** The MIR recursive builder records a task initializer as a queued
  `PendingTask` and splits the entry block at the trailing return, emitting a
  `TaskSpawn` (`0x08`) or `TaskJoin` (`0x09`) terminator that writes its
  destination on the normal edge. A spawn/join caller becomes a
  spawn-join-return basic-block chain.
- **Verifiers.** The Built MIR verifier structurally validates the terminator
  shape and operand liveness; the LIR structural verifier proves block targets
  and reachability; the MIR-to-LIR translation validator independently
  reconstructs each spawn and join `ExternCall` contract (symbol, argument and
  result slots, carriers, and normal edge).
- **LIR.** `MirToLirLowering::lowerCombinedTaskSpawnJoinModule` lowers the
  caller to `__zom_task_spawn` then `__zom_task_join` extern calls, materializes
  the entry thunk address in a synthesized pointer slot, and returns the answer
  slot. A parameter-free caller folds to `zom.module_init`. The LIR
  `ExternCall` (`0x0c`) terminator carries the runtime symbol, explicit
  parameter and return carriers, and the continuation target.
- **LLVM and link.** The LLVM translator emits a lazy extern declaration for
  each `__zom_` symbol. The link plan registers the freestanding runtime object
  so the final executable resolves both symbols; a missing object fails the
  link gate by symbol name.
- **Session.** `CompilerSession` owns the ordered stage pipeline and publishes
  the verified Built MIR and ownership-checked MIR the lowerer consumes; the
  CLI `zomc run` drives object emission, linking, and execution.

## Task control block and stack

Each task owns one anonymous mapping of `kTaskMappingPages * kPageSize`
(64 pages, 256 KiB): one guard page at the low end, then 63 usable pages. The
mapping starts fully inaccessible and every page above the guard is opened
read-write, so a downward stack overflow faults on the guard page instead of
corrupting adjacent memory.

The TCB sits at the high end of the mapping, immediately below the page top.
Its layout is part of the assembly contract:

```text
offset 0   childTid   int32   clone SETTID/CLEARTID word
offset 4   padding    int32
offset 8   result     int64   written once by the trampoline on return
offset 16  mappingBase
offset 24  mappingSize
```

The struct size is 16-byte rounded so the child stack boundary immediately below
it is 16-byte aligned.

## Two-layer task startup

The parent pre-pushes three words onto the child stack, low to high: the TCB
pointer, the thunk pointer, and the user argument. The raw `clone(2)` syscall
returns in both contexts; the bridge keeps the parent path and redirects the
child into the trampoline with `rsp` already at the child stack. The trampoline
pops the three words, calls the thunk with the argument in `rdi`, stores the
return value at `TCB+8`, executes a release fence, and terminates only the task
with `exit`.

The clone flags request `VM|FS|FILES|SIGHAND|THREAD|SYSVSEM` plus
`CHILD_SETTID|CHILD_CLEARTID`. With `CLONE_THREAD`, the task shares the address
space (so the result store is visible to the joiner); `CLONE_FILES` and
`CLONE_SIGHAND` share the file table and signal dispositions with the creating
process, so a fault or signal in a task is process-wide rather than isolated.

## Race-free join and reclamation

The `childTid` word is a three-state latch. Before clone the parent writes a
non-zero sentinel (`-1`); the kernel overwrites it with the child tid on start
(`CHILD_SETTID`) and clears it to zero at task exit (`CHILD_CLEARTID`, which
also issues the futex wake). The parent never writes the word after clone, so it
cannot race those kernel stores.

`join` futex-waits on the word as a shared (non-private) wait, re-reading on
`EAGAIN`/`EINTR` until it observes zero. Once the kernel clear is observed, an
acquire fence orders the result store before the read, and `join` unmaps the
task's single mapping exactly once, returning the stored result. The handle is
consumed by the move, so a second `join` is impossible by construction and the
join-once obligation is enforced in the checker.

## Failure behavior

`mmap`, `mprotect`, or `clone` failure never returns an error handle to
generated code: the runtime writes a fixed message to stderr and calls
`exit_group` with status 70 (`kTaskSpawnAbortExitStatus`), terminating the whole
process. A task body that panics or traps terminates the whole process by
signal; the result slot is never read. A stack overflow faults on the guard
page and terminates the process by `SIGSEGV`.

## Tests

- The privileged integration lane (gated by
  `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS`) covers clean spawn/join, the
  zero-argument two-word ABI, the trampoline stack-alignment probe, multiple
  deterministic joins, the guard-page `SIGSEGV`, and the induced spawn-failure
  abort at status 70.
- The native-run CLI gate executes the admitted consumer end to end with an
  asserted exit code.
- The LIR validator ztests pin the combined spawn-join lowerer and its
  two-block rejection; the built-MIR and HIR tests pin the terminator and node
  shapes.
