---
rfc: 65
title: Interrupt Handlers And Signal Calling Convention
type: language
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
approvers: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-11-14
updated: 2026-11-14
area: language
requires: [46, 60, 61, 63, 64]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0065-interrupt-handlers-signal-convention-review.md#discussion-record
decision: docs/rfc/tracking/0065-interrupt-handlers-signal-convention-review.md#decision-record
implementation: TBD
tracking-issue: docs/rfc/tracking/0065-interrupt-handlers-signal-convention-review.md#review-tracker
---

# RFC 0065: Interrupt Handlers And Signal Calling Convention

## Summary

This RFC completes the concurrency pillar by defining interrupt context: an
`interrupt fn` declaration with a fixed signature, strict checker-enforced
handler restrictions, and a freestanding signal runtime built on the Linux
`rt_sigprocmask` and `rt_sigtimedwait` syscalls. The central correctness decision
is a signal-pump threading model: because process-directed signals can be
delivered concurrently to different threads, a naive single-producer event ring is
unsound, so every worker blocks registrable signals at startup and one designated
pump thread synchronously accepts and serializes them, making that thread the sole
ring producer. Handlers cannot allocate, block, await, take locks, or
perform indirect calls; they communicate through RFC 0063 atomics and an
event ring drained by an ordinary task, waking it through an async-signal-safe
futex generation word. The ZOM handler itself uses the standard calling convention
and is invoked directly by the pump, so no Linux signal trampoline and no IR
calling-convention attribute is needed; an assembly trampoline exists only in the
deferred, driver-rejected bare-metal vector convention. Hardware bare-metal
interrupt vectors are specified at the convention level but stay unimplemented and
driver-rejected. The first executable slice covers process signals on Linux
x86-64, fully freestanding and verified natively.

## Motivation

The rest of the pillar assumes a task context with a stack and the ability to
block. An interrupt handler runs in none of those: the kernel preempts arbitrary
code on an arbitrary thread, only async-signal-safe operations are permitted,
and a re-entrant or blocking handler can deadlock the process. Today ZOM has no
interrupt syntax, keyword, spec text, or runtime surface; the domain is
greenfield. RFC 0061 classifies `interrupt fn` as a language declaration with
its own calling convention. This RFC defines a contract in which signal delivery
is serialized before it reaches ZOM code, so the handler can be checked as an
ordinary restrictive function rather than relying on informal async-signal-safety
discipline.

## Goals

- Define the `interrupt fn` declaration and keyword with a checker-enforced fixed
  signature over a core `Signal` enumeration.
- Establish the signal-pump model that gives the event ring a true single producer.
- Enforce handler restrictions in the checker: no allocation, blocking, await,
  locks, panicking across the boundary, indirect calls, or recursion; an acyclic
  interrupt call graph.
- Define registration and worker/pump masking over raw syscalls in the `__zom_`
  domain, using synchronous `rt_sigtimedwait` acceptance with no Linux alternate
  stack or asynchronous trampoline.
- Define the lock-free event ring, the `InterruptContext` capability that gates
  posting, and futex-generation wake semantics.
- Keep the ZOM handler on the standard ABI invoked directly by the pump, with no
  Linux trampoline, and keep the bare-metal vector convention explicitly
  unimplemented.

## Non-Goals

- No bare-metal target, interrupt-controller driver, or hardware IRQ vector
  registration; those follow a bare-metal backend.
- No `SA_SIGINFO` extended information, `signalfd`, or pidfd in the first slice.
- No forced preemption from a handler; handlers notify, they never schedule.
- No translation of CPU faults (segfault, illegal instruction); those stay
  process-fatal under RFC 0046 and are absent from the `Signal` enum.
- No `volatile`/MMIO support in the first slice; no language syntax exists for it
  today and bare-metal memory-mapped registers are deferred.
- No cross-platform signal mapping beyond the Linux x86-64 subset.

## Prior Art

### Linux signal acceptance and the async-signal-safety list

