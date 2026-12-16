# LIR

Updated: 2026-12-16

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
- Aggregate carriers omit zero-sized fields from their physical layouts. A
  non-tagged aggregate whose logical fields are all zero-sized degenerates to
  `ValueType::unit()`; its local slot is a one-bit placeholder. Logical field
  lookups compact to the physical ordinal while a zero-sized component maps to
  the internal `kZeroSizedFieldIndex` sentinel; reads, writes, construction,
  extraction, and constant folding skip that storage.
- Each error union has a canonical union type and a success component.
  The pair identifies the role of each local, including function-value
  call results. Field zero always stores the `i32` tag. Tags 1 through n
  follow unsigned `SemanticTypeKey` byte order; non-zero-sized payloads follow
  the tag in role order and zero-sized alternatives are omitted. A `{ tag }`
  carrier represents an error union whose success and residuals are all
  zero-sized. Role records map each tag and extraction index to its exact
  physical payload field, including opposite roles that share one native
  layout. Error-union construction assembles a fresh temporary slot before
  assigning the destination, so a payload that aliases the destination cannot
  observe zero-initialized storage.
- Tagged enum recipes retain `variantFields` and physical `fields`. A
  `Downcast` projection uses its variant identity with the adjacent
  `PositionalField` index to resolve the exact physical variant payload and
  byte offset; matching reads, writes, borrows, and drop guards share this
  resolution.
- `lir-function-lowerer.cc` delegates constant integer exponentiation
  legalization and the layout/variant lookup helpers to
  `lir-legalization.cc`.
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
- `ExternalSymbol` records a `variadic` flag, and `Terminator::externCall`
  accepts one optional `NarrowInteger` annotation per variadic argument after
  the fixed prefix. Narrow eight- and sixteen-bit variadic arguments carry
  `Signed` or `Unsigned`; every other variadic position carries `None`. The
  structural verifier rejects runtime variadic declarations, variadic C
  declarations without a fixed parameter, variable arguments of unit carrier,
  unregistered aggregate arguments, and missing or mismatched narrow-integer
  annotations.
- `lir-algebra-codec.{h,cc}` defines the LIR algebra registry codec and an
  `AlgebraRevision` over `zom.lir-algebra`, with a checked-in empty-registry
  oracle.

## Production Profile

The lowerer emits typed slots, scalar and aggregate values, conditionals,
reducible loops, projections, and explicit continuations across the admitted
constructs. Its callable tables resolve direct source and concrete instance
edges. Function addresses and receiver dispatch produce typed indirect calls.
Task operations and foreign C calls emit `ExternCall` terminators that index
the module's external declarations. Each declaration owns its C symbol,
runtime or C namespace, fixed parameter carriers, result carrier,
narrow-integer signedness, and variadic flag. A void call carries no
destination. The verifier checks one-based references, declaration uniqueness,
ownership of aggregate layouts, fixed-prefix agreement, and variadic argument
agreement with the call site.

LLVM lowers supported C ABI carrier shapes using the selected target. SysV
AMD64 classifies natural-layout aggregates of at most 16 bytes recursively into
one or two eightbytes (`NO_CLASS`, `SSE`, `INTEGER`, with `INTEGER` overriding
`SSE`), tracks the six general-purpose and eight SSE argument registers, and
falls back to an 8-byte-aligned `byval` aggregate when its registers cannot
fit; mixed integer/floating eightbytes are packed through bit casts while
padding contributes zero bits. AAPCS64 recognizes homogeneous floating-point
aggregates of one to four identical `f32` or `f64` leaves, including nested
homogeneous structs, as `[N x float]` or `[N x double]`, packs other
aggregates of at most 16 bytes into one or two `i64` words, and passes larger
aggregates indirectly. SysV AMD64 and Darwin AArch64 attach
`signext`/`zeroext` to narrow fixed parameters and results at both declaration
and call sites; Linux AArch64 keeps the AAPCS64 base convention without extra
extension attributes. Variadic calls promote narrow integers to `i32` (sign- or
zero-extended according to the recorded signedness), `bool` to `i32`, and
`f32` to `double`, then classify variadic aggregates with the same target
rules. Non-zero-address-space pointers, runtime variadic declarations, and
unsupported aggregate layouts remain fail-closed.

Integer lowering retains signedness for division, remainder, shifts, and
comparisons. Floating-point operations retain their widths, and LLVM uses
unordered inequality for `Ne`, so a NaN operand compares unequal. LLVM
allocates entry-block slots for parameters and locals. Constant non-negative
integer powers for `i8`/`i16`/`i32`/`i64`/`isize` and
`u8`/`u16`/`u32`/`u64`/`usize` legalize to an O(log n) left-to-right binary
exponentiation chain: exponent zero writes the multiplicative identity,
exponent one assigns the base directly, and the base operand is lowered once
before a fresh temporary slot holds each product. The final assignment writes
the destination only after all products, so an aliased base/destination local
stays intact. Dynamic exponents, negative or unrepresentable exponents, and
non-integer (including floating-point, `bool`, and `char`) bases or exponents
fail closed as `UnsupportedFeature`. The process entry wrapper
`zom.module_init -> i32` also wraps unit-returning entries (`call` then return
`0`) and raising entries whose success component is `i32` (tag zero returns the
success payload, residuals return `1`) or zero-sized (tag zero returns `0`,
residuals return `1`).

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
- `lir-legalization-test.cc` covers constant pow widths/boundaries and alias
  safety, zero-sized aggregate and error-union compaction, unit entry wrappers,
  and alias-safe error-union staging;
- `lir-verifier-test.cc` exercises admitted operations and rejects structural faults;
- `lir-verification-failure-test.cc` exercises incident projection.
- Object-emission and native-execution tests exercise the production lowering,
  both structural boundaries, and native behavior.

## Known Gaps

- RFC 0021 session publication and the private-constructor
  `VerifiedLirModule` capability are open.
- General block-parameter SSA, full platform ABI classification beyond the
  admitted C ABI subset, and operation legalization beyond constant integer
  exponentiation and zero-sized aggregate compaction remain open. The current
  translator realizes slots as allocas.
- Phase F3 general aggregate/fat-pointer codegen (slices and full trait-object
  layout), non-zero-address-space pointers, non-64-bit little-endian targets,
  and runtime variadic declarations stay fail-closed.
- The algebra codec has a native oracle. A session-owned LIR revision and
  a canonical LIR dump are open.
