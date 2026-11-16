---
rfc: 63
title: Channels Select Synchronized Types And Memory Model
type: language
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
approvers: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-11-14
updated: 2026-11-14
area: language
requires: [7, 25, 56, 60, 61, 62]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0063-channels-select-synchronized-memory-model-review.md#discussion-record
decision: docs/rfc/tracking/0063-channels-select-synchronized-memory-model-review.md#decision-record
implementation: TBD
tracking-issue: docs/rfc/tracking/0063-channels-select-synchronized-memory-model-review.md#review-tracker
---

# RFC 0063: Channels Select Synchronized Types And Memory Model

## Summary

This RFC defines the communication and shared-state layer named in the RFC 0061
layer map. It adds bounded channels as core generic types with `Sender<T>`/
`Receiver<T>` handles and `Sink<T>`/`Stream<T>` interfaces, a `select`
expression for fair multi-receive selection, `Mutex<T>`/`RwLock<T>` with
`Linear` scope-exit guards, the `Atomic*` family, and the memory ordering
contract adopted from the C++/Rust abstract machine. It establishes the single
normative futex parking contract that RFCs 0064 and 0065 reference rather than
re-deriving, and a freestanding allocator slice that every heap-based runtime
object in the pillar requires. Blocking is built on futex words defined in this
RFC; RFC 0060 contributes only the LIR `ExternCall` terminator the futex entries
ride on, not the futex runtime entries themselves. Nothing here links libc or
pthread. The `actor` reserved keyword is removed and `channel` is promoted to a
constructor-position keyword. Every shape outside an implemented slice fails
closed with an allocated diagnostic.

## Motivation

RFC 0060 gives physical tasks but no way to communicate or share state, and RFC
0062 supplies the marker boundary but no `Sync` container that may hold mutable
data. Without channels and locks, tasks can only return one value through
`join`, which cannot express pipelines, work distribution, or shared counters.
The LIR `ExternCall` terminator is introduced by RFC 0060 and is a prerequisite,
not an existing artifact; the futex wait/wake runtime entries themselves are
defined in this RFC and call through that terminator. This RFC states all such
dependencies in the future tense. It composes the RFC 0062 marker system,
including the new conditional marker impls, with a freestanding synchronization
runtime following Go for CSP and Rust for shared memory.

## Goals

- Specify a freestanding allocator slice as the hard prerequisite for every heap
  runtime object in the pillar.
- Define one normative futex parking contract (morphing wait loop, word/predicate
  identity, release-before-wake, spurious-wake retry, generation semantics).
- Specify bounded channels with explicit closure, blocking and immediate
  operations, a complete MPMC ring protocol, and `Sink`/`Stream` interfaces.
- Define `select` with only existing tokens, fair ready-arm choice, and a fully
  specified multi-word parking mechanism.
- Define `Mutex`/`RwLock` with `Linear` guards and precise marker impls, and the
  `Atomic*` family with five orderings and exact x86-64 lowering.
- Record removal of the `actor` keyword and promotion of `channel`, with the full
  five-way and ANTLR-gate impact.
- Allocate concrete diagnostic codes for every rejection row.

## Non-Goals

- No async/await or scheduler; blocking here parks an RFC 0060 physical task.
- No cross-process or network channels; local channels may later hide behind the
  same `Sink`/`Stream` interfaces.
- No lock-free data structures beyond the atomic primitives and the channel ring.
- No weak-memory port; the first runtime slice is x86-64, whose TSO is stronger
  than the abstract contract.
- No send-arm `select` in the first slice; receive arms only.

## Prior Art

### Go channels and select

Go proves bounded CSP channels, shared cloneable handles, closure as a terminal
event, and fair multi-way `select`. ZOM adopts bounded channels, closure-driven
terminal receive, and uniform choice over ready arms, while gating all shared
mutable containers behind explicit `Sync` types and carrying a generic `Send`
payload rather than interface boxing.

### Rust Mutex, RwLock, and atomics

Rust proves that a lock owning its data, `Linear` guards, and marker impls such as
`Mutex<T>: Sync iff T: Send` make data races unrepresentable, and that the C++
orderings are the correct atomic abstraction. ZOM adopts the type shape, guard
lifetime, and five orderings. Because panic aborts the process (RFC 0046, and
`runtime/panic.cc` shows unwinding is unsupported), lock poisoning is omitted; if
a future RFC adds unwinding, poisoning or unwind-safe guard drop must be designed
then.