`rt_sigprocmask` masking plus synchronous acceptance through `rt_sigtimedwait`
define the kernel contract the pump uses; `rt_sigaction`, `SA_RESTORER`, and
`sigaltstack` are the asynchronous-delivery mechanism and are deliberately not
used in this slice because the pump removes the need for a signal frame on a
worker stack. The POSIX async-signal-safety list permits `futex` and raw
`write`/`_exit` but not malloc or pthread locks. ZOM enforces the list at compile
time and removes the cross-thread concurrency hazard by funneling delivery through
one pump thread.

### Go runtime signal delivery

Go blocks signals on most threads and handles them on a dedicated signal thread
that serializes delivery, which is exactly the structure needed to keep a
single-producer lock-free ring sound under process-directed signals. ZOM adopts
the pump-thread pattern.

### Zig interrupt calling convention and Rust embedded handlers

Zig treats an interrupt entry as a first-class calling convention with an
interrupt-return instruction; Rust embedded crates keep handlers minimal and push
real work to a normal thread. ZOM combines both: one declaration spelling whose
back-end trampoline differs by target, a checked minimal handler, and a draining
task for all substantive work.

### Common defects avoided

1. **Concurrent producers corrupting the ring.** Process-directed signals can land
   on two threads at once; the pump model makes posting single-threaded by
   construction.
2. **Non-async-signal-safe handler calls.** The checker denial set rejects
   allocation, blocking, locks, and indirect calls rather than trusting audit.
3. **Handler entry on an unexpected stack.** The pump accepts the signal
   synchronously and runs the handler on its own normal stack, so no worker needs
   a signal alternate stack and there is no shared signal-stack region in this
   slice; an alternate stack returns only with the deferred bare-metal work.
4. **Lost wakeups and overflow blocking.** A monotonic generation word plus
   check-before-wait closes the race, and a full ring counts an overflow instead
   of blocking in handler context.

## Guide-Level Explanation

A handler is a module-scope free function with a fixed signature. It touches only
atomics and posts an event through the context token the pump supplies:

```zom
interrupt fn onTerm(ctx: InterruptContext, sig: Signal) -> Unit {
  shutdownRequested.store(true, MemoryOrdering::Release);
  ctx.post(Shutdown);
}
```

A normal task drains events; the pump thread is the only producer:

```zom
fn main() -> Unit {
  Interrupt::register(Signal::Term, onTerm);
  loop {
    let event = events.drain();      // parks on the futex generation word when empty
    if (event == Event::Shutdown) break;
  }
}
```

Forbidden operations inside an interrupt function are compile errors:

```zom
interrupt fn bad(ctx: InterruptContext, sig: Signal) -> Unit {
  let boxed = Box::new(1);   // ZOM4163: allocation in interrupt context
  rx.recv();                 // ZOM4164: blocking call in interrupt context
  await something();         // ZOM4165: await in interrupt context
}
```

## Reference-Level Design

### Declaration and keyword

`interrupt` is a new hard keyword; the corpus contains no identifier collision.
The grammar reuses the canonical function declaration shape: a mandatory
`FunctionSignature` (which embeds the parameter clause and optional return
type/raises) and an optional type-parameter clause, so the parser stays generic and
the checker enforces the fixed interrupt shape. The function name uses canonical
`BindingIdentifier`:

```
InterruptFunctionDeclaration ::= 'interrupt' 'fn' BindingIdentifier
                                 TypeParameters? FunctionSignature BlockStatement
```

The parser accepts the ordinary function shape including a generic-looking
declaration, which the checker then rejects with `ZOM4162`, keeping the
grammar/type boundary consistent. The checker enforces the fixed interrupt
signature (exactly two parameters, the first of type `InterruptContext` and the
second of type `Signal`, return `Unit`), so a missing `-> Unit` annotation on a
Unit function is still accepted and every other count/type/return is
`ZOM4161`. The function must be a non-capturing module-scope free function:
methods, generic functions, and closures are rejected (`ZOM4162`), and a direct
call to an interrupt function from ordinary code is rejected because its
invocation is owned by the pump, not the standard call graph (`ZOM4168`). The
soft-keyword convention is retained for any future modifier such as
`interrupt safe fn`, so no additional hard token is introduced.

