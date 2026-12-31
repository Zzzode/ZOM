# LIR

Updated: 2026-12-24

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
  `GlobalLoad`/`FunctionSymbolAddr`/`ZeroInitialize`/`OffsetAddress`/`BoundsCheck`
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
- Phase F4 distinguishes safe references from raw pointers at the LIR/LLVM
  boundary even though both share the opaque `ptr(0)` carrier. `PointerAttributes`
  (`nonNull`, `alignBytes`, `dereferenceableBytes`) is an empty-by-default value
  attached to parameter `Local` slots and to `Function` returns;
  `withInstance`/`withLinkage` preserve the return attributes.
  `ModuleLowerer::referenceAttributes` fills a complete sound record only for
  `ReferenceTypeData` (`&T`/`&mut T`): `nonNull = true`, the referent layout
  alignment, and its non-zero size as `dereferenceableBytes`. A zero-sized
  referent emits `align 1` and zero dereferenceable bytes (the translator never
  emits `dereferenceable(0)`). `RawPointerTypeData`, `str`, the null primitive,
  and function pointers keep empty attributes because they may be null,
  dangling, or underaligned. The translator emits `nonnull`/`align`/
  `dereferenceable` only on module-defined function parameters and returns and
  never on `ExternalSymbol` C declarations; it never emits `noalias`, because
  unsafe code may hold an aliasing raw pointer alongside a safe reference.
  Body `Local` slots are allocas and must carry empty attributes; the
  structural verifier rejects a non-empty record on any body local. The helper
  and the recursive FFI reference walk live in `lir-pointers.cc`; the walk
  covers references, raw pointers, tuples, objects, fixed arrays, slices,
  dynamic arrays, nominal records (through their recipes), and function
  signatures (parameters, result, and raises).
- Pointer comparisons are unsigned address comparisons. `lirComparisonOpFor`
  maps ordering on reference, raw-pointer, null-primitive, and function-pointer
  operands to `ULt`/`ULe`/`UGt`/`UGe`; `Eq`/`Ne` stay sign-independent. The
  structural verifier closes the `Compare` carrier matrix: wide integers admit
  all ten predicates, one-bit integers only equality, floats equality plus
  ordered predicates, pointers equality plus unsigned ordering, and aggregates
  or units are rejected. The LLVM translator additionally fails closed if a
  pointer operand reaches a signed ordering predicate.
- A canonical `Null` constant lowers to `NullPointerConstant` only for the null
  primitive or a `RawPointerTypeData`; a null constant for a reference or
  function-pointer carrier fails closed. A `Return` of a null-pointer constant
  materializes it in a pointer slot and uses `ReturnLocal`, so the return path
  never reaches the integer-constant accessor.
- `Dereference` projections are strictly checked in `lowerPlace`: the input
  semantic type must be `ReferenceTypeData` whose referent, or
  `RawPointerTypeData` whose pointee, equals the projection result type, and its
  carrier must be a pointer. `PointerCast` rvalues require both endpoints to be
  pointer carriers and `checker::checked::pointerCastKind` to agree with the
  recorded `CastKind`. Nested reference chains (`&(&dyn I)` style) are unwrapped
  by a visited-bounded loop in both dynamic-dispatch receiver resolution and
  `markReferences`.
- Overwrite drops through `&mut T` chains match the drop site with a dedicated
  dereference-aware prefix matcher in `lir-drop-lowerer.cc`. Drop-flag tracking
  still never crosses a `Dereference` projection, so a write through a reference
  cannot pollute a local drop flag; the overwrite path keeps the alias-safe
  order stage-RHS, run the old value's destructor, write the new value.
