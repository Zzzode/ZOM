---
rfc: 60
title: Concurrent Task Spawn And Join Runtime
type: runtime
status: IMPLEMENTING
author: ZOM Compiler Team
review-manager: rfc
required-owners: [concurrency, ir-backend, binder-checker, runtime-memory, spec-audit, verification]
approvers: [concurrency, ir-backend, binder-checker, runtime-memory, spec-audit, verification]
created: 2026-11-14
updated: 2026-11-23
area: runtime
requires: [7, 21, 43, 57]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0060-concurrent-task-spawn-runtime-review.md#discussion-record
decision: docs/rfc/tracking/0060-concurrent-task-spawn-runtime-review.md#decision-record
implementation: docs/rfc/tracking/0060-concurrent-task-spawn-runtime-review.md#implementation-tracker
tracking-issue: docs/rfc/tracking/0060-concurrent-task-spawn-runtime-review.md#review-tracker
---

# RFC 0060: Concurrent Task Spawn And Join Runtime

## Summary

This RFC gives the already-parsed `spawn` expression its first executable
semantics by introducing a minimal, memory-safe, OS-backed task runtime on
Linux x86-64. A `spawn` of an admitted non-capturing callable returns a
`Linear` `Task<i64>` handle whose sole consuming operation is `join()`, which
blocks until the kernel reports the task has fully stopped and then moves out
its scalar result. The first slice admits only zero- or one-`i64`-argument,
non-capturing callables returning `i64`, with a strict type-shape whitelist
that makes data races unrepresentable without introducing a `Send`/`Sync`
marker system. The restriction to a single integer width is deliberate: LIR
has no cast/ext/trunc statement today, so a mixed-width slice would have no
carrier for the ABI conversion; `Task<i32>` and every other width keep
draining `ZOM4095` until a later slice adds the cast carrier. The runtime is
a separate freestanding translation unit built from raw Linux syscalls
(`clone`, `mmap`, `munmap`, `futex`, `write`, `exit`, and `exit_group`) and
integrated into the existing static link through the canonical `__zom_`
runtime symbol domain; it adds no libc startup or pthread dependency.

## Motivation

`spawn` and `suspend` currently parse and retain AST nodes but fail closed at
the ownership surface with `ZOM4095 ConcurrencySemanticsUnavailable`; there is
no HIR/MIR/LIR node, no task type, and no runtime primitive. Users cannot
express any parallel work that actually executes. The adjacent machinery has
matured: non-capturing closures lower to a bare code pointer with an empty
environment (RFC 0057), the LLVM backend emits external-linkage definitions
(RFC 0021), and the platform layer links and runs a freestanding static binary
through a custom `_start` (RFC 0043). The blocking work is the runtime ABI,
the cross-task type admission, and the new IR extern-call path.

Every later concurrency feature (channels, cancellation, structured scopes,
shared state, async/await) needs a task, a guarded stack, a result slot, and a
provably safe join/reclaim point. This RFC defines that substrate and one
end-to-end executable slice.

## Goals

- Define the `Linear` `Task<i64>` handle and its single consuming
  `join(self) -> i64` operation in the core library.
- Give `spawn <callable>` an admitted lowering for non-capturing `i64`
  callables (zero or one `i64` argument, `i64` result) through HIR, MIR, LIR,
  and LLVM.
- Implement a freestanding task runtime exposing `__zom_task_spawn` and
  `__zom_task_join` in the canonical runtime symbol domain, using Linux
  `clone`, `mmap`, `munmap`, private `futex`, `write`, and `exit`/`exit_group`
  syscalls only.
- Make reclamation race-free by joining on a kernel-cleared TID word
  (`CLONE_CHILD_CLEARTID`) before unmapping any task memory.
- Guarantee memory safety by construction through a type-shape whitelist and a
  `Linear` task handle; no shared mutable memory is representable in the slice.
- Keep every unsupported concurrency shape failing closed with a registered
  diagnostic; never ICE, never run sequentially by surprise.
- Preserve the static freestanding link and the Linux x86-64-only target.

## Non-Goals

- No `Send`/`Sync` marker system and no shared-mutable-reference transfer. The
  ownership checker (RFC 0007) must land cross-task move semantics before
  non-whitelisted captures are admitted.
- No channels, mutexes, condition variables, or synchronization beyond the
  internal join futex.
- No async/await, futures, `suspend` scheduling, cancellation, timeouts, or
  work-stealing. `suspend` retains its AST node and `detached`, `blocking`,
  and `priority` retain their contextual modifier payload, but all stay
  rejected in the slice.
- No multi-argument (N>1) or aggregate/block-body spawn in the first slice;
  these need an argument block and HIR block-lifting contract defined later.
- No integer width other than `i64` in the first slice. LIR has no
  cast/ext/trunc statement and the LLVM translator emits no `Trunc`/`SExt`/
  `ZExt`, so mixed-width task values have no ABI carrier; widening the slice
  requires the cast-statement work recorded in the implementation plan.
- No seccomp sandbox policy change in the first slice. The existing sandbox
  whitelist (`compiler/driver/package/linux-sandbox-policy.cc`) contains
  neither `clone` (56) nor `futex` (202) and defaults to `SECCOMP_RET_TRAP`;
  task integration tests therefore run in a non-sandbox privileged lane, and
  the argument-constrained policy extension is a separately reviewed
  follow-up.
- No M:N scheduling or goroutines; one task maps to one kernel task for the
  slice's lifetime.
- No cross-target task support and no FFI.

## Prior Art

### Rust `std::thread::spawn` and `JoinHandle` (primary model)

Rust spawns an OS thread running a closure and returns a handle whose `join()`
blocks and returns the result; cross-thread capture is compile-time gated by
`Send` and lifetime bounds. ZOM copies the OS-thread plus explicit-handle-plus-join
shape and the compile-time capture restriction, substituting a stricter
type-shape whitelist plus `Linear` join-once for the not-yet-available `Send`
proof. ZOM avoids Rust's panic-across-join and `Result` wrapper because the
error-union ABI (RFC 0006) is incomplete and task bodies in the slice cannot
recover from a panic.

### Zig `std.Thread` and the Linux raw-clone implementations

Zig's freestanding-capable thread wrapper and the musl/glibc NPTL internals
demonstrate the correct raw `clone` protocol: a hand-written assembly
trampoline fixes the entry stack alignment, and `CLONE_CHILD_CLEARTID` with a
futex on the TID word provides the race-free join/reclaim point. ZOM adopts
both mechanisms explicitly rather than inventing a completion-latch protocol.
This is also the authoritative reason a plain futex completion word is
insufficient: only the kernel clearing the TID after the task stops touching
user memory makes the subsequent `munmap` safe.

### Go goroutines and channels