### Signal enumeration

```zom
export enum Signal { Hangup, Interrupt, Quit, User1, User2, Pipe, Term, }
```

The variants map to SIGHUP 1, SIGINT 2, SIGQUIT 3, SIGUSR1 10, SIGUSR2 12,
SIGPIPE 13, and SIGTERM 15. Only enumerated signals can be registered; fault
signals have no spelling and remain fatal. Enum access uses the language's `::`
operator and comma-separated bodies.

### The signal-pump threading model

The single-producer soundness problem is structural. `kill(2)` and other
process-directed signals are delivered by the kernel to any thread that does not
block the signal, and `sa_mask` blocks only the same signal on the handler thread,
so two instances of one signal can run on two workers concurrently; two producers
would then race on the ring. The design removes the race before any ZOM handler
runs:

1. At runtime startup, every thread, including the pump, calls `rt_sigprocmask`
   to block the full set of registrable signals. Blocking is universal because no
   `rt_sigaction` handler is installed, so an unblocked signal would take its
   default terminate disposition and kill the process if it arrived outside a wait.
2. One dedicated signal-pump thread (the runtime leader may serve this role)
   loops on `rt_sigtimedwait`, which synchronously dequeues a signal that stays
   blocked and pending. The kernel returns the accepted `siginfo` directly to the
   pump, so delivery is serialized onto that one thread and no asynchronous
   `sa_handler` frame is ever pushed. The mask stays in place while the pump runs
   the handler, so a signal arriving during handler execution merely becomes
   pending for the next wait instead of terminating the process. This is the
   documented sigwait contract and matches the in-repo precedent
   (`zc/async/async-unix.cc`: "dequeue the signal while it is still blocked").
3. The pump resolves the registered handler from the accepted signal number,
   constructs the `InterruptContext` capability, and invokes the standard-ABI ZOM
   handler as an ordinary call on the pump's normal stack. Only the pump ever
   calls `post`, giving the event ring a genuine single producer.
4. Because delivery is synchronous through `rt_sigtimedwait`, the pump does not
   use `rt_sigaction`, a restorer/`rt_sigreturn` trampoline, or a `sigaltstack`
   in the Linux slice; these are Linux asynchronous-delivery mechanisms and are
   simply absent here. The separate bare-metal convention uses its own
   `iretq` vector trampoline, not these Linux syscalls. `EINTR` follows the RFC
   0063 morphing convention (re-run the wait with the same bounded deadline), and
   the `rt_sigtimedwait` timeout doubles as the pump shutdown poll, so no separate
   wait primitive is needed. If the runtime leader itself is the pump, the
   "leader joins the pump" shutdown step is a no-op self-join.

This replaces any reliance on per-thread handler concurrency and is the model the
rest of the section assumes.

### Signal coalescing and directed-signal scope

The registrable enum contains only non-real-time signals, which do not queue: a
second instance of a signal already pending coalesces into one pending bit before
user space is ever informed, so the pump cannot by itself count how many sends
occurred; it only observes the one accepted event. The contract states this
explicitly so the exact-delivery acceptance criterion is honest. Under externally
serialized delivery (the pump handles one event before re-arming), each accepted
signal yields one event. The coalescing difference is an externally observable
test metric: the test harness knows the number of sends it issued and compares it
against the pump's accepted-event count, rather than the runtime claiming an
internal coalesce counter it cannot populate. Real-time queuing signals
(`SIGRTMIN` and above) are a backward-compatible future addition if
one-event-per-send semantics are later required.

Thread-directed signals sent with `tgkill`/`tkill` at a specific worker are not
part of the first-slice contract: the target worker blocks the registrable set, so
the signal stays pending on that thread and the process-wide pump cannot consume
another thread's private pending signal. The first slice registers and tests only
process-directed delivery against the pump; a thread-directed registration is
rejected with `ZOM4173 ThreadDirectedSignalUnsupported` rather than silently losing
the event.

### Calling convention

The ZOM interrupt function is an ordinary standard-ABI function invoked directly
by the pump. Because the pump accepts the signal synchronously and calls the
handler as a normal function, there is no Linux signal trampoline in this slice:

- HIR/MIR/LIR need no calling-convention field or LLVM `CallingConv` mapping; the
  LIR function shape is unchanged, keeping the blast radius in the frontend plus
  the pump runtime object.
- A future bare-metal target supplies an assembly trampoline that saves volatile
  registers and returns with `iretq` behind the same declaration spelling; that
  trampoline is specified as the target convention but is unimplemented and
  driver-rejected until a bare-metal backend exists. The language and checker
  contract do not change.

### Handler restrictions and the interrupt-safety facts

The checker builds an interrupt-context denial set and walks the transitive callee
graph. Direct calls are resolvable because `TypedCallFact` carries the selected
callee id, imported signatures are reachable through the module interface, and the
walk reuses the marker proof's active-set cycle handling. The rules are:

- Rejected effects: heap allocation and deallocation, channel and lock blocking,
  `select`, `await`/`suspend`, panicking and forced error operators that would
  unwind across the kernel frame. Allocation and blocking do not yet have effect
  facts, so this RFC adds a core-function effect attribute carried in signature
  facts and consumed by the transitive walk; the new fact family gets a canonical
  codec and verifier and is published through the existing `VerifiedModuleInterface`
  fact channel without adding a new transport.
- **No indirect calls.** Dynamic method calls, witness calls, and closures have no
  static callee edge, so they cannot be proven interrupt-safe; all are rejected in
  interrupt context (`ZOM4166`).
- **Acyclic call graph.** General recursion depth is undecidable, so the rule is
  that the interrupt call graph must contain no cycle; the walker rejects any
  re-entry into an active interrupt-safe set and applies the existing walker depth
  cap. Recursion is `ZOM4167`.
- A failure path uses a raw diagnostic write followed by process abort, never
  unwinding. The interrupt-safety property is a function-level fact; handlers are
  registered as core intrinsics accepting only non-capturing free functions rather
  than claiming an engine-derived `Send + Sync`, since function types have no
  structural marker subject today.

### Registration and masking

Core APIs lower to freestanding `__zom_` entries used by the synchronous pump
model:

| Core API | Runtime entry | Syscall |
|---|---|---|
| `Interrupt::register(sig, fn)` | `__zom_signal_register` | records the handler and adds `sig` to the pump's accepted set |
| `Interrupt::mask(sig)` / `unmask` | `__zom_signal_mask` | `rt_sigprocmask` (14) on the calling thread |
| Pump wait | `__zom_signal_pump_wait` | `rt_sigtimedwait` (128) |

No `rt_sigaction` or `sigaltstack` entry is needed for Linux software signals
because the pump accepts synchronously and handlers run on the pump's normal
stack; those syscalls return only with the deferred bare-metal vector work.
Worker startup still calls `rt_sigprocmask` to block the registrable set. The
runtime objects are separate freestanding translation units built with
`-ffreestanding -nostdlib -fno-sanitize=all`, with their own raw write and
`exit_group` panic path, reusing the sandbox fixture raw-syscall pattern and the
`entry-linux-x86_64.S` assembly-object CMake shape with explicit source listing.

Signal masking is thread state, which would conflict with RFC 0064 task migration.
An async task that migrates cannot carry a mask to another worker, so
`mask`/`unmask` are rejected inside migrating async tasks (`ZOM4172`); signal
masking remains a pump/runtime and synchronous-thread facility, and the
scheduler owns worker masks.

### Event ring, capability gating, and wake protocol

`InterruptContext` is a sealed core type whose constructor is not exposed in any
user-visible module: it is an intrinsic the runtime pump can construct but user
and ordinary library code cannot name or instantiate. It is a trivial zero-sized
capability token carrying no pointer, so a reference passed to `post` cannot dangle
after the handler returns; the checker additionally forbids storing the token
beyond the handler call's lifetime. The `post` method takes it by reference, so
capability gating is a type-level fact (an un-constructible token) rather than a
naming convention, and no unsafe escape is provided in the first slice.

