---
rfc: 70
title: Module Initialization Mutable Globals And Const Evaluation
type: language
status: DRAFT
author: ZOM Compiler Team
review-manager: rfc
required-owners: [rfc, lexer-parser, binder-checker, module-system, error-system, concurrency, ir-backend, runtime-memory, spec-audit, verification]
approvers: []
created: 2026-12-25
updated: 2026-12-25
area: language
requires: [6, 7, 21, 43, 46, 56, 62, 63, 68, 69]
supersedes: []
superseded-by: []
discussion: TBD
decision: TBD
implementation: TBD
tracking-issue: TBD
---

# RFC 0070: Module Initialization Mutable Globals And Const Evaluation

## Summary

This RFC defines the module-scope value contract for ZOM: storage-backed
immutable and mutable module bindings, compile-time `const` evaluation, the
deterministic initialization plan that runs all module initializers before
`main` or `entry`, and the ownership, concurrency, and process-exit boundaries
that make those globals sound in safe code.

It is written on the real baseline
`79c41de14a8255ff1bc7d77a7ade0d48ff19c641` (the develop head that includes the
G5.1 module-initializer alignment change). On that baseline ZOM accepts
module-scope `let`, `mut`, and `const` declarations, classifies scalar literal
initializers, lowers each declaration to a standalone
`MirFunctionKind::ModuleInitializer` function that returns a constant value,
and selects at most one module initializer as the process-entry fallback. It
does not allocate global storage, does not execute initialization actions
before a named `main` or `entry`, does not fold constant expressions, and
cannot schedule multiple initializers or order them across modules.

The decision this RFC asks reviewers to accept is a phased contract
(G5.2a through G5.2d):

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
4. The three residual G5.1 gaps are closed in G5.2a: array element range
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
G5.1 module-initializer priority or fallback rules.

Three G5.1 review residuals remain in the baseline and block a clean module
initialization contract:

1. The module-scope array element classifier discards a non-`EmittedFacts`
   element result with `break`
   (`compiler/checker/facts/signature-item-bindings.cc:327-331`). When an
   element literal is out of range for the element hint, the emitter returns
   `CheckedFactsSourceRejected` with `BodyLiteralOutOfRange`
   (`compiler/checker/facts/scalar-literal-facts.cc:522-558`), but the loop
   drops it and the initializer falls through to `ZOM4104`
   (`compiler/checker/facts/signature-item-bindings.cc:347-350`). The G5.1 test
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
   fallback order that G5.1 implemented, and
   `compiler/checker/facts/scalar-literal-facts.cc:592` tests
   `value == "-inf"_zc`. The lexer parses only unsigned numeric token text and
   normalizes it with `parseAs<double>` (`compiler/lexer/lexer.cc:1046-1064`);
   the sign is a separate unary operator, so a float token never starts with
   `-` and the `"-inf"` clause is unreachable.

These questions are observable and hard to reverse: globals become part of the
native object layout and symbol contract, initialization order becomes a
program-visible guarantee, and `const` evaluation becomes a canonical fact
family consumed by HIR and MIR. They must be designed before implementation
rather than discovered slice by slice.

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
- Fix the three residual G5.1 items: array element error propagation on the
  signature rail, invalid UTF-8 escape payload normalization at the lexer
  boundary, and the entry-priority documentation plus unreachable `"-inf"`
  branch cleanup.
- Split the implementation into independently reviewable slices (G5.2a through
  G5.2d) with concrete repository paths, test lanes, and acceptance evidence.

## Non-Goals

- No garbage collection, weak references, finalizers, or runtime object
  headers for globals.
- No source-level `new`/`delete`, heap allocation, dynamic arrays, slices, or
  escaped references into module storage.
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
  module initializer expressions in G5.2c; those need a separate purity and
  call-graph contract.
- No cross-crate dynamic initialization coordinator in G5.2c; dynamic module
  initializers in non-root crates fail closed until a package-DAG coordinator
  lands.
- No synchronized mutable globals (`Mutex<T>`, `Atomic*`) before RFC 0063
  lands those types; G5.2d defines the fail-closed gate and the future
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
G5.2d admits mutable globals only for non-task-capable programs and leaves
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
contain mutable module bindings in G5.2d; mutable state shared with tasks must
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
G5.1 wrapper shape.

If an initializer panics, execution stops immediately: the process writes the
RFC 0046 panic record, exits with status `101`, and never calls `main` or any
later module initializer.

## Reference-Level Design

### Baseline Status At 79c41de1

The baseline commit `79c41de14a8255ff1bc7d77a7ade0d48ff19c641` includes the
G5.1 module-initializer alignment change. The following table pins what exists
today and what this RFC changes.

