# Built MIR

Updated: 2026-12-05

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Partial production Built MIR |
| Governing decisions | [RFC 0010](../../rfc/0010-intermediate-representation-pipeline.md), [RFC 0013](../../rfc/0013-ownership-analysis-integration-boundary.md) |
| Production implementation | [`built-mir.h`](../../../compiler/mir/built-mir.h), [`built-mir.cc`](../../../compiler/mir/built-mir.cc) |
| Native verification | [`built-mir-test.cc`](../../../tests/unittests/compiler/mir/built-mir-test.cc), [`compiler-session-package-test.cc`](../../../tests/unittests/compiler/driver/compiler-session-package-test.cc) |

Built MIR is a live, revision-bound, independently verified artifact. Its
producer covers the admitted constructor inventory: scalar module
initialization, scalar and parameter/local returns, nominal aggregates and
field projections, primitive binary and comparison rvalues, mutable local
writes, same-module direct and one admitted receiver call, four-block
conditional diamonds, reducible while loops, and bounded borrow/reborrow and
unsafe-block shapes. The construct-level inventory is
[lowerable-constructs.md](lowerable-constructs.md). General CFG construction
and general ownership completeness remain open; see
[ownership-and-executable-mir.md](ownership-and-executable-mir.md).

## Role In The Pipeline

`BuiltMirBuilder` consumes `VerifiedHirModule`, including its retained verified
borrow-evidence lineage. It creates a mutable `BuiltMirCandidate`.
`BuiltMirVerifier` independently checks the candidate and is the sole creator
of `VerifiedBuiltMir`.

The session retains verified Built MIR and feeds it into the production
ownership rail (event overlay, ownership facts, ownership-checked MIR, and
`VerifiedExecutableMir`). The admitted backend slice reaches Built MIR through
the ownership wrapper; that shortcut is recorded in
[llvm-backend-and-object-emission.md](llvm-backend-and-object-emission.md).

## Representation

The data model can represent:

| Category | Current schema |
|---|---|
| Body-local identity | One-based `MirLocalId`, `MirSourceScopeId`, and `MirBlockId` |
| Place | Local plus field, index, dereference, downcast, or subslice projections |
| Operand | `Copy`, `Move`, or `Constant` |
| Rvalue | `Use`, `NominalAggregate`, `Comparison`, or `Arithmetic` |
| Initialization | `Initialize` or `Overwrite` |
| Statement | `Assign`, `StorageLive`, `StorageDead`, `BorrowCreation`, `SetDiscriminant`, `Deinitialize`, or `UnsafeScopeBoundary` |
| Terminator | `Return`, `Unreachable`, `Call`, `Goto`, `SwitchInt`, `IndirectCall`, `CodePointerCall`, `TaskSpawn`, or `TaskJoin` |
| Local kind | `ModuleInitializerResult`, `Temporary`, `FunctionResult`, `UserLocal`, or `Parameter` |
| Function kind | `ModuleInitializer` or `Function` |

A `MirPlace` owns its local, root and result types, and projection sequence
directly. A place without projections requires no allocation. Each projection
records the input and result type for its link in the chain.

MIR functions, scopes, locals, statements, and terminators use twelve-byte
`CompactSpan` values. `VerifiedBuiltMir` retains the originating HIR source
table and validates its spans before publication. Diagnostic sites recover
the canonical source key from that table. The MIR dump encodes the canonical
key and 64-bit offsets at the existing serialization boundary.

## Production Profile

The builder emits the admitted shapes inventoried in
[lowerable-constructs.md](lowerable-constructs.md): single-block scalar
initializers and returns, sequential scalar locals, nested arithmetic through
synthesized temporaries, nominal aggregate initialization with field
projection, mutable local writes, two-block same-module calls with
continuation blocks, four-block conditional diamonds driven by `SwitchInt` on
a comparison rvalue, reducible loops with `Goto`, and bounded borrow scopes
with `StorageLive`/`StorageDead`.

Functions are sorted by canonical owner key. The builder retains typed
operations and constructs the module lineage revision once. The structural
verifier examines those operations directly.

## Representable But Not Emitted

The production builder still does not emit general projections beyond the
admitted aggregate field set, unwind edges, drop/panic terminators, suspend or
resume, general multi-function call coverage, or irreducible control flow.
Schema alternatives without a producer remain unreachable and are not
production behavior.

## Revision And Canonical Records

The `zom.mir-revision` domain binds the semantic context, module, checked,
dispatch, and borrow-evidence revisions, and ordered function records. The
builder computes this lineage digest once. Its encoded buffers are temporary.
The CLI encodes bodies on demand for `--dump-mir`.

## Verified Guarantees

`verifyMirStructure` checks dense scope, local and block IDs, local place
projection chains, semantic type references, operand types, and the
structural contract for call, task, and branch successors. It checks that
every block is reachable and every control-flow edge stays within the
function. It examines each represented operation and edge a bounded number
of times. The module verifier checks owner uniqueness against HIR and
resolves its borrow-evidence lease and callable identities.

The ownership initialization analysis owns the definite-assignment lattice.
The Built MIR verifier checks structural invariants before ownership
analysis consumes the functions.

## Ownership Boundary

`VerifiedBuiltMir` binds verified borrow-evidence lineage. Borrow evidence
describes the admitted frontend borrow surface; by itself it is not
ownership-event dataflow or a proof that MIR obeys move, loan, region,
reborrow, drop, linear, unsafe, or concurrency rules.

That proof is now produced by the successor rail: the event overlay,
fact builders, the ownership structure check, ownership-checked MIR,
drop/coroutine elaboration, and `VerifiedExecutableMir`, all described in
[ownership-and-executable-mir.md](ownership-and-executable-mir.md). The
boundary remains partial: a `BorrowCreation` statement or a fact builder
existing on disk is not evidence that the general ownership model is complete.

## Inspection And Native Verification

`VerifiedBuiltMir` exposes its functions. The CLI provides `--dump-mir`,
encoding each requested function record as framed
hex plus the revision digest deterministically for the RFC 0048 parity
channel; there is still no human-readable `dump()` API or pass-dump framework.

Native tests cover the canonical empty and non-empty codec oracles, the
emitted scalar/call/conditional/loop/aggregate shapes, selected corruption
rejection, evidence lineage, and atomic session publication. The IR
architecture gate checks direct HIR-to-Built-MIR wiring, the single canonical
domain, target independence, and selected forbidden alternate rails.

## Known Gaps

- General CFG construction remains open under RFC 0048.
- General drop, unwind, panic, and coroutine terminators and complete
  ownership typestate are open (see the ownership note).
- Place/projection typing is not general.
- There is no pass pipeline or human-readable MIR dump; `--dump-mir` is the
  canonical hex surface.
- Target lowering through a verified LIR capability is absent; the current
  backend slice is documented separately.
- MIR-specific unit coverage remains concentrated on codec oracles and the
  admitted shapes; most corruption coverage is in session integration tests.