```zom
export struct InterruptEventQueue<T> {
  ring: RuntimeRing<T>,          // runtime-capacity, power-of-two; not a compile-time FixedArray
  head: AtomicU32,               // pump writes, drainer reads
  tail: AtomicU32,               // drainer writes, pump reads
  wakeGeneration: AtomicU32,
}
```

- The ring stores runtime-capacity storage allocated through the RFC 0063
  allocator; the compile-time `FixedArray` template cannot express a construction-
  time capacity, so a dedicated runtime ring type is used.
- `post` takes an `InterruptContext` parameter. The context token is constructible
  only by the pump, so the type system, not a naming convention, prevents a task
  from posting; a task-context `post` is `ZOM4171`. `drain` is callable only outside
  interrupt context.
- The pump writes the slot with a release store, advances `head`, then calls
  `__zom_futex_wake`; the drainer reads with an acquire load and waits on the
  monotonic `wakeGeneration` word only after observing an empty ring, following the
  RFC 0063 parking contract. The generation word is monotonic, not a resettable
  flag, with defined 32-bit wrap, so a concurrent post cannot be lost.
- The first slice constrains the element type `T` to trivially-destructible scalars
  and enums, enforced by the checker, so an overflow never runs drop glue that could
  allocate or lock in handler context. On a full ring the pump increments an
  atomic overflow counter and continues; it never blocks. `Cell<T>` occupancy is a
  simple present/absent flag valid only for trivial `T`.
- A drainer can forward events into an RFC 0063 channel when fan-out to multiple
  tasks is needed, keeping the handler surface minimal.

### Scheduler interaction and pump lifecycle

A signal can interrupt any worker, but workers block the registrable set, so the
only thread that enters a handler is the pump. The handler never touches scheduler
queues or task state; its only scheduler-visible effect is the async-signal-safe
futex wake. No new scheduler state, thread priority, or preemption concept is
introduced. The pump is started by `__zom_runtime_start` only when at least one
handler is registered; its `rt_sigtimedwait` uses a short bounded timeout so the
loop can poll a shutdown flag set during runtime shutdown, drain any final events,
and exit before the leader joins it. A program that registers no handler starts no
pump and keeps the plain entry path.

### Fail-close matrix

| Shape | Behavior before its slice | Code |
|---|---|---|
| `interrupt fn` source | parse error until the declaration slice | existing keyword diagnostic |
| Wrong parameter count/type/return | rejected | ZOM4161 |
| Method/generic/closure interrupt function | rejected | ZOM4162 |
| Allocation in handler | rejected | ZOM4163 |
| Blocking call/lock in handler | rejected | ZOM4164 |
| Await/suspend in handler | rejected | ZOM4165 |
| Indirect call in interrupt context | rejected | ZOM4166 |
| Task-context `post` (capability misuse) | rejected | ZOM4171 |
| Recursive/cyclic interrupt call graph | rejected | ZOM4167 |
| Masking inside a migrating async task | rejected | ZOM4172 |
| Direct call of an interrupt function | rejected | ZOM4168 |
| Registration of an excluded/fault signal | no enum case | n/a |
| Thread-directed (`tgkill`) registration in slice one | rejected | ZOM4173 |
| Bare-metal vector registration | target capability rejection | existing cross-target driver path |
| Ring overflow | atomic counter increment, never blocks | n/a |
| Signal coalescing under burst | externally measured by the test harness, not an error | n/a |

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| `interrupt` keyword, grammar, parser, AST, recovery keyword set | `compiler/lexer/**`, `compiler/parser/**`, `compiler/ast/**`, g4 files | `lexer-parser` |
| Fixed signature, effect facts, interrupt-safety walk, codec/verifier | `compiler/checker/**`, `compiler/binder/**`, `compiler/diagnostics/**` | `binder-checker` |
| Pump, sigtimedwait/mask runtime, event ring | `runtime/**`, `compiler/ir/link/**`, `utils/zomc/**` | `concurrency` |
| Standard-ABI handler verification, symbol records (no LIR CC change) | `compiler/hir/**`, `compiler/lir/**`, `compiler/backend/**`, `runtime/**` | `ir-backend` |
| Freestanding TU, trivial-drop constraint, allocator use | `core/src/core/**`, `runtime/**` | `runtime-memory` |
| Spec chapter 02 keyword row, chapter 15 interrupt section, and chapter 17 EBNF production | `docs/spec/**` | `spec-audit` |
| Signal delivery, fault, overflow, target-reject tests | `tests/**`, `scripts/**` | `verification` |