### C++ freestanding atomics

C++11 established relaxed/acquire/release/seq_cst and synchronizes-with edges;
C and Zig provide the same operations without a hosted runtime. ZOM adopts the
contract and emits native locked instructions on x86-64, requiring no libatomic.

### Common defects avoided

1. **Unbounded queue memory growth.** Channels are bounded; a full channel blocks
   or reports `Full`, making backpressure structural.
2. **Manual unlock errors.** Guards are `Linear` and release in drop; there is no
   public `unlock`.
3. **Select starvation and lost wakeups.** Choice is uniform over ready arms, and
   every park goes through the single parking contract.
4. **The underspecified `consume` ordering.** It is excluded; acquire is the
   supported promotion path.

## Guide-Level Explanation

A bounded channel connects producers and consumers. Dropping the last sender
closes it and receivers observe a terminal `Closed`:

```zom
fn pipeline() -> Unit {
  let (tx, rx) = channel::new<i32>(capacity = 8);
  spawn {
    tx.send(1)!!;
    tx.send(2)!!;
  };
  // rx.recv() yields 1, then 2, then Closed once the sender drops.
}
```

`select` waits on several receivers and takes one ready arm using existing match
syntax (`=>`), with an optional timer and a non-blocking arm:

```zom
select {
  item = work.recv() => process(item);
  event = control.recv() => handle(event);
  after(Duration::millis(100)) => onTimeout();
  else => onNothingReady();
}
```

A mutex owns its data and hands out a `Linear` guard:

```zom
let counter = Mutex<i32>::new(0);
{
  let guard = counter.lock();
  guard.write(guard.read() + 1);
}   // guard released on scope exit; no manual unlock
```

## Reference-Level Design

### Slice 0: freestanding allocator

No allocator exists for a `-nostdlib` translation unit; the only allocation path
today is the hosted `operator new` in `zc/core/memory.cc`, and RFC 0060 defines
only mmap-backed stack memory. Channel rings, refcount control blocks, and async
frames all need heap storage, so the pillar starts with an allocator slice:

- Runtime entries `__zom_alloc(size) -> *mut u8` and
  `__zom_free(ptr, size)` in the `__zom_` domain, backed by page-granularity
  mmap/munmap with a fixed-size-class segregated pool so small channel and frame
  allocations do not each take a full page.
- Alignment: every returned block is 16-byte aligned, which covers the largest
  scalar (`AtomicI64`/`AtomicU64`) and every control block; size classes are
  multiples of 16.
- Pool concurrency: each size-class free list is a lock-free Treiber stack whose
  head is a packed `{pointer, tag}` pair updated with a 128-bit double-width CAS
  (`lock cmpxchg16b` on x86-64). A separate `AtomicPtr` plus `AtomicUsize` would not
  be atomic as a pair and would leave an ABA window, and the low bits of a 16-byte
  aligned pointer provide too few tag bits, so the packed double-width CAS is the
  required primitive. Page refill takes a short raw futex lock so contention stays
  off the common free-list path. Per-thread caches are a later optimization, not the
  baseline.
- OOM semantics: mmap failure is not returned as a null allocation that user code
  must handle; the freestanding runtime has no recoverable allocation context, so
  `__zom_alloc` invokes the raw panic path (write then `exit_group`) on failure.
- Reference-counted control blocks use an atomic count whose final decrement is
  followed by an acquire fence before the contained `T` is destroyed and the block
  returned to the pool, so no access can be reordered after the memory is freed.
  The destruction of a non-trivial queued `T` shares the RFC 0007
  drop-elaboration readiness gate imposed on guards; early slices constrain
  channel payloads to trivially-destructible types until drop glue has a producer.
- The allocator is a separate freestanding object with the
  `-ffreestanding -nostdlib -fno-sanitize=all` flags and its own raw panic path,
  matching the RFC 0060 task runtime. Later slices may add a scope arena, but the
  pool allocator is the complete baseline contract.

### Normative futex parking contract

Only RFC 0065 previously described a check-then-wait rule; this contract is the
single definition the channel, scheduler, and event ring all reference. A waiter
parking on a condition uses a morphing loop:

1. Read the predicate state and the current value of the dedicated futex word.
2. Re-evaluate the predicate; if it already holds, return without parking.
3. Call `FUTEX_WAIT_PRIVATE` on that same word, passing the value observed in
   step 1, so the kernel re-compares and refuses to sleep if a wake changed the
   word between the check and the syscall.
