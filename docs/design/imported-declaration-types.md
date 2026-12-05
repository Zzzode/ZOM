# Imported Types In Declaration Positions

Status: work decomposition and wall map. Measured 2026-11-25 on branch
`rfc0060-task-runtime`. This is not an RFC and defines no new contract: it records
what the compiler does today, which layers must change to admit an imported type
name in a callable signature, and the evidence for every claim.

Milestone: RFC 0060 tracking section 11 names `Task<i64>` as a callable parameter
as remaining work. That item is one instance of the general capability described
here: a callable signature that names a type defined by another module.

## 1. Baseline

A type imported from another module resolves in a body annotation but not in a
callable signature:

| Probe | Source | Before |
|---|---|---|
| Body annotation | `let o: Ordering = 5;` | ZOM4009 type mismatch naming `core::core::core::ordering::Ordering` |
| Callable parameter | `fn pick(o: Ordering) -> i64 { return 0; }` | ZOM4120 `cannot find type Ordering` |
| Callable return | `fn make() -> Ordering { return 0; }` | ZOM4120 `cannot find type Ordering` |
| Call parameter | `fn entry() -> i64 { let o: Ordering = Ordering::Less; return pick(o); }` | ZOM4120 at the signature first |

Cause: the binder records node bindings only inside detached declaration and
member bodies. `SourceTypeBuilder::resolvedDefinition`
(`compiler/checker/facts/signature-facts.cc`) therefore sees no node binding for a
signature-header type path, and its fallback scans the module's own definitions
only. The one import-aware lookup in that file was `namesTaskHandle`, a
task-handle-specific capability gate, not a general rule.

Reproduce with `zomc compile --check --manifest-path <package>/Zom.toml --package
<pkg> --bin <bin>`, where the packages are the probes in section 6.

## 2. The consumer chain

Widening the name resolver alone is not sufficient. Each increment of the change
below advances exactly one consumer, and each consumer rejects a foreign nominal
with its own descriptor.

### 2.1 Borrow interface

Site: `compiler/checker/borrow/borrow-interface.cc`, `findSignature`.