## Security And Safety Impact

The pump model and compile-time denial set remove the cross-thread ring corruption
and async-signal-safety bug classes. Synchronous acceptance means handlers run on
the pump's normal stack with no per-worker signal stack to corrupt or share, and
the generation word prevents lost wakeups. The trusted base is small: the pump
loop, the masking entry, and the event-ring runtime, all freestanding and covered
by native delivery tests. Fault signals stay fatal and unregisterable, so the
feature cannot swallow crashes or weaken RFC 0046 abort semantics. The runtime TUs
are built without sanitizers, so their correctness evidence is native tests and
audit, stated explicitly rather than claimed as sanitizer coverage.

## Drawbacks And Risks

- **Bare-metal trampoline deferred.** The future `iretq` vector trampoline is
  specified but unimplemented and unverifiable on the current target; keeping it
  out of this slice avoids carrying assembly with no test. The Linux slice needs
  no trampoline because `rt_sigtimedwait` is synchronous.
- **A dedicated pump thread.** It adds one thread and a serialization point, but
  handlers are deliberately minimal, so pump throughput is bounded by event posting
  rather than handler work, which runs in draining tasks.
- **Conservative effect analysis.** The denial walk may reject useful factoring;
  false negatives are preferred over unsound admission, and interrupt-safe helpers
  are an explicit checked category.
- **No bare-metal verification.** The vector convention is designed but
  unverifiable on the current target and stays driver-rejected.

## Alternatives Considered

- **Extern C handlers.** Rejected: they bypass every language guarantee and require
  a C toolchain on the link line.
- **An MPSC ring allowing concurrent handlers.** Rejected: a wait-free multi-producer
  ring and its re-proof are substantially more complex than the pump thread, which
  reuses proven Go runtime structure.
- **A distinct IR calling convention.** Rejected: the pump invokes the handler as
  an ordinary standard-ABI function, so no LIR calling-convention attribute is
  needed and the blast radius stays in the frontend plus the pump runtime.
- **Allowing channels in handlers.** Rejected: blocking and non-async-signal-safe
  locks are forbidden; the ring plus a drainer task is the safe bridge.
- **SA_SIGINFO in the first slice.** Rejected: the extended layout adds ABI surface
  with no current consumer and is a backward-compatible later addition.

## Compatibility And Rollout

No current source uses `interrupt`, so adding the keyword only reserves a name with
a zero-collision conformance sweep. Rollout proceeds from the frontend declaration
and denial facts with no runtime dependency, through the pump and registration
slice, to the event ring, each behind fail-closed rejection. The bare-metal path
stays a target capability rejection using the existing cross-target driver message.
Rollback removes the keyword and runtime objects with no persisted-format change.

## Documentation And Teaching Plan

- Add the chapter 02 keyword row and a chapter 15 interrupt section only as slices
  implement; the spec states driver rejection of bare-metal vectors rather than
  describing `iretq` semantics as current behavior.
- Teach the two-context rule with a complete SIGINT-to-graceful-shutdown example
  and an interrupt-safety checklist mirroring the denial set.

## Operational Readiness

No daemon is introduced; the runtime adds one pump thread and the signal/mask
syscall wrappers only when a handler is registered. Evidence is native delivery
tests from a sandbox driver using process-directed `kill`, overflow and
coalescing-counter tests, and repeated delivery soaks, all with fixed counts and
deterministic exit codes.

## Acceptance Criteria

- An `interrupt fn` with the conforming signature registers for SIGTERM, and a
  native sandbox driver delivering the process-directed signal observes the
  handler's atomic write and a deterministic process exit through the single pump.
- Every denial row ZOM4161-ZOM4168, ZOM4171, and ZOM4172 has a compile-fail fixture
  asserting its concrete code and no internal incident.