4. On `EAGAIN`, `EINTR`, or a spurious wakeup, re-read the word and the predicate
   and loop; the wait never returns success solely because the syscall returned.

A waker must perform its release store that makes the predicate true before the
`FUTEX_WAKE_PRIVATE` on the same word; ordering a wake before the publish is
forbidden. Each parking condition owns a distinct monotonic generation word
rather than a reusable 0/1 flag, because a flag reset in parallel with a post
races; waiters pass the observed generation. The wrap is benign not because of the
kernel comparison alone, but because the morphing loop re-reads the predicate on
every return and 2^32 generation bumps cannot occur inside one preemption window.

The runtime exposes two wait entries because relative and absolute timeouts use
different futex operations:

- `__zom_futex_wait(word, observed) -> i32` wraps `FUTEX_WAIT_PRIVATE` for an
  unbounded park.
- `__zom_futex_wait_until(word, observed, abs_monotonic_ns) -> i32` wraps
  `FUTEX_WAIT_BITSET_PRIVATE` with `FUTEX_BITSET_MATCH_ANY` and a
  `CLOCK_MONOTONIC` absolute timeout; the matching wake uses
  `FUTEX_WAKE_BITSET_PRIVATE`. A plain `FUTEX_WAIT_PRIVATE` timeout is relative and
  would force recomputing the remaining duration on every spurious iteration (the
  distinction is already demonstrated in `zc/core/mutex.cc`), so the absolute
  bitset entry is what `select`'s `after` arm and RFC 0064's `suspend until` use.
  Both entries still follow the same observed-value morphing loop.
- `__zom_futex_wake(word, count) -> i32` wraps `FUTEX_WAKE_PRIVATE` for the
  unbounded words; the bitset waiters use a matching bitset wake.

### Directed parking words

A channel owns two independent 32-bit futex generation words, one for producers
and one for consumers, rather than one shared word. A slot release wakes one
waiter on the consumer word and a free slot wakes one waiter on the producer
word, so wake-one can never release a waiter of the wrong class and stall the
intended one until an unrelated operation. Closure uses wake-all on both words.
Scheduler idle words in RFC 0064 and the event-ring word in RFC 0065 each have a
single waiter class and therefore keep one word.

### Channel construction and handles

`channel` is today a hard keyword token with no production. It is promoted only in
constructor position and desugars to a core constructor. The grammar uses the
canonical `TypeArguments` production name and treats `capacity` as a contextual
identifier with a labeled argument. This is a new call-site production inspired by
struct-literal labels but using `=` rather than the struct field `:` separator, so
no existing token changes:

```
ChannelConstructor ::= 'channel' '::' 'new' TypeArguments? '(' LabeledCapacity ')'
LabeledCapacity    ::= 'capacity' '=' Expression
```

`channel::new<T>(capacity = n)` returns `(Sender<T>, Receiver<T>)`. Both handles
are cloneable refcounted views onto one control block; cloning bumps the atomic
refcount and dropping decrements it. The payload `T` must satisfy `Send` because
values cross a task boundary through the queue.

Marker impls use the RFC 0062 conditional marker mechanism rather than structural
derivation, because the control block holds raw ring pointers:

- `Sender<T>: Send` and `Receiver<T>: Send` iff `T: Send`.
- `Sender<T>: Sync` and `Receiver<T>: Sync` iff `T: Send`; internal mutation is
  synchronized by atomics and the ring protocol.
- The queue cell is not exposed, so a raw `T` never becomes `Sync` by itself.

### MPMC ring protocol

The ring uses two 64-bit monotonic counters, `head` (consumers) and `tail`
(producers); the slot index is the counter masked by `capacity - 1`, so capacity
is a power of two and a 64-bit counter cannot wrap in any realistic run, removing
the ABA risk a 32-bit index would carry. Each slot carries its own 32-bit sequence
word initialized so slot `i` starts at sequence `i`. Two directed 32-bit futex
generation words (one per waiter class, defined above) carry parking.

The per-slot sequence predicates are the bounded Vyukov MPMC contract:

- **Producer reserve/publish:** a producer reads `tail`; slot `tail & (cap-1)` is
  writable only when its sequence equals `tail`. It CAS-advances `tail`, writes
  the cell, then sets the slot sequence to `tail + 1` with a release store, and
  wakes one waiting receiver on the consumer word.
