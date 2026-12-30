---
rfc: 70
title: Module Initialization Mutable Globals And Const Evaluation
type: language
status: ACCEPTED
author: ZOM Compiler Team
review-manager: rfc
required-owners: [rfc, lexer-parser, binder-checker, module-system, error-system, concurrency, ir-backend, runtime-memory, spec-audit, verification]
approvers: [rfc, lexer-parser, binder-checker, module-system, error-system, concurrency, ir-backend, runtime-memory, spec-audit, verification]
created: 2026-12-25
updated: 2026-12-27
area: language
requires: [4, 6, 7, 8, 21, 43, 46, 56, 62, 63, 68, 69, 71]
supersedes: []
superseded-by: []
discussion: docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#discussion-record
decision: docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#decision-record
implementation: TBD
tracking-issue: docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md
---

# RFC 0070: Module Initialization Mutable Globals And Const Evaluation

## Summary

This RFC defines the module-scope value contract for ZOM: storage-backed
immutable and mutable module bindings, compile-time `const` evaluation, the
deterministic initialization plan that runs all module initializers before
`main` or `entry`, and the ownership, concurrency, and process-exit boundaries
that make those globals sound in safe code.

It is written on the real baseline
`5a557de21b813a1a6e0035c4553da6f0d90bd66b` (the develop head that includes the
baseline module-initializer alignment change, the RFC 0046 abort panic renderer
and exit code `101` landed by PR #112 in commit `8488200d`, and the RFC 0071
formal verification framework document landed in commit `1fd7ac60`). On that
baseline ZOM accepts
module-scope `let`, `mut`, and `const` declarations, classifies scalar literal
initializers, lowers each declaration to a standalone
`MirFunctionKind::ModuleInitializer` function that returns a constant value,
and selects at most one module initializer as the process-entry fallback. It
does not allocate global storage, does not execute initialization actions
before a named `main` or `entry`, does not fold constant expressions, and
cannot schedule multiple initializers or order them across modules.

This proposal is `ACCEPTED` as of 2026-12-27 with all ten required owners
approved. The accepted design baseline records develop commit
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117, after commit `878cd911`),
where the targeted RFC 0070 Layer 4 specification and harness landed, and the
frozen remediation commit `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, which
strengthens the normative safety invariants and trace cross-validation; the
historical baseline facts above are preserved as written.

The RFC 0071 Layer 4 protocol model check and trace-validation evidence was a
mandatory P0 gate for `ACCEPTED`, applied as an owner-approved two-stage
evidence gate. Stage A (`ACCEPTED` design gate) requires a checked TLA+/TLC
(or Apalache/Quint) protocol specification under
`docs/formal/specs/rfc-0070-module-initialization/` with declared bounds and
pinned tool identities, anti-vacuity cover and reachability checks, seeded
protocol and trace mutation negatives, a pinned NDJSON trace schema, and
golden-protocol trace replay (`evidence_class: "golden-protocol"`), while
explicitly recording `live_implementation_trace: "not-emitted-before-acceptance"`
as a deferred gap in `tests/formal/assurance-manifest.json`; it is never waived
by unit, lit, native, or log-matching tests and never silently skipped. Stage A
is satisfied on `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117) and
strengthened on `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`: the TLA+/TLC
specification, harness, assurance manifest, and CI Tier 0 and Tier 1 jobs are
present and CI-verified green. Stage B (Milestone 3 implementation gate)
requires Milestone 3 to emit test-only compiler/runtime execution traces
conforming to the pinned NDJSON schema and pass live trace replay
(`evidence_class: "live-implementation"`) against `TraceReplay.tla`, retiring
that deferred gap before Milestone 3 can close; it remains OPEN and is
preserved as a mandatory Milestone 3 blocker. RFC 0071 remains a DRAFT
framework on develop; its Layer 3a/Layer 3b harnesses under `tests/formal/**`
are staged and not yet created, and this RFC does not claim they exist.

The accepted decision is a phased contract (Milestone 1 through Milestone 4):

1. Module-scope `const` is a compile-time value with no addressable storage;
   immutable module `let` is addressable read-only static data; mutable module
   `mut` is writable global storage. Module storage admits only `Copy` types
   with no drop obligations, and module globals are never dropped or
   deinitialized at process exit.
2. Each module's initialization actions execute in strict source declaration
   order. Cross-module dependencies form a static acyclic graph executed in
   deterministic topological order before the named entry. A cycle is a
   compile-time source diagnostic, not an internal incident. The crate's
   synthetic `zom.module_init` coordinator invokes the ordered module
   initializers and then the named entry; it never relies on platform
   `.init_array`, `__mod_init_func`, or `llvm.global_ctors` ordering. A panic
   during initialization terminates immediately with exit status `101` under
   RFC 0046 without calling `main` or any later initializer.
3. Constant evaluation is a pure, deterministic, bounded checker pass that
   produces canonical `ConstantEvaluationFact` values with dependency closures,
   admits scalars first and fixed arrays, structs, and enums in a layered
   contract, and reports every user-reachable failure (overflow, non-finite
   float, division by zero, bounds, size or step budget) as a deterministic
   source diagnostic rather than a checker invariant.
4. The three residual baseline gaps are closed in Milestone 1: array element range
   errors propagate as their exact source diagnostic (`ZOM4077` for
   `let values: [u8; 2] = [1, 256];` instead of collapsing to the generic
   `ZOM4104`), invalid UTF-8 escape payloads are rejected at the lexer source
   boundary instead of reaching a checker invariant, and the entry-priority
   documentation plus the unreachable `"-inf"` literal branch are aligned and
   removed.

## Motivation

Chapter 6 of the specification already separates compile-time constants from
runtime bindings: `mut` is a mutable runtime binding, `let` is an immutable
runtime binding, and `const` is a compile-time constant whose initializer must
be evaluable by the constant evaluator
(`docs/spec/chapters/06-declarations.md:86-110`). The same chapter states that
`const` has no stable storage address and that storage-backed global objects are
intentionally separate from `const`
(`docs/spec/chapters/06-declarations.md:237-242`). It also documents aggregate
and computed `const` examples (`docs/spec/chapters/06-declarations.md:226-235`)
that the current compiler rejects with `ZOM4104`.

The baseline implements only a narrow, asymmetric slice:

- `DefinitionSignatureBuilder::buildBinding` accepts module-scope values only
  when the initializer is a scalar literal, a binary expression of two scalar
  literals (type-checked but never folded), or an array literal of scalar
  literals (element type classification only)
  (`compiler/checker/facts/signature-item-bindings.cc:221-411`). Every other
  well-typed initializer reports `ModuleInitializerSemanticsUnavailable`
  (`ZOM4104`) at `compiler/checker/facts/signature-item-bindings.cc:347-350`.
- `constant_evaluation::evaluateScalar` copies a single `CheckedLiteralFact`
  into a `ConstantEvaluationFact` with an empty dependency map
  (`compiler/checker/facts/constant-evaluation.cc:10-22`), and HIR requires
  that dependency map to be empty
  (`compiler/hir/build/hir-builder.cc:1053-1056`). No arithmetic folding,
  dependency closure, or aggregate constant value exists.
- HIR retains module-scope values as `HirValueDeclaration`
  (`compiler/hir/hir-module.h:862-877`) sorted by source byte span
  (`compiler/hir/build/hir-builder-materialize.cc:28-56`), but requires the
  initializer to be a scalar literal (`compiler/hir/build/hir-builder.cc:969-976`)
  and materializes a `HirScalarLiteralExpression` only
  (`compiler/hir/build/hir-builder-materialize.cc:54-56`).
- Built MIR turns each HIR value declaration into one single-block
  `MirFunctionKind::ModuleInitializer` function that initializes a
  `ModuleInitializerResult` local from a constant and returns it
  (`compiler/mir/build/recursive-mir-builder.cc:863-887`,
  `compiler/mir/built-mir.cc:1004-1008`). Functions are sorted by owner
  identity bytes (`compiler/mir/built-mir.cc:197-201`), so source declaration
  order is not preserved in the function vector.
- LIR entry selection treats the first eligible module initializer as a
  fallback process entry behind a named `entry` or `main`
  (`compiler/lir/lir-module-lowerer.cc:878-948`). With a named `main`, no
  module initializer is called at all; with no named entry, exactly one
  initializer is renamed `zom.module_init` or wrapped
  (`compiler/lir/lir-module-lowerer.cc:1228-1244,1316-1390`) and its value
  becomes the process status. There is no global storage slot, no sequence of
  initialization actions, and no cross-module initialization.
- LIR `GlobalData` and `GlobalStorageClass` exist
  (`compiler/lir/lir-module.h:993-1002,1298-1324`), but production callers add
  only read-only constant data for zero-sized data and aggregate constants
  (`compiler/lir/lir-fat-pointers.cc:166-180,915-944`) and frame sentinels
  (`compiler/lir/lir-function-lowerer.cc:139-149`). LLVM emits every global as
  a private global variable whose `isConstant` flag follows the storage class
  (`compiler/backend/llvm/llvm-translator.cc:524-544`). No source module binding
  owns a global slot.
- Native object emission accepts exactly one module
  (`tools/zomc/zomc-native.cc:193-198`), so multi-module initialization has no
  producer even for static data.

The host startup path is already concrete and deterministic: `runtime/entry.c`
provides the hosted C `main(argc, argv, envp)` that forwards to the ZOM symbol
`zom.module_init` (spelled `_zom.module_init` on Darwin) and passes its status
to `__zom_runtime_exit` (`runtime/entry.c:7-21`). LLVM adapts a nullary or
non-`i32` integer-returning `zom.module_init` into the fixed
`i32(i32, ptr, ptr)` ABI (`compiler/backend/llvm/llvm-translator.cc:409-441`),
and `docs/design/ir/lir.md:289-304` describes the entry wrappers but not the
baseline module-initializer priority or fallback rules.

Three review residuals remain in the baseline and block a clean module
initialization contract:

1. The module-scope array element classifier discards a non-`EmittedFacts`
   element result with `break`
   (`compiler/checker/facts/signature-item-bindings.cc:327-331`). When an
   element literal is out of range for the element hint, the emitter returns
   `CheckedFactsSourceRejected` with `BodyLiteralOutOfRange`
   (`compiler/checker/facts/scalar-literal-facts.cc:522-558`), but the loop
   drops it and the initializer falls through to `ZOM4104`
   (`compiler/checker/facts/signature-item-bindings.cc:347-350`). The baseline test
   records `let values: [u8; 2] = [1, 256];` as
   `ModuleInitializerSemanticsUnavailable`
   (`tests/unittests/compiler/checker/facts/signature-facts-source-test.cc:918-932`),
   not as the element's `ZOM4077` range error.
2. The lexer produces ill-formed UTF-8 payloads for valid-looking escapes:
   `\xFF` inserts the raw byte `0xFF`
   (`compiler/lexer/lexer.cc:1403-1423`), `\u{D800}` is accepted because the
   Unicode escape check only rejects values above `0x10FFFF`
   (`compiler/lexer/lexer.cc:1443-1487`), and `encodeUtf8` encodes a surrogate
   code unit as three raw UTF-8-shaped bytes
   (`compiler/syntax/utils.cc:64-86`). `scalar-literal-facts.cc` then detects
   the invalid UTF-8 in `isValidUtf8` (`compiler/checker/facts/scalar-literal-facts.cc:292-326`)
   and returns a checker invariant rejection for both strings
   (`:662-666`) and characters (`:676-680`). A user typo therefore surfaces as
   a compiler incident instead of a source diagnostic.
3. `docs/design/ir/lir.md:289-304` does not describe the module-initializer
   fallback order that the baseline implemented, and
   `compiler/checker/facts/scalar-literal-facts.cc:592` tests
   `value == "-inf"_zc`. The lexer parses only unsigned numeric token text and
   normalizes it with `parseAs<double>` (`compiler/lexer/lexer.cc:1046-1064`);
   the sign is a separate unary operator, so a float token never starts with
   `-` and the `"-inf"` clause is unreachable.

These questions are observable and hard to reverse: globals become part of the
native object layout and symbol contract, initialization order becomes a
program-visible guarantee, and `const` evaluation becomes a canonical fact
family consumed by HIR and MIR. They must be designed before implementation
rather than discovered milestone by milestone.

## Goals

- Separate `const` value substitution, immutable `let` read-only static
  storage, and mutable `mut` global storage with explicit layout, alignment,
  addressability, mutability, and initialization rules.
- Define a deterministic module initialization plan: strict source order within
  a module, dependency-ordered topological order across modules with a
  deterministic tie-break, static rejection of initialization cycles, and
  execution before the named entry through a compiler-emitted coordinator.
- Define the ownership, drop, exit, and `Send`/`Sync` boundaries for module
  storage, including the RFC 0062/0063 data-race gate for mutable globals.
- Define a layered, pure, deterministic, bounded constant evaluation contract
  covering scalars, fixed arrays, structs, and enums, with source diagnostics
  for every deterministic failure mode and canonical dependency facts.
- Fix the three residual baseline items: array element error propagation on the
  signature rail, invalid UTF-8 escape payload normalization at the lexer
  boundary, and the entry-priority documentation plus unreachable `"-inf"`
  branch cleanup.
- Split the implementation into independently reviewable milestones (Milestone 1 through
  Milestone 4) with concrete repository paths, test lanes, and acceptance evidence.

## Non-Goals

- No garbage collection, weak references, finalizers, or runtime object
  headers for globals.
- No source-level `new`/`delete`, heap allocation, dynamic arrays, slices, or
  references to local stack values escaping into module storage; borrows of
  static module storage itself (`&BINDING` and `&mut BINDING`) remain governed
  by the storage-class and concurrency rules in this RFC.
- No change to member-scoped `const` (`ZOM4134`), module-scope destructuring
  (`ZOM4135`), extern variable declarations (`ZOM4127`), or module-scope
  missing initializers (`ZOM4087`).
- No module-scope executable statements or bare anonymous top-level
  expressions. They stay outside this RFC's admitted surface and continue to
  be rejected by baseline
  `compiler/checker/facts/signature-facts-builder.cc:539-579` with
  `ZOM4105 ModuleStatementSemanticsUnavailable`
  (`compiler/diagnostics/defs/diagnostics-checker.def:137-138`); existing
  conformance fixture
  `tests/conformance/corpus/13-modules/module_executable_statement_neg_27.zom`
  and its expectations remain unchanged. Fallback candidates are strictly
  named module-scope binding declarations (`let`, `mut`, and `const`).
- No exit-time `deinit`, destructor, or `atexit` hook for module globals.
- No platform `.init_array`, Mach-O `__mod_init_func`, or
  `llvm.global_ctors` based initialization.
- No unwind cleanup, `catch_unwind`, or change to the RFC 0046 exit-`101`
  abort contract.
- No thread-local storage, dynamic loader registration, or lazy first-access
  initialization.
- No function calls, allocation, I/O, spawning, `await`, or unsafe blocks in
  module initializer expressions in Milestone 3; those need a separate purity and
  call-graph contract.
- No cross-crate dynamic initialization coordinator in Milestone 3; dynamic module
  initializers in non-root crates fail closed until a package-DAG coordinator
  lands.
- No synchronized mutable globals (`Mutex<T>`, `Atomic*`) before RFC 0063
  lands those types; Milestone 4 defines the fail-closed gate and the future
  extension point.

## Prior Art

### Rust `const`, `static`, and `static mut`

Rust separates `const` (a compile-time value inlined at use sites, no stable
address) from `static` (a single storage location with a stable address).
Immutable `static` values can be shared across threads only when the type is
`Sync`; mutable statics require explicit `unsafe` access, and statics do not
run destructors at process exit. Rust constant evaluation is pure, rejects
non-deterministic operations and host-specific behavior, reports overflow and
division by zero as compile errors, and enforces a long-running evaluation
limit.

ZOM copies the `const` versus storage-backed binding separation that Chapter 6
already states, the `Sync` requirement for sharing a global reference across
tasks, the purity and deterministic-error requirements for constant
evaluation, and the no-destructor-at-exit rule. ZOM does not adopt bare
`static mut`: safe ZOM code must not be able to race on a mutable global, so
Milestone 4 admits mutable globals only for non-task-capable programs and leaves
cross-task mutation to synchronized `Sync` containers from RFC 0063.

### Go package initialization

Go computes package-level variable initialization order statically: a variable
that depends on another is initialized after it; independent variables are
initialized in declaration order, with the file order fixed by the compiler;
cyclic initialization dependencies are compile errors; `init` functions run in
the resulting order before `main`. Go deliberately avoids C-style linker
constructor ordering.

ZOM copies the static dependency analysis, the declaration-order tie-break
within a module, the compile-time cycle rejection, and pre-`main` execution.
ZOM improves on file-order dependence by defining a canonical module key
tie-break and by recording one explicit initialization plan that LIR verifies,
instead of relying on source discovery or linker traversal order.

### C++ `constexpr` and dynamic initialization

C++'s `constexpr` model proves the mature compile-time subset: side-effect-free
evaluation of literals, operators, constant references, arrays, and aggregates
with deterministic diagnostics. Dynamic initialization of namespace-scope
objects across translation units, however, is the canonical static
initialization order fiasco: the order is unspecified across translation
units, and platform `.init_array` or `.ctors` sections inherit linker ordering
assumptions.

ZOM copies the bounded pure evaluation model and deterministic diagnostics,
but rejects platform constructor sections as an ordering mechanism. Ordering
must be represented in verified LIR and emitted as explicit calls from the
crate coordinator.

### Zig container-level `comptime` and globals

Zig evaluates `comptime` values with explicit constraints and no hidden runtime
constructors; container-level variables have deterministic alignment and
initialization without C++-style order fiasco. ZOM adopts the no-hidden-
constructor stance and explicit alignment/storage metadata, while keeping a
smaller, explainable constant-evaluator subset layered over ZOM's existing
literal and type facts rather than adopting a general compile-time execution
language.

### Swift lazy global initialization

Swift initializes global variables on first access through a once-guard.
ZOM rejects this model for the first contract because observable first-access
timing, hidden synchronization state, and initialization recursion complicate
data-race and determinism guarantees. Deterministic initialization before the
entry is simpler to verify and matches the existing `zom.module_init` startup
path.

## Guide-Level Explanation

Module-scope declarations express three different things:

```zom
// Compile-time constant: no storage address, substituted at use sites.
const MAX_ITEMS: u32 = 4 * 1024;

// Immutable module binding: addressable read-only static storage.
let lookup: [u8; 4] = [1, 2, 3, 4];

// Mutable module binding: addressable writable global storage.
mut counter: i64 = 0;
```

`const` is evaluated at compile time. Its initializer may be a literal, a
constant expression over other constants, or, once the aggregate layer lands,
a fixed-array, struct, or enum value built from constant elements. A `const`
has no stable address: taking a reference to it or assigning to it is invalid.
`const` is still a value: using it as an argument or in an expression yields
the evaluated value.

An immutable module `let` has a stable address and occupies read-only static
data. Its initializer must be evaluable at compile time in this contract; ZOM
does not use a hidden runtime step to initialize immutable globals. Reads are
unrestricted in the owning module subject to visibility, and `&BINDING` is an
ordinary shared reference. Sharing that reference across a task boundary
requires the binding type to be `Sync`, exactly as RFC 0062 requires for
`&T`.

A mutable module `mut` binding occupies writable static storage. Its
initializer is either compile-time evaluable (embedded in the writable data
image) or a restricted runtime initializer executed during the module
initialization phase. Assignment updates the global slot; ordinary code in the
main thread can read and write it. Because direct global mutation has no
borrow or lock synchronization, a program that contains task constructs cannot
contain mutable module bindings in Milestone 4; mutable state shared with tasks must
later be wrapped in the explicitly `Sync` containers defined by RFC 0063.

Module-scope declarations execute in source order within a module:

```zom
mut base: i64 = 10;
mut derived: i64 = base + 1;   // dynamic initializer: base is initialized first
let snapshot: i64 = 10;        // constant-evaluable: read-only static data
```