| Concern | Baseline evidence at `79c41de1` | Contract in this RFC |
|---|---|---|
| Module value syntax and categories | `mut`/`let`/`const` at module scope, Chapter 6 (`docs/spec/chapters/06-declarations.md:86-110`); missing initializer `ZOM4087` (`compiler/checker/facts/signature-item-bindings.cc:198-220`); member `const` `ZOM4134` (`:109-131`); destructuring `ZOM4135` (`:139-166`) | Same syntax and existing rejections; `const`, immutable `let`, and mutable `mut` gain distinct storage and evaluation contracts |
| Module-scope executable statements | Every module-scope executable statement or bare anonymous top-level expression reports `ZOM4105 ModuleStatementSemanticsUnavailable` (`compiler/checker/facts/signature-facts-builder.cc:539-579`, `compiler/diagnostics/defs/diagnostics-checker.def:137-138`); conformance fixture `tests/conformance/corpus/13-modules/module_executable_statement_neg_27.zom` asserts `ZOM4105` | Unchanged in every slice: remains rejected with `ZOM4105`, never a module initializer or fallback candidate; fallback candidates are only named module-scope `let`/`mut`/`const` binding declarations |
| Signature initializer admission | Scalar literals, scalar binary type rules, array element type classification only (`compiler/checker/facts/signature-item-bindings.cc:221-411`); everything else `ZOM4104` (`:347-350`) | Layered const evaluation for `const` and immutable `let`; restricted runtime initializers for `mut`; array element errors propagate exactly |
| Constant facts | `evaluateScalar` copies one literal with an empty dependency map (`compiler/checker/facts/constant-evaluation.cc:10-22`); HIR requires empty dependencies (`compiler/hir/build/hir-builder.cc:1053-1056`) | Evaluator folds scalar operations and aggregates into canonical values with transitive `DefId` dependency digests; HIR verifies the exact closure |
| HIR value declaration | `HirValueDeclaration` (`compiler/hir/hir-module.h:862-877`); requires scalar literal initializer (`compiler/hir/build/hir-builder.cc:969-976`); materializes `HirScalarLiteralExpression` (`compiler/hir/build/hir-builder-materialize.cc:42-56`) | Retains declaration kind, storage class, initializer expression/value, source ordinal, and dependency closure; aggregate constants and runtime initializer expression nodes are admitted by slice |
| Built MIR module initializers | One `MirFunctionKind::ModuleInitializer` per HIR value declaration (`compiler/mir/built-mir.cc:1004-1008`); single-block constant return (`compiler/mir/build/recursive-mir-builder.cc:863-887`); functions sorted by owner bytes (`compiler/mir/built-mir.cc:197-201`) | Explicit initialization manifest/ordinal and action records; global write actions and module initialization function symbols; source order no longer inferred from function vector order |
| LIR entry selection | Named `entry`/`main` first; invalid named entry blocks fallback; first eligible module initializer is fallback ahead of a free function (`compiler/lir/lir-module-lowerer.cc:878-948`); one selected callable renamed `zom.module_init` or wrapped (`:1228-1244,1316-1390`) | Named entry stays first; all module init actions run before the named entry through a synthetic coordinator; fallback module initializer is selected by source ordinal and executes once |
| Global data | `GlobalData`/`GlobalStorageClass` model (`compiler/lir/lir-module.h:993-1002,1298-1324`); every source/global `GlobalData` produced by LIR is read-only (`compiler/lir/lir-fat-pointers.cc:166-180,915-944`); separately, per-function zero-sized frame sentinel globals may be `Writable` when they back a mutable zero-sized receiver/local (`compiler/lir/lir-function-lowerer.cc:138-151`, `compiler/lir/lir-drop-glue.cc:663-673`); LLVM emits private `.global` with `isConstant` from storage class (`compiler/backend/llvm/llvm-translator.cc:524-544`) | Immutable module bindings map to read-only `GlobalData`; mutable module bindings map to writable `GlobalData` only in G5.2d; source-module globals carry identity provenance; frame sentinels remain compiler-generated zero-sized helpers and are not module globals |
| Runtime startup | `runtime/entry.c:7-21` calls `zom.module_init(argc, argv, envp)` then `__zom_runtime_exit(status)`; `runtime/process.c:10-15` uses libc `exit`; LLVM adapts entry ABI (`compiler/backend/llvm/llvm-translator.cc:409-441`) | Runtime entry and link contract stay unchanged; coordinator is generated in LIR; no `.init_array` or `llvm.global_ctors` producer exists or is added |
| Native multi-module emission | `buildNativeObject` requires exactly one checked MIR module (`tools/zomc/zomc-native.cc:193-198`) | G5.2c supports multi-module per-module emission with a crate coordinator and deterministic init/global symbols |
| Panic path | Baseline `runtime/panic.c:88-94` still renders the legacy `panic(kind=...)` record and calls `abort()`; RFC 0046 is ACCEPTED with implementation TBD | Initialization panic follows RFC 0046: deterministic stderr record and exit code `101`, no cleanup, no `main`, no later initializer; G5.2c exit-`101` evidence is gated on RFC 0046 G3.1 |
| Array element error path | Element loop breaks on any non-`EmittedFacts` result (`compiler/checker/facts/signature-item-bindings.cc:327-331`); G5.1 test expects `ZOM4104` for `[u8; 2] = [1, 256]` (`tests/unittests/compiler/checker/facts/signature-facts-source-test.cc:918-932`) | G5.2a propagates the element's source rejection (`ZOM4077` for out-of-range, `ZOM4050` for type mismatch) at the element span |
| Invalid UTF-8 escapes | Lexer accepts high-byte `\xNN` (including `\xC3\xA9`-style byte sequences) and surrogates via `\u`/`\u{}` (`compiler/lexer/lexer.cc:1395-1423,1443-1487`); checker returns invariant rejection (`compiler/checker/facts/scalar-literal-facts.cc:652-680`) | G5.2a rejects all high-byte `\xNN` and surrogate escapes in the lexer as source diagnostics (`ZOM2115`/`ZOM2116`); checker keeps its UTF-8 check only as defense in depth for non-lexer ASTs |
| Entry/global documentation | `docs/design/ir/lir.md:289-304` omits module-initializer priority; `"-inf"` branch at `compiler/checker/facts/scalar-literal-facts.cc:592` is unreachable from the lexer | G5.2a aligns `lir.md` entry priority and deletes the dead branch |

### Module-Scope Storage Classes

ZOM spells a mutable binding with `mut`; there is no `let mut` source form
(`docs/spec/chapters/06-declarations.md:92-108`). The three module-scope value
forms are distinct:

| Property | `const` | Immutable module `let` | Mutable module `mut` |
|---|---|---|---|
| Semantic role | Compile-time value | Addressable immutable static slot | Addressable mutable global storage |
| Initializer requirement | Must be constant-evaluable; runtime calls, allocation, I/O, non-deterministic operations, ordinary calls rejected | Must be constant-evaluable in G5.2b/G5.2c; no hidden runtime initialization | Constant-evaluable image initialization or restricted runtime initializer in G5.2c |
| Runtime storage | None; value substituted at use sites and materialized transiently if an application ABI needs a value in memory | One read-only `GlobalData` slot with stable address | One writable `GlobalData` slot with stable address |
| Addressability | Not a place; borrow, assignment, or address-of rejected by place rules | Place; `&BINDING` allowed; `&mut BINDING` and assignment rejected (`ZOM4024` family) | Place; read and write allowed in non-task code; `&mut` allowed in non-task code |
| Visibility | Existing `export` surface rules; exported `const` substitutes the verified value for importers | `export` exposes read-only data through the existing module interface | G5.2d rejects `export mut` (fail-closed) until synchronized globals exist |
| Ownership type constraint | Layered to Copy/value types in G5.2b; no drop obligations | Requires `T: Copy` and no drop obligations; otherwise proposed `ModuleStorageTypeUnsupported` | Same `Copy`/no-drop constraint in G5.2d |
| Cross-task use | Value copied at use; no shared storage address | `&BINDING` crosses only when `T: Sync`; direct read in task context requires `T: Sync` | Rejected in task-capable programs by the G5.2d gate |
| Exit behavior | No storage, no cleanup | Never dropped at exit | Never dropped or deinitialized at exit |

The `Copy` requirement is conservative for the first slices: every type admitted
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
  source module storage in G5.2d lowers to `GlobalStorageClass::Writable` with
  `DefId` identity provenance, and the verifier distinguishes the two cases by
  that provenance. The LLVM translator continues to set `isConstant` from the
  verified storage class (`compiler/backend/llvm/llvm-translator.cc:536-539`).
- A writable global whose initializer is constant-evaluable is emitted with
  that constant as its static initializer. A writable global whose initializer
  is dynamic is emitted with a canonical zero value and is assigned by exactly
  one initialization action before any user code observes it.