- **Consumer reserve/publish:** a consumer reads `head`; the slot is readable only
  when its sequence equals `head + 1`. It CAS-advances `head`, acquires the cell,
  takes the value, sets the slot sequence to `head + capacity` to release it, and
  wakes one waiting producer on the producer word.
- The reserve step fails and the caller parks when the sequence predicate does not
  hold (ring full for a producer, empty for a consumer), following the parking
  contract on the corresponding directed word.
- Queued items are always drained before a `Closed` result is returned: the
  receiver predicate checks "item available" ahead of "closed and empty", so
  closure never discards an enqueued value.
- All multi-producer and multi-consumer coordination is therefore CAS on 64-bit
  counters plus per-slot sequence release/acquire; no lock is taken.

### Closure edges and blocked-waiter wake-up

Both endpoint drops are terminal edges, not only sender drop:

- When the last `Sender<T>` drops, the control block sets a closed flag with a
  release store and wakes all receivers; a parked receiver's morphing loop then
  observes closed and returns `Closed`, and any later `recv` returns `Closed`
  immediately.
- Symmetrically, when the last `Receiver<T>` drops, the block sets the flag and
  wakes all producers; a blocked sender wakes and a `send` raises
  `ZOM4145 ChannelClosedSend` instead of sleeping forever.
- The closed check and enqueue/dequeue are serialized by the same ring protocol,
  so a send racing the last receiver drop is either enqueued (then unreachable and
  drained at control-block destruction) or rejected, never corrupted.

### Channel operations

| Operation | Signature shape | Behavior |
|---|---|---|
| `send` | `fn send(self: &Sender<T>, value: T) raises ChannelClosed -> Unit` | blocks while full; raises on closed |
| `trySend` | `fn trySend(self: &Sender<T>, value: T) -> OneOf<Unit, Full, Closed>` | immediate |
| `recv` | `fn recv(self: &Receiver<T>) -> OneOf<T, Closed>` | blocks until an item or closure |
| `tryRecv` | `fn tryRecv(self: &Receiver<T>) -> OneOf<T, Empty, Closed>` | immediate |
| `close` | `fn close(self: &Sender<T>) -> Unit` | idempotent early close |

The blocking `send` carries an explicit `raises` clause, resolving the earlier
signature contradiction; `trySend`/`tryRecv` return `OneOf` and do not raise.
`Closed` from `recv` is a normal terminal value, not an exception, because drain
loops expect it.

### Sink and Stream interfaces

```zom
export interface Sink<T> {
  fn send(self: &Self, value: T) raises ChannelClosed -> Unit;
  fn trySend(self: &Self, value: T) -> OneOf<Unit, Full, Closed>;
  fn close(self: &Self) -> Unit;
}

export interface Stream<T> {
  fn recv(self: &Self) -> OneOf<T, Closed>;
  fn tryRecv(self: &Self) -> OneOf<T, Empty, Closed>;
}
```

`Sender<T>` implements `Sink<T>` and `Receiver<T>` implements `Stream<T>`. A later
network transport can implement the same interfaces without touching callers.

### The select expression and multi-word parking

`select` is a new hard keyword (zero identifier collisions in the corpus). The arm
syntax reuses the existing match `=>` separator and ordinary `=` binding, so no
new `:=` or arrow token is introduced. `after` is a soft contextual identifier
resolved with a gated predicate, because `after` is already used as an identifier
in an accepted test; this follows the `until`/`detached`/`blocking` soft-keyword
convention and requires complementary PATTERN-002 predicates against a binding arm.

```
SelectExpression ::= 'select' '{' SelectArm* SelectAfter? SelectElse? '}'
SelectArm        ::= Pattern '=' StreamRecv '=>' Expression ';'
StreamRecv       ::= ReceiverExpression '.' 'recv' '(' ')'
SelectAfter      ::= 'after' '(' DurationExpression ')' '=>' Expression ';'
SelectElse       ::= 'else' '=>' Expression ';'
```

The grammar permits zero arms but the checker requires at least one receive arm
(a zero-arm select is `ZOM4150`); send arms are rejected with `ZOM4151` until a
later slice. Because one futex waits on one word, selection cannot poll a single
address. The runtime registers the selecting task on each channel's intrusive
waiter list. A waiter node has an explicit state machine
(`registered -> claimed -> unlinked -> freed`) plus a per-node completion word, so
a sender traversing a wait set can never touch a node the selector is reclaiming,
and the reclaim handshake is fully specified rather than implied:

