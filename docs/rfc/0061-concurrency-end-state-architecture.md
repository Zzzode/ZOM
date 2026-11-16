---
rfc: 61
title: Concurrency End-State Architecture And Roadmap
type: informational
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [concurrency, binder-checker, ir-backend, runtime-memory, spec-audit, verification]
approvers: [concurrency, binder-checker, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-11-14
updated: 2026-11-15
area: runtime
requires: [7, 21, 43, 57, 60]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0061-concurrency-end-state-architecture-review.md#discussion-record
decision: docs/rfc/tracking/0061-concurrency-end-state-architecture-review.md#decision-record
implementation: TBD
tracking-issue: docs/rfc/tracking/0061-concurrency-end-state-architecture-review.md#review-tracker
---

# RFC 0061: Concurrency End-State Architecture And Roadmap

## Summary

This RFC is the durable top-level contract for ZOM concurrency. It pins the
final syntax and semantics of the whole concurrency surface - physical tasks,
logical async tasks, the `Send`/`Sync` safety markers, structured scopes,
channels and selection, shared-state synchronization, the memory model, and
hardware/software interrupt handling - and it fixes the dependency order in
which the implementing RFCs must land. It does not itself add production code;
each layer is specified and implemented by a numbered sub-RFC listed below.
RFC 0060 remains the first executable slice (the `spawn`/`Task`/`join`
substrate); this document defines everything that builds on it and prevents
the sub-RFCs from adopting incompatible syntax or safety rules.

## Motivation

Concurrency today is a frontend-only surface: `spawn`, `suspend`, `async`,
`await`, `actor`, and `channel` are lexed and partially parsed, but only
`spawn`/`suspend` form AST nodes, and every one fails closed with
`ZOM4095 ConcurrencySemanticsUnavailable` before HIR. There is no task type, no
`Send`/`Sync` marker (only `Copy`/`Linear` exist), no scheduler, no
synchronization primitives, and no interrupt design at all. Implementing these
piecemeal without a master contract risks divergent vocabulary (for example,
one RFC inventing a shared-memory cell while another commits to
channel-only communication), incompatible marker rules, and syntax that has to
be broken later. This RFC fixes the vocabulary, the safety invariants, and the
landing sequence once, so each sub-RFC has a stable target.

## Goals

- Fix the end-state concurrency vocabulary and the exact role of each
  construct: task vs async task, `Send` vs `Sync`, channel vs shared state,
  interrupt vs task.
- State the single safety thesis: data races are unrepresentable in safe code,
  enforced by markers and ownership rather than runtime checks.
- Pin the final user-facing syntax for every construct, distinguishing new
  keywords from library types and from constructs deliberately removed.
- Define the dependency graph and ordered roadmap for RFC 0060 through the
  four follow-on sub-RFCs, including the ownership prerequisites.
- Give each sub-RFC an explicit, non-overlapping scope so ownership and blast
  radius stay reviewable.

## Non-Goals

- This RFC does not specify implementation-level IR node layouts, syscall
  sequences, or per-function verification logic; those belong to the
  sub-RFCs and, for the runtime substrate, to RFC 0060.
- It does not schedule dates or commit staffing; ordering is a dependency
  order, not a calendar.
- It does not design distributed or cross-machine concurrency beyond noting
  that local channels can later be swapped for network transports behind the
  same interface.
- It does not relax the Linux x86-64-only execution target; portable task
  runtimes for other targets are out of scope.

## Prior Art

### Rust: markers, structured concurrency inputs, and async state machines

Rust's `Send`/`Sync` auto-trait derivation with negative impls, its
`std::thread::JoinHandle`, and its zero-cost async/await state-machine lowering
are the primary reference for the safety markers and the logical-concurrency
layer. ZOM adopts the marker *rules* (a type is `Send`/`Sync` iff all its parts
are; `&mut T` is never shared) and the state-machine async model, while using
structural derivation over the existing marker authority instead of a new trait
system. Rust's lack of a standard structured-concurrency scope is the one gap
ZOM does not copy.

### Swift Concurrency: actor isolation and structured task groups

Swift's `Sendable`, task groups, and actor isolation demonstrate a coherent
structured model where child tasks cannot outlive their scope and actors
protect mutable state through isolation. ZOM takes the structured-scope
lifetime guarantee and the idea of actor-as-ownership-boundary, but implements
actors as a library pattern over tasks and channels rather than a new runtime,
because a dedicated actor scheduler would duplicate the task runtime.

### Go: channels and the pitfalls of shared-memory-by-default

Go proves CSP channel communication and `select` at production scale, but also
shows the cost of allowing shared mutable memory alongside goroutines. ZOM
copies bounded channels and multi-way selection, and deliberately rejects
shared-mutable-by-default: communication requires `Send`, and mutable sharing
is confined to explicitly synchronized types.

### Zig and C: interrupt calling conventions and freestanding atomics

Zig's `callconv(.Interrupt)` handlers and C's freestanding `volatile`/atomic
plus vector-table registration are the mature references for the interrupt
layer, which has no Rust/Go equivalent suitable for a systems target without a
runtime. ZOM follows their model of a restricted interrupt context with an
explicit calling convention, paired with its ownership markers.

### Three common defects this architecture prevents

1. **Data races through shared mutable state.** Safe code cannot construct an
   aliased mutable reference across tasks; only `Send` moves, `Sync` shared
   references, or synchronized containers cross the boundary.
2. **Tasks outliving borrowed data.** Structured scopes guarantee join-before-
   scope-exit, so borrowed captures are checked against a concrete lifetime
   rather than an unbounded `'static`-like requirement.
3. **Interrupt-handler reentrancy and deadlock.** Interrupt context is
   syntactically restricted from blocking, allocating, or taking ordinary
   locks, eliminating the classic ISR deadlock and reentrant-lock classes.

## Guide-Level Explanation

The end state offers four layered capabilities, each independently useful and
each mapped to one implementation RFC. A user reaches for them in this order:

1. **Run independent work on another core** with `spawn`, collecting each
   result exactly once through a `Linear` task handle and `join`.
2. **Share or transfer data safely** using the `Send` and `Sync` markers and a
   structured `scope` that permits checked borrow capture.
3. **Coordinate work by communicating** through bounded channels and
   `select`, or share mutable state only through `Mutex`/atomics.
4. **Wait without occupying a thread** using `async`/`await` on an M:N
   scheduler, and react to hardware/software events through restricted
   interrupt handlers.

A representative end-state program uses all four layers:

```zom
struct WorkItem { id: i32 }                       // WorkItem: Send

async fn fetch(id: i32) -> WorkItem raises IoError {
  let raw = await socket_read(id);
  return parse(raw);
}

fn entry() -> i32 raises IoError {
  let (tx, rx) = channel::new<WorkItem>(capacity = 8);
  scope {
    for (id in inputs) { spawn { tx.send(await fetch(id))!!; }; }
    let workers = spawn process(rx);             // borrow-free, Send data
    workers.join();
  }
  return 0;
}
```

Interrupts are orthogonal to tasks: a handler runs in a restricted context and
communicates with task code only through lock-free atomics or an event ring a
dedicated signal-pump thread serializes and a task drains.

## Reference-Level Design

### Layer map and construct classification

| Construct | Final classification | Keyword status | Owning sub-RFC |
|---|---|---|---|
| `spawn`, `Task<T>`, `join` | language syntax | existing `spawn` token | RFC 0060 |
| LIR `ExternCall` terminator (tag `0x0c`) | IR terminator carrying `__zom_` runtime symbols | IR node, no source token | RFC 0060 defines; RFC 0063 reuses |
| `detached`, `blocking` | spawn modifiers | contextual identifier productions, no lexer token | RFC 0060 (retained), RFC 0064 (activated) |
| `priority(high\|low)` | spawn modifier | contextual identifier production, no lexer token; deferred, no sub-RFC in this pillar activates it | unassigned follow-up |
| `Send`, `Sync` | marker interface via marker authority | library markers, not keywords | RFC 0062 |
| structured `scope { }` | language expression | new `scope` keyword | RFC 0062 |
| `channel`, `send`, `recv` | core library generic types/functions | `channel` reserved token becomes a constructor | RFC 0063 |
| `Sink<T>`, `Stream<T>` | core library interface types | library names | RFC 0063 |
| `select` | language expression over `match` shape | new `select` keyword | RFC 0063 |
| `Mutex<T>`, `RwLock<T>`, `Atomic*` | core library synchronized types | library names | RFC 0063 |
| `async fn`, `await` | language syntax | reserved tokens activated | RFC 0064 |
| `suspend` | scheduler primitive | existing hard keyword token | RFC 0064 |
| `suspend until` (`until`) | scheduler primitive | `until` is a contextual identifier, not a lexer token | RFC 0064 |
| cancellation token | core library type driven by scope | library name | RFC 0064 |
| interrupt handler `interrupt fn` | language declaration + calling convention | new `interrupt` keyword | RFC 0065 |
| `actor` | removed; expressed as task + channel pattern | reserved token removed | RFC 0063 records removal |

### The single safety thesis

Across every layer, safe ZOM code cannot create a data race. The enforceable
rules are:

- A value crosses a task boundary by move only when it is `Send`; after the
  move the origin cannot name it.
- A shared reference `&T` crosses a task boundary only when `T: Sync`, which is
  equivalent to `&T: Send`. `&mut T` never crosses.
- Mutable sharing exists only through types whose interior synchronization
  makes them `Sync` (`Mutex`, `RwLock`, atomics).
- Interrupt handlers obey the same marker rules for any data they touch and
  additionally may only use lock-free operations in handler context.

### Marker semantics (final)

`Send` and `Sync` are standard markers resolved through the existing marker
authority (RFC 0024), structurally derived: a nominal type implements a marker
iff every field does, with explicit negative implementations
(`impl !Send for T;`, `impl !Sync for T;`) taking precedence. Raw pointers of
either mutability default to neither `Send` nor `Sync` and require an `unsafe`
wrapper to opt in. RFC 0062 owns the exact derivation tables and
the interaction with `Copy`/`Linear`. Conditional marker implementations for
generic containers - the mechanism that makes a synchronized wrapper carry a
marker only when its payload satisfies the required marker - are introduced by
RFC 0062's marker-grammar slice; the marker authority in the current compiler
accepts marker implementations only for concrete self types and rejects type
parameters with `ZOM2101`.

### Structured concurrency (final)

`scope { ... }` introduces a concurrency scope. Every task spawned inside the
scope is joined before the scope expression produces a value. Borrowed
captures are admitted only when the referent's lifetime encloses the scope,
which replaces any need for an unbounded `'static`-style rule. A task failure
triggers cooperative cancellation of sibling tasks by default; `detached` is
the explicit opt-out that transfers lifetime responsibility to the caller.
RFC 0062 owns the dominance and lifetime checks.

### Communication and synchronization (final)

Channels are generic, multi-producer/multi-consumer, and bounded by default
with an explicit unbounded constructor. `send` moves a `Send` value and the
origin loses it; channel closure makes `recv` produce a terminal `Closed`
value. `Sink<T>`/`Stream<T>` are the write-only/read-only capability-narrowing
interfaces. `select` concurrently awaits several receive arms plus an optional
`after` timer arm, selecting one ready arm with fairness to avoid starvation.
`Mutex<T>`/`RwLock<T>` hand out `Linear` guards that release on scope exit with
no manual unlock; `Atomic*` expose the `Relaxed`/`Acquire`/`Release`/`AcqRel`/
`SeqCst` variants of the `core::sync::atomic::MemoryOrdering` enum (named to avoid
colliding with the existing `core::ordering::Ordering`), adopted from the
C++/Rust memory model. RFC 0063 owns the signatures, the ordering contract, and a
single normative futex parking contract that RFCs 0064 and 0065 reference.

### Logical concurrency and scheduling (final)

`async fn` lowers to a typed state machine whose suspension points are
`await`, `suspend`, and blocking channel operations. An M:N work-stealing
scheduler multiplexes async tasks over a fixed set of worker threads backed by
the RFC 0060 task/runtime substrate; physical tasks and async tasks expose the
same join-once handle interface shape. RFC 0060 names the physical handle
`Task<T>`; RFC 0064 models the async notification through its Waker unit and
owns the exact type-name unification when the async slice lands. `blocking`
marks a task that may block a worker so the scheduler can isolate it. Priority
scheduling (`priority(high|low)`) is deferred: no sub-RFC in this pillar
activates the modifier, and neither advisory nor strict priority semantics are
committed by this architecture. Cancellation is cooperative,
observed only at suspension points, and propagated through scope cancellation
tokens. The async RFC owns the state-machine lowering and scheduler design.

### Interrupts and signals (final)

Hardware interrupts use a declared `interrupt fn` whose ZOM body follows the
standard calling convention; the target-specific interrupt entry is confined to a
backend assembly trampoline, so no IR calling-convention attribute is needed.
Handler context is restricted: no heap allocation, no blocking, no ordinary
`Mutex`/channel blocking call, no indirect calls, and no spawning of tasks;
handlers communicate through `Atomic*` state or an event ring. Process-directed
software signals are serialized onto one signal-pump thread that is the ring's
sole producer; bare-metal vectors use the same handler shape behind a different
trampoline but stay unimplemented until a bare-metal target exists. The interrupt
RFC owns the trampoline, pump and registration, context restrictions, and the
memory-barrier rules; this layer is greenfield and has no
current syntax.

### Dependency graph

```mermaid
flowchart TD
  O7[RFC 0007 ownership, borrow, RAII] --> MS[RFC 0062 marker + scope<br/>Send/Sync, structured scope]
  O60[RFC 0060 task spawn/join substrate] --> MS
  MS --> CH[RFC 0063 channel/memory<br/>channel/select/mutex/atomics]
  CH --> AS[RFC 0064 async<br/>async/await, M:N scheduler]
  CH --> IT[RFC 0065 interrupt<br/>interrupt fn, vector, context rules]
  AS --> IT
```

RFC 0060 must land first as the executable runtime base. RFC 0062 is the next
gate because every later layer reasons about cross-boundary safety through
`Send`/`Sync`. RFC 0063 then supplies the atomics, futex parking entries, and
channels that both later layers build on. RFC 0064 depends on RFC 0063 because
its work-stealing scheduler parks workers through the same futex entries and its
`spawn blocking` bridge reports through channels, so the marker, communication,
async, and interrupt layers land in the order 0062, 0063, 0064, 0065. RFC 0065
is scheduled last because handlers communicate through RFC 0063 atomics and
interact with the RFC 0064 scheduler.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| End-state concurrency contract and roadmap | `docs/rfc/0061-*.md`, `docs/rfc/0060-*.md` | `concurrency` |
| Marker derivation and scope lifetime rules | `compiler/checker/**`, `compiler/type/**`, `core/**` | `binder-checker` |
| Task/async/channel/interrupt IR and lowering | `compiler/hir/**`, `compiler/mir/**`, `compiler/lir/**`, `compiler/backend/llvm/**` | `ir-backend` |
| Generic runtime, zc library, ownership facts | `runtime/**` excluding `runtime/**/task*`, `runtime/**/async*`, `runtime/**/actor*`, `runtime/**/channel*`, `runtime/**/scheduler*`; `libraries/zc/**`, `compiler/ownership/**` | `runtime-memory` |
| Task, async, actor, channel, scheduler runtime entries | `runtime/**/task*`, `runtime/**/async*`, `runtime/**/actor*`, `runtime/**/channel*`, `runtime/**/scheduler*` | `concurrency` |
| Spec chapters 14 and 15 and any interrupt chapter | `docs/spec/**`, `docs/design/**` | `spec-audit` |
| Conformance, freestanding integration, parity, gates | `tests/**`, `scripts/**` | `verification` |

This RFC changes no source path directly; the table records where each
follow-on design will act, so required owners match the eventual work.

## Security And Safety Impact

The architecture is explicitly safety-driven: its central invariant is that
safe code cannot express a data race or an interrupt-context deadlock. This
RFC defines the invariant and allocates its enforcement to the marker,
communication, and interrupt sub-RFCs. No unsafe capability is added here;
raw-pointer cross-task use and interrupt atomics remain behind `unsafe`
boundaries specified in the owning sub-RFCs.

## Drawbacks And Risks

- **Up-front design cost.** Pinning the whole model before implementing most of
  it delays later layers, but prevents incompatible marker and syntax choices;
  the cost is repaid because RFC 0060's handle and the marker vocabulary are
  stable across all layers.
- **Scope ambition.** Full M:N scheduling, channels, and interrupts are large;
  the roadmap keeps each independently shippable so the project can stop after
  any layer and still have a coherent, safe subset.
- **Marker authority maturity.** `Send`/`Sync` structural derivation assumes
  the RFC 0024 marker machinery scales beyond `Copy`/`Linear`; RFC 0062
  must prove this before other layers rely on it.
- **Interrupt portability.** Interrupt semantics are inherently target-specific;
  the contract must stay Linux x86-64-focused and avoid claiming portable ISR
  behavior the backend cannot provide.

## Alternatives Considered

- **One monolithic concurrency RFC.** Rejected: it would be too large to review
  and would couple independent layers; the layered roadmap keeps blast radius
  bounded per RFC 0052 granularity rules.
- **Shared-memory concurrency by default with channels optional.** Rejected on
  safety grounds; it makes races representable in safe code and contradicts the
  ownership direction in RFC 0007.
- **First-class actors with a dedicated runtime.** Rejected: task + channel
  expresses actor isolation without a second scheduler, and reserving an
  `actor` keyword for a non-existent runtime would violate the no-dead-keyword
  principle.
- **Fold interrupts into the async scheduler.** Rejected: interrupt context has
  fundamentally different constraints (no allocation, no blocking, reentrancy)
  that an async task cannot satisfy; it needs its own calling convention and
  RFC.

## Compatibility And Rollout

There is no rollout of behavior in this informational RFC. It establishes the
sequence in which sub-RFCs replace current fail-closed behavior: each activated
construct moves from `ZOM4095` rejection to an admitted, verified form while all
not-yet-activated tokens stay reserved and rejected. No source program changes
behavior until the owning sub-RFC lands its implementation. The `actor` token
removal happens in the channel RFC with a spec update, not here.

## Documentation And Teaching Plan

- This RFC becomes the index entry referenced by every concurrency sub-RFC and
  the source of the concurrency section in the language guide.
- Spec chapter 15 is restructured over the roadmap into task, marker/scope,
  communication, and async sections; a new interrupt chapter is added by the
  interrupt RFC.
- A concurrency overview document under `docs/design/` will map each keyword to
  its layer and status, updated as sub-RFCs land.

## Operational Readiness

No runtime or CI change is introduced by this RFC. Operational concerns
(scheduler metrics, freestanding test harnesses, interrupt integration tests)
are carried by the owning sub-RFCs and recorded against their own acceptance
criteria.

## Acceptance Criteria

- The end-state syntax and the keyword-vs-library classification table are
  accepted without contradiction by all required owners and reflected in the
  RFC index.
- Each follow-on sub-RFC cites this document and its layer boundaries match the
  table here, with no construct assigned to two owners.
- The dependency graph is confirmed feasible against the current ownership
  (RFC 0007) and runtime (RFC 0060) prerequisites.
- `python3 scripts/check-rfc.py` passes for this RFC and the README index row
  matches its frontmatter.

## Implementation Plan

1. Accept this roadmap (REVIEW -> ACCEPTED) after owner sign-off.
2. Land RFC 0060 (task substrate) first if not already accepted.
3. Author and land RFC 0062 (marker/scope), proving structural `Send`/`Sync`
   derivation and scope lifetime checks.
4. Author RFC 0063 (channel/select/synchronization and memory model), which
   supplies the atomics and futex parking entries the later layers require.
5. Author RFC 0064 (async/scheduler), then RFC 0065 (interrupt) last, once the
   atomics, memory model, and scheduler it interacts with exist.
6. Update spec chapter 15 and add the interrupt chapter as each layer lands.

## Test Plan

This RFC introduces no code, so it has no build or runtime tests. Its testable
acceptance evidence is structural: `python3 scripts/check-rfc.py` success,
README index synchronization, and cross-references from the sub-RFCs. Each
sub-RFC carries its own build, ztest, lit, freestanding integration, native-run,
and parity test plan.

## Open Questions

- Resolved in RFC 0062: structured scopes use the hard keyword `scope` with a value-bearing `ScopeBlock`; remaining grammar detail is Non-blocking and assigned to follow-up implementation in RFC 0062.
- Resolved in RFC 0063: `select` is a new hard keyword with its own expression grammar reusing the existing `=`/`=>` tokens and `after` is a soft contextual identifier; remaining parser detail is Non-blocking and assigned to follow-up in RFC 0063.
- Resolved in RFC 0065: Linux software signals use a synchronous `rt_sigtimedwait` pump with a standard-ABI handler and no Linux trampoline, while the interrupt calling convention stays only for the deferred bare-metal vector path, which is Non-blocking and assigned to follow-up when a bare-metal target exists.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-14 | DRAFT | Initial end-state architecture and roadmap draft. |
| 2026-11-15 | REVIEW | Review tracker created; routed to the six required owners after subordinate RFCs 0062-0065 were accepted. The subordinate RFCs are ACCEPTED while the foundation RFCs 0060 and 0061 remain in REVIEW, so this review is the pillar-wide gate; the subordinates reference the foundation in future tense and carry no production dependency until RFC 0060 lands. |
| 2026-11-15 | ACCEPTED | All six required owners approved after the focused doc revision: for-in parens, contextual-identifier classification, deferred priority, marker interface wording, Task handle interface shape, ExternCall cross-reference, manifest-aligned impact rows, and the gate note. |