- A `GlobalData` entry for a source binding carries its declaring `DefId`
  identity provenance and a deterministic symbol name. The symbol is
  `zom.global.` followed by the lowercase hex SHA-256 of the canonical
  `DefinitionKey` bytes. Consumer and producer agree because both derive the
  name from the same canonical target definition identity. The name is safe
  ASCII (`[a-z0-9.]` in the suffix), never starts with `__zom_`, and is
  unique per definition. Exported bindings use external linkage; crate- or
  module-private bindings use internal linkage. A missing or ambiguous
  identity fails closed before emission.
- Module initialization functions use `zom.module.init.` followed by the
  lowercase hex SHA-256 of the canonical `ModuleKey` bytes. The crate entry
  coordinator keeps the existing `zom.module_init` symbol and the exact
  `i32(i32, ptr(0), ptr(0))` ABI consumed by `runtime/entry.c`.
- `LirStructuralVerifier` gains checks for global symbol validity and
  uniqueness, one-based global ordinals, storage-class legality, alignment
  (zero or power-of-two; zero-sized sentinel alignment 1), layout ownership,
  and that a writable global's initializer is either its constant image or the
  canonical zero value when an initialization action writes it. The closed
  runtime `__zom_` domain is unchanged; module init and global symbols live in
  the `zom.` namespace and remain subject to the existing safe function-symbol
  charset and reserved-domain checks (`docs/design/ir/lir.md:202-229,312-323`).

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
  G5.2d therefore enforces a fail-closed capability gate:
  - a module containing a mutable module binding cannot contain a task
    construct (`spawn`, `scope`, task intrinsics, or async constructs);
  - mutable module bindings are private to the owning crate in G5.2d;
    `export mut` is rejected;
  - a crate that contains a mutable module binding cannot be imported by a
    task-capable crate or linked into a task-capable program in G5.2d; the
    capability summary propagates through module and package graphs;
  - violation reports the proposed `MutableGlobalAcrossTasks` source
    diagnostic anchored at the mutable binding or the task construct,
    whichever is introduced second in the capability summary.
- Once RFC 0063 delivers `Mutex<T>`, `RwLock<T>`, and `Atomic*`, a later slice
  admits globals only through those synchronized `Sync` types with explicit
  lock guards or memory orderings. Raw `mut` globals remain unavailable to
  task-capable programs.

These rules do not change marker derivation or negative-impl precedence; they
consume checker-visible concurrency capability facts and fail closed before
HIR/MIR construction.

### Initializer Ordering Within A Module

Each module-scope value declaration has a deterministic source ordinal:

- The primary key is the declaration's `declarationSpan.byteStart`, then the
  schema preorder of the declarator, then the canonical `DefinitionKey` bytes
  as a tie-break. This matches the HIR materialization sort
  (`compiler/hir/build/hir-builder-materialize.cc:28-34`) and makes ordering
  independent of hash-map iteration or discovery order.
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
- A runtime initializer expression in G5.2c is restricted to the following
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
  whose globals the callee can observe; calls are rejected in G5.2c.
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
  - `ZOM3011`/`ZOM3014` are existing spec-listed codes claimed by RFC
    0004/0008, not new codes allocated by this RFC. G5.2c adds their binder
    diagnostic definitions/projectors and the pre-SCC gate so the reachable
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

Multi-module emission in G5.2c lifts the single-module native gate
(`tools/zomc/zomc-native.cc:193-198`) as follows:

- Each module lowers to its own LIR/LLVM object with its deterministic
  `zom.global.<digest>` globals and `zom.module.init.<digest>` initialization
  function (when the module has runtime actions).
- The crate containing the executable entry emits the coordinator
  `zom.module_init` and calls the module initialization functions in verified
  plan order. Modules with no runtime actions require no call; their constant
  data is present in the object image before execution starts.
- Crate-private and exported global symbol rules follow the identity-based
  naming above. Link plan and executable inspection treat `zom.` symbols as
  ordinary user symbols; the `__zom_` runtime domain remains closed.
- Cross-crate dynamic initialization is rejected fail-closed with the proposed
  `CrossCrateInitializationUnsupported` diagnostic in G5.2c. A crate with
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
  `zom.module_init` emission exactly as in G5.1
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
     the fallback candidate (or, when none is eligible, the existing
     unreferenced zero-argument free function and static-method order) and
     produce its status value as follows:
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
       `ZOM4105` in every slice; this RFC adds no anonymous initializer
       fallback branch and no storage slot, symbol, or ABI for such statements.
  3. **Status.** The coordinator returns the selected entry status from the
     produced value: an `i32` integer result passes through; non-`i32` integer
     results zero-extend or truncate as today; unit and string results return
     `0`; raising results return the success integer payload or `0` for
     zero-sized success, and return `1` for a residual
     (`docs/design/ir/lir.md:289-304`).
- **Zero-dynamic-action compatibility specialization.** When the plan has zero
  dynamic initialization actions, there is no initialization phase and no
  synthesized void function call. The lowerer keeps the G5.1 single-callable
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
`zom.module.init.<digest>` function for the crate coordinator; object-only
output without `zom.module_init` remains valid.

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
- The baseline runtime still implements the legacy `panic(kind=...)` plus
  `SIGABRT` shim (`runtime/panic.c:88-94`), and RFC 0046 G3.1 is not yet
  implemented. G5.2c's native exit-`101` test is gated on RFC 0046 G3.1 and
  must assert the canonical record and status `101` once that landing occurs.
  Before G3.1, G5.2c may land the ordering/coordinator contract with unit and
  LIR-level tests that prove later steps and the entry are not reached; it
  must not publish a contradictory exit-status contract or weaken RFC 0046.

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

| Layer | Values and operations | Constant forms | Slice |
|---|---|---|---|
| L0 | Unit, bool, signed/unsigned fixed-width integers (`i8`-`i64`, `u8`-`u64`), finite `f32`/`f64`, `char`, `str`; the literal forms already emitted by `scalar-literal-facts.cc:374-389` | Scalar literal constants and immutable `let` static data | G5.2b |
| L1 | Unary and binary primitive operations admitted by the body checker (`ZOM4028`/`ZOM4029` type rules, `ZOM4103` operator availability); reads of constant-eligible module bindings (`const` and immutable module `let`); comparison results of primitive sort | Scalar computed constants with transitive dependency digests | G5.2b |
| L2 | Fixed arrays with every element constant and length matching the annotation (or inferred from a non-empty literal), including zero-length `[T; 0]`, the empty `[]` literal under an expected fixed-array type, and nested empty arrays; struct literals with constant fields and known nominal type, including empty `S {}` for a zero-field struct; enum variant construction with a known variant and constant fields, including a payload-free variant `E::V` | Read-only aggregate data and aggregate constant values, including zero-sized aggregates with no observable bytes | G5.2b |
| Deferred | Tuples, error unions, references/raw pointers to constants, generic instantiation, trait/method calls, closures, dynamic arrays/slices, allocations, I/O, any runtime call, `const` generic arguments, `isize`/`usize` literal hints | Rejected with `ZOM4104` or the exact type diagnostic | Later slice / separate RFC |