Go's M:N scheduler and CSP channels are the mature answer for cheap massive
concurrency, but require preemptable stacks, work stealing, and a memory model
ZOM does not have. ZOM deliberately does not adopt them now; the channel design
is deferred to build on the `Task` substrate rather than being invented early.

### Three common concurrency defects and how this design avoids them

1. **Data races from shared mutable state.** The whitelist refuses every
   non-integer type, including raw pointers (both mutabilities), references,
   and aggregates; admitted arguments are copied integers with no aliasing. A
   race is unrepresentable until ACCEPTED RFC 0062 replaces the whitelist with
   the `Send`/`Sync` marker gate.
2. **Use-after-unmap on join.** The kernel, not a user completion word, is the
   completion authority: `CLONE_CHILD_CLEARTID` wakes the joiner only after the
   task has released its context, so unmapping the stack cannot catch a running
   instruction fetch.
3. **Leaked or double-joined tasks.** `Task<i64>` is `Linear` and `join` is its
   sole consumer, so an un-joined handle is rejected by the checker and a moved
   handle cannot be joined twice. There is no `detached` escape hatch in the
   slice.

## Guide-Level Explanation

A user spawns independent integer work and collects each result exactly once:

```zom
fn compute(x: i64) -> i64 {
  return x * 2;
}

fn entry() -> i64 {
  let task: Task<i64> = spawn compute(21);
  let answer = task.join();
  return answer;
}
```

`spawn compute(21)` starts the callable on a new kernel task and immediately
returns a `Task<i64>` handle while `entry` continues. `join()` blocks until the
task has fully stopped and moves the `i64` into `answer`, so the program
returns `42`. Independent tasks run in parallel and are joined in any order;
because each produces an independent owned integer and no memory is shared,
the joined result is deterministic. `Task<i32>` and any non-`i64` width are
rejected with `ZOM4095` in this slice because the LIR layer has no
cast/ext/trunc carrier for the runtime's fixed `i64(i64)` ABI.

Forms the compiler rejects with a clear diagnostic include a capturing
closure, a raw-pointer or aggregate argument, more than one argument, a block
body, an unsupported modifier, any non-`i64` integer width, and joining a
value that is not a `Task`. Rejected forms never run sequentially by surprise.

## Reference-Level Design

### Surface and types

- `Task<i64>` is a nominal, `Linear`, non-`Copy` core generic type. Its sole
  runtime field holds the task control block (TCB) address as an `i64`
  carrier; the address is never exposed, named by user code, or user-copyable.
  Its only user-facing operation is `join(self) -> i64`, which consumes the
  handle. There is no global task registry and no separately allocated task id:
  the handle value is the TCB pointer, and TCB memory is reclaimed exactly
  once by the joining owner. A monotonic-id design was rejected because it
  would require an allocator-backed registry before RFC 0063's allocator slice
  exists.
- Marker path, pinned for this slice. A generic negative implementation
  (`impl !Copy for Task<T>;`) is not expressible in the current compiler: the
  marker-impl grammar has no type-parameter position, the parser rejects it
  with `ZOM2101 MarkerImplCannotBeGeneric` (fixture
  `marker_impl_generic_neg_24`), and the marker authority ships a `Copy`-only
  policy template with no structural `Linear` derivation. The slice therefore
  uses option (a) of the review record: a concrete negative implementation for
  the single admitted instantiation, `impl !Copy for Task<i64>;`, which the
  current grammar parses and `signature-facts.cc` records. Generic marker
  grammar widening, including generic negative/positive `Task<T>` impls and
  conditional marker implementations, belongs to ACCEPTED RFC 0062 (whose
  `requires` list includes this RFC, so it cannot be front-loaded); when that
  slice lands the concrete impl is replaced by the generic form in one
  repository-wide change with no compatibility shim.
- Join-once enforcement follows the three-layer contract fixed by ACCEPTED
  RFC 0062. The checker owns the `Linear` obligation: it publishes a
  spawn/join fact over the task local and rejects a task local that reaches
  the end of its scope without a dominating `join` with `ZOM4095`. The HIR
  and MIR builders consume the fact as a capability gate; the HIR and MIR
  verifiers perform only a local cross-check that each spawn/join node
  carries a fact consistent with the frozen checker inputs, and a mismatch is
  an `IrInvariantRejected` internal incident. No verifier gains a
  path-sensitive dominance analysis, and no verifier reconstructs the
  admission whitelist.
- `spawn` keeps its existing grammar. The slice admits a parenthesized call to
  a non-capturing callable with zero or one `i64` argument, or a bare
  non-capturing named function. Block-body spawn is not admitted; the grammar
  still parses it but it drains `ZOM4095` until an HIR block-lifting design
  lands. The statement form `spawn f();` wraps the expression in an
  `ExpressionStatement`; the join obligation applies to the anonymous spawn
  node itself and has its own compile-fail fixture.
- `spawn` and `suspend` are the only hard keyword tokens with AST nodes
  (`SpawnExpression`, `SuspendStatement`). `detached`, `blocking`, and
  `priority` are contextual identifier productions recognized by parser
  semantic predicates and retained as modifier/priority payload fields on
  `SpawnExpression`, not separate nodes or lexer tokens; all three remain
  rejected in the slice. `async`/`await`/`actor`/`channel` stay reserved
  keywords.

### Capture and type admission (checker)

Admission is a positive type-shape whitelist, not a Copy-proof test, because
the structural Copy policy currently admits both const and mutable raw
pointers (`core-distribution.cc` ships both mutabilities in its raw-pointer
policy, and `marker-proof.cc` admits them structurally). A `SpawnExpression`
is admitted only when all hold:

1. The callable is a non-capturing function or closure value (the RFC 0057
   empty-environment code-pointer form); it references no enclosing local.
2. There are zero or one arguments, and every argument's type is exactly
   `PrimitiveTypeData::I64`.
3. `RawPointerTypeData` (either mutability), `ReferenceTypeData`, every
   aggregate, tuple, array, enum, bool, float, `isize`/`usize`, and every
   other integer width (`I32`, `U32`, `U64`) are rejected regardless of
   their Copy proof.
4. The callable return type is exactly `I64`; the produced handle is
   `Task<i64>`.
5. The spawned body contains no `unsafe` block and no rejected statement.

Condition 5 is source-body-checkable and therefore applies only to
same-module callees; cross-module callees publish signatures and interfaces,
not bodies, across the binder boundary. A `spawn` naming an imported callee
drains `ZOM4095` in this slice until a later slice publishes the required body
properties as checked facts; the fail-close default already covers it today.

Every rejected condition emits the single headline `ZOM4095
ConcurrencySemanticsUnavailable`; the failed condition is carried in the
diagnostic note and format arguments rather than by allocating new codes, so
one code keeps one headline. The existing capture/ownership diagnostics still
fire where they already apply. This whitelist is explicitly temporary:
ACCEPTED RFC 0062 replaces it with the `Send`/`Sync` marker gate, and its
derivation tables name this RFC's whitelist as the superseded mechanism.