1. The selector enqueues a heap-allocated (allocator Slice 0, not stack) waiter
  node in `registered` state onto every arm channel's wait set under the channel
  lock-free protocol, recording a shared selection generation and initializing the
  node's completion word to zero. Node memory is owned by the selector.
2. If any arm is ready during registration it is chosen; otherwise the task parks
  on the selector's own generation word. A send or closure on any participating
  channel CAS-claims one node (`registered -> claimed`), writes the result payload
  reference, sets the node's completion word with a release store and wakes the
  selector generation word once; a claimed node is not claimed twice.
3. On wake the selector walks every arm and detaches its nodes with an explicit
  ack-before-free protocol: for each node it CAS-transitions the state to
  `unlinked`, and a sender that already holds a `claimed` node finishes by
  observing `unlinked` before dropping its reference. The selector then waits on
  the claimed node's completion word through the morphing loop until the claim's
  release store is observed, guaranteeing no sender still dereferences the node.
  Only when every node is observed `unlinked` and every in-flight claim has
  completed does the selector free the nodes (state `freed`) and re-check all arms,
  choosing one ready arm. `after` uses a `CLOCK_MONOTONIC` absolute deadline
  through `__zom_futex_wait_until`, re-armed across rotations so spurious wakes
  re-evaluate the remaining time rather than a relative timeout that drifts.
4. Choice among the ready arms is uniform random via a Lemire bounded-uniform
  sample over the ready count; the selection RNG is an injectable pure function so
  the distribution is testable deterministically. A zero-duration `after` joins the
  ready set only when no receive arm is ready, making it equivalent to `else` for
  selection while retaining the timer spelling; an `after(0)` arm and an `else`
  arm in the same select is rejected by the checker because the two would be
  indistinguishable.
5. `select` is an expression whose type is the common type of all arm bodies. It
  lowers to ordinary CFG blocks (a `tryRecv` sequence plus one `ExternCall` to the
  runtime selection helper); randomness stays inside the runtime extern, so HIR
  gains no nondeterministic node.

### Mutex and RwLock

```zom
export struct Mutex<T> { /* futex generation word and protected cell */ }
export struct RwLock<T> { /* reader count, writer word, cell */ }
```

- `Mutex<T>::new(value)`, `lock() -> MutexGuard<T>`, `tryLock() -> Maybe<MutexGuard<T>>`;
  `RwLock<T>::read() -> ReadGuard<T>`, `write() -> WriteGuard<T>`, with `tryRead`/
  `tryWrite`.
- Guards are `Linear`, cannot be copied, and release the lock in scope-exit drop
  glue; there is no public `unlock`. Because non-trivial drop glue and
  `MirDeinitialize` have no producer today, the mutex slice is gated on the RFC
  0007 drop-elaboration readiness point, and until then a guard is held by an HIR/
  MIR dominance backstop exactly as RFC 0060 handles an un-joined `Task`.
- Marker impls are conditional: `Mutex<T>: Send` and `Mutex<T>: Sync` iff
  `T: Send`, likewise for `RwLock<T>`. Guards are `!Send` and `!Sync`; moving one
  across a task is `ZOM4148`, and an escaped or un-dropped guard is `ZOM4147`.
- `RwLock` is writer-preferring: when a writer is queued, new readers block, which
  prevents writer starvation; the 32-bit reader count saturates to a fail-closed
  diagnostic rather than wrapping.

### Atomics, orderings, and exact lowering

The memory ordering enum is named `MemoryOrdering` and lives at
`core::sync::atomic::MemoryOrdering`, because `core::ordering::Ordering`
(`Less`/`Equal`/`Greater`) already exists and the prelude must not re-export a
clashing name. Enum variants use the language's `::` accessor and comma-separated
bodies:

```zom
export enum MemoryOrdering { Relaxed, Acquire, Release, AcqRel, SeqCst, }
export struct AtomicI32;   // AtomicI64, AtomicU32, AtomicU64, AtomicUsize, AtomicBool, AtomicPtr<T>
```

`AtomicU32` is included because the futex words and the RFC 0065 event-ring
generation word are 32-bit; the integer family covers the platform's fixed-width
scalars. Operations: `load`, `store`, `swap`,
`compareExchange(expected, desired, success, failure)`, and
`fetchAdd`/`fetchSub`/`fetchAnd`/`fetchOr`/`fetchXor`; `AtomicBool` adds logical
fetch helpers and `AtomicPtr<T>` supports load/store/swap/compareExchange. An
ordering incompatible with an operation (for example `Acquire` on a store) is
`ZOM4149 AtomicOrderingInvalid`.

