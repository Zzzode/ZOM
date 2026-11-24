---
rfc: 64
title: Async Await Work-Stealing Scheduler And Cooperative Cancellation
type: language
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
approvers: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-11-14
updated: 2026-11-24
area: language
requires: [7, 56, 60, 61, 62, 63]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0064-async-await-work-stealing-scheduler-cancellation-review.md#discussion-record
decision: docs/rfc/tracking/0064-async-await-work-stealing-scheduler-cancellation-review.md#decision-record
implementation: TBD
tracking-issue: docs/rfc/tracking/0064-async-await-work-stealing-scheduler-cancellation-review.md#review-tracker
---

# RFC 0064: Async Await Work-Stealing Scheduler And Cooperative Cancellation

## Summary

This RFC defines logical concurrency. `async fn` bodies compile to explicit
stackless state machines, `await` suspends a logical task without blocking its
operating-system thread, an M:N work-stealing scheduler maps many logical tasks
onto RFC 0060 physical worker threads, and cooperative cancellation tokens
complete the structured-scope failure propagation deferred by RFC 0062. It
depends on the RFC 0063 freestanding allocator for heap frames and on the RFC
0063 normative futex parking contract for worker sleep/wake. Two compiler
prerequisites the current IR cannot yet express are specified here rather than
hand-waved: a compiler-synthesized definition identity for the generated frame
and poll functions, and heap-anchored loans for self-referential frames, the
latter gated on RFC 0007. Plain `spawn` inside an async context creates a logical
task; `spawn blocking` offloads to the RFC 0060 physical pool. Every unsupported
shape fails closed with an allocated diagnostic.

## Motivation

RFC 0060 provides one OS thread per task, the correct unit for CPU parallelism
but unable to scale to many concurrent waits because each clone carries a full
stack and kernel entity, and a blocking receive idles a whole thread. RFC 0063
makes operations park through futex words, detaching waiting from threads, but
nothing yet turns user functions into resumable units or schedules them. The
parser already reserves `async`/`await` and rejects them, and spec section 15.5
requires an accepted RFC with diagnostics, facts, lowering, runtime behavior, and
executable conformance in one implementation. This RFC is that contract, and it
states the identity and ownership work the state-machine transform genuinely
needs instead of calling generated artifacts "ordinary".

## Goals

- Define `async fn`, the core `Future<T>`/`Waker` contract, and heap-resident
  stackless state machines with a defined synthesized identity.
- Define `await` and integrate the existing `suspend` forms as yield points.
- Define the M:N scheduler with per-worker queues, a global injector, steal-half
  balancing, a closed park/wake state machine, and an explicit shutdown protocol.
- Route cross-thread wakes for non-`Send` futures through a per-worker MPSC inbox.
- Define marker proof over the capture set (not the generated struct), the
  async/error-union combination, and fact families with codecs and verifiers.
- Define cooperative cancellation, the waker lifetime protocol, and the blocking
  pool bridge with test-visible capacity and worker-count knobs.

## Non-Goals

- No async I/O syscalls (epoll/io_uring, sockets); a later I/O RFC registers wake
  events using the parking seam defined here.
- No colorless async; explicit `async` coloring is kept.
- No preemption of compute-bound code; suspension is cooperative. Forced
  preemption is explicitly out of scope and its absence is a documented, signed
  exception to the bounded-response rule.
- No cancellation of synchronous CPU work once started.
- No async methods on classes/structs/interfaces in the first slice; free
  functions only, with methods rejected.

## Prior Art

### Rust async/await and the Future poll contract

Rust proves the stackless state-machine and poll/waker model. ZOM adopts it and
allocates every frame on the heap through the RFC 0063 allocator so internal
references are address-stable across suspension, avoiding a user-facing `Pin`
API. It additionally gives generated frames an explicit compiler-synthesized
identity because ZOM's verifier requires every definition to resolve to a branded
id, which Rust's ad-hoc generator types do not.

### Go GMP scheduler

Go's local run queues, steal-half balancing, global injector, and migration only
at scheduling points are adopted, together with an explicit generation-based
sleep/wake protocol and a shutdown handoff.

### Swift structured concurrency and cooperative cancellation

