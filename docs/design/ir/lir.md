# LIR

Updated: 2026-12-05

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Partial target-aware lowering slice with structural verification on the emission path; **no session-published LIR capability type exists** |
| Governing decisions | [RFC 0021](../../rfc/0021-target-aware-lir-and-llvm-translation.md) (IMPLEMENTING), [RFC 0010](../../rfc/0010-intermediate-representation-pipeline.md), [RFC 0053](../../rfc/0053-lir-structural-verification-and-translation-validation.md) (DRAFT, implemented) |
| Production implementation | [`compiler/lir/`](../../../compiler/lir/) |
| Structural verifier | [`compiler/lir/verify/`](../../../compiler/lir/verify/) (`LirStructuralVerifier`) |
| Sole production consumer | [`utils/zomc/zomc.cc`](../../../utils/zomc/zomc.cc) backend path |
| Native verification | [`tests/unittests/compiler/lir/`](../../../tests/unittests/compiler/lir/), object-emission and native-run integration tests |

Production LIR uses typed slots and blocks. The CLI verifies the module at
the emission boundary. RFC 0021 defines a wider target-aware pipeline and a
future session-owned capability.

## Role In The Pipeline

```mermaid
flowchart LR
    M["Built MIR (admitted shapes)"] --> L["MirToLirLowering shape-specific entry points"]
    L --> LM["lir::Module (concrete value)"]
    LM --> SV["LirStructuralVerifier"]
    SV --> T["LlvmTranslator + verifyModule"]
```

`MirToLirLowering` exposes static per-shape entry points (scalar initializer,
aggregate field initializer, aggregate return, equality-conditional, loop,
comparison-driven conditional, leading-local comparison conditional, and
direct-call module variants), plus one construct-level entry point:
`lowerGeneralScalarFunction` translates a scalar body statement by statement and
terminator by terminator instead of matching a whole-function shape, so a body
built from `Use`/`Arithmetic`/`Comparison` assigns, `Return`, `Goto`, and a
two-way boolean `SwitchInt` lowers without a dedicated template. The CLI appends
it last in its ladder, so every shape-specific entry point above keeps its
existing lowering. The
production consumer is the CLI native path, which selects lowering and
checks the resulting LIR module before calling the LLVM translator. A
finding aborts emission through the `LirVerification` compiler incident
phase.

## Representation

- `lir-module.h` defines `Module`, `Function` (carrying the MIR
  `identity::DefId` of the function it was lowered from, plus the rendering
  symbol), one-based local slot ordinals, blocks, an `Assign`/`Compare`
  statement set, and the terminators `ReturnInteger`, `ReturnFloat`, `Goto`,
  `CondBranch`, `ReturnLocal`, `Call`, `ReturnAggregate`, `ReturnVoid`,
  `ReturnString`, `Unreachable`, `IndirectCall`, and `ExternCall`.
  Each terminator stores its active payload in a `zc::OneOf`.
- Hard bounds are explicit: `kMaxCallArguments = 2` and
  `kMaxAggregateReturnSlots = 64`.
- `lir-store.h` defines the 16-byte `ValueType`. A scalar embeds its carrier,
  and an aggregate carries an ID from the owning module's interned aggregate
  table. The ordered field slice is resolved through that module. Composing
  modules re-interns the layouts and remaps their IDs.
- LIR records describe target operations and carry no source byte ranges.
  Canonical source provenance is available through the originating Built MIR
  for source-level projection.
- `lir-algebra-codec.{h,cc}` defines the LIR algebra registry codec and an
  `AlgebraRevision` over `zom.lir-algebra`, with a checked-in empty-registry
  oracle.

## Production Profile

The lowerer emits integer and float constant returns, admitted aggregate-field
bodies, conditional and reducible-loop bodies as slot stores plus branch
terminators, and same-module direct calls of at most two arguments with a
continuation block. It also emits the error-operator call slice: a caller that
returns `callee(...)?!` or `callee(...)!!` as its whole result, with at most one
argument, over a callee that returns either a scalar constant or its own single
parameter, lowered as a call plus the trap/success diamond. A same-module call
whose callee performs one scalar arithmetic operation over its own parameters or
a constant lowers with one or two parameters, so `fn add(a, b) { return a + b; }`
called from `entry` reaches native code. A same-module call chain of three
functions - `entry` calls `middle`, `middle` calls `leaf`, and the leaf returns a
scalar constant - lowers as one three-function module, the chained counterpart
of the slice whose third function is never called. A chain may also carry
arguments: each link forwards a scalar constant or one of its own leading
parameters, and the innermost function returns its own parameter or the result of
one scalar arithmetic operation over such leaves, instead of a constant. A float constant
return (`ReturnFloat`) covers the F32 and F64 scalar literal-return shapes,
including the folded one-local form; the
canonical constant width must match the carrier format (Bits32 <-> Binary32,
Bits64 <-> Binary64), and a mismatch fails closed at lowering. Float
arithmetic bodies are not yet emitted by production lowering.
Parameters and locals are stack slots; the LLVM translator realizes them as
entry-block allocas, relying on LLVM's own optimization to promote. There is
scalar instance lowering for admitted monomorphized calls. General float, pointer and aggregate legalization,
block-parameter emission, globals, unwind, and general ABI classification are open. The admitted construct inventory is
[lowerable-constructs.md](lowerable-constructs.md), and the backend wiring
limits are [llvm-backend-and-object-emission.md](llvm-backend-and-object-emission.md).

## Verified Guarantees

`LirStructuralVerifier` checks unique function symbols, declared slots,
dense blocks, reachable and closed control flow, and call and return
carriers. It covers the unsigned operations and runtime `ExternCall`
terminators emitted by the task runtime path. A finding projects an internal
incident before object bytes are written. LLVM independently checks its
module with `llvm::verifyModule`. Native execution tests exercise the
semantics of source constructs through both boundaries.

## Identity, Lineage, And Determinism

LIR values are plain in-process values with dense local ordinals; they carry
no upstream MIR revision lease and no session identity. Lowering is
deterministic per input function (fixed slot assignment and statement order),
covered indirectly by the object-emission integration expectations, but
unlike HIR and Built MIR there is no canonical LIR dump in the corpus parity
channels.

## Inspection And Native Verification

- `tests/unittests/compiler/lir/lir-module-test.cc` checks the lowered
  statements and terminators for admitted shapes, carrier construction, and
  pointer address spaces;
- `lir-algebra-codec-oracle-test.cc` pins the empty-registry framing;
- `lir-verifier-test.cc` accepts every admitted producer shape and rejects one
  minimal mutation per structural fault tag;
- `lir-verification-failure-test.cc` exercises incident projection.
- Object-emission and native-execution tests exercise the production lowering,
  both structural boundaries, and native behavior.

## Known Gaps

- RFC 0021 session publication and the private-constructor
  `VerifiedLirModule` capability are open.
- General block-parameter SSA, FnAbi, operation legalization, and target-aware
  lowering remain open. The current translator realizes slots as allocas.
- The algebra codec has a native oracle. A session-owned LIR revision and
  a canonical LIR dump are open.
