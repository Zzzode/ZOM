# Semantic HIR

Updated: 2026-12-05

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Partial production HIR; the admitted constructor families lower through a recursive destination-driven builder, other shapes through the legacy materializer |
| Governing decisions | [RFC 0010](../../rfc/0010-intermediate-representation-pipeline.md), [RFC 0048](../../rfc/0048-recursive-ir-construction-and-structural-verification.md) (ACCEPTED, Phase 2 in progress), [RFC 0013](../../rfc/0013-ownership-analysis-integration-boundary.md) |
| Production implementation | [`compiler/hir`](../../../compiler/hir/) |
| Session integration | [`compiler-session.cc`](../../../compiler/driver/session/compiler-session.cc) |
| Native verification | [`hir-module-test.cc`](../../../tests/unittests/compiler/hir/hir-module-test.cc), [`compiler-session-package-test.cc`](../../../tests/unittests/compiler/driver/compiler-session-package-test.cc) |

Semantic HIR is a live, immutable, session-published capability. Its
construction is mid-migration under RFC 0048: the admitted constructor
families (literal/reference, binary, aggregate field projection, and mutable
local writes) are produced by the recursive `HirFnCtx` destination-driven
builder, and the remaining shapes still use the legacy pending-record
materializer. Both paths create the same records and emit byte-identical HIR
and downstream MIR. This note describes the live profile; the construct-level
list is [lowerable-constructs.md](lowerable-constructs.md).

## Role In The Pipeline

`HirBuilder` consumes one `VerifiedCheckedModule`. That handoff binds:

- the semantic context, package, crate, module, source, and parsed receipt;
- checked and dispatch revisions;
- verified borrow evidence and its repository lease;
- the module's own interface revision and imported interface revisions; and
- the canonical semantic type store used by the session.

The builder dispatches each pending body to its lowering function in
`compiler/hir/build/` and produces a `HirModuleCandidate` that retains the
verified handoff. `HirVerifier` checks the candidate's in-memory structure
before issuing `VerifiedHirModule`; `BuiltMirBuilder` consumes the result.

## Representation

HIR is an expression-bearing, source-shaped IR with one compact entry at
`index[id - 1]` for each allocated `HirNodeId`. The eight-byte entry holds
the kind and the offset in that kind's contiguous payload slice. Both the
kind query and the typed payload query read the entry directly. Slice iteration
retains deterministic emission order.

`HirFnCtx` writes through the module's node builder. Lowering allocates IDs
as each construct emits records, including any synthesized children. The
verifier checks the index-to-payload correspondence and follows explicit
references. Adding a child does not require assigning a fixed number of IDs
to any HIR construct.

| Group | Records |
|---|---|
| Declarations and bindings | `HirValueDeclaration`, `HirFunctionDeclaration`, `HirBindingPattern`, `HirLocalBinding`, `HirParameter` |
| Leaves and references | `HirScalarLiteralExpression`, `HirParameterReferenceExpression`, `HirLocalReferenceExpression` |
| Aggregates and places | `HirNominalAggregateElement`, `HirNominalAggregateExpression`, `HirLocalFieldProjectionExpression`, `HirLocalBorrowExpression`, `HirParameterReborrowExpression` |
| Operations | `HirPrimitiveBinaryExpression`, `HirDirectCallExpression`, `HirIndirectCallExpression`, `HirReceiverCallExpression`, `HirTaskSpawnExpression`, `HirTaskJoinExpression` |
| Statements | `HirLocalWriteStatement`, `HirReturnStatement`, `HirBlockStatement`, `HirLoopStatement` |
| Control | `HirConditionalExpression`, `HirUnsafeBlockExpression` |

Expression records carry `HirValueCategory` (`Value` or `Place`); both are
emitted on live paths (place-returning references and projections emit
`Place`). Twelve-byte `CompactSpan` values hold an artifact-local file ID
and half-open byte offsets. The module's immutable `SourceFileTable` binds
the file ID and file length to the retained parsed-source provenance. Canonical
`DefId` values preserve definition identity. AST anchors serve candidate
validation and are released when the candidate is published.

## Production Profile

The recursive builder arms landed under RFC 0048 produce, byte-identically to
the legacy path:

1. **Family 1, literal/reference:** bare `return <literal>` /
   `return <parameter>` and a single initialized local returned by name;
2. **Family 2, binary:** return-position primitive comparison/arithmetic with
   literal or parameter operands, sequential N-local initializers, and
   one-level nested binary initializers (`a + b * c`) through synthesized
   temporary locals;
3. **Family 3, aggregate:** `let cell = T { field: <literal>, .. }; return
   cell.field` field projection returns;
4. **Family 4, local write:** `mut x` initializers followed by repeated writes
   whose RHS is a scalar literal, parameter reference, or primitive binary.

Specialized lowering covers the admitted direct and receiver calls,
conditionals, reducible loops, borrows, reborrows, and unsafe blocks. The
freestanding task slice uses dedicated spawn and join records. Value and
statement `scope` lower into the existing expression and statement records.

## Verified Guarantees

`HirVerifier` confirms that the retained semantic context and evidence
leases still resolve. The structural checker indexes each node once and
walks edges from declaration roots. It checks unique in-range IDs, target
pool and type validity, graph acyclicity, and closure of child, parameter,
local, definition, and branch references. Task records use the same graph
checks with explicit argument and handle requirements. Source spans, including
nested arguments and aggregate elements, are checked against the retained
source table before publication. The check takes
linear time in the records, edges, and indexed definition inventory.

The builder applies source admission and lowers verified checked facts.
`verifyHirStructure` validates the resulting graph directly. Phase failures
prevent publication of the move-only, immutable `VerifiedHirModule`.

## Identity, Lineage, And Determinism

Declarations and functions are sorted by source byte offset and then by
canonical definition key. The lowering functions assign node IDs
deterministically. The verifier accepts valid references in any pool order.

`VerifiedHirModule` retains:

- semantic context fingerprint;
- package, crate, module, and source identities;
- parsed receipt;
- checked, dispatch, and borrow-evidence revisions;
- own and imported interface revisions; and
- live checked-fact and borrow-evidence leases.

HIR has no independent canonical revision or reversible codec; its
deterministic non-reversible textual dump is the parity surface.

## Inspection And Native Verification

`VerifiedHirModule::dump()` returns a deterministic diagnostic rendering that
starts with `zom.hir`. It includes lineage digests, imported interfaces,
declarations, bindings, parameters, functions, blocks, returns, literals,
references, binaries, aggregates, and writes. It first confirms that retained
evidence is still resolvable.

The dump intentionally omits some in-memory fields and is neither a complete
serialization nor a reconstruction format. The CLI exposes it through
`--dump-hir`.

Native tests cover lineage, record contents, initialization kinds, downstream
MIR, deterministic dumps, session paths, and rejection before partial
publication. The corpus parity gate checks 1227 process outcomes and HIR/MIR
dumps for the accepted sources.

## Known Gaps

- RFC 0048 Phase 2 is incomplete: direct/receiver calls, control flow,
  unsafe/borrow, field-write/loop-body composites, and the empty family
  (casts, compound assignment, captures) still use the legacy path.
- Generic function bodies, effects, closures with captures, constructors,
  destructors, and extern bodies are not lowered.
- HIR has no complete canonical codec or reversible text format.
- Imported-interface lineage lacks a dedicated positive multi-module HIR test.