Scope-bound tasks and cancellation observed at suspension points are adopted; a
task is never killed mid-statement, and frame drop glue performs deterministic
cleanup.

### Common defects avoided

1. **Blocking a worker on async wait.** `await` parks the logical task and runs
   another; blocking OS work is isolated in the blocking pool.
2. **Self-referential frame corruption and use-after-free wakes.** Heap frames
   give stable addresses and wakers reference an independent refcounted
   notification cell, not the frame.
3. **Forced-cancellation invariant tearing.** Cancellation is observed only at
   suspension points and runs frame drop glue.
4. **Scheduler livelock and lost wakeups.** A double-checked sleep state machine
   and generation words make a task never wait while a worker sleeps.

## Guide-Level Explanation

```zom
async fn fetchSum(left: Stream<i32>, right: Stream<i32>) -> i32 {
  let a = await left.recv();    // suspension point; the worker runs another task
  let b = await right.recv();
  return a + b;
}
```

Inside an async context, spawn creates a logical task and the scope joins all of
them, cancelling siblings if one fails:

```zom
async fn fanOut(inputs: Array<Stream<i32>>) -> Array<i32> {
  return scope {
    let tasks = inputs.map(fn(s) => spawn fetchOne(s));
    tasks.map(fn(t) => await t.join())
  };
}
```

Blocking OS work is explicitly isolated:

```zom
spawn blocking {
  let data = blockingRead(path);
  tx.send(data)!!;
};
```

## Reference-Level Design

### Core future and waker contract

```zom
export enum Poll<T> { Pending, Ready(T), }

export interface Future<T> {
  fn poll(self: &mut Self, waker: &Waker) -> Poll<T>;
}
```

`poll` advances the state machine once, returning `Pending` after registering the
waker or `Ready(value)` at completion. A compiler-generated poll always registers
a waker before returning `Pending`, enforced as an internal invariant because only
the compiler produces it. A user-provided `Future` impl that returns `Pending`
without registering a waker is a user-reachable violation reported by a checker
fact with source diagnostic `ZOM4179`, not an internal incident, because `Future`
is an implementable interface.

### Waker lifetime protocol

A `Waker` is a fat handle to an independent, reference-counted notification cell;
it never points at the async frame. The cell holds a cancellation flag and the
scheduling target. A wake source (a blocking-pool task, another worker, or an I/O
producer) holds a strong reference to the cell. When a future is dropped:

1. The cell's cancel flag is set with a release store.
2. The frame is destroyed only when no worker is polling it.
3. A wake arriving after drop observes the cancel flag and is a harmless no-op; the
   cell itself is freed when its refcount reaches zero with an acquire fence.

This makes wake-after-free unrepresentable. `Waker` and the scheduler queues
contain raw scheduler pointers and therefore obtain `Send + Sync` through the
audited unsafe positive marker-impl path from RFC 0062, not through structural
derivation, which would correctly reject their raw fields.

### Async functions, synthesized identity, and state-machine lowering

The declaration grammar follows the canonical declaration shape rather than
inventing production names:

```
AsyncFunctionDeclaration ::= ModifierList? 'async' 'fn' BindingIdentifier
                             TypeParameters? FunctionSignature WhereClause? BlockStatement
```

`FunctionSignature` already embeds the optional return type and `raises` clause in
the canonical order, and modifiers such as `pub` follow the canonical (possibly
empty) `ModifierList`. The first slice requires a block body; the abstract `;`
form is not accepted because an async free function has no bodyless/trait-declaration
consumer yet, so no unimplemented alternative is added. Class/struct/interface
methods are rejected in slice one with `ZOM4180`.

The declared return type `T` is rewritten to `Future<T>`; an explicit `Future<T>`
return on an async function is double-wrap rejection `ZOM4175`. The body compiles
to a generated frame struct holding the variables live across each suspension
point and a state discriminant, plus a generated `poll`. Because every HIR/MIR
function owner must resolve through `identities.definition(owner)` and nominal
types must reference a branded `DefId`, and no source-less definition exists today,
this RFC extends the existing identity machinery rather than adding a parallel one:

- The existing `DefinitionIdentityRecord` (`compiler/identity/key/definition-key.h`)
  and its closed `DefinitionKind` enum gain a synthesized origin marker and a new
  `Synthesized` definition kind. The canonical codec for `DefinitionKind` is the
  hand-written uint8 encoding in `definition-key.cc` (with its range check and
  exhaustive switches), not `canonical-header-syntax-schema.yml`, which encodes
  only header shapes; the new kind is added there, and the generated schema changes
  only if the origin marker is modeled as a schema-level enum.
- `CheckerIdentityAuthority` has no insert API and is constructed only `from(graph
  views)`, and binder pre-admission keys on `IdentitySyntaxSiteKey`. The most
  upstream seam is `DefinitionInventory::collect(const ast::Tree&)`, whose entries
  require an `ast::NodeId` and `SourceRange`, so a source-less synthesized
  definition cannot be picked up by that AST walk. The design therefore appends
  synthesized entries after parsing into the `BoundModuleSkeleton` before
  `MaterializedModuleSkeletonIdentities::from` runs, then enters through binder
  materialization (`MaterializedDefinitionIdentityEntry`) and the driver query
  graph rather than a new authority call; the mutable `DefinitionInventory` and its
  immutable `ImmutableDefinitionInventory` view are the real inventory types (there
  is no "frozen" inventory class).
- The frame type is interned in the session-owned `SemanticTypeStore` (whose
  interning API already exists). Generated symbol names use a reserved
  `zom.async.` prefix checked against the full existing reserved-domain set in
  `instance-identity.h`/`mir-to-lir.h` - `zom.mono.`, `zom.module_init`,
  `zom.caller`, `zom.callee`, `zom.leaf`, and `zom.standalone_<N>` - with no
  collision, and use canonical unversioned names derived from the source async
  function's id.
- Identity records are verified by the existing
  `DefinitionIdentityAuthority::verify()` and its interner set, not by a
  `CheckedFactGroup`; routing them through checker facts would create a parallel
  verification rail. The suspension-liveness and marker obligations do use checker
  fact groups, but definition identity stays in the identity authority.
- This is a shared identity-layer change across `compiler/identity`,
  `compiler/binder`, `compiler/driver`, and `compiler/type`, and goes through the
  shared-change gate. It is distinct from monomorphization, which instantiates
  existing source ids via `InstanceId` and never mints nominal definitions.

### Marker proof over the frame-resident set, not the frame struct

The marker proof engine runs in the body checker over binder identities and closed
semantic types; an HIR-generated frame has no binder signature and cannot be fed to
it. The proof domain is therefore the frame-resident set, which is wider than the
outer-scope captures: it is the union of (a) the async function's closed capture
set from `CheckedCaptureFact` and (b) the function's own parameters and the locals
that are live across any suspension point. The second part matters because the
frame physically holds every value that survives an `await`, so a non-`Send`
parameter such as a `Stream` in `fetchSum(left, right)` would otherwise escape the
proof. A new suspension-liveness fact family (listed among the fact families below)
computes, for each suspension point, the params/locals live across it, and feeds the
conjunction; `MarkerObligationFact` already accepts arbitrary marker definition ids.
The frame struct remains a pure HIR lowering artifact outside the marker authority,
which also avoids issuing synthetic branded ids merely to run a marker proof. Any
non-`Send` member of the frame-resident set makes the future non-`Send`; spawning
such a future onto the global injector is `ZOM4176`.

### Heap frames, self-reference, and the ownership prerequisite

The MIR rvalue algebra has no heap allocation and reference types carry no lifetime
field, so a frame that borrows its own locals across a suspension point is not
expressible today. The prerequisites are stated explicitly:

- Heap allocation uses the RFC 0063 `__zom_alloc`/`__zom_free` entries; a heap
  allocation MIR rvalue/statement and its LIR/LLVM lowering are added.
- Heap-anchored, self-referential loans are part of the RFC 0007 ownership overlay
  (region liveness and capture/escape boundaries). Until that capability lands, an
  async function containing a borrow that lives across a suspension point is
  capability-rejected (`ZOM4181`), not an internal compiler error. Async functions
  that only move owned values across suspension points are admitted first.
- Frame destruction on cancellation uses RFC 0007 drop glue; until drop
  elaboration lands, future cancellation is gated by the same readiness point and a
  dominance backstop covers the Linear obligation.