- Delivery arithmetic under externally serialized signals: with N below ring
  capacity the drainer observes exactly N events and zero overflow; with N above
  capacity it observes the exact delivered count and the precise overflow
  difference. A separate burst test documents standard-signal coalescing: the
  harness issues a known send count and asserts the accepted-event count is lower
  while a signal is pending, observing the difference externally rather than via a
  runtime counter.
- A thread-directed `tgkill` registration is rejected with the diagnostic in the
  fail-close matrix, and bare-metal registration is rejected via the existing
  target-reject driver.
- The pump runtime object is confirmed free of libc/pthread symbols by the product
  symbol-table driver; parity shows only named intended flips and `check-rfc.py`
  passes.

## Implementation Plan

1. Frontend: keyword, grammar, AST, fixed-signature checking, effect attributes and
   the acyclic interrupt-safety walk with diagnostics and lit coverage.
2. Core and convention: `Signal`, the sealed `InterruptContext`, the standard-ABI
  handler shape and a handler-symbol existence/marker verifier (no LIR CC change).
3. Pump and registration: worker masking, the pump thread on `rt_sigtimedwait`,
  `__zom_signal_register`, the mask entry and pump-wait entry, link records, native
  SIGTERM fixture. No alt-stack or sigaction entry in this slice.
4. Event ring: runtime-capacity storage, capability-gated post/drain, generation
  wake, trivial-drop enforcement, the runtime overflow counter (coalescing is not
  counted in the runtime; it is measured externally by the test harness comparing
  sends to accepted events), drainer and channel fan-out.
5. Hardening and spec: sandbox delivery CTests, chapter 15 section, parity, soak,
  owner review.

## Test Plan

- Build: sanitizer build clean; freestanding pump/ring objects compile with
  `-ffreestanding -nostdlib -fno-sanitize=all` and the symbol-table driver shows no
  libc/pthread symbols.
- Unit: ztests for the denial walk and cycle rejection, signal enum mapping, mask
  arithmetic, ring wrap and overflow, external coalesce comparison, and capability
  gating.
- Lit: one FileCheck per ZOM4161-ZOM4168, ZOM4171, and ZOM4172, each asserting the
  exact concrete code (for example `CHECK: Error [ZOM4166]:`, never a `ZOM41xx`
  literal wildcard) plus `CHECK-NOT: internal compiler error`.
- Diagnostic landing: each `DIAG` is added, emitted, and asserted in the same
  slice; reserved-ahead codes go in `tests/coverage/diagnostic-reservations.json`.
- Conformance: positive registration and graceful shutdown, plus a negative per
  matrix row.
- Native/object: a new sandbox CTest driver (labels
  `integration;package;linux;privileged;release`, TIMEOUT 180, gated by
  `ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS`) delivers process-directed signals
  with `kill`, asserts the serialized exact-N and overflow arithmetic and exit
  codes, plus a burst coalescing case and a thread-directed rejection case;
  bare-metal rejection reuses `--target-reject-case`.
- Soak: R=200 repeated process-directed deliveries to a capacity-64 ring with zero
  lost events and TIMEOUT 300; runtime-TU evidence is deterministic testing plus
  audit, not sanitizers.

## Open Questions

- Explicit `interrupt safe fn` modifier vs inference from the acyclic walk: Non-blocking and assigned to follow-up; inference is the default.
- `SA_SIGINFO` timing (I/O RFC vs a dedicated signal enhancement RFC): Non-blocking and assigned to follow-up; the simple handler is the complete current contract.
- Default ring capacity and overflow tuning: Non-blocking and assigned to follow-up; capacity is a construction parameter.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-14 | DRAFT | Initial interrupt handler and signal convention draft. |
| 2026-11-14 | REVIEW | Review tracker created; routed to the seven required owners. |
| 2026-11-14 | ACCEPTED | Three review rounds; all seven owners approved after the rework to a synchronous rt_sigtimedwait pump (universal signal masking, no Linux trampoline/altstack), the EBNF and diagnostic-code corrections, and the close-out audit. |
