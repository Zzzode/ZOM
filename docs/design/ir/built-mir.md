# Built MIR

Updated: 2026-12-30

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Partial production Built MIR |
| Governing decisions | [RFC 0010](../../rfc/0010-intermediate-representation-pipeline.md), [RFC 0013](../../rfc/0013-ownership-analysis-integration-boundary.md) |
| Production implementation | [`recursive-mir-builder.cc`](../../../compiler/mir/build/recursive-mir-builder.cc), [`built-mir.cc`](../../../compiler/mir/built-mir.cc) |
| Native verification | [`built-mir-test.cc`](../../../tests/unittests/compiler/mir/built-mir-test.cc), [`compiler-session-package-test.cc`](../../../tests/unittests/compiler/driver/session/compiler-session-package-test.cc) |

Built MIR is a live, revision-bound, independently verified artifact.
The recursive builder follows typed HIR edges and emits assignments,
places, calls, lexical scopes, and control-flow blocks. The construct
inventory is [lowerable-constructs.md](lowerable-constructs.md).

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
| Rvalue | `Use`, `NominalAggregate`, `Comparison`, `Arithmetic`, `Erase`, `ErrorUnion`, `ExtractField`, `Discriminant`, `FunctionAddress`, `GlobalLoad`, or `GlobalAddr` |
| Initialization | `Initialize` or `Overwrite` |
| Statement | `Assign`, `StorageLive`, `StorageDead`, `BorrowCreation`, `SetDiscriminant`, `Deinitialize`, or `UnsafeScopeBoundary` |
| Terminator | `Return`, `Unreachable`, `Call`, `Goto`, `SwitchInt`, `IndirectCall`, `CodePointerCall`, `TaskSpawn`, or `TaskJoin` |
| Unreachable reason | `Unreachable` (verified-impossible edge) or `ForcedUnwrapPanic` (the RFC 0006 `!!` error edge) |
| Local kind | `Temporary`, `FunctionResult`, `UserLocal`, or `Parameter` |
| Function kind | `Function` |
| Module global | `DefId`, definition kind, mutability, semantic type, optional constant image, constant dependencies, source ordinal, linkage, visibility, runtime-initializer marker, root operand, runtime initializer operations (`Literal`, `GlobalLoad`, `Unary`, `Binary`, `ArrayAggregate`, `StructAggregate`, `EnumVariant`, `GlobalStore`), and runtime dependencies |

A `MirPlace` owns its local, root and result types, and projection sequence
directly. A place without projections requires no allocation. Each projection
records the input and result type for its link in the chain. Module scope has a
canonical module global declaration table: `const` declarations are addressless
values carried for revision and fallback materialization, immutable `let`
declarations lower to read-only storage in LIR, and admitted root `mut`
declarations lower to writable static storage. A mutable static global record
must use internal linkage and module visibility and carries a runtime
initializer record; when constant evaluation produces a static image, the
record keeps that optional image and a literal initializer, and otherwise the
image is absent and the runtime actions initialize the writable slot.
`GlobalLoad` reads a global declaration's value with value semantics;
`GlobalAddr` derives a shared reference and carries any field or fixed-array
index projections to the shared-reference result. `MirPlace` remains rooted at
a body local and never names a global. Runtime initializer operations are
self-contained post-order actions over literals, earlier same-module mutable
loads, unary and binary primitive operations, fixed-array, struct, and enum
construction, and a final `GlobalStore` to the declaring binding; runtime
dependency keys are distinct and self-free, and validation rejects non-preceding
operands, mismatched types, and any non-final store. Each global record also
carries its canonical constant dependency list as pairs of a 32-byte
`DefinitionKey` and a 32-byte value digest; duplicate or self dependencies are
rejected. Body reads of mutable module bindings observe the initialized slot;
body assignments, mutable borrows of mutable bindings, exported mutable
bindings, and cross-crate dynamic initialization remain fail-closed Milestone
4 or capability boundaries.

Every module's canonical MIR record includes an initialization plan manifest
with domain `zom.mir-initialization-plan` followed by one zero byte. It encodes
the crate key, the topologically ordered module keys, canonically sorted
module dependency edges (each dependency preceding its requester), and
per-module bindings with dense source ordinals and definition-key dependency
lists. The workspace crate skeleton supplies the module nodes and import or
re-export edges; the checker adds binding-level dependency edges and validates
initialization dependency cycles. HIR and MIR consume the immutable plan
read-only, the verifier requires byte-identical re-encoding, and the MIR
revision digest binds the initialization plan record together with function
and global records.