- `ModuleLowerer::declareCFunction` rejects an `extern "C"` result or parameter
  that directly or recursively contains a safe `ReferenceTypeData` (including a
  reference behind a raw pointer, inside a pointed-to record, in a dynamic
  array element, or inside a function-pointer signature's parameters/result/
  raises), in addition to the existing fat-pointer rejection. Raw pointers and
  raw-pointer chains such as `*const *const T` and `*mut *mut T`, including
  self-referential raw-pointer records and plain function pointers, remain
  admitted; the recursive walk uses a visited set to break layout cycles.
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
- Module-scope read-only bindings lower to `GlobalData`. A source binding
  carries its `DefId`, `sourceType`, source symbol, linkage, and visibility;
  helper globals (for example existential constants) carry no source
  `DefId`. Source `const` bindings are addressless: the HIR substitutes their
  constant values and no `GlobalData` is emitted. A non-zero-sized immutable
  `let` emits a read-only `GlobalData` with its natural layout size and
  alignment, its constant value, and the complete zero-padding value. The
  source symbol is `zom.global.` followed by the lowercase hex SHA-256 of the
  ASCII domain `zom.global`, one zero byte, and the canonical definition-key
  bytes. Exported source bindings use external linkage and external
  visibility; module-private bindings use internal linkage and module
  visibility. A zero-sized immutable `let` emits no storage by default; when
  its address is taken, lowering emits a one-byte alignment-one read-only
  sentinel `GlobalData` with `DefId` provenance that is distinct from
  per-function `FrameSentinelStorage`. The structural verifier and the LLVM
  translator reject loads, field accesses, and stores on a sentinel.
  `GlobalLoad` reads a value from a read-only or writable global slot;
  `GlobalAddr` derives a shared reference to an immutable source global, and
  field or fixed-array index projections decompose into `GlobalAddr` plus
  `OffsetAddress` chains. Addressing a writable source global is rejected.
  Imported immutable `let` bindings resolve through the imported signature
  view and lower to `ExternalGlobal`, a declaration-only read-only global
  distinct from defining `GlobalData`. Each `ExternalGlobal` records the
  domain-separated `zom.global.<64hex>` symbol, value carrier, alignment, and
  source `DefId` provenance, carries no initializer or section, and cannot
  duplicate a defining global symbol. `ExternalGlobalLoad` and
  `ExternalGlobalAddr` lower to symbolic loads and addresses of that
  declaration; field and fixed-array projections share the same offset chain
  and zero-sized sentinel rules as defining storage. The structural verifier
  validates symbol digest, type, and alignment agreement, forbids duplicate
  definitions and writes through external globals, and rejects sentinel
  load/store operations. The LLVM translator emits `external constant`
  declarations for them; imported `const` bindings remain value
  substitutions.
- Admitted mutable module static bindings lower to writable `GlobalData` with
  the same domain-separated `zom.global.<64hex>` symbol convention and natural
  layout geometry. A mutable binding with a constant image emits a writable
  `GlobalData` initialized from that image and does not emit a runtime action
  for the image itself. A dynamic binding with no constant image starts as a
  zero-initialized writable slot whose initialization actions are emitted in
  one hidden function `zom.module.init.<64hex>` per action-bearing module; the
  symbol is the SHA-256 of ASCII domain `zom.module.init`, one zero byte, and
  canonical `ModuleKey` bytes. The module initializer has `i32()` signature,
  external linkage, and hidden visibility. It contains the ordered runtime
  actions as straight-line loads, unary and binary operations, aggregate
  construction, and `GlobalStore` instructions targeting the writable source
  binding, followed by return `0`. The root module's `zom.module_init`
  coordinator accepts `i32(i32, ptr(0), ptr(0))` and calls each target symbol
  exactly once in the verified topological plan order, either before the
  selected entry or fallback, or before returning `0` for an init-only
  coordinator. Modules with dynamic actions declare provider symbols through
  `ExternalSymbolKind::ModuleInitializer` hidden external declarations.
  Modules with no dynamic actions retain the zero-action coordinator and
  fallback behavior without hidden initializer symbols. No constructor section
  (`.init_array`, `__mod_init_func`, or `llvm.global_ctors`) is emitted. The
  env-gated test-only trace and fault seams compile to no symbols, calls, or
  branches in default builds.