The checker publishes one spawn fact per admitted node carrying the
`SpawnExpression` ordinal, the admitted callable identity, the argument count
(zero or one), and the `I64` result/handle types; a matching join fact records
the consuming task local and the dominating-join obligation. The facts get
canonical codec entries and are consumed by the HIR builder; the HIR/MIR
verifiers cross-check the carried fact locally against the frozen checker
inputs and raise `IrInvariantRejected` on mismatch, never a user diagnostic.

### Freestanding runtime ABI (Linux x86-64)

A new `runtime/task/` translation unit is built as a standalone freestanding
OBJECT target, alongside a small shared `runtime/syscall/` layer that promotes
the raw syscall inline-stub pattern proven in
`tests/fixtures/linux-sandbox-runtime-fixture.c` (`rawSyscall3`, plus the
five- and six-argument stubs that `clone` and `futex` require). It has no
dependency on `zc` or the hosted `runtime/panic.cc` (which calls `std::abort`
and `write` and is not on the `zomc run` link line). `zc::Thread` is
explicitly unusable because it wraps pthread and assumes libc; the
`zc/core/mutex.cc` futex code is likewise hosted and not linkable, so the
runtime follows the musl/NPTL raw-syscall idiom rather than reusing it.

The current `zom-runtime-entry` target compiles pure assembly with only
`-fno-sanitize=all` (`runtime/CMakeLists.txt`). The new C target additionally
needs `-ffreestanding`, `-fno-stack-protector`, `-fno-builtin`, and
`-fno-sanitize=all` as compile options; `-nostdlib` is a link-driver flag and
is not applied to an OBJECT library, and freestanding linking stays the
existing host-`ld` path with empty CRT records. Three of the four flags have a
test-fixture precedent in the sandbox runtime fixture
(`-ffreestanding`, `-fno-stack-protector`, `-fno-sanitize=all`, alongside
`-fPIE`/`-fno-asynchronous-unwind-tables`); `-fno-builtin` is new to this
target and is the flag that actually suppresses implicit libcalls.

The TU exports exactly two symbols in the canonical `__zom_` domain so the
link-plan runtime-reference validator (`link-plan-codec.cc`, ELF domain
`__zom_`, strict ascending symbol order; ASCII order gives
`__zom_task_join` before `__zom_task_spawn`) recognizes them and the
unresolved-symbol gate fails by name if the runtime is absent:

| Symbol | C view | Behavior |
|---|---|---|
| `__zom_task_spawn` | `i64 entry(i64), i64 arg -> i64` TCB pointer | Allocate the single TCB-plus-stack mapping, clone a task running the trampoline; on `mmap`/`mprotect`/`clone` failure print a fixed message via raw `write(2)` and terminate the process with `exit_group` (231) and the named status constant `kTaskSpawnAbortExitStatus = 70` inside this call - it never returns an error and no third runtime symbol is exported |
| `__zom_task_join` | `i64 tcb -> i64` result | Wait on the kernel-cleared TID word inside the TCB, unmap the single mapping, return the stored result |

No negative `-errno` return is promised: a spawn failure is unrecoverable in a
freestanding program with no allocator fallback, and folding the abort into
`__zom_task_spawn` keeps the exported surface at two symbols. Both names are
appended to the required runtime symbol list and the new object is added to
the link request runtime records, which are currently empty for `zomc run`.

### TCB and stack layout

One logical mapping per task backs both the TCB and the stack. A single
`mmap` cannot carry two protection values, so the construction is the standard
two-syscall idiom: `mmap` the whole region `MAP_PRIVATE|MAP_ANONYMOUS` with
`PROT_NONE`, then `mprotect` the usable span (every page above the guard) to
`PROT_READ|PROT_WRITE`, leaving the low guard page inaccessible. It is still
one mapping, reclaimed by exactly one `munmap`; the fixed stack size and the
single guard page are named constants in the TU. The TCB sits at the high end
of the mapping, immediately below the page top, and its size is rounded up to
a multiple of 16 bytes so the TCB's lower boundary - the top of the usable
child stack, which grows downward from it - is contractually 16-byte aligned;
the trampoline arithmetic in the next section depends on that alignment.
Keeping TCB and stack in one mapping means join performs exactly one `munmap`,
there is no separately owned allocation to leak or double-free, and the futex
word's lifetime equals the mapping's lifetime. A single guard page matches
NPTL-level protection: stack-clash jumps larger than one page from a huge
stack-local array are not prevented and are documented as the accepted
residual, identical to hosted thread implementations. If either the `mmap`,
the `mprotect`, or `clone` fails, nothing has been published to user code: a
failure after a successful `mmap` unwinds with one `munmap` inside
`__zom_task_spawn` before the abort path, so no mapping leaks at process
termination.

### Two-layer task startup

Raw `clone` gives the child no return address and leaves every register except
`rax` (return value) and `rsp` (the supplied child stack) at the syscall
state, so on child entry `rdi` still holds the clone flags, not the task
argument. The child `rsp` equals the supplied stack pointer, which the parent
has deliberately misaligned from an ordinary call frame. The SysV amd64 ABI
requires `(rsp + 8) % 16 == 0` at function entry, equivalently `rsp % 16 == 0`
immediately before the `call` instruction that pushes the return address. The
runtime therefore has two layers with an explicit handoff contract.

Parent-side pre-push (in `__zom_task_spawn`, before the `clone` syscall). The
TCB sits at the high end of the mapping and the child stack grows downward
from its lower 16-byte-aligned boundary. Three 8-byte words are pushed in this
order, so the last pushed word is at the lowest address:

1. the user argument `arg` (zero for a zero-argument callable);
2. the entry thunk pointer;
3. the TCB pointer.

The `clone` child-stack argument is the resulting pointer, 24 bytes below the
aligned boundary, hence `rsp % 16 == 8` at child entry. The clone flags have
their low `CSIGNAL` byte explicitly zero (the `CLONE_THREAD` path ignores it,
but the zero is stated rather than assumed).

Assembly trampoline (the clone entry point), instruction by instruction:

1. `pop r12` - TCB pointer; `rsp % 16 == 0`.
2. `pop rax` - entry thunk pointer; `rsp % 16 == 8`.
3. `pop rdi` - user argument; `rsp % 16 == 0`, and `rdi` now holds the
   argument instead of the inherited clone flags.
4. `call rax` - pushes the return address, so the thunk is entered with
   `rsp % 16 == 8`, the SysV entry invariant. There is no pre-call
   subtraction: the alignment is established entirely by the three pops.
5. On return the result is in `rax`; the trampoline stores it to the TCB
   result slot through `r12` with a release store.
6. `mov eax, 60` (`SYS_exit`), `xor edi, edi`, `syscall` - only this task
   dies; `exit_group` (231) is never used on a task path because it would kill
   the whole process.