`base` and `derived` are writable slots. `derived` reads `base`, so it cannot
be constant-folded and is emitted as a dynamic initialization action at its
source position. `snapshot` is constant-initialized into read-only data.

Module scope admits declarations, not executable statements. A bare assignment,
control-flow statement, or bare anonymous top-level expression remains rejected
with `ZOM4105 ModuleStatementSemanticsUnavailable`; it is never a module
initializer or fallback candidate.

When a crate has a named entry, the compiler emits a coordinator that runs all
module initialization actions in deterministic order and then calls the named
entry. The existing hosted runtime continues to call
`zom.module_init(argc, argv, envp)`; only the compiler-generated body of that
symbol changes to include the initialization phase. If no named entry exists,
the existing zero-argument fallback rules are retained, with fallback
candidates restricted to named module-scope binding declarations (`let`, `mut`,
and `const`) selected in source order; the fallback value is loaded from its
global slot for storage-backed `let`/`mut` or materialized without storage for
`const`, and each initializer executes once as part of the initialization plan.
A program with no dynamic initialization action keeps the single-callable
baseline wrapper shape.

If an initializer panics, execution stops immediately: the process writes the
RFC 0046 panic record, exits with status `101`, and never calls `main` or any
later module initializer.

## Reference-Level Design

### Baseline Status At 5a557de2

The baseline commit `5a557de21b813a1a6e0035c4553da6f0d90bd66b` includes the
baseline module-initializer alignment change, the landed RFC 0046 abort panic
renderer and exit code `101` (`runtime/panic.c`), and the RFC 0071 formal
verification framework document. The following table pins what exists
today and what this RFC changes.

| Concern | Baseline evidence at `5a557de2` | Contract in this RFC |
|---|---|---|
| Module value syntax and categories | `mut`/`let`/`const` at module scope, Chapter 6 (`docs/spec/chapters/06-declarations.md:86-110`); missing initializer `ZOM4087` (`compiler/checker/facts/signature-item-bindings.cc:198-220`); member `const` `ZOM4134` (`:109-131`); destructuring `ZOM4135` (`:139-166`) | Same syntax and existing rejections; `const`, immutable `let`, and mutable `mut` gain distinct storage and evaluation contracts |
| Module-scope executable statements | Every module-scope executable statement or bare anonymous top-level expression reports `ZOM4105 ModuleStatementSemanticsUnavailable` (`compiler/checker/facts/signature-facts-builder.cc:539-579`, `compiler/diagnostics/defs/diagnostics-checker.def:137-138`); conformance fixture `tests/conformance/corpus/13-modules/module_executable_statement_neg_27.zom` asserts `ZOM4105` | Unchanged in every milestone: remains rejected with `ZOM4105`, never a module initializer or fallback candidate; fallback candidates are only named module-scope `let`/`mut`/`const` binding declarations |
| Signature initializer admission | Scalar literals, scalar binary type rules, array element type classification only (`compiler/checker/facts/signature-item-bindings.cc:221-411`); everything else `ZOM4104` (`:347-350`) | Layered const evaluation for `const` and immutable `let`; restricted runtime initializers for `mut`; array element errors propagate exactly |
| Constant facts | `evaluateScalar` copies one literal with an empty dependency map (`compiler/checker/facts/constant-evaluation.cc:10-22`); HIR requires empty dependencies (`compiler/hir/build/hir-builder.cc:1053-1056`) | Evaluator folds scalar operations and aggregates into canonical values with transitive `DefId` dependency digests; HIR verifies the exact closure |
| HIR value declaration | `HirValueDeclaration` (`compiler/hir/hir-module.h:862-877`); requires scalar literal initializer (`compiler/hir/build/hir-builder.cc:969-976`); materializes `HirScalarLiteralExpression` (`compiler/hir/build/hir-builder-materialize.cc:42-56`) | Retains declaration kind, storage class, initializer expression/value, source ordinal, and dependency closure; aggregate constants and runtime initializer expression nodes are admitted by milestone |
| Built MIR module initializers | One `MirFunctionKind::ModuleInitializer` per HIR value declaration (`compiler/mir/built-mir.cc:1004-1008`); single-block constant return (`compiler/mir/build/recursive-mir-builder.cc:863-887`); functions sorted by owner bytes (`compiler/mir/built-mir.cc:197-201`) | Explicit initialization manifest/ordinal and action records; global write actions and module initialization function symbols; source order no longer inferred from function vector order |
| LIR entry selection | Named `entry`/`main` first; invalid named entry blocks fallback; first eligible module initializer is fallback ahead of a free function (`compiler/lir/lir-module-lowerer.cc:878-948`); one selected callable renamed `zom.module_init` or wrapped (`:1228-1244,1316-1390`) | Named entry stays first; all module init actions run before the named entry through a synthetic coordinator; fallback module initializer is selected by source ordinal and executes once |
| Global data | `GlobalData`/`GlobalStorageClass` model (`compiler/lir/lir-module.h:993-1002,1298-1324`); every source/global `GlobalData` produced by LIR is read-only (`compiler/lir/lir-fat-pointers.cc:166-180,915-944`); separately, per-function zero-sized frame sentinel globals may be `Writable` when they back a mutable zero-sized receiver/local (`compiler/lir/lir-function-lowerer.cc:138-151`, `compiler/lir/lir-drop-glue.cc:663-673`); LLVM emits private `.global` with `isConstant` from storage class (`compiler/backend/llvm/llvm-translator.cc:524-544`) | Immutable module bindings map to read-only `GlobalData`; mutable module bindings map to writable `GlobalData` only in Milestone 4; source-module globals carry identity provenance; frame sentinels remain compiler-generated zero-sized helpers and are not module globals |
| Runtime startup | `runtime/entry.c:7-21` calls `zom.module_init(argc, argv, envp)` then `__zom_runtime_exit(status)`; `runtime/process.c:10-15` uses libc `exit`; LLVM adapts entry ABI (`compiler/backend/llvm/llvm-translator.cc:409-441`) | Runtime entry and link contract stay unchanged; coordinator is generated in LIR; no `.init_array` or `llvm.global_ctors` producer exists or is added |
| Native multi-module emission | `buildNativeObject` requires exactly one checked MIR module (`tools/zomc/zomc-native.cc:193-198`) | Milestone 3 supports multi-module per-module emission with a crate coordinator and deterministic init/global symbols |
| Panic path | Landed by PR #112 (commit `8488200d`): `runtime/panic.c` renders the RFC 0046 single-line record with fixed `kPanicBufferSize = 8192` (fixed stack buffer `char buffer[kPanicBufferSize]` at `:255`), a process-wide atomic spin lock, and exit code `101` (`kPanicExitStatus = 101`, `:44`; `zomExitGroup(101)` at `:269`, `_exit(101)` at `:271`, `_Exit(101)` at `:273`); `runtime/panic.h:57-62` states the bounded single-line and exit-`101` contract; `docs/spec/chapters/11-error-handling.md:115-142` already documents the record, 8,192-byte bound, and no-cleanup abort path; RFC 0046 forced-cast lowering remains separate and is not required by this RFC | Initialization panic follows the landed RFC 0046 abort path: deterministic stderr record and exit code `101`, no cleanup, no `main`, no later initializer; Milestone 3 native tests assert the landed renderer and status `101` |
| Formal verification framework | RFC 0071 DRAFT is present on develop (commit `1fd7ac60`), defining Track A Layers 1-5, the change-triggered matrix, and the staged plan; `tests/formal/**`, `docs/formal/**`, `formal/lean/**`, and `tests/formal/assurance-manifest.json` do not exist yet | RFC 0071 Layer 4 protocol model checking and trace validation is a mandatory P0 blocker before `ACCEPTED`; Layer 3a Alive2/translation validation and Layer 3b MIR reference differential oracle are required for lowering milestones; Layer 1 CBMC applies only if a milestone changes `runtime/**` C units; staged honesty and fail-closed gates apply |
| Array element error path | Element loop breaks on any non-`EmittedFacts` result (`compiler/checker/facts/signature-item-bindings.cc:327-331`); baseline test expects `ZOM4104` for `[u8; 2] = [1, 256]` (`tests/unittests/compiler/checker/facts/signature-facts-source-test.cc:918-932`) | Milestone 1 propagates the element's source rejection (`ZOM4077` for out-of-range, `ZOM4050` for type mismatch) at the element span |
| Invalid UTF-8 escapes | Lexer accepts high-byte `\xNN` (including `\xC3\xA9`-style byte sequences) and surrogates via `\u`/`\u{}` (`compiler/lexer/lexer.cc:1395-1423,1443-1487`); checker returns invariant rejection (`compiler/checker/facts/scalar-literal-facts.cc:652-680`) | Milestone 1 rejects all high-byte `\xNN` and surrogate escapes in the lexer as source diagnostics (`ZOM2115`/`ZOM2116`); checker keeps its UTF-8 check only as defense in depth for non-lexer ASTs |
| Entry/global documentation | `docs/design/ir/lir.md:289-304` omits module-initializer priority; `"-inf"` branch at `compiler/checker/facts/scalar-literal-facts.cc:592` is unreachable from the lexer | Milestone 1 aligns `lir.md` entry priority and deletes the dead branch |

### Module-Scope Storage Classes

ZOM spells a mutable binding with `mut`; there is no `let mut` source form
(`docs/spec/chapters/06-declarations.md:92-108`). The three module-scope value
forms are distinct:

| Property | `const` | Immutable module `let` | Mutable module `mut` |
|---|---|---|---|
| Semantic role | Compile-time value | Addressable immutable static slot | Addressable mutable global storage |
| Initializer requirement | Must be constant-evaluable; runtime calls, allocation, I/O, non-deterministic operations, ordinary calls rejected | Must be constant-evaluable in Milestone 2/Milestone 3; no hidden runtime initialization | Constant-evaluable image initialization or restricted runtime initializer in Milestone 3 |
| Runtime storage | None; value substituted at use sites and materialized transiently if an application ABI needs a value in memory | One read-only `GlobalData` slot with stable address | One writable `GlobalData` slot with stable address |
| Addressability | Not a place; any shared or mutable borrow or explicit address-of expression reports proposed `ZOM4191` (`ConstantAddressUnavailable`), and assignment reports existing `ZOM4024` (`CannotMutateImmutableVariable`) | Place; `&BINDING` allowed; `&mut BINDING` and assignment rejected with `ZOM4024` (`CannotMutateImmutableVariable`) | Place; read and write allowed in non-task code; `&mut` allowed in non-task code |
| Visibility | Existing `export` surface rules; exported `const` substitutes the verified value for importers | `export` exposes read-only data through the existing module interface | Milestone 4 rejects `export mut` (fail-closed) until synchronized globals exist |
| Ownership type constraint | Layered to Copy/value types in Milestone 2; no drop obligations | Requires `T: Copy` and no drop obligations; otherwise proposed `ModuleStorageTypeUnsupported` | Same `Copy`/no-drop constraint in Milestone 4 |
| Cross-task use | Value copied at use; no shared storage address | `&BINDING` crosses only when `T: Sync`; direct read in task context requires `T: Sync` | Rejected in task-capable programs by the Milestone 4 gate |
| Exit behavior | No storage, no cleanup | Never dropped at exit | Never dropped or deinitialized at exit |

The `Copy` requirement is conservative for the first milestones: every type admitted
by scalar literals and the fixed-array/aggregate constant layers has only
value fields. Module-scope storage of a `Linear` type or a type with declared
`deinit` or structural drop components is rejected with the proposed
`ModuleStorageTypeUnsupported` diagnostic rather than silently creating a
global with no drop owner. A future RFC may extend module storage to owning
types once a deterministic exit and synchronization contract exists.

`const` differs from immutable `let` in addressability, not in evaluation: both
require constant-evaluable initializers and produce immutable values. A `const`
is never assigned storage identity; an immutable `let` is a real read-only
object. This preserves Chapter 6's statement that a `const` has no stable
storage address and that storage-backed globals are separate
(`docs/spec/chapters/06-declarations.md:240-242`).

### Layout, Alignment, And Static Data Representation

Every storage-backed module binding has a natural target layout:

- The size and alignment are the verified layout of its declared type for the
  selected target (`TargetSpecId`), using the same layout recipes that carry
  function locals and aggregate constants. User-specified custom alignment is
  not part of this RFC.
- A zero-sized module binding owns no observable bytes. If its address is
  taken, the lowerer uses a module-private one-byte sentinel with alignment 1:
  `GlobalStorageClass::ReadOnly` for an immutable module `let`, and
  `GlobalStorageClass::Writable` for a mutable module `mut` only so `&mut`
  yields a valid aligned pointer; no byte is ever read from or written through
  the sentinel. The immutable sentinel is consistent with the existing
  zero-sized read-only data global (`compiler/lir/lir-fat-pointers.cc:166-180`)
  and the LIR zero-sized aggregate rule (`docs/design/ir/lir.md:133-138`); the
  writable form is already accepted by the verifier/LLVM for per-function
  frame sentinels that back mutable zero-sized receivers
  (`compiler/lir/lir-function-lowerer.cc:138-151`,
  `compiler/lir/lir-drop-glue.cc:663-673`).
- At baseline, no source module global is writable: LIR emits source globals
  only as read-only data (`compiler/lir/lir-fat-pointers.cc:166-180,915-944`).
  `GlobalStorageClass::Writable` exists for compiler-generated per-function
  frame sentinels of mutable zero-sized receivers, which have no source
  `DefId` provenance and are not initialization plan targets. Immutable module
  storage lowers to `GlobalData` with `GlobalStorageClass::ReadOnly`; mutable
  source module storage in Milestone 4 lowers to `GlobalStorageClass::Writable` with
  `DefId` identity provenance, and the verifier distinguishes the two cases by
  that provenance. The LLVM translator continues to set `isConstant` from the
  verified storage class (`compiler/backend/llvm/llvm-translator.cc:536-539`).
- A writable global whose initializer is constant-evaluable is emitted with
  that constant as its static initializer. A writable global whose initializer
  is dynamic is emitted with a canonical zero value and is assigned by exactly
  one initialization action before any user code observes it.
- A `GlobalData` entry for a source binding carries its declaring `DefId`
  identity provenance and a deterministic symbol name. The symbol is
  `zom.global.` followed by the lowercase hex SHA-256 of the domain-separated
  input: ASCII domain `"zom.global"`, one NUL byte, then the canonical
  `DefinitionKey` bytes. Consumer and producer agree because both derive the
  name from the same canonical target definition identity. The name is safe
  ASCII (`[a-z0-9.]` in the suffix), never starts with `__zom_`, and is
  unique per definition. Exported bindings use external linkage; crate- or
  module-private bindings use internal linkage. A missing or ambiguous
  identity fails closed before emission.
- Module initialization functions use `zom.module.init.` followed by the
  lowercase hex SHA-256 of the domain-separated input: ASCII domain
  `"zom.module.init"`, one NUL byte, then the canonical `ModuleKey` encoded
  bytes. Each emitted `zom.module.init.<digest>` function has `external`
  linkage and `hidden` visibility so the crate coordinator in another object
  can resolve it at static link time without exporting it in the dynamic
  symbol table; it is emitted once per module with runtime actions. The crate
  entry coordinator keeps the existing `zom.module_init` symbol with external
  default visibility and the exact `i32(i32, ptr(0), ptr(0))` ABI consumed by
  `runtime/entry.c`.
- `LirStructuralVerifier` gains checks for global symbol validity and
  uniqueness, one-based global ordinals, storage-class legality, alignment
  (zero or power-of-two; zero-sized sentinel alignment 1), layout ownership,
  and that a writable global's initializer is either its constant image or the
  canonical zero value when an initialization action writes it. It also
  requires every `zom.module.init.<digest>` function to be unique, to carry
  `external` linkage and `hidden` visibility, and to be called only by the
  verified coordinator in plan order; the LLVM translator must emit that
  linkage and hidden visibility and reject a mismatch before object emission.
  The closed runtime `__zom_` domain is unchanged; module init and global symbols
  live in the `zom.` namespace and remain subject to the existing safe
  function-symbol charset and reserved-domain checks
  (`docs/design/ir/lir.md:202-229,312-323`).

### Ownership, Drop, And Process-Exit Boundary

Module storage has static lifetime. It is never moved, never expires, and is
not owned by a lexical scope:

- Module-scope storage admits only `Copy` types with no declared `deinit` and
  no structural drop components. This keeps affine `Linear` move tracking
  sound: a global place cannot be consumed exactly once on all normal paths.
- An immutable module `let` is initialized before user code runs and is never
  written again. A mutable module `mut` is initialized once by its static
  image or by its ordered initialization action; reassignment through a `mut`
  place follows the ordinary mutable-place rules.
- No module binding is dropped or deinitialized at normal process exit or at
  panic abort. `__zom_runtime_exit` (`runtime/process.c:10-15`) runs the
  hosted libc `exit` path for normal status delivery only; it runs no ZOM drop
  glue. RFC 0069 normal-path cleanup applies to function-local values,
  temporaries, aggregate fields, and owned `dyn` values at lexical scope exits
  and assignments; it never creates an exit-time global destructor. RFC 0046
  abort termination runs no cleanup at all (`docs/rfc/0046-forced-error-operator-panic-abort-abi.md:635-654`).
- An initialization action may initialize only the storage slot it owns. It
  cannot observe a partially initialized aggregate because no aggregate is
  written field by field; an aggregate initializer evaluates completely into a
  temporary value and then stores the whole value atomically in the semantic
  sense (one assignment).
- Definite assignment for module-scope bindings remains out of scope:
  module-scope `let`/`mut` without an initializer still reports `ZOM4087`
  (`compiler/checker/facts/signature-item-bindings.cc:198-220`).

### Concurrency And Data-Race Boundary

The RFC 0062 `Send`/`Sync` marker system and the RFC 0063 memory model define
the safe concurrency boundary. Module storage must not introduce a safe path
that contradicts them:

- `&mut T` is never `Send` or `Sync` across tasks regardless of pointee
  (`docs/rfc/0062-send-sync-markers-structured-scope.md:195`). Taking `&mut` of
  a mutable global is therefore confined to non-task code.
- A shared reference `&T` may cross a task boundary only when `T: Sync`;
  `T: Sync` is equivalent to `&T: Send` through the single-source marker
  policy (`docs/rfc/0062-send-sync-markers-structured-scope.md:188-197`). An
  immutable module `let` used as `&BINDING` obeys the same proof, and a direct
  task-context read of an immutable module binding is treated as a shared
  access requiring `T: Sync`.
- A mutable global accessed by name has shared mutable access without a borrow
  or a synchronization edge. RFC 0063 states that a data race on non-atomic
  memory where one task writes is undefined behavior and must be unreachable in
  safe code because only explicitly `Sync` interior-mutability types permit
  shared mutation (`docs/rfc/0063-channels-select-synchronized-memory-model.md:446-452`).
  Milestone 4 therefore enforces a fail-closed capability gate:
  - a module containing a mutable module binding cannot contain a task
    construct (`spawn`, `scope`, task intrinsics, or async constructs);
  - mutable module bindings are private to the owning crate in Milestone 4;
    `export mut` is rejected;
  - a crate that contains a mutable module binding cannot be imported by a
    task-capable crate or linked into a task-capable program in Milestone 4; the
    capability summary propagates through module and package graphs;
  - violation reports the proposed `MutableGlobalAcrossTasks` source
    diagnostic anchored at the mutable binding or the task construct,
    whichever is introduced second in the capability summary.
- Once RFC 0063 delivers `Mutex<T>`, `RwLock<T>`, and `Atomic*`, a later milestone
  admits globals only through those synchronized `Sync` types with explicit
  lock guards or memory orderings. Raw `mut` globals remain unavailable to
  task-capable programs.

These rules do not change marker derivation or negative-impl precedence; they
consume checker-visible concurrency capability facts and fail closed before
HIR/MIR construction.

### Initializer Ordering Within A Module

Each module-scope value declaration has a deterministic source ordinal:

- The primary key is the declaration's `declarationSpan.byteStart` ascending,
  then the canonical `DefinitionKey` encoded bytes (`orderingKey`) compared
  unsigned bytewise as the tie-break, matching the baseline HIR
  materialization comparator `sortPending`
  (`compiler/hir/build/hir-builder-materialize.cc:28-39`: `byteStart`, then
  `lessBytes(left.orderingKey, right.orderingKey)` over
  `definition.key.encode()` at `compiler/hir/build/hir-builder.cc:883,1073-1074`).
  Schema preorder is not part of the baseline comparator and is not claimed to
  exist here; adding it later requires changing the comparator and adding
  tests for equal-`byteStart` declarations in that milestone. This tie-break makes
  ordering independent of hash-map iteration or discovery order.
- Multiple declarators in one `VariableDeclList`
  (`docs/spec/chapters/06-declarations.md:95-99`) are ordered left to right by
  their source positions and execute in that order. A later declarator may
  read an earlier declarator's initialized binding from the same list; an
  earlier declarator cannot read a later one in a runtime initializer.
- `const` declarations are evaluated by the constant dependency graph, not by
  source position. A `const` may reference another constant or immutable
  module `let` regardless of declaration order as long as the dependency graph
  is acyclic; a cycle is rejected with the proposed
  `InitializationDependencyCycle` source diagnostic at the referencing
  declaration.
- Immutable module `let` declarations have constant-evaluable initializers.
  They participate in the constant dependency graph and are materialized as
  read-only static data before runtime initialization actions begin.
- Mutable `mut` declarations have constant-evaluable initializers (emitted as
  a writable static image) or restricted runtime initializers. A runtime
  initializer is scheduled at the declaration's source ordinal among the
  module's runtime actions.
- A runtime initializer expression in Milestone 3 is restricted to the following
  closed subset: literals; unary and binary primitive operations admitted by
  the body checker; reads of earlier-initialized module bindings and
  constant-eligible bindings; and fixed-array, struct, or enum construction
  over those values. It must not call functions, allocate, perform I/O, spawn
  or join tasks, `await`, access raw pointers or unsafe blocks, or contain
  control-flow that can fail or loop. Any other shape reports `ZOM4104`
  (module initializer evaluation unsupported) or the exact existing source
  diagnostic for an ill-typed form. The allowed subset may grow only through a
  later RFC that defines initializer purity and call-graph dependency rules.
- A runtime initializer referencing a later mutable binding, itself, or a
  forward reference that is not a constant-eligible definition is rejected
  statically with `InitializationDependencyCycle` before lowering. A
  constant-eligible binding is already available during the constant phase,
  so constant forward references are allowed if acyclic.

The HIR/MIR handoff carries each declaration's source ordinal explicitly. It
must not be inferred from the order of `MirFunction` entries, because Built
MIR sorts functions by owner key bytes
(`compiler/mir/built-mir.cc:197-201`).

### Cross-Module Dependency DAG And Determinism

Module initialization spans a crate's modules:

- **Nodes.** Each module in the crate has one initialization node. A module
  with only constant-initialized static data has no runtime action but remains
  a node for ordering and verification.
- **Edges.** For every module-scope binding declaration in module `A`, each
  reference to a module-scope binding declared in module `B` creates a
  dependency edge `B -> A` (B must initialize before A). Constant dependency
  edges from the constant graph contribute the same direction. Future dynamic
  initializer calls, if ever admitted, must contribute edges from every module
  whose globals the callee can observe; calls are rejected in Milestone 3.
- **Order.** A deterministic topological order executes dependencies before
  dependents. Among all modules whose dependencies are satisfied, the next
  module is the one with the smallest canonical `ModuleKey` encoded bytes,
  compared unsigned bytewise. This tie-break is independent of module
  discovery order, filenames, hash tables, and link order.
- **Cycle rejection.** Any cycle in the initialization dependency graph,
  including a self-reference edge, is a compile-time source diagnostic
  (`InitializationDependencyCycle`, proposed `ZOM4185`), emitted on the
  offending reference and anchored with the declaration that closes the cycle
  as a note. It is fail-closed before HIR/MIR/LIR and never becomes an internal
  incident. A cycle in the module import/re-export graph is diagnosed even
  earlier, before the module-graph SCC gate:
  - **Pre-SCC source cycle gate.** The module/driver layer examines the
    canonical encoded module dependency requests (imports and re-exports) and
    runs a deterministic cycle witness pass before requesting or publishing the
    module graph SCC. A cycle containing no foreign re-export edge, including a
    self-import, reports the existing Chapter 13.9 `ZOM3011 CircularImport`; a
    cycle containing a foreign re-export edge reports the existing
    `ZOM3014 CircularReexport`, matching RFC 0004/0008 witness rules and the
    canonically least encoded witness request. Both are source diagnostics with
    the closing edge anchored as a note, emitted with zero internal incidents,
    and pipeline execution stops before HIR/MIR/LIR. This gate runs ahead of
    the baseline SCC rejection in
    `compiler/workspace/query/module-graph/materialized-module-graph-query.cc:530`
    (`QueryRuntimeFailure::InvariantViolation`) and
    `compiler/driver/session/package-workspace.cc:1171` so a reachable
    cross-module cycle can never surface as an internal invariant; the
    existing `hasCycle` checks in
    `compiler/workspace/query/module-graph/module-graph-query.cc:1024-1034`
    remain defense in depth.
  - **Initialization dependency cycle.** After the module graph is acyclic, the
    initialization plan builder and checker detect cycles among module-scope
    initialization dependencies that are not import cycles (for example a
    local self-reference or a forward dynamic read before initialization) and
    report `ZOM4185` from the checker/plan validation before HIR/MIR/LIR.
  - `ZOM3011`/`ZOM3014` are existing Chapter 13.9 spec-listed codes claimed by
    RFC 0004/0008, not new codes allocated by this RFC; both are currently
    spec-only and absent from `compiler/diagnostics/defs/diagnostics-module.def`
    and the module-graph source projector. Milestone 3 registers them in the
    module partition, adds module-graph source projector coverage for the
    pre-SCC gate, and tests them before any emission, so the reachable
    cross-module cycle path is source-diagnosed rather than an internal
    incident; broader Chapter 13.9 registry/witness completeness remains with
    the owning module-system follow-up.
- **Plan artifact.** The module/driver layer builds a canonical
  initialization plan containing the ordered module list and, per module, the
  ordered dynamic action records (definition, source ordinal, target global
  symbol). HIR/MIR/LIR consume the plan read-only. The LIR verifier checks that
  every dynamic initialization target appears exactly once, that dependencies
  precede dependents, that constant-initialized globals are not also written
  by actions, and that the coordinator's call order matches the verified plan
  exactly.

Multi-module emission in Milestone 3 lifts the single-module native gate
(`tools/zomc/zomc-native.cc:193-198`) as follows:

- Each module lowers to its own LIR/LLVM object with its deterministic
  `zom.global.<digest>` globals and `zom.module.init.<digest>` initialization
  function (when the module has runtime actions). Each
  `zom.module.init.<digest>` function has `external` linkage and `hidden`
  visibility and uses the domain-separated digest names above.
- The crate containing the executable entry emits the coordinator
  `zom.module_init` and calls the module initialization functions in verified
  plan order. Modules with no runtime actions require no call; their constant
  data is present in the object image before execution starts.
- When a crate being emitted as an executable or native run target has dynamic
  initialization actions but no valid named `entry`/`main` and no eligible
  fallback value producer (no eligible root-module binding declaration and no
  unreferenced zero-argument free function or static-method candidate), the
  lowerer emits an init-only `zom.module_init` coordinator with the same
  `i32(i32, ptr(0), ptr(0))` ABI: it calls every `zom.module.init.<digest>`
  function exactly once in verified plan order and returns `0`. This satisfies
  `runtime/entry.c:7-21`, which always calls `zom.module_init` and forwards its
  status to `__zom_runtime_exit`, and `tools/zomc/zomc-native.cc:312,620-622`,
  which treats the presence of `zom.module_init` as run eligibility. An
  explicit invalid named `entry`/`main` still blocks fallback and prevents
  `zom.module_init` emission as in the baseline; object-only emission of a
  module with dynamic actions still emits `zom.module.init.<digest>` without a
  coordinator. When zero dynamic initialization actions exist and no entry or
  fallback exists, the baseline object-only behavior without `zom.module_init`
  is retained.
- Crate-private and exported global symbol rules follow the identity-based
  naming above. Link plan and executable inspection treat `zom.` symbols as
  ordinary user symbols; the `__zom_` runtime domain remains closed.
- Cross-crate dynamic initialization is rejected fail-closed with the proposed
  `CrossCrateInitializationUnsupported` diagnostic in Milestone 3. A crate with
  runtime initialization actions is not admitted as a non-root dependency until
  a package-DAG coordinator is defined in a follow-up; constant-initialized
  data needs no coordinator.

### Entry Selection, `zom.module_init`, And Pre-Main Execution

`runtime/entry.c` forwards the process arguments to `zom.module_init` and
passes its returned status to `__zom_runtime_exit` (`runtime/entry.c:7-21`).
This RFC keeps that runtime contract unchanged and changes only the generated
body of `zom.module_init` when initialization exists.

The synthetic coordinator has external linkage and the exact signature
`i32(i32, ptr(0), ptr(0))`, matching the hosted runtime ABI and the LLVM entry
contract (`compiler/backend/llvm/llvm-translator.cc:409-441`). The ABI and
dataflow contract separates DAG initialization effects from fallback value
production:

- **Fallback eligibility and ordering.** A fallback candidate is strictly one
  named module-scope binding declaration (`let`, `mut`, or `const`) in the root
  module of the crate; each declarator in a `VariableDeclList` is a separate
  candidate with its own source ordinal. Module-scope executable statements and
  bare anonymous top-level expressions are not declarations, are not
  candidates, and remain rejected by baseline
  `compiler/checker/facts/signature-facts-builder.cc:539-579` with
  `ZOM4105 ModuleStatementSemanticsUnavailable`. Dependency-module bindings
  are initialized before user code but are never process-entry fallback
  candidates. Existing status eligibility is unchanged: a declaration is
  eligible only when its declared type is integer, string, unit, or a raising
  result (`compiler/lir/lir-module-lowerer.cc:902-919`); a declaration with any
  other type is skipped for fallback and does not block later candidates.
  Among eligible named module-scope value declarations, the fallback is the
  first in source ordinal order (the plan order, never Built MIR identity-key
  function order). A valid named `entry` or `main` always wins over fallback;
  an explicit invalid named `entry` or `main` blocks fallback and prevents
  `zom.module_init` emission exactly as in baseline
  (`compiler/lir/lir-module-lowerer.cc:909-913,943-944`).
- **Module initialization functions produce effects only.** When the plan
  contains at least one dynamic initialization action, each module with
  runtime actions emits `zom.module.init.<digest>` with a void (`unit`) return
  type. It executes that module's initialization actions in source ordinal
  order, assigning the module's writable `zom.global.<digest>` slots. It never
  returns a value for process fallback and is called at most once by the
  coordinator. Constant-initialized globals require no call.
- **Coordinator dataflow for a dynamic plan.** When the plan contains at
  least one dynamic initialization action, the root crate emits the
  `zom.module_init` coordinator. Its body runs:
  1. **Initialization phase.** Call each emitted
     `zom.module.init.<digest>` function exactly once in verified plan order.
  2. **Entry phase.** If a valid named `entry` or `main` was selected, call it
     after the initialization phase, forwarding `argc`, `argv`, and `envp`
     when it declares the three-parameter hosted signature. Otherwise select
     the fallback candidate; when no eligible module-scope binding fallback
     exists, use the existing unreferenced zero-argument free function and
     static-method order. When neither a valid named entry, an eligible
     fallback candidate, nor a zero-argument free function or static-method
     candidate exists, the coordinator is init-only: it runs the
     initialization phase only and returns `0`. When a fallback value producer
     is selected, produce its status value as follows:
     - A storage-backed immutable `let` fallback: after the initialization
       phase, load the value from its read-only `zom.global.<digest>` slot and
       apply the status conversion. A zero-sized value is materialized as a
       zero-sized value without a byte load through its sentinel.
     - A storage-backed mutable `mut` fallback: its initialization action ran
       exactly once in the initialization phase; load the value from its
       writable `zom.global.<digest>` slot and apply the status conversion. The
       initializer is never executed a second time.
     - An addressless `const` fallback: never allocate a `GlobalData` slot,
       `zom.global.<digest>` symbol, or observable address. The coordinator
       materializes the verified canonical constant value transiently from the
       checker `ConstantEvaluationFact` and applies the status conversion
       directly. A zero-sized constant materializes without any storage.
     - No other fallback value source exists. Module-scope executable
       statements and bare anonymous top-level expressions remain rejected with
       `ZOM4105` in every milestone; this RFC adds no anonymous initializer
       fallback branch and no storage slot, symbol, or ABI for such statements.
  3. **Status.** For a selected value-producing entry the coordinator returns
     the entry status from the produced value: an `i32` integer result passes
     through; non-`i32` integer results zero-extend or truncate as today; unit
     and string results return `0`; raising results return the success integer
     payload or `0` for zero-sized success, and return `1` for a residual
     (`docs/design/ir/lir.md:289-304`). An init-only coordinator returns `0`.
- **Zero-dynamic-action compatibility specialization.** When the plan has zero
  dynamic initialization actions, there is no initialization phase and no
  synthesized void function call. The lowerer keeps the baseline single-callable
  selection and wrapper shapes with the source-ordinal fallback rule above:
  the selected valid named entry or selected eligible fallback declaration is
  adapted as `zom.module_init` with the same status conversion. For a module
  initializer fallback, the existing value-producing lowering supplies the
  same value that the coordinator would load or materialize (the canonical
  constant for `const`, the initialized value for `let`/`mut`), and `const`
  still receives no storage address or global symbol. This specialization is
  observable only in the absence of dynamic initialization actions and
  preserves existing single-file hosted-entry tests and symbol expectations.

Object-only modules with no entry and no dynamic initialization actions still
lower without `zom.module_init` (`docs/design/ir/lir.md:300-304`). A module
with dynamic initialization actions but no entry emits its
`zom.module.init.<digest>` function for the crate coordinator; when that module
is emitted as the crate's executable or native run target, the init-only
`zom.module_init` coordinator calls it in verified plan order and returns `0`.
Object-only output without `zom.module_init` remains valid.

The compiler must not use ELF `.init_array`, Mach-O `__mod_init_func`, or
`llvm.global_ctors` as an ordering mechanism. Those sections have
linker-dependent ordering, are invisible to the LIR plan verifier, and would
make initialization order depend on object layout. A repository search confirms
no such producer exists in the baseline compiler or runtime.

### Initialization-Time Panic Semantics

If any module initialization action or initialization function panics, the
process must terminate under the RFC 0046 abort contract:

- The runtime writes the RFC 0046 deterministic single-line record to standard
  error and terminates immediately with exit code `101`: Linux uses
  `zomExitGroup(101)` for the main thread and raw-clone tasks, non-Linux POSIX
  uses `_Exit(101)`, and Windows uses `_exit(101)`
  (`docs/rfc/0046-forced-error-operator-panic-abort-abi.md:536-563`).
- No later module initialization function or action runs, the selected entry
  (`main`, `entry`, or fallback) is not called, and no user destructor, drop
  glue, `atexit` hook, or stdio flush runs after panic entry
  (`docs/rfc/0046-forced-error-operator-panic-abort-abi.md:635-654`).
- A panic in module initialization must not be catchable by user code; the
  abort strategy has no unwinding and no `catch_unwind` boundary.
- The RFC 0046 abort panic renderer and exit code `101` are already landed on
  develop by PR #112 (commit `8488200d`): `runtime/panic.c` defines
  `kPanicBufferSize = 8192` (`:39`), `kPanicExitStatus = 101` (`:44`), the
  bounded `char buffer[kPanicBufferSize]` (`:255`) rendered by
  `__zom_abort_panic` (`:254-275`) under the process-wide atomic spin lock, and
  exits with `101` via `zomExitGroup(101)` (`:269`), `_exit(101)` (`:271`), or
  `_Exit(101)` (`:273`); `runtime/panic.h:57-62` states the contract and
  `docs/spec/chapters/11-error-handling.md:115-142` documents the same record,
  bound, and no-cleanup rule. Milestone 3 native tests assert the landed
  renderer output and status `101` for an initialization panic; no additional
  runtime panic implementation gate is required. Contract or test changes must not
  weaken RFC 0046 or publish a contradictory exit-status contract.

### Constant Evaluation Contract

Constant evaluation is a checker-owned, pure, deterministic pass over verified
initializer syntax, types, and literal facts. It runs after signature typing
and before checked-fact publication, produces immutable
`ConstantEvaluationFact` entries, and is consumed read-only by HIR, MIR, and
LIR. HIR and MIR never re-evaluate an expression to recover a constant.

#### Admitted Subset And Layering

The evaluator admits a closed subset and grows it in layers. Any expression
outside the admitted layer reports a source diagnostic at the offending
subexpression; it never becomes a compiler invariant.

| Layer | Values and operations | Constant forms | Milestone |
|---|---|---|---|
| L0 | Unit, bool, signed/unsigned fixed-width integers (`i8`-`i64`, `u8`-`u64`), finite `f32`/`f64`, `char`, `str`; the literal forms already emitted by `scalar-literal-facts.cc:374-389` | Scalar literal constants and immutable `let` static data | Milestone 2 |
| L1 | Unary and binary primitive operations admitted by the body checker (`ZOM4028`/`ZOM4029` type rules, `ZOM4103` operator availability); reads of constant-eligible module bindings (`const` and immutable module `let`); comparison results of primitive sort | Scalar computed constants with transitive dependency digests | Milestone 2 |
| L2 | Fixed arrays with every element constant and length matching the annotation (or inferred from a non-empty literal), including zero-length `[T; 0]`, the empty `[]` literal under an expected fixed-array type, and nested empty arrays; struct literals with constant fields and known nominal type, including empty `S {}` for a zero-field struct; enum variant construction with a known variant and constant fields, including a payload-free variant `E::V` | Read-only aggregate data and aggregate constant values, including zero-sized aggregates with no observable bytes | Milestone 2 |
| Deferred | Tuples, error unions, references/raw pointers to constants, generic instantiation, trait/method calls, closures, dynamic arrays/slices, allocations, I/O, any runtime call, `const` generic arguments, `isize`/`usize` literal hints | Rejected with `ZOM4104` or the exact type diagnostic | Later milestone / separate RFC |

Empty aggregate semantics are explicit:

- `[T; 0]` is a valid fixed-array type for every admitted constant element
  type `T`; its value has size 0 and the layout/alignment of the existing
  fixed-array layout recipe, and it contributes no bytes to static data. The
  empty literal `[]` is admitted only when the expected fixed-array type is
  known and has length 0; `[]` with no expected element type has no inferable
  element type and remains `ZOM4104` in Milestone 2. An empty literal against a
  non-zero fixed length, or a non-empty literal against `[T; 0]`, reports
  `ConstantArrayLengthMismatch` (`ZOM4188`). Any constant index into `[T; 0]`
  is out of bounds and reports `ConstantIndexOutOfBounds` (`ZOM4189`). Nested
  empty arrays such as `[[u8; 0]; 0]` follow the same rule recursively.
- An empty struct literal `S {}` is admitted when `S` is a known nominal
  struct type with zero declared fields; a non-empty field list for a
  zero-field struct, a missing field for a non-empty struct, or an unknown
  nominal type keeps the existing type/construct source diagnostic. Its
  layout uses the existing empty-aggregate compaction: no physical fields, no
  bytes stored, and the unit/zero-sized value rule from
  `docs/design/ir/lir.md:132-138`.
- A payload-free enum variant `E::V` is admitted when `E` is a known enum type
  and `V` is a declared variant with zero payload fields; the value carries the
  existing variant tag representation, with no payload bytes. A zero-variant
  enum has no constructible value, so any `E::V` or aggregate construction
  reports the existing unknown-variant/type source diagnostic rather than
  producing an empty value. These forms must never allocate a magic one-byte
  observable value for empty aggregate constants; transient zero-sized
  materialization uses the existing zero-sized rules.