- Multi-module object emission assigns one independent object to each checked
  MIR module. Modules are ordered by canonical encoded `ModuleKey` bytes, not
  discovery order. The crate root's canonical module key uniquely owns the
  root object `zom.module_init` symbol; dependency objects never define
  `zom.module_init`. Dependency objects define their hidden external
  `zom.module.init.<64hex>` actions when present, and source functions use
  internal linkage. The hosted link plan stages
  `entry.o`, each module object (`module.o` for a single module or
  `module.<name>.o` for multiple modules), and `runtime.a` for the target
  linker.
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
  array, or existential fat pointer, or a safe reference (see the Phase F4
  pointer bullet above); raw pointers and raw-pointer chains pass.
- `lir-function-lowerer.cc` delegates constant integer exponentiation
  legalization and the layout/variant lookup helpers to
  `lir-legalization.cc`. It delegates aggregate constant helpers, place
  lowering for slice and subslice projections, checked slice element
  addressing, and zero-sized/aggregate existential erasure to
  `lir-fat-pointers.cc`, and the safe-reference attribute and FFI reference
  walk helpers to `lir-pointers.cc`.
- The RFC 0006 forced-unwrap edge lowers to the runtime `ExternCall`
  `__zom_panic` with one pointer argument addressing a `ZomPanicInfo`
  aggregate (`kind`, file, line, column, byte start, byte end, message,
  payload, backtrace, task id). The continuation block terminates in
  `Unreachable`. The structural verifier pins the declared entry to the
  `void(ptr)` runtime ABI. LLVM emits a non-returning call immediately
  followed by `unreachable`. The native inspection profile requires the
  runtime symbol when optimization retains a reference. LIR mirrors
  `ZOM_PANIC_FORCED_UNWRAP = 0` and the appended `ZOM_PANIC_FORCED_CAST = 8`
  with named constants; only `!!` has a production lowering until G3.2. The
  abort renderer writes one bounded single-line record to stderr and terminates
  with exit code `101`. The `error-panic` test links the object with the runtime
  archive and checks the record and exit code; `abort-no-cleanup` verifies that a
  same-shaped normal path executes its `deinit` sentinel while the abort edge
  runs no G4 drop glue.