### Await, suspend, and the error-union combination

`await` is a prefix expression at the existing unary precedence level (the same
level as `typeof`), so no binary precedence table change is needed; the
expressions chapter (chapter 04) prefix table gains one row:

```
AwaitExpression ::= 'await' UnaryExpression
```

`await` polls with the current task's waker, binding `Ready(v)` or parking on
`Pending`. The existing `suspend;` and `suspend until condition;` become legal only
inside async functions: the first yields once and re-enqueues, the second parks
with an absolute `CLOCK_MONOTONIC` deadline recomputed on spurious wakeups while the
predicate is false. Spec section 15.3.2's current "stores zero timeout" wording is
rewritten when this slice ships.

The async/error-union combination is defined rather than left implicit. An async
function `async fn f() -> T raises E` has signature `Future<T> raises E`; the error
union stays on the outer function and is not folded into `Poll`, so `poll` remains
`Poll<T>` and the raises clause describes what the completed future can propagate.
At an `await`, the awaited future's error propagates through the enclosing
function's existing `?!`/`!!` rules; cancellation is delivered as a distinct
cancellation error through the same union with code `ZOM4178`. A synchronous
function cannot `await` (`ZOM4177`), preserving one-directional coloring.

### The M:N scheduler and the closed park/wake protocol