Literal parsing and range checking keep the existing width-hint rules:
integer literals unify with fixed-width integer hints and out-of-range values
report `ZOM4077`; float literals select `f32` from a float hint and otherwise
`f64`; non-finite literal values report `ZOM4077`
(`compiler/checker/facts/scalar-literal-facts.cc:446-459,543-558,566-635`).
Fixed-array element type mismatches report `ZOM4050` with the expected and
actual types (`compiler/checker/facts/signature-item-bindings.cc:332-341`).
Constructing an aggregate whose declared or inferred type does not accept the
literal shape reports the exact type diagnostic for the construct or the
proposed `ConstantArrayLengthMismatch` / `ConstantIndexOutOfBounds` where no
existing diagnostic covers it.

#### Determinism, Purity, And Failure Mapping

- Evaluation is a pure function of verified syntax, semantic types, literal
  facts, constant facts in the dependency closure, and the selected target's
  integer width and float representation. It reads no clock, environment,
  filesystem, random source, host pointer, or mutable global state.
- Integer constant arithmetic is performed at the operand's target width and
  signedness. Signed overflow, unsigned overflow, division or remainder by
  zero, negative or out-of-range shift counts, and invalid operation ordering
  are source diagnostics (`ZOM4081` for invalid constant arithmetic, or a
  dedicated proposed code if registry review splits the meanings).
- Floating-point constant arithmetic uses IEEE 754 `f32` or `f64`
  round-to-nearest-even at the literal's effective width. A result that is NaN
  or infinite is not a representable ZOM literal or constant value and is
  rejected as a source diagnostic (`ZOM4077` for literal overflow, `ZOM4081`
  or a dedicated proposed code for an operation producing non-finite output).
  Negative zero is preserved by bit pattern and is not treated as a nonzero
  significant literal.
- Constant array indexing checks bounds statically; an out-of-range constant
  index reports the proposed `ConstantIndexOutOfBounds`. Array length must
  equal the fixed-array type length; mismatch reports the proposed
  `ConstantArrayLengthMismatch`.
- Evaluation is bounded by fixed, deterministic, host-independent limits:
  1,048,576 evaluation steps per constant, maximum aggregate nesting depth 64,
  and maximum encoded constant value size 1 MiB for Milestone 2 (initial proposed
  values; final constants are pinned by tests in Milestone 2). Exceeding a
  limit reports the proposed `ConstantEvaluationLimitExceeded` source
  diagnostic and never allocates unbounded memory or becomes an internal
  incident.
- Every failure is a `CheckedFactsSourceRejected` source diagnostic with a
  primary span at the offending subexpression and stable emitted order
  (definition source order, then subexpression schema preorder). No
  user-reachable constant evaluation failure may produce
  `CheckedFactsInvariantRejected`.
- The canonical result is a `CanonicalConstValue` of the verified type.
  `ConstantEvaluationFact.dependencies` records every transitively referenced
  constant-eligible `DefId` with its canonical digest in deterministic map
  order. HIR currently rejects any non-empty dependency map
  (`compiler/hir/build/hir-builder.cc:1053-1056`); Milestone 2 updates that check to
  require the exact transitive closure, reject cycles and unresolved entries,
  and keep the canonical evaluation revision deterministic. The canonical
  codec/verifier round-trips the populated dependency map with no version
  suffix on any internal name.

#### `const` Versus Storage-Backed Initialization Boundary

- `const` initializers must be constant-evaluable under the current layer.
  `const` values are substituted at use sites; if an application ABI requires
  an in-memory value, the compiler materializes a transient read-only constant
  with no observable address identity. `const` is never a place.
- Immutable module `let` initializers must be constant-evaluable under the
  current layer and are lowered to read-only `GlobalData`. Their values and
  dependencies are published through the same constant facts so later
  constant expressions and other modules can consume them without re-running
  evaluation.
- Mutable module `mut` initializers use the same evaluator when they contain
  only constant-eligible operands; otherwise they must be in the restricted
  runtime initializer subset and are scheduled in the initialization plan.
  Mutable bindings are never constant-folded: reading one in another
  initializer forces a runtime initialization action and a dependency edge.
- Block-local `const` and `let` declarations keep their existing lexical scope
  rules; a block-local `const` may use the same evaluator but never allocates
  module storage.

### baseline Residual Gaps And Their Closure

Milestone 1 closes the three residual items without changing the admission surface
beyond fixing diagnostics and documentation.

#### Array Element Error Propagation On The Signature Rail

The baseline element loop in
`compiler/checker/facts/signature-item-bindings.cc:318-344` calls
`scalar_literal::FactEmitter::emit` for each element and immediately breaks if
the result is not `EmittedFacts` (`:331`). `FactEmitter` returns
`CheckedFactsSourceRejected` with `BodyLiteralOutOfRange` for an out-of-range
element literal (`compiler/checker/facts/scalar-literal-facts.cc:522-558`),
and returns an invariant rejection only for malformed AST payloads. Breaking
on both result kinds loses the source rejection and lets the initializer fall
through to `ZOM4104` (`:347-350`).

Milestone 1 requires:

- For each element, map `CheckedFactsSourceRejected` from
  `FactEmitter::emit` to a signature source failure using the same conversion
  as the top-level initializer path
  (`compiler/checker/facts/signature-item-bindings.cc:372-403`), with the
  primary node set to the failing element and the display arguments copied
  from the checker failure (literal display plus primitive type display).
- Map `CheckedFactsInvariantRejected` from an element to the signature
  invariant rejection, not to a silent break.
- Preserve `ZOM4050` for element type mismatches such as
  `let values = [1, 4294967296];` and
  `let values: [i32; 2] = [1, true];` (baseline tests
  `tests/unittests/compiler/checker/facts/signature-facts-source-test.cc:907-916`
  and `tests/unittests/compiler/mir/built-mir-test.cc:1756-1767`).
- Route `let values: [u8; 2] = [1, 256];` to `ZOM4077` anchored at the `256`
  element, not to `ZOM4104`. Update the baseline source test that currently lists
  this case in `unsupported` (`signature-facts-source-test.cc:918-932`) and
  add a pipeline test asserting zero incidents and only `ZOM4077`, parallel to
  the existing normalized-float test (`built-mir-test.cc:1769-1781`). The same
  propagation applies to an unannotated array whose later element is itself
  unrepresentable (for example `let values = [1, 18446744073709551616];`).
- Keep `let values: [i32; 2] = [1, 2];` as `ZOM4104` in Milestone 1 (it has no
  element error and lacks aggregate emission); Milestone 2 admits it as read-only
  aggregate static data.

#### Invalid UTF-8 Escape Payload Normalization

Source string, character, and template literals are UTF-8 values. `\xNN` is a
single ASCII byte escape: only `0x00` through `0x7F` are admitted. Every
high-byte `\xNN` with `NN` in `[0x80, 0xFF]` is rejected in the lexer, including
a sequence of high-byte escapes that would happen to form a valid UTF-8 byte
sequence if concatenated (for example `"\xC3\xA9"` for U+00E9 or `"\xE2\x82\xAC"`
for U+20AC). An escape is validated as one ASCII byte, not as a UTF-8 fragment;
raw UTF-8 spelling of the same scalar (for example U+00E9) and `\u`/`\u{...}`
Unicode escapes remain the valid forms. A Unicode escape in the surrogate range
`U+D800` through `U+DFFF` is not a valid Unicode scalar value in either fixed
(`\uDDDD`) or braced (`\u{...}`) form. The baseline lexer accepts high-byte
`\xNN` and both surrogate forms and encodes them into bytes that later fail
`isValidUtf8` in the scalar-literal emitter
(`compiler/checker/facts/scalar-literal-facts.cc:652-680`), producing a checker
invariant.

Milestone 1 moves validation to the lexer source boundary:

- In `compiler/lexer/lexer.cc`, reject `\xNN` string/character/template
  escapes with `NN > 0x7F` at the escape range, including every high-byte
  member of a multi-escape UTF-8-looking sequence; report the proposed
  `InvalidUtf8Escape` diagnostic (lexer/parser block, first conflict-free
  number above the registry maximum `ZOM2113` at
  `compiler/diagnostics/defs/diagnostics-parse.def:154` and above DRAFT RFC
  0067's `ZOM2114` claim: proposed `ZOM2115`, pending registry confirmation).
- In `lexUnicodeEscape` (`compiler/lexer/lexer.cc:1443-1487`), reject code
  points in `[0xD800, 0xDFFF]` for both `\uDDDD` and `\u{...}` forms while
  preserving `ZOM2038` for values above `0x10FFFF`; report the proposed
  `UnicodeEscapeSurrogate` diagnostic (proposed `ZOM2116`, pending registry
  confirmation) at the escape range.
- Reject equivalent invalid bytes in all string-like lexing paths (`"..."`,
  `'...'`, backtick templates) so the token text handed to the parser and AST
  is always valid UTF-8 for accepted source. `\x00`, `\x41`, `\x7F`, raw UTF-8
  scalars, and valid Unicode escapes such as `\u{1F600}` remain accepted.
- Keep `isValidUtf8` and `singleUtf8Scalar` checks in
  `scalar-literal-facts.cc` as defense in depth for non-lexer or programmatic
  AST construction; user source can no longer reach the invariant rejection
  through these escape forms.
- Align the spec, canonical grammar, and grammar oracle in the same milestone:
  - `docs/spec/chapters/02-lexical-structure.md`: the escape table and prose
    state that `\xHH` admits only ASCII bytes `00`-`7F` and reject every
    `80`-`FF` value, explicitly including consecutive high-byte escapes that
    could spell valid UTF-8, and that `\uHHHH`/`\u{...}` exclude the surrogate
    range, naming `ZOM2115` and `ZOM2116`.
  - `docs/spec/chapters/17-grammar-reference.md`: mirror the same lexical
    restriction in the grammar reference.
  - `docs/spec/ZomLexer.g4`: restrict `HEX_ESCAPE` to an ASCII byte
    (`'x' [0-7] HEX_DIGIT`) and extend `validateUnicodeEscapes` and
    `countUnicodeScalars` to reject surrogate code points for both alternatives
    of the existing `UNICODE_ESCAPE` fragment (`'u' HEX_4_DIGITS` and
    `'u{' HEX_DIGITS '}'`, defined at `docs/spec/ZomLexer.g4:265-268`). Route
    `TEMPLATE_ESCAPE` validation through the same escape acceptance check as
    string literals so high-byte `\xNN` and surrogate Unicode escapes are
    rejected identically in templates and the ANTLR oracle matches
    `compiler/lexer/lexer.cc`.
  - `tests/conformance/corpus/02-lexical/` and expectations: add lexical
    fixtures for `let s = "\xFF";`, `let s = "\x80";`, `let s = "\xC3\xA9";`,
    `let s = "\xE2\x82\xAC";`, `let c = '\x80';`, `` let s = `\xFF`; ``,
    `` let s = `\xC3\xA9`; ``, `let s = "\uD800";`, `let s = "\uDFFF";`,
    `let s = "\u{D800}";`, `let s = "\u{DFFF}";`, and template surrogate
    escapes, each asserting `ZOM2115` or `ZOM2116`, the escape span, and
    `CHECK-NOT: internal compiler error`; keep positive fixtures for `\x00`,
    `\x41`, `\x7F`, `"\u{00E9}"`, `"\u{1F600}"`, and raw UTF-8 U+00E9, plus the
    existing raw-source invalid-byte lexical cases. Run the grammar oracle
    validation tests against the same positive and negative corpus and keep
    existing `string_escapes_pos_01.zom` (`\x41`) green.

#### Entry Priority Documentation And Unreachable `-inf` Cleanup

- Update `docs/design/ir/lir.md:289-304` in Milestone 1 to state the exact entry
  selection order implemented by
  `compiler/lir/lir-module-lowerer.cc:878-948`: named `entry`/`main` first;
  an invalid named entry blocks fallback; otherwise first eligible module
  initializer, then unreferenced zero-argument free function, then static
  method; parameter/result admissibility and wrapper rules as implemented.
  State that the baseline first-eligible module initializer follows Built MIR
  function order (owner key bytes) and that Milestone 3 changes fallback selection
  to source ordinal as part of the initialization plan.
- In `compiler/checker/facts/scalar-literal-facts.cc:592`, remove the
  unreachable `value == "-inf"_zc` clause and keep only the lexer-normalized
  `"inf"` form, with a comment that numeric lexing never includes a leading
  sign (`compiler/lexer/lexer.cc:1046-1064`). Keep the baseline normalized-float
  tests `let overflow = 1.0e999;` and `let overflow: f32 = 1.0e999;`
  (`ZOM4077`, zero incidents). If a future lexer normalizes signed float text, that change
  restores sign handling together with its own tests; no dead branch is kept
  in advance.

### Proposed Diagnostic Allocation

Existing diagnostics reused with their current meaning:

| Code | Name | Use in this contract |
|---|---|---|
| `ZOM2038` | `ExtendedUnicodeEscapeValueOutOfRange` | Extended Unicode escape value above `0x10FFFF` (unchanged; surrogate values move to proposed `ZOM2116`) |
| `ZOM4009` | `TypeCheckerTypeMismatch` | General declared/inferred type mismatch on admitted initializer forms where no more specific code applies |
| `ZOM4024` | `CannotMutateImmutableVariable` | Assignment to immutable module `let` or `const` |
| `ZOM4028` / `ZOM4029` | `InvalidBinaryOperands` / `InvalidComparisonOperands` | Ill-typed scalar binary/comparison initializer operands |
| `ZOM4050` | `ArrayElementTypeMismatch` | Fixed or inferred array element type mismatch |
| `ZOM4077` | `BodyLiteralOutOfRange` | Integer or float literal out of range, including element literals and normalized infinite float literals |
| `ZOM4081` | `ConstantArithmeticFailure` | Invalid constant arithmetic: division/remainder by zero, overflow, invalid shift, or non-finite operation result |
| `ZOM4087` | `ModuleBindingInitializerRequired` | Module-scope binding without an initializer (unchanged) |
| `ZOM4103` | `BinaryOperatorSemanticsUnavailable` | Binary operator with no admitted semantic contract yet |
| `ZOM4104` | `ModuleInitializerSemanticsUnavailable` | Well-typed initializer outside the admitted constant or runtime initializer subset |
| `ZOM4105` | `ModuleStatementSemanticsUnavailable` | Module-scope executable statements and bare anonymous top-level expressions (unchanged) |
| `ZOM4127` | `ExternDeclarationSemanticsUnavailable` | Extern variable declarations at module scope (unchanged) |
| `ZOM4134` | `MemberConstantSemanticsUnavailable` | Member-scoped `const` (unchanged) |
| `ZOM4135` | `DestructuringBindingSemanticsUnavailable` | Module-scope destructuring (unchanged) |

New diagnostics proposed by this RFC are intentionally marked pending
registry confirmation. The highest allocated lexer/parser diagnostic in
`compiler/diagnostics/defs/diagnostics-parse.def` is `ZOM2113` (line 154), and
the highest allocated checker diagnostic in
`compiler/diagnostics/defs/diagnostics-checker.def` is `ZOM4158` (line 272).

Complete catalog, projector, and producer mapping for every diagnostic this RFC
allocates, reuses as a contract boundary, or registers for the pre-SCC gate.
Both checker source projection rails are listed explicitly: signature-stage
failures travel through `SignatureSourceDiagnostic`
(`compiler/checker/facts/signature-facts.h:1208-1271`) and the direct branch of
`projectSignatureSourceDiagnostics`
(`compiler/checker/diagnostics/checker-source-diagnostic-projector.cc:777-851`,
which projects `static_cast<diagnostics::DiagID>(failure.diagnostic)` at
`:838`); checked-facts body and constant-evaluation failures travel through
`checked::CheckerErrorId`, instantiated from
`compiler/checker/checker-source-diagnostics.def:4-59` by
`compiler/checker/diagnostics/checker-diagnostic-id.{h,cc}`, then
`projectCheckedFactsSourceFailures` (`:878-913`). The projector's
`bodyProjection` branch (`:788-800`) verifies matching diagnostic id, primary
node, and primary span before re-projecting a wrapped checked-facts failure
through `projectCheckedFactsSourceFailures`.

| Code | Name | `.def` catalog | Projector | Producer | Milestone and status |
|---|---|---|---|---|---|
| `ZOM2038` | `ExtendedUnicodeEscapeValueOutOfRange` | `compiler/diagnostics/defs/diagnostics-parse.def:47-48` (existing) | Shared lexer `diagnostics::SourceDiagnosticSink` via `errorAt` in `compiler/lexer/lexer.cc` (`:1466-1475`); no separate projector | `compiler/lexer/lexer.cc` `lexUnicodeEscape` extended `\u{...}` range check (`:1466-1475`, `errorAt` at `:1471`) | Baseline and every milestone; existing, preserved unchanged for values above `0x10FFFF` while surrogate values report proposed `ZOM2116` |
| `ZOM2115` | `InvalidUtf8Escape` | `compiler/diagnostics/defs/diagnostics-parse.def` (lexer/parser partition; next after `ZOM2113`; `ZOM2114` is claimed by RFC 0067) | Shared lexer `diagnostics::SourceDiagnosticSink` via `errorAt`/`error` templates in `compiler/lexer/lexer.cc`; no separate projector | `compiler/lexer/lexer.cc` string, character, and template escape validation (`lexString`/`lexUnicodeEscape`, `:1395-1423,1443-1487`) | Milestone 1; proposed, registry confirmation before emission |
| `ZOM2116` | `UnicodeEscapeSurrogate` | `compiler/diagnostics/defs/diagnostics-parse.def` (same lexer block) | Same shared lexer `SourceDiagnosticSink` | `compiler/lexer/lexer.cc` `lexUnicodeEscape` (`:1443-1487`) | Milestone 1; proposed, registry confirmation before emission |
| `ZOM3011` | `CircularImport` | `compiler/diagnostics/defs/diagnostics-module.def` (module partition; currently not registered) | `compiler/binder/diagnostics/module-graph-source-diagnostic-projector.{h,cc}` | Pre-SCC cycle gate in `compiler/driver/session/package-workspace.cc` and `compiler/workspace/query/module-graph/**` before SCC publication (`compiler/workspace/query/module-graph/materialized-module-graph-query.cc:530`) | Milestone 3; currently spec-only (`docs/spec/chapters/13-modules-and-imports.md:83`), pending registration and projection before emission |
| `ZOM3014` | `CircularReexport` | `compiler/diagnostics/defs/diagnostics-module.def` (same module partition) | `compiler/binder/diagnostics/module-graph-source-diagnostic-projector.{h,cc}` | Same pre-SCC gate, classifying a foreign re-export edge in the cycle witness | Milestone 3; currently spec-only (`docs/spec/chapters/13-modules-and-imports.md:86`), pending registration and projection before emission |
| `ZOM4009` | `TypeCheckerTypeMismatch` | `compiler/diagnostics/defs/diagnostics-checker.def:34` (existing) | Checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) after argument-schema and production validation (`compiler/checker/inference/checked-facts-validation.cc:877-1198`; `Type`, `Type` at `:913,1051`, `Body`/`Inference`/`TypeMismatch` at `:1051-1053`), with `CHECKER_ERROR(TypeCheckerTypeMismatch)` at `compiler/checker/checker-source-diagnostics.def:12`; the `bodyProjection` branch (`:788-800`) applies only if a signature failure wraps a verified body projection; not in `SignatureSourceDiagnostic` | `compiler/checker/body/body-diagnostics.cc:45-71` `rejectTypeMismatch` (body inference, statement, expression, and call rails, e.g. `compiler/checker/body/body-checker.cc:232,353`) | Baseline and every milestone; existing, reused where no more specific code applies; a future signature-rail emitter must add `SignatureSourceDiagnostic::TypeCheckerTypeMismatch = 4009` and its projection argument schema before emission |
| `ZOM4024` | `CannotMutateImmutableVariable` | `compiler/diagnostics/defs/diagnostics-checker.def:47` (existing) | Checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) with `checker-source-diagnostics.def:22` and `checked-facts-validation.cc:896,1080` (`Identifier` argument, `Body`/`Mutation`/`InvalidOperation`); not in `SignatureSourceDiagnostic` because module-scope assignment is rejected as `ZOM4105` on the signature rail | `compiler/checker/body/body-diagnostics.cc:1046-1068` `rejectCannotMutateImmutableVariable` and redundant-write construction at `:1181`, called from `compiler/checker/body/body-borrows.cc:170`, `body-calls.cc:122,207,1054`, and `body-statements.cc:300,328,374` | Baseline and every milestone; existing, used for assignment to immutable module `let` or `const` in body code |
| `ZOM4028` | `InvalidBinaryOperands` | `compiler/diagnostics/defs/diagnostics-checker.def:51-52` (existing) | Both rails: signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) with `checker-source-diagnostics.def:25` and `checked-facts-validation.cc:952,1092` (`Operator`/`Type`/`Type`, `Body`/`Operator`/`InvalidOperation`); `bodyProjection` branch `:788-800` only for wrapped verified body failures | Signature rail `compiler/checker/facts/signature-item-bindings.cc:283-284` emitted at `:353` (`SignatureSourceDiagnostic::InvalidBinaryOperands = 4028` at `signature-facts.h:1222`); body rail `compiler/checker/body/body-diagnostics.cc:422-451` `rejectInvalidBinaryOperands` called from `body-expressions.cc:406`; operator display schema validated by `operator-kind.cc:559-577` (`OperatorDiagnostic` at `operator-kind.h:154-159`) | Baseline and every milestone; existing, both rails |
| `ZOM4029` | `InvalidComparisonOperands` | `compiler/diagnostics/defs/diagnostics-checker.def:53-54` (existing) | Both rails: signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) with `checker-source-diagnostics.def:26` and `checked-facts-validation.cc:953,1093`; `bodyProjection` branch `:788-800` only for wrapped verified body failures | Signature rail `signature-item-bindings.cc:283-284` emitted at `:353` (`signature-facts.h:1223`); body rail `body-diagnostics.cc:422-451` (comparison selection at `:438`) called from `body-expressions.cc:406`; `operator-kind.h:157` and `operator-kind.cc:559-577` | Baseline and every milestone; existing, both rails |
| `ZOM4050` | `ArrayElementTypeMismatch` | `compiler/diagnostics/defs/diagnostics-checker.def:68-69` (existing) | Both rails: signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) with `checker-source-diagnostics.def:38` and `checked-facts-validation.cc:917,1131` (`Type`/`Type`, `Body`/`Aggregate`/`TypeMismatch`) | Signature rail `signature-item-bindings.cc:335` emitted at `:353` (`signature-facts.h:1225`); body rail `body-diagnostics.cc:601-624` called from `body-arrays.cc:86` | Baseline and every milestone; existing, both rails; Milestone 1 preserves the signature-rail code while propagating element range errors as `ZOM4077` |
| `ZOM4077` | `BodyLiteralOutOfRange` | `compiler/diagnostics/defs/diagnostics-checker.def:92` (existing) | Both rails: signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`; the module-binding transfer at `signature-item-bindings.cc:396-401` creates a direct `SignatureSourceFailureRef` with no `bodyProjection`); checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) with `checker-source-diagnostics.def:42` and `checked-facts-validation.cc:968,1140` (`Literal`/`PrimitiveType`, `Body`/`Constant`/`FailedInference`); `bodyProjection` branch `:788-800` for wrapped verified body failures | `compiler/checker/facts/scalar-literal-facts.cc:40-62` `rejectLiteralOutOfRange` (`checked::CheckerErrorId::BodyLiteralOutOfRange` at `:51`); signature transfer at `signature-item-bindings.cc:372-402` (`SignatureSourceDiagnostic::BodyLiteralOutOfRange` at `:397`, enum at `signature-facts.h:1229`); body callers reach it through `scalar_literal::FactEmitter::emit` | Baseline and every milestone; existing, both rails; Milestone 1 reuses the signature transfer for element literals |
| `ZOM4081` | `ConstantArithmeticFailure` | `compiler/diagnostics/defs/diagnostics-checker.def:94-95` (existing) | Checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) with `checker-source-diagnostics.def:44` and `checked-facts-validation.cc:970,1143` (`Operator`, `ConstantEvaluation`/`Constant`/`InvalidOperation`); not in `SignatureSourceDiagnostic` | `compiler/checker/body/body-diagnostics.cc:626-648` `rejectConstantArithmeticFailure` called from `body-expressions.cc:460`; operator display schema validated by `operator-kind.h:158` and `operator-kind.cc:559-577` | Baseline and every milestone; existing, body and constant-evaluation rail; a future signature-rail constant evaluator must register `SignatureSourceDiagnostic::ConstantArithmeticFailure = 4081` and its projection validation before emission |
| `ZOM4087` | `ModuleBindingInitializerRequired` | `compiler/diagnostics/defs/diagnostics-checker.def:105-106` (existing) | Signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); no `checker-source-diagnostics.def` entry and no `checked::CheckerErrorId` member | `signature-item-bindings.cc:198-220` emitted at `:212` (`SignatureSourceDiagnostic::ModuleBindingInitializerRequired = 4087` at `signature-facts.h:1231`) | Baseline and every milestone; existing, signature rail only, unchanged |
| `ZOM4103` | `BinaryOperatorSemanticsUnavailable` | `compiler/diagnostics/defs/diagnostics-checker.def:134` (existing) | Both rails: signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); checked-facts rail `projectCheckedFactsSourceFailures` (`:878-913`) with `checker-source-diagnostics.def:46` and `checked-facts-validation.cc:957,1097` (`Operator`, `Body`/`Operator`/`InvalidOperation`) | Signature rail `signature-item-bindings.cc:275` emitted at `:353` (`signature-facts.h:1239`); body rail `body-diagnostics.cc:509-530` called from `body-expressions.cc:430,884` | Baseline and every milestone; existing, both rails |
| `ZOM4104` | `ModuleInitializerSemanticsUnavailable` | `compiler/diagnostics/defs/diagnostics-checker.def:135-136` (existing) | Signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); no `checker-source-diagnostics.def` entry and no `checked::CheckerErrorId` member | `signature-item-bindings.cc:347-353` (`SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable = 4104` at `signature-facts.h:1240`) | Baseline and every milestone; existing, signature rail only, unchanged |
| `ZOM4105` | `ModuleStatementSemanticsUnavailable` | `compiler/diagnostics/defs/diagnostics-checker.def:137-138` (existing) | Signature direct branch `projectSignatureSourceDiagnostics` (`compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}:777-851`, projecting `static_cast<diagnostics::DiagID>(failure.diagnostic)` at `:838`); no `checker-source-diagnostics.def` entry and no `checked::CheckerErrorId` member | `compiler/checker/facts/signature-facts-builder.cc:539-579` emitted at `:569` via `SignatureSourceDiagnostic::ModuleStatementSemanticsUnavailable` (`compiler/checker/facts/signature-facts.h:1241`) | Baseline and every milestone; existing, signature rail only, preserved unchanged |
| `ZOM4127` | `ExternDeclarationSemanticsUnavailable` | `compiler/diagnostics/defs/diagnostics-checker.def:180-181` (existing) | Signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); no `checker-source-diagnostics.def` entry and no `checked::CheckerErrorId` member | `compiler/checker/facts/signature-item-bindings.cc:79-94` emitted at `:86` (`SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable = 4127` at `compiler/checker/facts/signature-facts.h:1259`) | Baseline and every milestone; existing, signature rail only, unchanged |
| `ZOM4134` | `MemberConstantSemanticsUnavailable` | `compiler/diagnostics/defs/diagnostics-checker.def:208-209` (existing) | Signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); registered in `checker-source-diagnostics.def:54` (`checked::CheckerErrorId` member exists) but baseline produces it only on the signature rail; no body-rail producer | `signature-item-bindings.cc:109-128` emitted at `:120` (`SignatureSourceDiagnostic::MemberConstantSemanticsUnavailable = 4134` at `signature-facts.h:1263`) | Baseline and every milestone; existing, signature rail only, unchanged |
| `ZOM4135` | `DestructuringBindingSemanticsUnavailable` | `compiler/diagnostics/defs/diagnostics-checker.def:214-215` (existing) | Signature direct branch `projectSignatureSourceDiagnostics` (`:777-851`, cast at `:838`); registered in `checker-source-diagnostics.def:55` (`checked::CheckerErrorId` member exists) but baseline produces it only on the signature rail; no body-rail producer | `signature-item-bindings.cc:139-166` emitted at `:157` (`SignatureSourceDiagnostic::DestructuringBindingSemanticsUnavailable = 4135` at `signature-facts.h:1264`) | Baseline and every milestone; existing, signature rail only, unchanged |
| `ZOM4184` | `ModuleStorageTypeUnsupported` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition, proposed after `ZOM4183`) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | `compiler/checker/facts/signature-item-bindings.cc` module storage type classification (Copy and no drop/deinit obligations) | Milestone 4; proposed, registry confirmation before emission |
| `ZOM4185` | `InitializationDependencyCycle` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | Checker initialization-plan validation consuming the typed plan failure from the module-system plan builder (`compiler/workspace/**`, `compiler/driver/**`) | Milestone 3; proposed, registry confirmation before emission |
| `ZOM4186` | `MutableGlobalAcrossTasks` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | Checker capability gate over module and crate task-capability facts (mutable binding, task construct, export) | Milestone 4; proposed, registry confirmation before emission |
| `ZOM4187` | `ConstantEvaluationLimitExceeded` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | `compiler/checker/facts/constant-evaluation.cc` deterministic step, depth, and value-size budgets | Milestone 2; proposed, registry confirmation before emission |
| `ZOM4188` | `ConstantArrayLengthMismatch` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | `compiler/checker/facts/signature-item-bindings.cc` and `compiler/checker/facts/constant-evaluation.cc` fixed-array length validation | Milestone 2; proposed, registry confirmation before emission |
| `ZOM4189` | `ConstantIndexOutOfBounds` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | `compiler/checker/facts/constant-evaluation.cc` constant index bounds check | Milestone 2; proposed, registry confirmation before emission |
| `ZOM4190` | `CrossCrateInitializationUnsupported` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | Checker capability gate over the verified cross-crate initialization capability summary produced by module-system/package graph validation; module-system computes the fact, binder-checker emits | Milestone 3; proposed, registry confirmation before emission |
| `ZOM4191` | `ConstantAddressUnavailable` | `compiler/diagnostics/defs/diagnostics-checker.def` (checker partition, proposed after `ZOM4190`) | `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}` with `compiler/checker/checker-source-diagnostics.def` | `compiler/checker/body/body-borrows.cc` `checkBorrow` and place analysis when a shared or mutable borrow or explicit address-of operand is a `const` binding; assignment to `const` stays existing `ZOM4024` | Milestone 2; proposed, registry confirmation before emission |

Partition ownership notes:

- **Checker source projection rails.** Checker source failures reach the
  frontend pipeline through exactly two rail contracts in
  `compiler/checker/diagnostics/checker-source-diagnostic-projector.{h,cc}`
  (call sites `compiler/driver/session/frontend-pipeline.cc:764,842,1059,1221`
  for signature failures and `:1270,1317` for checked-facts failures). The
  signature rail serializes a `SignatureSourceDiagnostic`
  (`compiler/checker/facts/signature-facts.h:1208-1271`) whose enumerator
  values equal catalog `DiagID` values; `projectSignatureSourceDiagnostics`
  (`:777-851`) does not require a `CHECKER_ERROR` entry for direct failures
  and projects the enum with `static_cast<diagnostics::DiagID>` at `:838`.
  The checked-facts rail uses `checked::CheckerErrorId`, instantiated from
  `compiler/checker/checker-source-diagnostics.def:4-59` by
  `compiler/checker/diagnostics/checker-diagnostic-id.{h,cc}`, and
  `projectCheckedFactsSourceFailures` (`:878-913`) after
  `validArgumentSchema`, `validDiagnosticProduction`, and `validSourceFailure`
  (`compiler/checker/inference/checked-facts-validation.cc:877-1198`)
  validate the failure. `ZOM4009`, `ZOM4024`, and `ZOM4081` are currently
  checked-facts-rail codes only; `ZOM4087`, `ZOM4104`, and `ZOM4105` are
  signature-rail codes only with no `checker-source-diagnostics.def` entry;
  `ZOM4028`, `ZOM4029`, `ZOM4050`, `ZOM4077`, and `ZOM4103` have producers on
  both rails; `ZOM4134` and `ZOM4135` have `CheckerErrorId` registry entries
  (`checker-source-diagnostics.def:54-55`) but only the signature-rail producer
  exists on this baseline. The derived `OperatorDiagnostic` enum
  (`compiler/checker/operator-kind.h:154-159`) mirrors `ZOM4028`, `ZOM4029`,
  and `ZOM4081` for operator display validation (`operator-kind.cc:559-577`)
  and must move with any name or argument change. Proposed checker codes must
  pick their rail explicitly at registry confirmation: signature-rail codes add
  a `SignatureSourceDiagnostic` enumerator and signature projection validation,
  while checked-facts-rail codes add a `CHECKER_ERROR` entry plus
  `validArgumentSchema` and `validDiagnosticProduction` cases. A signature-only
  code must not claim a `CHECKER_ERROR` entry, and a checked-facts-only code
  must not claim a `SignatureSourceDiagnostic` enumerator.
- `ZOM4185` and `ZOM4190` both belong to the checker partition
  (`compiler/diagnostics/defs/diagnostics-checker.def`, `4xxx`) and are
  projected through the checker source diagnostic projector and
  `compiler/checker/checker-source-diagnostics.def`. `ZOM4185` is a
  checker-owned initialization-plan semantic rejection after the module graph
  is acyclic; module import and re-export cycles remain module-partition
  `ZOM3011`/`ZOM3014` emitted through the module-graph source diagnostic
  projector. `ZOM4190` is emitted by binder-checker from a verified
  cross-crate capability fact computed by module-system; it is not a
  module-graph source-failure code, so it stays in the checker partition with
  the rest of the `ZOM4184`-`ZOM4191` block. If the diagnostics owner moves
  `ZOM4190` to another partition during registry confirmation, the code,
  registry entry, rail-specific `SignatureSourceDiagnostic` or
  `checker-source-diagnostics.def` entry, projector validation, and tests move
  together before emission.
- `ZOM3011` and `ZOM3014` are currently spec-only: they appear in
  `docs/spec/chapters/13-modules-and-imports.md` and are claimed by RFC
  0004/0008, but neither is registered in any `.def` catalog (including
  `compiler/diagnostics/defs/diagnostics-module.def`) and neither has a
  projector case. Milestone 3 must register both in
  `diagnostics-module.def`, add module-graph source projector coverage and
  conformance tests, and only then emit them. `ZOM4105` is existing and
  unchanged; its producer (`compiler/checker/facts/signature-facts-builder.cc:539-579`,
  emit at `:569`) and its direct signature-rail projection
  (`projectSignatureSourceDiagnostics`, `:777-851`, cast at `:838`) are
  already live, and it has no `checker-source-diagnostics.def` entry.

Adjacent claims and conflict-free allocation:

- Lexer/parser block: DRAFT RFC 0067 claims `ZOM2114`
  (`InvalidVerifyAttribute`, `docs/rfc/0067-native-contracts-and-formal-verification.md` section `Diagnostics Partition And Failure Rails` at `:5674-5737`; `ZOM2114` at `:1461` and `:5694`),
  so this RFC does not reuse `ZOM2114`. The first conflict-free contiguous
  block is `ZOM2115`-`ZOM2116`.
- Checker block: existing and claimed ranges through `ZOM4183` are occupied as
  follows: the registry ends at `ZOM4158` (RFC 0062/0066 claims cover
  `ZOM4137`-`ZOM4158`); ACCEPTED RFC 0065 claims `ZOM4161`-`ZOM4168` and
  `ZOM4171`-`ZOM4173`; RFC 0063 claims `ZOM4169`; ACCEPTED RFC 0064 claims
  `ZOM4174`-`ZOM4182`; and RFC 0024/0005/0015 claim `ZOM4183`
  (`CopyImplConflictsWithLogicalDrop`). The first conflict-free contiguous
  block above all claims is `ZOM4184`-`ZOM4191`.
- A repository search over `compiler/diagnostics/**`, `docs/**` (including all
  RFC statuses and tracking files), and `tests/**` for `ZOM2115`, `ZOM2116`,
  and `ZOM4184`-`ZOM4191` returns occurrences only in
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`
  and `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md`;
  none of the newly proposed numbers is claimed elsewhere in the repository.
- A future registry change must confirm the numbers and names before emission.
  If the registry owner assigns a different block, the whole block moves
  together and must not overlap any existing or RFC-claimed range.

`ZOM4081` currently prints one operator argument
(`compiler/diagnostics/defs/diagnostics-checker.def:94`); if the diagnostics
owner decides overflow and non-finite results need distinct headlines, those
become additional proposed codes after `ZOM4191`, after verifying the next free
block, rather than overloading `ZOM4081`.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| RFC governance, index, and tracking | `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`, `docs/rfc/README.md`, `docs/rfc/tracking/**` | `rfc` |
| Lexer escape validation, lexical rules, and grammar-facing literal contract | `compiler/lexer/**`, `compiler/syntax/**`, `docs/spec/chapters/02-lexical-structure.md`, `docs/spec/chapters/04-expressions.md`, `docs/spec/chapters/17-grammar-reference.md`, `docs/spec/ZomLexer.g4` | `lexer-parser` |
| Constant evaluation, module binding typing, signature diagnostics, marker and capability consumption | `compiler/checker/**`, `compiler/type/**`, `compiler/binder/**`, `docs/spec/chapters/03-types.md`, `docs/spec/chapters/06-declarations.md` | `binder-checker` |
| Module initialization plan, pre-SCC cycle gate, cross-module dependency ordering, crate/module graph and session wiring | `compiler/driver/**`, `compiler/workspace/**`, `compiler/binder/graph/module-*`, `compiler/binder/diagnostics/module-graph-source-diagnostic-projector.cc`, `compiler/identity/**`, `compiler/package/**`, `docs/spec/chapters/13-modules-and-imports.md` | `module-system` |
| Diagnostic catalog additions, projectors, and initialization panic boundary documentation | `compiler/diagnostics/**`, `compiler/checker/checker-source-diagnostics.def`, `docs/spec/chapters/11-error-handling.md` | `error-system` |
| Concurrency capability gate and shared mutable-state memory model | `docs/spec/chapters/15-concurrency.md`, `runtime/task/**` | `concurrency` |
| HIR/MIR/LIR global storage, initialization manifest, coordinator, LLVM emission, and multi-module native path | `compiler/hir/**`, `compiler/mir/**`, `compiler/lir/**`, `compiler/backend/**`, `compiler/artifact/**`, `tools/zomc/**` | `ir-backend` |
| Runtime entry/process contract, exit and drop boundary, core-facing built-ins | `runtime/entry.c`, `runtime/process.c`, `runtime/panic.h`, `runtime/panic.c`, `core/src/**`, `docs/spec/chapters/14-memory-management.md` | `runtime-memory` |
| Specification and design-note alignment | `docs/spec/chapters/**`, `docs/design/ir/lir.md`, `docs/design/ir/built-mir.md`, `docs/design/language/**`, `docs/design/remaining-work-task-list.md`, `docs/plan/**` | `spec-audit` |
| Unit, lit, conformance, native, coverage, and repository gate evidence, plus the landed RFC 0071 Layer 4 specification and harness for this RFC and staged Layer 3 harnesses | `tests/**`, `tests/formal/**`, `docs/formal/specs/**`, `scripts/**`, `.github/workflows/**` | `verification` |

## Security And Safety Impact

Memory safety: module storage uses verified target layout and alignment,
read-only segments for immutable bindings, and explicit zero-or-image
initialization for writable bindings. Only `Copy` types without drop
obligations are admitted, so no global leaks, double drops, or unowned
destructors exist. Zero-sized storage uses a module-private one-byte sentinel
(ReadOnly for immutable bindings; Writable-class for mutable bindings only so
`&mut` has a valid address, with no byte reads or writes through it) and the
verifier distinguishes source module globals from compiler-generated frame
sentinels by identity provenance. Deterministic symbol names use canonical identity digests and
the existing safe symbol charset, and module symbols cannot enter the reserved
`__zom_` runtime domain or impersonate runtime entries.

Concurrency safety: this contract completes the safe-code data-race barrier
for module storage. Shared references to immutable globals obey RFC 0062
`Sync` proofs; `&mut` never crosses a task boundary; mutable globals are
rejected in task-capable programs and never exported in Milestone 4. A data race on
non-atomic memory where one task writes remains unreachable in safe admitted
code, matching RFC 0063. Future synchronized globals must use RFC 0063
`Mutex`/`RwLock`/`Atomic*` types with explicit lock guards or orderings and
their own `Sync` proofs. The verifier checks initialization plan order and
global storage classes independently, so a checker or builder defect surfaces
as an internal incident rather than a misordered or racy image.

Compiler safety: constant evaluation is pure, bounded, and host-independent;
it performs no I/O, allocation, or user call and cannot read environment or
memory state. Deterministic step, depth, and size budgets prevent compiler
exhaustion from user-controlled constant expressions, and every failure is a
source diagnostic, never an internal incident. Lexer escape validation prevents
ill-formed UTF-8 token payloads from reaching later stages.

Process-termination safety: initialization panic follows RFC 0046 immediate
termination with status `101` and no cleanup, `main`, or later initializer
execution, removing the risk of running further user code from a failed
initialization. The compiler emits explicit ordered calls rather than platform
constructor sections, so initialization order cannot be changed by linker
layout or toolchain defaults.

## Drawbacks And Risks

- **Scope and sequencing risk.** Multi-module native emission, initialization
  planning, aggregate constant evaluation, and writable globals touch four
  layers (checker, module planner, MIR/LIR/LLVM, tooling). The milestone split
  (Milestones 1 through 4) and fail-closed diagnostics limit the blast radius,
  but Milestone 3 is the largest milestone and must not combine with Milestone 2
  or Milestone 4.
- **Behavior change for module initializers.** The baseline selects at most one
  module initializer as fallback and skips module initializers when a named
  entry exists. Under Milestone 3 all module initialization actions execute before
  `main`, and fallback selection follows source order instead of Built MIR
  identity-key order. This is an intentional pre-1.0 semantic change; tests
  and docs migrate in the same milestone with no dual behavior.
- **Conservative admission.** Immutable module `let` is restricted to
  compile-time evaluable initializers; non-Copy and drop-bearing globals are
  rejected; runtime initializers cannot call functions in Milestone 3; mutable
  globals are restricted to non-task programs. This limits expressiveness but
  keeps ownership, drop, and data-race semantics sound until dedicated
  contracts exist.
- **Dependency on unlanded RFCs and staged formal evidence.** Synchronized
  mutable globals depend on RFC 0063 `Mutex`/`Atomic*` types. The RFC 0046 abort
  panic renderer and exit-`101` contract are already landed on develop (PR #112,
  commit `8488200d`), so Milestone 3 is not gated on unlanded RFC 0046
  implementation work. RFC 0071 is present on develop as a DRAFT
  framework. On baseline `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117),
  the Stage A RFC 0070 Layer 4 TLA+/TLC specification, trace harness, assurance
  manifest, and Tier 0/Tier 1 CI jobs have landed and are CI-verified green,
  satisfying the Stage A `ACCEPTED` design gate, with ten-owner review
  completed and RFC 0070 accepted on 2026-12-27; Stage B live-implementation
  trace replay remains OPEN as a mandatory Milestone 3 blocker until Milestone 3
  emits conformant test-only traces, and the Layer 3a/Layer 3b lowering
  harnesses remain staged and not yet created. Milestones 2-4 must keep the
  Stage B and lowering gates explicit and fail-closed rather than claiming
  verification that has not landed.
- **Constant evaluator fidelity.** Cross-target constant evaluation must use
  target widths and IEEE 754 rounding identically to runtime execution.
  Golden ztests cover signed/unsigned boundaries, overflow, non-finite
  results, and array/aggregate shapes; the chosen budgets and aggregate limits
  are fixed and tested rather than host-dependent.
- **Specification drift during rollout.** Chapter 6 already shows aggregate
  and computed `const` examples that only become admitted in Milestone 2. Per the
  spec-alignment rule, each milestone updates the spec only for constructs it
  actually ships; the RFC itself records the target contract, and readers must
  not treat unimplemented examples as current behavior until the landing
  milestone.

## Alternatives Considered

- **Platform constructor sections (`.init_array`, `__mod_init_func`,
  `llvm.global_ctors`).** Rejected: ordering across objects and linkers is
  toolchain-dependent, the LIR verifier cannot check it, and it conflicts with
  deterministic cross-module ordering and the explicit pre-`main` contract.
- **Module discovery order or lexicographic file order as the cross-module
  order.** Rejected: discovery order depends on filesystem and graph
  materialization, file order does not express dependency, and neither is
  stable across incremental builds. Canonical `ModuleKey` tie-break after
  dependency ordering is deterministic and independent of discovery.
- **Lazy first-access initialization with a guard word.** Rejected for this
  contract: it introduces hidden synchronization, recursion detection, and
  unobservable timing into safe code, and it complicates the data-race and
  verification story. Deterministic pre-entry initialization matches the
  existing `zom.module_init` startup path.
- **Bare `static mut`-style unsafe mutable globals.** Rejected because ZOM
  does not yet have a complete unsafe soundness checker, and RFC 0062/0063
  require safe code to be race-free. Synchronized `Sync` containers are the
  intended path for cross-task mutation.
- **Storage-backed `const` with an address.** Rejected because Chapter 6
  explicitly states that `const` has no stable storage address and that
  storage-backed globals are separate (`docs/spec/chapters/06-declarations.md:240-242`).
  Keeping `const` non-addressable preserves value substitution and avoids
  identity and mutability ambiguity.
- **Exit-time global destructors or `deinit` on normal exit.** Rejected:
  process exit runs through libc `exit` (`runtime/process.c:10-15`) and abort
  runs no cleanup at all (RFC 0046); exit-time destructors add ordering,
  reentrancy, and partial-initialization risk. A future RFC may define a
  deterministic global cleanup phase if owning globals are ever admitted.
- **Evaluating constants in HIR/MIR instead of the checker.** Rejected:
  canonical `ConstantEvaluationFact`, dependency digests, HIR verification,
  and codec already belong to the checker rail; duplicating evaluation in HIR
  or MIR would create two sources of truth and turn user errors into internal
  invariants.
- **Admitting function calls in module initializers immediately.** Rejected:
  calls require purity/effect summaries, cross-module call-graph edges, and
  recursion/order rules. Milestone 3 keeps the initializer subset closed and
  fail-closed until a dedicated contract exists.
- **Retaining only the baseline's single module-initializer behavior.** Rejected: it
  cannot represent immutable and mutable storage, skips initialization when a
  named entry exists, and has no cross-module story.

## Compatibility And Rollout

This is a pre-1.0 contract with no released compatibility surface to preserve.
Each milestone changes producers, consumers, verifiers, tests, and affected spec or
design text in the same change; no dual code path, legacy syntax, or versioned
internal type is introduced.

User-visible migration on acceptance:

- Milestone 1 changes `let values: [u8; 2] = [1, 256];` from `ZOM4104` to `ZOM4077`
  at the `256` element, and changes invalid escape payloads such as `"\xFF"`,
  `"\xC3\xA9"`, `"\u{D800}"`, and `'\x80'` from a checker incident to lexer
  source diagnostics (proposed `ZOM2115`/`ZOM2116`). Array type mismatches
  remain `ZOM4050`; normalized float overflow remains `ZOM4077`.
- Milestone 2 makes scalar computed and aggregate `const`/immutable `let`
  initializers accepted where they were rejected with `ZOM4104` or
  `ZOM4050`; previously rejected forms now either produce their exact source
  diagnostic or lower to read-only global data.
- Milestone 3 changes module initialization from "at most one fallback entry
  function" to "all module initialization actions in deterministic plan order
  before the named entry". Multiple module initializers now all execute;
  fallback selection uses source order. Existing baseline entry selection tests
  remain valid for named-entry priority and invalid-named-entry blocking and
  are extended for source-order fallback and coordinator execution.
- Milestone 4 admits writable globals in non-task programs and rejects non-Copy or
  exported mutable globals and mutable globals in task-capable programs with
  the proposed diagnostics.

Persisted artifacts: the checker canonical facts codec covers
`ConstantEvaluationFact.dependencies`; populating it requires codec and
verifier round-trip updates in Milestone 2. No on-disk file format, package manifest,
or command-line interface changes. Generated objects gain deterministic
`zom.global.<digest>` and `zom.module.init.<digest>` symbols; the executable
inspector and runtime domain remain unchanged except that ordinary `zom.`
symbols are permitted and inspected like other user symbols.

Rollback is milestone-local: Milestone 1 is independent and can be reverted
alone; Milestone 2 depends on Milestone 1 diagnostics; Milestone 3 depends on
Milestone 2 constant data and the module initialization plan; Milestone 4
depends on Milestone 3 storage and capability facts. Reverting a milestone
restores the previous compiler behavior with no persisted migration and no
compatibility shim. Milestone 3's native exit-`101` panic evidence uses the
already landed RFC 0046 abort renderer on develop (`runtime/panic.c`, PR #112,
commit `8488200d`), so it has no unlanded runtime dependency; the P0
`ACCEPTED` gate is the two-stage RFC 0071 Layer 4 evidence gate, whose Stage A
design-gate evidence landed on develop in PR #117 (`59bcf422ccb0fbb19d5c51ef379131d1187b40ee`)
and was strengthened in `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, with
ten-owner review completed and RFC 0070 accepted on 2026-12-27, while Stage B
live-implementation trace replay remains OPEN as a mandatory Milestone 3 blocker
until Milestone 3 and the staged Layer 3a/Layer 3b lowering gates remain
fail-closed until those harnesses land.

## Documentation And Teaching Plan

- `docs/spec/chapters/06-declarations.md`: after each accepting milestone, state
  the module storage classes, addressability, `Copy` constraint, source order,
  constant evaluator layers, and the no-exit-drop rule. Keep examples aligned
  with what the milestone actually accepts; do not present L2 aggregate or computed
  examples as current behavior before Milestone 2 lands.
- `docs/spec/chapters/13-modules-and-imports.md`: document cross-module
  initialization dependency order, canonical module-key tie-break,
  `InitializationDependencyCycle`, and the single-crate scope / cross-crate
  rejection in Milestone 3. Milestone 3 also documents the pre-SCC source cycle gate that
  emits existing `ZOM3011`/`ZOM3014` for reachable import/re-export cycles;
  broader Chapter 13.9 registry/witness completeness remains with the owning
  module-system follow-up.
- `docs/spec/chapters/02-lexical-structure.md`, `docs/spec/chapters/17-grammar-reference.md`,
  and `docs/spec/ZomLexer.g4`: document in Milestone 1 that `\xNN` escapes in string,
  character, and template literals admit only ASCII bytes `00`-`7F`, that every
  high-byte `80`-`FF` escape is rejected even when consecutive escapes would
  spell valid UTF-8, and that Unicode escapes exclude surrogates, with exact
  `ZOM2115`/`ZOM2116` diagnostics. Align the `.g4` `HEX_ESCAPE` rule and
  Unicode/template escape validation with the C++ lexer and the same corpus.
- `docs/spec/chapters/03-types.md`, `14-memory-management.md`, and
  `15-concurrency.md`: document module storage lifetime, no exit drop, `Sync`
  sharing, and the mutable-global task gate in Milestone 4.
  `docs/spec/chapters/11-error-handling.md:115-142` already specifies the
  landed RFC 0046 abort panic record, the 8,192-byte output bound, exit code
  `101`, and the no-unwind/no-cleanup rule. Milestone 3 aligns the
  initialization-panic documentation with that existing Section 11.3.2 text by
  adding only the module-initialization call-site note that an initialization
  panic follows the same abort path without calling `main` or later
  initializers; it introduces no new record layout, bound, or exit status.
- `docs/design/ir/lir.md`: in Milestone 1 align entry priority and fallback text
  with the implementation and note the baseline identity-key first-eligible
  order; in Milestones 2 and 3 document read-only/writable globals,
  deterministic domain-separated symbol names, external-linkage hidden-visibility
  `zom.module.init.<digest>` functions, the init-only coordinator rule, and the
  `zom.module_init` coordinator; in Milestone 4 document writable initializer
  records and concurrency capability rejection.
- `docs/design/ir/built-mir.md`: document the initialization manifest/ordinal
  and dynamic action representation once Milestone 3 introduces it.
- `docs/design/language/values-places-and-evaluation.md` and
  `docs/design/remaining-work-task-list.md`: replace the scalar-only module
  initializer claims with the landed milestones and record completion per
  milestone.
- `docs/formal/specs/rfc-0070-module-initialization/`: carry the landed protocol
  model and trace-validation record for this RFC's DAG initialization and
  panic-`101` contract (PR #117, commit `878cd911`, CI-verified on baseline
  `59bcf422ccb0fbb19d5c51ef379131d1187b40ee`); Milestone 3 adds the Stage B
  live-implementation trace emission and replay record.
- Teach the decision rule: use `const` for substitution values, immutable
  `let` for addressable read-only data, and `mut` only for main-thread mutable
  state; share read-only data across tasks only when the type is `Sync`; wrap
  shared mutable state in synchronized containers when RFC 0063 lands; never
  rely on linker constructor order or exit-time global cleanup.

## Operational Readiness

- CI and developer lanes stay on the existing CMake presets and CTest labels.
  Linux Debug/sanitizer unit and conformance lanes run through
  `ctest --preset default -L unittest` and `ctest --preset default -LE unittest`
  as in `.github/workflows/CI.yml:253-321`; macOS Debug runs the existing
  `check-unit-tests` matrix job; LLVM native verification runs
  `LLVM_DIR=<pinned LLVM 22.1.8> cmake --preset llvm`,
  `cmake --build --preset llvm`, and
  `ctest --test-dir build-llvm -L llvm --output-on-failure`; coverage runs
  `cmake --preset coverage`, `cmake --build --preset coverage`, and
  `ctest --preset coverageTests` or `ctest --preset coverageCollectionTests`,
  with 75% patch-line coverage for changed production files as an RFC-local
  target only. Neither `codecov.yml` (which keeps its project/patch
  configuration defaults) nor `scripts/check-coverage-lcov.py` (which validates
  required source records) enforces this 75% number; milestones report measured
  patch-line coverage against the target and run
  `python3 scripts/check-coverage-lcov.py unittests <source> <output>` for
  required source validation.
- Runtime assets: `runtime/entry.c` already calls `zom.module_init` and
  `__zom_runtime_exit` (`runtime/entry.c:7-21`); no runtime archive ABI change
  is required for the coordinator. `runtime/panic.c` already implements the
  RFC 0046 abort renderer with the fixed 8,192-byte buffer and exit code `101`
  (PR #112, commit `8488200d`), and `runtime/process.c` keeps the normal exit
  path. No planned milestone modifies `runtime/**` C units, so the RFC 0071
  Layer 1 CBMC trigger is not engaged by this RFC's contract; if an
  implementation milestone changes any `runtime/**` C file, it must run the
  RFC 0071 Layer 1 CBMC bundle for every changed runtime C unit before
  landing. The closed LIR runtime symbol domain and executable inspector
  continue to reject `__zom_` impersonation; new `zom.` symbols are verified by
  the existing symbol-charset and placement rules.
- Diagnostics registry owner (`error-system`) must confirm the proposed code
  numbers and names before any milestone emits them; CI's diagnostic coverage
  gate checks registration, emission, and conformance coverage per code.
  Registry confirmation also fixes each proposed code's projection rail
  (`SignatureSourceDiagnostic` for signature-stage failures and
  `CHECKER_ERROR` for checked-facts failures), argument schema, and producer
  mapping before any emitter lands.
- Formal verification staging: RFC 0071 Layer 4 protocol model checking and
  trace validation under `docs/formal/specs/rfc-0070-module-initialization/`
  are a mandatory P0 gate before `ACCEPTED`, split into an `ACCEPTED` design
  stage and a Milestone 3 implementation stage. On baseline
  `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), Stage A has landed:
  the checked TLA+/TLC specification under
  `docs/formal/specs/rfc-0070-module-initialization/`, the executable harness
  under `tests/formal/rfc-0070/`, the unversioned assurance manifest at
  `tests/formal/assurance-manifest.json` (recording tool identities, bounds,
  cover and mutation evidence, verdicts, `evidence_class: "golden-protocol"`,
  `live_implementation_trace: "not-emitted-before-acceptance"`, and TCB
  entries), and the Tier 0 and Tier 1 jobs in
  `.github/workflows/formal-verification.yml` are present and CI-verified
  green. Stage B live-implementation trace replay remains OPEN until
  Milestone 3 emits conformant test-only compiler/runtime traces. Layer 3a
  Alive2 translation validation under `tests/formal/alive2/` and Layer 3b MIR
  reference differential oracle under `tests/formal/differential/` are
  required for the lowering milestones and remain staged and unlanded; missing
  tools, specs, or harnesses fail closed with nonzero status and are never
  silently skipped or replaced by unit tests or log matching.
- Performance: constant evaluation is bounded per constant; modules with only
  constant-initialized data emit no runtime initialization step; the
  coordinator executes one call per module with dynamic actions and one entry
  call, bounded by the number of modules and declarations. No new service,
  daemon, worker thread, or background migration is introduced.
- Maintenance: module initialization planning is owned by `module-system`;
  constant evaluation and storage typing by `binder-checker`; global emission,
  coordinator lowering, and multi-module native path by `ir-backend`; lexer
  escape validation by `lexer-parser`; diagnostics registry by `error-system`;
  concurrency marker and capability contract by `concurrency`; runtime
  entry/process and drop boundaries by `runtime-memory`; specification and
  design alignment by `spec-audit`; tests and gate evidence by `verification`.

## Acceptance Criteria

- Pre-`ACCEPTED` P0 gate (owner-approved two-stage Layer 4 evidence gate,
  mandatory before any `REVIEW` to `ACCEPTED` transition):
  - **Stage A (`ACCEPTED` design gate):** a checked TLA+/TLC (or
    Apalache/Quint) protocol specification under
    `docs/formal/specs/rfc-0070-module-initialization/` must prove
    deterministic topological order over the cross-module dependency DAG,
    rejection of every cycle (including self-cycles), exactly-once single
    execution of every module initialization action with no duplicate or
    re-entrant execution, and exit-`101` termination on an initialization panic
    with no entry call and no later initializer, under declared bounds and
    pinned tool identities, with anti-vacuity cover/reachability checks, seeded
    protocol and trace mutation negatives, a pinned NDJSON trace schema, and
    golden-protocol trace replay (`evidence_class: "golden-protocol"`), while
    explicitly recording `live_implementation_trace: "not-emitted-before-acceptance"`
    as a deferred gap in `tests/formal/assurance-manifest.json`. This gate is
    never waived by unit, lit, native, or log-matching tests and never silently
    skipped. On baseline `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117),
    Stage A has landed on develop:
    `docs/formal/specs/rfc-0070-module-initialization/`,
    `tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, and
    `.github/workflows/formal-verification.yml` are CI-verified green (Layer 4
    Tier 0 and Tier 1 passed), satisfying the Stage A `ACCEPTED` design gate
    with ten-owner approval and RFC 0070 accepted on 2026-12-27, strengthened
    on `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`.
  - **Stage B (Milestone 3 implementation gate):** Milestone 3 must emit
    test-only compiler/runtime execution traces conforming to the pinned NDJSON
    schema and pass live trace replay (`evidence_class: "live-implementation"`)
    against `TraceReplay.tla`, retiring the
    `live_implementation_trace: "not-emitted-before-acceptance"` deferred gap
    in `tests/formal/assurance-manifest.json` before Milestone 3 can close.
    Stage B is OPEN and deferred until Milestone 3.
- Milestone 1:
  - `let values: [u8; 2] = [1, 256];` reports `ZOM4077` at the `256` element
    with zero internal incidents; existing `ZOM4050` array mismatches and
    `ZOM4077` normalized float overflow stay green; unit and pipeline tests
    updated.
  - `let s = "\xFF";`, `let s = "\x80";`, `let s = "\xC3\xA9";`,
    `let s = "\xE2\x82\xAC";`, `let s = "\u{D800}";`, and `let c = '\x80';`
    (plus template equivalents) report the confirmed lexer source diagnostics
    (proposed `ZOM2115`/`ZOM2116`, pending registry confirmation) with exact
    spans and `CHECK-NOT: internal compiler error`; all high-byte `\xNN`,
    including valid UTF-8 byte sequences, are rejected; valid `\x00`/`\x41`/
    `\x7F`, raw UTF-8, and `\u{1F600}` remain green;
    `docs/spec/chapters/02-lexical-structure.md`, chapter 17, and
    `docs/spec/ZomLexer.g4` (`HEX_ESCAPE` ASCII restriction and Unicode/template
    validation) agree with the lexer and shared corpus;
    scalar-literal-facts keeps only defense-in-depth invariant behavior.
  - `docs/design/ir/lir.md` entry priority matches
    `selectEntry`; `compiler/checker/facts/scalar-literal-facts.cc` no longer
    contains the unreachable `"-inf"` branch; unit tests and gates pass on the
    frozen milestone commit.
- Milestone 2:
  - Constant evaluator admits L0-L2 values, folds scalar operations with
    target-width two's-complement/integer rules and IEEE 754 finite floats,
    populates transitive dependency digests, and enforces deterministic step,
    depth, and size budgets with source diagnostics.
  - `const` values are substituted/non-addressable; any shared or mutable
    borrow or explicit address-of expression on a `const` binding reports
    proposed `ZOM4191` (`ConstantAddressUnavailable`), assignment to `const`
    reports existing `ZOM4024` (`CannotMutateImmutableVariable`), and neither
    emits a `zom.global.<digest>` symbol; immutable module `let` lowers to
    read-only `GlobalData` with natural layout and deterministic
    domain-separated `zom.global.<digest>` symbol names; no runtime
    initialization action is emitted for `const` or immutable `let`.
  - Overflow, non-finite float, division/remainder by zero, array length
    mismatch, and bounds failures produce the exact existing or confirmed new
    source diagnostics (`ZOM4187`, `ZOM4188`, `ZOM4189`, `ZOM4191`) with zero
    incidents; canonical codec and verifier round-trip the populated dependency
    map.
  - Empty aggregate semantics are covered by unit and pipeline tests:
    `[T; 0]` with `[]`, nested `[[u8; 0]; 0]`, zero-field struct `S {}`, and
    payload-free enum variant `E::V` succeed and lower as zero-sized values;
    unannotated `[]` stays `ZOM4104`; non-empty literals against `[T; 0]` and
    empty literals against non-zero length report `ZOM4188`; any constant
    index into `[T; 0]` reports `ZOM4189`; zero-variant enum construction is
    rejected with the existing source diagnostic and zero incidents.
- Milestone 3:
  - Within a module, multiple declarations and declarators initialize in
    strict source ordinal order; constant-eligible forward references resolve
    through the acyclic constant graph.
  - Cross-module initialization dependency graph is topologically ordered with
    canonical `ModuleKey` byte tie-break; a reachable cross-module import
    cycle (for example module `A` imports `B` and `B` imports `A`) is caught
    by the pre-SCC source cycle gate and reports `ZOM3011` at the canonically
    least witness request (or `ZOM3014` when a foreign re-export edge closes
    it) with zero internal incidents and pipeline stop before HIR/MIR/LIR;
    self/within-module initialization cycles report
    `InitializationDependencyCycle` (`ZOM4185`) before HIR/MIR/LIR; no
    platform `.init_array`, `__mod_init_func`, or `llvm.global_ctors` is
    emitted.
  - The crate coordinator `zom.module_init` runs every void
    `zom.module.init.<digest>` function in verified plan order before invoking
    a named `entry`/`main`; each `zom.module.init.<digest>` carries `external`
    linkage and `hidden` visibility, uses the domain-separated digest name,
    and has exactly one definition; invalid named entries still block fallback
    and prevent `zom.module_init` emission; fallback candidates are strictly
    named root-module binding declarations (`let`/`mut`/`const`) selected by
    source ordinal, storage-backed `let`/`mut` fallback values are loaded from
    their global slots after the initialization phase, addressless `const`
    fallback values are materialized directly with no `GlobalData` address or
    symbol, and each declaration initializes once; when dynamic initialization
    actions exist with no valid named entry, no eligible fallback, and no
    zero-argument free function or static-method candidate, an init-only
    `zom.module_init` coordinator runs the initialization phase and returns `0`
    (matching `runtime/entry.c` and `tools/zomc/zomc-native.cc`); zero-dynamic-action
    programs retain the baseline single-callable symbol shape; object-only
    modules remain valid without a coordinator. Module-scope executable
    statements and bare anonymous top-level expressions remain rejected with
    baseline `ZOM4105` in every milestone, with no anonymous initializer
    fallback branch or extra initializer symbol; existing
    `module_executable_statement_neg_27.zom` expectations remain unchanged.
    LIR verifier tests cover the required linkage/visibility/name contract and
    the init-only coordinator path.
  - Multi-module native emission and linking succeed for the admitted subset
    with deterministic global/init symbols; cross-crate dynamic initialization
    fails closed.
  - An initialization-time panic produces the landed RFC 0046 single-line
    record and process exit status `101` through `runtime/panic.c` with no
    `main` and no later initializer executed, verified by native tests.
  - Stage B Layer 4 implementation gate: Milestone 3 emits test-only
    compiler/runtime execution traces conforming to the pinned NDJSON schema
    and passes live trace replay (`evidence_class: "live-implementation"`)
    against `TraceReplay.tla`, retiring
    `live_implementation_trace: "not-emitted-before-acceptance"` in
    `tests/formal/assurance-manifest.json` before Milestone 3 can close. Stage
    B is OPEN and deferred until Milestone 3; it is never waived by unit, lit,
    native, or log-matching tests and never silently skipped.
- Milestone 4:
  - Mutable module bindings lower to writable `GlobalData` with source `DefId`
    identity provenance, static initial image or canonical zero image plus
    ordered initialization action; reads and writes work from non-task code;
    no exit drop/deinit runs; baseline source module globals stay read-only
    and existing writable per-function frame sentinels for mutable zero-sized
    receivers remain valid and are not confused with source globals.
  - Non-Copy or drop-bearing module storage reports
    `ModuleStorageTypeUnsupported`; exported mutable globals and mutable
    globals in task-capable programs/crates report `MutableGlobalAcrossTasks`;
    immutable global shared references obey the RFC 0062 `Sync` proof; `&mut`
    never crosses tasks; zero incidents for all source rejections.
  - Synchronized global wrappers remain fail-closed until RFC 0063 types and
    their `Sync` proofs land; no raw global mutation path is admitted for
    tasks.
- All milestones:
  - Lowering milestones (Milestones 2, 3, and 4) require RFC 0071 Layer 3a
    Alive2 LLVM IR translation validation with zero `undef`, `poison`, or
    undefined behavior for the admitted emitted functions and RFC 0071 Layer 3b
    operational MIR reference-semantics differential oracle for admitted
    shapes, with seeded mutation negatives and recorded tool identities and
    bounds. The RFC 0071 Layer 3a/Layer 3b paths are staged and do not exist
    yet; until they land, each lowering milestone records the requirement as
    OPEN and cannot claim lowering verification complete, and no failure may
    be silently skipped. Layer 1 CBMC is required only if a milestone changes
    `runtime/**` C units; this RFC's planned contract does not change them.
  - Targeted unit, lit, conformance, native, sanitizer, coverage, and
    repository gates pass on the frozen milestone commit; measured patch-line
    coverage of changed production files meets the RFC-local 75% target
    (reported per milestone; not enforced by current `codecov.yml` or
    `scripts/check-coverage-lcov.py`).
  - `python3 scripts/check-rfc.py`, `python3 scripts/check-format.py`,
    `python3 scripts/check-english-only.py --check`,
    `python3 scripts/check-diff-hygiene.py --check`,
    `python3 scripts/check-no-internal-versioning.py --check`, and
    `scripts/run-repo-lint.sh` pass for each landed milestone.

## Implementation Plan

1. **Milestone 1: Diagnostics and escape normalization.**
   - Fix array element error propagation in
     `compiler/checker/facts/signature-item-bindings.cc` (`:327-331`) and
     update `tests/unittests/compiler/checker/facts/signature-facts-source-test.cc:907-943`
     plus `tests/unittests/compiler/mir/built-mir-test.cc:1756-1781`.
   - Reject high-byte `\x` (all `0x80`-`0xFF`, including valid UTF-8 byte
     sequences) and surrogate Unicode escapes in
     `compiler/lexer/lexer.cc` (`:1395-1423,1443-1487`), register the confirmed
     diagnostics in `compiler/diagnostics/defs/diagnostics-parse.def`
     (proposed `ZOM2115`/`ZOM2116`) using the shared lexer
     `SourceDiagnosticSink` mapping above, and add lexer and conformance
     fixtures under `tests/conformance/` for `"\xFF"`, `"\xC3\xA9"`,
     `"\u{D800}"`, `'\x80'`, and template equivalents.
   - Delete the unreachable `"-inf"` clause in
     `compiler/checker/facts/scalar-literal-facts.cc:592`.
   - Align `docs/design/ir/lir.md:289-304` entry priority and baseline
     first-eligible ordering; update `docs/spec/chapters/02-lexical-structure.md`,
     `docs/spec/chapters/17-grammar-reference.md`, and `docs/spec/ZomLexer.g4`
     (ASCII-only `HEX_ESCAPE`, surrogate validation in fixed/braced escapes,
     template escape validation) together with the shared grammar-oracle
     corpus as accepted.
   - Required verification: `facts-signature-facts-source-test`,
     `hir-module-test`, `built-mir-test`, lexer unit tests, conformance
     lexical/diagnostic lit suites, grammar oracle validation tests, and
     repository gates.
2. **Milestone 2: Constant evaluation and read-only aggregate static data.**
   - Extend `compiler/checker/facts/constant-evaluation.{h,cc}` into the
     layered evaluator with canonical values, dependency digests, deterministic
     budgets, and source diagnostics; adapt
     `compiler/checker/body/body-checker.cc:374-381` and checked-facts
     validation/codec (`compiler/checker/inference/checked-facts*.{h,cc}`).
   - Extend `compiler/checker/facts/signature-item-bindings.cc` and
     `scalar-literal-facts.cc` for fixed-array, struct, and enum constant
     initializers, including `[T; 0]`/empty literal, zero-field struct, and
     payload-free enum variant cases plus zero-variant rejection, and exact
     error propagation; keep `ZOM4104` for deferred forms and unannotated
     empty arrays. Register and emit `ZOM4187`, `ZOM4188`, `ZOM4189`, and
     `ZOM4191` per the diagnostic mapping table above; reject any borrow or
     address-of operand on `const` with `ZOM4191` in
     `compiler/checker/body/body-borrows.cc`, and keep assignment to `const`
     on existing `ZOM4024`.
   - Update `compiler/hir/hir-module.h`, `compiler/hir/build/hir-builder.cc`
     (`:947-1093`), and HIR verification to retain constant values, source
     ordinals, and dependency closures for `const` and immutable `let`, and to
     accept aggregate constants without re-evaluation.
   - Lower immutable module `let` constants and aggregate constants to
     read-only `GlobalData` with natural layout and deterministic
     domain-separated `zom.global.<digest>` symbols through
     `compiler/lir/lir-module-lowerer.cc`, `lir-module.h`, and
     `compiler/backend/llvm/llvm-translator.cc`; extend
     `LirStructuralVerifier` for global identity, alignment, and storage
     class.
   - Required verification: new `constant-evaluation-test` (or the existing
     checker facts target expanded), signature/HIR/MIR/LIR/LLVM unit tests,
     lit constants suite, native object emission checks, coverage of changed
     files cover 75% per RFC-local target, repository gates, and the RFC 0071
     Layer 3a Alive2 translation validation plus Layer 3b MIR reference
     differential oracle for the admitted lowering (staged and fail-closed; if
     the RFC 0071 harnesses have not landed, record the Layer 3 item as OPEN
     and do not claim lowering verification complete).
3. **Milestone 3: Multi-initializer DAG scheduling and pre-`main` execution.**
   - Add the deterministic initialization plan (module nodes, dependency
     edges, canonical `ModuleKey` topological order, source action ordinals,
     cycle diagnostic) in the module/driver layer
     (`compiler/workspace/**`, `compiler/driver/**`,
     `compiler/package/**`) and carry it through HIR/MIR as an explicit
     manifest rather than deriving order from function vectors.
   - Register `ZOM3011` in `compiler/diagnostics/defs/diagnostics-module.def`
     and add the pre-SCC module source cycle gate ahead of module-graph SCC
     publication (`compiler/driver/session/package-workspace.cc:1171`,
     `compiler/workspace/query/module-graph/materialized-module-graph-query.cc:530`),
     extending `compiler/binder/diagnostics/module-graph-source-diagnostic-projector.{h,cc}`
     to project reachable import/re-export cycles to `ZOM3011`/`ZOM3014` with
     canonical witness selection and zero internal incidents; register
     `ZOM3014`, `ZOM4185`, and `ZOM4190` with their checker/module projector
     entries and keep checker `ZOM4185` for non-import initialization cycles
     and checker `ZOM4190` for cross-crate dynamic initialization from the
     verified capability summary.
   - Extend `compiler/mir/build/recursive-mir-builder.cc` and
     `compiler/mir/built-mir.h` for restricted runtime initializer actions
     and void module initialization functions; extend
     `compiler/lir/lir-module-lowerer.cc` to emit `zom.module.init.<digest>`
     effect functions with `external` linkage, `hidden` visibility, and the
     domain-separated digest name, and the `zom.module_init` coordinator
     implementing the single fallback value-production contract (global-slot
     load for `let`/`mut`, direct constant materialization for `const` with no
     storage, source-ordinal root-module fallback selection restricted to
     named `let`/`mut`/`const` declarations, named-entry priority, invalid
     named-entry blocking, the init-only coordinator returning `0` when dynamic
     actions exist with no valid named entry, fallback, or zero-argument
     free/static candidate, and the zero-dynamic-action compatibility
     specialization); extend the LLVM translator to emit the required linkage
     and hidden visibility. Keep module-scope executable statement rejection at
     `compiler/checker/facts/signature-facts-builder.cc:539-579` emitting
     baseline `ZOM4105`; add no anonymous initializer fallback or extra
     initializer symbol.
   - Lift the single-module gate in `tools/zomc/zomc-native.cc:193-198` for
     admitted modules; wire per-module objects, deterministic global/init
     symbols, link plan, and executable inspection; add object symbol checks
     and multi-module native fixtures.
   - Add initialization-panic ordering tests asserting the landed RFC 0046
     renderer record and process exit status `101` through `runtime/panic.c`
     (PR #112, commit `8488200d`); no RFC 0046 implementation gate is
     open.
   - Update `docs/design/ir/lir.md`, `docs/design/ir/built-mir.md`,
     `docs/design/language/values-places-and-evaluation.md`, and
     `docs/spec/chapters/13-modules-and-imports.md`.
   - Required verification: initialization plan ztests,
     `mir-to-lir-hosted-entry-test` including init-only coordinator and no
     fallback cases, `lir-verifier-test` linkage/visibility/unique-definition
     tests, `hir-module-test`, `built-mir-test`, LLVM translation tests,
     multi-module native run fixture, panic-ordering fixture with exit `101`,
     lit diagnostics for cycles, registry diagnostics for `ZOM3011` and
     `ZOM3014`, repository gates, and the RFC 0071 Layer 3a Alive2 translation
     validation plus Layer 3b MIR reference differential oracle for the
     admitted lowering (staged and fail-closed; record OPEN if harnesses have
     not landed rather than claiming completion), plus the Stage B RFC 0071
     Layer 4 live-implementation trace replay (`evidence_class: "live-implementation"`)
     against `TraceReplay.tla` over NDJSON-conformant test-only compiler/runtime
     traces, retiring `live_implementation_trace: "not-emitted-before-acceptance"`
     before Milestone 3 can close.
4. **Milestone 4: Mutable global storage and concurrency safety gate.**
   - Admit writable `GlobalData` lowering for `mut` bindings in
     `compiler/checker/**`, `compiler/hir/**`, `compiler/mir/**`,
     `compiler/lir/**`, and `compiler/backend/llvm/**`, with static image or
     zero-plus-action initialization in the Milestone 3 plan; keep source globals
     distinguishable from compiler-generated writable zero-sized frame
     sentinels by `DefId` identity provenance in the verifier.
   - Enforce `Copy`/no-drop storage types and the task-capability/export gate in
     the checker and capability facts; register and emit `ZOM4184` and
     `ZOM4186` per the diagnostic mapping table above.
   - Update design/spec semantics (`14-memory-management.md`,
     `15-concurrency.md`), add native read/write and compile-fail fixtures,
     and leave synchronized globals gated on RFC 0063.
   - Required verification: mutable global native fixtures, marker/Sync
     sharing tests, compile-fail diagnostics with `CHECK-NOT: internal compiler
     error`, sanitizer/LLVM/coverage lanes, repository gates, and the RFC 0071
     Layer 3a Alive2 translation validation plus Layer 3b MIR reference
     differential oracle for the admitted lowering (staged and fail-closed;
     record OPEN if harnesses have not landed rather than claiming completion).
5. **Pre-`ACCEPTED` P0 gate: RFC 0071 Layer 4 protocol model checking and
   trace validation (owner-approved two-stage evidence gate).**
   - **Stage A (`ACCEPTED` design gate).** Before any transition from `REVIEW`
     to `ACCEPTED`, land and pass the RFC 0071 Layer 4 TLA+/TLC (or
     Apalache/Quint) specification under
     `docs/formal/specs/rfc-0070-module-initialization/` for this RFC's
     cross-module initialization DAG and panic-`101` termination, proving
     deterministic topological order, cycle rejection (including self-cycles),
     exactly-once single execution with no duplicate or re-entrant execution,
     and exit-`101` panic termination with no entry call and no later
     initializer under declared bounds and pinned tool identities, with
     anti-vacuity cover/reachability checks, seeded protocol and trace mutation
     negatives, a pinned NDJSON trace schema, and golden-protocol trace replay
     (`evidence_class: "golden-protocol"`), while explicitly recording
     `live_implementation_trace: "not-emitted-before-acceptance"` as a deferred
     gap in `tests/formal/assurance-manifest.json`. On baseline
     `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), Stage A has landed
     on develop: `docs/formal/specs/rfc-0070-module-initialization/`,
     `tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, and
     `.github/workflows/formal-verification.yml` are CI-verified green (Layer 4
     Tier 0 and Tier 1 passed), satisfying the Stage A `ACCEPTED` design gate
     with ten-owner approval and RFC 0070 accepted on 2026-12-27, strengthened
     on `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`.
   - **Stage B (Milestone 3 implementation gate).** Milestone 3 must emit
     test-only compiler/runtime execution traces conforming to the pinned
     NDJSON schema and pass live trace replay
     (`evidence_class: "live-implementation"`) against `TraceReplay.tla`,
     retiring the `live_implementation_trace: "not-emitted-before-acceptance"`
     deferred gap before Milestone 3 can close. Stage B is OPEN and deferred
     until Milestone 3.
   - The gate is never waived by unit, lit, native, or log-matching tests and
     never silently skipped.

## Test Plan

- Build:
  - `cmake --preset sanitizer && cmake --build --preset sanitizer` for the
    default Linux development build.
  - `cmake --preset debug` / `cmake --build --preset debug` for the macOS and
    Linux Debug lanes.
  - `LLVM_DIR=<pinned LLVM 22.1.8 CMake package> cmake --preset llvm` and
    `cmake --build --preset llvm` for native object/link/run verification.
  - `cmake --preset coverage && cmake --build --preset coverage` for coverage
    collection.
- Unit tests (ztest, native C++):
  - Checker/facts: `facts-signature-facts-source-test` (existing target,
    updated for `ZOM4077` propagation and invalid escapes), the existing
    `facts-signature-facts-test`, and new constant-evaluation ztests covering
    L0-L2 values including `[T; 0]`/empty literal, nested empty arrays,
    zero-field struct `S {}`, payload-free enum variant `E::V`, zero-variant
    enum rejection, unannotated `[]`, length/index bounds, dependency digests,
    canonical codec round-trips, overflow, division by zero, non-finite floats,
    budgets, `ZOM4187`/`ZOM4188`/`ZOM4189`, zero incidents, and `const`
    addressability tests where `&CONST`, `&mut CONST`, and explicit address-of
    report `ZOM4191 ConstantAddressUnavailable` while assignment reports
    `ZOM4024 CannotMutateImmutableVariable`.
  - Lexer: lexer token/UTF-8 unit tests for every high-byte `\xNN`
    representative values `\x80`, `\xFF`, and multi-escape valid UTF-8 byte
    sequences `"\xC3\xA9"`/`"\xE2\x82\xAC"`; surrogate `\uD800`/`\uDFFF` and
    `\u{D800}`/`\u{DFFF}`; character and template equivalents; valid `\x00`,
    `\x41`, `\x7F`, raw UTF-8 U+00E9 spelling (written directly as a UTF-8
    scalar in source fixtures), `\u{1F600}`, and exact escape spans.
  - HIR/MIR: `hir-module-test`, `built-mir-test`, and new initialization-plan
    tests for source ordinals, dependency edges, self/initialization cycle
    detection, reachable cross-module import-cycle source projection before
    SCC publication, aggregate constants, and compile-fail no-incident checks.
  - LIR/LLVM: `lir-module-test`, `lir-verifier-test` (source-global
    `ReadOnly` vs Milestone 4 `Writable` provenance, writable frame-sentinel
    distinction for mutable zero-sized receivers, symbols, alignment,
    writable initializers, coordinator calls, and every
    `zom.module.init.<digest>` carrying `external` linkage, `hidden`
    visibility, a unique definition, and the domain-separated digest name),
    `mir-to-lir-hosted-entry-test`
    (named entry precedence, invalid named blocking, source-order root-module
    fallback restricted to named `let`/`mut`/`const` declarations, no anonymous
    fallback or extra initializer symbol, storage-backed `let`/`mut` slot load,
    addressless `const` materialization with no global symbol, zero-dynamic-action
    compatibility symbols, single execution, and the init-only coordinator
    returning `0` when dynamic actions exist with no named entry, fallback, or
    zero-argument free/static candidate), and
    `llvm-translation-test` (global symbol/linkage, external-plus-hidden
    `zom.module.init.<digest>` emission, constant vs writable
    emission, `zom.module_init` wrapper/coordinator compatibility).
  - Run targeted unit suites with
    `ctest --preset default -L unittest -R '^(facts-signature-facts-source-test|facts-signature-facts-test|hir-module-test(-shard[0-9]+)?|built-mir-test|mir-to-lir-hosted-entry-test|lir-module-test|lir-verifier-test|llvm-translation-test)$' --output-on-failure`
    and the full sanitizer unit suite
    `ctest --preset default -L unittest --parallel 4 --output-on-failure`.
- Lit and conformance:
  - `ctest --preset default -L lit --output-on-failure` and the sanitizer
    conformance job `ctest --preset default -LE unittest --parallel 4 --output-on-failure`.
  - New conformance corpus/expectation pairs for lexical invalid escapes
    (high-byte `\xNN` including valid UTF-8-looking sequences, surrogate
    fixed/braced escapes, character and template forms), grammar oracle
    acceptance/rejection agreement, module-scope scalar/aggregate constants
    including empty arrays/structs/payload-free variants, element range
    errors, const addressability (`ZOM4191` for borrow/address-of and `ZOM4024`
    for assignment), module initialization order, reachable cross-module
    import-cycle `ZOM3011`/`ZOM3014` before HIR/MIR/LIR after registry
    registration and module-graph projector coverage, self-cycle `ZOM4185`,
    entry fallback value production, init-only coordinator behavior, and
    mutable global gates. Keep existing
    `13-modules/module_executable_statement_neg_27.zom` and its expectations
    unchanged for baseline `ZOM4105`, and add a bare anonymous top-level
    expression negative fixture asserting the same `ZOM4105` rejection.
  - Diagnostic registry coverage tests assert that `ZOM2038`, `ZOM2115`,
    `ZOM2116`, `ZOM3011`, `ZOM3014`, the reused `ZOM4009`, `ZOM4024`,
    `ZOM4028`, `ZOM4029`, `ZOM4050`, `ZOM4077`, `ZOM4081`, `ZOM4087`,
    `ZOM4103`, `ZOM4104`, `ZOM4105`, `ZOM4127`, `ZOM4134`, `ZOM4135`, and
    proposed `ZOM4184`-`ZOM4191` map to the exact `.def` catalog, projector
    rail, argument-schema and production validation, and producer listed in
    the diagnostic mapping table; signature-only codes have no `CHECKER_ERROR`
    entry and checked-facts-only codes have no `SignatureSourceDiagnostic`
    enumerator; `ZOM3011`/`ZOM3014` are not emitted until registered in
    `diagnostics-module.def` and projected by the module-graph source
    projector.
  - Add a combined diagnostic-boundary regression test in the real frontend
    pipeline that exercises the full signature-to-checked-facts failure
    sequence in one multi-diagnostic module and asserts each exact code,
    primary span, expected projection rail, and
    `CHECK-NOT: internal compiler error`: member `const` `ZOM4134`,
    module-scope destructuring `ZOM4135`, missing module initializer
    `ZOM4087`, module-scope executable statement and bare anonymous
    top-level expression `ZOM4105`, unsupported module initializer `ZOM4104`,
    unsupported binary operator `ZOM4103`, ill-typed scalar
    binary/comparison `ZOM4028`/`ZOM4029`, array element type mismatch
    `ZOM4050`, element literal out of range propagated from
    `scalar-literal-facts.cc:40-62` into
    `SignatureSourceDiagnostic::BodyLiteralOutOfRange` `ZOM4077`, body
    assignment to immutable `ZOM4024`, constant arithmetic failure `ZOM4081`,
    and general type mismatch `ZOM4009`. The test also exercises the
    `projectSignatureSourceDiagnostics` `bodyProjection` branch
    (`:788-800`) and asserts fail-closed rejection when the wrapped
    diagnostic id, primary node, or primary span disagrees, and it pins
    `OperatorDiagnostic` (`operator-kind.h:154-159`) validation for
    `ZOM4028`/`ZOM4029`/`ZOM4081`.
  - Every diagnostic lit check asserts the exact concrete `ZOMxxxx` code (no
    `ZOM41xx` wildcard), the primary span, and
    `CHECK-NOT: internal compiler error`.
- Native and LLVM:
  - `ctest --test-dir build-llvm -L llvm --output-on-failure`; targeted
    `(error-panic|native-run-cli|native-backend-cli)` plus new native fixtures
    under `tests/integration/` that execute initialization order, read
    globals, exercise fallback status from storage-backed `let`/`mut` and
    addressless `const` without a const global symbol, exercise the init-only
    coordinator with no fallback candidate, observe panic-before-main through
    the landed RFC 0046 renderer (`runtime/panic.c`, PR #112) with exit code
    `101`, and verify process exit statuses.
  - Object-inspection tests verify deterministic `zom.global.*` and
    `zom.module.init.*` symbols, external linkage plus hidden visibility for
    `zom.module.init.*`, readonly vs writable sections, no
    `.init_array`/`__mod_init_func`/`llvm.global_ctors` producer, and no
    `.rodata` alias for mutated globals.
- Generated files:
  - Checked-fact codec or schema changes are covered by canonical codec
    round-trip ztests and verifier tests; generated AST schema is unchanged
    unless a milestone adds a new AST node (none is planned), and
    `python3 scripts/codegen/gen-ast.py --check` plus the repository lint
    suite verify freshness.
- Coverage:
  - Run `ctest --preset coverageTests` or
    `ctest --preset coverageCollectionTests`, generate LCOV, validate with
    `python3 scripts/check-coverage-lcov.py unittests <source> <output>`, and
    report patch-line coverage of changed production files against the
    RFC-local 75% target per milestone. This 75% target is not enforced by
    current `codecov.yml` or `scripts/check-coverage-lcov.py`; the milestone
    records the measured number and any shortfall in its evidence.
- Format and repository gates (final frozen commit per milestone):
  - `python3 scripts/check-rfc.py`
  - `python3 scripts/check-format.py`
  - `python3 scripts/check-english-only.py --check`
  - `python3 scripts/check-diff-hygiene.py --check`
  - `python3 scripts/check-no-internal-versioning.py --check`
  - `bash scripts/run-repo-lint.sh`
- Platform coverage:
  - Linux x86-64 Debug and sanitizer lanes; macOS Debug unit lane from the
    existing CI matrix; LLVM x86-64/AArch64 object translation tests for
    deterministic symbol spelling and global emission; host native execution
    only on a matching host per RFC 0043.

### Formal Verification Gates (RFC 0071)

- **Mandatory P0 `ACCEPTED` gate (RFC 0071 Layer 4).** This gate is an
  owner-approved two-stage evidence gate. Stage A (`ACCEPTED` design gate)
  requires, before this RFC moves from `REVIEW` to `ACCEPTED`, a checked
  TLA+/TLC (or Apalache/Quint) protocol specification under
  `docs/formal/specs/rfc-0070-module-initialization/` proving deterministic
  topological order; rejection of every cycle, including self-cycles;
  exactly-once single execution of every initialization action with no
  duplicate or re-entrant execution; and exit-`101` panic termination with no
  entry call and no later initializer under declared bounds and pinned tool
  identities, with anti-vacuity cover/reachability checks, seeded protocol and
  trace mutation negatives, a pinned NDJSON trace schema, and golden-protocol
  trace replay (`evidence_class: "golden-protocol"`), while explicitly
  recording `live_implementation_trace: "not-emitted-before-acceptance"` as a
  deferred gap in `tests/formal/assurance-manifest.json`. The proof must fail
  closed on missing tools, unsupported shapes, timeouts, or bound exhaustion.
  Unit, lit, native, or log-matching tests are not substitutes and the gate is
  never silently skipped. On baseline
  `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), Stage A has landed on
  develop: `docs/formal/specs/rfc-0070-module-initialization/`,
  `tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, and
  `.github/workflows/formal-verification.yml` are CI-verified green (Layer 4
  Tier 0 and Tier 1 passed), satisfying the Stage A `ACCEPTED` design gate
  with ten-owner approval and RFC 0070 accepted on 2026-12-27, strengthened on
  `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`. Stage B (Milestone 3
  implementation gate) requires Milestone 3 to emit test-only compiler/runtime
  execution traces conforming to the pinned NDJSON schema and pass live trace
  replay (`evidence_class: "live-implementation"`) against `TraceReplay.tla`,
  retiring the deferred gap before Milestone 3 can close; Stage B is OPEN and
  deferred until Milestone 3.
- **Lowering milestones (RFC 0071 Layer 3a and Layer 3b).** Milestones 2, 3,
  and 4 change MIR/LIR/LLVM lowering or global/entry emission. Each lowering
  milestone requires:
  - Layer 3a Alive2 `-O0`/`-O2` translation validation for every admitted
    emitted function on x86-64 and AArch64 with zero `undef`, `poison`, or
    undefined behavior, plus the fail-closed MIR-to-LIR-to-LLVM admitted
    relation and independent mismatch checker with seeded rejection.
  - Layer 3b operational MIR reference-semantics differential oracle comparing
    the MIR reference interpreter against native execution at `-O0` and `-O0`
    against `-O2` for admitted shapes, with type/ownership-directed differential
    fuzzing.
  - Staged honesty: `tests/formal/alive2/` and `tests/formal/differential/`
    are defined by RFC 0071 and do not exist yet. If a milestone lands before
    those harnesses exist, it must record the Layer 3a and Layer 3b items as
    OPEN in its evidence and cannot claim lowering verification complete;
    unadmitted or unsupported shapes and missing tools fail closed with
    nonzero status and are never silently skipped.
- **Layer 1 CBMC scope.** RFC 0070's planned contract does not change
  `runtime/**` C units; `runtime/panic.c` already contains the landed RFC 0046
  renderer. Layer 1 CBMC therefore applies only if a milestone changes a
  `runtime/**` C file, in which case the RFC 0071 Layer 1 CBMC bundle for every
  changed runtime C unit is required before landing.

## Open Questions

- Non-blocking follow-up for `ACCEPTED` design promotion: owner `verification`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Stage A (`ACCEPTED` design gate, RFC 0071 Layer 4) is satisfied on `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117) and strengthened on `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`; Stage B (Milestone 3 implementation gate) live implementation trace replay is non-blocking for `ACCEPTED` design promotion and remains a mandatory Milestone 3 follow-up blocker before Milestone 3 landing and RFC `LANDED`. Milestone 3 must emit test-only compiler/runtime execution traces conforming to the pinned NDJSON schema and pass live trace replay (`evidence_class: "live-implementation"`) against `TraceReplay.tla`, retiring `live_implementation_trace: "not-emitted-before-acceptance"` in `tests/formal/assurance-manifest.json` before Milestone 3 can close; unit, lit, native, or log-matching tests never waive the gate and it is never silently skipped.
- Non-blocking follow-up: owner `binder-checker`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Exact constant evaluation budgets (steps, depth, value bytes) and the L2 aggregate definition: assigned to a Milestone 2 follow-up; the proposed initial values are 1,048,576 steps, depth 64, and 1 MiB value bytes, pinned by tests when Milestone 2 lands.
- Non-blocking follow-up: owner `module-system`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Cross-crate dynamic initialization coordinator and crate initialization symbols over the package graph: assigned to a follow-up milestone after Milestone 3; Milestone 3 rejects cross-crate dynamic initialization fail-closed.
- Non-blocking follow-up: owner `binder-checker`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Whether immutable module `let` should ever admit a runtime initializer or remain compile-time evaluable only: assigned to follow-up; this RFC keeps immutable `let` constant-evaluable and writable `mut` dynamic-capable.
- Non-blocking follow-up: owner `runtime-memory`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Exit-time global cleanup for owning types: assigned to a separate future RFC follow-up; this RFC admits `Copy` storage only and explicitly runs no drop or `deinit` at exit.
- Non-blocking follow-up: owner `concurrency`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Synchronized mutable globals (`Mutex<T>`, `RwLock<T>`, `Atomic*`) once RFC 0063 lands those types: assigned to a Milestone 4 follow-up extension; raw `mut` globals stay unavailable to task-capable programs.
- Non-blocking follow-up: owner `error-system`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Diagnostic number confirmation for proposed `ZOM2115`/`ZOM2116` and `ZOM4184`-`ZOM4191`: assigned to the diagnostics registry owner in the owning milestone follow-up; no emission lands before confirmation. The block is chosen above all existing and RFC-claimed numbers (`ZOM2114` through `ZOM4183`); registry confirmation must reject any conflicting claim rather than partially reusing the block.
- Non-blocking follow-up: owner `module-system` and `spec-audit`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Chapter 13.9 circular-import diagnostic registry/witness completeness (`ZOM3011`, `ZOM3014` listed in the spec table and claimed by RFC 0004/0008 but currently spec-only and absent from `diagnostics-module.def` and all `.def` catalogs): Milestone 3 registers both in `diagnostics-module.def` and adds module-graph source projector coverage and tests before emission; broader witness and registry completeness remains assigned to the module-system/spec-audit follow-up.
- Non-blocking follow-up: owner `rfc` and `error-system`; tracking destination `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md#implementation-tracker`. Admitting module-scope executable statements or bare anonymous top-level expressions as module initializers or fallback candidates: out of scope for this RFC follow-up; baseline `ZOM4105 ModuleStatementSemanticsUnavailable` rejection in `compiler/checker/facts/signature-facts-builder.cc:539-579` and existing conformance expectations remain in force. Any future admission requires a separate RFC with its own effect, ABI, and value-production contract; assigned to a separate language/RFC follow-up.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-12-25 | DRAFT | Initial draft on earlier baseline `79c41de14a8255ff1bc7d77a7ade0d48ff19c641`: module storage classes, deterministic module initialization DAG and pre-`main` coordinator, RFC 0046 exit-`101` initialization panic boundary, layered bounded constant evaluation, baseline residual closure, milestones Milestone 1 through Milestone 4, and test/acceptance plans. |
| 2026-12-26 | REVIEW | Revised on baseline `5a557de21b813a1a6e0035c4553da6f0d90bd66b`: closed all seven non-Layer-4 Round 1 review findings (review tracker and README synchronization, landed RFC 0046 panic-101 alignment, RFC 0071 Layer 3 lowering gates, init symbol linkage and init-only coordinator contract, complete diagnostic mapping, `requires` additions, and source ordinal comparator alignment), added RFC 0071 Layer 4 protocol model checking as a mandatory P0 gate before `ACCEPTED`, and advanced from DRAFT to REVIEW with all ten owners PENDING and `approvers: []`. |
| 2026-12-26 | REVIEW | Gate-status revision on baseline `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117): codified the owner-approved two-stage Layer 4 evidence gate (Stage A `ACCEPTED` design gate satisfied by the landed RFC 0070 Layer 4 TLA+/TLC specification, harness, assurance manifest, and CI Tier 0/Tier 1 evidence pending formal ten-owner review and decision; Stage B live-implementation trace replay OPEN until Milestone 3), folded in the three PR #115 docs-anchor fixes (`ZOM2114` cross-RFC live lines, `checked-facts-validation.cc:877-1198`, and the `ZOM4105` summary-table row), and kept `status: REVIEW`, `approvers: []`, and `decision: TBD`. |
| 2026-12-27 | ACCEPTED | Round 2 ten-owner read-only review of frozen `04cc52ca50ebe6455af9becae0ba630b935502ee` returned 8/10 `APPROVE` (`lexer-parser`, `binder-checker`, `module-system`, `error-system`, `concurrency`, `ir-backend`, `runtime-memory`, and `spec-audit` with non-blocking P2 `F70-R2-03`) and 2/10 `REQUEST_CHANGES` (`rfc` and `verification` on `F70-R2-01`/`F70-R2-02`, plus non-blocking P2 `F70-R2-04`). `F70-R2-01` was directly refuted (`diamond-success.ndjson` has 20 lines vs `mutation/dropped-event.ndjson` 19 lines dropping line 17 `module:call:4`, killed by TLC in CI), and frozen remediation commit `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` (Proposal SHA-256 `67f0b1a35e98a003a177237e730a2ad7f3b1121d388ce700c22757d1df31ec41`) closed `F70-R2-02` (normative `InitEdges`/`NormativeModuleReady` invariants independent of `Fault` plus Safety-member-checked targeted mutation assertions in `run-layer4.sh`), `F70-R2-03` (local-value reference escape clarification), and `F70-R2-04` (`trace-to-tla.py` label-payload cross-validation and `--self-test`). The independent executable adversarial audit of `f9d72a52` returned GO (0 P0 / 0 P1 / 0 P2; 2 non-blocking P3 notes on optional non-identity fields and leading-zero integer suffix regex recorded in the tracker), and independent re-review of `verification`, `rfc`, and `spec-audit` returned `APPROVE` (remaining 7 seats unaffected), completing 10/10 `APPROVE`. Owner decision on 2026-12-27 approved advancing RFC 0070 from `REVIEW` to `ACCEPTED`; `approvers` lists all 10 required owners, `decision` points to `#decision-record`, `implementation` remains `TBD`, non-normative status wording and single-line `Open Questions` acceptance format are aligned with zero normative design changes, and Stage B live implementation trace replay remains a mandatory Milestone 3 blocker. |