7. `ud2` as the unreachable safety tail if the syscall ever returns.

This is the musl/NPTL raw-clone idiom (stack pre-push, pop, indirect call);
the earlier "subtract eight then call" wording was an alignment inversion and
is replaced by this contract. The child never executes `_start`, whose
assumptions apply only to the initial thread.

Entry thunk. A C-ABI `i64(i64)` function adapting the ZOM calling convention:
a zero-argument callable ignores the incoming word; a one-argument callable
receives it. Because the slice is `i64`-only, the result is already the ABI
width and no extension or truncation is performed; a later width-widening
slice changes this thunk together with the LIR cast carrier. The thunk does
not touch the TCB - the trampoline owns result-slot publication, so the thunk
needs no TCB pointer and stays a plain function pointer call.

### Race-free join and reclamation protocol

The TCB contains the `child_tid` word, the result slot, and the mapping
bounds. `__zom_task_spawn` calls `clone` (56) with at least
`CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
CLONE_SYSVSEM | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID`, passing
`child_tid` as both the set and clear location. Before the syscall the parent
seeds `child_tid` with a non-zero sentinel (`kTaskTidSentinel = -1`) and never
writes the word again: the kernel overwrites the sentinel with the child tid
under SETTID and later clears it to zero under CLEARTID. Writing the word after
`clone` would race those kernel stores and was the root cause of an observed
stale-zero join. The task returns through the trampoline, which publishes its
result behind a release barrier; the kernel then clears `child_tid` and
performs one futex wake only after `mm_release`, when the task can no longer
touch user memory.

`__zom_task_join(tcb)`:

1. Read the TCB's `child_tid` word. While it remains non-zero (the sentinel
   before the child is scheduled, or its tid while running), issue
   `futex` (202) with the SHARED operation `FUTEX_WAIT` (op `0`), the val
   argument set to the word's last observed value, then re-read; the loop
   morphs on `EAGAIN` and `EINTR` exactly as the normative parking contract in
   ACCEPTED RFC 0063 requires. The wait must be shared, not private: the
   CLEARTID wake the kernel issues in `mm_release` is always a non-private
   futex operation, and private and shared waits occupy separate futex hashes,
   so a `FUTEX_WAIT_PRIVATE` waiter is never woken by the kernel clear. The
   observed-value comparison is the mechanism that prevents a lost wake.
   `EINTR` is unreachable in this slice because no signal handlers are
   installed, but the loop is written to the shared contract anyway.
2. On observing zero (kernel-cleared), apply an acquire barrier and load the
   result slot, pairing with the trampoline's release so a fast-exiting task
   cannot expose a stale zero slot.
3. `munmap` the single TCB-plus-stack mapping exactly once.

Because the futex word lives inside the mapping and unmap happens strictly
after the kernel's clear-and-wake, there is no window in which a still-running
task fetches from an unmapped stack. The `Linear` handle guarantees one joiner
and no handle copy, so within a live handle's lifetime there is no ABA; the
handle is a mapping address, not a recycled id, and after unmap the value is
unreachable through safe code. General userspace parking still uses private
futex operations (the shared `runtime/syscall` layer exposes both); only the
CLEARTID join wait is shared, because it pairs with a kernel-issued wake
rather than another userspace address. This is the same reason musl/NPTL join
waits on the clear-TID word through the kernel's wake rather than a private
mutex.

### Task termination and panic semantics

Every non-normal return from a task body is whole-process termination in this
slice. The current backend lowers an abort to `llvm.trap` (`ud2`, delivering
`SIGILL` to the thread group), and integer-body failure paths such as division
by zero likewise fault the whole process; there is no per-task catch. The
contract is stated explicitly so it cannot silently change later: the result
slot is valid only when the thunk returns normally, and any routing of a task
panic to `SYS_exit` is forbidden in this slice, because `join` would otherwise
return an unwritten garbage slot with no error signal. A future slice that
introduces task-isolated panics must design a distinct result-tagging contract
first. The main-thread spawn-failure path (raw `write(2)` message followed by
`exit_group` with `kTaskSpawnAbortExitStatus = 70`) is the only explicit
`exit_group` use.

Leader-exit boundary. The shared process entry (`runtime/entry-linux-x86_64.S`)
ends in `SYS_exit` (60), which under live `CLONE_THREAD` siblings terminates
only the calling thread, not the whole process. This is sound in the slice
solely because the checker join obligation makes a live task at leader exit
unrepresentable and `detached` is a non-goal, so no sibling can exist when the
leader exits. Any future slice that admits detached tasks must switch the
leader path to `exit_group`; this is recorded as a hard precondition of that
slice rather than handled now.

### Memory and failure behavior

- The task stack is the writable portion of the single mapping, with one low
  `PROT_NONE` guard page, so stack overflow raises `SIGSEGV`. Because tasks
  share signal disposition (`CLONE_SIGHAND`), a guard fault terminates the
  whole process; there is no per-task recovery, and the RFC does not claim any.
- `mmap`/`clone` failure never returns to generated code: `__zom_task_spawn`
  unwinds any partial mapping and takes the whole-process abort path
  described above. There is no libc errno location and no negative-return
  convention.
- The runtime does not set `CLONE_SETTLS`. This is safe only while generated
  code has no thread-local storage; introducing TLS is gated on a future SETTLS
  design and recorded as an explicit invariant.
- The freestanding TU is compiled with `-fno-builtin` so the compiler cannot
  emit implicit libcalls; any arithmetic helper the compiler might otherwise
  outline is therefore absent rather than silently unresolved at link time.

### IR contract

The recursive MIR builder lowers a task expression at its use site and
writes its destination on the normal continuation. Module lowering resolves
the task entry identity and emits the matching runtime `ExternCall` with its
fixed symbol and carriers. The native driver supplies the resulting object
to the existing freestanding runtime link path.

```mermaid
flowchart LR
  A[SpawnExpression AST] --> B[HirTaskSpawnExpression + checker spawn fact]
  B --> C[MIR TaskSpawn terminator]
  C --> D[LIR ExternCall __zom_task_spawn tag 0x0c]
  D --> E[LLVM lazy extern declaration + call]
  E --> F[runtime clone + CLEARTID]
  G[join AST + join fact] --> H[HirTaskJoinExpression]
  H --> I[MIR TaskJoin terminator]
  I --> J[LIR ExternCall __zom_task_join tag 0x0c]
  J --> E
```

The three-layer rule from ACCEPTED RFC 0062 applies at every layer: the
checker owns admission and the join obligation, builders consume facts as
capability gates, and verifiers perform only local fact cross-checks. No
verifier reconstructs the whitelist or runs a dominance analysis; a fact
mismatch is an `IrInvariantRejected` internal incident, while a user-rejected
shape is the checker's `ZOM4095`.