`BorrowInterfaceBuilder::classifyType` requires every nominal reachable from a
signature to have a signature record, and `findSignature` searched only
`input.definitions` (this module's signatures) and `input.supportDefinitions`.

Failure descriptor observed with the resolver rail only:

```
domain checker, stage Signature (0x01), kind MissingRequiredFact (0x02), producer 0x01
incident dd0442c0257ec06fd7dd0d56fc338d63
site: TypeDataTag::Nominal arm -> findSignature returned none
```

Change: `BorrowInterfaceBuildInput` carries the requester-scoped
`ImportedSignatureView`; `findSignature` falls back to `lookupDefinition` and then
`supportDefinition`; the builder rejects an input whose view does not match the
sealed `importedSignatureViewRevision`, the module, the context, or the
fingerprint (`InputReceiptMismatch`).

### 2.2 Module interface verifier

Site: `compiler/driver/interface/module-interface.cc`, structural field 16.

The verifier independently rebuilds the borrow surface and compares revisions with
the one the session published. The rebuild did not receive the imported view, so
the two surfaces diverged as soon as a signature named an imported type.

Failure descriptor observed after 2.1:

```
domain driver, stage Verification (0x03), kind InvalidProjection (0x04), producer 0x101
incident b001ef0531e14d9a693851dd32d4d138
site: module-interface.cc borrow-surface rebuild revision comparison (field 16)
```

Change: the rebuild receives the same view.

### 2.3 Checked-module assembly

Site: `compiler/hir/checked-module.cc`, `validateImportedInterfaces`.

Failure descriptor observed after 2.2:

```
domain ir, phase CheckedModuleAssembly (0x01), kind InvalidFact (0x04), producer 0x01
incident 8aba0ef03aca3d594ae9ab1af0f0faa2
site: validateImportedInterfaces rejected, structural field path {1}
```

This descriptor was the same shape as an unrelated pre-existing defect: the
validator required the imported view's module records in strictly increasing
encoded-module-key order while the view seals them in record-byte order, whose
leading component is the authorization origin. That defect is fixed independently
(commit `84f41447`, `fix(hir): validate imported module sets without a key-order
rule`), and the assembly wall disappeared with it. This is the one place where the
map initially attributed a failure to the widening that did not belong to it.

### 2.4 Body checker

Site: `compiler/checker/body/body-checker.cc`, `rejectMethodCallCapability`
reached from the `OwnerLocalFieldReference` arm.

Failure descriptor observed on a body that constructs an imported enum value:

```
domain checker, stage Body (0x03), kind MissingRequiredFact (0x02), producer 0x01
incident 5e7b22d0356dcf86536294f234ff085e
site: BodyChecker::check -> rejectMethodCallCapability -> rejectInvariant
```

Root cause: `enumVariantValueShape` read the enum's kind, its variants, and the
variant discriminant from `input.boundModule.definitions()`, so a foreign enum
never classified and the site fell through to the last-resort invariant. A local
enum with the same source shape was clean. Section 4 records the contract that
closes this layer and the further consumer layers it exposed.

## 3. Excluded hypotheses

1. **"The resolver is the only defect."** Excluded: with the resolver rail in
   place the failure moved through three further descriptors (2.1, 2.2, 2.3)
   instead of passing, so name resolution was necessary but not sufficient.
2. **"Foreign nominals cannot be interned or published at all."** Excluded:
   `core::task` publishes `Task<i64>` as its own return type, a body annotation
   `let o: Ordering = 5;` builds the foreign nominal and reports a clean ZOM4009
   naming it, and the module-interface projection already carries foreign
   definition references through `supportDefinitions`. Interning and encoding
   work; the declaration *positions* lacked consumers.
3. **"The checked-module failure belongs to the widening."** Excluded: the same
   descriptor (`8aba0ef0...`) reproduces on the unmodified compiler with a package
   that imports a core type and never uses it. It is the module-order rule, fixed
   separately; after that fix the widening reached parameter/return positions with
   no checked-module change.
4. **"The remaining body failure has the same cause."** Excluded: the body failure
   is a foreign-enum-variant classification gap whose blocker is the discriminant
   contract (section 4), not the view threading. Fixing the view threading does not
   move it.

## 4. Cross-module enum variant values

The original gap: `signature::EnumVariantSignature::discriminant` carried only an
*explicit* integer discriminant (`A = 10`). An *implicit* variant value was derived
at the use site from the declaring module's AST source order, and the imported
nominal signature lists variants sorted by canonical digest, which is not source
order. A requester therefore could not recover the value from the published
interface, and using the published order would have produced wrong values.

### 4.1 The discriminant contract

`signature::EnumVariantSignature::discriminant` is now a
`signature::EnumVariantDiscriminant{CanonicalInteger value; bool explicitValue;}`.
The declaring module's producer resolves the value once:

- a written literal (`A = 10`) is the value, with `explicitValue = true`;
- a variant with no written literal takes its zero-based **source index**, with
  `explicitValue = false`.

The flag is part of the encoded record, so an interface distinguishes a value that
was written from one that was derived. `SignatureFactsVerifier` re-derives both
fields from the declaring module's own syntax and definition inventory and rejects
a disagreement as `InvalidFact`, so a published value that contradicts the source
cannot leave the declaring module. The canonical variant list stays digest-sorted;
nothing re-derives a value from that order.

`CanonicalInteger` is arbitrary precision (`sign: NonNegative`, big-endian
magnitude, leading zeros trimmed, zero = empty magnitude). This slice admits a
value only when it is non-negative and fits in eight bytes; anything else declines
the shape and drains as a capability gap rather than guessing.

### 4.2 Consumer layers

Closing the contract exposed five consumers that resolved definitions by scanning
the requester's local declarations. Each is a separate, measured flip; none of them
is a relaxation of a fail-closed check - a definition that cannot be resolved on
the imported surface still drains or rejects.

| Consumer | Site | Symptom before | Resolution authority |
|---|---|---|---|
| value construction | `enumVariantValueShape` | `5e7b22d0` (Checker/Body/MissingRequiredFact) | identity authority for the enum kind and the variant name; imported view for the nominal and variant signatures |
| match pattern | `resolveEnumPatternVariant` | `5e7b22d0` | imported lookup surface for the enum name; identity authority for the variant name; published discriminant for the value |
| match exhaustiveness | the `Exhaustiveness` pre-pass | `787f03f6` (Checker/Verification/InvalidFact) | identity authority for the scrutinee's enum kind; published nominal signature for the closed variant list |
| marker proof | `MarkerProofEngine::Impl::signature` | `75d7b72e` (Ir/ProofValidation/InvalidOwnershipProof) | local facts, imported lookup surface, then imported support surface |
| verifier authorization | `collectImportedDefinitions` | `787f03f6` | lookup **and** support surfaces of every imported module |

The marker-proof layer matters because an enum value is a non-scalar place whose
`Copy`/`Linear` proof is structural: the proof walks the enum's members, which for
a foreign enum exist only in the published signature. The verifier layer matters
because the checked-facts verifier authorizes every referenced definition against
the requester's imported surface; before this change that surface listed only the
lookup records, so a variant reached through the enum's published signature was
treated as foreign.

Both the lookup and the support surface are published facts of an imported module.
Where a resolution consults all three records (local, lookup, support) at once,
as the marker proof does, more than one record for the same definition is
treated as ambiguous and fails closed; the body-checker query prefers the lookup
record and falls back to the support record, the same order the module interface
already uses to find a signature.

## 5. Slices and acceptance

Each slice flips a named probe from one diagnostic code to another; "implemented a
layer" is not acceptance. Full-corpus IR parity (1214 sources, byte-identical) and
"a foreign nominal is never treated as a local nominal" are hard gates for every
slice.

| Slice | Probe | Expected flip | State |
|---|---|---|---|
| S1 signature rail | `fn pick(o: Ordering) -> i64 { return 0; }` | ZOM4120 -> compiles (`--check` exit 0) | landed |
| S2 return position | `fn make() -> Ordering { return 0; }` | ZOM4120 -> ZOM4009 naming the imported type | landed |
| S3 call site | `pick(o)` with an imported argument | ZOM4120 -> ZOM4125 (capability drain at the call) | landed |
| S4 enum value construction | `let o: Ordering = Ordering::Less;` | internal compiler error -> ZOM4099 -> compiles (`--check` exit 0) | landed |
| S5 task handle as parameter | `fn take(task: Task<i64>) -> i64` | ZOM4120 -> ZOM4095 (concurrency unavailable) | landed |
| S6 foreign enum match | `match (o) { when Ordering::Less => ... }` over `core::ordering` | internal compiler error -> compiles and runs (`zomc run` exit 42) | landed |
| S7 foreign exhaustiveness | a match on a foreign enum that omits a variant | silently accepted (empty published list) -> nonexhaustive-match rejection | landed |

S5 is the fail-closed companion of S1: the imported-name rail would otherwise have
admitted `Task<i64>` as an ordinary nominal type in a parameter position, which
the i64-only task slice does not support. The task handle capability gate now runs
in parameter, return, and field positions alike, so the handle is declined as a
concurrency gap everywhere and never treated as a local nominal. The fixture
`04-expressions/task_handle_param_neg_80` pins that flip.

### 5.1 Runtime acceptance for enum values

The language has no enum-to-integer conversion, so a program can observe a variant
value only through a `match` arm. The closing evidence is therefore split:

- the **value** is pinned where it is produced: the signature-facts ztests assert
  the published discriminant for an implicit variant equals its zero-based source
  index (on a six-variant enum whose digest order provably differs) and that an
  explicit literal is preserved; the signature verifier rejects a tampered value
  and a tampered `explicitValue` flag;
- the **flow to native code** is pinned by three run cases that execute through
  `zomc run`:
  - `enum-explicit-match-consumer` - `enum Color { Red = 10, Green = 20,
    Blue = 30 }`, matching `Color::Green` returns 42; a pattern using the source
    index (1) instead of the written value (20) would fall through to the final
    arm and return 3.
  - `imported-enum-value-consumer` - constructs `Ordering::Less` from
    `core::ordering`, keeps the binding unread, and returns 42 through the
    trailing scalar local, mirroring the admitted `enum-value-consumer` shape.
  - `imported-enum-match-consumer` - constructs `Ordering::Equal` in the
    consuming module, passes it by value to a function whose parameter is the
    imported enum type, and matches it; the `Equal` arm returns 42, while a value
    that disagreed with the published patterns would fall through to the final
    arm and return 7.

The cross-module arm constants and the constructed value come from the same
published record, so these run cases prove flow and agreement rather than
independent recomputation; the absolute value is pinned by the producer and
verifier tests above.

Passing an enum-typed *owner local* as a call argument is still a capability gap
(ZOM4125): the by-value argument carrier admits closed nominal structs only. A
literal constructor argument (`classify(Ordering::Equal)`) is admitted, which is
what the run cases use.

Two adjacent gaps are outside this change and behave identically for local and
imported enums, so neither is a cross-module defect:

- a function whose *only* local is an unread enum binding is not claimed by any
  backend ladder (`no backend slice generates code for its shape yet`); the run
  fixtures therefore keep the admitted two-local shape;
- a match whose scrutinee is a local expression rather than a callable parameter
  drains as ZOM4099; the carriers match only parameter scrutinees.

Checker diagnostics now name a definition the way source spells it. The
projector used to print the compilation unit, the crate target name, and then
the canonical module path, which already repeats that target name, so a foreign
variant rendered as `core::core::core::ordering::Ordering::Greater`. The path is
now `core::ordering::Ordering::Greater`, and the conformance case
`08-adt/enum_imported_nonexhaustive_neg_25` pins it together with the
cross-module exhaustiveness rejection itself.

### 5.2 Landed increments

The S1-S3 and S5 change is the first three increments in
`docs/design/imported-declaration-types/`; S4, S6, and S7 are the fourth:

| Increment | Files | sha256 |
|---|---|---|
| `increment-1-signature-import-rail.patch` | `signature-facts.cc` | `36487eebfa3746657a902e296e08fa4e941ea07108b59b2a9ae6ca081c56b543` |
| `increment-2-borrow-view.patch` | + `borrow-interface.{h,cc}`, `compiler-session.cc` | `34b0119220d91964034f09663581df7cb200de337a12746516c0ca9173555f6c` |
| `increment-3-interface-rebuild.patch` | + `module-interface.cc` | `fd4a7d3d239e30c7067ed24f7d90dbe3d0758bdeb9d3c631c663ba1f18636064` |
| `increment-4-imported-enum-values.patch` | + `signature-facts.{h,cc}`, `body-checker.cc`, `marker-proof.cc`, `compiler-session.cc`, enum fixtures, `tests/CMakeLists.txt` | `2d3a584f9436232ee8d48afa178abb0da2802febb1c21e590c0a7316df881ab6` |

The increments are cumulative: increment 2 contains increment 1, increment 3
contains increment 2, and increment 4 contains increment 3. They are kept because
each one is the smallest state that flipped one wall, and because the wall
descriptors in sections 2 and 4.2 were measured at those exact states.

## 6. Probes

Package shape used by every probe: `Zom.toml` with `[package]` and one `[[bin]]`
whose `path` is `src/main.zom`; run `zomc compile --check --manifest-path
<pkg>/Zom.toml --package <pkg> --bin <pkg>`.

| Probe | Source |
|---|---|
| parameter | `import core::ordering::{Ordering};` + `fn pick(o: Ordering) -> i64 { return 0; }` + `fn entry() -> i64 { return 0; }` |
| return | same import + `fn make() -> Ordering { return 0; }` + `fn entry() -> i64 { return 0; }` |
| call | same import + `fn pick(o: Ordering) -> i64 { return 0; }` + `fn entry() -> i64 { let o: Ordering = Ordering::Less; return pick(o); }` |
| enum value | same import + `fn entry() -> i64 { let o: Ordering = Ordering::Less; return 0; }` |
| foreign enum match | same import + `fn classify(o: Ordering) -> i32 { match (o) { when Ordering::Less => return 41; when Ordering::Equal => return 42; when Ordering::Greater => return 7; } }` + `fn entry() -> i32 { return classify(Ordering::Equal); }`; `zomc run` must exit 42 |
| foreign exhaustiveness | the same match with the `Greater` arm removed; `--check` must report ZOM4022 naming the missing variant |
| explicit local discriminants | `enum Color { Red = 10, Green = 20, Blue = 30 }` + `fn classify(c: Color) -> i32 { match (c) { when Color::Red => return 1; when Color::Green => return 42; when Color::Blue => return 3; } }` + `fn entry() -> i32 { return classify(Color::Green); }`; `zomc run` must exit 42, not the source-index fall-through 3 |
| user module | `[lib]` crate `app`, `src/lib.zom` = `import app::child::{Kind};` + `fn pick(k: Kind) -> i64 { return 0; }`, `src/child.zom` = `module child;` + `export enum Kind { Small, Large }` |

The user-module probe is the regression fixture in
`CompilerSessionTest.ImportedTypeNameResolvesInCallableSignature`
(`tests/unittests/compiler/driver/session/compiler-session-test.cc`), with
`CompilerSessionTest.UnimportedTypeNameStaysUnresolvedInCallableSignature` as the
fail-closed companion: a name with no import still reports ZOM4120.
