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
  symbol), one-based local slot ordinals, blocks, the
  `Assign`/`Compare`/`TakeAddress`/`LoadField`/`StoreField`/`Arithmetic`/
  `ExtractField`/`InsertField`/`VtableAddr`/`VtableSlotLoad`/`GlobalAddr`/
  `FunctionSymbolAddr`/`ZeroInitialize`/`OffsetAddress`/`BoundsCheck`
  statement set, and the terminators `ReturnInteger`, `ReturnFloat`, `Goto`,
  `CondBranch`, `ReturnLocal`, `Call`, `ReturnAggregate`, `ReturnVoid`,
  `ReturnString`, `Unreachable`, `IndirectCall`, `ExternCall`, and `SwitchInt`.
  Each terminator stores its active payload in a `zc::OneOf`.
- `BoundsCheck` carries a comparison operator restricted to `ULt` or `ULe` and
  two integer operands. It names no destination slot and no LIR branch target;
  translation emits an `icmp ult`/`icmp ule` guard whose failure edge traps and
  continues `unreachable`, so out-of-bounds control flow cannot enter a declared
  LIR block. `NullPointerConstant` is a pointer constant restricted to
  address-space-zero carriers.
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
- Slice carriers intern as two words: `{ data: ptr(0), length: ptrSizedInteger }`.
  The carrier is retained for zero-sized elements because the dynamic length
  and bounds check remain observable. Slice indexing emits a `BoundsCheck`
  with `ULt` followed by a stride-scaled `OffsetAddress` and a field load; a
  zero-sized element still executes the dynamic check and returns unit without
  an address computation.
- `Subslice` projections lower in `lir-fat-pointers.cc`. A fixed-array source
  validates constant bounds at lowering time, offsets the base by
  `first * sizeof(T)`, and builds the result carrier with length
  `pastLast - first`. A slice source extracts `{ data, length }`, emits an
  inclusive `BoundsCheck` (`pastLast <= length`, `ULe`), offsets the base, and
  builds the result carrier. A computed slice value is distinguished from an
  addressable place so reads and element projections chain while whole-value
  assignment to a computed subslice fails closed.
- Existential carriers intern as two words `{ data: ptr(0), vtable: ptr(0) }`.
  Zero-sized concrete erasure uses a module-private one-byte constant global for
  a non-null data pointer. Escaping concrete erasure requires a module-owned
  constant aggregate and shared methods; non-escaping erasure stores the value
  in a temporary slot and takes its address. A multi-variant enum constant
  zero-fills inactive physical slots recursively with integer zero, `+0.0`,
  null pointer constants, and zero aggregates.
- Nominal aggregate construction assembles a fresh temporary slot before
  assigning the destination, so rebuilding a struct or enum from its own old
  fields never observes cleared storage. Constant folding covers nominal
  structs and payload-bearing enum constants.
- Direct and indirect calls erase concrete explicit arguments to existential
  parameters. `ModuleLowerer::declareCFunction` rejects C declarations whose
  parameter or result types directly or recursively contain a slice, dynamic
  array, or existential fat pointer.
- `lir-function-lowerer.cc` delegates constant integer exponentiation
  legalization and the layout/variant lookup helpers to
  `lir-legalization.cc`. It delegates aggregate constant helpers, place
  lowering for slice and subslice projections, checked slice element
  addressing, and zero-sized/aggregate existential erasure to
  `lir-fat-pointers.cc`.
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
constructs. Phase F3 supplies general aggregate and fat-pointer codegen:
nominal struct/enum values flow by value through direct, indirect, code-pointer,
and concrete-instance calls; slice carriers support checked indexing and
subslice construction; and trait-object carriers cover zero-sized and aggregate
concrete erasure with explicit dynamic-dispatch argument erasure. Its callable
tables resolve direct source and concrete instance edges. Function addresses
and receiver dispatch produce typed indirect calls.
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
- `lir-fat-pointers-test.cc` covers slice carriers and checked indexing,
  fixed-array and slice subslices, zero-sized slices, `BoundsCheck` structural
  verification, nominal aggregate and enum constants, alias-safe construction,
  zero-sized and aggregate existential erasure, dynamic-dispatch argument
  erasure, code-pointer aggregate calls, and nested drop guards;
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
- Dynamic array values (`T[]`), multi-behavior `dyn` upcasts, open generic
  `dyn` types, non-zero-address-space pointers, non-64-bit little-endian
  targets, runtime variadic declarations, and `extern "C"` declarations whose
  parameters or result directly or recursively contain fat pointers stay
  fail-closed.
- The algebra codec has a native oracle. A session-owned LIR revision and
  a canonical LIR dump are open.