The happens-before contract: `Relaxed` gives only atomicity and per-variable
modification order; a release store observed by an acquire load forms a
synchronizes-with edge so all prior writes happen-before later reads; `AcqRel`
combines both on read-modify-write; `SeqCst` additionally gives one global total
order. A data race on non-atomic memory where one task writes is undefined
behavior and is unreachable in safe code because only the explicitly `Sync`
interior-mutability types permit shared mutation.

Exact x86-64 lowering (the verifier checks op/ordering compatibility, not the
source's choice of ordering):

| Operation | x86-64 |
|---|---|
| Acquire load / Release store / AcqRel RMW base | plain `mov` under TSO for load/store; RMW still locked |
| Relaxed any | plain `mov` / locked RMW |
| SeqCst load | plain `mov` |
| SeqCst store | `xchg` (locked) or `mov` + `mfence`; a plain `mov` is illegal because store-buffer store-load reordering breaks the global order (Dekker) |
| SeqCst / AcqRel RMW | `lock xadd`, `lock cmpxchg`, locked bit ops |
| Fence | `mfence` |

These need new LIR statement kinds `AtomicLoad`, `AtomicStore`, `AtomicRmw`,
`AtomicCompareExchange`, and `Fence`, each carrying a `MemoryOrdering`, added to
the `Statement` OneOf and its factories, with matching MIR rvalues and
`encodeRvalue` codec entries, LLVM `AtomicRMWInst`/`AtomicCmpXchgInst`/
`FenceInst` emission (the translator today hard-codes non-volatile plain
accesses), and new `LirVerificationFaultKind` tags for ordering legality,
op/ordering compatibility, and pointer carrier. `AtomicCompareExchange` produces
a dual result (the observed old value and a success boolean), represented as a
two-field aggregate destination rather than the single-destination statement
shape, with an explicit verifier check for that pair. `Fence` has no destination
and follows the existing no-result statement precedent. The emitted instructions
are asserted by an object-level test that adds a disassembly (`objdump -d`) mode
to the existing object-emission driver, which today only dumps `.rodata`; lit is
not used to check machine instructions.

### IR and runtime prerequisites

The futex, selection, and allocator calls use the RFC 0060 LIR `ExternCall`
terminator (tag `0x0c`), including its new LLVM extern-declaration path, because
the translator currently emits only definitions; this is a hard prerequisite and
each `__zom_` symbol is carried on the terminator and lazily declared. The new
runtime symbols are added to the ascending required-symbol list and the `zomc`
runtime records, both currently empty. No second call mechanism is introduced.

### Keyword changes and the full actor removal

- `channel` stays a hard keyword but gains the constructor production above.
- `select` is added as a hard keyword; `after` is added as a soft contextual
  identifier, not a reserved word.
- `actor` is removed. The checklist must cover every reference or the ANTLR
  grammar gate fails to compile: `ast/kinds.h`, the lexer keyword table and
  `token.cc` static reverse lookup, `parser-helpers.cc` reserved classifier,
  `ZomParser.g4` `pathSegment` enumeration and the combined reserved alternative
  (which must be split when channel is promoted), lexical chapter 02, reserved
  syntax chapter 05, spec chapter 15, and the tests `actor_reject_neg_06`,
  `reserved_8_groups_neg_04`, and the lexer/token unit tests. The actor rejection
  fixture is converted to a positive test treating `actor` as an ordinary
  identifier.
- Promoting `channel` to a constructor changes `channel_reject_neg_07` (the
  three-file fixture whose source is `channel C<i32>` and whose current
  expectation is `ZOM2025`/`ZOM2076`): the old rejected spelling is removed, the
  fixture is replaced by constructor-positive and malformed-constructor cases,
  and its parity key is one of the enumerated flips below.
- New `SyntaxKind` values go at the node-range boundary through `gen_ast.py` and
  new keywords inside `FirstKeyword..LastKeyword`.

### Fail-close matrix

| Shape | Behavior before its slice | Code |
|---|---|---|
| `channel::new` constructor | parser/type rejection | ZOM4152 |
| Blocking channel native lowering before runtime | capability rejection | ZOM4169 |
| Non-`Send` payload `T` | marker rejection | ZOM4146 |
| `send` on a closed channel | raises | ZOM4145 |
| `select` with zero receive arms | checker rejection | ZOM4150 |
| Send-arm `select` | rejected | ZOM4151 |
| Guard escaping its scope | rejected | ZOM4147 |
| Guard crossing a task (`!Send`) | rejected | ZOM4148 |
| Invalid atomic ordering for the op | rejected | ZOM4149 |
| `actor` source after removal | ordinary identifier diagnostics | n/a |

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| `select`/`channel`/`after` lexer, grammar, parser, AST and actor removal | `compiler/lexer/**`, `compiler/parser/**`, `compiler/ast/**`, g4 files | `lexer-parser` |
| Generic channel/lock/atomic typing, conditional markers, orderings | `compiler/checker/**`, `compiler/type/**`, `compiler/binder/**` | `binder-checker` |
| Core channel, sink/stream, lock, atomic, allocator definitions | `core/src/core/**`, `core/**` | `runtime-memory` |
| Atomic and select/channel IR nodes, verifiers, ExternCall reuse | `compiler/hir/**`, `compiler/mir/**`, `compiler/lir/**`, `compiler/ir/**`, `compiler/backend/llvm/**` | `ir-backend` |
| Freestanding allocator, futex parking, ring, locks, runtime symbols | `runtime/**`, `compiler/ir/link/**`, `utils/zomc/**` | `concurrency` |
| Diagnostics | `compiler/diagnostics/defs/diagnostics-checker.def`, projectors | `concurrency` |
| Five-way spec alignment across ch02/03/04/05/15/17 | `docs/spec/**` | `spec-audit` |
| Native, soak, object-symbol, parity coverage | `tests/**`, `scripts/**` | `verification` |

## Security And Safety Impact

This is the second half of the data-race barrier after RFC 0062. Shared mutable
state is reachable only through the explicitly `Sync` containers, channel contents
move rather than alias, and the parking contract plus 64-bit ring counters remove
lost-wakeup and ABA windows. The unsafe surface is the allocator, ring protocol,
and `AtomicPtr`, all freestanding and auditable. Bounded capacity bounds memory
under backpressure. Ordering soundness is enforced by the checker and the LIR
op/ordering verifier, and the exact machine instructions are object-tested.

## Drawbacks And Risks

- **Protocol complexity.** The MPMC ring, waiter registration, and closure edges
  are subtle; the SPSC bounded channel and the parking contract land and are
  native-verified before MPMC expansion.
- **Drop-glue dependency.** `Linear` guards cannot work before RFC 0007 drop
  elaboration; the slice order treats it as a readiness gate and uses a dominance
  backstop meanwhile.
- **Soft-keyword `after`.** It needs careful PATTERN-002 predicates, but the
  alternative hard keyword breaks an accepted identifier, which is worse.
- **Weak-memory ports.** The abstract orderings are weaker than x86-64 TSO; an ARM/
  RISC-V port must validate emission and is tracked separately.

## Alternatives Considered

- **Unbounded channels only.** Rejected: a stalled consumer would grow memory
  without limit; an explicit unbounded constructor may be added later behind the
  same bounded default, aligning with RFC 0061.
- **mpsc only.** Rejected for the end state because fan-in needs multiple
  consumers; the first internal slice may still run SPSC.
- **A new `:=` token for select.** Rejected: reusing match `=`/`=>` needs no new
  lexer token and follows the dominant clause convention.
- **Manual unlock or `consume` ordering.** Both rejected: the first removes the
  ownership guarantee, the second is underspecified across toolchains.

## Compatibility And Rollout

No working source uses these constructs: `channel`/`actor` are reserved with no
production and `select` is not a keyword. Removing `actor` only relaxes rejection
because a program using the identifier already fails to parse. Rollout is
slice-gated (allocator, atomics, futex, SPSC, MPMC/interfaces, select, locks,
keyword cleanup), and rollback restores the reserved classifier with no persisted
format migration beyond rebuilt codec frames.

## Documentation And Teaching Plan

- Rewrite chapter 15 and the lexical/grammar chapters only as each slice ships an
  accepting parser path, preserving the no-unaccepted-form rule; add the `MemoryOrdering`
  and atomic sections to chapter 03 and remove the drifting generic `Atomic<T>` text.
- Provide a communication-versus-shared-state guide and an ordering table with
  concrete release/acquire examples.

## Operational Readiness

The allocator and synchronization objects are freestanding with no hosted service
or extra worker threads beyond RFC 0060 tasks. Contention and pool behavior are
measured by repeated native fixtures with fixed task and iteration counts under
the sanitizer build, through the existing performance gate.

## Acceptance Criteria

- The allocator and a bounded SPSC channel pass values between two native tasks and
  report `Closed` after sender drop, with a deterministic exit code; MPMC fan-in/
  fan-out gives exact totals.
- `select` covers every pure path (all-ready, none-ready with timeout, none-ready
  with else) deterministically, and the injectable RNG ztest proves the bounded
  uniform distribution.
- A mutex counter incremented from fixed task counts yields the exact total;
  guards escaping scope or crossing tasks fail with ZOM4147/ZOM4148.
- Atomic operations lower to the documented instructions, asserted by an objdump
  object test, and invalid orderings fail with ZOM4149.
- A product symbol-table test proves the linked runtime has no pthread/libc
  symbols, and `actor` is gone from every gated artifact with its fixture flipped.
- Every fail-close row has a compile-fail fixture with its ZOM code and no internal
  incident; parity with `--jobs 16` shows only the named intended flips plus new
  keys; `check-rfc.py` passes.

## Implementation Plan

1. Slice 0 freestanding allocator and refcount protocol.
2. `MemoryOrdering`, `Atomic*` typing, LIR atomic nodes and LLVM lowering, ordering
   verifier and object-instruction test.
3. Futex entries and the normative parking contract.
4. SPSC bounded channel: ring, handles, marker impls, closure edges, native fixture.
5. MPMC ring, cloneable refcount handles, `Sink`/`Stream`, fan-in/fan-out.
6. `select`: soft keyword, grammar, waiter registration, injectable RNG, timer.
7. `Mutex`/`RwLock` behind the drop-elaboration gate, guards, contention fixtures.
8. Actor removal, channel promotion, five-way spec updates, parity, review.

## Test Plan

- Build: sanitizer build clean; freestanding objects compile with the stated flags
  and the new symbol-table test confirms no libc/pthread on the link line.
- Unit: ztests for allocator classes, ring full/empty/wrap, refcount final-decref
  fence, closure edges, guard release, ordering validation, and the RNG pure function.
- Lit: one FileCheck per ZOM4145-ZOM4152 and ZOM4169, each asserting the exact
  concrete code (for example `CHECK: Error [ZOM4149]:`, never a `ZOM41xx` literal
  wildcard) plus `CHECK-NOT: internal compiler error`, plus the actor-identifier
  positive fixture.
- Conformance: producer/consumer, fan-in/out, mutex counter, CAS retry, and a
  negative per matrix row.
- Native/object: deterministic repeated runs with fixed task/iteration counts and
  exact totals; the three select pure paths; an objdump `-d` atomic-instruction
  check; a process-death CTest registered in the privileged lane
  (`ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS`, labels
  `integration;package;linux;privileged;release`, TIMEOUT 180) for a deliberately
  corrupted futex word.
- Soak: N=1024 channel operations across W=4 workers, R=100 repetitions, fixed
  seed, exact completion count N and zero hangs, run as a background CTest with
  TIMEOUT 600; no sanitizer claim for the `-fno-sanitize=all` runtime, whose
  evidence is the deterministic tests plus audit. Soak/ring contention is measured
  by this new soak CTest, not the incremental-query or package-resolver perf
  harnesses, which cannot observe freestanding runtime contention.
- Diagnostic landing: each `DIAG` is added, emitted, and asserted in the same
  slice; codes reserved ahead of their emitter are listed in
  `tests/coverage/diagnostic-reservations.json` with this tracker.
- Parity: `--jobs 16`, reviewed diff limited to new keys plus the two enumerated
  retained flips `15-concurrency/actor_reject_neg_06` and
  `channel_reject_neg_07`; any other retained-key change fails review.

## Open Questions

- Send-arm selection timing (now or with a later backpressure use case): Non-blocking and assigned to follow-up; the grammar extension is backward compatible.
- Selector registration structure (intrusive waiter list vs per-channel small array): Non-blocking and assigned to follow-up; both satisfy the parking contract.
- Scope-arena allocation as a later optimization over the pool allocator: Non-blocking and assigned to follow-up; the pool is the complete baseline.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-14 | DRAFT | Initial channels, select, synchronized types, and memory model draft. |
| 2026-11-14 | REVIEW | Review tracker created; routed to the seven required owners. |
| 2026-11-14 | ACCEPTED | Three review rounds; all seven owners approved after the full rewrite, the normative futex parking contract, MPMC ring protocol, and diagnostic code split. Gated on RFC 0062 conditional marker impls and the Slice 0 allocator. |