Logical tasks are runnable state machines; physical workers are RFC 0060 threads.
Each worker owns a double-ended run queue (the owner pops one end, stealers the
other), a per-worker MPSC inbox, a global injector that receives spawns and
external wakes, and an idle generation word that the worker owns individually
(each worker's word has its own monotonic generation, not one global counter). A
worker sleeps only through this double-checked transition:

1. Publish a Sleeping state and the observed value of its own idle generation.
2. Drain the per-worker MPSC inbox into the owner-only end of its deque, then
   re-check the local queue, the global injector, and every stealable victim. The
   inbox drain is part of the recheck so a notification enqueued after the last
   scheduling point but before the Sleeping publish cannot be left unobserved.
3. Only if all are empty, call `FUTEX_WAIT_PRIVATE` on the idle word with the
   observed generation, per the RFC 0063 parking contract.

An enqueuer publishes the task with a release store, observes the worker's Sleeping
state, bumps the generation, and issues one wake per newly runnable task. Because
the worker re-checks every source after publishing Sleeping, a wake landing between
the emptiness check and the wait changes the generation and the wait fails, closing
the lost-wake window. A worker drains fresh local spawns LIFO for cache warmth and
resumed tasks FIFO using two insert directions on the deque rather than one
discipline.

Migration happens only at suspension points. A `Send` future may move to any
worker; a non-`Send` future is bound to its originating worker.

### Per-worker inbox for non-Send wakes

A wake can originate on any thread, but only the owner may push onto its Chase-Lev
deque, so an external enqueue would race. Each worker therefore owns an MPSC inbox
implemented as a Vyukov-style intrusive MPSC queue: external wakers push
notification cells through a single-producer-per-writer CAS on the shared inbox
tail using nodes allocated from the RFC 0063 pool, and the owner is the sole
consumer, draining the inbox into its own deque at every scheduling point. Inbox
insertion uses the release/acquire generation protocol, and a non-`Send` future is
never placed on the global injector or a stealable end; drained non-`Send` cells go
to the owner-only deque end so stealers can never observe them.

### Shutdown protocol

Idle workers parked on futex words are not scope children, so runtime shutdown is
explicit. `__zom_runtime_start` runs the root task and all scope children, then sets
a shutdown generation, performs `FUTEX_WAKE` with an infinite count on every worker
idle word; each worker drains its queue, observes shutdown, and exits. The leader
joins every worker and only then calls `SYS_exit`; `exit_group` is reserved for the
fatal panic path. Programs without async keep the RFC 0060 single-entry path and
link no scheduler object.

### Cooperative cancellation and the bounded-response exception

Each scope owns a `CancellationToken`; child tasks receive child tokens. A failure
or panic in one child marks the token cancelled, and siblings observe it at their
next suspension point, return the cancellation error, and run frame drop glue; the
first error is surfaced after siblings reach suspension. `isCancelled()` is a
relaxed atomic read. A future whose frame reaches its legal lifetime end (scope
exit, or the suspension point at which a cancelled token is observed) is destroyed
through the waker-cell protocol; this destruction is the consuming operation that
discharges the future's `Linear` obligation. There is no implicit "drop anywhere":
an un-awaited future that reaches the end of its scope without `await`, scope-join,
or a token-driven cancellation point is `ZOM4182`, so the cancellation rule and the
discard error no longer conflict. Detached tasks carry independent tokens and are
joined or cancelled through their own scope.

Because there is no preemption, a synchronous infinite loop never reaches a
suspension point and cannot be cancelled, which is an explicit, reviewer-signed
exception to the standing bounded-response rule rather than an unnoticed gap. An
async function body with a loop that contains no suspension point and no token check
receives a lint diagnostic advising a `suspend` or `isCancelled` check; the
observable behavior of an un-cancellable task is documented as running to
completion.

### Blocking pool bridge

`spawn blocking` allocates on the bounded RFC 0060 physical pool and returns a
completion future the async side awaits; a channel send from a blocking task wakes
the async receiver through the same waker path. The pool capacity is a test-visible
runtime knob so exhaustion is deterministically reachable; exceeding it raises
`ZOM4174` rather than spawning unbounded threads. The worker count is likewise an
explicit runtime override (environment-driven default) so results can be compared
across fixed worker counts.

### Fact families, codecs, and verifiers

Each new checker fact family gets a canonical codec and independent verifier and a
new `CheckedFactGroup` group per the pipeline contract: async-signature and
double-wrap facts, suspension-point facts (the existing producer-less
`ObservedOperation::Suspend` gains its producer), the suspension-liveness facts
that feed the frame-resident marker proof, capture-set marker obligations, and
cancellation-token facts. The synthesized frame identity records are not checker
facts: they ride the identity authority and are verified by
`DefinitionIdentityAuthority` and the interner set, as specified in the identity
section. The state-machine verifier is the existing structural CFG verifier plus a
small set of state-specific checks (dense suspension ids, one resume block per
state, valid discriminant transitions), not a parallel verifier.

### Fail-close matrix

| Shape | Behavior before its slice | Code |
|---|---|---|
| `async fn` / `await` source | parser rejection as today | existing reserved diagnostic |
| Explicit `Future<T>` async return | rejected | ZOM4175 |
| Non-`Send` future on global spawn | rejected | ZOM4176 |
| `await` in a synchronous function | rejected | ZOM4177 |
| Cancellation observed at suspension | cancellation error | ZOM4178 |
| User future Pending without waker | rejected | ZOM4179 |
| Async method in slice one | rejected | ZOM4180 |
| Cross-suspension self-borrow before RFC 0007 | capability rejection | ZOM4181 |
| Blocking pool exhaustion | raises | ZOM4174 |
| Discarded un-awaited future (Linear obligation) | rejected | ZOM4182 |

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| `async`/`await` lexer, grammar, parser, AST | `compiler/lexer/**`, `compiler/parser/**`, `compiler/ast/**`, g4 files | `lexer-parser` |
| Async typing, capture-set marker proof, cancellation, new facts | `compiler/checker/**`, `compiler/type/**`, `compiler/binder/**` | `binder-checker` |
| Synthesized definition identity and type-store interning | `compiler/identity/**`, `compiler/binder/**` (materialization, pre-admission), `compiler/driver/**` (query graph), `compiler/type/**` | `ir-backend` |
| State-machine HIR/MIR, heap rvalue, poll lowering, verifiers | `compiler/hir/**`, `compiler/mir/**`, `compiler/lir/**`, `compiler/ir/**` | `ir-backend` |
| Future/Poll/Waker/token core definitions | `core/src/core/**`, `core/**` | `runtime-memory` |
| Scheduler, inbox, shutdown, blocking bridge, bootstrap | `runtime/**`, `compiler/ir/link/**`, `utils/zomc/**` | `concurrency` |
| Spec chapters 02/04/05/15/17 per slice | `docs/spec/**` | `spec-audit` |
| Soak, migration, cancellation, object-symbol, parity tests | `tests/**`, `scripts/**` | `verification` |

## Security And Safety Impact

Workers share only `Send + Sync` scheduler objects built from atomics and the
parking contract; task migration is gated on capture-set marker proof, and
non-`Send` tasks are confined by the per-worker inbox. Waker indirection prevents
use-after-free and cooperative cancellation prevents teardown while synchronous
code holds invariants. The safety-critical queue and wake protocol is covered by
deterministic logic ztests, bounded native repetition, and a fault-injection
process-death CTest, since the freestanding scheduler TU is built without
sanitizers and no thread sanitizer exists.

## Drawbacks And Risks

- **Synthesized identity is a shared identity-layer change.** It is isolated behind
  a dedicated origin marker and gated, but it is the largest compiler-side
  extension in the pillar.
- **One heap allocation per async call.** The RFC 0063 pool allocator keeps this
  bounded; scope-arena reuse is a later optimization with the same frame contract.
- **No preemption.** Documented as an exception with a lint; tight loops must
  cooperate explicitly.
- **RFC 0007 dependency for self-borrow and drop.** Cross-suspension borrows stay
  fail-closed until the ownership overlay lands, which keeps early slices honest.

## Alternatives Considered

- **Stackful coroutines.** Rejected: growable/split stacks complicate the
  freestanding ABI and raw-pointer rules; stackless machines fit the ownership
  model and existing IR.
- **Colorless async.** Rejected: implicit suspension weakens local atomicity
  reasoning; explicit coloring matches the reserved keywords.
- **User-facing `Pin`.** Rejected: heap frames give stability internally, so pinning
  would add unsafe surface with no benefit.
- **One global run queue.** Rejected: contention at high task counts; per-worker
  queues with steal-half are the proven shape.
- **Marker proof over the generated struct.** Rejected as a phase mismatch; the
  capture-set conjunction proves the same property in the checker.

## Compatibility And Rollout

`async`/`await` are currently rejected, so activating them changes no accepted
program; `async` moves from the modifier-keyword table to a declaration head and
chapter 05 reserved syntax is updated in the same slice. `spawn blocking` keeps its
parsed modifier and gains semantics only in the blocking slice. Async-free programs
keep the current entry path and link no scheduler. Rollback restores reserved-token
diagnostics with no persisted-format migration beyond the synthesized identity
records, which are rebuilt in the same change.

## Documentation And Teaching Plan

- Update chapter 02 keyword classification, the chapter 04 prefix table, chapter 05
  reserved syntax, chapter 17 productions, and chapter 15 only as each slice ships,
  never describing an unaccepted form.
- Teach the physical-versus-logical distinction with one diagram and the choice
  between `spawn` and `spawn blocking`, and document the cancellation exception.

## Operational Readiness

The scheduler is freestanding and introduces no daemon. Readiness evidence is native
soak tests with fixed task counts, worker counts, repetition counts, a seed, an
exact completion total, zero hangs, and an explicit CTest timeout, plus scheduler
counters through the existing trace facility. Worker-count and pool-capacity knobs
make every claim reproducible.

## Acceptance Criteria

- An async function runs to completion on the single-task executor with a
  deterministic native exit code.
- Multiple tasks on one worker interleave at suspension points, and a fixed
  1/2/4/8-worker matrix shows identical exact results with migration observed.
- A scope with one failing child cancels siblings at their next suspension points
  and surfaces the first error; a detached task is unaffected.
- A blocking task communicates through a channel to an awaiting task end to end, and
  pool exhaustion raises ZOM4174 deterministically via the capacity knob.
- Every fail-close row has a compile-fail fixture with its code and no internal
  incident; the park/wake and inbox logic have deterministic ztests; the soak CTest
  reports zero lost tasks or deadlocks across its fixed repetitions;
  `check-rfc.py` passes.

## Implementation Plan

1. Core `Future`/`Poll`/`Waker` contract and the refcounted notification cell.
2. Synthesized definition identity, frame interning, and the single-task executor
   with heap frames over the RFC 0063 allocator; owned-value-only async first.
3. Capture-set marker proof, suspension facts, and the new fact codecs/verifiers.
4. Single-worker queue, await/suspend yield and resume, Linear join backstop.
5. M:N scheduler: worker bootstrap, deques, injector, steal-half, the park/wake
   state machine, per-worker MPSC inbox, Send migration.
6. Shutdown protocol and `__zom_runtime_start` link records.
7. Cancellation tokens and future-drop cancellation; the no-suspension lint.
8. Blocking bridge with the capacity knob, channel wake integration, spec and parity.

## Test Plan

- Build: sanitizer build clean; scheduler freestanding objects link with no
  libc/pthread symbols, asserted by the RFC 0063 product symbol-table driver, and
  the async-free path links no scheduler code. The heap-alloc rvalue adds its
  `MirRvalueKind`/`StatementKind` entry, `encodeRvalue` codec case, rvalue kind
  derivation branch, and verifier arm in the same slice.
- Unit: ztests for discriminant transitions, poll readiness, the park/wake
  double-check generation logic (including the inbox-before-recheck order),
  steal-half, inbox drain, and token propagation.
- Lit: one FileCheck per diagnostic in `ZOM4174-ZOM4182`, each asserting the exact
  concrete code (for example `CHECK: Error [ZOM4179]:`, never a `ZOM41xx` literal
  wildcard) plus `CHECK-NOT: internal compiler error`.
- Conformance: single-task, single-worker interleaving, the 1/2/4/8-worker matrix,
  cancellation trees, blocking bridge, and a negative per matrix row.
- Diagnostic landing: each `DIAG` is added, emitted, and asserted in the same
  slice; reserved-ahead codes go in `tests/coverage/diagnostic-reservations.json`.
- Native/object: a soak CTest of N=2048 logical tasks across W in {1,2,4,8}
  workers, R=50 repetitions, fixed seed, exact completion count N and zero hangs,
  registered with labels `integration;concurrency;soak` and TIMEOUT 600 in the
  background; a fault-injection process-death CTest for queue corruption in the
  privileged lane (`ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS`, TIMEOUT 180).
- Parity: `--jobs 16`; only new keys plus the enumerated spawn/blocking retained
  flips (`spawn_blocking_block_edge_05`, `spawn_blocking_pos_03`,
  `spawn_detached_pos_02`) are admitted; any other retained change fails review.

## Open Questions

- Environment variable name for the worker-count override: Non-blocking and assigned to follow-up; the bootstrap contract is fixed.
- Scope-arena frame allocation here vs in a performance RFC: Non-blocking and assigned to follow-up; pool allocation is the complete contract.
- Timer source for `suspend until` beyond the futex timeout argument: Non-blocking and assigned to follow-up; the absolute-deadline recheck already bounds semantics.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-14 | DRAFT | Initial async/await, scheduler, and cancellation draft. |
| 2026-11-14 | REVIEW | Review tracker created; routed to the seven required owners. |
| 2026-11-14 | ACCEPTED | Three review rounds; all seven owners approved after the frame-resident Send proof, synthesized identity design, and MPSC inbox/park-wake fixes. Gated on RFC 0063 allocator and RFC 0007 heap-anchored loans for self-borrowing frames. |
| 2026-11-24 | ACCEPTED | Async/await codes renumbered from `ZOM4153-ZOM4160` and `ZOM4170` to `ZOM4174-ZOM4182`. The original codes collided with RFC 0062's task and scope codes `ZOM4150-ZOM4157`, of which `ZOM4157 ScopeChildNotJoined` is already landed and emitted. Per D-476 the registry in `compiler/checker/checker-source-diagnostics.def` is authoritative and a landed code keeps its number, so the unlanded async block moves above every current claim. Fields are unchanged: `ZOM4153`->`ZOM4174` blocking pool exhaustion, `ZOM4154`->`ZOM4175` double-wrap return, `ZOM4155`->`ZOM4176` non-`Send` future on global spawn, `ZOM4156`->`ZOM4177` await in a synchronous function, `ZOM4157`->`ZOM4178` cancellation observed at suspension, `ZOM4158`->`ZOM4179` Pending without waker, `ZOM4159`->`ZOM4180` async method in slice one, `ZOM4160`->`ZOM4181` cross-suspension self-borrow, `ZOM4170`->`ZOM4182` discarded un-awaited future. RFC 0065 claims `ZOM4161-ZOM4168`, `ZOM4171`, `ZOM4172`, and `ZOM4173`, and RFC 0063 claims `ZOM4169`, so `ZOM4174` is the first number above every existing claim. |