- The structural verifier authenticates the closed runtime symbol set:
  `__zom_panic`, `__zom_abort_panic`, `__zom_task_spawn`, `__zom_task_join`,
  `__zom_alloc`, `__zom_free`, `__zom_heap_alloc`, `__zom_heap_alloc_zeroed`,
  `__zom_heap_realloc`, `__zom_heap_dealloc`, and `__zom_runtime_exit`.
  Normal-path drop cleanup lowers to compiler-side structured glue or a
  module-local vtable drop thunk; no runtime drop declaration is authenticated.
  The RFC 0063 freestanding allocator declarations use `ptr(i64)` for
  `__zom_alloc` and `void(ptr, i64)` for `__zom_free`. The hosted allocator
  declarations use `ptr(i64, i64)` for `__zom_heap_alloc` and
  `__zom_heap_alloc_zeroed`, `ptr(ptr, i64, i64, i64)` for
  `__zom_heap_realloc`, and `void(ptr, i64, i64)` for `__zom_heap_dealloc`.
  The `__zom_heap_*` family remains the hosted managed heap ABI distinct from
  the freestanding `__zom_alloc(size)`/`__zom_free(ptr, size)` entries. An
  unknown runtime symbol fails with `ExternSymbolNotInRuntimeDomain`; a
  malformed allocator signature fails with `CarrierMismatch`. The same
  verifier reserves the `__zom_` prefix against every module-defined function
  symbol (external or internal linkage), so a function definition cannot
  bypass runtime declaration authentication. No allocator statement or
  terminator is added to LIR; see
  [Managed Allocator Runtime ABI](runtime-allocator-abi.md).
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
and receiver dispatch produce typed indirect calls. Phase F4 makes real
references and raw pointers distinct lowering contracts: safe references carry
sound LLVM pointer attributes, pointer ordering is unsigned, null and
dereference/cast endpoints are strictly checked, multi-level dereference and
overwrite drops through `&mut` chains lower, nested reference dispatch unwraps,
and `extern "C"` rejects safe references while admitting raw-pointer chains.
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
fail closed as `UnsupportedFeature`. Entry selection scans non-instance
callables in Built MIR function order. A source function named `entry` or
`main` is a named process entry, with `entry` preferred when both exist. It is
admissible only when its result carrier is an integer, `str`, unit, or a raising
error union and its parameters are either empty or the hosted three-parameter
signature
`(argc: i32, argv: *const *const u8, envp: *const *const u8)` (or the same
three parameters with a unit, string, or raising result). If no admissible named
entry exists, any explicit `main` or `entry` function with an unsupported
signature blocks every fallback. When no named entry exists, selection takes the
first eligible module binding in source-ordinal order, then the first
unreferenced zero-argument free function, then the first unreferenced
zero-argument static method; parameterized functions without the hosted
signature remain object-emission-only and are never selected. An eligible module
binding is a scalar integer, `str`, unit, or raising error union whose success
component is `i32` or unit. A synthesized fallback entry materializes a `const`
binding from its constant value without global storage, loads a non-zero-sized
immutable `let` from its `GlobalData` slot with `GlobalLoad`, and materializes a
zero-sized immutable `let` without loading a sentinel. It returns the original
integer carrier (adapted to `i32` at the LLVM boundary), returns status `0` for
`str` and unit bindings, and decodes a raising result as tag zero success
payload/unit or tag-one residual. The synthesized entry is the nullary
`zom.module_init` function associated with the selected binding's definition.
The process entry `zom.module_init -> i32` for a unit-returning named entry
calls it and returns `0`; for a raising named entry whose success component is
`i32` it returns the tag-zero payload and `1` on a residual, or for a zero-sized
success it returns `0` on tag zero and `1` on a residual. An integer-returning
selected named entry keeps its parameter list (three parameters for the hosted
signature or none for a zero-argument fallback) and is renamed
`zom.module_init`; unit, string, and raising named entries synthesize a
`zom.module_init` wrapper with the selected entry's parameter list (the hosted
three parameters or none for a zero-argument fallback) that forwards locals 1-3
when present to the source function. A module with no selected entry lowers
without `zom.module_init` and remains object-emission-only. A global-only module
still lowers its selected binding as a valid entry.

The source construct inventory is [lowerable-constructs.md](lowerable-constructs.md).
Backend target and execution limits are
[llvm-backend-and-object-emission.md](llvm-backend-and-object-emission.md).

## Verified Guarantees

`LirStructuralVerifier` checks unique function symbols with a safe ASCII
charset (letter or underscore first, then letters, digits, underscores, or
dots), declared slots, dense blocks, reachable and closed control flow, and
call and return carriers. It covers the unsigned operations and runtime `ExternCall`
terminators emitted by the task runtime path. Phase F4 additionally validates
every `PointerAttributes` record (non-empty attributes require an
address-space-zero pointer carrier, alignment is a power of two, and
dereferenceable bytes imply non-null) and enforces the closed comparison
carrier matrix described above. A finding projects an internal incident
before object bytes are written. The verifier also validates global ordinals,
constant carriers, safe unique symbols, linkage/visibility pairing, natural
geometry, source-symbol digest format, sentinel geometry, external read-only
global declaration metadata and provenance, and rejects `GlobalLoad`,
`ExternalGlobalLoad`, field access, or stores through a zero-sized sentinel
pointer or a read-only external global. LLVM independently checks its module
with `llvm::verifyModule`, emits source globals as constant or writable LLVM
globals with matching symbol, linkage, visibility, alignment, and initializer,
lowers `GlobalStore` to writable-global stores only in hidden module
initializer functions, emits `ExternalGlobal` entries as `external constant`
declarations without initializers or sections, emits hidden visibility for
module initializer definitions and declarations, routes the root
`zom.module_init` through the nullary initializer body and an external
signature adapter, verifies the emitted globals against LIR after translation,
and rejects `undef`/`poison` initializers or operands and forbidden
constructor/initializer sections (`llvm.global_ctors`, `llvm.global_dtors`,
`__mod_init_func`, `.init_array`). Native execution tests exercise the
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
- `mir-to-lir-hosted-entry-test.cc` also covers source-ordinal global fallback
  for `const`, immutable `let`, string, zero-sized, and aggregate-projection
  bindings, and the on-demand zero-sized sentinel;