- **HIR**: `HirTaskSpawnExpression` carries the spawn-fact ordinal, the
  admitted callable reference, at most one `i64` argument, and the
  `Task<i64>` type; `HirTaskJoinExpression` carries the join-fact ordinal, the
  consumed task local, and the unwrapped `i64`. The HIR verifier checks only
  that each node's carried fact exists in the frozen checker facts and matches
  its payload; it never re-derives admission.
- **MIR**: task operations are terminators with destinations, following the
  existing call terminator family. `MirTerminatorKind` gains
  `TaskSpawn = 0x08` and `TaskJoin = 0x09` (the next free terminator tags after
  `CodePointerCall = 0x07`; the `MirRvalueKind` enum is independent and is not
  touched). `TaskSpawn` declares the `Linear` user local and sets up the
  argument; `TaskJoin` consumes it and yields the scalar result. Both get
  entries in `MirFunctionCanonicalCodec` and the rvalue/terminator encoders
  (whose if-chain needs explicit new-kind arms because an unknown kind
  otherwise falls through to the `Return` encoding). Every ownership component
  dispatching on `MirTerminatorKind` is updated in the same change - the full
  set is the nine fact walkers under `compiler/ownership/facts/`
  (borrow-source, flow, flow-subset, init, loans, paths, refs,
  region-membership, resources) plus the two overlay components
  (`drop-elaborated-mir`, `ownership-event-overlay`): each classifies
  `TaskJoin` as the single Linear consumption of the task local via an
  explicit arm or explicit exemption, never a defaulted fallthrough. The flow
  walker already fails closed (`FlowRejection::Proof`) on an unknown
  terminator, and the independent if-chain walkers (paths, init, resources)
  get explicit arms rather than relying on that.
- **LIR `ExternCall` terminator, tag `0x0c`**: the next free
  `TerminatorKind` tag after `ReturnFloat = 0x0b` (the `StatementKind` enum's
  own `0x0c` is unrelated). The identifier `ExternCall` already exists in a
  different layer as `checker::inference::UnsafeOperation::ExternCall`; the new
  `lir::TerminatorKind::ExternCall` is a distinct namespace and enum and stays
  the correct layer term, but implementers must not assume the name is
  unused repo-wide. Following `IndirectCall`, which carries its
  signature inline because no module-local callee exists, the terminator
  carries a `zc::String` runtime symbol, a destination ordinal, the argument
  ordinals, explicit parameter and return carriers, and the normal successor
  block. No module-level extern symbol table is added to `lir::Module`; the
  symbol is terminator-local. The runtime symbol has one fixed C signature, so
  every `ExternCall` naming it must carry that exact arity or `getOrInsertFunction`
  produces two incompatible `FunctionType`s for one name and `verifyModule`
  fails. `__zom_task_spawn` is always two arguments - the thunk pointer and the
  user argument - and a zero-argument callable still passes two, with the
  second a zero `i64` constant (the same zero word the parent pre-pushes);
  `__zom_task_join` is one argument, the TCB pointer. Both counts stay inside the LIR
  `kMaxCallArguments` limit. The thunk address reuses the
  existing `FunctionSymbolAddr` statement rather than a parallel mechanism.
- **LIR verification**: a new `LirVerificationFaultKind`
  `ExternSymbolNotInRuntimeDomain = 0x13` (next after
  `FunctionSymbolOrdinalOutOfRange = 0x12`) fires on an empty symbol or any
  symbol outside the `__zom_` runtime domain. This local check is the
  enforcement behind the security claim that no arbitrary C symbol or syscall
  surface is exposed: the executable inspector already permits ordinary
  non-`__zom_` extern imports, so without it an `ExternCall` could name any C
  function. Existing faults are reused for the rest: `DanglingBlockTarget`
  for the successor, `CarrierMismatch` for argument/return carriers, and
  `TerminatorArity` for argument count. The three terminator switches keep
  their no-`default` form, so the new enum value forces every arm at compile
  time.
- **LLVM translator**: an extern declaration path is added using
  `getOrInsertFunction` to lazily declare the runtime symbol, building the
  LLVM `FunctionType` from the terminator's explicit carriers (there is no
  module-local callee to infer it from); identical symbols deduplicate
  naturally. The translator's `isSupportedShape` entry-terminator whitelist
  gains the `ExternCall` arm, without which the function would be rejected
  before translation. All existing load/store volatility behavior is
  unchanged.
- **Translation validation**: `CallCalleeMismatch` assumes a module-local
  callee and does not apply; `TranslationFaultKind` gains
  `ExternCallContractMismatch = 0x0a` (next after `CallCalleeMismatch = 0x09`)
  for symbol/carrier/effect disagreements between presented MIR and LIR.
- **Entry thunk identity and linkage**: the thunk is a complete MIR function
  with a real synthetic definition identity minted at binder time through the
  same anonymous-definition inventory rail that publishes closure definitions
  (there is no later minting API), so the presented-MIR-to-LIR owner bijection
  in the translation validator holds. `lir::Function` currently has no linkage
  field and every function is emitted `ExternalLinkage`; this RFC adds a
  linkage field to `lir::Function` so the thunk emits private linkage, and the
  translator's hardcoded external emission reads that field. This is a new IR
  surface and appears in the repository impact below.
- **Codec and dump honesty**: LIR has no terminator codec and no textual
  dumper today; the "generated-artifact process" therefore covers the AST
  schema and the MIR canonical codec only. LIR coverage is carried by ztest
  builder/verifier tests and object-level integration tests, not by a dump
  lane that does not exist.
- **Width contract**: every carrier in this slice is `i64`, including the
  thunk pointer and TCB pointer locals, so no cast/ext/trunc statement is
  needed. The future width-widening slice must add an LIR cast statement with
  its factory, fault, LLVM `Trunc`/`SExt`/`ZExt` arms, and tests before
  `Task<i32>` can be admitted.

### Determinism and ordering

Task start order is unspecified, but observed results are deterministic for a
given program because tasks share no mutable memory and each result is moved
through an owned handle. The handle is the TCB address inside a private
mapping; it is never exposed to user code, never copied (`Linear`, non-`Copy`),
and consumed exactly once by `join`, which unmaps the mapping. A stale or
forged handle therefore cannot reach the runtime through safe code, and
address reuse after unmap is outside the safe threat model and documented as
an invariant. There is no global id allocator and no monotonic-id claim.

### Fail-close matrix