The canonical function record encodes each unreachable reason. For
`ForcedUnwrapPanic` it also encodes the validated source key and byte range
that identify the `!!` site. Instance cloning preserves this information
through substitution. The default arm of a canonical tag switch uses plain
`Unreachable`.

MIR functions, scopes, locals, statements, and terminators use twelve-byte
`CompactSpan` values. `VerifiedBuiltMir` retains the originating HIR source
table and validates its spans before publication. Diagnostic sites recover
the canonical source key from that table. The MIR dump encodes the canonical
key and 64-bit offsets at the existing serialization boundary.

## Production Profile

`buildRecursiveFunction` walks each verified HIR body in source order.
Operands follow explicit child IDs. Value-producing expressions write into
places, allocating temporaries for intermediate results as needed. Lowering
evaluates conditions before branching, short-circuits logical operations,
and reserves stable targets for branch, loop, and call continuations. It
publishes reachable blocks in emission order with dense IDs.

Lexical scope edges enter a child source scope and resume the enclosing scope
after normal completion. A discriminant read observes an error union's tag.
The success edge extracts its payload once. Task operations initialize their
destinations on their normal edges. Receiver adjustment uses the checked
borrow, dereference, copy, and move steps. Direct and monomorphic identities,
code pointers, and dynamically dispatched receiver edges retain distinct MIR
carriers. Missing lowering support reports a source capability failure.
Malformed input reports an invariant failure.

Functions are sorted by canonical owner key. The builder retains typed
operations and computes the module lineage revision once. The independent
structural verifier examines the emitted graph. The layered initialization
plan is assembled by the workspace from all crate modules in canonical encoded
`ModuleKey` byte order with Kahn topological ordering, then enriched by the
checker with per-binding declaration dependencies and source ordinals.

## Revision And Canonical Records

The `zom.mir-revision` domain binds the semantic context, module, checked,
dispatch, and borrow-evidence revisions, ordered function records, canonical
global declaration records, and the initialization plan manifest record. The
builder computes this lineage digest once. Its encoded buffers are temporary.
The CLI encodes bodies on demand for `--emit=mir`; the canonical dump includes
function records, global records with dependency pairs, and the initialization
plan manifest.

## Verified Guarantees

`verifyMirStructure` checks dense scope, local and block IDs, local place
projection chains, semantic type references, operand types, and the
structural contract for call, task, and branch successors. It checks that
every block is reachable and every control-flow edge stays within the
function. It examines each represented operation and edge a bounded number
of times. The module verifier checks owner uniqueness against HIR, validates
the dense source-ordinal global declaration table, unique definition
identities, and global type and constant agreement, and resolves its
borrow-evidence lease and callable identities. The canonical global records
participate in the module revision and the built-MIR codec.

The ownership initialization analysis owns the definite-assignment lattice.
Its overlay records both source operands of arithmetic and comparison
assignments in evaluation order and verifies availability before the
destination write. The Built MIR verifier checks structural invariants before
ownership analysis consumes the functions.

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
emitted scalar/call/conditional/loop/aggregate shapes, read-only module global
declarations with non-empty constant dependencies and global load/address
rvalues, mutable runtime initializer records with literals, global loads,
binary operations, array and struct construction, and terminal global stores,
initialization plan manifests and corruption rejection, removed
module-initializer metadata, evidence lineage, and atomic session publication.
The independent Python decoders (`tests/tools/decode-built-mir.py` and the Layer
3b reference decoder) validate global dependency pairs, runtime initializer
operation shapes, and the initialization plan manifest, and the IR architecture
gate checks direct HIR-to-Built-MIR wiring, the single canonical domain, target
independence, and selected forbidden alternate rails.

## Known Gaps

- HIR source admission and ownership analysis bound the control-flow set to admitted reducible graphs.
- General drop, unwind, panic, and coroutine terminators and complete
  ownership typestate are open (see the ownership note).
- Place/projection typing is not general.
- There is no pass pipeline or human-readable MIR dump; `--dump-mir` is the
  canonical hex surface.
- Target lowering through a verified LIR capability is absent; the current
  backend slice is documented separately.
- MIR-specific unit coverage remains concentrated on codec oracles and the
  admitted shapes; most corruption coverage is in session integration tests.
- Milestone 4 body assignments to mutable module bindings, mutable borrows of
  mutable bindings, exported mutable bindings, and failing user initializer
  control flow remain OPEN and fail closed. The Milestone 3b plan carries
  module and binding dependencies, read-only global records, and validated
  mutable runtime initializer actions; the initialization panic path is
  represented only through the env-gated test-only fault seam used by the
  Stage B live trace gate.