- `lir-verifier-test.cc` covers source/helper/external global metadata, natural
  geometry, sentinel storage rules, external read-only global writes, writable
  module globals, hidden module initializer signature/linkage/metadata,
  coordinator call order and duplicate-call rejection, `GlobalStore` placement
  and writable-target validation, and `GlobalLoad`/sentinel rejection;
- `lir-algebra-codec-oracle-test.cc` pins the empty-registry framing;
- `lir-legalization-test.cc` covers constant pow widths/boundaries and alias
  safety, zero-sized aggregate and error-union compaction, unit entry wrappers,
  and alias-safe error-union staging;
- `mir-to-lir-hosted-entry-test.cc` covers hosted `main(argc, argv, envp)`
  selection, argument forwarding in unit wrappers, rejection of unsupported
  parameterized entry signatures, invalid named-entry fallback blocking in
  either function order, zero-argument helper fallback, read-only global
  fallback ahead of a helper, multiple read-only bindings beside a named entry,
  and `entry`/`main` priority;
- `lir-fat-pointers-test.cc` covers slice carriers and checked indexing,
  fixed-array and slice subslices, zero-sized slices, `BoundsCheck` structural
  verification, nominal aggregate and enum constants, alias-safe construction,
  zero-sized and aggregate existential erasure, dynamic-dispatch argument
  erasure, code-pointer aggregate calls, and nested drop guards;
- `lir-pointers-test.cc` covers safe-reference versus raw-pointer attributes on
  parameters and returns, zero-sized referents, unsigned pointer comparisons
  through hand-built MIR, null-pointer returns, multi-level dereference,
  alias-safe rebuild, dereference-prefix overwrite drops, and the FFI
  reference/raw-pointer containment helpers;
- `unsafe-and-borrows-lir-test.cc` covers raw-pointer loads/stores, pointer
  casts, double-pointer `extern "C"` declarations, and reference attributes;
- `lir-verifier-test.cc` exercises admitted operations and rejects structural
  faults, including the F4 comparison carrier matrix and invalid
  `PointerAttributes` records;
- `lir-verification-failure-test.cc` exercises incident projection.
- Object-emission and native-execution tests exercise the production lowering,
  both structural boundaries, and native behavior, including the
  `multi-module-native` integration fixture with diamond module dependencies,
  imported immutable `let` reads and address-taking, canonical root
  `zom.module_init`, read-only external global sections, byte-identical objects
  across discovery order, and the `module-init-native` and
  `module-init-const-only` fixtures covering dynamic writable initialization,
  panic exit `101`, and zero-action compatibility. `mir-to-lir-test.cc`,
  `lir-verifier-test.cc`, and `llvm-translation-test.cc` cover hidden
  initializer functions, writable global stores, coordinator ordering,
  env-gated trace and panic seams default off, and init-only/fallback shapes.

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
  parameters or result directly or recursively contain fat pointers or safe
  references stay fail-closed. Raw-pointer chains (including double pointers
  and self-referential records) are admitted.
- The LIR/LLVM contract for unsigned pointer ordering and null-pointer
  constants is complete and verified through hand-built MIR/LIR and native
  fixtures, but the current frontend operator/coercion matrix still rejects
  source ordering comparisons on raw pointers (`ZOM4029`) and direct `null`
  coercion into a raw-pointer type (`ZOM4009`); source-level admission of those
  forms is a later frontend step. Nested reference method receivers also remain
  blocked by the existing `ZOM4125` dispatch limitation even though the LIR
  receiver walk unwraps reference chains.
- The algebra codec has a native oracle. A session-owned LIR revision and
  a canonical LIR dump are open.
- Milestone 4 body assignments to mutable module bindings, mutable borrows of
  mutable bindings, exported mutable bindings, and user-level failing
  initializer control flow remain OPEN and fail closed in MIR and LIR;
  cross-module source function calls remain outside this slice.