| Shape | Behavior |
|---|---|
| Non-capturing `i64` callable (0/1 arg) + join | admitted, native |
| Capturing closure / borrowed capture | ZOM4095 or capture diagnostic |
| `i32`/`u32`/`u64`/bool/float/usize/isize argument or result, raw pointer, reference, aggregate, tuple, array, enum used where the spawn contract requires `i64` | ZOM4009 (ordinary argument/result type conformance). The i64 carrier is enforced by the signature role contract and the ordinary type check; the value never reaches the task whitelist note, so ZOM4095 is not emitted for a mere width or type mismatch |
| Entry function that is capturing, contains an unsafe block, is cross-module, or any structural whitelist violation | ZOM4095 (note names the failed whitelist condition) |
| More than one argument or block-body spawn | ZOM4095 |
| Un-joined `Task<i64>` reaching scope end; anonymous `spawn f();` with no join | checker join-obligation rejection, ZOM4095 |
| `Task<i64>` used as a function parameter or return type, aggregate field, or moved across scopes outside the spawn-result/join-receiver pair | ZOM4095; only the `let task = spawn ...; task.join();` local pair is admitted in the slice |
| `spawn` naming an imported (cross-module) callee | ZOM4095; body properties are not published across the binder boundary |
| Spawn/join node whose carried fact is missing or mismatched | IrInvariantRejected internal incident (verifier local cross-check) |
| `suspend`, `detached`, `blocking`, `priority` | ZOM4095 (retained contextual modifier payload) |
| `async`/`await`/`actor`/`channel` source | existing parser rejection |
| Non-Linux or non-x86-64 target | existing cross-target gate (RFC 0043) |
| `mmap`/`clone` failure | abort inside `__zom_task_spawn`, whole-process `exit_group` |
| Task body panic or trap (`ud2`, divide-by-zero) | whole-process signal termination; result slot never read |
| Task stack guard-page fault | whole-process `SIGSEGV` termination |
| `ExternCall` symbol outside the `__zom_` domain | LIR `ExternSymbolNotInRuntimeDomain` fault (0x13) |

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Task runtime, freestanding syscall layer, spec chapter 15 | `runtime/task/**`, `runtime/syscall/**`, `docs/spec/chapters/15-concurrency.md` | `concurrency` |
| HIR/MIR/LIR/LLVM task nodes, `ExternCall` terminator (0x0c), faults 0x13/0x0a, `lir::Function` linkage field, LLVM extern path, entry thunk | `compiler/hir/**`, `compiler/mir/**`, `compiler/lir/**`, `compiler/backend/llvm/**` | `ir-backend` |
| Spawn whitelist admission, spawn/join facts, concrete `Task<i64>` negative Copy, binder-published thunk definition identity | `compiler/checker/**`, `compiler/type/**`, `compiler/binder/**`, `compiler/identity/**`, `core/**` | `binder-checker` |
| Link-plan runtime symbols/records and `__zom_` domain ordering | `compiler/ir/link/link-plan-codec.cc`, `compiler/ir/publication/executable-inspector.cc` | `ir-backend` |
| Freestanding build boundary, marker reuse, runtime CMake, ownership fact walkers | `runtime/CMakeLists.txt`, `compiler/ownership/**`, `libraries/zc/**` | `runtime-memory` |
| Seccomp policy extension with `clone` (56) and `futex` (202) argument constraints | `compiler/driver/package/linux-sandbox-policy.cc` | `concurrency` (separate follow-up; the slice tests run outside the sandbox lane) |
| Spec alignment and drift | `docs/spec/**`, `docs/design/**` | `spec-audit` |
| Freestanding integration tests, privileged non-sandbox lane, native-run, object emission, parity | `tests/**`, `scripts/**` | `verification` |

Parser and AST already retain the required nodes and are not expected to
change. No shared classifier outside the concurrency path changes.

## Security And Safety Impact

This is a memory-safety-sensitive change.

- **Race freedom by construction**: the integer-only whitelist rejects raw
  pointers (including mutable), references, and aggregates, so no alias to a
  mutable cell can cross a task boundary in the slice.
- **Reclamation safety**: kernel-managed TID clearing is the join authority,
  eliminating the use-after-unmap window a user completion latch would create.
- **Lifetime safety**: non-capturing callables hold no outer-frame reference;
  each task owns its stack and the joined result is moved, not borrowed.
- **Stack overflow**: a guard page turns overflow into an immediate
  whole-process fault rather than silent corruption.
- **Resource exhaustion**: spawn failure aborts inside `__zom_task_spawn`
  rather than fabricating a handle.
- **Capability boundary**: generated programs gain only spawn/join over the
  syscalls the freestanding entry already assumes; no arbitrary syscall surface
  is exposed. The LIR verifier's `ExternSymbolNotInRuntimeDomain` fault (0x13)
  enforces that every `ExternCall` names a `__zom_` symbol, closing the gap
  that ordinary extern imports are otherwise allowed by the executable
  inspector.
- **Seccomp posture**: the slice does not alter the sandbox policy. Task
  integration tests run in a privileged non-sandbox lane; until the reviewed
  policy extension lands, a sandboxed program issuing `clone`/`futex` is
  killed by `SECCOMP_RET_TRAP`, which is the intended fail-closed behavior
  rather than an escape.

## Drawbacks And Risks

- **One kernel thread per task** is heavy and can exhaust resources under large
  fan-out. The slice targets modest explicit fan-out and aborts on allocation
  failure rather than oversubscribing; M:N scheduling remains a later decision.
- **Freestanding `clone` is subtle.** Trampoline alignment, the
  clear-TID protocol, child `SYS_exit` versus `exit_group`, and the no-TLS
  invariant are each easy to get wrong. Blast radius is limited to a separate
  freestanding object that single-threaded programs never link.
- **Restrictive admission** rejects useful capturing and multi-argument
  programs. This is intentional: an unsound capture rule would be worse than a
  narrow feature, and widening depends on the unfinished RFC 0007 proofs.
- **No per-task fault recovery.** A guard-page fault kills the process; adding
  recovery would require signal-stack machinery deliberately excluded now.

## Alternatives Considered

- **Use pthreads/libc.** Rejected: the product is a freestanding static binary
  whose `zomc run` link line currently has empty CRT and runtime records;
  introducing pthread would rewrite the RFC 0043 link contract far more than a
  self-contained freestanding object. A libc backend can be added later as a
  target variant without changing the source language.
- **Join on a user futex completion word.** Rejected by the BLOCKER analysis:
  it cannot prove the child stopped using its stack before unmap and creates a
  use-after-unmap race. The kernel clear-TID protocol is the established fix.
- **Build a goroutine-style M:N scheduler first.** Rejected: it presumes
  preemptable stacks and a memory model that do not exist and would delay all
  executable concurrency behind the largest runtime component.
- **Activate async/await.** Rejected: it needs a future state machine, wake
  events, and pinning guarantees that do not exist; the keywords stay reserved.
- **Allow shared references behind programmer discipline.** Rejected on safety
  grounds; it would make data races representable in safe code before marker
  enforcement exists.

## Compatibility And Rollout

The change is additive behind an existing fail-closed diagnostic, so no current
program changes behavior: every `spawn` today fails with `ZOM4095`, and after
rollout only the newly admitted `i64` shapes compile while all others keep the
same diagnostic. Rollout steps:

1. Add `runtime/syscall/` and the freestanding `runtime/task/` object with the
   single TCB-plus-stack mapping, the pre-push/trampoline contract, clear-TID
   spawn/join, and the in-call abort path; register the two `__zom_` symbols
   and runtime records in the link plan.
2. Add the concrete `impl !Copy for Task<i64>;`, the checker whitelist and
   spawn/join facts with their codecs, and the dominating-join obligation;
   keep unsupported shapes on `ZOM4095`.
3. Add the binder-published thunk identity, HIR nodes, MIR terminators 0x08/
   0x09, the LIR `ExternCall` terminator (0x0c), the `lir::Function` linkage
   field and faults 0x13/0x0a, then the LLVM lazy extern path.
4. Add the privileged non-sandbox integration lane, conformance
   positives/negatives, native-run/object-emission packages, and parity
   snapshots.
5. Update spec chapter 15 to the admitted executable subset while retaining the
   reserved-modifier and suspend text.
6. Follow-up, separately reviewed: the seccomp policy extension for
   `clone`/`futex` with argument constraints, the LIR cast carrier enabling
   non-`i64` widths, and the RFC 0062 generic marker grammar replacing the
   concrete negative impl.

Rollback is localized: removing the runtime object and the lowering branch
restores the universal `ZOM4095` drain with no data-format migration. Canonical
unversioned names mean there is no codec epoch to unwind.

## Documentation And Teaching Plan

- Rewrite `docs/spec/chapters/15-concurrency.md` to describe the admitted
  `spawn`/`Task<i64>`/`join` subset, the `i64` whitelist and `Linear`
  join-once rule, and the still-reserved or rejected forms.
- Add a `docs/design/` concurrency note documenting the TCB layout, guard
  stack, trampoline pre-push and alignment arithmetic, and the clear-TID
  futex protocol.
- Add executable examples and core-library doc comments on
  `Task<i64>::join`.
- Expand the `ZOM4095` diagnostic matrix so each rejection reason is
  discoverable through the note text under the single headline.
- Teach the rule of thumb: independent `i64` computations spawn and join
  exactly once; sharing, cancellation, other widths, and multi-argument tasks
  are not yet supported and say so.

## Operational Readiness

- The freestanding TU is built with sanitizers disabled and is covered by
  path-driven CTest integration rather than the hosted ztest harness, which
  cannot link a freestanding object.
- Task tests run in a privileged non-sandbox CTest lane gated by
  `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS`, mirroring the existing
  `package-linux-native-sandbox-integration-test` registration; the lane is
  skipped cleanly when the option is off and never runs under the seccomp
  policy in this slice.
- Native-run joins must be deterministic and introduce no timing-dependent
  flakiness into the gate; the clear-TID wait is a pure completion latch.
  ThreadSanitizer is not applicable to the freestanding TU (it intercepts
  pthread primitives that the runtime deliberately does not use);
  synchronization correctness is covered by the protocol design and the
  integration tests, and this is stated in the test CMake comments.
- No new external service, network, or observability dependency is introduced.
- The concurrency owner maintains the syscall numbers, the no-TLS invariant,
  and the freestanding ABI; a future libc or scheduler variant is a separate
  operational decision.

## Acceptance Criteria

- A native package where an admitted zero- and one-argument `i64` `spawn` is
  joined returns the computed integer through the existing `zomc run`
  native-run driver with an asserted exit code on Linux x86-64, with no
  pthread/libc startup link.
- An alignment-asserting task body (an inline-asm probe of `rsp` congruence,
  or a frame that forces aligned `movaps` use) passes, proving the trampoline
  contract rather than relying on the current backend happening not to emit
  aligned moves.
- The link gate fails by name (`__zom_task_join`/`__zom_task_spawn`) when the
  runtime object is absent, and rejects an out-of-order symbol list.
- `Task<i64>` is provably non-`Copy` and `Linear`; every fail-close matrix row
  has a conformance or compile-fail fixture, including non-`i64` width,
  raw-pointer and multi-argument rejection, the un-joined-handle error, and
  the anonymous `spawn f();` no-join error.
- A privileged-lane integration test demonstrates a clean spawn/join, the
  in-call abort on induced spawn failure, and a whole-process guard-page
  death assertion. A fact-mismatch ztest demonstrates the
  `IrInvariantRejected` internal-incident rail.
- Parity snapshots show only the expected changes for the retained
  concurrency corpus and pure additions for new sources, with the exact
  commands recorded in the test plan.
- Spec chapter 15 and the design note match the implementation with no drift,
  and `python3 scripts/check-rfc.py` plus all required owners record approval
  before `ACCEPTED`.

## Implementation Plan

1. Freestanding `runtime/syscall/` stubs (including 5/6-argument forms) and
   `runtime/task/`: TCB, single guarded mapping, pre-push and asm trampoline,
   clear-TID spawn/join, in-call abort; CMake freestanding object and
   link-plan symbol/record registration.
2. Core `Task<i64>` with the concrete negative Copy impl and `Linear`
   join-once, checker whitelist and spawn/join facts with codecs, the
   join-obligation check, and note-refined `ZOM4095`.
3. Binder-published thunk identity, HIR nodes with local fact cross-checks,
   MIR terminators 0x08/0x09 with codec and ownership-walker arms, LIR
   `ExternCall` (0x0c) with the `lir::Function` linkage field and faults
   0x13/0x0a, LLVM lazy extern path and the private-linkage thunk.
4. Privileged non-sandbox integration tests, conformance triplets, the
   compile-fail matrix, native-run/object-emission packages, and the parity
   record plus an independent read-only check.
5. Spec chapter 15 rewrite, design note, examples, RFC review, and transition
   to `IMPLEMENTING` with a tracking document.
6. Recorded follow-ups: seccomp policy extension; LIR cast carrier and
   width widening; two distinct successor tracks. (a) RFC 0066 owns the
   declaration-level intrinsic channel and the corelib `Task<T>` landing: it
   deletes any compiler-synthesized `Task<i64>` nominal identity and
   name-recognized `join` entry, sinking both into a real corelib
   `Task<T>` with a declared
   `public fn join(#[zom::param::move] this) -> T`, with no compatibility
   shim. The D273 compiler-owned option that originally carried this text was
   withdrawn on 2026-11-16; see the review tracker decision D274. (b) RFC
   0062 owns only the replacement of the concrete
   `impl !Copy for Task<i64>;` with generic/conditional marker grammar.
   The spawn/join fact wire format (fact groups 0x17/0x18) is defined in
   Slice 2 to match this end state so the successor producer needs no codec
   compatibility layer.

## Test Plan