Empty aggregate semantics are explicit:

- `[T; 0]` is a valid fixed-array type for every admitted constant element
  type `T`; its value has size 0 and the layout/alignment of the existing
  fixed-array layout recipe, and it contributes no bytes to static data. The
  empty literal `[]` is admitted only when the expected fixed-array type is
  known and has length 0; `[]` with no expected element type has no inferable
  element type and remains `ZOM4104` in G5.2b. An empty literal against a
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
  and maximum encoded constant value size 1 MiB for G5.2b (initial proposed
  values; final constants are pinned by tests in the G5.2b slice). Exceeding a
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
  (`compiler/hir/build/hir-builder.cc:1053-1056`); G5.2b updates that check to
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

### G5.1 Residual Gaps And Their Closure

G5.2a closes the three residual items without changing the admission surface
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

G5.2a requires:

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
  `let values: [i32; 2] = [1, true];` (G5.1 tests
  `tests/unittests/compiler/checker/facts/signature-facts-source-test.cc:907-916`
  and `tests/unittests/compiler/mir/built-mir-test.cc:1756-1767`).
- Route `let values: [u8; 2] = [1, 256];` to `ZOM4077` anchored at the `256`
  element, not to `ZOM4104`. Update the G5.1 source test that currently lists
  this case in `unsupported` (`signature-facts-source-test.cc:918-932`) and
  add a pipeline test asserting zero incidents and only `ZOM4077`, parallel to
  the existing normalized-float test (`built-mir-test.cc:1769-1781`). The same
  propagation applies to an unannotated array whose later element is itself
  unrepresentable (for example `let values = [1, 18446744073709551616];`).
- Keep `let values: [i32; 2] = [1, 2];` as `ZOM4104` in G5.2a (it has no
  element error and lacks aggregate emission); G5.2b admits it as read-only
  aggregate static data.

#### Invalid UTF-8 Escape Payload Normalization

Source string, character, and template literals are UTF-8 values. `\xNN` is a
single ASCII byte escape: only `0x00` through `0x7F` are admitted. Every
high-byte `\xNN` with `NN` in `[0x80, 0xFF]` is rejected in the lexer, including
a sequence of high-byte escapes that would happen to form a valid UTF-8 byte
sequence if concatenated (for example `"\xC3\xA9"` for U+00E9 or `"\xE2\x82\xAC"`
for U+20AC). An escape is validated as one ASCII byte, not as a UTF-8 fragment;
raw UTF-8 spelling of the same scalar (for example `"é"`) and `\u`/`\u{...}`
Unicode escapes remain the valid forms. A Unicode escape in the surrogate range
`U+D800` through `U+DFFF` is not a valid Unicode scalar value in either fixed
(`\uDDDD`) or braced (`\u{...}`) form. The baseline lexer accepts high-byte
`\xNN` and both surrogate forms and encodes them into bytes that later fail
`isValidUtf8` in the scalar-literal emitter
(`compiler/checker/facts/scalar-literal-facts.cc:652-680`), producing a checker
invariant.

G5.2a moves validation to the lexer source boundary:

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
- Align the spec, canonical grammar, and grammar oracle in the same slice:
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
    `\x41`, `\x7F`, `"é"`, `"\u{1F600}"`, and raw UTF-8 `"é"`, plus the
    existing raw-source invalid-byte lexical cases. Run the grammar oracle
    validation tests against the same positive and negative corpus and keep
    existing `string_escapes_pos_01.zom` (`\x41`) green.

#### Entry Priority Documentation And Unreachable `-inf` Cleanup

- Update `docs/design/ir/lir.md:289-304` in G5.2a to state the exact entry
  selection order implemented by
  `compiler/lir/lir-module-lowerer.cc:878-948`: named `entry`/`main` first;
  an invalid named entry blocks fallback; otherwise first eligible module
  initializer, then unreferenced zero-argument free function, then static
  method; parameter/result admissibility and wrapper rules as implemented.
  State that the baseline first-eligible module initializer follows Built MIR
  function order (owner key bytes) and that G5.2c changes fallback selection
  to source ordinal as part of the initialization plan.
- In `compiler/checker/facts/scalar-literal-facts.cc:592`, remove the
  unreachable `value == "-inf"_zc` clause and keep only the lexer-normalized
  `"inf"` form, with a comment that numeric lexing never includes a leading
  sign (`compiler/lexer/lexer.cc:1046-1064`). Keep the G5.1 normalized-float
  tests `let overflow = 1.0e999;` and `let overflow: f32 = 1.0e999;`
  (`ZOM4077`, zero incidents). If a future lexer normalizes signed float text, that change
  restores sign handling together with its own tests; no dead branch is kept
  in advance.

### Proposed Diagnostic Allocation

Existing diagnostics reused with their current meaning:

| Code | Name | Use in this contract |
|---|---|---|
| `ZOM4009` | `TypeCheckerTypeMismatch` | General declared/inferred type mismatch on admitted initializer forms where no more specific code applies |
| `ZOM4024` | `CannotMutateImmutableVariable` | Assignment to immutable module `let` or `const` |
| `ZOM4028` / `ZOM4029` | `InvalidBinaryOperands` / `InvalidComparisonOperands` | Ill-typed scalar binary/comparison initializer operands |
| `ZOM4050` | `ArrayElementTypeMismatch` | Fixed or inferred array element type mismatch |
| `ZOM4077` | `BodyLiteralOutOfRange` | Integer or float literal out of range, including element literals and normalized infinite float literals |
| `ZOM4081` | `ConstantArithmeticFailure` | Invalid constant arithmetic: division/remainder by zero, overflow, invalid shift, or non-finite operation result |
| `ZOM4087` | `ModuleBindingInitializerRequired` | Module-scope binding without an initializer (unchanged) |
| `ZOM4103` | `BinaryOperatorSemanticsUnavailable` | Binary operator with no admitted semantic contract yet |
| `ZOM4104` | `ModuleInitializerSemanticsUnavailable` | Well-typed initializer outside the admitted constant or runtime initializer subset |
| `ZOM4134` | `MemberConstantSemanticsUnavailable` | Member-scoped `const` (unchanged) |
| `ZOM4135` | `DestructuringBindingSemanticsUnavailable` | Module-scope destructuring (unchanged) |

New diagnostics proposed by this RFC are intentionally marked pending
registry confirmation. The highest allocated lexer/parser diagnostic in
`compiler/diagnostics/defs/diagnostics-parse.def` is `ZOM2113` (line 154), and
the highest allocated checker diagnostic in
`compiler/diagnostics/defs/diagnostics-checker.def` is `ZOM4158` (line 272).

Adjacent claims and conflict-free allocation:

- Lexer/parser block: DRAFT RFC 0067 claims `ZOM2114`
  (`InvalidVerifyAttribute`, `docs/rfc/0067-native-contracts-and-formal-verification.md:1185,5060-5074`),
  so this RFC does not reuse `ZOM2114`. The first conflict-free contiguous
  block is `ZOM2115`-`ZOM2116`.
- Checker block: existing and claimed ranges through `ZOM4183` are occupied as
  follows: the registry ends at `ZOM4158` (RFC 0062/0066 claims cover
  `ZOM4137`-`ZOM4158`); ACCEPTED RFC 0065 claims `ZOM4161`-`ZOM4168` and
  `ZOM4171`-`ZOM4173`; RFC 0063 claims `ZOM4169`; ACCEPTED RFC 0064 claims
  `ZOM4174`-`ZOM4182`; and RFC 0024/0005/0015 claim `ZOM4183`
  (`CopyImplConflictsWithLogicalDrop`). The first conflict-free contiguous
  block above all claims is `ZOM4184`-`ZOM4190`.
- A repository search over `compiler/diagnostics/**`, `docs/**` (including all
  RFC statuses and tracking files), and `tests/**` for `ZOM2115`, `ZOM2116`,
  and `ZOM4184`-`ZOM4190` returns occurrences only in
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md` and
  zero occurrences outside it; none of the newly proposed numbers is claimed
  elsewhere in the repository.
- `ZOM3011` (`CircularImport`) and `ZOM3014` (`CircularReexport`) are existing
  Chapter 13.9 spec-listed codes claimed by RFC 0004/0008, not new numbers
  proposed here. G5.2c adds their pre-SCC source projection described in the
  cross-module cycle contract above.
- A future registry change must confirm the numbers and names before emission.
  If the registry owner assigns a different block, the whole block moves
  together and must not overlap any existing or RFC-claimed range.

| Proposed code | Proposed name | Emitted for | Slice |
|---|---|---|---|
| Lexer block after `ZOM2114` (proposed `ZOM2115`) | `InvalidUtf8Escape` | `\xNN` with `NN > 0x7F` in string, character, or template literal, including high-byte escapes that would form a valid UTF-8 byte sequence if concatenated | G5.2a |
| Lexer block after `ZOM2115` (proposed `ZOM2116`) | `UnicodeEscapeSurrogate` | `\uDDDD` or `\u{...}` in `[0xD800, 0xDFFF]` | G5.2a |
| Checker block after `ZOM4183` (proposed `ZOM4184`) | `ModuleStorageTypeUnsupported` | Module-scope storage type is not `Copy` or has drop/deinit obligations | G5.2d |
| Checker block after `ZOM4184` (proposed `ZOM4185`) | `InitializationDependencyCycle` | Self or within-module initialization dependency cycle, including forward runtime read before initialization (import/re-export module cycles are preempted by `ZOM3011`/`ZOM3014`) | G5.2c |
| Checker block after `ZOM4185` (proposed `ZOM4186`) | `MutableGlobalAcrossTasks` | Mutable module binding in a task-capable program/crate, or exported mutable global | G5.2d |
| Checker block after `ZOM4186` (proposed `ZOM4187`) | `ConstantEvaluationLimitExceeded` | Deterministic step, depth, or value-size budget exceeded | G5.2b |
| Checker block after `ZOM4187` (proposed `ZOM4188`) | `ConstantArrayLengthMismatch` | Fixed-array constant length does not match its type or inferred element count, including non-empty literals against `[T; 0]` and empty literals against non-zero length | G5.2b |
| Checker block after `ZOM4188` (proposed `ZOM4189`) | `ConstantIndexOutOfBounds` | Constant array index outside the fixed length, including any index into `[T; 0]` | G5.2b |
| Checker block after `ZOM4189` (proposed `ZOM4190`) | `CrossCrateInitializationUnsupported` | Dynamic module initializer in a non-root crate before package-DAG coordinator exists | G5.2c |

`ZOM4081` currently prints one operator argument
(`compiler/diagnostics/defs/diagnostics-checker.def:94`); if the diagnostics
owner decides overflow and non-finite results need distinct headlines, those
become additional proposed codes after `ZOM4190`, after verifying the next free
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
| Unit, lit, conformance, native, coverage, and repository gate evidence | `tests/**`, `scripts/**`, `.github/workflows/**` | `verification` |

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
rejected in task-capable programs and never exported in G5.2d. A data race on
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
  layers (checker, module planner, MIR/LIR/LLVM, tooling). The slice split
  (G5.2a-d) and fail-closed diagnostics limit the blast radius, but G5.2c is
  the largest slice and must not combine with G5.2b or G5.2d.
- **Behavior change for module initializers.** G5.1 selects at most one
  module initializer as fallback and skips module initializers when a named
  entry exists. Under G5.2c all module initialization actions execute before
  `main`, and fallback selection follows source order instead of Built MIR
  identity-key order. This is an intentional pre-1.0 semantic change; tests
  and docs migrate in the same slice with no dual behavior.
- **Conservative admission.** Immutable module `let` is restricted to
  compile-time evaluable initializers; non-Copy and drop-bearing globals are
  rejected; runtime initializers cannot call functions in G5.2c; mutable
  globals are restricted to non-task programs. This limits expressiveness but
  keeps ownership, drop, and data-race semantics sound until dedicated
  contracts exist.
- **Dependency on accepted but unlanded RFCs.** The exit-`101` panic evidence
  depends on RFC 0046 G3.1, and synchronized mutable globals depend on RFC
  0063 `Mutex`/`Atomic*` types. G5.2c and G5.2d keep those boundaries explicit
  and do not fork contradictory semantics.
- **Constant evaluator fidelity.** Cross-target constant evaluation must use
  target widths and IEEE 754 rounding identically to runtime execution.
  Golden ztests cover signed/unsigned boundaries, overflow, non-finite
  results, and array/aggregate shapes; the chosen budgets and aggregate limits
  are fixed and tested rather than host-dependent.
- **Specification drift during rollout.** Chapter 6 already shows aggregate
  and computed `const` examples that only become admitted in G5.2b. Per the
  spec-alignment rule, each slice updates the spec only for constructs it
  actually ships; the RFC itself records the target contract, and readers must
  not treat unimplemented examples as current behavior until the landing
  slice.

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
  recursion/order rules. G5.2c keeps the initializer subset closed and
  fail-closed until a dedicated contract exists.
- **Retaining only G5.1's single module-initializer behavior.** Rejected: it
  cannot represent immutable and mutable storage, skips initialization when a
  named entry exists, and has no cross-module story.

## Compatibility And Rollout

This is a pre-1.0 contract with no released compatibility surface to preserve.
Each slice changes producers, consumers, verifiers, tests, and affected spec or
design text in the same change; no dual code path, legacy syntax, or versioned
internal type is introduced.

User-visible migration on acceptance:

- G5.2a changes `let values: [u8; 2] = [1, 256];` from `ZOM4104` to `ZOM4077`
  at the `256` element, and changes invalid escape payloads such as `"\xFF"`,
  `"\xC3\xA9"`, `"\u{D800}"`, and `'\x80'` from a checker incident to lexer
  source diagnostics (proposed `ZOM2115`/`ZOM2116`). Array type mismatches
  remain `ZOM4050`; normalized float overflow remains `ZOM4077`.
- G5.2b makes scalar computed and aggregate `const`/immutable `let`
  initializers accepted where they were rejected with `ZOM4104` or
  `ZOM4050`; previously rejected forms now either produce their exact source
  diagnostic or lower to read-only global data.
- G5.2c changes module initialization from "at most one fallback entry
  function" to "all module initialization actions in deterministic plan order
  before the named entry". Multiple module initializers now all execute;
  fallback selection uses source order. Existing G5.1 entry selection tests
  remain valid for named-entry priority and invalid-named-entry blocking and
  are extended for source-order fallback and coordinator execution.
- G5.2d admits writable globals in non-task programs and rejects non-Copy or
  exported mutable globals and mutable globals in task-capable programs with
  the proposed diagnostics.

Persisted artifacts: the checker canonical facts codec covers
`ConstantEvaluationFact.dependencies`; populating it requires codec and
verifier round-trip updates in G5.2b. No on-disk file format, package manifest,
or command-line interface changes. Generated objects gain deterministic
`zom.global.<digest>` and `zom.module.init.<digest>` symbols; the executable
inspector and runtime domain remain unchanged except that ordinary `zom.`
symbols are permitted and inspected like other user symbols.

Rollback is slice-local: G5.2a is independent and can be reverted alone;
G5.2b depends on G5.2a diagnostics; G5.2c depends on G5.2b constant data and
the module initialization plan; G5.2d depends on G5.2c storage and capability
facts. Reverting a slice restores the previous compiler behavior with no
persisted migration and no compatibility shim. G5.2c's native exit-`101`
panic evidence requires RFC 0046 G3.1; if G3.1 has not landed when G5.2c is
implemented, the coordinator/order tests land first and the exit-status
acceptance item stays open until G3.1 lands.

## Documentation And Teaching Plan

- `docs/spec/chapters/06-declarations.md`: after each accepting slice, state
  the module storage classes, addressability, `Copy` constraint, source order,
  constant evaluator layers, and the no-exit-drop rule. Keep examples aligned
  with what the slice actually accepts; do not present L2 aggregate or computed
  examples as current behavior before G5.2b lands.
- `docs/spec/chapters/13-modules-and-imports.md`: document cross-module
  initialization dependency order, canonical module-key tie-break,
  `InitializationDependencyCycle`, and the single-crate scope / cross-crate
  rejection in G5.2c. G5.2c also documents the pre-SCC source cycle gate that
  emits existing `ZOM3011`/`ZOM3014` for reachable import/re-export cycles;
  broader Chapter 13.9 registry/witness completeness remains with the owning
  module-system follow-up.
- `docs/spec/chapters/02-lexical-structure.md`, `docs/spec/chapters/17-grammar-reference.md`,
  and `docs/spec/ZomLexer.g4`: document in G5.2a that `\xNN` escapes in string,
  character, and template literals admit only ASCII bytes `00`-`7F`, that every
  high-byte `80`-`FF` escape is rejected even when consecutive escapes would
  spell valid UTF-8, and that Unicode escapes exclude surrogates, with exact
  `ZOM2115`/`ZOM2116` diagnostics. Align the `.g4` `HEX_ESCAPE` rule and
  Unicode/template escape validation with the C++ lexer and the same corpus.
- `docs/spec/chapters/03-types.md`, `14-memory-management.md`, and
  `15-concurrency.md`: document module storage lifetime, no exit drop, `Sync`
  sharing, and the mutable-global task gate in G5.2d. Update
  `11-error-handling.md` for the initialization-panic abort boundary when RFC
  0046 G3.1 lands.
- `docs/design/ir/lir.md`: in G5.2a align entry priority and fallback text
  with the implementation and note the baseline identity-key first-eligible
  order; in G5.2b/c document read-only/writable globals, deterministic
  symbol names, initialization functions, and the `zom.module_init`
  coordinator; in G5.2d document writable initializer records and concurrency
  capability rejection.
- `docs/design/ir/built-mir.md`: document the initialization manifest/ordinal
  and dynamic action representation once G5.2c introduces it.
- `docs/design/language/values-places-and-evaluation.md` and
  `docs/design/remaining-work-task-list.md`: replace the scalar-only module
  initializer claims with the landed phases and record G5 completion per
  slice.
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
  required source records) enforces this 75% number; slices report measured
  patch-line coverage against the target and run
  `python3 scripts/check-coverage-lcov.py unittests <source> <output>` for
  required source validation.
- Runtime assets: `runtime/entry.c` already calls `zom.module_init` and
  `__zom_runtime_exit` (`runtime/entry.c:7-21`); no runtime archive ABI change
  is required for the coordinator. The closed LIR runtime symbol domain and
  executable inspector continue to reject `__zom_` impersonation; new `zom.`
  symbols are verified by the existing symbol-charset and placement rules.
- Diagnostics registry owner (`error-system`) must confirm the proposed code
  numbers and names before any slice emits them; CI's diagnostic coverage gate
  checks registration, emission, and conformance coverage per code.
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

- G5.2a:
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
    frozen slice commit.
- G5.2b:
  - Constant evaluator admits L0-L2 values, folds scalar operations with
    target-width two's-complement/integer rules and IEEE 754 finite floats,
    populates transitive dependency digests, and enforces deterministic step,
    depth, and size budgets with source diagnostics.
  - `const` values are substituted/non-addressable; immutable module `let`
    lowers to read-only `GlobalData` with natural layout and deterministic
    symbol names; no runtime initialization action is emitted for them.
  - Overflow, non-finite float, division/remainder by zero, array length
    mismatch, and bounds failures produce the exact existing or confirmed new
    source diagnostics with zero incidents; canonical codec and verifier
    round-trip the populated dependency map.
  - Empty aggregate semantics are covered by unit and pipeline tests:
    `[T; 0]` with `[]`, nested `[[u8; 0]; 0]`, zero-field struct `S {}`, and
    payload-free enum variant `E::V` succeed and lower as zero-sized values;
    unannotated `[]` stays `ZOM4104`; non-empty literals against `[T; 0]` and
    empty literals against non-zero length report `ZOM4188`; any constant
    index into `[T; 0]` reports `ZOM4189`; zero-variant enum construction is
    rejected with the existing source diagnostic and zero incidents.
- G5.2c:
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
    a named `entry`/`main`; invalid named entries still block fallback;
    fallback candidates are strictly named root-module binding declarations
    (`let`/`mut`/`const`) selected by source ordinal, storage-backed `let`/`mut`
    fallback values are loaded from their global slots after the
    initialization phase, addressless `const` fallback values are materialized
    directly with no `GlobalData` address or symbol, and each declaration
    initializes once; zero-dynamic-action programs retain the G5.1
    single-callable symbol shape; object-only modules remain valid without a
    coordinator. Module-scope executable statements and bare anonymous
    top-level expressions remain rejected with baseline `ZOM4105` in every
    slice, with no anonymous initializer fallback branch or extra initializer
    symbol; existing `module_executable_statement_neg_27.zom` expectations
    remain unchanged.
  - Multi-module native emission and linking succeed for the admitted subset
    with deterministic global/init symbols; cross-crate dynamic initialization
    fails closed.
  - After RFC 0046 G3.1 lands, an initialization-time panic produces the
    canonical RFC 0046 record and process exit status `101` with no `main` and
    no later initializer executed; before G3.1, order/no-later-step tests pass
    and the exit-status item remains open.
- G5.2d:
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
- All slices:
  - Targeted unit, lit, conformance, native, sanitizer, coverage, and
    repository gates pass on the frozen slice commit; measured patch-line
    coverage of changed production files meets the RFC-local 75% target
    (reported per slice; not enforced by current `codecov.yml` or
    `scripts/check-coverage-lcov.py`).
  - `python3 scripts/check-rfc.py`, `python3 scripts/check-format.py`,
    `python3 scripts/check-english-only.py --check`,
    `python3 scripts/check-diff-hygiene.py --check`,
    `python3 scripts/check-no-internal-versioning.py --check`, and
    `scripts/run-repo-lint.sh` pass for each landed slice.

## Implementation Plan

1. **Slice G5.2a: Diagnostics and escape normalization.**
   - Fix array element error propagation in
     `compiler/checker/facts/signature-item-bindings.cc` (`:327-331`) and
     update `tests/unittests/compiler/checker/facts/signature-facts-source-test.cc:907-943`
     plus `tests/unittests/compiler/mir/built-mir-test.cc:1756-1781`.
   - Reject high-byte `\x` (all `0x80`-`0xFF`, including valid UTF-8 byte
     sequences) and surrogate Unicode escapes in
     `compiler/lexer/lexer.cc` (`:1395-1423,1443-1487`), register the confirmed
     diagnostics in `compiler/diagnostics/defs/diagnostics-parse.def`
     (proposed `ZOM2115`/`ZOM2116`), and add lexer and conformance fixtures
     under `tests/conformance/` for `"\xFF"`, `"\xC3\xA9"`, `"\u{D800}"`,
     `'\x80'`, and template equivalents.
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
2. **Slice G5.2b: Constant evaluation and read-only aggregate static data.**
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
     empty arrays.
   - Update `compiler/hir/hir-module.h`, `compiler/hir/build/hir-builder.cc`
     (`:947-1093`), and HIR verification to retain constant values, source
     ordinals, and dependency closures for `const` and immutable `let`, and to
     accept aggregate constants without re-evaluation.
   - Lower immutable module `let` constants and aggregate constants to
     read-only `GlobalData` with natural layout and deterministic
     `zom.global.<digest>` symbols through
     `compiler/lir/lir-module-lowerer.cc`, `lir-module.h`, and
     `compiler/backend/llvm/llvm-translator.cc`; extend
     `LirStructuralVerifier` for global identity, alignment, and storage
     class.
   - Required verification: new `constant-evaluation-test` (or the existing
     checker facts target expanded), signature/HIR/MIR/LIR/LLVM unit tests,
     lit constants suite, native object emission checks, coverage of changed
     files cover 75% per RFC-local target, repository gates.
3. **Slice G5.2c: Multi-initializer DAG scheduling and pre-`main` execution.**
   - Add the deterministic initialization plan (module nodes, dependency
     edges, canonical `ModuleKey` topological order, source action ordinals,
     cycle diagnostic) in the module/driver layer
     (`compiler/workspace/**`, `compiler/driver/**`,
     `compiler/package/**`) and carry it through HIR/MIR as an explicit
     manifest rather than deriving order from function vectors.
   - Add the pre-SCC module source cycle gate ahead of module-graph SCC
     publication (`compiler/driver/session/package-workspace.cc:1171`,
     `compiler/workspace/query/module-graph/materialized-module-graph-query.cc:530`),
     projecting reachable import/re-export cycles to existing
     `ZOM3011`/`ZOM3014` with canonical witness selection and zero internal
     incidents; keep checker `ZOM4185` for non-import initialization cycles.
   - Extend `compiler/mir/build/recursive-mir-builder.cc` and
     `compiler/mir/built-mir.h` for restricted runtime initializer actions
     and void module initialization functions; extend
     `compiler/lir/lir-module-lowerer.cc` to emit `zom.module.init.<digest>`
     effect functions and the `zom.module_init` coordinator implementing the
     single fallback value-production contract (global-slot load for
     `let`/`mut`, direct constant materialization for `const` with no storage,
     source-ordinal root-module fallback selection restricted to named
     `let`/`mut`/`const` declarations, named-entry priority, invalid
     named-entry blocking, and the zero-dynamic-action compatibility
     specialization). Keep module-scope executable statement rejection at
     `compiler/checker/facts/signature-facts-builder.cc:539-579` emitting
     baseline `ZOM4105`; add no anonymous initializer fallback or extra
     initializer symbol.
   - Lift the single-module gate in `tools/zomc/zomc-native.cc:193-198` for
     admitted modules; wire per-module objects, deterministic global/init
     symbols, link plan, and executable inspection; add object symbol checks
     and multi-module native fixtures.
   - Add initialization-panic ordering tests; gate native exit-`101` evidence
     on RFC 0046 G3.1.
   - Update `docs/design/ir/lir.md`, `docs/design/ir/built-mir.md`,
     `docs/design/language/values-places-and-evaluation.md`, and
     `docs/spec/chapters/13-modules-and-imports.md`.
   - Required verification: initialization plan ztests,
     `mir-to-lir-hosted-entry-test`, `hir-module-test`, `built-mir-test`,
     LLVM translation tests, multi-module native run fixture, panic-ordering
     fixture, lit diagnostics for cycles, repository gates.
4. **Slice G5.2d: Mutable global storage and concurrency safety gate.**
   - Admit writable `GlobalData` lowering for `mut` bindings in
     `compiler/checker/**`, `compiler/hir/**`, `compiler/mir/**`,
     `compiler/lir/**`, and `compiler/backend/llvm/**`, with static image or
     zero-plus-action initialization in the G5.2c plan; keep source globals
     distinguishable from compiler-generated writable zero-sized frame
     sentinels by `DefId` identity provenance in the verifier.
   - Enforce `Copy`/no-drop storage types and the task-capability/export gate in
     the checker and capability facts; register the confirmed diagnostics.
   - Update design/spec semantics (`14-memory-management.md`,
     `15-concurrency.md`), add native read/write and compile-fail fixtures,
     and leave synchronized globals gated on RFC 0063.
   - Required verification: mutable global native fixtures, marker/Sync
     sharing tests, compile-fail diagnostics with `CHECK-NOT: internal compiler
     error`, sanitizer/LLVM/coverage lanes, repository gates.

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
    budgets, and zero incidents.
  - Lexer: lexer token/UTF-8 unit tests for every high-byte `\xNN`
    representative values `\x80`, `\xFF`, and multi-escape valid UTF-8 byte
    sequences `"\xC3\xA9"`/`"\xE2\x82\xAC"`; surrogate `\uD800`/`\uDFFF` and
    `\u{D800}`/`\u{DFFF}`; character and template equivalents; valid `\x00`,
    `\x41`, `\x7F`, raw UTF-8 `"é"`, `\u{1F600}`, and exact escape spans.
  - HIR/MIR: `hir-module-test`, `built-mir-test`, and new initialization-plan
    tests for source ordinals, dependency edges, self/initialization cycle
    detection, reachable cross-module import-cycle source projection before
    SCC publication, aggregate constants, and compile-fail no-incident checks.
  - LIR/LLVM: `lir-module-test`, `lir-verifier-test` (source-global
    `ReadOnly` vs G5.2d `Writable` provenance, writable frame-sentinel
    distinction for mutable zero-sized receivers, symbols, alignment,
    writable initializers, coordinator calls), `mir-to-lir-hosted-entry-test`
    (named entry precedence, invalid named blocking, source-order root-module
    fallback restricted to named `let`/`mut`/`const` declarations, no anonymous
    fallback or extra initializer symbol, storage-backed `let`/`mut` slot load,
    addressless `const` materialization with no global symbol,
    zero-dynamic-action compatibility symbols, single execution), and
    `llvm-translation-test` (global symbol/linkage, constant vs writable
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
    errors, module initialization order, reachable cross-module import-cycle
    `ZOM3011`/`ZOM3014` before HIR/MIR/LIR and self-cycle `ZOM4185`, entry
    fallback value production, and mutable global gates. Keep existing
    `13-modules/module_executable_statement_neg_27.zom` and its expectations
    unchanged for baseline `ZOM4105`, and add a bare anonymous top-level
    expression negative fixture asserting the same `ZOM4105` rejection.
  - Every diagnostic lit check asserts the exact concrete `ZOMxxxx` code (no
    `ZOM41xx` wildcard), the primary span, and
    `CHECK-NOT: internal compiler error`.
- Native and LLVM:
  - `ctest --test-dir build-llvm -L llvm --output-on-failure`; targeted
    `(error-panic|native-run-cli|native-backend-cli)` plus new native fixtures
    under `tests/integration/` that execute initialization order, read
    globals, exercise fallback status from storage-backed `let`/`mut` and
    addressless `const` without a const global symbol, observe
    panic-before-main after RFC 0046 G3.1, and verify process exit statuses.
  - Object-inspection tests verify deterministic `zom.global.*` and
    `zom.module.init.*` symbols, readonly vs writable sections, no
    `.init_array`/`__mod_init_func`/`llvm.global_ctors` producer, and no
    `.rodata` alias for mutated globals.
- Generated files:
  - Checked-fact codec or schema changes are covered by canonical codec
    round-trip ztests and verifier tests; generated AST schema is unchanged
    unless a slice adds a new AST node (none is planned), and
    `python3 scripts/codegen/gen-ast.py --check` plus the repository lint
    suite verify freshness.
- Coverage:
  - Run `ctest --preset coverageTests` or
    `ctest --preset coverageCollectionTests`, generate LCOV, validate with
    `python3 scripts/check-coverage-lcov.py unittests <source> <output>`, and
    report patch-line coverage of changed production files against the
    RFC-local 75% target per slice. This 75% target is not enforced by current
    `codecov.yml` or `scripts/check-coverage-lcov.py`; the slice records the
    measured number and any shortfall in its evidence.
- Format and repository gates (final frozen commit per slice):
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

## Open Questions

- Exact constant evaluation budgets (steps, depth, value bytes) and the L2
  aggregate definition: Non-blocking for draft review and assigned to
  G5.2b follow-up; the proposed initial values are 1,048,576 steps, depth 64,
  and 1 MiB value bytes, pinned by tests when the slice lands.
- Cross-crate dynamic initialization coordinator and crate initialization
  symbols over the package graph: Non-blocking and assigned to a follow-up
  slice after G5.2c; G5.2c rejects cross-crate dynamic initialization
  fail-closed.
- Whether immutable module `let` should ever admit a runtime initializer or
  remain compile-time evaluable only: Non-blocking and assigned to follow-up;
  this RFC keeps immutable `let` constant-evaluable and writable `mut`
  dynamic-capable.
- Exit-time global cleanup for owning types: Non-blocking and assigned to a
  separate future RFC; this RFC admits `Copy` storage only and explicitly runs
  no drop or `deinit` at exit.
- Synchronized mutable globals (`Mutex<T>`, `RwLock<T>`, `Atomic*`) once RFC
  0063 lands those types: Non-blocking and assigned to a G5.2d follow-up
  extension; raw `mut` globals stay unavailable to task-capable programs.
- Diagnostic number confirmation for proposed `ZOM2115`/`ZOM2116` and
  `ZOM4184`-`ZOM4190`: Non-blocking and assigned to the diagnostics registry
  owner in the owning slice; no emission lands before confirmation. The block
  is chosen above all existing and RFC-claimed numbers (`ZOM2114`, through
  `ZOM4183`); registry confirmation must reject any conflicting claim rather
  than partially reusing the block.
- Chapter 13.9 circular-import diagnostic registry/witness completeness
  (`ZOM3011`, `ZOM3014` listed in the spec table and claimed by RFC
  0004/0008 but absent from `diagnostics-binder.def`): G5.2c adds the pre-SCC
  source gate and registry projection for reachable import/re-export cycles;
  broader witness and registry completeness remains assigned to the
  module-system/spec-audit follow-up.
- Admitting module-scope executable statements or bare anonymous top-level
  expressions as module initializers or fallback candidates: out of scope for
  this RFC; baseline `ZOM4105 ModuleStatementSemanticsUnavailable` rejection
  in `compiler/checker/facts/signature-facts-builder.cc:539-579` and existing
  conformance expectations remain in force. Any future admission requires a
  separate RFC with its own effect, ABI, and value-production contract;
  non-blocking and assigned to a separate language/RFC follow-up.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-12-25 | DRAFT | Initial draft on baseline `79c41de14a8255ff1bc7d77a7ade0d48ff19c641`: module storage classes, deterministic module initialization DAG and pre-`main` coordinator, RFC 0046 exit-`101` initialization panic boundary, layered bounded constant evaluation, G5.1 residual closure, slices G5.2a-G5.2d, and test/acceptance plans. |
