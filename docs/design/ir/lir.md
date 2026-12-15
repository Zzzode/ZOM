# LIR

Updated: 2026-12-05

## Authority And Status

| Field | Value |
|---|---|
| Authority | Non-normative compiler implementation guide |
| Coverage | Compositional lowering with structural verification at native emission |
| Governing decisions | [RFC 0021](../../rfc/0021-target-aware-lir-and-llvm-translation.md) (IMPLEMENTING), [RFC 0010](../../rfc/0010-intermediate-representation-pipeline.md), [RFC 0053](../../rfc/0053-lir-structural-verification-and-translation-validation.md) (DRAFT, implemented) |
| Production implementation | [`compiler/lir/`](../../../compiler/lir/) |
| Structural verifier | [`compiler/lir/verify/`](../../../compiler/lir/verify/) (`LirStructuralVerifier`) |
| Production driver | [`tools/zomc/zomc-native.cc`](../../../tools/zomc/zomc-native.cc) backend path |
| Native verification | [`tests/unittests/compiler/lir/`](../../../tests/unittests/compiler/lir/), object-emission and native-run integration tests |

Production LIR uses typed slots and blocks. The CLI verifies the module at
the emission boundary. RFC 0021 defines a wider target-aware pipeline and a
future session-owned capability.

## Role In The Pipeline

```mermaid
flowchart LR
    M["Ownership-checked Built MIR"] --> L["MirToLirLowering::lowerModule"]
    I["Verified mono instances"] --> L
    L --> LM["lir::Module (concrete value)"]
    LM --> SV["LirStructuralVerifier"]
    SV --> T["LlvmTranslator + verifyModule"]
```

`MirToLirLowering::lowerModule` indexes concrete source and instance
functions and resolves layout and ABI carriers for the selected target.
It translates each function's blocks, statements, rvalues, and terminators
through their construct-level operations. The result carries a module, an
unsupported-feature reason, or an invalid-MIR reason. The CLI calls this
entry for native object emission, validates the result with
`LirStructuralVerifier`, and projects findings through the `LirVerification`
compiler incident phase.

A function lowered from a monomorphized instance carries that instance's
`InstanceId` and canonical identity frame. Its function-, block-, and
statement-level findings copy both, are admitted through `IrFailureFactory`
as instance-owned `LirVerification` facts, and project with the `Lir` incident
producer when they carry an LIR site. Findings without an instance remain
session-owned phase-boundary incidents. The verifier rejects an invalid or
duplicate instance identity and a `zom.mono.` symbol that disagrees with the
function's identity or owner. Module-level findings never read a function's
instance.

## Representation

- `lir-module.h` defines `Module`, `Function` (carrying the MIR
  `identity::DefId` of the function it was lowered from, plus the rendering
  symbol), one-based local slot ordinals, blocks, an `Assign`/`Compare`
  statement set, and the terminators `ReturnInteger`, `ReturnFloat`, `Goto`,
  `CondBranch`, `ReturnLocal`, `Call`, `ReturnAggregate`, `ReturnVoid`,
  `ReturnString`, `Unreachable`, `IndirectCall`, and `ExternCall`.
  Each terminator stores its active payload in a `zc::OneOf`.
- External call arguments and direct aggregate return slots each have a limit of 64.
  Internal calls and structural aggregates use indexed argument and field lists.
- `lir-store.h` defines the 16-byte `ValueType`. A scalar embeds its carrier,
  and an aggregate carries an ID from the owning module's interned aggregate
  table. The lowerer interns the ordered field slice in the module it returns.
  The LLVM translator independently rejects a layout ID owned by another module.
- Built MIR supplies canonical source provenance for diagnostic projection.
  Panic metadata carries the logical file name and source coordinates as
  runtime constants.
- Each error union has a canonical union type and a success component.
  The pair identifies the role of each local, including function-value
  call results. Field zero stores the tag and field one stores the success
  payload for tag zero. Tags 1 through n follow unsigned `SemanticTypeKey`
  byte order, with each payload in field `tag + 1`. Extraction uses the
  semantic role even when two roles share a native layout.
- The RFC 0006 forced-unwrap edge lowers to the runtime `ExternCall`
  `__zom_panic` with one pointer argument addressing a `ZomPanicInfo`
  aggregate (`kind`, file, line, column, byte start, byte end, message,
  payload, backtrace, task id). The continuation block terminates in
  `Unreachable`. The structural verifier pins the declared entry to the
  `void(ptr)` runtime ABI. LLVM emits a non-returning call immediately
  followed by `unreachable`. The native inspection profile requires the
  runtime symbol when optimization retains a reference. The `error-panic`
  test links the object with the runtime archive and checks the report
  and abort signal.
- `lir-algebra-codec.{h,cc}` defines the LIR algebra registry codec and an
  `AlgebraRevision` over `zom.lir-algebra`, with a checked-in empty-registry
  oracle.

## Production Profile

The lowerer emits typed slots, scalar and aggregate values, conditionals,
reducible loops, projections, and explicit continuations across the admitted
constructs. Its callable tables resolve direct source and concrete instance
edges. Function addresses and receiver dispatch produce typed indirect calls.
Task operations emit runtime `ExternCall` terminators that index the module's
external declarations. Each declaration owns its C symbol, runtime or C
namespace, fixed parameter carriers and result carrier. A void call carries
no destination. The verifier checks one-based references, declaration
uniqueness, ownership of aggregate layouts and agreement with the call site.
LLVM lowers supported C ABI carrier shapes using the selected target.

Integer lowering retains signedness for division, remainder, shifts, and
comparisons. Floating-point operations retain their widths, and LLVM uses
unordered inequality for `Ne`, so a NaN operand compares unequal. LLVM
allocates entry-block slots for parameters and locals.

The source construct inventory is [lowerable-constructs.md](lowerable-constructs.md).
Backend target and execution limits are
[llvm-backend-and-object-emission.md](llvm-backend-and-object-emission.md).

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
  statements and terminators for admitted operations, carrier construction, and
  pointer address spaces;
- `lir-algebra-codec-oracle-test.cc` pins the empty-registry framing;
- `lir-verifier-test.cc` exercises admitted operations and rejects structural faults;
- `lir-verification-failure-test.cc` exercises incident projection.
- Object-emission and native-execution tests exercise the production lowering,
  both structural boundaries, and native behavior.

## Known Gaps

- RFC 0021 session publication and the private-constructor
  `VerifiedLirModule` capability are open.
- General block-parameter SSA, full platform ABI classification, and
  operation legalization remain open. The current translator realizes slots as allocas.
- The algebra codec has a native oracle. A session-owned LIR revision and
  a canonical LIR dump are open.