- Build: `cmake --preset sanitizer` clean with no warnings; the freestanding
  object compiles with `-ffreestanding -fno-stack-protector -fno-builtin
  -fno-sanitize=all` (no `-nostdlib` on an OBJECT target); a spawn binary
  links it and the absent-object case fails the link gate by symbol name.
- Unit tests (ztest, no HIR lit lane exists): builder/verifier symmetry for
  the spawn/join facts, local fact cross-check including the
  fact-mismatch `IrInvariantRejected` case, `ExternSymbolNotInRuntimeDomain`
  for empty and non-`__zom_` symbols, and carrier/arity faults; run through
  `ctest --preset default -L unittest`.
- Privileged freestanding integration: one CTest under
  `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS` with labels
  `integration;package;linux;privileged;release` and `TIMEOUT 180`, covering
  clean spawn/join completion, the spawn-failure abort, and the guard-page
  death. The supervisor asserts `WIFSIGNALED` with `SIGSEGV` (signal 11; the
  native-run driver surfaces the negative signal code) for the guard page, and
  the alignment-asserting task body runs here. The spawn-failure case is
  induced deterministically by the supervisor calling `setrlimit(RLIMIT_AS,
  ...)` to a bound below one more task mapping (the same rlimit mechanism the
  production sandbox uses at `linux-native-sandbox-platform.cc`), with a
  spawn-until-rejection loop as the fallback trigger; the supervisor asserts
  `WIFEXITED` with `WEXITSTATUS == 70`
  (`kTaskSpawnAbortExitStatus`) and that stderr carries the fixed abort
  message, proving `__zom_task_spawn` never returns an error to generated code.
- Lit diagnostics lane: every user-facing rejection row of the fail-close
  matrix gets a FileCheck test under `tests/conformance/expectations/diagnostics`
  asserting the concrete `Error [ZOM4095]:` headline and a `CHECK-NOT` line
  that no internal incident/ICE text appears; all rows use the single code
  with the failed condition in the note, so no new diagnostic is allocated.
- Conformance: positive spawn/join fixtures and negatives for capture,
  non-`i64` width, raw pointer, aggregate, multi-argument, block body,
  modifiers, anonymous no-join, and reserved keywords, with
  ast/diagnostics/grammar triplets where the surface has a lane.
- Native/object: integration packages through `object-emission-cli` and
  `native-run-cli` with deterministic exit codes; a cross-target reject case.
  Fixture target names stay under the 64-byte `TargetName` limit enforced by
  the package driver, using short slugs such as `taskspawn` rather than
  descriptive names.
- Parity: the retained concurrency keys already in
  `tests/coverage/corpus-process-parity.json` (the 22 `15-concurrency/*`
  entries plus the two `04-expressions/spawn_*` and five
  `05-statements/spawn_*` keys) are re-recorded with their post-slice
  behavior: keys meeting the `i64`/zero-or-one-arg/non-capturing admission
  move off the `ZOM4095` drain, while modifier, block-body, priority, and
  reserved-form keys retain their rejection, and any newly admitted sources
  are pure additions. Regenerate with
  `python3 scripts/check-ir-parity.py --record --zomc <binary> --jobs 16
  --snapshot tests/coverage/corpus-process-parity.json --ir` and gate with the
  matching `--check --jobs 16 --ir`; every key whose recorded output changes
  is enumerated in the change description rather than claiming byte-identical
  output.
- Generated files: AST schema and MIR codec regeneration for the new nodes
  (LIR has no terminator codec or dumper) plus the relevant
  `check-*-architecture.py` gates.
- Format and hygiene: `check-format.py`, `run-repo-lint.sh`, English-only, and
  an independent read-only parity `--check`.

## Open Questions

- Whether the one-argument spawn ships in the first implementation increment or the first cut is zero-argument only: Non-blocking and assigned to follow-up; both stay inside the whitelist and the wider form drains ZOM4095 until landed.
- How the Linear precise-once obligation is encoded over the generic Task type before RFC 0062's marker grammar lands: Non-blocking and assigned to follow-up; the concrete Task<i64> impl and the checker join-obligation fact cover the slice, and the verifier stays local-only.
- Whether the seccomp policy extension lands before or after the first native slice: Non-blocking and assigned to follow-up; the privileged non-sandbox lane is the interim gate and the default SECCOMP_RET_TRAP behavior remains fail-closed.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-14 | DRAFT | Initial draft; revised after independent review to add the clear-TID reclamation protocol, `__zom_` symbol domain, freestanding runtime boundary, extern-call/thunk contract, type-shape whitelist, and `Linear` join-once semantics. |
| 2026-11-15 | REVIEW | Review tracker created; routed to the six required owners as the runtime base of the accepted 0062-0065 pillar. |
| 2026-11-15 | REVIEW | Round-1 findings folded in: corrected trampoline alignment to the musl pre-push/pop/direct-call contract with an explicit instruction sequence; pinned pointer handles with one TCB-plus-stack mapping; moved join enforcement to a checker fact with local-only verifiers; shrank the slice to i64-only pending an LIR cast carrier; specified the full ExternCall IR contract (tags 0x0c, MIR 0x08/0x09, faults 0x13/0x0a, linkage field, binder thunk identity); folded spawn-failure abort into `__zom_task_spawn`; pinned the privileged non-sandbox test lane and concrete parity commands. |
| 2026-11-15 | ACCEPTED | All six required owners approved after focused re-reviews. The round-2 ExternCall arity defect (zero-arg spawn must still pass the fixed two-argument ABI with a zero constant) was fixed and approved in round 3; every other BLOCKER/MAJOR/NIT was resolved against verified source. The concurrency pillar RFCs 0060-0065 are now all ACCEPTED. |
| 2026-11-15 | IMPLEMENTING | Implementation started on branch rfc0060-task-runtime. Slice 1 is the freestanding runtime (runtime/syscall stubs, runtime/task TCB/mapping/trampoline and the two `__zom_` symbols) with a privileged integration test, before any compiler IR changes. |
| 2026-11-23 | IMPLEMENTING | Slices 1-4 complete and mapped to landed commits and tests in the implementation tracker: freestanding runtime, checker facts and join-once, task IR lowering across HIR/MIR/LIR/LLVM (RFC 0066 G4), and native `zomc run` end to end. The admitted spawn/join runs natively, malformed shapes fail closed as `ZOM4095`, and spec, design note, and parity match the code. The fail-close matrix has a dedicated conformance fixture for every row. |
| 2026-11-23 | IMPLEMENTING | Status re-converged against landed evidence. The combined spawn-join body admits a literal spawn argument, a parameter spawn argument, and a receiverless method body, each with a native exit-code fixture; slice 5 is rowed as Complete (seccomp clone/futex, method body) or Unreachable with a named prerequisite (LIR cast carrier, RFC 0062 generic marker, detached leader exit). The implementation tracker carries a Remaining Items table with the owner and prerequisite of every open item. No item is closed without a landable slice behind it. |
