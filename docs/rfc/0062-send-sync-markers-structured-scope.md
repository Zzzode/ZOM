---
rfc: 62
title: Send Sync Markers And Structured Concurrency Scope
type: language
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
approvers: [lexer-parser, binder-checker, concurrency, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-11-14
updated: 2026-11-23
area: language
requires: [7, 24, 60, 61]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0062-send-sync-markers-structured-scope-review.md#discussion-record
decision: docs/rfc/tracking/0062-send-sync-markers-structured-scope-review.md#decision-record
implementation: docs/rfc/tracking/0062-send-sync-markers-structured-scope-review.md#implementation-tracker
tracking-issue: docs/rfc/tracking/0062-send-sync-markers-structured-scope-review.md#review-tracker
---

# RFC 0062: Send Sync Markers And Structured Concurrency Scope

## Summary

This RFC adds the two concurrency safety markers `Send` and `Sync` and the
structured `scope` expression. `Send` governs moving a value across a task
boundary; `Sync` governs sharing a reference across tasks. The marker proof
engine, named-marker authority, recursive subtree proof, negative-impl
precedence, canonical codec, and produce/verify pipeline already exist and
drive `Copy`; this RFC extends that machinery to four markers, which is a
bounded but non-mechanical change because the current authority, source
template, and proof input are hard-wired to two roles. It also introduces
generic conditional marker impls, which RFC 0063 requires for its synchronized
containers and which the current fact system cannot yet express. The `scope`
expression joins every child task before it completes, making checked borrowed
captures possible against a concrete scope extent rather than a global static
bound. Borrowed capture is conservatively rejected until checker-visible region
facts exist. This is the safety gate every later concurrency layer builds on.

## Motivation

RFC 0060 admits only non-capturing integer callables through a narrow
type-shape whitelist because no cross-task marker proof exists. That whitelist
cannot scale: channels move owned values, scopes borrow enclosing locals, and
synchronized containers share references. The marker machinery resolves markers
by name and derives them per component, so the engine is reusable; however the
surrounding authority and template code is hard-wired to `Copy`/`Linear`, and
the conditional generic impls that interior-synchronized types need have no
representation today. This RFC names both the reusable core and the exact new
work, rather than implying the extension is automatic.

## Goals

- Add `Send`/`Sync` as named markers in `core::marker` with the equivalence
  `T: Sync` iff `&T: Send`, constructed from a single policy source.
- Extend the marker authority from two roles to four with the enumerated
  hard-coded sites that must change.
- Add generic conditional marker impls with a constrained fact shape and
  coherence checking.
- Define how heap containers and function values obtain markers (explicit
  unsafe positive impls and a capture-based function rule), since structural
  derivation alone cannot cover them.
- Introduce `scope` with join-before-exit, a conservative borrowed-capture
  rule, and a precise checker/builder/verifier division of responsibility.
- Replace RFC 0060's integer whitelist with marker-based admission without
  weakening fail-closure, and allocate concrete diagnostic codes.
- Adjudicate the existing speculative `Sendable`/`Shared` marker vocabulary in
  the spec so two marker names never coexist.

## Non-Goals

- No channels, `select`, mutexes, or atomics; those are RFC 0063, which consumes
  the conditional marker impls defined here.
- No async/await or scheduler; `scope` works over RFC 0060 physical tasks.
- No interrupt context rules beyond the marker defaults; RFC 0065 owns them.
- No checker-visible region/borrow fact implementation; that remains inside
  RFC 0007. This RFC consumes it when present and rejects otherwise.
- No change to the meaning of `Copy` or `Linear`.

## Prior Art

### Rust Send and Sync auto traits

Rust's marker traits are the canonical, production-proven design: composition
over fields, `unsafe impl` opt-in for primitive wrappers, negative reasoning
for raw pointers, the `T: Sync` iff `&T: Send` equivalence, and the rule that
`Vec<T>: Send/Sync` comes from an explicit unsafe impl rather than structural
derivation because its heap representation holds a raw pointer. ZOM adopts all
of these, including the explicit-impl requirement for containers.

### Swift structured concurrency task groups

Swift child tasks are bound to a scope and cannot outlive it, which makes
borrowed captures safe against a concrete scope lifetime. ZOM adopts the
join-before-exit guarantee and defers failure propagation to its cancellation
RFC (0064), keeping the first scope slice limited to join semantics.

### Common defects avoided

1. **Raw pointers crossing tasks.** Both raw pointer mutabilities default to
   neither marker, closing the hole a pure `Copy` proof would open because the
   current `Copy` policy admits both mutabilities.
2. **Dangling borrowed captures.** Until region facts exist, borrowed captures
   are rejected rather than admitted against a lifetime the checker cannot see.
3. **Un-joined leaked tasks.** Join exhaustiveness is a checker `Linear`
   obligation fact, so omission is a compile error, and dynamic fan-out is
   handled by an explicit scope task registry rather than assumed static.
4. **Two marker vocabularies.** The speculative spec names are adjudicated and
   removed in the same change that introduces `Send`/`Sync`.

## Guide-Level Explanation

Owned values move into a task when their type is `Send`:

```zom
struct Document { id: i32, body: Array<u8> }   // all fields Send => Document: Send

fn entry() -> Unit {
  let doc = load();
  spawn { archive(doc); };   // doc moves; later use of doc is a compile error
}
```

A type that must not cross tasks opts out with a negative impl, and a wrapper
around a raw pointer opts in deliberately with an unsafe positive impl, which
the parser already accepts and `ZOM4091` already constrains:

```zom
struct ThreadLocal { slot: *mut u8 }
impl !Send for ThreadLocal;
impl !Sync for ThreadLocal;

struct AudioBuffer { ptr: *mut f32 }
unsafe impl Send for AudioBuffer;   // existing unsafe marker impl spelling
```

Inside a scope, a shared borrow is admitted only when the checker can prove the
referent outlives the scope; otherwise the program is told to move the value:

```zom
fn total(left: i32, right: i32) -> i32 {
  return scope {
    let a = spawn double(left);
    let b = spawn double(right);
    a.join() + b.join()
  };
}
```

## Reference-Level Design

### Marker definitions and the real authority extension

Two marker interfaces join `core/src/core/marker.zom`, discovered by name like
`Copy`/`Linear`:

```zom
export interface Send {}
export interface Sync {}
```

The claim that this is a mechanical configuration addition is false. The
extension must change at least five hard-wired sites:

1. `CoreSemanticRole` currently enumerates only `Copy`/`Linear`
   (`compiler/source/core-distribution.h`); it gains `Send`/`Sync` roles, which
   changes the canonical source-distribution codec.
2. `CoreStandardMarkerPolicyTemplate::from` rejects any template that is not a
   single `Copy` entry (`core-distribution.cc`); the single-entry guard is
   relaxed to admit the new policies.
3. `buildMarkerPolicyConfiguration` rejects non-`Copy` roles and its
   cross-marker reference rule maps only `Linear`
   (`marker-authority.cc`); it is generalized so the `Send` policy can reference
   the `Sync` definition key for the shared-reference rule.
4. `VerifiedCoreStandardMarkerAuthority` is a sealed two-marker type with a
   fixed `from()` and only `copy()`/`linear()` accessors; it becomes a keyed
   container over the four definition ids.
5. `MarkerProofInput::from` hard-extracts the copy/linear ids and the body
   checker calls proof only for `Copy`; proof input iterates all standard
   markers and the call sites prove each obligation.

No new authority type is introduced, but the existing one is generalized; the
"No new authority type" phrasing is removed because it obscured this work.

### Semantics and the single-source equivalence

- `T: Send`: a value may be moved across a task boundary; after the move the
  origin cannot name it.
- `T: Sync`: a shared reference `&T` may cross a task boundary. The `Sync`
  shared-reference rule is constructed from the `Send` policy as a single source
  of truth, and a ztest asserts the equivalence over the primitive/reference/
  raw-pointer matrix in both directions, so a configuration typo cannot silently
  break `T: Sync` iff `&T: Send`.
- `&mut T` is never `Send`/`Sync` across tasks regardless of pointee.
- Negative impls take precedence over derivation through the existing
  `Polarity::Negative` path, which already returns before structural proof.

### Default marker table and what structural derivation cannot cover

| Type shape | Send | Sync | How established |
|---|---|---|---|
| Integer/bool/float primitives | yes | yes | structural over no components |
| Shared reference `&T` | iff `T: Sync` | iff `T: Sync` | cross-marker reference rule |
| Exclusive reference `&mut T` | no | no | empty reference rule |
| Raw pointer `*const T` / `*mut T` | no | no | empty raw-pointer mutability set |
| Tuple / fixed array / nominal struct / enum | component-wise | component-wise | recursive `structural()` over its five existing subjects |
| `Array<T>` / slice | iff `T: Send` | iff `T: Sync` | explicit unsafe positive impl, not structural |
| Non-capturing function/closure value | yes | yes | new function rule over capture facts |
| Capturing closure | per captures | no | capture conjunction, see below |

The structural proof's subject enum has only Tuple, Object, FixedArray,
NominalStruct, and NominalEnum; dynamic arrays, slices, and function types fall
through to unsatisfied. This is correct, not a limitation to paper over:

- A heap `Array<T>` necessarily stores a raw pointer, so naive structural
  derivation would always yield `!Send`. Its markers are granted by an explicit
  `unsafe impl Send`/`Sync` in core conditioned on `T`, exactly as Rust does for
  `Vec`. The empty raw-pointer default is therefore preserved for user types.
- A new function/closure structural arm inspects the existing
  `CheckedCaptureFact` (which already carries the capture modes). The rule is
  mode-sensitive rather than a blanket `T: Send` test: a non-capturing function
  is `Send + Sync`; for a capturing closure, a by-value/move capture requires the
  captured type to be `Send`, a shared-reference capture requires the pointee to
  be `Sync` (evaluated through the policy's existing `referenceRules`), and an
  exclusive `&mut` capture is rejected outright. A capturing closure is never
  `Sync`. Until that arm lands, function values stay fail-closed and are removed
  from the admitted slice.

### Interior mutability invariant

Structural `Sync` derivation is sound only while no field can be mutated through
a shared reference. ZOM currently has no interior mutability, so the rule holds.
This RFC states the invariant explicitly: a type that mutates through `&T` is
not structurally `Sync` and must carry an explicit negative or conditioned
positive impl. RFC 0063's `Mutex`/`RwLock`/atomics are the only permitted
interior-mutability containers, and each gets an explicit marker impl; this is a
mandatory gate on any future interior-mutability type (the role of Rust's
`UnsafeCell: !Sync`).

### Generic conditional marker impls

The current marker impl builder passes an empty generic parameter list and
`MarkerFact` carries no constraint, so `impl<T: Send> Send for Foo<T>` cannot be
expressed. RFC 0063 depends on it. This RFC adds:

- Grammar widening of the marker impl rest to accept type parameters and a
  where clause, reusing the ordinary `ImplHead` generic/where shape that already
  exists for behavior impls.
- A constrained `MarkerFact` shape reusing `CanonicalConstraint::MarkerConstraint`
  rather than inventing a new constraint algebra, with its canonical codec and
  verifier.
- Coherence: the existing `CoherenceVerifier` already checks overlap for
  ordinary impls; conditional marker overlap is checked as a first-order
  extension. The negative precedence rule is scoped precisely: a negative impl
  beats structural derivation during proof resolution, but two explicit impls
  (including a negative and a conditional positive whose instantiations overlap)
  are a coherence conflict error, not a silent "negative always wins". This
  matches the current `markerConflictFailure` behavior rather than weakening it.

### The scope expression

`scope` is a new hard keyword (the corpus contains no `scope` identifier, so the
reservation cost is zero, confirmed by a conformance sweep recorded in the test
plan). Because a scope produces a value, its block is a value-bearing block, not
the statement-only `BlockStatement`:

```
ScopeExpression ::= 'scope' ScopeBlock
ScopeBlock      ::= '{' StatementList? Expression? '}'
```

This mirrors the existing `SpawnBlockStatement` shape, which already permits a
trailing expression, and is registered in grammar reference chapter 17.

Semantics:

1. Every `spawn` textually inside the block registers a child task of the
   nearest enclosing scope; nested scopes nest.
2. The scope cannot produce a value until all children complete.
3. **Dynamic fan-out and Linear reconciliation.** Join exhaustiveness cannot
   rely on enumerating named handles because tasks spawned in a loop or collected
   into an array have no static handle set. A scope owns a runtime task registry
   that holds the strong reference to each child task. The user-visible
   `Task<T>` is a view onto that registered task, not a second owner, so
   registering does not double-consume the `Linear` handle: the spawn moves the
   strong reference into the registry and the local name remains a non-owning
   view valid until scope exit. Each registry entry is a state machine with
   states `registered` and `consumed`. An explicit `join()` on a view transitions
   its entry to `consumed` and yields the result; scope exit then walks the list
   in reverse spawn order and joins only entries still in `registered`, skipping
   consumed ones. A temporary handle produced inside a loop body is moved into
   the registry at the semicolon, so its intrusive node is owned by the registry
   and never dangles. `ZOM4157 ScopeChildNotJoined` fires at compile time when a
   handle escapes the scope without entering the registry (for example it is
   returned or stored outside), because such a task has no owner that can join
   it; a correctly registered task never triggers it because exit joins the full
   set. This is an explicit runtime/object addition, not a pure HIR
   transformation. The first slice admits statically named handles registered and
   joined as above and drains unregistered dynamic fan-out with `ZOM4156` until
   the registry's loop-collection path lands.
4. **Borrowed captures.** The checker today has no lifetime/borrow fact group;
   the existing `LoanFact` is a MIR-layer artifact keyed on MIR points, and
   consuming MIR facts in the checker would violate the pipeline contract.
   Therefore borrowed captures are conservatively rejected (`ZOM4154`) until
   RFC 0007 publishes checker-visible region facts; the lifetime-encloses-scope
   check then activates with no grammar change. Move captures are unaffected.
5. **Failure behavior is split across slices.** This slice guarantees only
   join-before-exit. A child panic aborts the whole process under the RFC 0046
   abort invariant (there is no unwinding and no error union on the integer
   `Task<T>` yet), so no scope-level error can be observed. Cooperative
   cancellation and first-error surfacing activate with the RFC 0064
   cancellation token; the normative text here makes no promise the current base
   cannot keep.

### Admission, capability gating, and verifier division

RFC 0060's integer whitelist is replaced by marker obligations, with the
three-layer division the IR failure algebra requires:

- The **checker** publishes cross-boundary marker obligation facts and the scope
  join obligation; user-triggerable violations emit the diagnostics below.
- The **HIR builder** consumes those facts for capability gating and emits
  `CapabilityRejected` for an unsupported shape, mirroring RFC 0060's
  "consumes the fact rather than re-deriving admission". It never re-runs the
  marker proof.
- The **HIR/MIR verifier** only cross-checks the marker fact carried on a node
  against the frozen checker input and confirms the HIR join set covers the
  checker join obligation. A mismatch means the builder or checker is wrong and
  is reported as `IrInvariantRejected`, which is the internal incident rail; it
  is not a user diagnostic. The verifier does not gain a path-sensitive
  dominance analysis: join exhaustiveness is the checker's `Linear` obligation,
  and the verifier check is local, matching the local-only LIR verifier.

### Diagnostic code allocation

New codes occupy the first free checker block after `ZOM4149`, so every
fail-close row has a stable, coverage-checked code. `ZOM4157
ScopeChildNotJoined` is registered, emitted, and asserted; it fires when the join
obligation is not satisfied on scope exit. The other seven rows remain reserved
until their emitting slices land. Per D-476 the registry in
`compiler/checker/checker-source-diagnostics.def` is authoritative: a landed code
keeps its number, and an unlanded plan that claims the same number is
renumbered.

| Code | Name | Emitted for |
|---|---|---|
| ZOM4150 | CrossTaskMoveNotSend | moved value whose type is not `Send` |
| ZOM4151 | CrossTaskShareNotSync | shared reference whose pointee is not `Sync` |
| ZOM4152 | CrossTaskRawPointerForbidden | raw pointer of either mutability crossing |
| ZOM4153 | CrossTaskExclusiveReferenceForbidden | `&mut T` crossing a task boundary |
| ZOM4154 | ScopeBorrowNotEnclosing | borrow whose referent does not enclose the scope |
| ZOM4155 | CaptureOutsideScope | borrowed capture with no enclosing scope |
| ZOM4156 | DynamicScopeFanOutUnsupported | non-static spawn set before the registry lands |
| ZOM4157 | ScopeChildNotJoined | join obligation not satisfied on scope exit |

### Fail-close matrix

| Shape | Behavior | Code |
|---|---|---|
| Owned `Send` value moved into spawn | admitted | none |
| Non-`Send` owned value moved | rejected | ZOM4150 |
| `&T` crossing with `T: Sync` inside a scope (once region facts land) | admitted | none |
| `&T` crossing with `T: !Sync` | rejected | ZOM4151 |
| Borrowed capture before region facts exist | rejected | ZOM4154 |
| Borrowed capture outside any scope | rejected | ZOM4155 |
| Raw pointer crossing | rejected | ZOM4152 |
| `&mut T` crossing | rejected | ZOM4153 |
| Dynamic fan-out before the registry slice | rejected | ZOM4156 |
| Scope with an un-joined child | rejected | ZOM4157 |

### Adjudication of the existing Sendable and Shared vocabulary

The normative spec already publishes `Sendable`, `Shared`, `SuspendSafe`,
`TaskBound`, and `FfiSafe` across chapters 03, 04, 06, 09, 12, and 16, including
`impl !Sendable` and `unsafe impl Sendable`, but the implementation has no
producers for any of them, so the text is wishful drift and internally
contradicts chapter 15's statement that capture markers are not enforced. This
RFC is the owning adjudication:

- `Send` replaces `Sendable`; `Sync` replaces `Shared`. `SuspendSafe`, `FfiSafe`,
  and `TaskBound` are removed as unused markers with no producer. The RFC 0064
  scheduler does not require a separate suspension-safety marker: cooperative
  suspension is gated by the `Send` capture-set proof and explicit suspension
  points, so no `SuspendSafe` property is folded forward in this pillar. If a later
  RFC needs a scheduler-facing suspension marker, it introduces the name with a
  real producer at that time rather than carrying a vacant spec name.
- The implementation slice rewrites all six chapters in the same change; the
  stale `std::marker::Sendable` path is corrected to the real `core::marker`
  module. Two marker names must never coexist.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Marker definitions and prelude | `core/src/core/marker.zom`, `core/**` | `binder-checker` |
| `scope` keyword, lexer, grammar, parser, AST | `compiler/lexer/**`, `compiler/parser/**`, `compiler/ast/**`, `docs/spec/ZomLexer.g4`, `docs/spec/ZomParser.g4` | `lexer-parser` |
| Marker authority, source template, proof, conditional facts, codec | `compiler/driver/core/marker-authority.*`, `compiler/source/core-distribution.*`, `compiler/checker/body/marker-proof.*`, `compiler/checker/facts/**` | `binder-checker` |
| Scope type checking and obligation facts | `compiler/checker/**`, `compiler/binder/**` | `binder-checker` |
| Scope HIR/MIR node, builder capability gate, local verifier cross-check | `compiler/hir/**`, `compiler/mir/**` | `ir-backend` |
| Scope task registry runtime and spawn admission | `compiler/ownership/admission/**`, `runtime/**` | `runtime-memory` |
| New diagnostics | `compiler/diagnostics/defs/diagnostics-checker.def`, projectors | `concurrency` |
| Five-way spec alignment and marker vocabulary rewrite | `docs/spec/chapters/02,03,04,06,09,12,14,15,16,17` | `spec-audit` |
| Marker and scope tests, parity | `tests/**`, `scripts/**` | `verification` |

## Security And Safety Impact

This is the primary compile-time data-race barrier for the concurrency pillar.
Cross-task aliasing of mutable memory is unrepresentable in safe code, raw
pointers are confined to audited unsafe wrappers, and borrowed capture is denied
until its lifetime is checkable. The interior-mutability invariant prevents a
future container from silently acquiring a wrong `Sync`. The verifier
independently cross-checks obligations but cannot weaken them, so a soundness
bug surfaces as an internal incident rather than an accepted race.

## Drawbacks And Risks

- **Authority work is real, not mechanical.** The five hard-wired sites and the
  conditional-impl feature are bounded but touch a canonical codec; the
  implementation plan sequences them behind focused ztests.
- **Conservative borrow rejection.** Programs that want scoped borrowing before
  RFC 0007 region facts land must move values; the RFC prefers this over unsound
  admission or an ICE.
- **Checker/admission granularity coupling.** A shape the checker admits must be
  one the HIR builder can lower; each slice aligns the admission predicate with
  the builder capability predicate to avoid the ZOM4099 drain class.
- **Spec vocabulary removal is broad.** Rewriting six chapters is a large but
  mechanical documentation change gated by the spec-alignment skill.

## Alternatives Considered

- **Keep the integer whitelist.** Rejected: it blocks channels and any non-trivial
  task input.
- **Structural derivation for `Array`.** Rejected: its raw-pointer field makes
  the structural answer always negative; the explicit unsafe impl is the proven
  Rust mechanism and uses the parser's existing unsafe marker path.
- **Unstructured spawn with static-only captures.** Rejected: it leaks tasks and
  pushes lifetime burden onto users; scopes give stronger guarantees.
- **A new marker authority type.** Rejected: generalizing the existing keyed
  authority is smaller and preserves the produce/verify pipeline.

## Compatibility And Rollout

No current program changes accepted behavior: non-integer spawns already fail
with `ZOM4095`, and integers remain admitted because they are `Send`/`Sync`.
Rollout adds markers and the generalized authority, then conditional impls, then
the scope expression, each behind the existing fail-closed surface. The spec
marker vocabulary is rewritten only in the slice that ships the accepting parser
and checker path; the spec never describes an unaccepted form. Rollback removes
the marker definitions and restores the RFC 0060 whitelist with no data-format
migration beyond the source-distribution codec, which is rebuilt in the same
change.

## Documentation And Teaching Plan

- Update the lexical chapter keyword table (chapter 02), grammar reference
  (chapter 17), and the marker/type chapters (03, 14) and chapter 15 only as each
  slice implements, preserving the no-unaccepted-form rule.
- Rewrite the speculative `Sendable`/`Shared` prose across chapters 03/04/06/09/
  12/16 to `Send`/`Sync` in the marker slice.
- Teach the decision rule: move a `Send` value, share a `Sync` reference, scope
  the borrows, never cross with `&mut`, and reach for an unsafe impl only to wrap
  a raw primitive.

## Operational Readiness

No new runtime service beyond the scope task registry; the change is otherwise
compile-time. Marker proof cost over the full corpus is measured with the
existing performance harness and reported as an explicit before/after number in
the implementation tracker rather than asserted informally.

## Acceptance Criteria

- `Send`/`Sync` resolve through the generalized four-marker authority; the
  equivalence ztest passes over the full primitive/reference/raw-pointer matrix.
- Conditional marker impls compile, are coherence-checked, and drive a
  container's marker from its type parameter.
- A static-handle scope joins all children and exits with a deterministic native
  code; every fail-close matrix row has a compile-fail fixture asserting its
  ZOM code and `CHECK-NOT: internal compiler error`.
- The borrowed-capture reject fires before region facts exist and no unsupported
  shape reaches the builder as an incident.
- The six speculative marker chapters are rewritten with no two-name
  coexistence, retained parity keys change only where this RFC names the
  intended flip, and `check-rfc.py` passes.

## Implementation Plan

1. Generalize the authority: role enum, template guard, role-to-key reference
   mapping, keyed authority container, multi-marker proof input and call sites;
   marker matrix ztests.
2. Add `Send`/`Sync` definitions, the empty raw-pointer policy, and the
   single-source reference rule; replace the RFC 0060 whitelist behind the
   ZOM4150-ZOM4153 diagnostics.
3. Add generic conditional marker impls: grammar, constrained fact, codec,
   verifier, coherence; container marker ztests.
4. Add the function/closure capture rule; keep it fail-closed until the capture
   arm lands.
5. Add the `scope` keyword and value-bearing scope block, join obligation fact,
   builder capability gate, local verifier cross-check, and the static-handle
   slice with ZOM4154-ZOM4157.
6. Add the scope task registry and admit dynamic fan-out.
7. Rewrite the marker spec vocabulary across the six chapters; conformance,
   parity, spec-alignment, review.

## Test Plan

- Build: sanitizer build clean; authority construction covers four keys and the
  source codec round-trips.
- Unit: marker-proof ztests for each structural subject, negative precedence,
  raw-pointer and `&mut` rejection, the equivalence matrix, conditional-impl
  coherence, and the capture conjunction.
- Lit: one FileCheck per diagnostic ZOM4150-ZOM4157, each asserting the exact
  concrete code (for example `CHECK: Error [ZOM4150]:`, never a `ZOM41xx`
  wildcard, which FileCheck treats as a literal) plus
  `CHECK-NOT: internal compiler error`.
- Conformance: positive move and static-scope fixtures; a negative fixture per
  matrix row including the pre-region-fact borrow rejection and dynamic fan-out.
- Native/object: a scope joining parallel integer tasks with a deterministic
  exit code through the native-run driver, registered like the existing
  native-run-cli CTest (`tests/CMakeLists.txt`, labels `unittest;cli;llvm`,
  TIMEOUT 600); a product symbol-table check (new tests/tools driver running
  `nm`/`readelf` over the linked object) asserts no pthread/libc symbols.
- Diagnostic landing: each `DIAG` is added, emitted, and asserted in the same
  slice that needs it; codes reserved ahead of their emitting slice are listed
  in `tests/coverage/diagnostic-reservations.json` with this RFC's tracker so
  `check-diagnostic-coverage.py` stays green.
- Parity: run the corpus parity tool with `--jobs 16`; the reviewed diff admits
  only new keys plus the explicitly enumerated flips. The known retained keys
  whose spawn diagnostics move from the whitelist to the marker gate are
  `15-concurrency/spawn_priority_nocall_reject_neg_01`,
  `spawn_priority_wrong_arg_neg_02`, and
  `spawn_unknown_mod_reject_neg_03`; any other retained-key change fails the
  review.
- Format/hygiene: format, repo lint, English-only, independent read-only parity
  check.

The scope HIR node follows the existing 1:1 landing pattern: a closed record in
the schema, an accessor array on `VerifiedHirModule` (the current 27-node shape
in `compiler/hir/hir-module.h`), a builder entry, a structural verifier, and a
`dump()` branch, with the generated `node-kind.inc` entry produced through
`gen_ast.py` inside the `FirstNode..LastNode` boundary.

## Open Questions

- Scope task registry backing (intrusive linked list vs small dynamic array): Non-blocking and assigned to follow-up; both satisfy the join contract.
- Exact checker-visible region fact shape from RFC 0007: Non-blocking and assigned to follow-up; borrowed capture stays rejected until it lands.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-11-14 | DRAFT | Initial marker and structured-scope draft under the RFC 0061 roadmap. |
| 2026-11-14 | REVIEW | Review tracker created; routed to the seven required owners. |
| 2026-11-14 | ACCEPTED | Three review rounds; all seven owners approved after the full rewrite and targeted fixes. Implementation remains gated on RFCs 0060/0061 and RFC 0007 region facts for borrowed capture. |
| 2026-11-24 | ACCEPTED | Diagnostic allocation recorded against the registry: the block is `ZOM4150-ZOM4157`, immediately after the intrinsic errors `ZOM4137-ZOM4139` and the task join/spawn notes `ZOM4140-ZOM4149`, all of which stay with RFC 0066. `ZOM4157 ScopeChildNotJoined` is landed, emitted, and asserted by `scope_child_not_joined_neg_17.zom` and `scope_child_joined_pos_18.zom`; the remaining seven codes stay reserved until their emitting slices land. RFC 0064's async/await block moved to `ZOM4174-ZOM4182` because it had claimed `ZOM4153-ZOM4160` and `ZOM4170`, which this registry owns. |
| 2026-11-23 | ACCEPTED | Implementation slice 1 landed: four-role marker authority, `Send`/`Sync` core interfaces, `Send` policy template with derived `Sync` policy, and proof-engine coverage. The tracker records the D-450 selection measurement and the remaining slices 2-7. |
