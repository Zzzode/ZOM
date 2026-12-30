---
rfc: 67
title: Native Contracts And Formal Verification
type: language
status: DRAFT
author: ZOM Compiler Team
review-manager: rfc
required-owners: [task-router, rfc, lexer-parser, binder-checker, module-system, error-system, ir-backend, runtime-memory, tooling-lsp, spec-audit, verification]
approvers: []
created: 2026-12-22
updated: 2026-12-30
area: language
requires: [2, 4, 5, 6, 7, 10, 13, 17, 18, 21, 22, 23, 25, 28, 47, 48, 52, 53, 61, 62]
supersedes: []
superseded-by: []
discussion: TBD
decision: TBD
implementation: TBD
tracking-issue: TBD
---

# RFC 0067: Native Contracts And Formal Verification

## Summary

This RFC makes contracts, refinement types, proof obligations, ghost code, and
structured proofs first-class parts of ZOM rather than an external annotation
language or a separate verification tool. It defines one progressive
verification ladder (Level 0 through Level 4), five orthogonal semantic layers
(Ownership, Effect, Refinement, Contract, and Proof), a strict three-state
verdict (`proved`, `refuted`, `unknown`), an explicit trust-boundary ledger,
and an AI-native contract-integrity protocol built around specification
fingerprints, semantic contract diffs, external companion proof files,
anti-vacuity checks, and deterministic solver budgets.

The design reuses the existing verified pipeline instead of adding a parallel
one: RFC 0022's accepted flow-sensitive refinement design (implementation
still TBD; the checker currently publishes `PatternRefinementFact`) feeds the
Refinement layer, RFC 0006/Chapter 11 error-role facts feed dual-exit
postconditions, RFC 0007 and RFC 0013 ownership and loan facts feed a
prophecy encoding for exclusive mutable borrows, RFC 0017/0018/0028 query infrastructure provides a
SHA-256 red-green verification cache, RFC 0010/0048 stage verification and
ghost erasure immediately before `VerifiedExecutableMir`, RFC 0047 owns the
three failure rails and allocation framework under which this RFC allocates
the `ZOM5000-ZOM5999` diagnostic partition, and RFC 0053's LIR structural
verification is extended to justify safe bounds-check elimination. Reviewers are
asked to accept the language surface, the semantic contracts, the phase gates,
and the AI-native integrity rules in this draft.

## Motivation

ZOM already has several verified foundations:

- affine ownership, deterministic cleanup, non-lexical loans, and an ownership
  integration boundary (RFC 0007, RFC 0013, Chapter 14);
- checked `raises` effects, error-union roles, `?!`, `!!`, and forced checked
  casts (RFC 0006, Chapter 11);
- an accepted design for flow-sensitive effective types and null refinement
  (RFC 0022, implementation TBD; current checked facts contain
  `PatternRefinementFact`);
- verified HIR, Built MIR, ownership evidence, executable MIR, and LIR
  structural verification (RFC 0010, RFC 0048, RFC 0053);
- a demand-driven query database with red-green validation and semantic
  backdating (RFC 0017, RFC 0018, RFC 0028);
- a canonical diagnostic-fact architecture with separate compiler-incident and
  operational-failure rails (RFC 0047); and
- IDE semantic snapshots and an LSP boundary (RFC 0023).

What is missing is a single way to state and prove behavioral claims about
ZOM code. Today a library author can express that a value is initialized,
borrowed exclusively, or converted by a checked cast, but cannot state that a
function's result is in range, that a loop preserves a relation, that an
interface implementation respects its behavioral contract, or that an index is
safe before lowering removes its runtime check. Ad-hoc comments or external
proof scripts drift from the code, cannot be checked incrementally, and are not
visible to the query database or the IDE.

The missing capability also creates a new class of risk for AI-assisted
development. An agent can trivially weaken an `ensures` clause, strengthen a
`requires` clause, delete a `total` qualifier, or insert `admit`/`unsafe`/`extern`
to make a proof succeed. A verifier without a contract lock, vacuity check,
pattern-shadowing check, and explicit assumption ledger can therefore certify a
program whose contract no longer says what its callers rely on. At the same
time, an agent repairing a failed proof needs a deterministic, machine-readable
result: which obligation failed, the minimal relevant context, a ZOM literal
counterexample, a reproduction test, where solver effort went, and a bounded
repair suggestion. Wall-clock timeouts and unstructured solver logs make that
loop non-deterministic and expensive.

A second, more subtle risk is architectural: a verification feature bolted onto
the compiler as a separate frontend or a separate specification language would
duplicate parsing, type checking, name resolution, ownership, and error
semantics. It would become a second source of truth that disagrees with the
executable language, and it would force users to maintain two languages. ZOM
therefore needs one language, one lexer/parser/AST pipeline, one set of
semantic facts, and one verified lowering path; verification must be an
optional layer over the existing pipeline, not a fork of it.

## Goals

- Provide single-language ergonomics: contracts, refinement types, loop
  annotations, ghost declarations, specification functions, proof functions,
  and proof blocks use ZOM identifiers, types, expressions, and declarations.
  There is no separate specification language and no bilingual source split.
- Define a progressive verification ladder from Level 0 to Level 4:
  - Level 0: ordinary ZOM code with no verification annotations and no
    verification overhead.
  - Level 1: executable runtime assertions plus deterministic Property/Fuzz
    oracles.
  - Level 2: automatic satisfiability-modulo-theories (SMT) verification with
    zero handwritten proof scripts by default; contracts, refinement types,
    loop invariants, and termination measures are lowered to verification
    conditions (VCs).
  - Level 3: structured proofs using `spec fn`, `proof fn`, `ghost`, `reveal`,
    `admit`, `prove(...) by { ... }`, and inline `#[trigger]` annotations, with
    opacity control and local proof isolation.
  - Level 4: on-demand Lean 4 proof-kernel export/checking or backend
    equivalence verification.
- Define five orthogonal semantic layers (Ownership, Effect, Refinement,
  Contract, Proof) with independent facts, revisions, verifiers, and failure
  mappings so that no layer re-derives another layer's decisions.
- Keep verdicts strictly three-state: `proved`, `refuted`, or `unknown`. Never
  report `unknown` as `proved`, never hide an unproved obligation behind a
  warning, and never fabricate a counterexample.
- State the trust boundary honestly: MIR-level verification is not proof of
  LLVM machine code, the linker, or the runtime. Source assumptions (`admit`,
  `#[verify(assume)]`, `unsafe`, `extern`) and trusted-computing-base entries
  (solver backend, compiler translation, backend, runtime, operating system,
  hardware, and optional Level 4 kernel) are recorded separately in a
  deterministic manifest. This is the explicit trusted computing base (TCB)
  boundary.
- Make AI-native integrity a first-class requirement: canonical
  `spec_fingerprint` values, `zomc verify --lock-contracts` with trusted
  baseline and trusted migration-approval records, semantic
  `zomc contract-diff <base>..<head>`, external `.proof.zom` companion files,
  vacuity detection (`ZOM5101`), contract-match shadowing rejection, a
  zero-implicit-axiom ledger (`verify-manifest.json`), `--deny-admit`, a
  structured JSON repair protocol, LSP exposure, and deterministic `--rlimit`
  step budgets instead of wall-clock timeouts.
- Integrate with the existing architecture: QueryDB red-green SHA-256 caching,
  a fail-closed capability lease and ghost-erasure stage between ownership and
  `VerifiedExecutableMir`, prophecy encoding over exclusive mutable loans,
  dual-exit `raises` postconditions, the current RFC 0022
  `PatternRefinementFact` plus its planned `CheckedFlowRefinementFact`
  integration, and the RFC 0047 diagnostic partition `ZOM5000-ZOM5999`.
- Define a four-phase, ROI-gated rollout (Phase 0 through Phase 3) that can
  stop at any phase boundary without leaving a compatibility shim.

## Non-Goals

- This RFC does not add dependent types, GADTs, general value-parameterized
  type aliases, or a user-extensible proof kernel inside ZOM. The grammar
  reserves the const-generic range alias
  `Bounded<const LO: i32, const HI: i32>` only as a fail-closed placeholder
  gated on the ZOM const-generic prerequisite slice (`ZOM5506`).
- It does not define or verify LLVM IR, machine code, the linker, the runtime,
  or the operating system. Those remain explicit trust-boundary assumptions
  unless a later Level 4 backend-equivalence check proves a specific hop.
- It does not replace the ownership/borrow checker, type checker, error-effect
  checker, or diagnostics architecture. Those layers remain authoritative; this
  RFC consumes their verified facts.
- It does not add runtime storage for contracts, ghost code, specification
  functions, or proof functions. Those constructs are erased before
  `VerifiedExecutableMir`; explicit Level 1 runtime assertions execute, and an
  executable entry guard synthesized at an unproved/unguarded entry edge for a
  runtime-guardable precondition or refinement executes at that boundary as
  ordinary executable code (never as erased annotation storage).
- It does not change ZOM's existing ownership, borrow, move, `raises`, or
  visibility semantics. Contracts observe those semantics; they do not redefine
  them.
- It does not change executable integer arithmetic. RFC 0021's LIR/LLVM
  contract defines ordinary executable `+`, `-`, and `*` as modular operations
  unless the executable MIR contains an explicit checked operation and
  control-flow edge; division, remainder, shifts, and conversions already carry
  explicit guards. Verification adds a mathematical `Int`/`BitVec` model and
  new no-overflow proof obligations over that unchanged runtime semantics. A
  language-wide overflow-panic rule would be a separate specification change,
  not part of this RFC.
- It does not make floating-point SMT reasoning complete. Contracts over
  `f32`/`f64` are admitted only through the explicitly defined bit-level model;
  unsupported shapes report `unknown_incomplete`.
- It does not define concurrent task contracts, data-race proofs, or a memory
  model for concurrency. RFC 0061/0062 own that architecture; this RFC is
  sequential by default and composes with concurrency facts only after those
  facts exist.
- It does not require a specific external solver or Lean 4 installation for
  Level 0-3 compilation. External solvers and kernels are provisioned
  operational dependencies behind closed adapters.
- It does not introduce versioned internal schemas, compatibility aliases, or
  dual code paths. The JSON protocol, lock file, manifest, and canonical VC
  encodings are unversioned contracts of the current compiler.

## Prior Art

### Flux

Flux adds refinement types to Rust through attributes and a liquid/refinement
type checker backed by an SMT solver. Index and length refinements let the
compiler check bounds and preconditions while keeping the underlying Rust
language and runtime representation.

- Borrow: refinement types as a lightweight, gradual layer over an existing
  language; SMT-first checking without proof scripts for common arithmetic and
  array properties; refinement predicates tied to a carrier type and erased at
  runtime.
- Avoid: a purely attribute-driven surface that hides contracts in annotations
  and cannot express cross-function behavioral contracts cleanly; a separate
  per-crate refinement dialect; trusting unchecked external specs.
- Relevance: informs the Refinement layer, refinement alias/parameter syntax,
  bounds-check obligations, and the default Level 2 SMT experience.
- References: <https://github.com/flux-rs/flux>,
  <https://flux-rs.github.io/flux/>.

### Dafny

Dafny is a verification-aware language with native `requires`, `ensures`,
`invariant`, `decreases`, `old`, ghost values, specification functions,
opacity/reveal, and a compiler that erases ghost code from executable targets.

- Borrow: one language for executable and specification code; explicit
  termination measures; ghost erasure; modular function contracts; opacity and
  reveal for specification functions; vacuity and well-formedness checks.
- Avoid: coupling the language to a single solver's behavior without an honest
  unknown state; annotation-heavy proof styles that become mandatory for simple
  code; a specification surface that is not aware of native ownership/borrow.
- Relevance: informs the Contract layer, loop and termination obligations,
  ghost erasure, and the Level 0-3 ladder.
- References: <https://dafny.org/>, <https://github.com/dafny-lang/dafny>.

### Verus

Verus verifies Rust code using explicit `spec`, `proof`, and exec modes,
`requires`, `ensures`, `invariant`, `decreases`, `old`, `forall`, `exists`,
`reveal`, proof assertion blocks, and a deterministic solver resource limit
(`--rlimit`).

- Borrow: strict exec/spec/proof mode separation and non-interference;
  structured proof blocks; `reveal` for opaque specification functions;
  deterministic solver resource budgets; machine-readable verification results
  for repair loops; ghost/proof erasure.
- Avoid: macro/attribute layering that leaks solver-specific encodings into
  user syntax; admitting `admit`/`assume` without a ledger or deny flag;
  reporting an unknown result as success.
- Relevance: informs the three-mode model, proof assertion blocks, `--rlimit`,
  structured repair output, and the assumption ledger.
- References: <https://github.com/verus-lang/verus>.

### Creusot

Creusot translates Rust MIR into Why3 goals with ownership-aware contracts,
prophecy variables for exclusive mutable borrows (`&mut` current/final values),
model/view functions, and trusted declarations.

- Borrow: verification at the verified MIR boundary rather than on surface
  syntax; prophecy encoding that relates the entry value and final value of an
  exclusive mutable borrow without manual heap-frame annotations; behavioral
  `view`/model functions for abstract types; explicit trusted boundaries.
- Avoid: requiring an external proof assistant as the only way to discharge
  ordinary obligations; a specification surface that is hard to map back to
  user-facing diagnostics; hidden trust assumptions.
- Relevance: informs Ownership-layer prophecy integration, interface `view`
  contracts, and the MIR-level verification stage.
- References: <https://github.com/creusot-rs/creusot>.

### Anthropic Rattle

Anthropic Rattle is a research-preview, Rust-like dependently typed language
whose contracts are written in the in-tree AnTT proof assistant. The primary
project materials distinguish three layers that this RFC keeps separate:

- the **source and proof-assistant layer**, where contracts are expressed in
  AnTT and checked by its type/proof checker;
- the **compiler formal-semantics layer**, where the compiler defines formal
  semantics on MIR and lifts source contracts into proof obligations over that
  MIR, so the verification boundary is the compiler IR rather than only the
  surface syntax; and
- the **verified-backend and agent layer**, where verified backends carry
  proofs down to an executable through a formal x86 and Linux process model,
  the public threat model lists the trusted base and holes (including the
  trusted surface-to-MIR frontend and the gap between the machine model and
  real hardware), and repository materials include agent-oriented skills for
  writing and maintaining proofs.

The MIR semantics, the AnTT proof assistant, and the agent workflow are not one
monolithic guarantee: the threat model's trusted frontend and machine-model
boundaries remain explicit.

- Borrow: contracts attached to a systems language with verified lowering
  obligations; proof-backed bounds-check elimination where a caller-proved
  index contract removes a runtime check; an explicit, public trusted-computing-
  base ledger instead of an implicit claim of full-stack proof; contracts and
  proof guidance treated as artifacts that an AI model can inspect and repair.
- Avoid: leaving the trusted frontend boundary implicit, conflating the
  proof-assistant layer with machine-code verification, or claiming machine
  code is verified when proofs end at a model; requiring all proofs to pass
  through one monolithic self-hosted kernel; adopting a full dependent type
  system or separate proof language where a progressive ladder and optional
  export suffice.
- Relevance: informs the honest MIR-versus-machine-code trust boundary, the
  proof-backed bounds-check elimination rule, the enumerated assumption
  manifest, and the AI-native repair workflow.
- Primary source: <https://github.com/anthropics/rattle>.

### Aeneas

Aeneas translates Rust programs into a functional model in Lean 4 so
verification tools can prove properties over a pure representation while
preserving the operational behavior of the source program.

- Borrow: functional translation of ownership-bearing programs into a pure
  Lean 4 model; explicit handling of borrowing and mutation through functional
  state and prophecy-style inputs and outputs; a small kernel-checked target
  with minimal axioms.
- Avoid: treating translation as automatic proof without checking the
  translated semantics against the source; hiding a trusted translation step
  or assuming all Rust shapes are modeled; requiring functional translation
  for ordinary Level 0-3 compilation.
- Relevance: informs Level 4 Lean 4 export and the RFC 0071 Layer 5 core
  calculus for Copy and Linear ownership, non-lexical borrowing, and drop
  behavior.
- References: <https://github.com/AeneasVerif/aeneas>.

### RustBelt And Iris

RustBelt uses the Iris separation logic framework to mechanize a soundness
proof of Rust's ownership, borrowing, and concurrency rules over an
operational semantics.

- Borrow: separation-logic invariants for ownership and lifetimes; explicit
  treatment of aliasing and shared mutable state through disjointness and
  lifetime tokens; a clear boundary between the trusted proof assistant kernel
  and the modeled language.
- Avoid: a monolithic full-language proof when a progressive ladder and
  translation validation provide adequate practical assurance; implicit trust
  assumptions about the implementation not reflected in the manifest.
- Relevance: informs the ownership and borrowing soundness obligations in the
  RFC 0071 Layer 5 calculus and its bridge to runtime Layers 1 and 2.
- References: <https://plv.mpi-sws.org/rustbelt/>, <https://iris-project.org/>.

### Tree Borrows

Tree Borrows is an aliasing model implemented in Miri that tracks per-location
borrow permissions as a tree and updates permissions on reference creation,
reborrow, and access to detect undefined behavior.

- Borrow: an operational aliasing model with explicit permission states and
  access rules; differential checking of optimized code against an interpreter
  carrying the aliasing state; clear reporting of aliasing violations.
- Avoid: applying Rust-specific permission rules to ZOM without documenting
  the mapping; treating the interpreter as a proof of the optimizer or
  lowering pipeline.
- Relevance: informs the RFC 0071 Layer 3b operational MIR reference
  interpreter and the Layer 5 borrow model.
- References: <https://github.com/rust-lang/miri>,
  <https://plv.mpi-sws.org/rustbelt/stacked-borrows/>.

### Checkable SMT Proof Certificates (Alethe And Carcara)

Alethe is a proof format for SMT solvers, and Carcara is an independent proof
checker that validates Alethe proofs and can produce checkable certificates
for solver answers.

- Borrow: independently checkable certificates for solver results; explicit
  proof goal, axiom, and rule checking decoupled from the solver; certificate
  identity bound to the proof goal or verification condition digest so a
  certificate cannot authorize another obligation.
- Avoid: treating an unchecked solver answer as a certificate; accepting a
  certificate whose axiom set, import list, goal digest, or checker identity
  differs; silently downgrading a certificate failure to an ordinary solver
  result.
- Relevance: informs `certificate_status: "checked"` for solver answers that
  authorize bounds-check elimination, the certificate record fields, and the
  RFC 0071 Layer 5 Alethe/Carcara certificate path.
- References: <https://verit.loria.fr/documentation/alethe-spec.pdf>,
  <https://github.com/ufmg-smite/carcara>.

## Guide-Level Explanation

### Level 0: Ordinary ZOM Code

Existing ZOM code is Level 0 by default. No annotations, no extra runtime
storage, and no verification obligations are added:

```zom
fn add(a: i32, b: i32) -> i32 {
    return a + b;
}
```

The compiler continues to enforce types, ownership, borrows, `raises` effects,
and the existing explicit arithmetic guards. Ordinary `+`, `-`, and `*` remain
modular at runtime per RFC 0021; no verification obligation is added to Level 0
code. Level 0 code can coexist with verified declarations in the same module,
but a Level 0 caller of a contract-bearing callee is still an entry edge that
must prove, guard, or reject the callee's precondition (see the entry-edge
rules below).

### Level 1: Runtime Assertions And Property/Fuzz Oracles

An explicit runtime assertion checks a condition when execution reaches it:

```zom
fn checked_index(xs: [i32; 4], i: i32) -> i32 {
    assert(0 <= i && i < xs.length);
    return xs[i];
}
```

The fixed-array carrier `[i32; 4]` is intentional. Its `length` is a static
`i32` constant already recognized by HIR (`lowerStaticLength`), while dynamic
`T[]` arrays are not an admitted executable carrier in Phase 0 or Phase 1.
Runtime bounds-check lowering for fixed-array indexing is an explicit Phase 0
prerequisite for executing this example; until that prerequisite lands, Level 1
oracle tests use scalar `i32`/`bool` carriers and `assert` checks on arithmetic
and division. Dynamic-array indexing and length checks are a separately gated
prerequisite and never silently assumed by a verification example.

`assert(cond);` and `assert(cond, "message");` are executable runtime checks
with an optional message. If the condition is false, execution takes the
existing panic boundary; they never invoke the SMT solver, remain in the
binary, and do not create a static proof obligation. Static proof assertions
use the separate `prove(P);` / `prove(P) by { ... }` statement, which is erased
in every context. The `#[verify(property)]` and
`#[verify(fuzz)]` attributes mark executable oracle functions that
`zomc verify` drives deterministically. Both forms return `bool` over
generated scalar inputs; `zomc verify --seed=<n> --fuzz-iterations=<n>`
supplies the deterministic seed and iteration budget. Level 1 oracles test
Level 0 executable implementations; they do not call Level 2 contract-bearing
functions, so Phase 0 has no dependency on SMT verification. A passing oracle
is sampling evidence, never a static proof. Failures report the input witness
and a reproduction test. Level 1 invokes no SMT solver and its manifest
records `solver: null`.

### Level 2: Automatic SMT Verification

A function may state preconditions, postconditions, loop invariants, and a
termination measure:

```zom
fn clamp(value: i32, low: i32, high: i32) -> i32
    requires { low <= high }
    ensures (res) { low <= res, res <= high }
    ensures (res) { res == low || res == high || res == value }
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}
```

No proof script is written. The verifier lowers the implementation body and
contract to VCs and asks the SMT backend. Contract arithmetic is mathematical
integer arithmetic; executable arithmetic keeps its RFC 0021 modular semantics,
and the verifier emits no-overflow proof obligations where an exact `Int`
relation is claimed and machine-safety obligations for guarded operations.

### Level 2 Refinement Types

A lightweight refinement alias names a carrier type plus a predicate over the
distinguished binder `it`:

```zom
alias NonZeroUsize = usize where { it != 0 };
alias Percent = i32 where { 0 <= it && it <= 100 };
alias NonEmptyVec<T> = T[] where { it.len() > 0 };

fn make_nonzero(x: usize) -> NonZeroUsize
    requires { x != 0 }
{
    return x;
}

fn widen(x: NonZeroUsize) -> usize {
    return x;
}

fn bounded_ratio(high: i32, value: i32 where { 0 <= value && value <= high })
    -> i32
{
    return value;
}
```

`NonZeroUsize` erases to `usize` at runtime. Constructing it from `usize`
requires a proof of `x != 0`; coercing it to `usize` is always safe. Alias
refinement predicates bind the refined value through `it`; parameter
refinements `p: T where { P }` bind the parameter name `p` directly and may
refer to earlier parameters (for example `bounded_ratio`'s `value` refers to
`high`), and they do not require or admit `it` (`ZOM5507
ParameterRefinementBinderInvalid`). Once the RFC 0022 implementation slice
lands, flow-sensitive narrowing is planned to establish refinement facts on a
branch such as `if (x != 0) { ... }`; the current checker publishes only
`PatternRefinementFact`, not the planned `CheckedFlowRefinementFact`. The
grammar reserves the const-generic range alias
`alias Bounded<const LO: i32, const HI: i32> = i32 where { LO <= it && it <= HI };`;
it is gated on the ZOM const-generic prerequisite slice and fails closed with
`ZOM5506 ConstGenericRefinementUnsupported` until that slice is open. Phase 0
also aligns the existing type spellings `bigint`, `isize`, and `usize` with
`predefinedType` in `ZomParser.g4` and Chapters 02/03/17 so all three parse as
predefined types in every grammar artifact.

### Level 2 Loops And Termination

```zom
total fn sum_to(n: i32) -> i32
    requires { 0 <= n && n <= 1000 }
    ensures (res) { res == n * (n + 1) / 2 }
    decreases { n }
{
    mut i: i32 = 0;
    mut total: i32 = 0;
    while (i <= n)
        invariant { 0 <= i && i <= n + 1 }
        invariant { total == i * (i - 1) / 2 }
        decreases { n - i + 1 }
    {
        total = total + i;
        i = i + 1;
    }
    return total;
}
```

The loop invariant holds on entry, is preserved by each iteration, and holds
on natural exit and at every `break`; a `break` does not imply the negated loop
condition. `decreases` is a well-founded non-negative measure that strictly
decreases on each backedge. A `total fn` requires termination evidence for
every loop and recursive call. The loop condition and clause expressions are
pure (no exec mutation or effectful call) in a verified loop; they may call
`spec fn` and spec-promotable `pure total fn` definitions.

A `pure total fn` whose body lies in the pure spec-expressible subset is
automatically callable from `requires`, `ensures`, `invariant`, `decreases`,
`where`, `spec fn`, and `prove` expressions without writing a duplicate
`spec fn`; the body is lifted to the exact `Int` domain with explicit safety
boundaries and is transparent in its defining module (cross-module callers
need `reveal(...)`, or the declaration may carry `#[verify(opaque)]` to force
opacity even at home). Ordinary `fn`, non-`total` `pure fn`, and functions
whose bodies use non-spec constructs remain non-callable from spec/proof
contexts:

```zom
pure total fn clamp_exact(value: i32, low: i32, high: i32) -> i32
    requires { low <= high }
    ensures (res) { low <= res && res <= high }
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

fn clamp_twice(value: i32, low: i32, high: i32) -> i32
    requires { low <= high }
    ensures (res) { res == clamp_exact(value, low, high) }
{
    return clamp_exact(clamp_exact(value, low, high), low, high);
}
```

### Level 3: Structured Proofs, Ghost Code, And Opacity

```zom
// file: src/other.zom
module other;

export spec fn abs(x: bigint) -> bigint {
    if (x < 0) {
        return -x;
    }
    return x;
}
```

```zom
// file: src/proof.zom
module proof;

import demo::other as other;

proof fn lemma_abs_nonnegative(x: bigint)
    ensures { other::abs(x) >= 0 }
{
    prove(other::abs(x) >= 0) by {
        reveal(other::abs);
    }
}
```

The two blocks are separate importable module files in one package; the second
file imports the first module and reveals its cross-module opaque `spec fn`.
`spec fn` is erased at runtime and is transparent inside its defining module.
Across modules it is opaque by default: a caller may use its declared
contracts, but must write `reveal(other::abs)` in a proof block to unfold its
body; revealing a same-module transparent function emits `ZOM5404
RevealTargetNotOpaque`. `proof fn` and `ghost` declarations are erased at
runtime. `prove(P) by { ... }` is a locally isolated proof block; `prove(P);`
and `prove(P) by { ... }` discharge a static obligation, are erased in every
context, and have zero runtime cost. `assert(cond);` is always a runtime
assertion and is rejected inside proof contexts with `ZOM5013
RuntimeAssertInProofContext`. `admit;` is an explicit proof escape that is
legal only inside a `ProofBlock` (including the closed proof-block scope of a
`.proof.zom` `proof for` body), recorded in the verification manifest, and
rejected by `--deny-admit`.

### Level 3 Interface Contracts

```zom
interface BoundedStack {
    spec fn view(this) -> core::spec::Seq<i32>;

    mutating fn push(this, value: i32)
        requires { this.view().len() < 1024 }
        ensures { this.view() == old(this.view()).push(value) };
}

struct FixedStack {
    length: i32,
    last: i32,
    ghost let items: core::spec::Seq<i32>;
    invariant {
        0 <= this.length && this.length <= 1024,
        this.items.len() == this.length
    }
}

impl BoundedStack for FixedStack {
    spec fn view(this) -> core::spec::Seq<i32> {
        return this.items;
    }

    mutating fn push(this, value: i32)
        requires { this.view().len() < 1024 }
        ensures { this.view() == old(this.view()).push(value) }
    {
        this.length = this.length + 1;
        this.last = value;
        ghost {
            this.items = this.items.push(value);
        }
    }
}
```

The abstract model `view` returns the ghost `core::spec::Seq<i32>` model, and
the complete `FixedStack` implementation supplies a verifiable `view` body
plus a `push` body that preserves the struct invariant; aggregate construction
establishes the invariant at the construction point, and the ghost field
`items` is updated only in proof/ghost context. An implementation may weaken `requires` (contravariance:
accept every caller the interface accepts) and must strengthen `ensures`
(covariance: promise at least what the interface promises). Generic and `dyn`
callers verify against the interface contract; each concrete implementation is
verified against the same interface contract, and the interface's abstract
frame is checked against every reachable implementation's concrete write set.

### Level 4: Lean 4 Kernel Export Or Backend Equivalence

Level 4 is on demand:

```text
zomc verify --only=crate::sort::insertion_sort --kernel=lean4
zomc verify --only=crate::sort::insertion_sort --backend-equivalence
```

`--kernel=lean4` exports the canonical VC and proof script to a Lean 4 module
and, when a configured Lean 4 toolchain is present, asks the Lean kernel to
check it. `--backend-equivalence` asks a translation-validation layer defined
by a separate follow-up RFC to prove that the admitted MIR-to-LIR/backend
lowering preserves the verified contract semantics for the selected functions. Neither mode is
required for Level 0-3 compilation, and neither mode silently downgrades a
rejected proof to `proved`.

### AI-Native Workflow

```text
zomc verify --only=crate::buffer::copy_into --format=json --rlimit=200000
zomc verify --lock-contracts --lock-base=origin/develop
zomc contract-diff origin/develop..HEAD --format=json
zomc verify --deny-admit
```

`zomc verify --format=json` emits one deterministic JSON envelope containing
per-symbol status, minimal context, kind-appropriate refutation evidence,
solver hotspots, and repair suggestions; with no `--only`, it emits one report
entry per selected symbol. `zomc verify --lock-contracts` validates the
candidate source against the trusted baseline lock selected by `--lock-base`
and the trusted approval records selected by `--approval-base` (never against
a lock or approval file the candidate itself rewrote) and fails with
`ZOM5301` if the baseline lock is missing without an initial-lock approval;
changing a locked contract, weakening an `ensures` clause, tightening a
`requires` clause, removing `total`, or adding `admit`, `unsafe`, or `extern`
is rejected unless the exact old/new fingerprints and an allowed classification
are recorded by a trusted approval record outside the candidate tree. Only
`--update-contract-lock` creates or rewrites the lock after checks, and its
output is compared with the deterministic migration from the baseline lock.
`zomc contract-diff` classifies each changed contract as `UNCHANGED`,
`STRENGTHENED`, `WEAKENED`, or `UNKNOWN` using SMT implication over shared
trusted domains and caller-allowed success/residual domains.
`verify-manifest.json` enumerates every source assumption with a stable
`assumption_id` and canonical resolved proposition, and separately records the
solver and other trusted-computing-base entries; `--deny-admit` rejects proof
escapes.

## Reference-Level Design

### Principles And Ladder Contract

ZOM adopts five normative principles:

1. **Single-language ergonomics.** Every verification construct is ZOM syntax
   parsed by the single lexer/parser and bound by the single binder. There is
   no parallel specification file format, no bilingual code/spec split, and no
   duplicated expression grammar. External `.proof.zom` companion files are
   still ZOM syntax parsed by the same parser.
2. **Progressive verification ladder.** Verification level is a property of
   each declaration or package, not a separate language mode. Level 0 adds no
   obligations. Level 1 executes assertions and deterministic property/fuzz
   oracles. Level 2 adds automatic SMT verification with no handwritten proof
   script. Level 3 adds structured proofs, ghost code, opacity/reveal, and
   local proof blocks. Level 4 adds on-demand Lean 4 kernel export or backend
   equivalence checking. A package may contain declarations at different
   levels; an obligation at a higher level never silently weakens a lower
   level's existing checks.
3. **Five orthogonal layers.** Ownership, Effect, Refinement, Contract, and
   Proof each own a distinct fact family, canonical encoding, revision,
   verifier, and failure mapping. Layers compose only through verified facts:
   the Contract layer consumes Ownership and Effect facts; the Proof layer
   consumes Contract and Refinement facts; no layer reconstructs another
   layer's decision from syntax or names.
4. **Strict three-state verdict and honest trust boundary.** Every obligation
   is `proved`, `refuted`, or `unknown`. JSON refines `unknown` into
   `unknown_timeout` (deterministic solver step budget exhausted) and
   `unknown_incomplete` (unsupported encoding, unrevealed opacity, or missing
   premise). MIR-level verification is not LLVM machine-code verification.
   Assumptions are explicit in `verify-manifest.json`; Level 4 checks are
   optional and are recorded when used.
5. **AI-native first citizen.** Contract fingerprints, contract locks,
   semantic contract diffs, companion proof files, vacuity and shadowing
   checks, the assumption ledger, deterministic `--rlimit`, and the structured
   JSON/LSP repair protocol are normative parts of the design, not add-ons.

The five layers are orthogonal in ownership of facts, revisions, and failure
mappings:

| Layer | Authoritative facts and owner | Verifier and consumers |
|---|---|---|
| Ownership | RFC 0007/0013 `VerifiedOwnershipEventOverlay`, `facts::VerifiedOwnershipInputs`, `CheckedMir`, loan/region/resource facts | RFC 0007 verifiers; `ContractVerifier` consumes facts for prophecy and drop-aware VCs |
| Effect | RFC 0006/Chapter 11 `ErrorUnionShapeFact`, `raises` effects, unsafe/extern/mode facts | Checker/IR effect verifiers; `ContractVerifier` maps success and residual exits |
| Refinement | Current `PatternRefinementFact`; RFC 0022's planned `CheckedFlowRefinementFact` (not yet implemented) plus refinement alias/parameter facts | Flow verifier and `ContractVerifier` refinement obligations; HIR/MIR lineage, gated on the RFC 0022 flow-fact slice landing |
| Contract | `VerifiedContractFacts`: `requires`, `ensures`, `ensures raises`, invariants, `decreases`, `total`, interface contracts | `ContractVerifier` VC generator and independent contract verifier; lock/diff tools |
| Proof | Proof facts for `spec fn`/spec-promoted `pure total fn` opacity, `proof fn`, ghost, `prove ... by`, inline `#[trigger]` annotations, `reveal`, `admit` | Proof checker and `GhostEraser`; manifest and `--deny-admit` |

RFC 0022 is ACCEPTED with `implementation: TBD`. Its planned
`CheckedFlowRefinementFact` map is not present in the compiler; only
`PatternRefinementFact` exists in `compiler/checker/inference/checked-facts.h`.
The Refinement layer therefore consumes the RFC 0022 flow facts only after the
RFC 0022 implementation slice that replaces `PatternRefinementFact` lands; until
then, refinement alias/parameter obligations use the current checker facts and
ordinary path conditions rather than claiming a nonexistent flow-refinement
fact.

### Soft Keywords And Lexical Disambiguation

All of the following are contextual soft keywords and remain `IDENTIFIER`
tokens in `docs/spec/ZomLexer.g4`; no hard keyword is reserved:

```text
requires  ensures  invariant  decreases  spec  proof  ghost
pure      total    admit      reveal     old   forall exists
prove     final
```

`trigger` is not a keyword: `#[trigger]` and `#[trigger(...)]` are reserved
verification attribute names recognized by the attribute grammar inside a
quantifier body. `by` is a context-only connector recognized solely between
`prove(...)` and its proof block. `require` is the existing reserved lexical
keyword `REQUIRE` (`ZomParser.g4:1298`, admitted as a `pathSegment`); it is
not used by `moduleDeclaration` (`ZomParser.g4:725-732`), is never a soft
keyword, and `requires` is a distinct identifier. `requires` lexes as
`IDENTIFIER` because keyword matching is exact-token and `require` does not
match the longer spelling. `mut`, `this`,
`mutating`, `assert`, and `raises` are already hard keywords (`MUT`, `THIS`,
`MUTATING`, `ASSERT`, `RAISES`). `final` is a soft keyword and never conflicts
with the hard bitwise XOR token `^`. The parser recognizes each soft keyword
only in its grammatical position through predicate-first checks of the form
`{ la1IsContractSoftKeyword(this, "requires") }?` or a checked identifier
terminal. The hand-written parser uses the same predicate-first discipline as
the existing `where`, `unsafe`, `impl`, `dyn`, and `use` soft keywords: the
predicate inspects `LT(1)` (and only the bounded lookahead it names) before
consuming a token, so a false result drives LL prediction-level fallback
without poisoning the decision. Every new predicate is a mutually exclusive
predicate: when it returns false, the ordinary expression/statement/declaration
alternative is selected and the token is never reclassified. No predicate
performs semantic resolution; resolution-dependent checks happen in the binder
or checker. In particular, an assignment or field-write statement inside a
`ProofBlock` is parsed uniformly as `ExpressionStatement` (an ordinary
assignment expression); the binder/checker resolves the target from the symbol
table, classifying a ghost-local write as `GhostAssignment`, a declared ghost
field write on a proof-visible receiver as `GhostFieldWrite`, and any
executable target as an illegal executable write (`ZOM5403`). There is no
separate ghost-assignment grammar alternative and no LL(2) conflict with
`ExpressionStatement`.

Every contract clause and loop clause uses a braced `ContractBlock`
(`'{' ContractExpression (',' ContractExpression)* ','? '}'`). Because the
opening `{` is required immediately after the clause keyword, clause
disambiguation is LL(2) and never scans balanced braces or parentheses:
`IDENTIFIER` `requires`/`decreases`/`invariant` followed by `{`, or `ensures`
followed by `{`, `(`, or the hard keyword `RAISES`, selects the clause; any
other following token leaves the spelling an ordinary identifier. No balanced-brace lookahead predicate
exists anywhere in the grammar.

Lookahead rules:

- **Callable qualifier chains.** After `ModifierList`, callable qualifiers are
  recognized one at a time with LL(2): an `IDENTIFIER` spelled `pure`, `total`,
  `spec`, or `proof` is a qualifier only when the next token is the hard keyword
  `FN` or another qualifier spelling; otherwise it is an ordinary identifier
  and parsing restores the ordinary statement/declaration alternative. The loop
  repeats at most four times and then requires the hard keyword `FN`. A user
  identifier named `spec`, `pure`, `total`, or `proof` followed by `(`, an
  operator, or any token other than `FN` or a qualifier spelling is never
  treated as a qualifier. The run is validated for duplicates and conflicts:
  `spec` and `proof` are mutually exclusive and cannot combine with
  `pure`/`total`; `pure`/`total` require an exec `fn`; repeated qualifiers are
  rejected. `ghost` declarations are recognized by LL(2)
  when followed by `let`/`mut`/`const` in module-item, class/struct/error member,
  impl-member, or proof statement position, and a ghost block by `ghost`
  followed by `{` in statement or proof position. A bare ghost declaration is
  not an ordinary block `Declaration`; in exec code it is admitted only inside
  `ghost { ... }` (`GhostBlock`), and a bare `proof { ... }` outside proof mode
  is rejected with `ZOM5406`. At companion-file start, `proof` followed
  by the hard keyword `for` (LL(2)) selects the `proof for` header, whose next
  token starts a structured `CompanionTarget` (never a string literal).
  `mutating` is a hard modifier in `ModifierList`, not a soft qualifier, and is
  required on a method that writes storage through `this` (`ZOM4126`);
  qualifiers therefore follow the modifier list as
  `ModifierList CallableQualifier* 'fn'`. After the signature, a `proof`
  qualifier requires the body to be a `ProofBlock`; a `spec` qualifier requires
  the body to be a `BlockStatement` parsed in spec mode and restricted to pure
  spec constructs; an exec `fn` uses `BlockStatement` or `;`. `admit`,
  `reveal`, and ghost assignments are derivable only from `ProofStatement`,
  never from a `BlockStatement`. A `pure total fn` whose body lies in the pure
  spec-expressible subset is spec-promotable and callable from spec/proof
  contexts as defined in the function-contract section; its body is unfolded
  like a `spec fn` (same module transparent, cross-module opaque unless
  `reveal`ed, or `#[verify(opaque)]`).
- **Function contract clause loop.** After a function/method signature and
  optional generic `where` clause, the clause loop recognizes `requires`,
  `ensures`, and `decreases` only when the token is an `IDENTIFIER` with that
  exact spelling and the next token is `{` (LL(2)); `ensures` additionally
  accepts `(` for `ensures (res) { ... }` and the hard keyword `RAISES` for
  `ensures raises (err) { ... }` (LL(2)). Anywhere else in an expression or
  statement the same spelling is an ordinary identifier or call target. The
  clause block is consumed through its matching `}` by the ordinary
  `ContractBlock` production; after the last clause block, the next token is
  either another clause keyword (LL(2)) or the function body `{` (or `;` for a
  bodyless declaration). A struct/object literal inside a clause lives inside
  the `ContractBlock` and is parsed by the ordinary expression grammar, so
  `fn f() -> bool requires { P { x: 1 }.x == 1 } { return true; }` has the
  struct literal `P { x: 1 }` inside the clause block and `{ return true; }` as
  its body, `fn f() -> bool requires { { x: 1 }.x == 1 } { return true; }` has
  the unnamed prefix object literal inside the clause block, and
  `fn f() -> bool requires { P } { return true; }` has `P` as its clause and
  `{ return true; }` as its body. A `requires` block containing a statement
  such as `return true;` is not a valid `ContractExpression` and is rejected
  with `ZOM5001 ContractExpressionInvalid`; it is never silently parsed as a
  body.
- **Loop clauses.** Loop clauses `invariant { ... }` and `decreases { ... }` are
  recognized only after a `while`, C-style `for`, or `for-in` header when the
  `IDENTIFIER` (`invariant` or `decreases`) is immediately followed by `{`
  (LL(2)). If the token after the identifier is `(` or any expression-continuation
  token (`+`, `-`, `*`, `/`, `%`, `.`, `[`, `?`, `:`, `,`, `&&`, `||`, a
  comparison or assignment operator, and the like), the clause loop selects the
  ordinary statement body, so a loop body beginning with an ordinary call
  statement whose callee is the identifier `invariant` followed by `(` (and
  then `+ 1`) is a body statement and never a clause, while
  `while (p) invariant { P } { ... }` and
  `while (p) invariant { P } decreases { r } { ... }` are clauses. The clause
  form in the grammar is `LoopClauses BlockStatement`; a loop with a clause has
  a `{ ... }` body, and the loop-clause block is distinct from the body block.
  At class/struct/error member position, `invariant` followed by `{` (LL(2)) is
  the invariant member production (no trailing semicolon); a field named
  `invariant` has `:`, and a method named `invariant` starts with `fn` (or a
  modifier then `fn`), so no conflict exists.
- **`old`, `final`, `forall`, and `exists`.** In contract/spec expressions these
  are recognized as special forms only when followed by `(` (LL(2)). In exec
  expressions they remain ordinary identifiers, so existing functions named
  `old`, `final`, `forall`, or `exists` remain callable. Inside contract/spec
  expressions a user function with one of those spellings must be called by a
  qualified path such as `self::old(...)` or `module::exists(...)`. `final` is
  accepted by the grammar anywhere in a contract expression and rejected
  outside `ensures` and `ensures raises` with `ZOM5005
  FinalOutsidePostcondition`; `final(final(...))`, `old(final(...))`, and
  `final(old(...))` are rejected with `ZOM5012 FinalNestingInvalid`. `old` and
  `final` do not nest.
- **`reveal` and `admit`.** Inside proof mode, `reveal` starts a
  `RevealStatement` only when followed by `(` and a `QualifiedPath`, `)`, and
  `;`; `reveal(` in proof mode is always a proof statement, so calling a user
  function named `reveal` from proof mode requires a qualified path or an exec
  call. `reveal` targets a `QualifiedPath` naming a `spec fn` or a
  spec-promotable `pure total fn` (for example `reveal(other::List::view)` or
  `reveal(other::abs)`), not a receiver method expression; an invalid or
  non-spec target is rejected with `ZOM5414 RevealTargetInvalid`, and revealing
  a same-module transparent target is `ZOM5404 RevealTargetNotOpaque`.
  `admit` starts an `AdmitStatement` only when followed by `;` or `(`; `admit`
  is legal only inside a `ProofBlock` (`proof fn` body, `prove ... by` block,
  nested `proof { ... }`, or `ghost { ... }` block); the proof-only body of a
  `.proof.zom` `proof for` block is a closed proof-block scope for this rule.
  `admit` is rejected by `--deny-admit` with `ZOM5309`. `admit` at statement start in proof mode is
  always a proof statement, so a user function named `admit` must be called by
  a qualified path or in exec mode. Outside proof mode, `reveal` and `admit`
  are ordinary identifiers and statements such as `reveal(x);` resolve as
  calls.
- **`prove` and `assert`.** `assert` is already the hard keyword `ASSERT`; this
  RFC gives it the runtime-only grammar `AssertStatement ::= 'assert' '('
  ConditionalExpression ( ',' StringLiteral )? ')' ';'`. The condition uses
  `ConditionalExpression` (not `Expression`), excluding the top-level comma
  operator, so the optional `, StringLiteral` message is unambiguous. `assert(cond);` and
  `assert(cond, "msg");` execute at runtime, never invoke the SMT solver, remain
  in the binary, and take the RFC 0006 panic boundary on failure; they are
  rejected inside a `proof fn` body, a `ProofBlock`, a `prove ... by` block, or
  a `.proof.zom` companion with `ZOM5013 RuntimeAssertInProofContext`, which
  directs the author to `prove`. `prove` is a contextual soft keyword recognized
  at statement start when followed by `(` (LL(2)):
  `ProveStatement ::= 'prove' '(' ContractExpression ')' ( ';' | 'by'
  ProofBlock ';'? )`. `prove(P);` and `prove(P) by { ... }` are purely static
  in every context (exec, spec, or proof), discharge a proof obligation, and are
  erased with zero runtime effect and zero runtime storage; in exec code the
  condition and `by` body are checked in proof mode, and in proof mode
  `prove(P);` is a static proof obligation. A user function named `prove` must
  be called by a qualified path or in an expression position. The word `by` is
  recognized only by that production as an `IDENTIFIER` with text `by` followed
  by `{`; everywhere else `by` is an ordinary identifier. A `proof fn` body is a `ProofBlock`, so
  `admit`, `reveal`, and `prove` are derivable only through `ProofStatement`,
  and assignment statements classified as `GhostAssignment`/`GhostFieldWrite`
  occur only as `ProofStatement` `ExpressionStatement` items; an exec `fn` and
  a `spec fn` body are `BlockStatement` (parsed in spec mode for `spec fn`) and
  never derive `admit`, `reveal`, or ghost assignment statements. `assert` is never
  derivable from `ProofStatement`; a `ProofBlock` contains proof statements
  (`prove`, `admit`, `reveal`, ghost declarations/assignments, nested proof
  blocks, and pure spec/proof expression statements), never runtime
  assertions.
- **`proof` blocks.** Inside proof mode, `proof` starts a proof block only when
  followed by `{`; `proof(x)` in proof mode is an expression statement and
  remains a call. Outside proof mode, `proof(x)` is an ordinary call and a bare
  `proof { ... }` is rejected with `ZOM5406 ProofBlockOutsideProofContext`.
- **Attributes.** `#[verify(assume)]`, `#[verify(property)]`, `#[verify(fuzz)]`,
  `#[verify(repro)]`, and `#[verify(opaque)]` use the existing builtin
  single-segment attribute grammar. `verify` joins the closed builtin
  single-segment set with a closed argument validator; other unknown
  single-segment attributes remain rejected. `#[verify(opaque)]` is accepted
  only on a spec-promotable `pure total fn` or `spec fn` and makes its body
  opaque even inside the defining module (reveal required); on any other
  declaration it is rejected with `ZOM5405 VerifyOpaqueTargetInvalid`.
  `#[proof::anchor(loop_1)]` is a qualified attribute path already accepted by
  the grammar and is consumed only by the verification stage; its argument is
  an unquoted `Identifier` (never a string literal), and a malformed anchor
  attribute is rejected with `ZOM5419 CompanionTargetInvalid`. `#[trigger]` and
  `#[trigger(e1, e2)]` are reserved inline attributes admitted only inside a
  `QuantifiedExpr` body: `#[trigger]` attaches to a following `CallExpression`
  item, while `#[trigger(e1, e2)]` is accepted standalone or before a
  `CallExpression` item; a `#[trigger...]` attribute
  anywhere else is rejected with `ZOM5106 QuantifierTriggerInvalid`.

### Logical Operators And Precedence

`docs/spec/ZomLexer.g4` adds two longest-match operator tokens:

```antlr
IMPLIES : '==>';
IFF     : '<==>';
```

Longest-match order resolves the only possible collisions:

- `==>` is three characters starting with `=`; it wins over `==` (`EQ`) and
  `=`. `=>` (`ROCKET`) starts with `=` but its second character is `>`, so it
  never matches the `==` prefix of `==>`.
- `<==>` is four characters starting with `<`; it wins over `<=` (`LTE`) and
  `<`. It contains `==>` after `<`, but longest-match selects the four-character
  token.
- `->` (`ARROW`) starts with `-` and is unaffected.
- The hand-written lexer checks `==>` before `==` in the `=` branch and `<==>`
  before `<=` in the `<` branch; no partial token is emitted.

The new operators are ordinary boolean connectives in expression grammar.
`<==>` binds tighter than `==>`, and both bind tighter than error-default
`?:` and ternary `? :` but looser than `??` and logical `||`. Both are
right-associative:

| Level | Category | Operators | Associativity |
|---:|---|---|---|
| 14 | Logical OR | `\|\|` | Left-to-right |
| 15 | Null coalescing | `??` | Right-to-left |
| 16 | Logical equivalence | `<==>` | Right-to-left |
| 17 | Logical implication | `==>` | Right-to-left |
| 18 | Error default | `?:` | Right-to-left |
| 19 | Conditional | `? :` | Right-to-left |
| 20 | Assignment | `=`, `+=`, and the remaining compound assignments | Right-to-left |
| 21 | Comma | `,` | Left-to-right |

Levels 1-15 remain unchanged from Chapter 04; existing levels 16-19 shift to
levels 18-21. The parser grammar inserts `implicationExpr` and `iffExpr`
between `errorDefaultExpr` and `nullCoalesceExpr`, preserving the existing
ternary branch shapes (`Expression` in the true branch and
`ConditionalExpression` in the false branch, both right-associative):

```ebnf
ConditionalExpression ::= ErrorDefaultExpression
                        ( '?' Expression ':' ConditionalExpression )?
ErrorDefaultExpression ::= ImplicationExpression
                         ( '?:' ErrorDefaultExpression )?
ImplicationExpression  ::= EquivalenceExpression
                         ( '==>' ImplicationExpression )?
EquivalenceExpression  ::= NullCoalesceExpression
                         ( '<==>' EquivalenceExpression )?
NullCoalesceExpression ::= LogicalORExpression
                         ( '??' NullCoalesceExpression )?
```

In the hand-written parser, `errorDefaultExpr` calls `implicationExpr`;
`implicationExpr` calls `iffExpr`; `iffExpr` calls the existing
`nullCoalesceExpr`; all other lower levels are unchanged. `ConditionalExpression`
is the existing ternary entry point and therefore sits above
`ErrorDefaultExpression`; `ContractExpression` starts at that same
`ConditionalExpression` entry point with the contract-only atom alternatives
enabled. Inside a `ContractBlock`, the top-level comma is the block-level
conjunction (or, for `decreases`, the tuple separator); the expression-level
comma operator is not a clause separator, and nested commas inside
parentheses, calls, tuples, and brackets remain part of the nested expression.
Both operators require `bool` operands and produce `bool`;
`a ==> b` is logically equivalent to `!a || b`, and `a <==> b` to `a == b`,
including in exec code. The existing `whereClause` grammar keeps its trailing
comma: `WhereClause ::= 'where' WherePredicate (',' WherePredicate)* ','?`.
`require` remains the reserved lexical keyword `REQUIRE` (accepted as a
`pathSegment` at `ZomParser.g4:1298`, not used in `moduleDeclaration` at
`ZomParser.g4:725-732`) and is never treated as a contract clause starter;
only `requires` is a soft keyword.

### Contract Grammar

The following additive EBNF extends the existing productions in
`docs/spec/ZomParser.g4` and Chapter 17. Existing productions keep their
current shape unless shown here. Production names match the grammar oracle:
free functions use `FunctionSignature` over `ordinaryParameterList` (which
admits no `this` receiver), while methods, constructors, and accessors use
`MemberFunctionSignature` or `parameterList` (which admit one leading `this`
receiver via `receiverParameter`). `mut` is the hard declaration keyword; there is no compound `let`-plus-`mut` binding form.

```ebnf
CallableQualifier ::= 'pure' | 'total' | 'spec' | 'proof'

(* Additive arms to existing Declaration / ModuleItem / Statement productions.
   GhostDeclaration is NOT an ordinary Declaration: it is a top-level
   ModuleItem and a ProofStatement only, so ordinary BlockStatement bodies
   cannot derive it. Existing StatementListItem arms admit Declaration and
   Statement. *)
Declaration ::= ...          (* ordinary declarations; no GhostDeclaration arm *)
ModuleItem ::= ... | GhostDeclaration
Statement ::= ... | AssertStatement | ProveStatement | GhostBlock
StatementListItem ::= ...   (* existing Declaration and Statement arms
                              carry the new forms above *)

FunctionDeclaration ::= ModifierList CallableQualifier* 'fn' MemberIdentifier
                        TypeParameters? FunctionSignature WhereClause?
                        ContractClause* CallableBody
CallableBody ::= ProofBlock | BlockStatement | ';'
WhereClause ::= 'where' WherePredicate ( ',' WherePredicate )* ','?
ContractClause ::= RequiresClause | EnsuresClause | EnsuresRaisesClause
                 | DecreasesClause
RequiresClause ::= 'requires' ContractBlock
EnsuresClause ::= 'ensures' ( '(' Identifier ')' )? ContractBlock
EnsuresRaisesClause ::= 'ensures' 'raises' '(' Identifier ')' ContractBlock
DecreasesClause ::= 'decreases' ContractBlock
ContractBlock ::= '{' ContractExpression ( ',' ContractExpression )* ','? '}'

ContractExpression ::= ConditionalExpression
QuantifiedExpr ::= ( 'forall' | 'exists' ) '(' QuantifierBinder
                   ( ',' QuantifierBinder )* ')' ContractBlock
QuantifierBinder ::= Identifier ':' TypeExpression
DeclaredDefinitionName ::= MemberIdentifier | 'this'
CallExpression ::= PrimaryExpression CallChainSuffix*
CallChainSuffix ::= '(' ExpressionList? ')' ( 'raises' TypeExpression )?
                  | TypeArguments '(' ExpressionList? ')' ( 'raises' TypeExpression )?
                  | '?.' '(' ExpressionList? ')' ( 'raises' TypeExpression )?
                  | '.' DECIMAL_LITERAL
                  | '.' DeclaredDefinitionName
                  | '::' DeclaredDefinitionName
                  | '?.' DeclaredDefinitionName
                  | '?[' Expression ']' | '[' Expression ']'
TriggerAnnotation ::= '#[' 'trigger' ']'
ExplicitTriggerAnnotation ::= '#[' 'trigger' '(' ContractExpression
                              ( ',' ContractExpression )* ')' ']'
TriggeredExpression ::= TriggerAnnotation CallExpression
                     | ExplicitTriggerAnnotation CallExpression?
OldExpr ::= 'old' '(' ContractExpression ')'
FinalExpr ::= 'final' '(' ContractExpression ')'

(* ContractExpression is the ordinary ConditionalExpression grammar, which
   already includes the implication/equivalence levels above. In contract/spec
   mode only, the shared PrimaryExpression gains QuantifiedExpr, OldExpr, and
   FinalExpr as alternatives; inside a QuantifiedExpr ContractBlock only, the
   shared PrimaryExpression additionally gains TriggeredExpression as an
   alternative (TriggerAnnotation CallExpression, or ExplicitTriggerAnnotation
   with an optional following CallExpression), so a trigger may appear nested
   inside implication/comparison expressions and wraps the full CallExpression
   chain. Elsewhere a trigger attribute is rejected with
   ZOM5106 QuantifierTriggerInvalid. CallExpression is the complete
   postfix/call/index/member chain matching ZomParser.g4's callExpr
   (ZomParser.g4:1693-1708) with its suffixes in CallChainSuffix (avoiding the
   Chapter 17 PostfixSuffix name), including call/generic-call/optional-call
   raises suffixes, tuple projection, member, qualified member, and optional
   member (using DeclaredDefinitionName, matching declaredDefinitionName at
   ZomParser.g4:1046-1053: MemberIdentifier or 'this'), index, and optional
   index suffixes. Reveal is a proof statement, not a
   value expression. NullCoalesceExpression already includes matchExpression;
   contract/spec match expressions obey the pattern restriction below.
   ExpressionList and TypeArguments are the existing ZomParser.g4
   expressionList and typeArguments productions (TypeArguments already
   includes its angle brackets); DECIMAL_LITERAL is the existing token.
   A CallableBody for a `proof`-qualified callable is a ProofBlock; for a
   `spec`-qualified callable it is a BlockStatement checked in spec mode; for
   an exec callable it is a BlockStatement or ';'. *)

ClassElement ::= ModifierList CallableQualifier* 'fn' MemberIdentifier
                   TypeParameters? MemberFunctionSignature ContractClause*
                   CallableBody
               | ModifierList 'init' parameterList ( 'raises' TypeExpression )?
                   ContractClause* BlockStatement
               | ModifierList 'deinit' parameterList ( 'raises' TypeExpression )?
                   ContractClause* BlockStatement
               | ModifierList 'mut' VariableDeclarationList ';'
               | ModifierList 'let' VariableDeclarationList ';'
               | ModifierList 'const' ConstDeclarationList ';'
               | ModifierList MemberIdentifier ':' TypeExpression
                   Initializer? FieldTerminator
               | AccessorDeclaration
               | ModifierList 'invariant' ContractBlock
               | GhostField
StructElement ::= ModifierList ('mut' | 'readonly')? MemberIdentifier ':'
                    TypeExpression Initializer? FieldTerminator
                | ModifierList CallableQualifier* 'fn' MemberIdentifier
                    TypeParameters? MemberFunctionSignature ContractClause*
                    CallableBody
                | ModifierList 'init' parameterList ( 'raises' TypeExpression )?
                    ContractClause* BlockStatement
                | ModifierList 'deinit' parameterList ( 'raises' TypeExpression )?
                    ContractClause* BlockStatement
                | ModifierList 'invariant' ContractBlock
                | GhostField
ErrorBody ::= '{' StructElement* '}'
MethodDeclaration ::= MemberIdentifier TypeParameters? MemberFunctionSignature
                      ContractClause* CallableBody
InitDeclaration ::= 'init' parameterList ( 'raises' TypeExpression )?
                    ContractClause* BlockStatement
DeinitDeclaration ::= 'deinit' parameterList ( 'raises' TypeExpression )?
                      ContractClause* BlockStatement
AccessorDeclaration ::= ModifierList 'get' MemberIdentifier
                        MemberFunctionSignature ContractClause* BlockStatement
                        ( ModifierList 'set' MemberIdentifier
                          MemberFunctionSignature ContractClause*
                          BlockStatement )?
InterfaceElement ::= ModifierList CallableQualifier* 'fn' InterfaceMethod ';'
                   | ModifierList ('get' | 'set') PropertySignature ';'
                   | ModifierList 'type' MemberIdentifier TypeParameters?
                     (':' InterfaceBoundList)? ('=' TypeExpression)? ';'
PropertySignature ::= MemberIdentifier MemberFunctionSignature ContractClause*
InterfaceMethod ::= MemberIdentifier TypeParameters? MemberFunctionSignature
                    ContractClause*
MethodSignature ::= MemberIdentifier TypeParameters? MemberFunctionSignature
                    ContractClause*
ImplMember ::= ModifierList CallableQualifier* 'fn' MemberIdentifier
                 TypeParameters? MemberFunctionSignature ContractClause*
                 CallableBody
             | AssociatedTypeAssignment
             | 'mut' VariableDeclarationList ';'
             | 'let' VariableDeclarationList ';'
             | 'const' ConstDeclarationList ';'
             | GhostDeclaration

ExternBlockDeclaration ::= 'extern' AbiLiteral? '{' ExternItem* '}'
ExternItem ::= FunDecl | ExternVariableDeclaration
FunDecl ::= 'fn' Identifier FunctionSignature ContractClause* ';'
ExternVariableDeclaration ::= 'variable' Identifier ':' TypeExpression ';'

LoopClause ::= LoopInvariantClause | DecreasesClause
LoopClauses ::= LoopClause+
LoopInvariantClause ::= 'invariant' ContractBlock
WhileStatement ::= 'while' '(' Expression ')'
                   ( LoopClauses BlockStatement | Statement )
ForStatement ::= 'for' '(' ForInit? ';' Expression? ';' ForUpdate? ')'
                 ( LoopClauses BlockStatement | Statement )
ForInStatement ::= 'for' '(' ('mut' | 'let')? Pattern 'in' Expression ')'
                   ( LoopClauses BlockStatement | Statement )

GhostDeclaration ::= 'ghost' ( 'let' | 'mut' ) VariableDeclarationList ';'
                   | 'ghost' 'const' ConstDeclarationList ';'
GhostField ::= 'ghost' ( ( 'let' | 'mut' ) VariableDeclarationList
                       | 'const' ConstDeclarationList ) ';'
GhostBlock ::= 'ghost' ProofBlock

AssertStatement ::= 'assert' '(' ConditionalExpression ( ',' StringLiteral )? ')' ';'
ProveStatement ::= 'prove' '(' ContractExpression ')'
                   ( ';' | 'by' ProofBlock ';'? )
ProofBlock ::= '{' ProofStatement* '}'
ProofStatement ::= ProveStatement
                 | AdmitStatement
                 | RevealStatement
                 | GhostDeclaration
                 | GhostBlock
                 | 'proof' ProofBlock
                 | ExpressionStatement
(* GhostAssignment and GhostFieldWrite are semantic classifications of an
   assignment ExpressionStatement inside a ProofBlock: the binder/checker
   resolves the target from the symbol table and classifies a ghost local
   write as GhostAssignment, a declared ghost field write on a proof-visible
   receiver as GhostFieldWrite, and any executable target as an illegal
   executable write (ZOM5403). They are not separate grammar alternatives, so
   no LL(2) conflict with ExpressionStatement exists. *)
AdmitStatement ::= 'admit' ( '(' ContractExpression ')' )? ';'
RevealStatement ::= 'reveal' '(' QualifiedPath ')' ';'

VerifyAttribute ::= '#[' 'verify' '(' VerifyArgument
                    ( ',' 'reason' '=' StringLiteral )? ')' ']'
VerifyArgument ::= 'assume' | 'property' | 'fuzz' | 'repro' | 'opaque'
ProofAnchorAttribute ::= '#[' 'proof' '::' 'anchor' '(' Identifier ')' ']'

RefinementClause ::= 'where' ContractBlock
AliasDeclaration ::= ModifierList 'alias' MemberIdentifier TypeParameters?
                     '=' TypeExpression RefinementClause? ';'
ReservedConstGenericAlias ::= ModifierList 'alias' MemberIdentifier
                     '<' ConstGenericParameter
                     ( ',' ConstGenericParameter )* '>'
                     '=' TypeExpression RefinementClause? ';'
ConstGenericParameter ::= 'const' Identifier ':' TypeExpression
OrdinaryParameter ::= OuterAttributeList? Identifier ':' TypeExpression
                      RefinementClause? Initializer?

ProofCompanionFile ::= ProofForBlock+
ProofForBlock ::= 'proof' 'for' CompanionTarget '{' ProofCompanionItem* '}'
CompanionTarget ::= CompanionPath ( '(' TypeList? ')' )?
                    ( '::' '#' Identifier )?
CompanionPath ::= PathPrefix? CompanionPathSegment
                  ( '::' CompanionPathSegment )*
CompanionPathSegment ::= DeclaredDefinitionName TypeArguments?
PathPrefix ::= '::' | 'crate' '::' | 'self' '::' | 'super' '::'
TypeList ::= CompanionParameterType
             ( ',' CompanionParameterType )* ','?
CompanionParameterType ::= 'this' | TypeExpression
ProofCompanionItem ::= FunctionDeclaration
                     | CompanionInvariantClause
                     | DecreasesClause
                     | ProofStatement
CompanionInvariantClause ::= 'invariant' ContractBlock
```

`ContractBlock` is the single clause payload for `requires`, `ensures`,
`ensures raises`, `decreases`, `invariant`, `where`, and quantifier bodies.
Top-level commas inside a `ContractBlock` separate entries: for `requires`,
`ensures`, `ensures raises`, `invariant`, `where`, and quantifier bodies, the
entries are conjoined (a comma is conjunction), a trailing comma is permitted,
and canonical fingerprints flatten and sort the conjuncts; for `decreases`, the
entries are the lexicographic tuple components in source order (order is
significant) and a trailing comma is permitted. Nested commas inside
parentheses, calls, tuples, and brackets remain part of the nested expression
and never split block entries. `ContractClause` lists are conjunctions and may
appear in any order; canonical fingerprints sort and flatten them. At most one
`decreases` clause and at most one `ensures raises` clause may appear on a
callable. A `decreases` block accepts one or more `ContractExpression` entries
compared lexicographically. `ContractBlock` is used only for clauses,
invariants, refinements, and quantifier payloads; an exec function or method
body uses `BlockStatement` (or `;` for a bodyless interface-like declaration),
a `proof`-qualified body uses `ProofBlock`, and a `spec`-qualified body uses a
`BlockStatement` parsed in spec mode. `MemberIdentifier ::= Identifier | 'init'
| 'deinit' | 'get' | 'set'` matches the parser's `memberIdentifier`; `PropertyName
::= Identifier | 'in'` remains the field/property-name production. `spec fn`
and `proof fn` declarations may also appear in class, struct, impl, interface,
and module scope through `FunctionDeclaration`; the existing member productions
accept `ContractClause*` after `memberFunctionSignature` and before the body or
`;` for class, struct, impl, and interface methods, accessors, and
constructors. Interface `CallableQualifier*` admits `spec` for bodyless
`spec fn` members and `pure`/`total` for exec signatures; `proof` on an
interface member is rejected. Type invariants (`invariant ContractBlock` on
class, struct, and error members, and `CompanionInvariantClause` in companion
files) have no trailing semicolon; the closing `}` of the contract block ends
the member. Loop clauses and refinement clauses also use `ContractBlock` with
no trailing semicolon.

**Ordinary and annotated bodies.** An exec `fn`/method has an ordinary
`BlockStatement` body (or `;` only for an interface/abstract/extern/assumed
bodyless declaration). A `proof`-qualified callable has an annotated
`ProofBlock` body and derives only `ProofStatement` items; an exec declaration
such as `mut x: i32 = 0;` is not derivable there (syntax error), while
`proof fn f() { admit; }` and `proof fn f() { prove(P); }` are legal proof
bodies. `assert(...)` is never derivable from `ProofStatement`; an `assert`
in a proof body, proof block, `prove ... by` block, or companion file is
rejected with `ZOM5013 RuntimeAssertInProofContext`. A `spec`-qualified
callable has a `BlockStatement` body checked in spec mode; exec mutation and
proof statements (`admit`/`reveal`) are rejected by the checker
(`ZOM5402`/`ZOM5403`). An ordinary exec body may contain a static proof block
`prove(P) by { reveal(g); }`, whose `{ ... }` is a `ProofBlock` and has no
runtime effect, and a standalone `prove(P);` whose condition is checked in
proof mode and erased. A bare `proof { ... }` outside proof mode is
`ZOM5406`.

The existing member grammar is extended in place, not replaced by a parallel
member grammar:

- `ClassElement` adds `CallableQualifier*` before `fn` on its methods and
  `ContractClause*` on `MethodDeclaration`, `InitDeclaration`,
  `DeinitDeclaration`, and `AccessorDeclaration`; it also admits `invariant`
  members (without a trailing semicolon) and `GhostField`. Constructors and
  accessors are exec-only and do not take `CallableQualifier*`; their bodies
  are `BlockStatement`. `AccessorDeclaration` is the Chapter 17 name for the
  parser's `classProperty` alternative: a `get` accessor and an optional `set`
  accessor each carry their own `MemberFunctionSignature` and
  `ContractClause*`. A setter that writes `this` must carry the hard `mutating`
  modifier (`ZOM4126`).
- `StructElement` adds `CallableQualifier*` before `fn` and `ContractClause*`
  on its methods and constructors, plus `invariant` members (without a
  trailing semicolon) and `GhostField`. Struct and class fields retain their
  existing `mut`/`readonly`/`let`/`const` forms.
- `ErrorBody` is `{ StructElement* }`; error declarations therefore inherit
  the same fields, constructors, methods, `invariant` members, `GhostField`
  members, and contract clauses. An error type has no separate contract
  surface.
- `InterfaceElement` adds `CallableQualifier*` before `fn`, and
  `ContractClause*` to `InterfaceMethod` and `PropertySignature`. Interface
  methods and property signatures remain bodyless and end in `;`. A
  bodyless `spec fn view(this) -> T;` is an `InterfaceElement` with the
  `spec` qualifier and `InterfaceMethod` over `MemberFunctionSignature`.
- `ImplMember` adds `CallableQualifier*` and `ContractClause*` to its methods
  and admits `GhostDeclaration`. An `impl` method may end in `;` only where
  the existing abstract/interface-impl rules allow it; its contracts are
  checked against the implementation.
- `ExternBlockDeclaration` retains `AbiLiteral?` and `ExternItem*`.
  `FunDecl` is the existing `extern` function declaration (`funDecl` in
  `ZomParser.g4`) and gains optional `ContractClause*` before `;`. It uses
  `FunctionSignature` over `ordinaryParameterList`, so an `extern` function
  cannot declare a `this` receiver. Its clauses are trusted assumptions, not
  proof obligations, and every `extern` declaration is recorded in the
  assumption ledger.
- Existing `abstract` class/struct methods (`ModifierList 'abstract' 'fn' ... ';'`)
  and interface methods/property signatures are interface-like contracts
  checked against every implementation; they are not assumptions and are not
  listed in the manifest. A bodyless non-interface, non-abstract declaration
  is legal only inside an `extern` block or when it carries
  `#[verify(assume)]`; any other bodyless declaration is rejected with
  `ZOM5004 BodylessDeclarationRequiresAssumption`.

Every bodyless assumed declaration (`extern` or `#[verify(assume)]`) is
recorded in `verify-manifest.json`. `#[verify(assume)]` attaches only to
module-level or block-level function declarations, which are existing
outer-attribute targets in Chapter 16; type-member attribute placement is not
extended by this RFC, so a method cannot carry `#[verify(assume)]`. It expresses
an admitted contract through a proof-block `admit` or an `extern` declaration
where legal, not a plain bodyless method. `#[proof::anchor(loop_1)]` is a
qualified attribute path (already syntactically accepted) registered as a
verification consumer; its argument is an unquoted `Identifier`, and it
attaches a stable anchor to a declaration or non-expression statement for
`.proof.zom` binding. Attributes are not accepted on type members or enum
variants, matching Chapter 16.

`match` expressions inside contract/spec expressions are the ordinary ZOM
`match` expression, with a stricter pattern rule: a bare identifier pattern is
never an implicit fresh binding. It denotes a visible `const`, zero-argument
enum variant, or unit constructor if one resolves; if none resolves, the
pattern is rejected with `ZOM5102 ContractPatternShadowsConstant`. Wildcard
`_` and explicit bindings `name @ _` are the only fresh-binding forms in
contract/spec matches. Because `bindPat` precedes `patExpression` in
`ZomParser.g4`, the parser records the identifier pattern as a binding and the
checker enforces this rule against resolved names; it never relies on parser
alternative order to decide whether a constant or a binder was meant. This
forbids constant-style implicit bindings and prevents a contract match from
silently capturing a constant-like name.

The parser admits `QuantifierBinder` only for types with a specification
representation, requires a non-empty binder list, rejects duplicate binder
names in one quantifier, and types the quantifier body as `bool`; the
quantified body is a `ContractBlock` whose braces delimit it. Each predicate-
first soft-keyword predicate follows the repository ANTLR pattern: tail
actions appear only after the last terminal of an alternative and gated
alternatives partition their lookahead. `QuantifiedExpr` has precedence at the
primary-expression level, nested under the logical connectives. Trigger
annotations `#[trigger]` and `#[trigger(e1, e2)]` are admitted only inside a
`QuantifiedExpr` body (`#[trigger]` before a `CallExpression`; `#[trigger(e1,
e2)]` standalone or before a `CallExpression`) and are defined in the
specification-collections-and-triggers section below. `OldExpr` and
`FinalExpr` are accepted by the grammar anywhere in a contract expression and
rejected outside `ensures` and `ensures raises` with `ZOM5006
OldOutsidePostcondition` and `ZOM5005 FinalOutsidePostcondition`
respectively; neither nests, and `final(final(...))`, `old(final(...))`, and
`final(old(...))` are rejected with `ZOM5012 FinalNestingInvalid`.
`Reveal` is a proof statement, not a value expression, and is legal only in a
`ProofBlock` (including `prove ... by` and `proof fn` bodies); outside a
proof block the spelling is an ordinary function call and emits the normal
name/effect diagnostics, not a proof statement. `admit` is legal only in a
`ProofBlock` (or the closed proof-block scope of a `.proof.zom` `proof for`
body) and is rejected by `--deny-admit` with `ZOM5309`. A parser-level
contextual check recognizes `assert` at statement start inside a `proof fn`
body, a `ProofBlock`, a `prove ... by` block, or a `.proof.zom` companion and
emits `ZOM5013 RuntimeAssertInProofContext` with a repair suggestion to use
`prove`; `assert` is never admitted as a `ProofStatement`.

The refinement clause `where ContractBlock` appears only after an alias target
type or an ordinary parameter type. The generic `WhereClause` remains
`where WherePredicate (',' WherePredicate)* ','?` with each predicate
`TypeExpression ':' TypeExpression` and its existing trailing comma. The
parser applies the `{`-after-`where` rule only in alias and parameter
positions: there, `{` selects `RefinementClause` (LL(2)), while a
type-expression start selects generic `WhereClause`. In a generic `where`
clause position (function/class/struct/impl headers), `{` is never
reinterpreted as a refinement clause; an object type at predicate start uses
the existing type grammar (for example a parenthesized type or a leading type
expression) so generic `where { ... }` object-type syntax cannot select
`RefinementClause`. No production admits both clauses in the same position.

Phase 0 also corrects an existing five-way grammar drift. `ZomLexer.g4`
already declares `BIGINT : 'bigint'` and Chapter 02 lists `bigint` as a type
keyword, while `ZomParser.g4`'s `predefinedType` omits `bigint`; Chapter 03
and `PrimitiveKind` list `isize` and `usize` as integer primitives, while
`ZomLexer.g4` has no `ISIZE`/`USIZE` tokens and `predefinedType` omits both.
Phase 0 adds the `ISIZE` and `USIZE` lexer tokens, adds
`BIGINT | ISIZE | USIZE` to `predefinedType` and Chapter 17 `PredefinedType`,
updates Chapter 02's type keyword table with `isize`/`usize` and Chapter 03's
primitive/predefined tables with `bigint`, and maps the three names through
the existing `PrimitiveKind::Isize` / `PrimitiveKind::Usize` entries plus the
specification `Int` domain for `bigint` (which has no runtime primitive kind
and is usable in `spec fn`/contract positions after erasure). This eliminates
the drift and makes the `usize` and `bigint` refinement examples parse as
predefined types.

Interface `spec fn` members are bodyless and use `ContractClause*` through
`InterfaceElement`; their contracts are interface signatures assumed at calls
and checked against each implementation's body, not axioms in the manifest.
`pure` and `total` qualify exec `fn` declarations and interface `fn`
signatures only; `spec fn` and `proof fn` are logically pure and total by
mode, and recursive `spec fn`/`proof fn` definitions require a provable
`decreases` clause. A `pure total fn` whose body lies in the pure
spec-expressible subset is spec-promotable (defined in the function-contract
section): it remains an exec function, is callable from contract/spec/proof
contexts, is transparent in its defining module and opaque across modules
unless `reveal`ed, and may carry `#[verify(opaque)]` to force opacity even in
its defining module. Duplicate or conflicting qualifiers are rejected by a
parser predicate with a registered `ZOM5xxx`/`ZOM21xx` diagnostic. `ghost`
fields and declarations are erased; their storage does not participate in
layout.

`#[verify(...)]` extends the closed builtin single-segment attribute set in
`docs/spec/chapters/16-attributes-and-annotations.md` and the parser predicate
`isBuiltinSingleSegAttr`. The validator accepts exactly `assume`, `property`,
`fuzz`, `repro`, or `opaque`, with an optional `reason = "..."` key-value; any
other shape is rejected with a parser diagnostic (`ZOM2114 InvalidVerifyAttribute`).
These attributes attach to module-level or block-level function declarations,
which are existing outer-attribute targets in Chapter 16; type-member
attribute placement is not extended by this RFC, so a method cannot carry
`#[verify(assume)]`; it expresses an admitted contract through a proof-block
`admit` or an `extern` declaration where legal, not a plain bodyless method.
`#[verify(opaque)]` is accepted only on a spec-promotable `pure total fn` or
`spec fn` and is rejected on any other declaration with `ZOM5405
VerifyOpaqueTargetInvalid`.

The `ProofForBlock` target is a structured `CompanionTarget`, never a string
literal. A `CompanionPath` names the canonical package/module path and type or
member path using segment-level `TypeArguments?` (for example
`demo::collections::List<T>::push`, `demo::collections::List<T>`, or
`demo::collections::drain_count`); `RevealStatement` continues to use the
non-generic `QualifiedPath`. A callable
overload disambiguator appends a parenthesized `TypeList` where a
leading `this` denotes the receiver and each remaining entry is a parameter
type (for example `demo::collections::List<T>::push(this, T)`); an anchor
appends `::#Identifier` to the declaration path (for example
`demo::collections::drain_count::#loop_1`). The main file marks the anchor
with `#[proof::anchor(loop_1)]` (unquoted identifier). A malformed target,
selector, or anchor syntax is rejected with `ZOM5419 CompanionTargetInvalid`;
a missing target is `ZOM5408 CompanionProofBindingMissing`; a duplicate
`proof for` block for the same canonical target is `ZOM5409
CompanionProofDuplicate`; and an ambiguous overload or anchor is `ZOM5416
CompanionSymbolAmbiguous` or `ZOM5410 CompanionProofAnchorAmbiguous`.

### Specification Collections And Quantifier Triggers

The `core::spec` module defines the zero-runtime ghost collections
`core::spec::Seq<T>`, `core::spec::Set<T>`, and `core::spec::Map<K, V>` used
only in contract, spec, proof, and ghost contexts:

```zom
// file: core/src/core/spec.zom (package core, module spec)
// Ghost-only specification collections. Zero runtime representation, layout,
// or executable storage; values are erased with the proof context.
module spec;

struct Seq<T> { ... }
struct Set<T> { ... }
struct Map<K, V> { ... }
```

`Seq<T>`, `Set<T>`, and `Map<K, V>` are specification-only types with no
runtime layout; they cannot be constructed, stored, passed, or returned by
exec code, and a ghost value never escapes to exec (`ZOM5407
GhostValueEscapesToExec`). They are encoded natively in the canonical VC
(sequence, finite-set, and finite-map theories) with no user-visible axioms.
The admitted operations are pure `spec fn` signatures with exact mathematical
semantics; method-call syntax (`s.len()`, `s.push(v)`, `m.contains(k)`) is the
receiver form of the same signatures:

- `Seq<T>`: `len(s) -> bigint`; indexing `s[i]` requires `0 <= i && i <
  s.len()`; `push(s, v) -> Seq<T>` appends `v` (`s.push(v).len() == s.len() +
  1`, prefix equal, last element `v`); `pop(s) -> Seq<T>` requires `s.len() >
  0` and removes the last element; `subrange(s, lo, hi) -> Seq<T>` requires
  `0 <= lo && lo <= hi && hi <= s.len()` and yields length `hi - lo` with
  `s.subrange(lo, hi)[i] == s[lo + i]`; `update(s, i, v) -> Seq<T>` requires
  `0 <= i && i < s.len()` and replaces element `i`; `contains(s, v) -> bool`
  holds iff some `0 <= i < s.len()` has `s[i] == v`; `concat(s, t) -> Seq<T>`
  concatenates two sequences.
- `Set<T>`: `len(s) -> bigint`; `contains(s, v) -> bool`; `insert(s, v) ->
  Set<T>` adds `v`; `remove(s, v) -> Set<T>` removes `v`; `union(s, t) ->
  Set<T>` and `intersect(s, t) -> Set<T>` are the usual set operations;
  equality is extensional (`s == t <==> forall(x: T) { s.contains(x) <==>
  t.contains(x) }`).
- `Map<K, V>`: `len(m) -> bigint`; `contains(m, k) -> bool`; indexing `m[k]`
  requires `m.contains(k)`; `insert(m, k, v) -> Map<K, V>` binds `k` to `v`
  (adding or replacing); `update(m, k, v) -> Map<K, V>` requires
  `m.contains(k)` and replaces the existing binding; `remove(m, k) -> Map<K,
  V>` requires `m.contains(k)` and removes the binding. Equality is
  extensional over keys.

These collections let interface contracts, container contracts, and search
examples state element-level semantics. For example:

```zom
interface IndexedList<T> {
    spec fn view(this) -> core::spec::Seq<T>;

    fn len(this) -> i32
        ensures (res) { res == this.view().len() };

    fn get(this, idx: i32) -> T
        requires { 0 <= idx && idx < this.view().len() }
        ensures (res) {
            0 <= idx && idx < this.view().len() && res == this.view()[idx]
        };

    mutating fn push(this, value: T)
        requires { this.view().len() < 1024 }
        ensures { this.view() == old(this.view()).push(value) };

    mutating fn pop(this) -> T
        requires { this.view().len() > 0 }
        ensures (res) {
            old(this.view()).len() > 0 &&
                res == old(this.view())[old(this.view()).len() - 1],
            old(this.view()).len() > 0 &&
                this.view() == old(this.view()).pop()
        };
}

spec fn sorted(xs: core::spec::Seq<i32>) -> bool {
    return forall(i: bigint) {
        0 <= i && i + 1 < xs.len() ==> #[trigger] xs[i] <= xs[i + 1]
    };
}

spec fn lower_bound(xs: core::spec::Seq<i32>, lo: bigint, hi: bigint,
                    key: i32) -> bigint
    requires { sorted(xs) && 0 <= lo && lo <= hi && hi <= xs.len() }
    ensures (res) {
        lo <= res && res <= hi,
        forall(i: bigint) {
            lo <= i && i < res && 0 <= i && i < xs.len() ==> #[trigger] xs[i] < key
        },
        forall(i: bigint) {
            res <= i && i < hi && 0 <= i && i < xs.len() ==> #[trigger] xs[i] >= key
        }
    }
    decreases { hi - lo }
{
    if (lo == hi) {
        return lo;
    }
    let mid = lo + (hi - lo) / 2;
    if (xs[mid] < key) {
        return lower_bound(xs, mid + 1, hi, key);
    }
    return lower_bound(xs, lo, mid, key);
}

spec fn binary_search(xs: core::spec::Seq<i32>, key: i32) -> bigint
    requires { sorted(xs) }
    ensures (res) {
        -1 <= res && res < xs.len(),
        res == -1 ==> forall(i: bigint) {
            0 <= i && i < xs.len() ==> #[trigger] xs[i] != key
        },
        res >= 0 && res < xs.len() ==> xs[res] == key
    }
{
    let idx = lower_bound(xs, 0, xs.len(), key);
    if (idx < xs.len() && xs[idx] == key) {
        return idx;
    }
    return -1;
}
```

**Quantifier triggers.** Inside a `QuantifiedExpr` body, an inline
`#[trigger]` annotation attaches to the immediately following `CallExpression`
(the complete postfix/call/index/member chain matching `ZomParser.g4`'s
`callExpr`, including call, generic-call, optional-call, member, qualified
member, optional-member, index, and optional-index suffixes), so
`#[trigger] xs[i]` wraps the whole index expression `xs[i]`, not just the atom
`xs`. `#[trigger(e1, e2)]` supplies an explicit list of trigger terms. Neither introduces a keyword; `trigger` is a reserved
verification attribute name admitted only in this position, and any
`#[trigger...]` outside a quantifier body is rejected with `ZOM5106
QuantifierTriggerInvalid`. Triggers are proof hints: they do not change the
logical formula, are excluded from `spec_fingerprint` and canonical
propositions, and are included in the VC encoding-options digest and cache
key. When a quantifier carries no explicit trigger, the verifier runs
deterministic trigger inference over the body's function applications and
array/sequence/map accesses that mention the bound variables. If inference
finds no usable trigger, the obligation is fail-closed: the verifier emits
`ZOM5104 QuantifierTriggerMissing` and reports the obligation
`unknown_incomplete`, never `proved`. If the explicit or inferred triggers can
self-match or form a matching cycle (a trigger term is matched by another
trigger term of the same quantifier, or two quantifiers' triggers match each
other without a strictly smaller term), the verifier rejects the set with
`ZOM5105 QuantifierTriggerCycle` and reports `unknown_incomplete`; it never
loops or silently drops the quantifier. An explicit `#[trigger(...)]` term
must be a function application, index, or field access over at least one bound
variable and must be well-typed and defined; otherwise `ZOM5106` is emitted.
Both forms are accepted: `#[trigger] xs[i]` attaches to the following
`CallExpression`, and `#[trigger(xs[i], xs[i + 1])]` is accepted as a
standalone annotation or before a `CallExpression` inside a quantifier body.

### Level 1 Runtime Oracles

A Level 1 oracle is an executable function with a closed attribute argument:

```zom
// Level 0 implementation under test: no contracts, no verification obligations.
fn clamp_level0(value: i32, low: i32, high: i32) -> i32 {
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

#[verify(property)]
fn clamp_monotone(value: i32, low: i32, high: i32) -> bool {
    if (low > high) {
        return true;
    }
    let res = clamp_level0(value, low, high);
    return low <= res && res <= high;
}

#[verify(fuzz)]
fn clamp_identity(value: i32, low: i32, high: i32) -> bool {
    if (low > high || value < low || value > high) {
        return true;
    }
    return clamp_level0(value, low, high) == value;
}
```

`#[verify(property)]` and `#[verify(fuzz)]` functions return `bool` and take
only values whose types have a deterministic executable generator in the
current admitted slice: `i8`/`i16`/`i32`/`i64`/`u8`/`u16`/`u32`/`u64`,
booleans, enums, and tuples of those. Refinement-constrained generated values
are admitted only after the Phase 1 refinement facts exist; fixed-array
oracle inputs are admitted only after the Phase 0 fixed-array runtime
bounds-check prerequisite lands, and dynamic arrays are excluded. The driver
`zomc verify --seed=<u64> --fuzz-iterations=<n>` uses a deterministic PRNG
(seed default `0`, iterations default `256`) and bounded mutations; the same
seed and iteration count produce the same inputs and verdicts. A failing
property or fuzz input is reported with its ZOM literal witness and a
`#[verify(repro)]` reproduction test. `#[verify(repro)]` functions are
zero-argument executable tests that bind the witness as ZOM literals and assert
the violated clause with `assert(cond);`; they run under the same runtime
assertion boundary. `assert` is runtime-only and is rejected in proof contexts
(`ZOM5013`); static proof assertions use `prove`. Level 1 invokes no SMT solver: its report uses
`oracle_property`, `oracle_fuzz`, and `oracle_repro` obligation kinds, and the
manifest records `solver: null`. Level 1 never changes a function's static
contract obligations.

### Integer Domain, Machine Safety, And Bit-Vector Boundary

Executable code keeps ZOM's fixed-width machine integer semantics from RFC
0021: ordinary executable `+`, `-`, and `*` are modular operations in LIR/LLVM
unless the executable MIR contains an explicit checked operation and
control-flow edge, and division, remainder, shifts, and conversions already
require explicit dominating guards in the executable MIR. This RFC does not
change that runtime semantics and does not introduce an overflow panic for
ordinary modular arithmetic. Contract and specification expressions interpret
integer-typed operands in the exact mathematical integer domain `Int`, reusing
ZOM's existing `bigint` semantic domain (the `bigint` type and `n` literal
suffix). The two domains never mix implicitly in the canonical VC: every
crossing is an explicit conversion with an explicit obligation.

Machine integer types are `i8`, `i16`, `i32`, `i64` (signed widths 8, 16, 32,
64), `u8`, `u16`, `u32`, `u64` (unsigned widths 8, 16, 32, 64), and
`isize`/`usize` (signed/unsigned target pointer width `w_ptrsize`, 32 or 64 as
fixed by the selected target profile and included in the target-profile digest
of every VC). `bigint` is the specification/ghost `Int` type and has no runtime
representation or machine width. The width and signedness of every executable
operand and result come from its checked semantic type in the session-owned
`SemanticTypeStore`, never from literal spelling or a default target guess;
`isize`/`usize` resolve `w_ptrsize` from the selected target profile digest.
Mixed-width or mixed-signedness operands follow the checker's existing
conversion rules; the VC records every implicit widening/narrowing conversion
as an explicit `of_int`/`to_int` or extension conversion with its own
obligation. No binary operation in the VC combines operands of different
`(w, signed)` without an explicit conversion.

**Executable arithmetic model.** The VC models executable `+`, `-`, `*`, and
unary `-` as `BitVec(w, signed)` modular operations, so a wrap is defined and
exact (never undefined behavior and never an implicit panic). On top of that
unchanged model, verification emits an `integer_overflow` proof obligation in
exactly these cases:

- An explicit checked operation or runtime check present in the executable
  MIR: the VC proves the check's condition holds on every path reaching it; a
  refuted or unknown condition takes the existing panic edge, not a silent
  wrap.
- An operation whose result is used in a context that claims exact mathematical
  equality: a contract/refinement/interface-`view` comparison between the
  machine result and `Int` arithmetic, a bounds/index proof, a conversion, or
  a spec-to-exec `of_int` boundary. The VC proves
  `min(T) <= result_Int <= max(T)` for signed `T`, or
  `0 <= result_Int <= 2^w - 1` for unsigned `T`, and unary `-x` proves
  `x != min(T)` for signed `T`; failure or lack of proof is `ZOM5213
  IntegerOverflowNotProved` (`refuted` or `unknown`). If the contract instead
  states a modular relation through `to_bits`/`from_bits`, the modular model
  discharges it directly without a no-overflow obligation.
- Ordinary modular arithmetic with no exactness claim has no overflow
  obligation; its result converts to `Int` through `to_int` and therefore
  reflects the wrapped value exactly. A language-wide overflow-panic rule is
  not part of this RFC.

- Integer `/` and `%` require the existing dominating guard `d != 0`
  (`ZOM5214 DivisionByZeroNotProved`). Signed division truncates toward zero
  and signed remainder has the sign of the dividend: `q = trunc(a / d)` and
  `r = a - q * d`, so `(-7) / 2 == -3` and `(-7) % 2 == -1`. For signed `T`,
  `a / -1` and `a % -1` additionally prove `a != min(T)`; for unsigned `T`,
  only `d != 0` is required. Zero divisors are never treated as total.
  RFC 0021 (`docs/rfc/0021-target-aware-lir-and-llvm-translation.md`) defines
  the target semantics: division by zero, signed minimum divided by negative
  one, invalid shift counts, and out-of-range conversions must be guarded by
  explicit dominating CFG edges in executable MIR before the unchecked
  instruction, and the verifier reconstructs exactly those dominating-edge
  predicates rather than accepting a free-form "guarded" annotation. The
  current production path emits RFC 0006 panic/forced-unwrap edges and
  explicit source runtime checks where present, but does not yet synthesize
  the RFC 0021 division/remainder/shift/cast dominating CFG guards or admit
  general executable division as a verified shape; Phase 1 must emit those
  explicit guard blocks (or reject the shape as unsupported) before a division
  obligation can be claimed proved. Until that lowering lands, `checked_div`
  below is an admission target for Phase 1 and no verifier may assume its
  source-level `requires` or `if` as a substitute for the required executable
  CFG guards.
- Shift counts `s` in `a << s`, `a >> s`, and `a >>> s` satisfy
  `0 <= s < w` (`ZOM5215 ShiftCountNotProved`); RFC 0021 requires an explicit
  dominating CFG guard in executable MIR, which the verifier must reconstruct
  from the exact compare/boolean/branch edges, and an out-of-range shift is a
  guarded runtime failure, not a masked shift. The current production lowering
  does not yet synthesize general checked shift guards; Phase 1 emits them (or
  rejects the unsupported shape) before proving the obligation. The shift
  itself is a bit-vector operation: `<<` discards high bits beyond width `w`,
  `>>` is arithmetic sign-extending for signed integers and logical
  zero-filling for unsigned integers, and `>>>` is always logical zero-filling.
  Bitwise `&`, `|`, `^`, and `~` operate on the two's-complement bit pattern
  of width `w`.
- Comparisons and equality interpret the bit pattern as signed for signed
  types, unsigned for unsigned types, and bitwise for equality. `**`
  (exponentiation) is admitted only where the target lowering admits it; an
  unsupported executable shape is a capability rejection, not a machine
  operation with undefined semantics.
- Every executable cast (`as`, `as?`, `as!`) and every `of_int` boundary
  generates its own range/validity obligation as specified below. A proof of
  the function's `ensures` clause does not discharge any machine safety
  obligation.

**Contract and specification arithmetic.** In contract/spec/ghost expressions,
an integer literal without an `n` suffix is an `Int` literal; an `n` suffix is
the existing `bigint` literal. Every machine integer value read by a contract
is converted with `to_int(x, T)` and every integer operation in the contract
is performed in unbounded `Int`. `+`, `-`, `*`, and unary `-` never wrap,
truncate, or overflow. `Int` `/` and `%` use the same truncation-toward-zero
and dividend-sign remainder semantics as signed machine division, and require
`d != 0` as a definedness obligation (`ZOM5214`). `Int` has no bit width,
signedness, shift count, or overflow obligation; bitwise and shift operators in
a contract/spec expression require operands converted to a `BitVec(w, signed)`
domain, as described next.

**Spec-promoted `pure total fn` arithmetic.** A spec-promotable `pure total fn`
body is lifted to the exact `Int` domain at its call sites in contracts: every
machine integer parameter is read through `to_int(x, T)`, every arithmetic
operation in the lifted body is exact `Int` arithmetic, and the result crosses
back through `of_int(v, T)` with an explicit range obligation. Promotion is
admitted only when the verifier proves, for every path under the function's
`requires` and parameter refinements, that each executable operation is
overflow-free/exact and every conversion is in range (the explicit safety
boundary); otherwise the function is not spec-promotable and a spec/proof call
is rejected with `ZOM5402`/`ZOM5403` rather than silently using wrapped
semantics. The lifted body carries the same definedness obligations as a
`spec fn`; a division, shift, or index inside a promoted body keeps its
dominating-guard or definedness obligation.

**Conversion boundary.** The canonical VC has four explicit conversions and no
implicit `Int`/`BitVec` arithmetic:

- `to_int(x, T)` maps a machine integer value `x` of type `T` to `Int`; it is
  total on the type's value range and is the identity on `bigint`.
- `of_int(v, T)` maps an `Int` to machine type `T` through explicit branches:
  the **normal** branch requires `min(T) <= v <= max(T)` (or the unsigned
  range) and produces the machine value; the **overflow/empty** branch is used
  only by a checked conversion (`as?`, which yields `null`) and carries the
  complement condition; the **panic** branch is used only by a checked
  conversion with a panic edge (`as!`, or an explicit checked assignment/assert
  that takes the panic boundary). An `of_int` crossing with no normal branch
  proved and no runtime check is rejected, never silently wrapped. For every
  machine value `x`, `of_int(to_int(x, T), T) == x` is the roundtrip law; for
  every `v` in range, `to_int(of_int(v, T), T) == v`.
- `to_bits(x, T)` maps a machine value to `BitVec(w, signed)` with `w` and
  signedness fixed by `T`; `from_bits(T, bv)` maps back. `to_int` of
  `from_bits(T, bv)` is the two's-complement signed or unsigned interpretation
  of `bv` according to `T`.
- The only permitted crossing sites are: `to_int` at an exec-to-spec operand
  boundary (including a contract reading a parameter, `res`, `old(...)`,
  `final(...)`, or a ghost snapshot); `of_int` at a spec-to-exec assignment, return, argument, or
  refinement coercion when such a boundary is admitted; `to_bits`/`from_bits`
  at a bitwise or shift operator; and the explicit cast branches below. No
  arithmetic operator in a contract silently enters `BitVec(w)`, and no
  machine operator silently enters `Int`.

**Bit-vector width and signedness.** `BitVec(w, signed)` is always a pair of
width `w` and signedness `signed` (never an untyped bit-vector). Bitwise
operators preserve `(w, signed)` of their operands; mixed widths/signedness
require an explicit conversion first. Shift counts are `Int` values satisfying
`0 <= s < w`; the result has the left operand's `(w, signed)`. A `BitVec`
comparison uses signed order for `signed = true` and unsigned order for
`signed = false`; equality compares the `w`-bit pattern. An integer value used
with `&`, `|`, `^`, `~`, `<<`, `>>`, or `>>>` in a contract is first converted
through `to_bits`; an integer value used with `+`, `-`, `*`, `/`, `%` in a
contract is `Int` through `to_int`. No implicit conversion between the two
domains is permitted in the VC.

**Entry guard equivalence with mathematical predicates.** A runtime guard
inserted for a `requires` clause or refinement predicate is executable machine
code, but the predicate it establishes is the canonical mathematical predicate
over `Int` with explicit `to_int`/`of_int` conversions. A guard must neither
admit an input that violates the mathematical predicate nor reject a valid
boundary input that satisfies it. For a **public entry guard** (public/exported
entry, cross-package entry, function-value/closure entry, constructor entry,
module initialization entry, and oracle entry), the verifier therefore proves
the exact bidirectional equivalence `guard_success <==> P_math(arguments)`.
For an **internal guarded edge** only, a one-way sufficient condition
`guard_success ==> P_math(arguments)` is permitted because the path condition
already constrains the edge; an internal edge may instead prove the stronger
bidirectional equivalence. A modular machine evaluation of the guard does not
by itself establish the mathematical predicate. For example, for an `i32`
parameter `x`, a guard lowering `x + 1 <= 0` as modular machine addition
evaluates true at `x = 2147483647` (the `i32` maximum) while the mathematical
predicate `to_int(x) + 1 <= 0` is false, so that guard is rejected. An
over-strict public guard is also rejected: for `requires { x >= 0 }`, a guard
`x > 0` accepts no invalid input but rejects the legal boundary value
`x == 0`, so `guard_success <==> P_math` fails. The compiler admits a guarded
edge only when one of the following holds:

- the guard is evaluated in exact mathematical form (for example a
  comparison/boolean guard whose operands are exact or already range-constrained
  and which performs no wrapping arithmetic), and the verifier proves the
  required equivalence (bidirectional for a public entry guard, or the
  admitted internal direction);
- the guard uses machine arithmetic and the verifier proves, on every path
  reaching the guard, that every arithmetic operation is overflow-free/exact
  and every conversion is in range, so the machine result maps through
  `to_int` to the canonical mathematical term; or
- the guard is statically proved to imply the canonical predicate (or, for a
  public entry guard, to be equivalent to it) from the caller's path condition
  and argument values, with no reliance on the callee's own entry facts.

The verifier emits an `entry_guard_equivalence` obligation proving
`guard_success <==> P_math(arguments)` for public entry guards (and
`guard_success ==> P_math(arguments)` only for internal guarded edges),
together with the guard's definedness and machine-safety obligations; failure
to prove equivalence rejects the edge with `ZOM5011 EntryGuardNotEquivalent`.
A guard is ordinary executable code and must not rely on the callee's
`requires` or other entry assumptions; a false guard takes the RFC 0006 panic
boundary (or the empty/`null` branch for `as?`) before the body executes. A
source predicate written with wrapping machine arithmetic must be rewritten to
an exact guard (for the example above, `x <= -1`) or carry a proved
no-overflow condition; otherwise the compiler refuses the guarded edge rather
than assigning the mathematical predicate as a static premise.

**Logical operator definedness and clause order.** Definedness is
syntax-directed, with short-circuit conditions matching evaluation order:

- `A && B` is defined iff `def(A)` and (`A` is true implies `def(B)`); `B` is
  evaluated only when `A` is true. Thus `x != 0 && 10 / x > 0` is defined for
  every `x`: when `x == 0` the left operand is false and `10 / x` is not
  evaluated, while `10 / x > 0 && x != 0` is undefined at `x == 0` because the
  division is evaluated first.
- `A || B` is defined iff `def(A)` and (`A` is false implies `def(B)`); `B` is
  evaluated only when `A` is false.
- `A ==> B` is defined iff `def(A)` and (`A` is true implies `def(B)`); when
  `A` is false the implication is true without requiring `B` to be defined.
  `A <==> B` is defined iff `def(A) && def(B)` because both truth values are
  needed; it is not made vacuously true by an undefined operand.
- `forall(x: T) { P(x) }` and `exists(x: T) { P(x) }` are defined iff the
  binder type and refinement domain `T` are well-formed (with an empty
  refinement domain rejected by `ZOM5103`) and for every `x` in the domain
  `def(P(x))`; neither
  quantifier may instantiate an undefined term, and `exists` cannot be
  satisfied by an undefined witness.
- A ternary `A ? B : C` is defined iff `def(A)` and (`A` is true implies
  `def(B)`) and (`A` is false implies `def(C)`); `A ?? B` is defined iff
  `def(A)` and (`A` is null implies `def(B)`).

Contract clause lists are conjunctions but clause order never creates an
assumption: every clause is checked against the same entry or exit state, and
a later clause may not use an earlier sibling clause's truth to make its own
partial operations defined. Definedness dependencies must be written
explicitly inside one formula with `&&` or `==>`. Canonical fingerprint
sorting therefore preserves semantics; a source clause that relies on sibling
clause order is rejected with `ZOM5219 DefinednessNotProved`. Within a `&&`
chain, left-to-right source order is semantically significant for
short-circuit definedness; canonicalization may reorder conjuncts only when
the verifier proves their definedness is independent.

**Guarded definedness.** Every partial operation in a contract, proof, or VC
formula is defined only under its explicit definedness condition: division and
remainder require `d != 0` (and the signed minimum case as above), shift counts
require `0 <= s < w`, `of_int` requires the normal-branch range, indexing
requires `0 <= i < length`, and refinement coercion requires the predicate.
The VC generator emits a definedness obligation for every such subexpression
before using the enclosing formula. An undefined subexpression never makes an
implication, conjunction, disjunction, or quantified formula vacuously true or
false: `A ==> B` cannot be discharged by making `A` ill-defined, `forall` and
`exists` instantiate only on defined terms, and a definedness obligation that
is refuted or unknown makes the enclosing obligation `refuted` or `unknown`
respectively and emits `ZOM5219 DefinednessNotProved`. In an exec expression,
the definedness condition is the existing dominating guard or the new
machine-safety obligation; in a contract/spec expression, it is a side
obligation of the same VC.

**Cast branches.** `as`, `as?`, and `as!` follow RFC 0005/0006 and Chapter 03,
and each branch is explicit in the VC:

- `as` is the guaranteed conversion. The admitted cases are integer widening
  (exact `to_int` relation, zero/sign extension), `f32 -> f64`, reference to raw
  pointer and mutability-removing pointer conversions, `T -> dyn I` coercion,
  `dyn I -> dyn J` upcast, success injection `T -> T | E`, and
  `null -> T | null`. It has no runtime failure branch. Pointer/reference/dyn
  cases carry the ownership, loan, alignment, and vtable assumptions from the
  existing verified facts rather than an invented arithmetic model. A
  conversion outside the guaranteed table is a compile-time error, not a
  proof obligation.
- `as?` is a runtime-checked conversion with two explicit branches. For integer
  narrowing `x as? T`, the normal branch requires
  `min(T) <= to_int(x, S) <= max(T)` and produces `of_int(to_int(x, S), T)`;
  the empty/failure branch produces `null`. For `f64 as? f32`, success requires
  the value to be in the representable `f32` range (and not an unrepresentable
  non-finite value according to the profile), with the failure branch producing
  `null`. For `any as? T`, success is the runtime type-tag match and failure is
  `null`. For `T | E as? T`, success selects the success role and failure
  selects the residual role. For raw-pointer-to-reference casts, the success
  branch requires non-null and aligned according to the unsafe/ownership facts
  and failure produces `null`. Both branches must establish the enclosing
  contract; `as?` never panics.
- `as!` performs the same runtime check as `as?` but its failure branch is a
  panic edge, not a residual error exit. The success branch carries the normal
  postcondition; the panic branch follows the panic semantics below and is not
  constrained by `ensures` or `ensures raises`. `as!` generates the same
  range/tag/alignment obligation as `as?`.

`f32`/`f64` contracts use a bit-level IEEE-754 model only when the selected
verification profile admits it; arithmetic reasoning over floats that the
solver cannot discharge is `unknown_incomplete`, never `proved`. `bigint`
values in specification/ghost code are unbounded and never subject to machine
overflow; executable arithmetic stays fixed-width and crosses only through the
explicit `to_int`/`of_int` boundary.

**Machine safety per proof path.** For each proof path, the VC generator emits
obligations for every executable operation on that path for guarded division,
remainder, shift count, bounds, cast validity, panic reachability, and
no-overflow where exactness is claimed, in addition to the function's
pre/postcondition and invariant obligations. A postcondition stated over `Int`
does not excuse an exactness mismatch in the executable implementation:
`res == n * (n + 1) / 2` in a contract uses mathematical multiplication, while
the body's `total + i` is modeled as `i32` modular addition and its `to_int`
conversion reflects a wrap; the VC either proves no wrap (`ZOM5213`) or the
postcondition is refuted/unknown. A proved machine safety obligation may
authorize removal of the corresponding runtime check only through a verified
fact that matches the exact lowered operation and carries a checked proof
certificate (Phase 3 bounds elimination is the closed-proof case; no source
assumption and no unchecked solver UNSAT may authorize removal). An unproved
machine safety obligation keeps its runtime check or fails publication if the
lowered slice has no runtime check.

**Panic semantics.** A panic edge (failed runtime `assert`, `!!`, `as!`, a
failed explicit checked operation, a failed division/shift/bounds guard, or
another RFC 0006 panic boundary) aborts/terminates through the RFC 0006 panic
boundary. It is neither a normal return nor a residual `raises` exit: `ensures`
and `ensures raises` do not constrain it, cleanup runs as required by RFC
0006/0007, and a `total` function must prove every reachable panic edge
unreachable (or reject the declaration) rather than treating a panic as a
successful exit. A `pure` function without `total` may panic or diverge; `pure`
alone promises only the absence of observable side effects.

### Refinement Types

Refinement types are lightweight, nominal aliases over a carrier type plus a
single-value predicate. They are declared with the existing `alias` form plus a
braced `where` refinement clause:

```ebnf
AliasDeclaration ::= ModifierList 'alias' MemberIdentifier TypeParameters?
                     '=' TypeExpression RefinementClause? ';'
ReservedConstGenericAlias ::= ModifierList 'alias' MemberIdentifier
                     '<' ConstGenericParameter
                     ( ',' ConstGenericParameter )* '>'
                     '=' TypeExpression RefinementClause? ';'
ConstGenericParameter ::= 'const' Identifier ':' TypeExpression
RefinementClause ::= 'where' ContractBlock
OrdinaryParameter ::= OuterAttributeList? Identifier ':' TypeExpression
                      RefinementClause? Initializer?
```

Alias refinement predicates bind the refined value through the distinguished
identifier `it` (`alias NonZeroUsize = usize where { it != 0 };`,
`alias Percent = i32 where { 0 <= it && it <= 100 };`, and
`alias NonEmptyVec<T> = T[] where { it.len() > 0 };`). `it` is an ordinary
binder name for aliases, not a keyword. A parameter refinement
`p: T where { P }` binds the parameter name `p` directly
(`high: i32, value: i32 where { 0 <= value && value <= high }`); the predicate
may refer to the parameter itself and to earlier parameters in the same
parameter list, a later parameter is not in scope, and `it` is rejected in a
parameter refinement with `ZOM5507 ParameterRefinementBinderInvalid` (the
author writes the parameter name, not `it`). A cross-parameter relation on a
later parameter is written on that later parameter's refinement clause or as a
`requires` clause. The predicate must be a pure spec expression (no exec calls,
no mutation, no I/O).

Container refinements (`NonEmptyVec<T>` and similar aliases or parameters over
fixed arrays, sequences, sets, maps, or container carriers) state their
predicate over the carrier's specification observables such as `it.len()` or
`it.contains(v)`. Such a predicate is runtime-guardable only when the carrier
has an admitted executable length/observation operation in the current phase
(for fixed arrays, after the Phase 0 fixed-array bounds-check prerequisite
lands; dynamic arrays remain gated); otherwise the refinement is static-only
and follows the static-only rules below. The grammar reserves the const-generic
range alias form
`alias Bounded<const LO: i32, const HI: i32> = i32 where { LO <= it && it <= HI };`.
This syntax is gated on the ZOM const-generic prerequisite slice: until that
slice is implemented, the parser/checker rejects every `const` generic
parameter on an alias with `ZOM5506 ConstGenericRefinementUnsupported`
(fail-closed), never silently accepts it or ignores the bounds. Alias type
parameters otherwise remain type-only, and cross-parameter relations are
expressed with parameter refinement on a later parameter or with `requires`.

The refinement clause grammar is disjoint from the generic `whereClause`
grammar:

- Generic `WhereClause` is
  `where WherePredicate (',' WherePredicate)* ','?`, where each predicate is
  `TypeExpression ':' TypeExpression`; the trailing comma is preserved. It
  appears only after function/class/struct/impl headers.
- `RefinementClause` is `where ContractBlock` and appears only after an alias
  target type or a parameter type. The parser applies the `{`-after-`where`
  rule only in those alias and parameter positions: there, `{` selects
  `RefinementClause` (LL(2)), while a type-expression start selects generic
  `WhereClause`. In generic `WhereClause` positions (function/class/struct/impl
  headers), `{` is never reinterpreted as a refinement clause; an object type
  at predicate start uses the existing type grammar so generic `where { ... }`
  object-type syntax cannot select `RefinementClause`. No production admits
  both clauses, so there is no LL conflict.

A refinement alias creates a refinement type that is a subtype of its carrier:
`NonZeroUsize` coerces to `usize` without obligation, while `usize` to
`NonZeroUsize` emits a proof obligation `it != 0`. Refinement types erase to
their carrier in HIR/MIR/LIR and have no runtime representation.

**Proof-carrying construction.** A refinement value may enter the refinement
type only through a proof-carrying construction point: a function return whose
`ensures` establishes the predicate, an assignment/initializer/argument whose
current path condition proves the predicate, a pattern or flow fact that
establishes the predicate, or an explicit checked conversion. `as`, `as?`, and
`as!` never construct a refinement type without the corresponding predicate
obligation; `as?` returns `null` on a failed predicate check and `as!` panics on
failure. No unchecked constructor or `from_unchecked` surface is introduced.
A predicate over a carrier is evaluated with `to_int`/`to_bits` at the carrier
boundary as specified by the integer-domain rules; the constructed value itself
remains the carrier's machine representation.

**Runnable and static-only predicates.** A refinement predicate is
**runtime-guardable** only when it is a pure expression over the refined value
(and, for a parameter refinement, earlier read-only parameters) that the
existing executable expression subset can evaluate without `forall`, `exists`,
`old`, `final`, ghost reads, `spec fn` calls, `unsafe`/`extern` calls, or
unverified calls, and whose evaluation itself has all its definedness
obligations discharged or guarded. A runtime-guardable predicate may call a
spec-promotable `pure total fn` as executable pure code only when that
function's own body is runtime-guardable and total; otherwise the call makes
the predicate static-only. A predicate outside that
subset is **static-only**: a value of that refinement type can be produced only
by a static proof-carrying construction point, and no executable guard can be
synthesized for it. Static-only refinement types may not be exported across an
unverified boundary and cannot be converted to an unannotated function-value
parameter without a proof; an entry edge that cannot statically prove a
static-only predicate is rejected with `ZOM5008 EntryPreconditionNotGuardable`
rather than assuming the predicate.

**Trust and unverified boundaries.** Refinement predicates are erased, so a
refinement value passed to unverified code (Level 0, an unverified helper, an
`extern` function, or an `unsafe` operation) guarantees only its carrier type
across that boundary. Returning from unverified code into a refinement type
requires a proof of the predicate at the return boundary; when the source is
an `extern` declaration or an unverified declaration whose body cannot be
checked, that predicate is an explicit assumption with a stable
`assumption_id` and canonical resolved proposition in `verify-manifest.json`,
and it is never usable to authorize bounds-check elimination. A
refinement-typed `extern` return, an `#[verify(assume)]` declaration, or a
raw-pointer/unsafe conversion cannot manufacture a refinement fact without such
an assumption or a checked proof. Passing a refinement value to an `extern`
parameter erases the predicate; the callee receives only the carrier and any
contract must say so explicitly.

RFC 0022 flow-sensitive narrowing is planned to integrate with refinement
types once its implementation slice lands. RFC 0022 is ACCEPTED with
`implementation: TBD`; the current checker publishes `PatternRefinementFact`,
not the planned `CheckedFlowRefinementFact`. When the RFC 0022 transfer solver
and `CheckedFlowRefinementFact` map land, a checker-proved stable binding that
satisfies a refinement predicate on a control-flow path (for example
`if (x != 0)`) will publish the verified effective type or refinement fact that
lets the use be treated as the refinement type without an additional runtime
check; assignment, mutable capture, or an unstable binding invalidates the fact
under the RFC 0022 rules. Until that slice lands, refinement obligations use
the current facts and path conditions and must not claim a flow-refinement fact
that does not exist. An empty refinement domain (predicate unsatisfiable) is
rejected with `ZOM5103 EmptyRefinementType`; an unsatisfiable parameter
refinement is also rejected by the vacuity check of its enclosing callable.

### Function And Method Contracts

Contract clauses are conjunctions. Every clause carries a braced
`ContractBlock`; top-level commas inside a block are conjunctions and a trailing
comma is permitted. `requires { P }` clauses are assumed at function entry and
must be proved at every call site. `ensures (res) { P }` binds `res` to the
return value on normal return; `ensures { P }` is admitted for `unit` returning
callables. `ensures raises (err) { P }` binds `err` to the residual error value
on a `raises` exit. A function with a `raises` clause and both
`ensures (res)` and `ensures raises (err)` has a two-exit postcondition:

- normal return: `ensures (res)` holds, and cleanup obligations of RFC 0006/
  0007 are discharged;
- residual exit: `ensures raises (err)` holds, the residual value is the
  declared error role, and cleanup runs as required by RFC 0006;
- panic/abort (`!!`, failed `assert`, forced cast, a failed explicit checked
  operation, or a failed divide/shift/bounds guard) is not a residual exit and
  does not carry a normal postcondition; panic boundaries remain RFC 0006's
  contract. Ordinary modular `+`/`-`/`*` wrapping is not a panic.

A complete positive `ensures raises` example is:

```zom
const I32_MIN: i32 = -2147483648;

fn checked_div(a: i32, b: i32) -> i32 raises str
    ensures (res) { b != 0 && res == a / b }
    ensures raises (err) {
        (b == 0 && err == "divide by zero") ||
        (a == I32_MIN && b == -1 && err == "overflow")
    }
{
    if (b == 0) {
        return "divide by zero";
    }
    if (a == I32_MIN && b == -1) {
        return "overflow";
    }
    return a / b;
}
```

The declared `I32_MIN: i32` constant supplies the `i32` lower-bound value in
real ZOM syntax (rather than an associated-constant spelling). The two explicit
branches dominate the executable `a / b` and establish the RFC 0021 CFG guard
facts `b != 0` and `!(a == I32_MIN && b == -1)` on the remaining path; the
comparisons are exact machine comparisons with no wrapping arithmetic. The
success clause is checked only on the normal return, the residual clause only
on the `raises` exit, and the machine division obligation and the definedness
of `a / b` in the success postcondition are discharged from those dominating
facts. No `requires` clause is used to smuggle in the division guard: the
guards are executable control-flow edges, and the production lowering must emit
them before this example is claimed proved.

`old(e)` and `final(e)` are valid only in `ensures` and `ensures raises`
clauses and evaluate `e` in the call's entry state and at the end of the
observed borrow/region respectively; `final` outside postconditions is
`ZOM5005 FinalOutsidePostcondition`, and illegal nesting (`final(final(...))`,
`old(final(...))`, `final(old(...))`) is `ZOM5012 FinalNestingInvalid`. In a
method, `this` in postconditions denotes the final receiver state and
`old(this)` the entry receiver state. For an admitted `&mut T` parameter of a
function that does not return a borrow, the borrow region ends at the callee's
normal return, so the postcondition states `*x == final(*x)`; `old(*x)` is the
entry value and ownership prophecy facts supply the frame relation without
extra heap-frame annotations. Returned mutable borrows are first-class in the
grammar; the reserved shape is written as

```zom
mutating fn get_mut(this, idx: i32) -> &mut T
    requires { 0 <= idx && idx < this.view().len() }
    ensures (ret) {
        0 <= idx && idx < old(this.view()).len() &&
            *ret == old(this.view())[idx],
        0 <= idx && idx < old(this.view()).len() &&
            final(this.view()) == old(this.view()).update(idx, final(*ret))
    }
{
    ...
}
```

Phase 2 keeps returned mutable borrows excluded from prophecy reasoning with
`ZOM5706 ProphecyShapeUnsupported` fail-closed; Phase 3 unlocks the
returned-borrow encoding (see the prophecy section). In an `init` or constructor,
the postcondition may refer to `this` fields; the constructor must establish
the type invariant at every normal exit. A bodyless non-interface declaration
(`;`) is legal only when it is `extern`, `abstract`, or carries
`#[verify(assume)]`; a plain bodyless declaration is rejected with `ZOM5004
BodylessDeclarationRequiresAssumption`. Interface method signatures, interface
`spec fn` declarations, and abstract class/struct method declarations are
interface-like obligations checked against every implementation; they are not
assumptions and are not listed in the manifest. `extern` and
`#[verify(assume)]` declarations are assumptions: their contracts are trusted
summaries, every declaration is recorded in `verify-manifest.json`, and a
proof that depends on one inherits its `assumption_id` transitively.

**Entry edges.** A callable with a `requires` clause or a refinement-typed
parameter has an entry predicate equal to the conjunction of its `requires`
clauses and all parameter refinement predicates (with parameter refinements
evaluated on the entry arguments). Every edge into its body is an entry edge
and must be one of:

- **Statically proved edge.** An internal call site, function-value call,
  closure call, constructor call, or generic instance proves the entry predicate
  from the caller's current path condition and argument values before entering
  the body.
- **Guarded edge.** When the entry predicate is runtime-guardable (as defined
  for refinement predicates), the compiler inserts an executable guard at the
  boundary that evaluates the entry predicate on the entry arguments; a false
  guard takes the RFC 0006 panic boundary (or, for a checked `as?` conversion,
  the empty/`null` branch) before the body executes. The guard is ordinary
  executable code with its own definedness and machine-safety obligations and
  must not rely on the callee's preconditions. Guard success must imply the
  canonical mathematical entry predicate under the entry guard equivalence rule
  in the integer-domain section: a modular machine evaluation of a wrapping
  expression is never accepted as a proof of the mathematical predicate, and
  only exact evaluation or a proved overflow-free/exact machine evaluation is
  admitted; otherwise the edge is rejected with `ZOM5011
  EntryGuardNotEquivalent`. An entry edge from an unverified or Level 0 caller
  uses a guarded edge when the predicate is runtime-guardable and equivalent
  and is otherwise rejected.
- **Rejected edge.** If neither a static proof nor an executable guard is
  available, the compiler rejects the edge with `ZOM5007
  EntryPreconditionNotProved` or `ZOM5008 EntryPreconditionNotGuardable`.
  Exported/public entry points, cross-package callers, external callers,
  module initialization, and `#[verify(property|fuzz|repro)]` oracle entries
  are entry edges too: a public/exported callable with a non-guardable entry
  predicate is rejected unless the entry is statically discharged; a
  function-value conversion of a callable with an unguarded precondition is
  rejected with `ZOM5009 FunctionValuePreconditionUnsupported` unless wrapped
  in a guard or proof; oracle functions must have no `requires` or
  refinement-typed parameters (`ZOM5010 OracleEntryContractForbidden`).
  `extern` declarations are trusted summaries, not entry edges into a verified
  body.

A guarded edge establishes the entry predicate at runtime, so facts proved
under `requires` are valid after the guard; a statically proved edge establishes
it without runtime cost. An entry edge that is unproved, unguarded, or rejected
never becomes an implicit assumption, and no fact derived from such an entry
may authorize bounds-check elimination. A guard that uses wrapping machine
arithmetic without an equivalence/no-overflow proof is not a guarded edge even
if its condition is syntactically true on some inputs. Boundary entries into
methods and functions with receiver or borrowed-object invariants additionally
require the matching invariant establishment credential defined in the
invariants section; an entry without that credential does not receive the
invariant as a premise.

**Summary admission.** A call site may use a callee's behavioral summary only
when the summary is published and audited:

- For an ordinary verified declaration, the summary is its `VerifiedContractFacts`
  record published in the current session's module interface, with a matching
  interface revision and contract fingerprint. A callee whose contract failed
  well-formedness or vacuity checking, or whose module is not verified, has no
  behavioral summary.
- For a Level 0 or private unverified declaration with no contract, the caller
  has only its type/refinement signature; it may not assume a postcondition,
  purity, termination, or frame. A proof that needs such behavior is
  `unknown_incomplete`, not `proved`. A call to a contract-bearing callee is
  still an entry edge and follows the proof/guard/reject rule above.
- For an `extern` or `#[verify(assume)]` declaration, the declared clauses are
  an explicitly trusted summary listed in the manifest; they may discharge
  obligations under their assumptions, but no fact derived from them may
  authorize bounds-check elimination. A published summary carries its full
  assumption closure and every consumer inherits that closure; no consumer may
  drop an assumption ID.
- For an interface, abstract, or `dyn`-dispatched method, the published
  interface summary is assumed at calls only after Liskov verification and only
  for the interface's declared contract, abstract model, and abstract frame.
  Each concrete implementation reachable in the verified package closure is
  checked against that summary, including its mapped concrete write set
  against the abstract frame and its implementation credential binding the
  executable body, erased revision/coverage, and verification result. An
  unverified implementation cannot be reached through a verified interface
  summary; cross-package implementations are admitted only through an imported
  verified interface summary and matching credential in the link plan (see the
  interface section for the open-world rule).
- Within one recursion group (a call-graph strongly connected component), the
  members' contracts are verified together and may be used as induction
  hypotheses for calls inside the same SCC. For partial correctness this
  assumes only the simultaneously checked contracts. For `total`, every member
  of the SCC declares a `decreases` measure in one shared well-founded relation
  (the same lexicographic nonnegative `Int` tuple relation and arity for the
  group). Each invocation of a member evaluates its `decreases` expression on
  its entry arguments once and freezes that value as a ghost constant
  `M_entry` for the invocation; the frozen value never changes as the body
  mutates locals or borrowed storage. At every intra-SCC call edge from caller
  `f` at a call point to callee `g`, the verifier proves that `g`'s entry
  measure, evaluated on the call arguments at the call site, is non-increasing
  relative to `f`'s frozen invocation-entry measure `M_entry` in that relation
  (`M_callee <= M_entry`), and that every basic cycle in the SCC contains at
  least one strict-decrease edge (`M_callee < M_entry`). It must not compare the callee's entry measure against `f`'s
  mutable pre-call state value. Comparing against a mutable pre-call value
  would let a recursive body change its own measure from `0` to `1` and then
  call itself with a freshly constructed measure `0`, satisfying each edge
  locally while recursing forever. A proof that uses the pre-call value instead
  is accepted only if it separately proves, on every path from `f`'s entry to
  the call, that the pre-call measure is monotonically non-increasing relative
  to the frozen `M_entry` (`M_precall <= M_entry` in the shared relation), and
  the callee edge still proves `M_callee_entry < M_precall`; the frozen entry
  measure remains the outer bound. A group with mixed or incompatible measures
  is rejected with `ZOM5211 TerminationNotProved`. No cross-SCC call may use an
  unverified summary, and no circular assumption may establish totality.

**Call-site rule and independent exits.** At a call site, the caller proves
the callee's `requires` and entry refinements from its current path condition
and argument values, or inserts an executable guard as described by the
entry-edge rule. The caller then uses the callee's success and residual
summaries independently. Each branch summary defines a caller-observable
`may_write` set: for an ordinary callee, the places its verified write events,
loans, regions, and escape facts permit to change on that branch; for an
interface/`dyn` callee, the interface's abstract frame mapped to abstract
observable places; for a call with an absent or unknown frame, every
caller-observable mutable place (including `&mut` parameters, `this`/receiver
state, reachable fields, and admitted mutable globals). On either branch, the
caller **invalidates** every caller-observable mutable place in `may_write` and
replaces it with a fresh symbolic value before applying the branch assumptions.
Every caller-observable mutable place outside `may_write` is preserved with its
entry value only when the summary proves the corresponding frame relation; a
place whose preservation is not proved is treated as may-write and invalidated.
There is no rule that havocs places outside a frame: invalidation is confined
to `may_write`, and preservation outside `may_write` is a proved frame fact,
not an arbitrary fresh value. A call whose summary is absent or has an unknown
frame sets `may_write` to all caller-observable mutable places; such a call
cannot discharge a prophecy, frame, or bounds-elimination fact.
`pure`/`spec`/`proof` calls do not mutate exec state and have an empty
`may_write` set.

- Success branch: after invalidation, assume `ensures (res)` with `res` fresh
  and `old(e)` substituted by the caller's state at the call, together with the
  callee's success frame relation; fresh values in `may_write` are constrained
  only by `ensures` and the frame relation, while preserved places retain their
  entry values. Prove the caller's postcondition on this branch.
- Residual branch: after invalidation, assume `ensures raises (err)` with
  `err` fresh and `old(e)` substituted by the caller's state at the call,
  together with the callee's residual frame relation. Fresh values in
  `may_write` are constrained by the residual postcondition and residual
  atomicity relation; preserved places retain their entry values. The residual
  value's type must match the callee's verified error role. If the caller
  propagates with `?!`, its own `raises` effect must accept the residual; `!!`
  and `as!` are panic edges, not residual branches. If the caller has no
  residual exit, the residual branch must be impossible or explicitly
  matched/handled. The success postcondition is never assumed on the residual
  branch.
- Panic branch: a call to a function without proven panic-freedom may panic;
  panic is outside the two-exit postcondition and does not satisfy `ensures` or
  `ensures raises`. A `total` call promises no panic and no divergence; a
  `pure` call without `total` promises only no side effects and may panic or
  diverge.

**Failure atomicity and frames.** Dual-exit classification alone does not prove
state atomicity. Every function has a frame relation derived from verified
writes and loans; for each caller-observable mutable place (including `&mut`
parameters, `this`, and fields), the summary records whether `final(place)` may
differ from `old(place)` on the success branch and on the residual branch.
When no `ensures raises` clause describes an allowed residual mutation, the
default residual frame is strong atomicity: `final(place) == old(place)` for
every caller-observable place and every type invariant is restored before the
residual exit. If a residual exit intentionally mutates a place, an
`ensures raises (err)` clause must relate `old(place)` to the final place value
and must preserve type invariants; the verifier generates a residual-frame VC
and cannot infer atomicity from the presence of two exit clauses. Observable
mutations on either path are described by prophecy variables and the
corresponding postcondition. Read-only observations (a shared `&T` borrow, an
`old(...)` snapshot, and an interface `view` model) grant observation without
mutation permission; a contract may read only places it is permitted to
observe, never private state of another type except through `view`.

**Effect qualifiers and termination.** Effect qualifiers are verified as the
Effect layer:

- `pure fn` promises no observable side effects: it may not mutate non-local
  state or borrowed storage, perform I/O, execute `unsafe`/`extern`, or call a
  non-pure function. It may perform recoverable `raises` returns only when
  declared. `pure` alone does **not** promise termination or panic-freedom: a
  pure function may diverge or panic unless it also carries `total` (or has
  proved termination and panic-freedom for a specific context). A `pure fn` may
  call only `pure` functions; calling a non-pure function is `ZOM5607
  PureEffectViolation`.
- `total fn` promises termination without panic on every input satisfying its
  `requires`: every loop has a proved `decreases` measure, every reachable
  panic edge is proved unreachable, every call target has proved termination
  and panic-freedom (`total` or a proved measure/panic proof), and every
  recursive or mutually recursive SCC in the frontend static call graph has
  one shared well-founded `decreases` relation with compatible arity, freezes
  each invocation's entry measure, proves every direct or indirect intra-SCC
  call edge is non-increasing (`M_callee <= M_caller`), and proves every basic
  cycle in the SCC contains at least one strict-decrease edge
  (`M_callee < M_caller`). The link/vtable/dynamic-loader complete call graph
  applies the same non-increasing-edge plus strict-decrease-per-cycle criterion
  to any SCC containing a `total` call edge (see the interface dispatch
  section). A `total fn` may
  have effects allowed by its own context, but a `pure` callee called from it
  must also be proved total (`pure total` or equivalent evidence). Missing
  evidence is `ZOM5602 DecreasesMissingForTotal` or `ZOM5211
  TerminationNotProved`; calling an `extern`/assumed or unverified declaration
  from a `total` function is `ZOM5608 TotalCallsUnverified`; calling a `pure`
  callee without termination evidence from a `total` context is `ZOM5606
  PureCallNotTotal`.
- `spec fn` and `proof fn` are pure and logically total by mode; recursive
  `spec`/`proof` definitions require a proved `decreases` clause. A
  `pure total fn` whose body lies in the pure spec-expressible subset is
  spec-promotable: it remains an exec function and is callable from `requires`,
  `ensures`, `invariant`, `decreases`, `where`, `spec fn`, and `prove`
  expressions (and from other spec-promotable bodies) without duplicating a
  `spec fn`. Its parameters and result cross the `to_int`/`of_int` boundary
  with explicit range/safety obligations (see the integer-domain section); its
  body is transparent in its defining module and opaque across modules unless
  `reveal`ed, and `#[verify(opaque)]` forces opacity even in its defining
  module. An ordinary `fn`, a non-`total` `pure fn`, and a `pure total fn`
  whose body uses non-spec constructs (unsafe/extern, raw pointers, I/O,
  closures/function values, dynamic dispatch, concurrency, mutable globals,
  mutation of borrowed/non-local state, or unproved panics) are not
  spec-promotable; a spec/proof call to them is rejected with `ZOM5402` or
  `ZOM5403`. `proof fn` is proof-callable, not spec-callable.
- Removing `pure` or `total`, or relaxing an interface effect guarantee, is a
  contract weakening; adding a guarantee is a strengthening.

### Class And Struct Invariants

A class, struct, or error type may declare one or more `invariant { ... }`
clauses in its body (no trailing semicolon); entries in a block are conjoined,
and multiple clauses are conjoined. `this` denotes the receiver instance, and
`P` is a pure spec expression over the type's fields and `view`/pure
observables; it may call `spec fn` and spec-promotable `pure total fn`
definitions. The encapsulation law is complete across every member category:

- **Construction.** Every `init`/constructor establishes the invariant on
  every normal exit. A residual `raises` exit from a constructor is exempt
  because no usable object is published; cleanup still runs under RFC 0006/
  0007. An aggregate literal construction of a type with an invariant must
  prove the invariant at the construction point.
- **Encapsulated boundary methods.** Every `public` method, `protected` method
  (callable by subclasses or outside the defining module), interface method,
  `dyn`-dispatched method, and virtual/`override` method assumes the invariant
  at entry and must establish it on every normal and residual exit. Protected
  methods are boundaries because a subclass or external caller can invoke
  them; they cannot leave the invariant falsified across the call boundary.
- **Accessors.** A `get` accessor assumes the invariant at entry and preserves
  it at exit; a `get` accessor cannot mutate through a shared receiver. A
  `set` accessor is a boundary method that must carry `mutating` when it
  writes through `this`, assumes the invariant at entry, and establishes it on
  every normal and residual exit. Interface `get`/`set` property signatures
  impose the same boundary obligations on implementations.
- **Internal methods.** A `private`/default-visibility non-virtual method does
  not receive the invariant as a free entry assumption; it may temporarily
  falsify the invariant inside its body, but it must establish the invariant on
  every normal and residual exit before returning to its caller. An internal
  helper called while a boundary method has temporarily falsified the
  invariant must therefore either restore it before returning or be inlined
  into the same boundary proof; it cannot leak a falsified invariant.
- **Destructors.** A `deinit` assumes the invariant at entry when called on a
  valid object and has no post-state invariant obligation because the object is
  destroyed; it must still obey cleanup and resource-release obligations and
  any declared `ensures raises` residual frame.
- **Virtual dispatch and abstract methods.** An abstract method declares a
  boundary contract without a body; every concrete override must satisfy the
  interface/abstract Liskov rules and the concrete type's invariant at its
  boundary. A `dyn Interface` call assumes the interface contract, abstract
  model, and abstract frame, and never inspects concrete fields; each
  implementation's boundary methods establish its own invariant, and an
  interface method contract must not mention fields of a concrete
  implementation. Every implementation reachable in the verified package
  closure is checked against the interface invariant and frame rules before a
  `dyn` call may use its summary.
- **Escape boundaries.** If `this`, a field, or a reference to a field escapes
  (returned, moved into a call, captured by a closure, converted to a raw
  pointer, or borrowed beyond the method), the invariant cannot be assumed by
  external code while the escape is live. A boundary method must restore the
  invariant before the escape completes. A returned `&mut` to a field is
  reserved in the grammar (`fn get_mut(...) -> &mut T`) but is not admitted by
  Phase 2 prophecy shapes and is rejected with `ZOM5706
  ProphecyShapeUnsupported` fail-closed; Phase 3 unlocks returned-borrow
  encoding. A mutable borrow whose region ends at the callee's normal return
  is admitted, with its invariant restored before the borrow region ends and
  `*x == final(*x)` at return. `unsafe`/raw-pointer escape is outside the invariant
  proof: any type invariant affected by unverified unsafe mutation is treated
  as assumed or unsupported, never as proved.
- **Mutable borrows.** A shared `&T` parameter assumes `T`'s invariant at entry
  only with an establishment credential (below) and cannot mutate it (interior
  mutability through unsafe is unsupported for invariant reasoning). An
  exclusive `&mut T` parameter assumes `T`'s invariant at entry with an
  establishment credential and must establish it at every exit of the borrow
  region: normal return, residual `raises` exit, panic/abort cleanup path,
  lexical scope end, and loop `break`/`continue` where the region ends. A
  method may temporarily falsify the invariant through the borrow only if it
  restores it before the borrow region ends; the final state at region end is
  mapped back to the caller's place. A reborrow inherits the same invariant
  obligation and the same set of exit points for its region.
- **Establishment credentials.** A boundary entry does not assume a receiver,
  `&T`, or `&mut T` invariant merely because the type declares one. The
  verifier requires an immutable establishment credential matching the object
  or loan/region, the type/implementation identity, the invariant digest, and
  the path that established it: a constructor or aggregate literal exit, a
  previous boundary method's exit, a checked aggregate construction, or a
  caller proof. For `dyn` dispatch the credential also binds the concrete
  implementation credential and its invariant proof. Without a valid
  credential (for example an unverified/Level 0 caller, an unsafe raw pointer,
  or a loan whose establishment was not proved), the invariant is not an entry
  assumption; the boundary must prove it from entry facts or report
  `unknown_incomplete`/the relevant diagnostic, never silently assume it.
- **Field visibility.** Public or protected mutable fields that can be written
  from outside the encapsulation boundary are rejected when the type declares
  an invariant; fields must be private or immutable so callers cannot bypass
  the boundary. `mut` class fields are allowed only under the same rule.
- **Error types.** `error` declarations use `ErrorBody = { StructElement* }`
  and inherit the same invariant, constructor, method, accessor, and escape
  rules.

The verifier checks intermediate program points only as needed for safety; it
requires the invariant at the boundaries above and permits temporary
falsification inside a method body, which is what makes internal `mutating`
helpers usable without polluting every intermediate state with the invariant.
A type invariant is never assumed at an arbitrary entry edge or used as a
premise to make a contract vacuously true: it is an entry assumption only at
the encapsulated boundary methods and only after construction/aggregate
literal/checked boundary establishment. An internal method does not receive
the invariant as a free entry assumption; it may rely on the caller's current
proof state and must restore the invariant on every exit. Vacuity checking
includes only the trusted entry facts (parameter ranges, declared parameter
refinements, boundary type invariants, and `requires`), never the invariant as
a conclusion of the body being checked.

### Loop Contracts, Termination, And Bounds-Check Elimination

Loops accept `invariant { P }` and `decreases { M }` clauses (braced
`ContractBlock` payloads; top-level commas in `decreases` separate
lexicographic tuple components in order, and top-level commas in `invariant`
are conjunctions). `P` is a contract expression over the loop's live bindings;
`M` is a well-founded measure over `Int` or a lexicographic tuple of `Int`
measures. A loop carrying a clause has a block body (`LoopClauses
BlockStatement`); the loop condition, invariant, and decreases expressions are
pure expressions with no exec mutation and no effectful or unverified calls
(they may call `spec fn` and spec-promotable `pure total fn`), and a violation
is rejected with `ZOM5609 LoopClauseExpressionMustBePure`. The verifier derives the loop's **writable set** from verified ownership write
events, loans, regions, move paths, receiver state, and call/iterator
summaries. It includes direct bindings, fields, places reached through `&mut`
parameters and reborrows, `this`/receiver state, admitted mutable globals, and
places mutated by an indirect call or iterator step; it is not limited to
bindings directly assigned in source text. Locations proved unchanged on every
path retain their value; every other writable location is invalidated and
re-introduced as a fresh symbolic value when a header is abstracted, keyed by
root place and projection so aliasing borrows and reborrows update the same
location. If a write set is unknown or incomplete (for example an unverified
call or iterator without a summary), the loop is `unknown_incomplete` and never
retains a stale pre-loop value. Loop verification uses three distinct rules
that must not be conflated:

- **(a) Header abstraction.** At a loop header, the verifier represents an
  arbitrary iteration by introducing a fresh symbolic header state over every
  writable location in the writable set (locations proved unchanged keep their
  known value), and assumes `P` and, for the body branch, the loop condition or
  iterator availability on that header state. This header assumption is only
  for proving body and use obligations; it is not the actual post-state of an
  executed iteration and must not be reused as the next header state or as the
  state on an exit transition.
- **(b) Backedge transition.** For every normal backedge (including `continue`
  after the `for` update), the verifier starts from the same actual header
  state, symbolically executes the loop body and update expressions (applying
  call summaries and indirect/borrow/iterator writes to the same locations),
  and obtains the actual post-state. It then proves `P(post_state)` and, when
  `decreases` is present, that `M(post_state)` is strictly smaller than the
  frozen measure of that header state in the shared lexicographic relation
  (and non-negative). The post-state is not replaced by a freshly abstracted
  header state before these checks; fresh symbols are used only when proving
  the next iteration's header obligations. A `break` exits directly and does
  not pass through the backedge.
- **(c) Iterator `yield` and `exhausted` transitions.** For `for-in`, a
  verified iterator summary defines two distinct transitions from the header
  state: `yield`, which performs the probe/`next` step and produces a post-probe
  state plus the yielded element before the body executes, and `exhausted`,
  which performs the final probe/`next` step that reports exhaustion. Both
  transitions may write observable state. The `exhausted` transition must not
  simply reuse `P` from the header: the verifier applies the summary's
  exhausted-probe effects to the header state to obtain the actual exit state
  and proves `P(exit_state)` and the exhaustion predicate on that post-probe
  state. If the exhausted probe can modify an observable place and falsify
  `P`, the natural-exit obligation is refuted; it cannot be discharged from
  the header invariant alone. Iterator availability is assumed only on the
  `yield` branch, and a `for-in` loop without a verified iterator summary is
  `unknown_incomplete`.

Verification obligations are separated by entry, header, backedge, natural
exit, and non-natural exit:

- **Entry.** `P` holds on the entry state before the first iteration (after
  `for` initialization or before the first iterator step). If `decreases` is
  present, every component of `M` is non-negative on the entry state; when no
  `decreases` clause is present, the verifier never assumes `M` is
  non-negative or well-founded.
- **Header and body use.** At the loop header, use rule (a): assume `P` on the
  fresh symbolic header state and assume the loop condition is true (for
  `while`/`for`) or the iterator yield is available (for `for-in`). Assume
  non-negativity of every component of `M` at the header only as an induction
  hypothesis after the entry and backedge preservation obligations below are
  proved; if either obligation is not proved, header non-negativity is not
  available and uses depending on it are `unknown`/refuted, never assumed.
  Every use inside the body (for example an index expression or a division)
  must prove its own precondition and definedness from `P`, the header
  condition, path conditions, and proved premises. The loop invariant is not a
  substitute for an unproved use precondition, and an unproved premise cannot
  be assumed to make a use appear safe.
- **Preservation and updates.** Use rule (b): after the body and all `for`
  updates, every normal backedge (including `continue` after the update)
  re-establishes `P` on the actual post-state, not on a re-abstracted header
  state; the verifier does not assume `P` after the update. Indirect writes
  through `&mut` parameters, calls, or iterator probes are part of the actual
  transition, so a proof cannot carry a stale value across them. A `break`
  exits the loop directly and does not pass through the backedge. `return`,
  residual `raises`, and panic exits leave the function and do not establish
  loop exit facts; a `return` or residual exit carries `P` only if the
  enclosing contract mentions it, and cleanup still runs under RFC 0006/0007.
- **Decrease and induction.** When `decreases` is present, every component of
  `M` is non-negative on every header state (proved by induction from the entry
  obligation and the backedge preservation obligation, never assumed at the
  header without both), and `M` strictly decreases on every backedge according
  to the lexicographic order for a tuple, comparing the actual post-state value
  `M(post_state)` against the frozen measure of the header state for that
  iteration, never against a value mutated earlier in the same iteration. A
  measure that is not well-founded, not non-negative, or not decreasing is a
  refuted obligation (`ZOM5205 DecreasesNotWellFounded`); a non-integral
  measure expression is rejected with `ZOM5603
  DecreasesExpressionNotIntegral`, and a malformed loop clause target is
  `ZOM5604 InvariantTargetInvalid`.
- **Natural exit.** On natural exit (`!cond` evaluated on the header state for
  `while`/`for`, or the iterator `exhausted` transition from rule (c) for
  `for-in`), `P` holds on the actual exit state and the negated loop condition
  (or iterator exhaustion) holds. The invariant is proved by induction from the
  entry and preservation obligations, never assumed at exit without those
  proofs. For `for-in`, exhaustion is an explicit state predicate from the
  iterator summary on the post-probe exit state, not merely the absence of a
  loop iteration and not an automatic consequence of the header invariant.
- **`break` exit.** A `break` exits to the statement after the loop; it does
  **not** establish the negated loop condition, because the loop condition may
  still be true, and a `break` from `for-in` does **not** establish iterator
  exhaustion. The verifier emits a separate `break` exit obligation that `P`
  holds at the break point (and only path conditions from the enclosing
  branches hold); the post-loop code may assume `P` only from the natural-exit
  edge and from each `break` edge that established it, and may assume `!cond`
  or iterator exhaustion only on the natural-exit edge. A `break` inside a
  branch uses that branch's path conditions and does not inherit any future
  iteration's facts.
- **Termination.** A `total fn` requires a `decreases` measure for every loop
  and every recursive call; missing evidence is `ZOM5602`. A non-total
  function may use `decreases` to prove termination for that loop/function
  without declaring totality. Every call from a `total` function must target a
  `total` or proven-terminating function; every recursive call edge in a
  recursive SCC uses the group's shared well-founded relation and compares the
  callee's entry measure on the call arguments with the caller's frozen
  invocation-entry measure as specified in the summary-admission rules, never
  with a mutable pre-call value. Calls to `extern`/assumed or unverified
  declarations are not admitted in `total` (`ZOM5608`). Every reachable panic
  edge inside a `total` function is a termination/panic obligation that must be
  proved unreachable. C-style `for` and `while` loops are supported in Phase 1.
  `for-in` loops accept `invariant` clauses; `decreases` on `for-in` is
  rejected with `ZOM5605 ForInDecreasesUnsupported` until an iterator
  specification model exists, and never silently assumes termination; a
  `total fn` containing a `for-in` loop therefore needs a verified iterator
  summary that supplies the exhaustion/termination relation or is rejected
  with `ZOM5602`/`ZOM5605`.

**Loop and recursion regression cases.** The conformance corpus includes four
explicit regressions for these rules. The **recursive reset** case has a
`total fn` whose body mutates its measure from `0` to `1` and then calls itself
with a freshly constructed measure `0`; it must be rejected (`ZOM5211`) because
`0 < frozen entry measure` fails, even though `0 < pre-call value 1` would
hold. The **indirect write** case writes a loop-carried place through a `&mut`
parameter, a mutating receiver, and a callee summary inside the loop body, then
asserts a postcondition that depends on the pre-loop value; the backedge uses
the actual post-state for those indirectly written locations and the
postcondition must be refuted or `unknown`, never proved from stale state. The
**iterator exhaustion** case iterates a finite `for-in` iterator with a
verified summary and exits via both natural exhaustion and an early `break`;
natural exit may assume exhaustion only on the post-probe exit state, the
`break` exit may not, and a `for-in` without a verified iterator summary
reports `unknown_incomplete`. The **iterator exhaustion probe modifies
observable state** case has a finite iterator whose final `next()` probe
increments an observable counter/field even when it reports exhaustion; the
loop invariant holds at the header but fails on the post-probe exit state, so
the natural-exit obligation must be refuted rather than proved from the header
invariant.

**Bounds-check elimination.** When the verifier proves an index access `xs[i]`
satisfies `0 <= i && i < xs.length` (or an equivalent refinement/flow fact),
it publishes an immutable `VerifiedBoundsEliminationFacts` entry keyed by the
function's stable definition, the `GhostErasedMir` revision, the monomorphized
instance identity when applicable, the block and statement site, the exact
index and length expressions, and stable obligation-site IDs. The proof
dependency closure of the entry must be empty of `admit`, `#[verify(assume)]`,
`unsafe`, `extern`, unverified summaries, and `unknown` premises, and the
obligation must carry a checked proof certificate (a solver-verified
certificate or a kernel-checked Level 4 proof) over the **entire premise
closure**, not only the final VC: every entry precondition/entry-edge fact,
type/refinement/loop invariant premise, definedness and machine-safety premise,
every callee summary used (with that summary's own checked certificate and
empty source-assumption closure), and the template-to-instance monomorphized
site/operand mapping must be covered by the certificate. The certificate binds
the final VC digest, the sorted premise obligation IDs/digests, the
instantiation/substitution digest, the monomorphized site/operand mapping
digest, the erased revision, and the coverage digest; an independent verifier
recursively checks each premise certificate and the correspondence between the
template premises and the instance premises. A certificate that covers only
the final VC, a premise resting on unchecked solver UNSAT or a source
assumption, or a template certificate without a verified instance substitution
mapping is not published and the runtime check remains. An unchecked solver
UNSAT is a trusted-backend result and does not authorize removal. LIR lowering
may omit the runtime bounds check only when the exact verified fact matches the
lowered access and its operand mapping after monomorphization; missing, stale,
or mismatched facts keep the check. A fact that authorizes elimination but
cannot be matched by the translation validator is an internal incident, never
an unchecked access. Unsafe raw-pointer and `unsafe` operations are outside
this elimination contract.

### Interface Contracts And Liskov Substitution

An interface declares `spec fn view(this) -> M;` as its abstract behavioral
model (for example `M = core::spec::Seq<T>` for an indexed container or
`core::spec::Seq<i32>` for a bounded stack) and may attach contracts to its
method, accessor, property signatures, and interface `spec fn` declarations.
Container interfaces such as `IndexedList<T>` and `BoundedStack` state
element-level contracts over `core::spec::Seq<T>` (`view().len()`,
`view()[i]`, `view().push(v)`, `view().pop()`), and the `lower_bound` /
`binary_search` examples use the same sequence model with inline
`#[trigger]` annotations on quantified element formulas. Every interface that declares any
method, accessor, or property contract must declare this bodyless `spec fn
view`; every implementation of the interface must provide a matching
`spec fn view` body. There is no interface default body. Interface `spec fn`
declarations are bodyless; their `requires`/`ensures` clauses are assumed at
call sites, and each implementing `spec fn` body is verified against them.
Chapter 09 is amended to admit bodyless interface `spec fn` signatures and
matching implementation `view` bodies.

**Abstract model binding and cross-implementation interpretation.** The
interface fixes the model type `M` and the meaning of `view(this)` as an
abstraction function; interface contracts may mention only `view(this)`,
parameters, results, and residual errors, never concrete fields of an
implementation. Each implementation's `spec fn view(this) -> M` body is pure,
total, and has the interface's exact signature; it defines that
implementation's interpretation of the shared abstract model. The verifier
checks that the implementation's `view` body establishes the interface
`spec fn view` contract and that every boundary method's contracts are stated
in terms of this interpretation. A `dyn Interface` caller observes only the
interface contract and `view`; it never inspects a concrete body or concrete
fields. Because `view` is spec-only and erased, it adds no runtime vtable
entry. A `view` body that reads mutable state must obey the interface's
frame/effect contract and must not depend on unverified or escaping state.

**Abstract frame, concrete write set, and dispatch admission.** An interface
summary declares an **abstract frame** whose source is independent of every
concrete implementation. For interface method `m`, let `O(I,m)` be the
observable abstract places derived solely from the interface signature: the
receiver's `view(this)` when `this` is present, and one abstract place for
each explicit `&mut` parameter (read-only `&T` parameters contribute no
mutable abstract place); no concrete field is in `O(I,m)`. The canonical
interface frame is computed from the interface declaration, signature, and
interface contract clauses only:

- **Success default.** If `m` is `pure`/`spec`, or has neither a mutating
  receiver nor an `&mut` parameter, `Frame_succ(I,m) = empty`. Otherwise
  `Frame_succ(I,m)` conservatively contains every place in `O(I,m)` reachable
  through the mutable receiver or `&mut` parameters. An interface contract
  may narrow this set only through an explicit interface-declared preservation
  clause (a contract clause stating `final(place) == old(place)` for that
  abstract place); narrowing is itself part of the interface contract.
- **Residual default.** `Frame_res(I,m) = empty` (strong residual atomicity)
  unless the interface's own `ensures raises` clause explicitly relates a
  place in `O(I,m)` to `old(...)` as permitted to change; the places named by
  that interface clause are the residual frame. A concrete implementation
  cannot widen either frame; it may only prove a subset.

`Frame_succ(I,m)`, `Frame_res(I,m)`, and the interface residual atomicity
relation are canonical fields of the interface's `spec_record` and are included
in its `spec_fingerprint` and lock record. Abstract places outside the
interface frame are preserved by the interface contract; abstract places inside
the frame may change and are invalidated at a call, exactly as the unified
call-site invalidation rule specifies. Each implementation's **concrete write
set** is derived from its verified ownership write events, loans, regions, and
escape facts. Concrete writes are mapped to the abstract state through `view`:
a write to a concrete field is either a private write whose effect on `view` is
proved absent (so it does not change any abstract observable) or a write that
changes a concrete component of an abstract place inside the abstract frame. A
concrete write that can change an abstract observable outside the abstract
frame is rejected by Liskov verification; private fields not visible through
`view` are not exposed to callers, and only the final `view` value is
observable. Liskov verification checks on both success and residual branches
that the mapped concrete write set is a subset of the interface's abstract
frame and that any observable residual mutation is related to `old(...)` as
declared. A call through an interface, abstract method, generic bound, or `dyn
Interface` uses the interface summary, invalidates every abstract place in the
abstract frame (never places outside it), and preserves abstract places outside
the frame under the proved interface frame relation.

**Dispatch target credentials and open-world admission.** Every concrete
implementation admitted to a dispatch table carries an immutable
implementation credential bound to the interface identity, interface revision
and contract fingerprint, concrete type/implementation identity, `view` body
digest and verification verdict, boundary method contracts and Liskov proof
status, abstract frame, mapped concrete write set, erased revision/coverage
digest, assumption closure, and verification status. Vtable construction and
link planning accept a slot only when the target's executable body digest and
implementation credential match the interface identity, revision, contract
fingerprint, target ABI, and current erased revision; the link plan records
the exact credential and executable body for every statically reachable
implementation. Cross-package implementations are admitted only through an
imported verified interface summary whose contract, abstract model, abstract
frame, and assumption closure are audited and whose implementation credential
is included in the verification closure and link plan. A concrete
implementation is admitted as a dispatch target only when its summary is
published and verified against the interface and every implementation
reachable in the verified package closure passes the same check.

**Total dynamic dispatch and cross-implementation cycles.** Per-target
credentials alone do not exclude a mutual-recursion cycle across different
implementations of the same interface (implementation A's `total` method calls
through `dyn Interface` to implementation B, whose `total` method calls back
through the interface to A), nor a mixed cycle where direct calls and dynamic
dispatch together form a measure-reset loop. Link planning and vtable
construction therefore build the **complete call graph** over every function
and implementation in the link plan, containing both direct call edges and
dynamic dispatch edges to the complete possible target set, including
cross-package imported verified implementations, and compute its strongly
connected components. For every recursive SCC in that complete call graph that
contains a `total` call edge (direct or dispatch), the link/vtable verifier
requires one shared well-founded `decreases` relation and compatible arity for
all participating functions and implementations, freezes each invocation's
entry measure, and proves on every direct and indirect call edge inside the
SCC that the callee's entry measure is non-increasing relative to the caller's
frozen invocation-entry measure (`M_callee <= M_caller`) and that every basic
cycle in the SCC contains at least one strict-decrease edge (`M_callee <
M_caller`), so no
direct-plus-dispatch cycle can reset the measure. A cycle with
missing/incompatible measures or an unproved non-increase/strict-decrease
obligation is rejected at link/vtable construction with `ZOM5707
TotalDispatchCycleUnsupported` (or `ZOM5211 TerminationNotProved` when a
measure obligation is refuted); no vtable slot or executable target is
published. Open-world or dynamically loaded targets that can enter such a
cycle must carry the same verified shared-measure credential before the link
or loader may admit them. Whenever a dynamic loader adds a target, it re-runs
this termination check on the merged complete call graph (direct plus
dispatch edges) and follows three mutually exclusive outcomes:
(1) **load allowed** when every added target carries a valid implementation
credential and the merged complete call graph passes the unified SCC
termination check (shared well-founded measure, every direct/indirect call
edge `M_callee <= M_caller`, and every basic cycle contains at least one edge
`M_callee < M_caller`), in which case the target is registered; (2) **cycle
rejection** when the merged complete call graph introduces a cycle violating
those conditions (a basic cycle without a strict decrease or no shared
well-founded measure), in which case the dynamic load is rejected with
`ZOM5707 TotalDispatchCycleUnsupported`; (3) **credential/analysis rejection**
when an added target is missing or has an invalid credential, or analysis of
the merged call graph cannot complete (for example incomplete/opaque target
metadata), in which case the dynamic load is rejected with `ZOM5705
DynContractUnsupported` or `unknown_incomplete`. A cross-implementation cycle
with no `total` method is still checked for Liskov/frame compatibility but
does not require a termination measure.

For an interface declared open to external implementations, a caller may
assume the interface contract only when every dispatch target that can be
reached at link or vtable-construction time presents a matching verified
implementation credential; an implementation without a matching credential
makes the call `ZOM5705 DynContractUnsupported` or `unknown_incomplete` (and
havocs all caller-observable mutable places), never a proved summary. A link
that would install an unverified target into a verified interface slot fails
closed, and a later dynamic loader must verify the same credential binding
before such a call can use the interface summary. No caller may assume
concrete implementation behavior beyond the interface summary. If an
interface's contracts depend on concrete state, or an unverified implementation
could be reached, the call is `ZOM5705 DynContractUnsupported` or
`unknown_incomplete`, never a proved summary.

**Liskov substitution.** Let `P_I`, `Q_I`, and `R_I` be the interface's
`requires`, success `ensures (res)`, and residual `ensures raises (err)`
clauses, and let `P_C`, `Q_C`, and `R_C` be the implementation's clauses. All
comparisons are made over the entry states the interface allows (states
satisfying `P_I` and the interface's type/refinement invariants), not over
arbitrary implementation states:

- **Contravariant `requires`**: prove `P_I ==> P_C` on interface-allowed entry
  states. The implementation accepts every call the interface accepts.
- **Covariant success `ensures`**: on the normal-return branch, prove
  `Q_C ==> Q_I` with the same `res`, `old(...)`, and `view` interpretation.
  The implementation promises at least what the interface promises.
- **Covariant residual `ensures raises`**: on the residual branch, prove
  `R_C ==> R_I` with the same `err`, `old(...)`, and `view` interpretation.
  The residual postcondition is compared independently of the success
  postcondition.
- **Raises compatibility**: the implementation's `raises` residual set is a
  subset of the interface's declared raises type, and every residual
  alternative satisfies the interface's `ensures raises` clause.
- **Frame and failure atomicity**: the implementation's concrete write set,
  mapped through `view`, is a subset of the interface's abstract frame on both
  success and residual branches; if the interface permits no mutation on a
  residual branch, the implementation must prove the corresponding observable
  atomicity relation on its residual branch. At a call, abstract places in the
  abstract frame are invalidated and abstract places outside the frame are
  preserved under the interface frame relation; they are never havoced merely
  for being outside the frame.
- **Effect and termination compatibility**: an implementation preserves or
  strengthens interface `pure`/`total` promises; it may not drop `pure`/`total`,
  add effects the interface does not declare, or replace a terminating
  interface method with a potentially diverging/panicking implementation.
- **View consistency**: the implementation's `view` is pure, total, has the
  same signature, and satisfies the interface `spec fn view` contract; the
  implementation's observable method behavior is expressed through the same
  abstract model.

Generic functions are verified parametrically against interface bounds and
their contracts; monomorphized concrete instances verify the implementation
contract against the interface contract. `dyn Interface` calls use the
interface contract, abstract model, and abstract frame, invalidate abstract
places inside the abstract frame, preserve abstract places outside it under
the proved frame relation, and require matching implementation credentials for
every reachable dispatch target; object-safety rules of RFC 0005 apply, and a
`dyn` call never inspects a concrete body. Abstract class methods follow the
same interface-like contract rules. Contract-diff comparisons of interface or
implementation contracts use the shared trusted type domain and the
caller-allowed success/residual domains and compare success and residual
postconditions, frames, effects, purity, termination, and `view`
interpretations separately.

### Three Modes And Context Control

Every expression, statement, and declaration is checked in one of three modes:
`exec`, `spec`, or `proof`. Ghost declarations are a compile-time-only storage
category admitted as top-level module items, impl members, or proof statements
inside proof/ghost blocks, and usable from `spec`/`proof` contexts and ghost
statements; they are not ordinary block `Declaration`s.

- **exec**: runtime code. It may read exec values and call exec functions
  (including `pure fn` and `total fn`). It may not read ghost or spec/proof-only
  values (outside the proof-mode condition/body of a `prove` statement), call
  `spec fn` or `proof fn`, execute `admit`/`reveal` statements, or execute a
  bare `proof { ... }` block. `prove(P);` and `prove(P) by { ... }`
  are permitted in exec code as static proof assertions whose condition and
  `{ ... }` body are checked in proof mode; they are erased in every context
  and have no runtime effect. `assert(cond);` and `assert(cond, "msg");` in
  exec code are runtime assertions and are not erased; the condition is checked
  as an ordinary exec `bool` expression, so contract-only atoms (`forall`,
  `exists`, `old`, `final`) are rejected there, and it has no ghost/spec reads,
  no side effects, and no calls to `spec`/`proof` functions. Violations emit `ZOM5401 ExecReadsGhost`, `ZOM5411
  ExecCallsSpec`, or `ZOM5412 ExecCallsProof`; a bare proof block emits
  `ZOM5406 ProofBlockOutsideProofContext`; `assert` inside any proof context
  emits `ZOM5013 RuntimeAssertInProofContext`.
- **spec**: contract expressions, `spec fn` bodies, refinement predicates,
  `where` clauses, loop clauses, and type invariants. It may read exec
  parameters/places symbolically (through the explicit `to_int`/`to_bits`
  boundary), ghost values, other `spec fn` calls, and spec-promotable
  `pure total fn` calls (lifted to exact `Int` with explicit safety
  boundaries). It is pure, total, and cannot mutate state, call ordinary exec
  functions or non-total `pure fn` (`ZOM5402 SpecCallsExecEffect`), or call
  `proof fn` (`ZOM5413 SpecCallsProof`). It may use `forall`, `exists`, `old`
  and `final` (only in postconditions), inline `#[trigger]` annotations inside
  quantifier bodies, and the logical connectives. `reveal` is a proof
  statement, not a spec expression. `prove(P);` inside a spec-mode body is a
  static proof assertion checked in proof mode and erased; `admit` is rejected
  outside a `ProofBlock`. A runtime `assert` statement in a `spec fn` body is
  an exec effect and is rejected with `ZOM5402 SpecCallsExecEffect`; static
  assertions use `prove`. `proof fn` is proof-callable, not spec-callable.
- **proof**: `proof fn` bodies, `prove ... by { ... }` bodies, nested
  `proof { ... }` blocks, and `ghost { ... }` blocks. It may call
  `proof fn`/`spec fn` and spec-promotable
  `pure total fn` definitions, read ghost/spec values, assert goals with
  `prove`, admit goals, and reveal opaque spec definitions. It cannot call
  ordinary exec functions or non-total `pure fn` or mutate exec state;
  violations emit `ZOM5403 ProofCallsExec`. A `ProofBlock` is locally isolated
  and its grammar is closed to `ProofStatement`: `ProveStatement`,
  `AdmitStatement`, `RevealStatement`, `GhostDeclaration`, `GhostBlock`,
  nested `proof ProofBlock`, and pure spec/proof `ExpressionStatement`
  (including assignment statements the checker classifies as `GhostAssignment`
  or `GhostFieldWrite`); `assert` is not derivable and is rejected
  with `ZOM5013`; any other statement is rejected. Its ghost declarations,
  admits, and reveals are scoped to that block and do not escape to the
  enclosing context. An expression statement in a proof block is restricted to
  a pure spec/proof call; any mutation of an exec place is rejected with
  `ZOM5403`. Inside proof mode, `prove(P);` is a static proof obligation over
  a `bool` contract expression and is erased; in exec mode both `prove(P);`
  and `prove(P) by { ... }` are erased, while `assert(cond);` executes at
  runtime. `admit` is legal only inside a `ProofBlock` (or the closed
  proof-block scope of a `.proof.zom` `proof for` body) and is governed by
  `--deny-admit` (`ZOM5309`).

**Closed proof and ghost state.** A `proof fn` body is a `ProofBlock`; it
cannot derive an exec `BlockStatement`, so `admit`/`reveal`/`prove`/ghost
declarations and ghost assignments are only derivable from `ProofStatement`.
`GhostDeclaration` is not an ordinary `Declaration`: it is admitted as a
top-level `ModuleItem`, an `ImplMember`, or a `ProofStatement` (inside a proof
or ghost block), never as a bare declaration in an exec/spec `BlockStatement`.
A `GhostBlock` is `ghost ProofBlock` and is checked in proof mode; it is erased
and has no runtime effect. A ghost declaration is lexically scoped to its
enclosing module, impl member, or proof/ghost block; module-level ghost
declarations are compile-time constants/values, local ghost declarations live
until their lexical proof/ghost block ends, and ghost fields are per-instance
logical state with no runtime layout. `ghost let` and `ghost const` are
immutable; `ghost mut` may be assigned only by a proof-block assignment classified as a
`GhostAssignment` (`Identifier = ContractExpression;`) inside the same
proof/ghost block or a nested proof/ghost block where the ghost local is
visible, never in spec mode and never from exec code. A ghost field write is a
proof-block assignment classified as a `GhostFieldWrite` (`this.field =
ContractExpression;` or `receiver.field = ContractExpression;`) inside a
proof/ghost block of a method/constructor/companion targeting the owning type; the receiver must be the owning type's `this` or a proof-visible
receiver of that type, the target must be a declared ghost field, and the
right-hand side is a pure spec/proof expression checked in proof mode. A ghost
field write updates only the logical per-instance ghost state for the enclosing
verification unit; it is never an exec mutation, cannot escape, and is erased.
Ghost field initial values are established by the constructor's proof/ghost
context or contract, and updates occur only through proof-block assignments
classified as `GhostFieldWrite`; exec contexts cannot read or write ghost state, and spec
contexts may read ghost values and ghost fields but cannot write or mutate
them. A proof block's local ghost state is discarded on exit; facts established
inside it (including admitted facts) do not escape except through a discharged
`prove` assertion whose assumption closure records every admission used. A proof block
cannot alter exec state, roll back an exec mutation, or inject an assumption
into a later VC. Every VC is built from an immutable fact snapshot and an
explicit premise set; there is no mutable solver/proof context carried between
VCs, and a failed, abandoned, or speculative proof attempt cannot leak facts
or assumptions into a sibling or subsequent obligation.

**Premises and definedness.** An obligation is `proved` only when every
premise it uses is either a trusted entry fact or itself proved. A function's
own `ensures`, own type invariant as a conclusion, own loop invariant as an
entry premise, or an unproved/unknown callee summary cannot be assumed to prove
itself or to make a formula vacuous; a `requires` clause is available only
after its entry edge proves or guards it, a type invariant only at a boundary
entry after establishment, and an interface/`spec fn` contract only through an
admitted published summary. A `spec fn` body is available only when it is
transparent (same module or revealed); a cross-module opaque `spec fn`
contributes only its verified declared contract. A spec-promotable
`pure total fn` body follows the same transparency rule: transparent in its
defining module, opaque across modules unless `reveal`ed, and opaque even at
home when marked `#[verify(opaque)]`. Every partial operation in a premise,
conclusion, or proof expression carries its own definedness obligation
(division/remainder, shift, `of_int`, indexing, refinement coercion); an
unproved or undefined subexpression makes the enclosing obligation `unknown`
or `refuted`, never vacuously true, and a `prove(P) by { ... }` body cannot
discharge `P` by assuming `P` or by using an ill-defined term. A quantified
formula with no inferable trigger or with a trigger matching cycle is
fail-closed (`ZOM5104`/`ZOM5105`), never silently proved.

**Static prove condition and ghost isolation.** A static `prove(P);` in exec,
spec, or proof mode has no runtime evaluation: `P` is checked in proof mode and
must type-check as `bool`, may read ghost/spec values, and may not mutate exec
state or perform I/O. Its `by { ... }` body is checked in proof mode and must
discharge the same condition; the body's local ghost declarations, `admit`
facts, and `reveal` statements are invisible after the block. A ghost
declaration is lexically scoped to its enclosing module/block/proof block and
is never readable from exec code (`ZOM5401 ExecReadsGhost`); a ghost value
cannot be assigned, returned, or passed to an exec place (`ZOM5407
GhostValueEscapesToExec`). Ghost fields and declarations are erased and do not
participate in layout or runtime initialization.

**`admit` target and transitivity.** `admit;` admits exactly the innermost
pending proof goal in the current proof block. `admit(P);` admits the formula
`P`, which must be a `bool` contract expression in proof mode, as a local
trusted fact in the current proof block; it cannot be used outside that block
and cannot mutate exec state. `admit` is legal only inside a `ProofBlock` (or the closed proof-block scope
of a `.proof.zom` `proof for` body); outside those contexts the token is an
ordinary identifier unless qualified as a call. Each admission has a stable `assumption_id`, a canonical `proposition`
(the goal formula for `admit;` or `P` for `admit(P)`), and a transitive
dependency set. Any proof obligation, contract, or proof function that uses an
admitted fact inherits that assumption transitively; a contract whose proof
closure contains an admission is `proved` only under that assumption and is
recorded in `verify-manifest.json`. An assumption never authorizes
bounds-check elimination, and `--deny-admit` rejects any `admit` or
`#[verify(assume)]` with `ZOM5309`. The exact target, scope, and transitive
closure are part of the manifest and lock assumption records.

A `spec fn` is transparent inside its defining module: its body is unfolded
for SMT by default. Across a module boundary it is opaque by default: callers
may use its declared contracts, but unfolding requires a proof statement
`reveal(path)` in the current proof block/function. A spec-promotable
`pure total fn` follows the same rule, except that `#[verify(opaque)]` makes
it opaque even in its defining module. `reveal` is scoped to the enclosing
proof block or proof function and has no runtime effect. `opaque` is a semantic
property of `spec fn` and spec-promotable `pure total fn` use, not a separate
keyword. Revealing a same-module transparent target emits `ZOM5404
RevealTargetNotOpaque`; a reveal target that is not a spec function path or
spec-promotable `pure total fn` path emits `ZOM5414 RevealTargetInvalid`.

Ghost fields, ghost declarations, `spec fn`, `proof fn`, proof blocks,
`prove` statements (both standalone and `prove ... by`), and inline
`#[trigger]` annotations are erased before `VerifiedExecutableMir` publication
(the exact payload, revision, and coverage contract is specified in the staged
verifier section). The erasure pass runs after ownership/borrow verification
and before `VerifiedExecutableMir`, leaving zero runtime storage or executable
instructions for these constructs; any surviving ghost node or proof reference
is a fail-closed incident (`GhostResidue`). A plain `assert(cond);` or
`assert(cond, "msg");` in exec mode is not erased by this pass: it lowers to a
runtime check, remains in the binary, and takes the existing RFC 0006 panic
boundary on failure; it is not a residual error exit for `ensures raises`.

### AI-Native Contract Integrity

#### Specification Fingerprints And Contract Lock

Every exported declaration, every declaration carrying contract clauses or
invariants, and every `spec fn` reachable from either has a
`spec_fingerprint`: the SHA-256 digest of a canonical encoding of its
specification surface. Private implementation-only declarations without
contracts are not locked, so implementation bodies and helper proofs may be
refactored freely. The encoding is built from canonical AST/HIR records with
source spans, comments, formatting, and non-semantic ordering erased; names
are resolved to stable definition keys; binders are alpha-normalized;
`ContractBlock` entries are flattened and sorted canonically (top-level commas
are conjunctions; `decreases` tuple components keep their order); integer
literals use one canonical decimal form and `bigint` keeps its explicit `n`
suffix; inline `#[trigger]` annotations and runtime `assert` statements are
excluded from the specification surface (triggers are proof hints recorded in
the VC encoding-options digest, not in `spec_fingerprint`); and the digest
includes:

- the exported declaration's stable identity, kind, visibility, receiver
  mutability (`mutating`/`this`), and complete signature: canonical parameter
  and result types, error/`raises` role type, generic parameters and bounds,
  refinement clauses, and effect qualifiers;
- the caller-observable success and residual **write-set commitments**: the
  canonical sorted set of observable places (receiver `view` model, explicit
  `&mut` parameters, fields, and admitted observable places) that may change on
  the success branch and on the residual branch, derived from verified write
  events, loans, regions, and escape facts, or the explicit
  `write_set_unknown` marker when no verified commitment exists;
- the canonical residual **failure-atomicity relation**: either the default
  strong atomicity relation (every caller-observable place satisfies
  `final(place) == old(place)` and type invariants are restored on the residual
  exit) or the explicit `old`/`final` relation declared by `ensures raises`,
  including whether mutation is permitted on each observable place;
- exported type definitions (fields, variants, bounds, visibility, refinement
  predicates, invariants, and companion-attached type invariants);
- `spec fn` signatures and canonical bodies, and the canonical body of every
  spec-promotable `pure total fn` (ordinary exec implementation body text is
  excluded so refactoring is allowed; the declaration's verified observable
  write-set and failure-atomicity commitments remain included as above). A
  spec-promotable `pure total fn` is identified by its qualifiers, pure
  spec-expressible body, and `#[verify(opaque)]` status; `#[verify(opaque)]`
  is recorded in `spec_record` because it changes the specification
  transparency of the declaration;
- all contract clauses (`requires`, `ensures`, `ensures raises`, `decreases`
  including `decreases` tuple component order, qualifiers including `total` and
  `pure`, interface contracts, abstract frame and `view` contract, and
  companion loop invariants attached to a locked declaration through their
  canonical structured `CompanionTarget` path);
- the sorted set of specification fingerprints of transitively referenced
  exported types/spec functions; and
- the sorted set of assumption records (`assumption_id`, kind, canonical
  proposition, and transitive dependency IDs) reachable from the declaration.

The write-set and failure-atomicity commitments are independently verifiable
external facts: the verifier recomputes them from the verified ownership write
events, loans, regions, escape facts, and residual-frame obligations, and
compares them with the canonical record. A same-clause implementation change
that expands the success or residual observable write set, or weakens the
residual atomicity relation, changes `spec_fingerprint` and is rejected by the
strict lock with `ZOM5316 LockedWriteSetExpanded` (or `ZOM5303`/`ZOM5305` when
the semantic diff identifies the specific weakening), even when every clause
text is byte-for-byte unchanged. An implementation whose observable write set
cannot be derived or verified records `write_set_unknown` rather than a narrow
frame and cannot pass strict locking as an approved strengthening.

**Finite recursive normalization.** The spec-dependency graph is collapsed
into strongly connected components (SCCs). Acyclic dependencies contribute
their canonical fingerprints directly. For a recursive `spec fn` or mutually
recursive spec SCC, each member's normalized record represents calls to members
of the same SCC as symbolic references to their stable definition keys rather
than recursively expanding their bodies. The SCC fingerprint is the SHA-256 of
the sorted normalized member records, and every member inherits that SCC
fingerprint. This makes recursive spec functions, types, and private helpers
finite and deterministic to normalize. A private `spec fn`, spec-promotable `pure total fn`, or companion invariant
referenced by a locked declaration is included in the locked declaration's
dependency closure; an unreferenced private helper lemma is not. Companion
invariant/decreases attachments are keyed in the lock record by the canonical
structured `CompanionTarget` path (canonical package/module/type/member path
plus overload selector and `::#Identifier` anchor when present).
A proof helper that introduces `admit`, `#[verify(assume)]`, `unsafe`, or
`extern` is included through its assumption records, never through its proof
script.

**Assumption identity and propositions.** Every assumption has a stable
`assumption_id = SHA-256("zom.verification.assumption" || kind || symbol ||
scope || canonical_proposition_digest || occurrence_ordinal)`, where
`occurrence_ordinal` is the canonical order among assumptions with the same
kind, symbol, scope, and proposition (not the source line). Moving or
formatting code does not change the identity; adding a second distinct
assumption for the same function changes the canonical order and creates a
distinct ID. `canonical_proposition` is a fully resolved canonical formula,
not a symbolic label: every name is resolved to its stable definition key,
binders are alpha-normalized, types and conversions are explicit, and the
result is encoded by the canonical VC term encoder; `canonical_proposition_digest
= SHA-256(canonical_proposition)`. For `admit`, the proposition is the resolved
innermost goal formula or the resolved `P` in `admit(P)`; for
`#[verify(assume)]` or `extern`, it is the resolved declared contract/signature
formula; for `unsafe`, it is the resolved trusted safety proposition
(`unsafe_operation_satisfies_declared_preconditions` plus the exact operation
and site identity). An `extern` or `admit` assumption also records the sorted
`dependency_assumption_ids` of assumptions used to establish its proposition.
A manifest may contain several distinct assumption entries for one symbol;
duplicate `assumption_id` or exact duplicate records are rejected. An
assumption's dependency closure and the verification closure of the run are
recorded as described in the manifest section; a proof assumption is bound to
its resolved proposition and transitive dependencies, never to a bare name.

**Trusted baseline and lock validation.** `Zom.contracts.lock.json` at the
package root is unversioned canonical JSON with no version or schema field. It
stores `package`, `entries` sorted by canonical symbol, and each entry's
`symbol`, `kind`, `spec_fingerprint`, canonical `spec_record` (the normalized
clauses, complete signature, success/residual write-set commitments,
failure-atomicity relation, refinement/invariant records, and dependency
references needed for semantic comparison), `dependencies`, and `assumptions`.
The package `spec_fingerprint` recorded by the manifest is the SHA-256 of the
canonically sorted `(symbol, fingerprint)` sequence. A hash-only lock without
`spec_record`/dependencies/assumptions, or a record omitting the signature,
write-set commitments, or failure-atomicity relation, is `ZOM5314
LockRecordIncomplete` for semantic grading and update purposes.

Both the baseline lock and migration approvals come from outside the candidate
tree. The protected CI configuration fixes the trusted baseline and approval
references and is not editable by the candidate: strict CI runs from the
protected default-branch workflow with the baseline ref pinned to the
merge-base of the candidate with the protected default branch (or an immutable
approved commit) and the approval source pinned to a protected default-branch
ref, with workflow/branch protection and owner review preventing a candidate
from rewriting those settings. `zomc verify --lock-contracts` resolves the
trusted baseline commit from `--lock-base=<commit-or-ref>` (the protected CI
configuration passes that pinned ref; when omitted, the CLI uses the
merge-base of `HEAD` and the configured default branch) and reads
`Zom.contracts.lock.json` from that immutable commit. It resolves the trusted
approval commit from `--approval-base=<commit-or-ref>` (the protected CI
configuration passes the protected default-branch ref, never `HEAD` and never
a candidate commit) and reads `Zom.contracts.approvals.json` from that
immutable commit. Both refs must resolve to commits reachable from the
configured trusted default-branch ref; an unresolvable, non-commit, or
unreachable ref fails `ZOM5312 LockBaselineInvalid` (or `ZOM5315
LockApprovalInvalid` for the approval source). The candidate working tree never
supplies either the baseline lock or an approval record. `Zom.contracts.approvals.json`
is unversioned canonical JSON with no `version` or `schema_version` field. Its
entries bind old and new digests explicitly:

```json
{
  "package": "example",
  "approvals": [
    {
      "kind": "entry",
      "symbol": "crate::buffer::copy_into",
      "old_spec_fingerprint": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "new_spec_fingerprint": "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210",
      "classification": "STRENGTHENED"
    },
    {
      "kind": "entry",
      "symbol": "crate::buffer::new_helper",
      "old_spec_fingerprint": null,
      "new_spec_fingerprint": "1111111111111111111111111111111111111111111111111111111111111111",
      "classification": "NEW_ENTRY"
    },
    {
      "kind": "initial_lock",
      "package": "example",
      "lock_digest": "2222222222222222222222222222222222222222222222222222222222222222",
      "entry_set_digest": "3333333333333333333333333333333333333333333333333333333333333333"
    }
  ]
}
```

An `entry` approval is matched only when `package`, `symbol`, both
fingerprints, and `classification` match exactly; `initial_lock` is matched
only for an absent baseline lock and only when `package`, the deterministic
candidate lock digest, and the sorted initial entry-set digest match. Duplicate
or stale approvals are rejected with `ZOM5315`.

The candidate source is canonicalized and compared with the baseline lock:

- if the baseline lock is absent, strict `--lock-contracts` emits `ZOM5301
  ContractLockMissing` unless the trusted approval record contains a matching
  `INITIAL_LOCK` entry that binds `package`, the candidate lock digest, and the
  complete sorted initial entry set; deleting the lock is never a way to
  bypass enforcement;
- every locked fingerprint is compared with the candidate canonical
  fingerprint; a changed contract emits `ZOM5302 ContractFingerprintMismatch`
  and fails hard unless an approval record in the trusted approval source
  matches the exact `symbol`, `old_spec_fingerprint`, `new_spec_fingerprint`,
  and allowed classification; more specific codes are emitted when semantic
  implication identifies them: `ZOM5303 LockedEnsuresWeakened` for a weakened
  success or residual `ensures`, `ZOM5304 LockedRequiresTightened` for a
  tightened `requires`, `ZOM5305 LockedTotalRemoved` for removing a
  `total`/`pure` guarantee, and `ZOM5316 LockedWriteSetExpanded` when the
  verified caller-observable success or residual write set expands, the
  residual failure-atomicity relation loses atomicity, or the complete
  signature changes in a way not approved as a strengthening; a same-clause
  implementation change that enlarges the observable write set is therefore
  rejected even when the clause text and former fingerprint logic would have
  been unchanged;
- adding `admit`, `#[verify(assume)]`, `unsafe`, or `extern` to a locked
  declaration/package emits `ZOM5306 LockedAssumptionAdded` and fails hard;
  an approval record never authorizes a new assumption;
- removing a locked exported declaration/type/spec function emits `ZOM5310
  LockedSymbolRemoved` and fails hard;
- a new locked exported declaration not present in the baseline lock is
  admitted only when an approval record in the trusted approval source binds
  `symbol`, `old_spec_fingerprint: null`, the exact `new_spec_fingerprint`, and
  classification `NEW_ENTRY`; otherwise it emits `ZOM5302` and fails hard;
- the candidate lock file must also equal the deterministic migration computed
  from the baseline lock and candidate source; a manual edit, a missing or
  stale approval record, or a candidate lock that hides a change emits
  `ZOM5313 LockMigrationUnapproved` (malformed approval records emit `ZOM5315
  LockApprovalInvalid`).

Approval records never authorize `WEAKENED` or `UNKNOWN` classifications, a
same-clause observable write-set expansion or loss of effective residual
atomicity (`ZOM5316`), or bypass semantic checking; they only authorize a
fingerprint change whose semantic classification is `UNCHANGED`,
`STRENGTHENED`, `NEW_ENTRY`, or `INITIAL_LOCK`. An approved migration is therefore a two-part, candidate-external
act: a reviewed approval record committed on the trusted default-branch history
binds the old and new digests and classification, and the candidate contains the
deterministic successor lock produced by `--update-contract-lock`. Strict CI
runs `--lock-contracts` without `--update-contract-lock`; it accepts the
candidate only when the trusted baseline, the trusted approval record, the
candidate source, and the candidate lock all agree.

`--update-contract-lock` is the only flag that creates or rewrites
`Zom.contracts.lock.json`. It initializes an absent baseline lock or computes
the deterministic successor lock from the trusted baseline lock and candidate
source; it never reads the candidate's existing lock as its source of truth.
It computes the classification for every changed entry and writes the
deterministic lock; it refuses to write when a change is `WEAKENED` or
`UNKNOWN`, expands the caller-observable success/residual write set or weakens
the effective residual atomicity relation (`ZOM5316`), removes `total`/`pure`
or a symbol, or adds an assumption, with the codes above, and does not create
or edit approval records. Phase 0, which has no SMT grader, accepts only
canonically exact-unchanged existing entries and new entries with a
`NEW_ENTRY` approval; any fingerprint change to an existing contract is refused
with `ZOM5302` until the Phase 1 restricted migration comparator is available.

**Phase 0 first-lock and Phase 1 contract migration.** Phase 0's first lock
must not freeze exported target functions (`core/src/core/math.zom` and the
other Phase 1 frozen-target functions) before their Phase 1 contracts exist.
Either the frozen-target contracts land before `INITIAL_LOCK` approval, or
Phase 1 uses the protected migration path below; `INITIAL_LOCK` never blesses
a lock that is missing or omits a Phase 1 contract that the Phase 1 target
requires. The protected Phase 1 migration path applies only to adding
`requires`/`ensures`/`ensures raises` contracts to existing exported
functions, with the Phase 1 restricted semantic comparator (implemented in
Phase 1; the full general `contract-diff` workflow remains Phase 2) classifying
each changed entry as `UNCHANGED` or `STRENGTHENED` over the common carrier
domain and effective success/residual relations; a `WEAKENED`, `UNKNOWN`,
write-set expansion, atomicity loss, symbol removal, assumption addition, or
complete-signature change remains forbidden. The migration requires a trusted
default-branch approval record binding the exact old and new fingerprints and
classification, protected review outside candidate control, and a
deterministic `--update-contract-lock` rewrite; Phase 0 itself never performs
such a migration, and Phase 1 must pass the restricted migration comparator
gate before the migration is accepted. In Phase 1, strict CI
`zomc verify --lock-contracts` and `zomc verify --update-contract-lock` call
the same restricted semantic comparator; only `--update-contract-lock` writes
the lock, while `--lock-contracts` read-only verifies the committed lock,
trusted approval record, and semantic relation.

Implementation refactoring, added proof lemmas, added `.proof.zom` helper
content, and added `prove ... by` blocks do not change `spec_fingerprint`
unless they change a locked specification clause, a companion invariant
attached to a locked symbol, the verified caller-observable success/residual
write set or effective failure-atomicity relation, the complete signature, or
introduce an assumption. A `spec_fingerprint` mismatch is a verification
failure even when the new contract would still verify; shortening `ensures`,
tightening `requires`, removing `total`, expanding the observable write set,
weakening residual atomicity, or adding any assumption can never be hidden by
a passing proof search.

#### Contract Semantic Diff

`zomc contract-diff <base>..<head>` reads the two immutable source snapshots
(`base` and `head`), canonicalizes each exported symbol's specification with
the same normalization used for `spec_fingerprint`, and compares the old and
new contract records. A lock comparison uses the trusted baseline lock's
`spec_record` for `base` and the candidate source for `head`; a missing or
incomplete baseline record is `ZOM5314`, never an assumed equality.

**Comparison domains.** All implications are evaluated over a common carrier
domain `D` built only from the shared carrier types and facts established by
both sides: values of the common carrier type(s), well-formed types, shared
type invariants, and (for an interface/implementation pair) the interface's
abstract model and `view` interpretation. Side-specific parameter refinements
and `requires` clauses are not preloaded into `D`. For each side `i` in
`{old, new}`, define the effective precondition `P_eff_i = P_i` conjoined with
that side's parameter refinement predicates (evaluated on the common carrier
value, with the side's refinement binder: `it` for an alias refinement and the
parameter name `p` for a parameter refinement `p: T where { P }`).
Precondition comparison is then performed on `D` between `P_eff_old` and
`P_eff_new`, so a change from `p > 0` to `p > 1` on a parameter (or `it > 0`
to `it > 1` on an alias) compares at the boundary value `1` and correctly
identifies tightening rather than hiding `1` behind both refinements in `D`. Postconditions are
compared separately on the success branch and the residual branch in the
caller-allowed domain shared by both contracts: entry states in `D` satisfying
both effective preconditions `P_eff_old` and `P_eff_new`, with the same `res`
(success) or `err` (residual), the same `old(...)` entry state, and the same
`view` interpretation. Comparing outside that intersection would let one
contract's precondition hide a change in the other contract's postcondition.
For each side `i` in `{old, new}`, define the **effective success relation**
`Q_eff_i = Q_ensures_i && R_ret_i` (the declared success postcondition
conjoined with the result type/refinement predicate on the shared carrier) and
the **effective residual relation** `E_eff_i = E_raises_i && R_err_i` (the
expanded residual relation below conjoined with the error type/refinement
predicate on the shared carrier). When the old and new result or error types
share the same carrier, each side's result/error refinement is included in
`Q_eff_i`/`E_eff_i` before implication; otherwise, if the old and new
signatures use different parameter/result/error types and no verified
canonical carrier mapping between them can be established, the comparison
returns `UNKNOWN` with reason `carrier_mapping_unavailable` and
`--update-contract-lock` refuses automatic migration; it never assumes an
identity mapping. Thus relaxing a positive-integer result refinement to plain
`i32` with the fixed postcondition `ensures (res) { true }` makes `Q_eff_new` weaker
than `Q_eff_old` and is classified `WEAKENED`, never `UNCHANGED`. Frame,
effect, raises-set, assumption, and interface/`view` changes are compared
structurally on both branches with the same domains.

For each component define the **strengthening direction** `S` and the
**weakening direction** `W`:

- **Precondition**: `S_P` is `P_eff_old ==> P_eff_new` on `D` (the new
  effective precondition is weaker and accepts every old caller); `W_P` is
  `P_eff_new ==> P_eff_old` on `D` (the new effective precondition is tightened
  and rejects an old caller).
- **Success postcondition**: `S_Q` is `Q_eff_new ==> Q_eff_old` on the shared
  success domain (every new promised return satisfies the old promise);
  `W_Q` is `Q_eff_old ==> Q_eff_new` on the same domain. Note the direction:
  making `ensures` weaker makes `Q_eff_new ==> Q_eff_old` false, so it is
  refuted, not strengthened. For example, changing `res == 1` to `true` makes
  `Q_eff_new ==> Q_eff_old` refute (a return with `res == 2` satisfies `true`
  but not `res == 1`) and makes `Q_eff_old ==> Q_eff_new` prove; the component
  is `WEAKENED`.
- **Residual postcondition**: `S_R` is `E_eff_new ==> E_eff_old` and `W_R` is
  `E_eff_old ==> E_eff_new` on the shared residual domain with the same `err`
  and `old(...)`; the residual branch is never compared against the success
  branch. `E_raises_old` and `E_raises_new` expand the default strong
  failure-atomicity relation: when an `ensures raises` clause is absent or
  does not relate a place, the default relation `final(place) == old(place)`
  and type-invariant restoration is conjoined; when a clause permits mutation,
  its `old`/`final` relation replaces the default atomicity for the places it
  relates. Adding or removing an `ensures raises` clause is therefore compared
  semantically on these expanded effective relations (with the error
  refinement predicate `R_err_i` conjoined), never by clause presence alone:
  removing a clause that merely restated default atomicity can be `EQUAL`;
  removing a clause that permitted mutation restores atomicity and can be
  `STRENGTHENED`; adding a clause that permits residual mutation weakens the
  effective relation even though a clause was added. The raises set comparison
  is a separate structural component: a new residual set that is a subset of
  the old one is strengthening; a superset is weakening.

Each direction is evaluated by the pinned SMT backend and independently
model-checked for refutations. Every direction result is one of `proved`
(negation UNSAT), `refuted` (SAT with an independently verified, complete
model), or `unknown` (deterministic `--rlimit` exhausted or incomplete
encoding). The component relation table is:

| `S` (strengthening direction) | `W` (weakening direction) | Component relation |
|---|---|---|
| `proved` | `proved` | `EQUAL` (equivalent) |
| `proved` | `refuted` | `STRENGTHENED` (strictly stronger) |
| `proved` | `unknown` | `UNKNOWN` (`strictness_unknown`) |
| `refuted` | `proved` | `WEAKENED` (strictly weaker) |
| `refuted` | `refuted` | `MIXED` (`incomparable`) |
| `refuted` | `unknown` | `WEAKENED` (`strengthening_refuted`) |
| `unknown` | `proved` | `UNKNOWN` (`strengthening_unknown`) |
| `unknown` | `refuted` | `UNKNOWN` (`strengthening_unknown`) |
| `unknown` | `unknown` | `UNKNOWN` (`rlimit_exhausted` or `incomplete_encoding`) |

`MIXED` means neither direction is implied (for example `Q_eff_old` is `res == 0`
and `Q_eff_new` is `res == 1`); both countermodels are verified and the report
marks the change incomparable. A refuted strengthening implication is a
verified countermodel, not an `unknown`: it is reported as `WEAKENED` when the
opposite direction is unknown or proved, and as `MIXED` when the opposite
direction is also refuted. The `S=unknown, W=proved` row is deliberately
`UNKNOWN`, not `WEAKENED`: proving only the weakening direction `Q_eff_old ==>
Q_eff_new` (or `P_new ==> P_old`) establishes one implication, but the contracts
may still be equivalent if the unproved strengthening direction also holds; it
is not proof of strict weakening, and the report records
`strengthening_unknown`. A budget-exhausted or unsupported direction is always
`unknown` and is never silently treated as proved or as strict weakening.

The remaining components are compared structurally on the same shared domains:

- **Frame and atomicity**: the new frame (places that may change on success
  and on residual exit, derived from verified writes/loans, mapped abstract
  `view` places, and declared postconditions) must be a subset of the old
  frame for strengthening; a larger frame, or loss of a declared residual
  atomicity relation, is weakening. The residual atomicity comparison uses the
  effective relation after expanding default strong atomicity, so adding or
  removing a residual clause that changes mutation permission is classified by
  the resulting relation, not by syntactic clause presence. Frame changes are
  compared on both branches.
- **Effects and termination**: adding `pure` or `total` is strengthening;
  removing either is weakening; changing declared raises effects follows the
  residual-set rule. A changed `decreases` measure is compared by the
  termination obligation, not by textual equality.
- **Assumptions**: adding `admit`, `#[verify(assume)]`, `unsafe`, or `extern`
  dependencies is weakening; preserving or removing them is strengthening when
  no assumption is added. Assumption comparison uses the canonical
  `assumption_id` and transitive dependency set, not source locations.
- **Interface/view consistency**: interface contracts and implementation
  `view` interpretations are compared on the shared interface-allowed entry
  state; a changed `view` must preserve the interface's abstract model
  contract, and a changed interface contract is classified with the same rules
  over the old and new allowed entry states.

**Top-level classification.** The result is one of the four required values
with deterministic priority:

- `UNCHANGED`: every component is `EQUAL`, every structural component is
  identical, and no assumption/effect changed. Canonical byte equality is not
  required: two near-synonym predicates such as `x > 0` and `0 < x` are
  `UNCHANGED` when both bidirectional implications are proved and all structural
  components are identical; the report records `canonical_equal: false`,
  old/new fingerprints, and the proof directions. A fingerprint change still
  requires a trusted approval record in strict mode.
- `WEAKENED`: at least one component is `WEAKENED`, or at least one structural
  weakening (larger raises set, larger frame, removed `pure`/`total`, weakened
  effective residual relation including loss of default atomicity, added
  assumption, removed symbol) is proved; this takes precedence over any
  simultaneous strengthening.
- `STRENGTHENED`: no component is `WEAKENED` or `UNKNOWN`/`MIXED`, every
  changed component is `STRENGTHENED` or `EQUAL`, at least one is
  `STRENGTHENED`, assumptions are preserved or removed with none added, and no
  structural weakening exists. Adding a new exported declaration with a
  `NEW_ENTRY` approval is `STRENGTHENED` for the package surface; removing one
  is `WEAKENED`.
- `UNKNOWN`: no component relation is `WEAKENED` and at least one component is
  `UNKNOWN`/`MIXED` (including `MIXED` incomparable changes,
  `strictness_unknown`, `strengthening_unknown`, `rlimit_exhausted`, and
  `incomplete_encoding`, including a component with one direction proved and
  the other unknown). The report names the unproved implication and gives the
  exact reason.

`contract-diff` emits a deterministic JSON report with `--format=json`,
including per-symbol status, old/new fingerprints, `canonical_equal`,
per-component relations, direction results, solver steps, and `UNKNOWN`
reasons. It is informational; `--lock-contracts` is the enforcing gate. When a
lock update attempts to classify a changed contract and the implication result
is `UNKNOWN` or refuted in a weakening/mixed direction, the lock gate emits
`ZOM5307 ContractDiffUnknown` (or the specific `ZOM5303`/`ZOM5304`/`ZOM5305`
code) and refuses the update; unknown is never treated as an allowed
strengthening, and a trusted approval record cannot override the semantic
result.

#### Companion Proof Files

A main source file `path/name.zom` may have one companion
`path/name.proof.zom` in the same module/package. The main file keeps the short
contract signatures; heavy invariants, helper lemmas, and ghost definitions
may live in the companion. The companion is parsed by the same ZOM parser in
companion-file mode and contains one or more `proof for` blocks whose target is
a structured `CompanionTarget`:

```zom
// file: src/collections.zom (main file that the companion binds to; package demo)
module collections;

export struct List<T> {
    length: i32,
    capacity: i32,
    invariant { 0 <= this.length && this.length <= this.capacity }

    mutating fn push(this, value: T)
        requires { this.length < this.capacity }
        ensures { this.length == old(this.length) + 1 }
    {
        this.length = this.length + 1;
    }
}

export fn drain_count(n: i32) -> i32
    requires { 0 <= n }
{
    mut i: i32 = 0;
    #[proof::anchor(loop_1)]
    while (i < n) {
        i = i + 1;
    }
    return i;
}
```

```zom
// file: src/collections.proof.zom (companion in the same module)
proof for demo::collections::List<T>::push(this, T) {
    proof fn lemma_length_bounded(list: List<T>)
        requires { list.length <= list.capacity }
        ensures { list.length <= list.capacity }
    {
        prove(list.length <= list.capacity);
    }
}

proof for demo::collections::drain_count::#loop_1 {
    invariant { 0 <= i && i <= n }
    decreases { n - i }
}
```

In the main file, `List<T>::push` is the unique `push` definition in the
enclosing type (no overload ambiguity), and the structured target names the
generic declaration path with its receiver/parameter selector `(this, T)`. The
`#[proof::anchor(loop_1)]` attribute is on the real `while` statement inside
`drain_count`; `demo::collections::drain_count::#loop_1` resolves within module
`collections` of package `demo` (canonical package/module path
`demo::collections`) to that loop and has access to its live header bindings
`i` and `n`. The helper lemma's explicit `requires { list.length <=
list.capacity }` supplies the premise needed to prove its `length <= capacity`
assertion; without that precondition the lemma would be unprovable for an
arbitrary list.

**Structured target syntax and resolution.** A `CompanionTarget` is
`CompanionPath ( '(' TypeList? ')' )? ( '::' '#' Identifier )?`, where
`CompanionPath ::= PathPrefix? CompanionPathSegment ( '::' CompanionPathSegment )*`
and `CompanionPathSegment ::= DeclaredDefinitionName TypeArguments?`
(segment-level generic arguments, so `List<T>` is one segment; segment names
include `init`/`deinit`/`get`/`set`/`this` via `DeclaredDefinitionName`,
matching `declaredDefinitionName` at `ZomParser.g4:1046-1053`;
`RevealStatement` keeps the non-generic `QualifiedPath`):

- `CompanionPath` is the canonical package/module path followed by the type
  and/or member path (`demo::collections::List<T>`,
  `demo::collections::List<T>::push`, `demo::collections::drain_count`).
  Generic type arguments are written in the path (`List<T>`), and the target
  names the generic declaration identity including its generic-parameter
  identity, never by unqualified textual guessing or by argument-count alone.
- The optional parenthesized `TypeList` disambiguates an overloaded
  callable by its receiver and parameter types: a leading `this` denotes the
  receiver, and each remaining entry is a parameter type in order (for example
  `demo::collections::List<T>::push(this, T)`). A non-overloaded callable may
  omit the selector; an overloaded callable without a complete selector, or a
  selector matching more than one definition, fails with `ZOM5416
  CompanionSymbolAmbiguous`.
- The optional `::#Identifier` suffix names an anchor registered by
  `#[proof::anchor(Identifier)]` on a declaration or non-expression statement
  (for example `demo::collections::drain_count::#loop_1`). Anchors are scoped
  to the enclosing module; a duplicate anchor name in that module is `ZOM5410
  CompanionProofAnchorAmbiguous`, and a missing target is `ZOM5408
  CompanionProofBindingMissing`. A duplicate `proof for` block for the same
  canonical target emits `ZOM5409 CompanionProofDuplicate`, and a malformed
  target, selector, or anchor is `ZOM5419 CompanionTargetInvalid`.

A function declaration may carry `#[proof::anchor(Identifier)]`; an anchor on a
function binds the same companion items as a function symbol target (helper
lemmas and proof statements, no contract clauses/invariant/decreases), while a
loop statement anchor binds `invariant`/`decreases`, and an anchor on another
non-expression statement binds proof statements/ghost declarations. The
package layout follows `ZomParser.g4`: a module declaration names one
identifier (`module collections;`), and the canonical package/module path
`demo::collections` is formed from the package name and that module name, never
from a multi-segment `module demo::collections;` declaration.

Companion items are checked against the target kind and have a closed
scope/local rule:

| Target | Allowed companion items | Values in scope |
|---|---|---|
| function, method, constructor, or accessor symbol or function anchor | helper `proof fn`, private helper `spec fn`, `GhostDeclaration` (through `ProofStatement`), `ProofStatement`; no new public contract clauses and no `invariant`/`decreases` | target's parameters, receiver `this`, and type parameters as read-only spec values; `res`/`err` are not in scope outside their postcondition clauses |
| class, struct, error, or interface type symbol | `invariant { P }` (conjoined with the type's invariants), `GhostDeclaration` (through `ProofStatement`), helper `proof fn`/`spec fn`, `ProofStatement` | `this` and the type's fields/`view` observables; interface targets may refer only to interface-declared `view`/members |
| loop statement anchor (`while`, C-style `for`, or `for-in`) | `invariant { P }`, `decreases { M }` (not for `for-in`), `GhostDeclaration` (through `ProofStatement`), `ProofStatement` | the loop's live bindings at its header; no names from inside the loop body |
| other non-expression statement anchor | `ProofStatement` (including `GhostDeclaration`) | lexical bindings visible at that statement; no `invariant`/`decreases` |

`ProofCompanionItem` is the closed set `FunctionDeclaration |
CompanionInvariantClause | DecreasesClause | ProofStatement`; `GhostDeclaration`
is not repeated as a separate alternative because `ProofStatement` already
derives it, and a helper `FunctionDeclaration` must be `spec`/`proof` or a
private proof helper, never an executable item. An `invariant` attached to a
function symbol has no semantic attachment point and is rejected; the example
above therefore attaches loop invariants to
`demo::collections::drain_count::#loop_1` and helper lemmas to the function
symbol. `decreases` on a `for-in` anchor emits `ZOM5605`. Companion files are
never compiled as module roots; they are loaded only by the verification stage
and may contain only spec/proof/ghost/invariant items. An executable
declaration in companion-file mode emits `ZOM5415
CompanionExecutableItemForbidden`. `assert` is not a `ProofStatement`; an
`assert(...)` in a companion file is rejected with `ZOM5013
RuntimeAssertInProofContext` and must be written as `prove(...)`.

**Injection timing and visibility.** The main file is parsed, bound, and
checked first; its canonical definition identities and anchors are frozen in
the bound module snapshot. Companion binding then runs against that frozen
snapshot before VC generation. Each `proof for` block is an isolated companion
scope: its helper `proof fn`/`spec fn` declarations are private to that block
and its target, are not visible to sibling `proof for` blocks or to ordinary
main-file name resolution, cannot be imported or exported, and do not enter
executable HIR/MIR/lowering. A helper may resolve names from the target module
and the target's parameters/receiver/type parameters per the table above, but
its declarations never shadow or conflict with main-file symbols because they
live in a separate proof namespace. The only companion effect on the target's
specification surface is an attached `invariant`/`decreases` on a type or loop
target, which becomes part of that target's contract and lock fingerprint; all
other companion content is proof-only. A companion cannot inject a contract
clause into the main file or change a sibling target's scope.

Discovery and invalidation are deterministic:

- only the exact sibling `path/name.proof.zom` of an existing main `path/name.zom`
  in the same package module is discovered; companion files are excluded from
  package module-root discovery, target source lists, import resolution, and
  ordinary compilation, and nested companions (`*.proof.proof.zom`) are never
  discovered;
- a `.proof.zom` with no matching main `.zom` emits `ZOM5417
  CompanionWithoutMain`; a companion whose path belongs to a different module
  or package emits `ZOM5418 CompanionOutsideModule`;
- binding is re-resolved per source snapshot; a change to the main file, the
  companion file, any resolved target symbol/type/anchor, or any transitive
  spec dependency invalidates and rechecks the binding; a stale or removed
  target is `ZOM5408`, never silently retained;
- companion invariants attached to a locked symbol are part of that symbol's
  specification surface and lock fingerprint, keyed by the canonical structured
  `CompanionTarget` path; helper lemmas and proof scripts are excluded unless
  they introduce an assumption (`admit`, `unsafe`, `extern`), in which case
  their assumption records are included. Phase 0 parses and scans companion
  files for specification fingerprints and assumption records even though full
  companion proof checking lands in Phase 2; a Phase 0 lock never silently
  ignores a companion invariant or assumption.
`admit` inside a companion is recorded in the manifest with its stable
`assumption_id`, is legal only in the companion proof-block scope, and is
rejected by `--deny-admit`.

#### Anti-Cheat Safety Net

- **Vacuity check (`ZOM5101 VacuousPrecondition`)**: before proving
  postconditions, the verifier checks satisfiability of the callable's
  trusted entry facts only: parameter type ranges, declared refinement
  predicates, public/protected boundary type invariants, and `requires`
  clauses, evaluated on the shared trusted type domain with every definedness
  side condition of those facts. The vacuity check tests the satisfiability of
  those trusted entry facts themselves; it does not assume the callable's own
  `ensures`, own type invariant as a conclusion, loop invariants or induction
  hypotheses, unproved callee summaries, `spec fn` bodies that are opaque in
  this context, `admit` facts, or arbitrary path conditions. When proving the
  body or postcondition, a `requires` clause is an entry premise only after its
  entry edge proves or guards it, and a boundary type invariant is an entry
  premise only at an encapsulated boundary entry after
  construction/establishment. If the trusted entry conjunction is
  unsatisfiable, `ZOM5101` is emitted at the `requires` clause and the contract
  is rejected. An SMT `unknown` does not produce `ZOM5101`; it produces
  `unknown_incomplete`/`unknown_timeout` and cannot authorize a `proved`
  verdict. Empty refinement domains emit `ZOM5103 EmptyRefinementType`. More
  generally, an obligation is `proved` only when every premise it uses is
  either a trusted entry fact or itself proved; an unproved/unknown premise or
  an undefined subexpression remains a dependency and makes the conclusion
  `unknown`/`refuted`, never `proved` and never vacuously true.
- **Contract match pattern shadowing**: in a contract/spec `match`, a bare
  identifier pattern is never an implicit fresh binding. It resolves to a
  visible `const`, zero-argument enum variant, or unit constructor when one
  exists; if no such declaration resolves, or the spelling is constant-style
  and would create a fresh binder, it is rejected with `ZOM5102
  ContractPatternShadowsConstant`. Literal patterns and qualified enum
  patterns (`Type::Variant`) remain legal; fresh bindings must use the
  explicit `name @ _` form (or `_` when unused). This forbids constant-style
  implicit bindings.
- **Zero implicit axiom ledger**: `verify-manifest.json` (default package-root
  path, overridable with `--manifest=<path>`) separates source assumptions
  from trusted-computing-base entries. The `assumptions` array enumerates each
  source assumption: each `admit` statement, each `#[verify(assume)]`
  declaration, each `unsafe` block/operation, and each `extern`
  block/function, with kind, canonical symbol, scope, source location,
  `spec_fingerprint`, canonical resolved `proposition`, `proposition_digest`,
  stable `assumption_id`, and transitive `dependency_assumption_ids`. The
  `trusted_computing_base` array separately enumerates the solver, compiler,
  backend, runtime, OS, hardware, and optional Level 4 kernel identities and
  scopes. The manifest also records `verification_closure` (every symbol and
  spec fingerprint actually verified or used as a dependency), contract
  verdicts with their full transitive assumption closure, certificate status,
  bounds-elimination eligibility, the deterministic rlimit, and the Level 4
  mode and artifacts. A source assumption absent from the manifest is rejected
  with `ZOM5311 UnlistedAssumption`; a malformed or unreadable manifest is
  `ZOM5308 VerifyManifestInvalid`. Its deterministic shape is:

```json
{
  "package": "example",
  "target": "x86_64-unknown-linux-gnu",
  "compiler_identity": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
  "solver": {
    "backend": "z3",
    "identity_digest": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
    "certificate_policy": "checked_certificate_required_for_elimination"
  },
  "rlimit": 1000000,
  "level4": {
    "mode": "none",
    "artifact_status": "none",
    "certificate_status": "not_applicable"
  },
  "trusted_computing_base": [
    {
      "kind": "backend",
      "identity_digest": "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
      "scope": "LLVM translation and object emission"
    },
    {
      "kind": "compiler",
      "identity_digest": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
      "scope": "compiler frontend, ownership, and MIR verification"
    },
    {
      "kind": "hardware",
      "identity_digest": "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
      "scope": "target processor and memory semantics"
    },
    {
      "kind": "os",
      "identity_digest": "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee",
      "scope": "target operating system process and memory model"
    },
    {
      "kind": "runtime",
      "identity_digest": "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
      "scope": "C runtime, panic boundary, and platform entry"
    },
    {
      "kind": "solver",
      "identity_digest": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
      "scope": "pinned Z3 SMT backend, model and certificate production"
    }
  ],
  "verification_closure": [
    {
      "symbol": "crate::buffer::copy_into",
      "spec_fingerprint": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    },
    {
      "symbol": "crate::proofs::lemma_copy",
      "spec_fingerprint": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    }
  ],
  "contracts": [
    {
      "symbol": "crate::buffer::copy_into",
      "spec_fingerprint": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "status": "proved",
      "evidence_mode": "static_proof",
      "certificate_status": "unchecked",
      "premise_closure_digest": "4444444444444444444444444444444444444444444444444444444444444444",
      "bounds_elimination_eligible": false,
      "assumption_ids": [],
      "dependency_symbols": []
    }
  ],
  "assumptions": [
    {
      "assumption_id": "1111111111111111111111111111111111111111111111111111111111111111",
      "kind": "admit",
      "symbol": "crate::proofs::lemma_copy",
      "scope": "proof_block:12",
      "location": {
        "file": "src/buffer.proof.zom",
        "line": 12,
        "column": 5,
        "end_line": 12,
        "end_column": 11
      },
      "spec_fingerprint": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "proposition": "(forall i: Int. i >= 0 ==> to_int(copy_into(i), i32) == to_int(i, i32))",
      "proposition_digest": "2222222222222222222222222222222222222222222222222222222222222222",
      "dependency_assumption_ids": []
    }
  ]
}
```

  The manifest is unversioned canonical JSON with no `version` or
  `schema_version` field. `solver` is `null` for Level 1-only runs (no SMT
  solver invoked) and an object with `backend`, `identity_digest`, and the
  fixed `certificate_policy` `checked_certificate_required_for_elimination`
  when a solver was invoked. The `assumptions` array is sorted canonically by
  `(symbol, kind, scope, proposition_digest, assumption_id)` and its `kind`
  covers only the four source assumptions: `admit`, `verify_assume`, `unsafe`,
  and `extern`. Solver, compiler, backend, runtime, OS, hardware, and Level 4
  kernel trust are not source assumptions and live only in
  `trusted_computing_base`; `trusted_computing_base` always contains
  `compiler`, `backend`, `runtime`, `os`, and `hardware`, contains `solver`
  when `solver` is non-null, and contains `level4_kernel` when a Level 4 kernel
  was invoked to check a produced artifact (`level4.artifact_status` is
  `produced` with mode `lean4`). `verification_closure` is the exact sorted set
  of symbols and spec fingerprints whose summaries/contracts were verified or
  used in this run; every contract entry and assumption dependency must be
  present in it.
  Several distinct assumptions may share one `symbol` (for example two `admit`
  statements in one proof function, or an `extern` declaration and an `unsafe`
  block in one function); duplicate `assumption_id` values or exact duplicate
  records are rejected. A `contracts` entry has one record per unique symbol;
  duplicate contract symbols are rejected. Its schema is:

```json
{
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "title": "ZOM Verification Manifest",
  "type": "object",
  "additionalProperties": false,
  "required": ["package", "target", "compiler_identity", "solver", "rlimit",
               "level4", "trusted_computing_base", "verification_closure",
               "contracts", "assumptions"],
  "properties": {
    "package": {"type": "string", "minLength": 1},
    "target": {"type": "string", "minLength": 1},
    "compiler_identity": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
    "solver": {
      "oneOf": [
        {"type": "null"},
        {
          "type": "object",
          "additionalProperties": false,
          "required": ["backend", "identity_digest", "certificate_policy"],
          "properties": {
            "backend": {"type": "string", "minLength": 1},
            "identity_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
            "certificate_policy": {
              "const": "checked_certificate_required_for_elimination"
            }
          }
        }
      ]
    },
    "rlimit": {"type": "integer", "minimum": 1},
    "level4": {
      "type": "object",
      "additionalProperties": false,
      "required": ["mode", "artifact_status", "certificate_status"],
      "properties": {
        "mode": {"enum": ["none", "lean4", "backend_equivalence"]},
        "artifact_status": {"enum": ["none", "not_produced", "produced"]},
        "certificate_status": {"enum": ["not_applicable", "unavailable", "unchecked", "checked"]},
        "identity_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "artifact_manifest_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "pre_erasure_vc_input_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "artifact_binding_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "checked_vcs": {
          "type": "array",
          "uniqueItems": true,
          "items": {"type": "string", "pattern": "^[0-9a-f]{64}$"}
        }
      },
      "allOf": [
        {
          "if": {"properties": {"mode": {"const": "none"}}, "required": ["mode"]},
          "then": {
            "properties": {
              "artifact_status": {"const": "none"},
              "certificate_status": {"const": "not_applicable"},
              "identity_digest": false,
              "artifact_manifest_digest": false,
              "pre_erasure_vc_input_digest": false,
              "artifact_binding_digest": false,
              "checked_vcs": false
            }
          }
        },
        {
          "if": {"properties": {"mode": {"enum": ["lean4", "backend_equivalence"]}},
                 "required": ["mode"]},
          "then": {
            "required": ["checked_vcs"],
            "properties": {
              "artifact_status": {"enum": ["not_produced", "produced"]}
            },
            "allOf": [
              {
                "if": {"properties": {"artifact_status": {"const": "not_produced"}},
                       "required": ["artifact_status"]},
                "then": {
                  "properties": {
                    "checked_vcs": {"maxItems": 0},
                    "certificate_status": {"enum": ["unavailable", "not_applicable"]},
                    "artifact_manifest_digest": false,
                    "pre_erasure_vc_input_digest": false,
                    "artifact_binding_digest": false
                  }
                }
              },
              {
                "if": {"properties": {"artifact_status": {"const": "produced"}},
                       "required": ["artifact_status"]},
                "then": {
                  "required": ["identity_digest", "artifact_manifest_digest",
                               "pre_erasure_vc_input_digest",
                               "artifact_binding_digest"],
                  "properties": {
                    "checked_vcs": {"minItems": 1},
                    "certificate_status": {"enum": ["unchecked", "checked"]}
                  }
                }
              }
            ]
          }
        }
      ]
    },
    "trusted_computing_base": {
      "type": "array",
      "minItems": 1,
      "items": {"$ref": "#/$defs/tcb_entry"}
    },
    "verification_closure": {
      "type": "array",
      "items": {"$ref": "#/$defs/closure_entry"}
    },
    "contracts": {
      "type": "array",
      "items": {"$ref": "#/$defs/contract"}
    },
    "assumptions": {
      "type": "array",
      "items": {"$ref": "#/$defs/assumption"}
    }
  },
  "$defs": {
    "location": {
      "type": "object",
      "additionalProperties": false,
      "required": ["file", "line", "column", "end_line", "end_column"],
      "properties": {
        "file": {"type": "string"},
        "line": {"type": "integer", "minimum": 1},
        "column": {"type": "integer", "minimum": 1},
        "end_line": {"type": "integer", "minimum": 1},
        "end_column": {"type": "integer", "minimum": 1}
      }
    },
    "tcb_entry": {
      "type": "object",
      "additionalProperties": false,
      "required": ["kind", "identity_digest", "scope"],
      "properties": {
        "kind": {
          "enum": ["solver", "compiler", "backend", "runtime", "os",
                   "hardware", "level4_kernel"]
        },
        "identity_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "scope": {"type": "string", "minLength": 1}
      }
    },
    "closure_entry": {
      "type": "object",
      "additionalProperties": false,
      "required": ["symbol", "spec_fingerprint"],
      "properties": {
        "symbol": {"type": "string", "minLength": 1},
        "spec_fingerprint": {"type": "string", "pattern": "^[0-9a-f]{64}$"}
      }
    },
    "contract": {
      "type": "object",
      "additionalProperties": false,
      "required": ["symbol", "spec_fingerprint", "status", "evidence_mode",
                   "certificate_status", "premise_closure_digest",
                   "bounds_elimination_eligible", "assumption_ids",
                   "dependency_symbols"],
      "properties": {
        "symbol": {"type": "string", "minLength": 1},
        "spec_fingerprint": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "status": {"enum": ["proved", "refuted", "unknown_timeout", "unknown_incomplete"]},
        "evidence_mode": {"enum": ["static_proof", "oracle_sampling", "runtime_replay"]},
        "certificate_status": {"enum": ["checked", "unchecked", "none"]},
        "premise_closure_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "bounds_elimination_eligible": {"type": "boolean"},
        "assumption_ids": {
          "type": "array",
          "uniqueItems": true,
          "items": {"type": "string", "pattern": "^[0-9a-f]{64}$"}
        },
        "dependency_symbols": {
          "type": "array",
          "uniqueItems": true,
          "items": {"type": "string", "minLength": 1}
        }
      }
    },
    "assumption": {
      "type": "object",
      "additionalProperties": false,
      "required": ["assumption_id", "kind", "symbol", "scope", "location",
                   "spec_fingerprint", "proposition", "proposition_digest",
                   "dependency_assumption_ids"],
      "properties": {
        "assumption_id": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "kind": {"enum": ["admit", "verify_assume", "unsafe", "extern"]},
        "symbol": {"type": "string", "minLength": 1},
        "scope": {"type": "string", "minLength": 1},
        "location": {"$ref": "#/$defs/location"},
        "spec_fingerprint": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "proposition": {"type": "string", "minLength": 1},
        "proposition_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "dependency_assumption_ids": {
          "type": "array",
          "uniqueItems": true,
          "items": {"type": "string", "pattern": "^[0-9a-f]{64}$"}
        }
      }
    }
  }
}
```

  `compiler_identity`, `solver.identity_digest`, TCB digests, and all
  fingerprints are 64-digit lowercase SHA-256 hex strings. `level4.mode` is the
  requested verification mode (`none`, `lean4`, or `backend_equivalence`), while
  `level4.artifact_status` and `level4.certificate_status` describe the actual
  certificate/artifact outcome: `artifact_status` is `none` for no Level 4
  request, `not_produced` when a request produced no artifact (for example a
  first Level 4 request rejected because `certificate_unavailable`, with no
  verified VC and `checked_vcs: []`), or `produced` when an artifact exists.
  `certificate_status` at the Level 4 object is `not_applicable` for mode
  `none`, `unavailable` (or `not_applicable` for an unsupported shape) when no
  artifact was produced, and `unchecked`/`checked` for a produced artifact;
  `artifact_manifest_digest` is forbidden when no artifact exists and required
  when `artifact_status` is `produced`, along with `identity_digest`,
  `pre_erasure_vc_input_digest` (the digest of the retained pre-erasure
  `CanonicalVerificationInput`), `artifact_binding_digest` (the digest of the
  independent post-erasure/post-monomorphization `VerificationArtifactBinding`
  that binds the pre-erasure input to the erased revision, coverage digest,
  and monomorphization mapping), and a non-empty `checked_vcs`. This distinguishes the request mode from the
  certificate/artifact state; a missing-certificate request is represented as
  `mode: "lean4", artifact_status: "not_produced", certificate_status:
  "unavailable", checked_vcs: []` and does not claim any verified VC.
  `trusted_computing_base` is sorted by `(kind, identity_digest, scope)`,
  `verification_closure` and `contracts` by symbol, and `assumptions` by
  `(symbol, kind, scope, proposition_digest, assumption_id)`. `ZOM5308
  VerifyManifestInvalid` rejects any missing/extra field, malformed digest,
  duplicate contract symbol, duplicate `assumption_id`, missing TCB entry,
  missing closure symbol, or non-canonical ordering; `ZOM5311 UnlistedAssumption`
  rejects any source assumption absent from the ledger; the validator never
  accepts an implicit assumption or an unrecorded solver identity. A contract
  whose `assumption_ids` is non-empty is proved only under those recorded
  assumptions; it cannot authorize bounds-check elimination, and adding an
  assumption is a contract weakening. Contract `certificate_status` is `checked`
  only when an independent certificate check (solver proof certificate or Level
  4 kernel) succeeded, `unchecked` when the verdict rests on trusted solver
  UNSAT/SAT without a checked certificate, and `none` when no solver was
  involved. `premise_closure_digest` binds the canonical sorted premise closure
  (entry facts, invariant/definedness premises, callee summaries, and instance
  mapping) covered by that certificate; `bounds_elimination_eligible` is true
  only for a `static_proof` contract with empty `assumption_ids`,
  `certificate_status: "checked"`, a verified `premise_closure_digest` covering
  every premise and monomorphized site/operand mapping, and an exact
  site/operand match.

  `--deny-admit` rejects any `admit` or `#[verify(assume)]` with `ZOM5309
  VerificationAssumptionDenied`; the manifest still lists `unsafe` and `extern`
  for auditability. Any `unknown` obligation in a verification-requested module
  is fail-closed: it emits `ZOM5212 VerificationUnknown` (a warning diagnostic),
  exits with code `2` when no error diagnostic or refuted obligation exists,
  and blocks `GhostErasedMir`/`VerifiedExecutableMir` publication. There is no
  opt-in flag that permits publishing a module with an unproved `unknown`
  obligation. The manifest records both source assumptions and the solver TCB;
  a solver UNSAT without a checked certificate is trusted for contract verdicts
  under the recorded solver TCB, but it never authorizes bounds-check
  elimination, and Level 4 checks cover only the admitted fragment recorded in
  `level4.checked_vcs`.

#### Structured Repair Protocol And Deterministic Budget

`zomc verify --format=json` emits exactly one JSON object on stdout and no
ANSI or human text; diagnostics and operational messages go to stderr. `--only`
accepts a canonical symbol path (a unique suffix is accepted only when it
resolves to exactly one symbol); without `--only`, the command selects every
contract-bearing or verification-requested symbol in the package and emits one
report entry per symbol, sorted by symbol. Combining `--format=json` with no
symbols that carry obligations is a usage error (exit 3). `zomc lsp` exposes
the same report through the RFC 0023 snapshot facade as the `zom/verify`
request, bound to the document snapshot/version; canceled or stale requests
publish nothing. The JSON schema has no `version` or `schema_version` field:

```json
{
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "title": "ZOM Verification Report",
  "oneOf": [
    {
      "type": "object",
      "additionalProperties": false,
      "required": ["outcome", "status", "rlimit", "settings", "reports", "diagnostics"],
      "properties": {
        "outcome": {"const": "completed"},
        "status": {"enum": ["proved", "refuted", "unknown_timeout", "unknown_incomplete"]},
        "rlimit": {"type": "integer", "minimum": 1},
        "settings": {"$ref": "#/$defs/settings"},
        "reports": {"type": "array", "minItems": 1,
                    "items": {"$ref": "#/$defs/symbol_report"}},
        "diagnostics": {"type": "array", "items": {"$ref": "#/$defs/diagnostic"}}
      }
    },
    {
      "type": "object",
      "additionalProperties": false,
      "required": ["outcome", "status", "rlimit", "settings", "reports", "diagnostics"],
      "properties": {
        "outcome": {"const": "diagnostics"},
        "status": {"const": "none"},
        "rlimit": {"type": "integer", "minimum": 1},
        "settings": {"$ref": "#/$defs/settings"},
        "reports": {"type": "array", "maxItems": 0},
        "diagnostics": {
          "type": "array",
          "minItems": 1,
          "contains": {"$ref": "#/$defs/error_diagnostic"},
          "items": {"$ref": "#/$defs/diagnostic"}
        }
      }
    },
    {
      "type": "object",
      "additionalProperties": false,
      "required": ["outcome", "status", "rlimit", "settings", "reports",
                   "diagnostics", "incident"],
      "properties": {
        "outcome": {"const": "incident"},
        "status": {"const": "none"},
        "rlimit": {"type": "integer", "minimum": 1},
        "settings": {"$ref": "#/$defs/settings"},
        "reports": {"type": "array", "maxItems": 0},
        "diagnostics": {"type": "array", "items": {"$ref": "#/$defs/diagnostic"}},
        "incident": {"$ref": "#/$defs/incident"}
      }
    },
    {
      "type": "object",
      "additionalProperties": false,
      "required": ["outcome", "status", "rlimit", "settings", "reports",
                   "diagnostics", "operational"],
      "properties": {
        "outcome": {"const": "operational_failure"},
        "status": {"const": "none"},
        "rlimit": {"type": "integer", "minimum": 1},
        "settings": {"$ref": "#/$defs/settings"},
        "reports": {"type": "array", "maxItems": 0},
        "diagnostics": {"type": "array", "items": {"$ref": "#/$defs/diagnostic"}},
        "operational": {"$ref": "#/$defs/operational"}
      }
    },
    {
      "type": "object",
      "additionalProperties": false,
      "required": ["outcome", "status", "reports", "diagnostics", "usage"],
      "properties": {
        "outcome": {"const": "usage_error"},
        "status": {"const": "none"},
        "rlimit": {"type": "integer", "minimum": 1},
        "settings": {"$ref": "#/$defs/settings"},
        "reports": {"type": "array", "maxItems": 0},
        "diagnostics": {"type": "array", "maxItems": 0},
        "usage": {"$ref": "#/$defs/usage"}
      }
    }
  ],
  "$defs": {
    "location": {
      "type": "object",
      "additionalProperties": false,
      "required": ["file", "line", "column", "end_line", "end_column"],
      "properties": {
        "file": {"type": "string"},
        "line": {"type": "integer", "minimum": 1},
        "column": {"type": "integer", "minimum": 1},
        "end_line": {"type": "integer", "minimum": 1},
        "end_column": {"type": "integer", "minimum": 1}
      }
    },
    "settings": {
      "type": "object",
      "additionalProperties": false,
      "required": ["snapshot_digest", "target", "rlimit", "deny_admit",
                   "level4_mode", "solver"],
      "properties": {
        "snapshot_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "target": {"type": "string", "minLength": 1},
        "rlimit": {"type": "integer", "minimum": 1},
        "deny_admit": {"type": "boolean"},
        "level4_mode": {"enum": ["none", "lean4", "backend_equivalence"]},
        "solver": {
          "oneOf": [
            {"type": "null"},
            {
              "type": "object",
              "additionalProperties": false,
              "required": ["backend", "identity_digest"],
              "properties": {
                "backend": {"type": "string", "minLength": 1},
                "identity_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"}
              }
            }
          ]
        }
      }
    },
    "callee_contract": {
      "type": "object",
      "additionalProperties": false,
      "required": ["symbol", "spec_fingerprint"],
      "properties": {
        "symbol": {"type": "string"},
        "spec_fingerprint": {"type": "string", "pattern": "^[0-9a-f]{64}$"}
      }
    },
    "minimal_context": {
      "type": "object",
      "additionalProperties": false,
      "required": ["declaration", "requires", "ensures", "path_conditions",
                   "callee_contracts", "spec_definitions", "ghost_assumptions"],
      "properties": {
        "declaration": {"type": "string"},
        "requires": {"type": "array", "items": {"type": "string"}},
        "ensures": {"type": "array", "items": {"type": "string"}},
        "path_conditions": {"type": "array", "items": {"type": "string"}},
        "callee_contracts": {
          "type": "array",
          "items": {"$ref": "#/$defs/callee_contract"}
        },
        "spec_definitions": {"type": "array", "items": {"type": "string"}},
        "ghost_assumptions": {"type": "array", "items": {"type": "string"}}
      }
    },
    "literal_value": {
      "type": "object",
      "additionalProperties": false,
      "required": ["name", "type", "value_zom"],
      "properties": {
        "name": {"type": "string"},
        "type": {"type": "string"},
        "value_zom": {"type": "string"}
      }
    },
    "counterexample": {
      "oneOf": [
        {
          "type": "object",
          "additionalProperties": false,
          "required": ["evidence_kind", "complete", "replayable", "values",
                       "reproduction_test"],
          "properties": {
            "evidence_kind": {"const": "input_witness"},
            "complete": {"const": true},
            "replayable": {"const": true},
            "values": {"type": "array", "items": {"$ref": "#/$defs/literal_value"}},
            "reproduction_test": {"type": "string", "minLength": 1}
          }
        },
        {
          "type": "object",
          "additionalProperties": false,
          "required": ["evidence_kind", "complete", "replayable", "values"],
          "properties": {
            "evidence_kind": {"const": "logical_countermodel"},
            "complete": {"const": true},
            "replayable": {"const": false},
            "values": {"type": "array", "items": {"$ref": "#/$defs/literal_value"}}
          }
        },
        {
          "type": "object",
          "additionalProperties": false,
          "required": ["evidence_kind", "complete", "replayable", "assumptions"],
          "properties": {
            "evidence_kind": {"const": "unsat_core"},
            "complete": {"const": true},
            "replayable": {"const": false},
            "assumptions": {
              "type": "array",
              "minItems": 1,
              "items": {"type": "string", "minLength": 1}
            }
          }
        }
      ]
    },
    "solver_hotspot": {
      "type": "object",
      "additionalProperties": false,
      "required": ["total_steps", "dominant_theory", "theories", "attribution"],
      "properties": {
        "total_steps": {"type": "integer", "minimum": 0},
        "dominant_theory": {"type": "string"},
        "theories": {
          "type": "array",
          "items": {
            "type": "object",
            "additionalProperties": false,
            "required": ["theory", "steps", "conflicts"],
            "properties": {
              "theory": {"type": "string"},
              "steps": {"type": "integer", "minimum": 0},
              "conflicts": {"type": "integer", "minimum": 0}
            }
          }
        },
        "attribution": {"type": "string"}
      }
    },
    "repair_suggestion": {
      "type": "object",
      "additionalProperties": false,
      "required": ["kind", "target", "suggestion"],
      "properties": {
        "kind": {
          "enum": ["strengthen_requires", "weaken_requires", "add_invariant",
                   "add_decreases", "add_lemma", "add_reveal",
                   "add_proof_assert", "add_refinement", "add_bounds_premise",
                   "add_frame_clause", "add_raises_postcondition",
                   "fix_machine_safety", "add_companion_proof",
                   "remove_unsound_cast", "split_function", "add_entry_guard",
                   "add_definedness", "provide_certificate"]
        },
        "target": {"type": "string"},
        "suggestion": {"type": "string"}
      }
    },
    "repair": {
      "type": "object",
      "additionalProperties": false,
      "required": ["summary", "suggestions"],
      "properties": {
        "summary": {"type": "string"},
        "suggestions": {
          "type": "array",
          "items": {"$ref": "#/$defs/repair_suggestion"}
        }
      }
    },
    "sampling": {
      "type": "object",
      "additionalProperties": false,
      "required": ["seed", "iterations", "completed"],
      "properties": {
        "seed": {"type": "integer", "minimum": 0},
        "iterations": {"type": "integer", "minimum": 1},
        "completed": {"type": "boolean"}
      }
    },
    "obligation": {
      "type": "object",
      "additionalProperties": false,
      "required": ["obligation_id", "kind", "status", "evidence_mode", "location",
                   "body_digest", "checkpoint", "minimal_context", "assumption_ids"],
      "properties": {
        "obligation_id": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "kind": {
          "enum": ["precondition_vacuity", "precondition", "entry_precondition",
                   "entry_guard_equivalence", "postcondition", "raises_postcondition",
                   "loop_invariant_entry", "loop_invariant_preservation",
                   "loop_invariant_exit", "break_exit", "decreases_nonnegative",
                   "decreases_strict", "termination", "refinement",
                   "integer_overflow", "machine_division", "machine_remainder",
                   "machine_shift", "cast_check", "bounds_check", "definedness",
                   "panic_reachability", "residual_frame", "interface_liskov",
                   "contract_match", "proof_assert", "prophecy", "purity",
                   "oracle_property", "oracle_fuzz", "oracle_repro"]
        },
        "status": {
          "enum": ["proved", "refuted", "unknown_timeout", "unknown_incomplete"]
        },
        "evidence_mode": {
          "enum": ["static_proof", "oracle_sampling", "runtime_replay"]
        },
        "location": {"$ref": "#/$defs/location"},
        "body_digest": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "checkpoint": {
          "type": "object",
          "additionalProperties": false,
          "required": ["block_ordinal", "site_ordinal", "site_key"],
          "properties": {
            "block_ordinal": {"type": "integer", "minimum": 0},
            "site_ordinal": {"type": "integer", "minimum": 0},
            "site_key": {"type": "string", "minLength": 1}
          }
        },
        "minimal_context": {"$ref": "#/$defs/minimal_context"},
        "assumption_ids": {
          "type": "array",
          "uniqueItems": true,
          "items": {"type": "string", "pattern": "^[0-9a-f]{64}$"}
        },
        "sampling": {"$ref": "#/$defs/sampling"},
        "counterexample": {"$ref": "#/$defs/counterexample"},
        "solver_hotspot": {"$ref": "#/$defs/solver_hotspot"},
        "repair": {"$ref": "#/$defs/repair"},
        "reason": {"type": "string"}
      },
      "allOf": [
        {
          "if": {"properties": {"status": {"const": "refuted"}}, "required": ["status"]},
          "then": {"required": ["counterexample"]}
        },
        {
          "if": {
            "required": ["status", "counterexample"],
            "properties": {
              "status": {"enum": ["proved", "unknown_timeout", "unknown_incomplete"]},
              "counterexample": {
                "type": "object",
                "required": ["replayable"],
                "properties": {"replayable": {"const": true}}
              }
            }
          },
          "then": false
        },
        {
          "if": {"properties": {"status": {"const": "unknown_timeout"}}, "required": ["status"]},
          "then": {"required": ["solver_hotspot", "reason"]}
        },
        {
          "if": {"properties": {"status": {"const": "unknown_incomplete"}}, "required": ["status"]},
          "then": {"required": ["reason"]}
        },
        {
          "if": {"properties": {"evidence_mode": {"const": "oracle_sampling"}},
                 "required": ["evidence_mode"]},
          "then": {"required": ["sampling"]}
        },
        {
          "if": {
            "properties": {
              "kind": {"const": "precondition_vacuity"},
              "status": {"const": "refuted"}
            },
            "required": ["kind", "status"]
          },
          "then": {
            "properties": {
              "counterexample": {
                "properties": {"evidence_kind": {"const": "unsat_core"}}
              }
            }
          }
        },
        {
          "if": {
            "properties": {
              "kind": {"enum": ["oracle_property", "oracle_fuzz", "oracle_repro"]},
              "status": {"const": "refuted"}
            },
            "required": ["kind", "status"]
          },
          "then": {
            "properties": {
              "counterexample": {
                "properties": {
                  "evidence_kind": {"const": "input_witness"},
                  "replayable": {"const": true},
                  "complete": {"const": true},
                  "reproduction_test": {"type": "string", "minLength": 1}
                }
              }
            }
          }
        }
      ]
    },
    "symbol_report": {
      "type": "object",
      "additionalProperties": false,
      "required": ["symbol", "spec_fingerprint", "status", "evidence_mode",
                   "obligations"],
      "properties": {
        "symbol": {"type": "string", "minLength": 1},
        "spec_fingerprint": {"type": "string", "pattern": "^[0-9a-f]{64}$"},
        "status": {
          "enum": ["proved", "refuted", "unknown_timeout", "unknown_incomplete"]
        },
        "evidence_mode": {
          "enum": ["static_proof", "oracle_sampling", "runtime_replay"]
        },
        "obligations": {
          "type": "array",
          "minItems": 1,
          "items": {"$ref": "#/$defs/obligation"}
        }
      }
    },
    "diagnostic": {
      "type": "object",
      "additionalProperties": false,
      "required": ["code", "symbolic_name", "severity", "arguments"],
      "properties": {
        "code": {"type": "string", "pattern": "^ZOM[0-9]{4}$"},
        "symbolic_name": {"type": "string", "minLength": 1},
        "severity": {"enum": ["error", "warning", "note"]},
        "location": {
          "oneOf": [
            {"$ref": "#/$defs/location"},
            {"type": "null"}
          ]
        },
        "arguments": {"type": "array", "items": {"type": "string"}}
      }
    },
    "error_diagnostic": {
      "type": "object",
      "required": ["severity"],
      "properties": {"severity": {"const": "error"}}
    },
    "operational": {
      "type": "object",
      "additionalProperties": false,
      "required": ["domain", "kind", "message"],
      "properties": {
        "domain": {"type": "string", "minLength": 1},
        "kind": {
          "enum": ["solver_unavailable", "solver_failed", "toolchain_unavailable",
                   "io_failure", "allocation_failure", "other"]
        },
        "message": {"type": "string", "minLength": 1}
      }
    },
    "incident": {
      "type": "object",
      "additionalProperties": false,
      "required": ["domain", "phase", "kind"],
      "properties": {
        "domain": {"type": "string", "minLength": 1},
        "phase": {"type": "string", "minLength": 1},
        "kind": {"type": "string", "minLength": 1}
      }
    },
    "usage": {
      "type": "object",
      "additionalProperties": false,
      "required": ["kind", "message"],
      "properties": {
        "kind": {
          "enum": ["unknown_flag", "invalid_value", "missing_argument",
                   "no_selection", "malformed_request", "stale_report",
                   "ineligible_witness", "other"]
        },
        "message": {"type": "string", "minLength": 1}
      }
    }
  }
}
```

**CLI/LSP report example.** A minimal completed CLI/LSP `zom/verify` report
carrying an `entry_guard_equivalence` obligation has this shape (all digests
are 64-digit lowercase hex). This sample is a public-entry guard obligation
and therefore denotes the bidirectional equivalence
`guard_success <==> P_math(arguments)` required for public entries:

```json
{
  "outcome": "completed",
  "status": "proved",
  "rlimit": 1000000,
  "settings": {
    "snapshot_digest": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    "target": "x86_64-unknown-linux-gnu",
    "rlimit": 1000000,
    "deny_admit": false,
    "level4_mode": "none",
    "solver": {
      "backend": "z3",
      "identity_digest": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
    }
  },
  "reports": [
    {
      "symbol": "demo::collections::nonnegative",
      "spec_fingerprint": "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
      "status": "proved",
      "evidence_mode": "static_proof",
      "obligations": [
        {
          "obligation_id": "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
          "kind": "entry_guard_equivalence",
          "status": "proved",
          "evidence_mode": "static_proof",
          "location": {
            "file": "src/collections.zom",
            "line": 18,
            "column": 5,
            "end_line": 18,
            "end_column": 24
          },
          "body_digest": "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee",
          "checkpoint": {
            "block_ordinal": 0,
            "site_ordinal": 0,
            "site_key": "entry_guard_equivalence:18:5"
          },
          "minimal_context": {
            "declaration": "export fn nonnegative(x: i32) -> i32",
            "requires": ["x >= 0"],
            "ensures": [],
            "path_conditions": [],
            "callee_contracts": [],
            "spec_definitions": [],
            "ghost_assumptions": []
          },
          "assumption_ids": []
        }
      ]
    }
  ],
  "diagnostics": []
}
```

**Evidence by obligation kind.** The schema's `counterexample` object is a
discriminated union; not every refutation has an executable input witness:

- `precondition_vacuity` refutations have no input witness. They use
  `evidence_kind: "unsat_core"` with the minimal contradictory entry
  assumptions and no `reproduction_test`; `replayable` is false.
- Executable obligations (`precondition`, `entry_precondition`,
  `entry_guard_equivalence`, `postcondition`, `raises_postcondition`, loop
  entry/preservation/exit and break-exit obligations, decrease obligations,
  `refinement`, `integer_overflow`, `machine_division`, `machine_remainder`,
  `machine_shift`, `cast_check`, `bounds_check`, `definedness`,
  `panic_reachability`, and Level 1 oracle obligations) use
  `evidence_kind: "input_witness"` when the
  refutation has concrete ZOM-literal inputs and a runnable replay path. The
  witness is complete, `replayable` is true, `values` are ZOM literals, and a
  self-contained `#[verify(repro)]` `reproduction_test` is required. For a
  zero-argument callable, `values` is the empty array and the reproduction test
  binds no inputs; `values` is non-empty for an input-taking callable. Replay
  rules are kind-aware: a normal success postcondition failure runs the call
  and reports the concrete return value that violates `ensures`; a residual
  `raises_postcondition` failure propagates and compares the observed residual
  error against the witness with the declared error role; a
  `panic_reachability` or panic-edge refutation runs the call in the isolated
  replay entry and reproduces only when the call takes the panic boundary with
  matching inputs (a normal return is not a reproduction); a `definedness` or
  `bounds_check` failure reproduces the guarded trap/panic. If the obligation
  has no runnable replay path or the witness is not representable as ZOM
  literals, it uses `evidence_kind: "logical_countermodel"` instead of being
  downgraded to `unknown`.

  **Isolated replay entry.** A `replayable: true` witness is replayed through
  the separate `zomc verify --replay=<report.json> --obligation=<obligation_id>`
  entry (optionally with `--only=<symbol>` checked against the report). The
  replay driver validates the report against the JSON schema and requires the
  report to bind the original obligation: `settings.snapshot_digest` must match
  the digest of the current source snapshot, `settings.target` must match the
  requested target triple, and the selected obligation's `body_digest`
  (SHA-256 `SemanticFunctionBodyDigest`), exact `checkpoint`
  (`block_ordinal`, `site_ordinal`, `site_key`), `obligation_id`, `kind`,
  `symbol`, `spec_fingerprint`, and `location` must match the current
  analysis. A missing, foreign, or stale report is an input error
  (`usage_error`, `kind: "stale_report"`, exit 3) and builds no harness.
  Before generating any harness the driver also requires the selected
  obligation to have `status == "refuted"`, and revalidates witness
  eligibility and types: `counterexample` must be the `input_witness` branch
  with `complete: true`, `replayable: true`, concrete ZOM-literal `values`
  matching the target's parameter count and typed carriers, and a
  `reproduction_test`; a non-refuted obligation, a logical/unsat witness, or
  a mistyped/incomplete witness is an input error (`usage_error`, `kind:
  "ineligible_witness"`, exit 3) and builds no harness. Before generating the
  harness the driver also verifies that the `input_witness` satisfies the
  applicability preconditions of the reconstructed obligation: for
  postconditions, function-body assertions, loop, definedness, and other
  body/execution obligations, the witness must satisfy the function's entry
  `requires` `P_math(args)`, parameter refinements, and receiver invariants
  (for methods), so a `requires { x >= 0 }` / `ensures (res) { res >= 0 }`
  postcondition cannot be falsely "reproduced" on an unguarded replay path with
  `x = -1`; for
  `entry_guard_equivalence` the witness is checked against the guard
  obligation's own input domain (carrier types and external facts, without
  pre-assuming `P_math`). A witness that violates these applicability
  preconditions is an input error (`usage_error`, `kind:
  "ineligible_witness"`, exit 3) and builds no harness. On a matching
  snapshot and eligible witness the driver reconstructs the target obligation
  and its typed inputs from that snapshot and builds an ephemeral replay
  harness from the target's structurally verified executable MIR while
  retaining every runtime check and guard (no bounds elimination and no check
  deletion from a certificate). The normal compile/publication gate remains fail-closed: a
  module with a refuted or unknown obligation still cannot publish
  `GhostErasedMir`/`VerifiedExecutableMir`, a manifest contract entry, or a
  cache value through normal compilation. Replay is a separate diagnostic path
  with a non-publishable `ReplayOnly` lease; it bypasses only the
  behavioral-verification publication gate for that ephemeral harness while
  still running structural, ownership, cleanup, and lease checks through the
  independent `ReplayExecutableMirVerifier::verifyReplayOnly` entry, which
  mints `ReplayOnly` only after those checks pass, cannot mint a `verified`
  status, and whose result is rejected by normal lowering and publication. It
  executes the target with the witness inputs and checks the exact hit
  condition for the obligation kind: a normal-return postcondition failure must
  evaluate the same obligation predicate to false on the same entry and exit
  state (observing a return value alone is not a reproduction); a residual
  exit must observe the expected residual error/role and evaluate the violated
  residual obligation; a panic exit reproduces only when the exact panic
  boundary/site is taken with matching inputs (a normal return is not a
  reproduction for a panic obligation); a static check/definedness failure
  must take the exact guarded runtime check/trap; and an
  `entry_guard_equivalence` refutation must hit the exact guard point in one
  of its two directions: either the guard passes (`guard_success` true) while
  the mathematical predicate `P_math` is false (an unsound guard admitting an
  invalid input), or `P_math` is true while the public entry guard rejects
  the valid input (an over-strict guard, for example `requires { x >= 0 }`
  with a guard `x > 0` rejecting `x == 0`). A static
  check/definedness witness is replayable only when that exact runtime
  check/guard exists in executable MIR; if lowering has no such check, the
  obligation uses a non-replayable logical countermodel instead. A
  `#[verify(repro)]` `reproduction_test` is a self-contained test invoking this
  same isolated replay harness, not a normal package build. A mismatch between
  the expected refutation and the observed outcome is a `Verification` incident
  (`ReplayMismatch`); replay never upgrades a verification verdict or
  publishes an artifact.
- Logical obligations (`proof_assert` under spec/ghost conditions, abstract or
  interface calls, `interface_liskov`, `contract_match`, `prophecy`, `purity`,
  `residual_frame`, spec-level machine obligations, and executable obligations
  without a runnable literal replay) use `evidence_kind:
  "logical_countermodel"` with logical variable names/terms in `values`,
  `replayable: false`, and no reproduction test. A verified complete logical
  countermodel is a genuine `refuted` verdict even when it is not replayable;
  it is never downgraded to `unknown`. The SMT model evaluator independently
  checks every model against the VC before it is reported; a model that fails
  the check is not a refutation and yields `unknown_incomplete` with
  `invalid_model` (the solver answer is re-evaluated or retried, never reported
  as `refuted`). The canonical term encoding can represent every well-typed
  logical value; a serialization failure is an internal incident, not a
  fabricated `unknown`.
- Level 1 oracle failures use `oracle_property`, `oracle_fuzz`, or
  `oracle_repro`, always have a complete `input_witness`, `replayable: true`,
  and a reproduction test; Level 1 never reports SMT `unknown_*` statuses. A
  passing property/fuzz oracle is sampling evidence: its obligation and symbol
  report carry `evidence_mode: "oracle_sampling"` and a `sampling` object with
  the seed, iteration count, and completion flag. Sampling evidence is never
  reported as `static_proof`, never satisfies a locked contract obligation,
  and never authorizes bounds-check elimination. A passing `#[verify(repro)]`
  test carries `evidence_mode: "runtime_replay"`.

Top-level status aggregation for `outcome: "completed"` is deterministic:
`refuted` if any obligation in any report is refuted; else
`unknown_incomplete` if any is incomplete; else `unknown_timeout` if any
exhausted its step budget; else `proved`. An `oracle_sampling` pass is
aggregated as `proved` only within its own evidence mode and remains
distinguishable by `evidence_mode`; it is not a universal static proof. JSON
object members are emitted in schema order; reports are sorted by symbol;
obligations are sorted by location, kind, and `obligation_id`; context arrays
and callee contracts are sorted canonically. `--rlimit=<steps>` is a
deterministic solver step budget (default `1000000`, minimum `1`); wall-clock
time is never a verdict input. If the selected solver backend cannot report
deterministic step counts, the result is `unknown_incomplete` with reason
`step_accounting_unavailable` and no solver hotspot, never `proved` or
`unknown_timeout`. A solver process failure, unavailable solver/Lean
toolchain, or I/O failure is an operational failure (outcome
`operational_failure`, exit 4), is not cached in the query database, and is
reported with the sanitized `operational` object and no `ZOMxxxx` code.

**Envelope outcomes and precedence.** The report schema uses a top-level
mutually exclusive `oneOf` keyed by the `outcome` constant; each outcome has
its own closed property set, so `usage` and `incident` can never appear
together and a branch cannot carry another branch's payload. The envelope's
`outcome` is one of:

- `completed`: verification ran to completion; `reports` has at least one
  entry; `status` is the aggregated verdict. `diagnostics` may contain
  warnings (including `ZOM5212`) or other non-blocking records. Exit is 0 when
  `status` is `proved` and no error diagnostic exists; 1 when `status` is
  `refuted` or any error diagnostic exists; 2 when no error diagnostic and no
  refuted obligation exists but at least one unknown obligation exists.
- `diagnostics`: a source, contract, lock, mode, or well-formedness error
  prevents publishing a verdict; `status` is `none`, `reports` is empty, and
  `diagnostics` contains at least one error diagnostic. Exit is 1.
- `incident`: an internal invariant failure (lease mismatch, VC codec
  mismatch, cache corruption, ghost residue, verifier disagreement,
  bounds-elimination mismatch, or a kernel rejection of a compiler-generated
  certificate); `status` is `none`, `reports` is empty, `incident` is the
  sanitized domain/phase/kind record, and exit is 1.
- `operational_failure`: solver/Lean unavailable, process failure, I/O, or
  allocation failure; `status` is `none`, `reports` is empty, `operational` is
  present, and exit is 4. Operational failure dominates any partial verdict:
  partial reports are discarded and never cached or published.
- `usage_error`: malformed CLI flags/values or request selection; `status` is
  `none`, `reports` and `diagnostics` are empty, `usage` is present, and exit
  is 3. Usage errors are detected before verification and never create a
  manifest entry or cache value. When configuration has not yet been parsed
  (for example an unknown flag or missing argument), `usage_error` may omit
  both `rlimit` and `settings`; if either is present it must validate against
  its schema.

Priority is deterministic: usage (3) before verification; operational failure
(4) over any partial verdict; incident (1) over partial reports; error
diagnostics and refuted obligations (1) over unknown (2); otherwise proved
(0). `ZOM5212 VerificationUnknown` is a warning diagnostic emitted for unknown
obligations; it is not an error diagnostic, so an unknown-only completed run
exits 2, while a run with an error diagnostic or refuted obligation exits 1
even if `ZOM5212` is also present. A contract or lock diagnostic error
(`ZOM5xxx`) is an error diagnostic and exits 1. `zomc contract-diff
<base>..<head>` exits 0 after producing its classification report, 3 for usage
errors, and 4 for operational failures.

**Solver trust and assumption qualification.** `proved` is the UNSAT of the
negated VC answered by the pinned solver; the solver identity digest is part of
the manifest, cache key, and Level 4 record. Source assumptions (`admit`,
`#[verify(assume)]`, `unsafe`, `extern`) and trusted-computing-base entries
(solver, compiler, backend, runtime, OS, hardware, Level 4 kernel) are
separate arrays in the manifest and never conflated. Unless a checked proof
certificate is present, the solver is a trusted backend and its UNSAT answer is
a TCB entry; `certificate_status` is `unchecked`. A checked certificate is
independently verified and recorded as `checked`. An unchecked solver UNSAT may
discharge contract obligations under the recorded solver TCB, but it never
authorizes bounds-check elimination; bounds elimination requires
`certificate_status: "checked"` and an empty source-assumption closure. `refuted`
is a SAT model that the model evaluator independently checks against the VC and
converts into the kind-appropriate evidence above; a verified non-replayable
model remains `refuted` with `logical_countermodel`; only a model that fails
the independent check yields `unknown_incomplete` (`invalid_model`), never a
fabricated refutation. An obligation with a non-empty `assumption_ids` array is
`proved` only conditionally under those recorded assumptions; it is not
eligible to authorize bounds-check elimination, and `--deny-admit` rejects
admissions. Level 4 Lean 4 or backend-equivalence checks cover only the
admitted fragment recorded in `level4.checked_vcs` and never upgrade an
unverified obligation outside that fragment.

**Exit priority, LSP settings, and rejection states.** `zomc verify` exit codes
are ordered: usage/configuration errors (3) are rejected before verification;
an operational failure (4) dominates any partial verdict; an internal incident
(1) dominates partial reports; otherwise any diagnostic error or refuted
obligation yields exit 1; if there is no diagnostic error and no refutation but
at least one `unknown` obligation, the command emits `ZOM5212
VerificationUnknown` (warning) and exits 2; otherwise it exits 0. `zomc lsp`
exposes `zom/verify` with the same JSON envelope and the RFC 0023
snapshot/version rules. Request parameters are `{ "uri": string, "version":
integer, "symbol"?: string, "rlimit"?: integer }`. The server binds the request
to the matching semantic snapshot/version and returns the effective settings in
the envelope's `settings` object (`snapshot_digest`, `target`, `rlimit`,
`deny_admit`, `level4_mode`, `solver`); the returned settings are authoritative
for that report, and a request never overrides snapshot configuration beyond
the documented optional `rlimit`. Verification diagnostics are published as
version-bound `textDocument/publishDiagnostics` only for the matching document
version. Complete rejection states are:

- `ServerNotInitialized` for a request before `initialize`;
- `MethodNotFound` when the server has not advertised `zom/verify` in its
  `initialize` capabilities;
- `InvalidParams` for malformed parameters, an unknown or ambiguous `symbol`,
  an out-of-range `rlimit`, or a missing/invalid URI;
- `ContentModified` when the requested version is stale or the snapshot
  content changed;
- `RequestCancelled` when the client cancels, publishing no report or
  diagnostic;
- `RequestFailed` for an operational failure (solver/toolchain unavailable,
  process failure, I/O);
- `InternalError` for an internal invariant/incident failure;
- a normal result envelope for `completed` (including refuted/unknown) or
  `diagnostics`, with version-bound diagnostics published only for the matching
  version.

The current `compiler/lsp/lifecycle.h` handler handles only `initialize`,
`initialized`, `shutdown`, and `exit` and rejects every other request with
`MethodNotFound`; Phase 1 amends RFC 0023 to add `zom/verify` to the supported
method set and advertise it in the LSP capabilities, and a server that has not
advertised the capability rejects the request with the existing RFC 0023
`MethodNotFound` error.

The obligation lifecycle is a closed state machine. Every retry (higher
`--rlimit`, a proof hint, a reveal, an implementation or contract repair, or a
solver change) first enters `Pending` and then obtains a new terminal verdict;
there is no direct terminal-to-terminal transition:

```mermaid
stateDiagram-v2
    [*] --> Pending
    Pending --> Proved: solver UNSAT or checked certificate
    Pending --> Refuted: complete evidence checked
    Pending --> UnknownTimeout: deterministic step budget exhausted
    Pending --> UnknownIncomplete: unsupported encoding or missing premise
    Proved --> Pending: input or budget changed
    Refuted --> Pending: implementation or contract repaired
    UnknownTimeout --> Pending: higher rlimit or proof hint
    UnknownIncomplete --> Pending: reveal or proof added
    Proved --> [*]
    Refuted --> [*]
    UnknownTimeout --> [*]
    UnknownIncomplete --> [*]
```

### Architecture Integration

```mermaid
flowchart TD
    Src["ZOM source and .proof.zom"] --> Lex["Lexer"]
    Lex --> Parse["Parser and AST"]
    Parse --> Bind["Binder"]
    Bind --> Check["Checker: contract and refinement facts"]
    Check --> HIR["HIR"]
    HIR --> MIR["Built MIR and BuiltMirVerifier"]
    MIR --> Own["Ownership: VerifiedOwnershipEventOverlay + VerifiedOwnershipInputs"]
    Own --> CM["CheckedMir"]
    CM --> Drop["DropElaborator: DropElaboratedMir"]
    Drop --> Coro["CoroutineElaborator: CoroutineElaboratedMir"]
    Coro --> CV["ContractVerifier + GhostEraser + VerificationCapabilityLease"]
    CV -->|verification requested| GEM["GhostErasedMir: erased CheckedMir + erased revision + coverage"]
    CV -->|Level 0 only| L0["Level0(CheckedMir) + unverified_level0 lease"]
    GEM --> EMV["ExecutableMirVerifier"]
    L0 --> EMV
    EMV --> VEME["VerifiedExecutableMir::Erased"]
    EMV --> VEML["VerifiedExecutableMir::Level0"]
    VEME --> Mono["Monomorphization on common post-verification view"]
    VEML --> Mono
    Mono --> LIR["LIR lowering and bounds elimination"]
    LIR --> TV["LIR structural verifier and translation validator"]
    TV --> LLVM["LLVM translation and object emission"]
    QD["QueryDatabase red-green SHA-256 cache"] -. VC, verdict, projection reuse .-> CV
    Lock["Zom.contracts.lock.json and trusted approval records"] -. fingerprint and approval check .-> CV
    CV -. staged transaction summaries .-> Staged["StagedVerificationSummaries"]
    CV -. assumption ledger and TCB .-> Manifest["verify-manifest.json"]
    CV -. findings .-> Diag["DiagnosticFact and Incident rails"]
    CLI["zomc verify, replay, and contract-diff"] --- CV
    LSP["zomc lsp zom/verify"] --- CLI
```

#### Query Database And SHA-256 Red-Green Cache

The verification layer registers four descriptors through the existing
`QueryDatabase::registerDescriptor()` inventory and follows RFC 0017/0018/0028
purity rules. They extend `compiler/query/query-descriptor-schema.def` with
three `QueryDescriptorKind::Semantic` rows and one
`QueryDescriptorKind::RevisionLocalCapability` row (ordinals 73-76);
`scripts/generate-query-descriptor-schema.py` regenerates
`compiler/query/query-descriptor-inventory.generated.h`, and the schema
validator/tests reject any missing or mismatched row:

```text
ZOM_SEMANTIC(73, zomlang::compiler::verification::ContractSurfaceQuery,
  "ContractSurfaceQuery", "zom.query.contract-surface", Semantic, Retained,
  "compiler/verification/query/contract-surface-query")
ZOM_SEMANTIC(74, zomlang::compiler::verification::VerificationConditionQuery,
  "VerificationConditionQuery", "zom.query.verification-condition", Semantic, Retained,
  "compiler/verification/query/verification-condition-query")
ZOM_SEMANTIC(75, zomlang::compiler::verification::VerificationResultQuery,
  "VerificationResultQuery", "zom.query.verification-result", Semantic, Retained,
  "compiler/verification/query/verification-result-query")
ZOM_CAPABILITY(76, zomlang::compiler::verification::VerificationProjectionQuery,
  "VerificationProjectionQuery", "zom.query.verification-projection", Retained,
  FinalSealedSnapshot, SourceOrKey,
  "compiler/verification/query/verification-projection-query")
```

Each semantic row has `QueryDescriptorRole::Ordinary`,
`ReuseClass::Semantic`, `RetentionClass::Retained`,
`QueryEqualityPolicy::CanonicalBytes`, `QueryCyclePolicy::Reject`,
`QueryCostClass::Linear`, `CapabilityAdmission::AnySnapshot`, and
`FinalFailureProjection::None`; the capability row uses
`QueryDescriptorKind::RevisionLocalCapability`, `ReuseClass::RevisionLocal`,
`RetentionClass::Retained`, `CapabilityAdmission::FinalSealedSnapshot`, and
`FinalFailureProjection::SourceOrKey`. No new `QueryDescriptorKind` is
introduced. The descriptors are:

- `ContractSurfaceQuery`: keyed by stable declaration identity (RFC 0018) and
  module interface revision; value is the canonical contract surface,
  `spec_fingerprint`, canonical `spec_record` (including complete signature,
  success/residual write-set commitments, and failure-atomicity relation),
  dependency closure, and assumption records. Its dynamic reads include the
  module interface, imported signatures, verified ownership write events,
  loans/regions/escape facts used to derive the write-set commitments,
  companion invariants attached to the declaration, and assumption records.
- `VerificationConditionQuery`: keyed by the function's stable `DefId`, a
  per-function `SemanticFunctionBodyDigest`, the ordered dependency digests,
  target profile digest, contract fingerprint, and VC encoding options.
  `SemanticFunctionBodyDigest` is the SHA-256 of a new semantic function
  encoding that includes function kind, result type, local kinds/types,
  blocks, statements, terminators, resolved callee identities, operand
  ordinals, and control flow, and excludes all source spans and source-site
  fields. It must not be computed from the existing
  `VerifiedBuiltMir::encodeFunctionRecord`: that codec encodes function,
  scope, local, and terminator source locations
  (`compiler/mir/built-mir.cc:1012`) and is retained only for lineage and
  codec validation. A separate `ObligationSiteKey` identifies each obligation
  by `(DefId, block ordinal, statement/terminator site ordinal, obligation
  kind, operand ordinals, canonical expression digest)` and never enters the
  semantic VC bytes. `MirRevisionId` is the module-level Built MIR revision
  and is used only to validate lineage, never as a function-level cache key.
  The dependency digests cover every dynamic read actually performed by the
  provider: callee contract fingerprints and summaries, ownership facts for the
  function (loans, regions, outlives, move paths, initialization, resources,
  escapes, captures), drop-discharge records affecting the function,
  `PatternRefinementFact` and (when present) `CheckedFlowRefinementFact` facts
  for the function, companion proof inventory and structured target/anchor
  bindings, the reveal
  set, and the bodies of revealed `spec fn` definitions. Its canonical value
  is the per-obligation VC bytes and SHA-256 digest; it contains no source
  spans or user-facing strings.
- `VerificationResultQuery`: keyed by the VC digest, `--rlimit`, solver
  backend identity digest, obligation kind/context, assumption closure, and
  certificate policy. Its canonical value is the semantic verdict only: status,
  evidence core/model, certificate status, solver step and per-theory hotspot
  counts, and assumption IDs. It contains no source locations, rendered names,
  minimal context strings, or repair suggestions. A solver operational failure
  is not a semantic value and is never cached; retrying after an operational
  failure re-enters `Pending`.
- `VerificationProjectionQuery`: a `RevisionLocal` capability keyed by the
  sealed source snapshot/provenance, the stable `ObligationSiteKey`, the VC
  digest, and the semantic verdict; it projects the semantic verdict into
  source locations, minimal context strings, ZOM literal rendering,
  reproduction tests, and repair suggestions. The stable obligation site is
  part of the projection key so two sites with the same snapshot and same
  logical VC never share a location or repair record. It is recomputed
  whenever source provenance changes even if the logical VC is identical, so
  source locations and repair records are never shared by logical VC alone.

Providers are pure and record all dynamic reads; every read that contributes
to the VC or verdict is bound to the key and tracked dependency set. Red-green
validation reuses a cached result only when every tracked input (semantic
function body digest, obligation site key where applicable, dependency
contract/fact digests, ownership/borrow/cleanup digests, companion proof
inventory, reveal set, contract fingerprint, target profile, options, rlimit,
solver identity, and certificate policy) is unchanged; a changed input
recomputes the VC/result, and an equal recomputed semantic value backdates the
memo. From-scratch consistency is mandatory: a cached verdict must equal a
clean verification of the same explicit inputs. A corrupted or digest-mismatched
cache entry is an internal incident (`VerificationCacheCorrupted`), never a
silent reuse. Persistence is initially in-memory only, matching RFC 0017's
non-goals. The initial SMT backend for Phase 1 is a pinned Z3 build behind a
closed SMT-LIB2 adapter; its build identity digest participates in the query
keys, cache validity, and manifest record. Adding or changing a solver backend
is a separately reviewed adapter change, not an ambient environment choice.
Monomorphization creates instance functions from erased templates; the
instance builder carries the template `ObligationSiteKey` plus substitution
digest to each instance site/operand, and bounds-elimination facts are keyed
by the instance site after the instance mapping is verified, never by the
template site alone.

#### Staged Verifier, Capability Lease, And Ghost Erasure

The verification stage is a new committed successor of
`CoroutineElaboratedMir` and the sole predecessor of `VerifiedExecutableMir`.
It runs for **every** module, including Level 0-only modules, so structural,
ownership, drop, coroutine, cleanup, and monomorphization verification are
never bypassed for ordinary code. `ContractVerifier` consumes
`CoroutineElaboratedMir` (which transitively owns `DropElaboratedMir`,
`CheckedMir`, the verified ownership event overlay,
`facts::VerifiedOwnershipInputs`, and `VerifiedBuiltMir`), the module's
verified contract/refinement facts, and the QueryDB results. The actual
lineage is preserved: `CheckedMir` exposes `builtMir()`, `eventOverlay()`,
`facts()`, `builtRevision()`, and `borrowEvidenceRevision()`;
`eventOverlay()` supplies `revision()` and `checkedFactsRevision()`, `facts()`
supplies `overlayRevision()` and `borrowEvidenceRevision()`, and
`CoroutineElaboratedMir` exposes `discharges()`, `takeDropElaboratedMir()`, and
`takeCheckedMir()`. Contract, refinement, loop, entry, proof, ghost, and spec
constructs live in a non-executable `VerificationSurface` side table attached
to the HIR/MIR lineage, not in executable MIR instructions; in Phase 1 this
surface contains contract/refinement/loop/entry metadata even though proof and
ghost semantic checking is deferred to Phase 2 (syntax is parsed from Phase 0),
so it is not empty. Before erasure, the
ownership and borrow verifiers validate every ghost access through
`GhostAccessFact` bound to the same verified loans, regions, move paths, and
places; a ghost read of a moved or unavailable exec place is rejected,
ghost-only storage has no runtime resources and produces no drop obligation,
and drop elaboration validates only executable cleanup. `ContractVerifier`
checks the VCs against the pre-erasure surface and rejects any proof node
whose dependencies are missing or stale.

The stage produces:

- `GhostErasedMir` for a **verification-requested** module, an immutable
  wrapper whose payload is a `CheckedMir` containing only executable
  operations, with all ghost/spec/proof nodes, proof blocks, `prove`
  statements (standalone and `prove ... by`), contract attachments, inline
  `#[trigger]` annotations, and verification surfaces removed. It retains the
  `CoroutineElaboratedMir` lineage, the `CheckedMir` payload, and the recorded
  drop-discharge inventory. Its exact payload also carries
  `ErasedSurfaceDigest`, the acyclic
  `ErasedMirRevisionId = SHA-256("zom.erased-mir-revision" ||
  canonicalErasedFunctions || originalMirRevisionId || erasedSurfaceDigest)`
  (no lease field enters this hash), and a sorted `VerificationCoverage`
  one-to-many map from each erased proof/ghost/contract/spec site to the
  sorted list of original `DefId`, HIR node id, MIR block/statement, source
  span, and obligation IDs it produced, plus the inverse map from each
  original site to its erased site(s). A single source site may expand to
  multiple MIR sites (for example a loop invariant at several header/backedge
  sites); every erased site must have at least one original site and every
  original site in coverage must be absent from the erased MIR. Coverage is
  compile-time metadata used for diagnostics and translation validation, not
  runtime storage; a missing/duplicate coverage entry or a surviving ghost
  node is fail-closed `GhostResidue`. `CoverageDigest` is the SHA-256 of the
  canonical coverage map and is computed before any lease exists.
- `VerifiedExecutableMir` for **every** module, with a closed payload variant
  and explicit lease status: `Erased(GhostErasedMir)` for a
  verification-requested module, or `Level0(CheckedMir)` for a Level 0-only
  module. A Level 0-only module has no ghost/spec/proof constructs and does
  **not** create or publish a `GhostErasedMir` wrapper; its structurally and
  cleanup-verified `CheckedMir` payload enters the same monomorphization and
  lowering pipeline directly. The lease records explicit status `verified`
  for the erased variant or `unverified_level0` for the Level 0 variant.
  `takeGhostErasedMir()` is available only on `Erased`; a narrowly named
  `takeLevel0CheckedMir()` is available only on `Level0`; the old
  `takeCheckedMir()` accessor that exposed pre-erasure `CheckedMir` for a
  verified module is removed. Consumers accept the common post-verification
  view, so both variants flow through the same backend pipeline, but an
  `unverified_level0` lease can never authorize a behavioral summary,
  prophecy, contract assumption, or bounds-check elimination.
- `VerificationCapabilityLease`, a move-only unforgeable capability bound to
  the exact `SemanticContextBrand`, `ContextFingerprint`, `ModuleId`, original
  `MirRevisionId`, optional `ErasedMirRevisionId` (present only for `Erased`),
  `EventOverlayRevision`, `CheckedFactsRevision`, `BorrowEvidenceRevision`,
  spec fingerprints, solver backend identity digest, `--rlimit`,
  `CoverageDigest` (present only for `Erased`), the explicit verification
  status (`verified` or `unverified_level0`), and the live
  `BorrowEvidenceRepositoryCapability`. The construction order is acyclic:
  erased payload and coverage are fixed first, then `ErasedMirRevisionId` and
  `CoverageDigest`, then the lease; no lease field feeds back into the erased
  revision or coverage. For `Level0`, no erased revision or coverage is
  fabricated; the lease binds the original `MirRevisionId` and the
  `unverified_level0` status.

**Pre-erasure and post-erasure verification.** For a verification-requested
module, `ContractVerifier` verifies the VCs against the pre-erasure
`VerificationSurface` and validates every obligation site and assumption
closure before erasure. `GhostEraser` then checks that the erased payload
contains no ghost/spec/proof/contract node, that coverage is complete in both
directions, and that `ErasedMirRevisionId`/`CoverageDigest` recompute exactly.
`ExecutableMirVerifier` independently verifies the erased `CheckedMir`
structure, cleanup, and ownership lineage without trusting `ContractVerifier`;
it also checks the coverage consistency and lease match. Any disagreement
between pre-erasure verification, erasure coverage, and post-erasure
independent verification is a `Verification` incident (`VerifierDisagreement`),
never a silent publication. For a Level 0-only module, `ContractVerifier`
performs no behavioral VC checking, no erasure/coverage is manufactured, and
`ExecutableMirVerifier` verifies the original `CheckedMir` structure, cleanup,
ownership lineage, and lease with explicit `unverified_level0` status before
publishing `VerifiedExecutableMir::Level0`.

`ExecutableMirVerifier` is extended to consume the matching lease (and, for
`Erased`, `GhostErasedMir` plus coverage) and the same live
`BorrowEvidenceRepositoryCapability` required by the existing
`verifyExecutableMir` entry point; it verifies cleanup on the payload and
publishes `VerifiedExecutableMir` only when the lease and independent
post-verification match. `VerifiedExecutableMir` cannot be constructed without
them. The current `VerifiedExecutableMir::takeCheckedMir()` API and the
session's `getOwnershipCheckedMirModules()` path feed monomorphization in
`CompilerSession::Impl::BackendPipeline::lower`
(`compiler/driver/session/backend-pipeline.cc:294`). This RFC replaces that
interface in the same change: `VerifiedExecutableMir` exposes the closed
`Erased`/`Level0` payload, `CompilerSession` exposes the post-verification
modules, and `MonoInstanceSetBuilder`/`MonoInstanceSetVerifier` accept the
common post-verification view (erased payload for `Erased`, checked payload
for `Level0`). No overload or accessor returns the pre-erasure `CheckedMir`
for a verified module; a consumer that still requests the old payload for a
verified module is a compile-time failure until updated. Monomorphization and
all downstream lowering read the erased payload and erased revision for
verified modules and the checked payload plus `unverified_level0` lease for
Level 0 modules, so both kinds traverse the same backend pipeline; coverage
remains bound to the original sites only for verified modules.

**Staged summaries within a session transaction.** A cross-module call in the
same session transaction may read a module summary only from the previous
committed snapshot or from `StagedVerificationSummaries` populated earlier in
that same transaction. A staged summary is immutable, keyed by module
identity, interface revision, spec fingerprint, and verification status, and
marked `staged`; it becomes readable only after the providing module's own
verification has succeeded in the transaction (or its whole cross-module SCC
has succeeded), and it is never visible outside the transaction or to QueryDB
cache entries until commit. Verification processes modules in deterministic
dependency order; a cross-module recursive SCC is verified as one group before
any member summary is exposed. A dependent may not read a failed, pending, or
raw-source candidate summary; if no committed or completed staged summary is
available, the call is unverified (`unknown_incomplete`/no behavioral
assumption). Commit order is atomic and includes late monomorphization:
structural, ownership, cleanup, verification, erasure/coverage, lock, lease,
monomorphization, and instance-mapping checks all run inside the transaction
before any external commit; only then are all staged summaries,
`GhostErasedMir`/`VerifiedExecutableMir` payloads, leases, and
`stagedBackend` products committed together in one atomic step. If any module
fails at any point, including a late monomorphization or instance-mapping
failure, every staged summary, wrapper, lease, and `stagedBackend` product in
the transaction is discarded, no summary or wrapper becomes visible, and the
session retains its previous committed state.

**Monomorphization correspondence.** Monomorphization runs inside the session
transaction after `ExecutableMirVerifier` has produced `VerifiedExecutableMir`
for every module, and consumes the common post-verification view of both
`Erased` and `Level0` variants (`GhostErasedMir` for erased modules and the
checked payload plus `unverified_level0` lease for Level 0 modules); it never
consumes the old `ownershipCheckedMirModules`/`takeCheckedMir()` shortcut.
`MonoInstanceSetBuilder` records for every instantiated function the template
`DefId`, template `ObligationSiteKey`, substitution digest, instance `DefId`,
instance site and operand ordinals, and the coverage links for each template
site. The instance verifier checks that every instantiated obligation has a
one-to-one (or documented one-to-many coverage) site/operand mapping, that no
ghost node reappears, and that the instance's erased revision matches the
template payload plus substitution. Bounds-elimination facts and obligation
IDs are re-keyed to the instance sites only after this mapping is verified; a
missing or ambiguous mapping keeps the runtime check and never reuses a
template fact. A failure in `MonoInstanceSetBuilder` or
`MonoInstanceSetVerifier` returns transaction failure before commit; it is
never downgraded to a partial product set.

**Atomic publication.** Publication is a session transaction. The current
`BackendPipeline::lower` fills a staged `Products` object and
`frontend-pipeline.cc:1470` commits `impl->backend.products = stagedBackend`
only after `lower` returns true; this RFC extends that same transaction so
monomorphization and instance-mapping verification for both
`VerifiedExecutableMir` variants run before that single commit. If any
verification-requested module in the transaction has a refuted or unknown
obligation, a contract/lock diagnostic error, an incident, an operational
failure, or a late monomorphization/instance-mapping failure, no module in that
transaction publishes a staged summary, `GhostErasedMir`, or
`VerifiedExecutableMir`, and `stagedBackend` is not committed; the session
retains its previous committed state. Level 0-only modules publish
`VerifiedExecutableMir::Level0` with the explicit `unverified_level0` lease
(never a `GhostErasedMir` wrapper and never a behavioral proof), while
verification-requested modules publish `GhostErasedMir` plus
`VerifiedExecutableMir::Erased`; both traverse the same monomorphization and
lowering pipeline inside the transaction and are committed together with
`stagedBackend` only after every check succeeds. Standalone `zomc verify`,
`--replay`, and `zomc contract-diff` never publish executable artifacts or
staged summaries.

Any missing, foreign, stale, swapped, or post-teardown lease or repository
capability selects the RFC 0010 failure algebra at the new phase
`ContractVerification` (tag `0x14`, next free after `ExecutablePublication`
`0x13`), with new closed failure kinds `InvalidContractProof` (`0x16`) and
`GhostResidue` (`0x17`) added to the RFC 0010/0048 closed algebra (the current
highest kind is `UnsupportedExpressionStatement` `0x15`). The RFC 0010 legality
matrix and its tests are extended for the new phase/kinds in the same change.
A verification-requested module with any refuted obligation, any `unknown`
obligation, or any unrecorded assumption publishes no `GhostErasedMir` and no
`VerifiedExecutableMir`; the failure is fail-closed. For a Level 0 module, the
lease records an explicit `unverified_level0` status so downstream stages never
mistake absence of obligations for a proof, and a mixed transaction containing
both Level 0 and verified modules still commits atomically or discards all
staged summaries and wrappers.

**Publication, selection, and failure matrix.** Normal compilation, standalone
verification, and RFC 0047 rails are separated as follows:

| Invocation or situation | Verification scope | Publication | Failure behavior |
|---|---|---|---|
| Normal `zomc compile`/`build` of a package | Every module with a contract, refinement, invariant, `spec`/`proof`/`ghost` construct, or `#[verify(...)]` declaration is verification-requested and all its obligations are checked; Level 0-only modules remain unverified Level 0 | Successful verification-requested modules publish `GhostErasedMir` and `VerifiedExecutableMir::Erased` atomically; Level 0-only modules publish `VerifiedExecutableMir::Level0` with the explicit `unverified_level0` lease (no `GhostErasedMir` wrapper); both enter the same monomorphization pipeline inside the transaction before the single `stagedBackend` commit; any transaction or late monomorphization failure publishes no summary, `GhostErasedMir`, or `VerifiedExecutableMir` | Refuted or contract/lock diagnostic -> `DiagnosticFact` `ZOM5xxx`, exit 1, no publication; only unknown -> `ZOM5212` warning, exit 2, no publication; verifier/lease/ghost residue -> `Verification` incident, exit 1, no publication; solver/toolchain operational failure -> exit 4, no publication |
| `zomc verify --only=<symbol>` | Selected symbol and its transitive proof/contract dependencies only; unselected functions are not verified | No executable publication; stdout report only | Missing/unverified dependency -> `unknown_incomplete`; exit 0/1/2/3/4 by priority |
| `zomc verify --format=json` without `--only` | Every selected contract-bearing/verification-requested symbol in the package | No executable publication; one report per symbol | Same priority; deterministic multi-symbol envelope |
| Unselected functions in a verification-requested package | Declarations with no contracts and no verification attributes are Level 0 unless reached by a contract-bearing caller; callers cannot assume their behavior | Their own code is not blocked by an unrelated module's verdict; a selected caller that needs their behavior gets `unknown_incomplete` | No silent summary; unverified calls do not authorize bounds elimination |
| `zomc verify --lock-contracts --lock-base=<ref> --approval-base=<ref>` | Lock validation against the trusted baseline lock and trusted approval records outside the candidate tree | No executable publication; lock diagnostics | Missing baseline/lock `ZOM5301`/`ZOM5312`, changed/weakened/tightened/assumption/symbol errors `ZOM5302`-`ZOM5315`, exit 1 |
| RFC 0047 rails | User-actionable source/lock/obligation failures use `DiagnosticFact`; verifier disagreement, lease mismatch, cache corruption, ghost residue, or bounds-fact mismatch use `CompilerIncidentDescriptor` in `Verification` domain `0x000c`; solver/Lean unavailable, process failure, I/O, allocation failure use typed Operational Failure | Diagnostic/incident never publishes `GhostErasedMir`/`VerifiedExecutableMir`; operational failure publishes nothing | Diagnostics exit 1 (or 2 for unknown-only completed verification); incidents exit 1 with sanitized output; operational failures exit 4 and are never cached; usage errors exit 3 |

#### Ownership Prophecy Encoding

For every admitted exclusive mutable borrow (`&mut T` parameter or mutating
`this` receiver) and mutable place observed by a contract, the VC encoder
introduces two logical variables tied to the verified RFC 0007 loan/place
facts: `current(place)` for the value at the current program point and
`final(place)` (the prophecy) for the value when that borrow/region ends.
The contract surface pairs `old(...)` and `final(...)` symmetrically:
`old(e)` denotes `e` at call entry, and `final(e)` denotes `e` at the end of
the observed borrow/region; both are valid only in `ensures` and
`ensures raises` clauses (`ZOM5006`/`ZOM5005`), and illegal nesting is
`ZOM5012`. Every write updates `current`; loan creation and region end
constrain `final` to equal the value stored when the region ends on that path.
Postconditions observe `old(place)` at entry and `final(place)` at borrow/
region end; a function that does not return a borrow has its `&mut T`
parameter region end at the callee's normal return, so `*x == final(*x)` holds
at normal return. This is the Creusot-style prophecy encoding: it relates the
initial and final values of an exclusive mutable borrow without manual
heap-frame labels, and it is validated against `facts::VerifiedOwnershipInputs`
(its `loans()`, `regions()`, and `outlives()` facts), the
`VerifiedOwnershipEventOverlay`, and the `CheckedMir` revision triple rather
than re-deriving loans. Prophecy variables exist only in the VC and are erased
with the proof context.

The admitted shapes and limits are explicit:

- **Admitted shape and returned-borrow staging.** Phase 2 admits functions
  and methods that take `&mut T` parameters or a mutating `this` receiver and
  return a non-borrow value (or a shared read-only borrow whose ownership facts
  are admitted). Returned mutable borrows (`-> &mut T`) are first-class in the
  grammar and reserved at the contract level: the canonical shape is
  `mutating fn get_mut(this, idx: i32) -> &mut T` with postcondition
  `*ret == old(this.view())[idx]` and `final(this.view()) ==
  old(this.view()).update(idx, final(*ret))`. Phase 2 keeps returned mutable
  borrows excluded from prophecy reasoning and rejects them with `ZOM5706
  ProphecyShapeUnsupported` fail-closed (or `unknown_incomplete` for a
  non-contract path); Phase 3 unlocks the returned-borrow encoding (see the
  implementation plan). A returned borrow of a function-local value remains
  RFC 0007 `ZOM4061`. This staging avoids conflating the callee return
  timepoint with the caller's future borrow-expiry timepoint. A shared `&T`
  borrow is read-only: it never receives a mutable prophecy and cannot be
  mutated by the callee.
- **Return timepoint versus future expiry.** A callee's postcondition is
  evaluated at the callee's return timepoint. For an admitted `&mut` parameter
  that is not returned, the borrow region ends at the callee's normal return,
  so `final(place)` is constrained to `current(place)` at that return point and
  the callee's `ensures` may state `*x == final(*x)`. The caller's own loan may
  continue after the call; its future expiry value is the caller's
  `final_caller(place)`, constrained at the caller's own region end, not at the
  callee return. The call summary maps the callee's return value of `place`
  into the caller's `current_caller(place)` as a state transition; the caller's
  prophecy is never equated with a callee-local variable. A callee cannot
  create a prophecy over an unrelated caller place, and a caller cannot observe
  a callee-local prophecy.
- **Root and reborrow.** A root exclusive loan gets `current(place)` and
  `final(place)`. A non-escaping reborrow gets `current_inner(place)` and
  `final_inner(place)`; writes through the inner loan update
  `current_inner(place)`, and at the inner region's end the state transition
  sets `current_outer(place) := final_inner(place)` with
  `final_inner(place)` equal to the last inner write; the outer loan's `final`
  is then constrained at the outer region end. A reborrow that escapes the
  outer region, is stored beyond the inner region, or aliases a conflicting
  mutable loan is rejected by the ownership facts, not encoded with an
  invented prophecy.
- **All exits.** At every normal return and at every region end, the active
  `final(place)` equals `current(place)` at the last program point before the
  region ends on that path. A `break`/`continue` inside a loop is a loop
  control-flow edge, not a function/region exit; loop invariants observe
  `current(place)` at the loop header and do not assume the final value before
  the region ends. A residual `raises` exit has its own
  `final_residual(place)` constrained by `ensures raises` and the default
  residual atomicity rule; the success and residual branches are separate
  transitions. A panic edge has no postcondition obligation, while cleanup
  still runs under RFC 0006/0007. On every path the caller observes the mapped
  post-call state only on the branch that returned.
- **Entry and exit reads.** `old(place)` is the entry value; `final(place)` is
  the value at the end of the observed borrow/region; reading `place` in a
  postcondition reads its return-time value for an admitted non-returned
  callee parameter; a place not written on a path satisfies `final(place) ==
  old(place)`. Read-only observations are limited to places the caller has
  permission to observe (owned places, `&T` shared borrows, `old` snapshots,
  and `view` abstract models); a contract never reads private state of another
  type except through `view`.
- **Frames, havoc, and dynamic dispatch.** The frame is derived from verified
  write events, loans, regions, and escape facts, not from a user annotation.
  A call summary exposes the callee's success and residual `may_write` frame;
  at the call the caller invalidates every caller-observable mutable place in
  that `may_write` frame with a fresh symbolic value, preserves places outside
  it only under the proved frame relation, and then assumes the branch
  postcondition and frame relation. An interface or `dyn` summary exposes its
  abstract frame; a call invalidates abstract places inside that frame and
  preserves abstract places outside it under the interface frame relation, and
  concrete implementations are admitted only after their mapped concrete write
  set is checked against the abstract frame and their implementation
  credential binds the executable body, erased revision/coverage, and
  verification result. Calls to unverified, `extern`, `unsafe`, or open-world
  dynamically dispatched code without a verified summary and matching
  credential invalidate all caller-observable mutable places and cannot be
  used to prove a prophecy, frame, or bounds-elimination fact.
- **Unsupported shapes.** Shared borrows with interior mutability, raw
  pointers, `unsafe` mutation, aliasing mutable borrows, closures capturing
  `&mut`, coroutine/task suspension, mutable globals, returned mutable
  borrows (until Phase 3), and unverified calls are not admitted to prophecy
  reasoning. A contract over such a shape emits `ZOM5706
  ProphecyShapeUnsupported` or reports `unknown_incomplete`; it is never
  silently proved. Phase 2 admits only the verified exclusive-borrow shape
  above; Phase 3 adds returned-borrow encoding for the reserved `-> &mut T`
  shape with the `get_mut`-style postconditions and the matching `final`
  relation.

#### Error Effects And Refinement Integration

The checker's verified `ErrorUnionShapeFact` (RFC 0005/0006) supplies the
success and residual roles for each raising call. The Contract layer maps the
success exit to `ensures (res)` and the residual exit to `ensures raises
(err)`; `?!` propagation checks the residual against the enclosing `raises`
effect, `!!` is a panic edge, and `as!` is a panic edge per RFC 0006. No
contract may infer roles from canonical union order. The two exits are
established and consumed independently: the success branch uses only `ensures
(res)` and the success frame; the residual branch uses only `ensures raises
(err)` and the residual frame/atomicity relation. A residual branch with no
`ensures raises` clause still carries the default strong atomicity obligation
for caller-observable places and type invariants. `old(...)` in both clauses is
evaluated in the same call-entry state, `final(...)` is evaluated at the
borrow/region end, and a residual mutation must be explicitly related to
`old(...)`/`final(...)`; the mere presence of a `raises` clause does not prove
state atomicity.

RFC 0022's planned `CheckedFlowRefinementFact` map will supply effective types
at each use once RFC 0022's implementation slice lands; the current checker
publishes only `PatternRefinementFact`, and this RFC does not claim the planned
fact exists today. Refinement types consume the RFC 0022 facts only after that
slice is implemented: a refinement coercion is proved using the effective type
and path condition, and a branch proven to satisfy a refinement predicate
publishes the refinement fact for later uses. The verifier does not re-run
RFC 0022 flow analysis; it consumes verified facts and rejects missing, stale,
or foreign facts. Until the RFC 0022 slice lands, refinement obligations use
the current checker facts and path conditions. Refinement trust-boundary rules
apply at unverified/extern/unsafe boundaries: the predicate is erased for
crossing values and returning across an unverified boundary requires a proof
or a recorded assumption that cannot authorize bounds elimination. Entry
guards, definedness obligations, and the vacuity premise rule apply to
refinement predicates and `raises` clauses exactly as to `requires` and
`ensures`: a residual `ensures raises` clause is checked only on the residual
branch, its definedness is a side obligation, and an undefined or unproved
premise cannot make either branch vacuously true.

#### Level 4 Proof-Core Export And Backend Equivalence

The initial Level 4 Lean 4 export fragment is closed and deterministic: it
covers the admitted sequential scalar, fixed-array, local, aggregate, branch,
and direct-call shapes whose Built MIR and canonical VCs already verify in
Phase 1/2, with `bigint` domains mapped to Lean `Int`, fixed-width integers
mapped through explicit `BitVec(w)` conversions, and a generated fixed support
library for the ZOM logic. Dynamic arrays, closures, generics/dyn, concurrency,
unsafe/FFI, floats, and any unverified call are outside the fragment and are
rejected or reported as `unknown_incomplete`/`ZOM5801 Lean4ExportUnsupported`,
never silently omitted.

**Certificate supply and fixed tool identity.** Each exported proof is produced
from the canonical VC and a supplied proof certificate, not from solver traces.
A certificate may come from the solver adapter when the backend emits a
checkable proof log (an Alethe proof log independently checked by a pinned
Carcara checker is a checkable certificate under the same digest, axiom,
import, and tool identity rules; RFC 0071 Layer 5 defines this shared
certificate path), from a user-authored proof hint/script in the admitted
fragment supplied through `--certificate=<path>`, or from a prior checked
certificate bound to the same VC digest and pinned tool identity. The
certificate record includes the original VC digest, the exported theorem name
and statement digest, the correspondence digest, the closed import list and
axiom list, and the tool identity; a certificate whose VC digest, theorem
statement, imports, axioms, or identity differ is rejected. When no certificate
is supplied for an obligation, `--kernel=lean4` reports `unknown_incomplete`
with reason `certificate_unavailable`, produces no artifact, records
`level4.mode: "lean4", level4.artifact_status: "not_produced",
level4.certificate_status: "unavailable", level4.checked_vcs: []`, and never
invents a proof. The Lean 4 toolchain is pinned to a fixed version and kernel
identity digest recorded in `level4.identity_digest` and
`trusted_computing_base`; a different toolchain identity is rejected with
`ZOM5804 ProofToolchainIdentityMismatch`, and a missing toolchain is an
operational failure. A user-authored proof rejected by the pinned kernel is
`ZOM5803 ProofKernelRejected`; a compiler-generated artifact rejected by the
kernel is a `Verification` incident (`ProofKernelRejected`), not a source
diagnostic.

**Trusted Lean axioms and import whitelist.** An exported Lean module may
import only a pinned minimal whitelist consisting of the admitted Lean core
`Init` modules required by the fixed support library and the generated support
library itself; arbitrary project imports, `Mathlib`, user modules, or
unlisted core modules are rejected. The generated support library is checked by
the pinned kernel and its digest is part of the artifact manifest. The only
permitted axioms are the standard kernel axioms declared by the pinned
toolchain identity (`propext`, `Quot.sound`, and `Classical.choice` when that
pinned kernel exposes it), and the artifact records the exact axiom list used;
any other `axiom`, `sorry`, `admit`, `unsafe`, `implemented_by`, or `extern`
in user or generated code is rejected (`ZOM5803` for user-authored proof code,
a `Verification` incident for compiler-generated code). A proof that depends on
an axiom outside this whitelist or on an unlisted import is never accepted as
checked and never upgrades an obligation.

**VC and erasure artifact association and theorem correspondence.** Contract,
refinement, loop, proof, and ghost constructs are erased before the erased MIR
exists, so the canonical VC cannot be reconstructed from erased MIR. The
causal association is therefore built in two immutable stages, matching the
erasure and monomorphization transaction order:

- **(a) Pre-erasure canonical input.** Before erasure, `ContractVerifier`
  freezes an immutable `CanonicalVerificationInput` containing only the
  canonical VC bytes and digest, obligation-site IDs and normalized formulas,
  the exact premise closure for each theorem (entry facts, callee summary
  certificates and assumption IDs, loop invariants and decreases,
  definedness/machine-safety premises, and spec fingerprints), target profile,
  original `MirRevisionId`, source/HIR digests, and site-to-source mapping.
  It never contains the erased revision, coverage digest, or monomorphization
  mapping, which do not exist yet; its digest is
  `pre_erasure_vc_input_digest`.
- **(b) Post-erasure/post-monomorphization binding.** After erasure and
  monomorphization instance verification complete inside the transaction and
  before commit, the pipeline emits an independent immutable
  `VerificationArtifactBinding` record binding `pre_erasure_vc_input_digest`
  to `ErasedMirRevisionId`, `CoverageDigest`, the verified monomorphization
  instance mapping (template/instance `DefId`s, substitution digests, and
  site/operand correspondence), and the site-to-erased-artifact mapping; its
  digest is `artifact_binding_digest`.

Every Level 4 artifact records the exact `ErasedMirRevisionId`,
`CoverageDigest`, original canonical VC digest, obligation-site IDs, spec
fingerprint, solver identity, pinned kernel identity, `pre_erasure_vc_input_digest`,
and `artifact_binding_digest` it checked, and the manifest `level4` object
records the requested mode, artifact status, certificate status, identity
digest, artifact manifest digest, `pre_erasure_vc_input_digest`,
`artifact_binding_digest`, and the sorted `checked_vcs` digests. The exporter
emits a Lean theorem whose statement is the translated canonical VC, not an
unrelated theorem; an independent `VcLeanCorrespondenceVerifier` consumes both
retained records (the pre-erasure `CanonicalVerificationInput` and the
post-erasure `VerificationArtifactBinding`, never reconstructing either from
erased MIR), verifies that the exported theorem statement is equivalent to the
exact canonical VC, verifies that its premise closure is exactly the retained
premise closure, and checks that the VC digest, obligation site, erased
revision, coverage digest, monomorphization mapping, pre-erasure input digest,
artifact binding digest, and theorem name all match across both records. Each
Lean theorem may rely only on the premises in its recorded closure; a missing
or extra premise, unlisted axiom, or unlisted import is rejected. The kernel
checks the proof of that theorem, while the independent correspondence
verifier checks the theorem-to-original-VC bridge; both must pass and their
digests are recorded. A digest, revision, coverage, site, monomorphization
mapping, binding, theorem-statement, premise-closure, or correspondence
mismatch is an incident (`Level4ArtifactMismatch` or `VcTheoremMismatch`) and
never upgrades an obligation. A Level 4 check never upgrades an obligation
outside the admitted fragment recorded in `level4.checked_vcs`.

**Request results.** `zomc verify --kernel=lean4` reports: unsupported shape ->
`ZOM5801` diagnostic (exit 1); missing certificate -> `unknown_incomplete`
(exit 2 unless another error/refutation dominates) with the manifest
`mode: "lean4", artifact_status: "not_produced", certificate_status:
"unavailable", checked_vcs: []`; user proof rejected or forbidden
axiom/import -> `ZOM5803` (exit 1); compiler-generated artifact rejected,
theorem/VC correspondence mismatch, or artifact mismatch -> incident (exit 1);
missing/mismatched toolchain -> operational failure (exit 4) or `ZOM5804`
(exit 1) respectively; deterministic step-budget exhaustion ->
`unknown_timeout` (exit 2); success -> `proved` with
`certificate_status: "checked"` and manifest records updated
(`artifact_status: "produced"` with identity/artifact digests,
`pre_erasure_vc_input_digest`, `artifact_binding_digest`, and non-empty
`checked_vcs`). Backend equivalence has the same result discipline plus
`ZOM5802 BackendEquivalenceUnsupported` for an unadmitted shape and a
`Verification` incident (`BackendEquivalenceMismatch`) for a failed
equivalence proof on a claimed slice.

**Backend-equivalence follow-up and stop-loss.** Backend equivalence requires a
separate follow-up RFC defining a fail-closed MIR-to-LIR/LLVM
translation-validation relation; RFC 0071 Layer 3 defines that follow-up
contract, while RFC 0053 provides structural verification only and explicitly
excludes translation equivalence proofs. That follow-up is
complete only when it (a) defines the admitted MIR-to-LIR/LLVM relation and
target profile for the x86-64/AArch64 object-emission slice, (b) provides an
independent checker with seeded mismatch rejection, (c) associates each
equivalence artifact with the exact VC/erasure revision and coverage, and
(d) records the result in the manifest with fixed tool identities. Phase 3
accepts `--backend-equivalence` evidence only after that RFC is accepted and
implemented; if the follow-up is not accepted or implemented, the mode stays
unavailable (`ZOM5802`/not implemented) and Phase 3 stops at Lean 4 kernel
export without claiming machine-code verification. Neither mode changes the
Level 0-3 verdicts; the machine-code TCB (LLVM, linker, runtime, OS, hardware)
remains explicit. If a solver returns a checked proof certificate, including an
Alethe proof log verified by a pinned Carcara checker, that certificate is
verified and recorded; without one, solver UNSAT is a recorded
trusted-backend TCB entry and never authorizes bounds elimination. The manifest
records the Level 4 mode, identity digest, artifact manifest digest, and
checked VC digests, and a Level 4 check never upgrades an obligation outside
its admitted fragment.

#### Diagnostics Partition And Failure Rails

This RFC allocates the previously unassigned `ZOM5000-ZOM5999` range in the
RFC 0047 public allocation. The partition is:

| Range | Purpose | Representative codes |
|---|---|---|
| `ZOM5000-ZOM5099` | Contract declaration, typing, and well-formedness | `ZOM5001 ContractExpressionInvalid`, `ZOM5002 ContractClauseInvalid`, `ZOM5003 ContractAnnotationTargetInvalid`, `ZOM5004 BodylessDeclarationRequiresAssumption`, `ZOM5005 FinalOutsidePostcondition`, `ZOM5006 OldOutsidePostcondition`, `ZOM5007 EntryPreconditionNotProved`, `ZOM5008 EntryPreconditionNotGuardable`, `ZOM5009 FunctionValuePreconditionUnsupported`, `ZOM5010 OracleEntryContractForbidden`, `ZOM5011 EntryGuardNotEquivalent`, `ZOM5012 FinalNestingInvalid`, `ZOM5013 RuntimeAssertInProofContext` |
| `ZOM5100-ZOM5199` | Contract soundness and anti-cheat | `ZOM5101 VacuousPrecondition`, `ZOM5102 ContractPatternShadowsConstant`, `ZOM5103 EmptyRefinementType`, `ZOM5104 QuantifierTriggerMissing`, `ZOM5105 QuantifierTriggerCycle`, `ZOM5106 QuantifierTriggerInvalid` |
| `ZOM5200-ZOM5299` | Refuted and unknown obligations | `ZOM5201 PostconditionRefuted`, `ZOM5202 PreconditionNotProved`, `ZOM5203 LoopInvariantNotPreserved`, `ZOM5204 LoopInvariantNotEstablished`, `ZOM5205 DecreasesNotWellFounded`, `ZOM5206 BoundsCheckNotProved`, `ZOM5207 RefinementProofObligationFailed`, `ZOM5208 RaisesPostconditionRefuted`, `ZOM5209 InterfaceContractViolation`, `ZOM5210 ProofAssertRefuted`, `ZOM5211 TerminationNotProved`, `ZOM5212 VerificationUnknown` (warning), `ZOM5213 IntegerOverflowNotProved`, `ZOM5214 DivisionByZeroNotProved`, `ZOM5215 ShiftCountNotProved`, `ZOM5216 CastCheckNotProved`, `ZOM5217 PanicReachabilityNotProved`, `ZOM5218 ResidualFrameNotProved`, `ZOM5219 DefinednessNotProved` |
| `ZOM5300-ZOM5399` | Contract lock, fingerprints, manifest, diff | `ZOM5301 ContractLockMissing`, `ZOM5302 ContractFingerprintMismatch`, `ZOM5303 LockedEnsuresWeakened`, `ZOM5304 LockedRequiresTightened`, `ZOM5305 LockedTotalRemoved`, `ZOM5306 LockedAssumptionAdded`, `ZOM5307 ContractDiffUnknown`, `ZOM5308 VerifyManifestInvalid`, `ZOM5309 VerificationAssumptionDenied`, `ZOM5310 LockedSymbolRemoved`, `ZOM5311 UnlistedAssumption`, `ZOM5312 LockBaselineInvalid`, `ZOM5313 LockMigrationUnapproved`, `ZOM5314 LockRecordIncomplete`, `ZOM5315 LockApprovalInvalid`, `ZOM5316 LockedWriteSetExpanded` |
| `ZOM5400-ZOM5499` | Modes, opacity, proof structure, companion files | `ZOM5401 ExecReadsGhost`, `ZOM5402 SpecCallsExecEffect`, `ZOM5403 ProofCallsExec`, `ZOM5404 RevealTargetNotOpaque`, `ZOM5405 VerifyOpaqueTargetInvalid`, `ZOM5406 ProofBlockOutsideProofContext`, `ZOM5407 GhostValueEscapesToExec`, `ZOM5408 CompanionProofBindingMissing`, `ZOM5409 CompanionProofDuplicate`, `ZOM5410 CompanionProofAnchorAmbiguous`, `ZOM5411 ExecCallsSpec`, `ZOM5412 ExecCallsProof`, `ZOM5413 SpecCallsProof`, `ZOM5414 RevealTargetInvalid`, `ZOM5415 CompanionExecutableItemForbidden`, `ZOM5416 CompanionSymbolAmbiguous`, `ZOM5417 CompanionWithoutMain`, `ZOM5418 CompanionOutsideModule`, `ZOM5419 CompanionTargetInvalid` |
| `ZOM5500-ZOM5599` | Refinement declaration and typing | `ZOM5501 RefinementPredicateNotPure`, `ZOM5502 RefinementAliasRecursive`, `ZOM5503 RefinementCarrierUnsupported`, `ZOM5504 RefinementBinderInvalid`, `ZOM5505 RefinementTrustBoundaryInvalid`, `ZOM5506 ConstGenericRefinementUnsupported`, `ZOM5507 ParameterRefinementBinderInvalid` |
| `ZOM5600-ZOM5699` | Loop and termination declaration rules | `ZOM5601 LoopContractOutsideLoop`, `ZOM5602 DecreasesMissingForTotal`, `ZOM5603 DecreasesExpressionNotIntegral`, `ZOM5604 InvariantTargetInvalid`, `ZOM5605 ForInDecreasesUnsupported`, `ZOM5606 PureCallNotTotal`, `ZOM5607 PureEffectViolation`, `ZOM5608 TotalCallsUnverified`, `ZOM5609 LoopClauseExpressionMustBePure` |
| `ZOM5700-ZOM5799` | Interface behavior contracts | `ZOM5701 InterfaceViewMissing`, `ZOM5702 ImplRequiresStrongerThanInterface`, `ZOM5703 ImplEnsuresWeakerThanInterface`, `ZOM5704 InterfaceRaisesIncompatible`, `ZOM5705 DynContractUnsupported`, `ZOM5706 ProphecyShapeUnsupported`, `ZOM5707 TotalDispatchCycleUnsupported` |
| `ZOM5800-ZOM5899` | Level 4 export and backend equivalence | `ZOM5801 Lean4ExportUnsupported`, `ZOM5802 BackendEquivalenceUnsupported`, `ZOM5803 ProofKernelRejected`, `ZOM5804 ProofToolchainIdentityMismatch` |
| `ZOM5900-ZOM5999` | Reserved for future verification diagnostics; no live entries in this RFC | none |

The new definitions live in `compiler/diagnostics/defs/diagnostics-verification.def`
(owned by `error-system`), with parser-shape failures for the new attribute
remaining in `diagnostics-parse.def` (`ZOM2114 InvalidVerifyAttribute`, a new
entry added by Phase 0; the current parse file already has `ZOM2113`,
`ZOM2115`, and `ZOM2116`, so `ZOM2114` fills the gap between `ZOM2113` and
`ZOM2115`). The
current diagnostic catalog is closed: `compiler/diagnostics/core/diagnostic-ids.h`
and `diagnostic-info.h` include only the six existing `.def` files, and
`isAllocatedCode` in `diagnostic-info.h` permits only `2000..4999` and
`6000..7999`. Phase 0 registers the partition: it adds
`diagnostics-verification.def` to both headers, adds `ZOM2114` to
`diagnostics-parse.def`, widens `isAllocatedCode` to include `5000..5999`,
updates the allocation table in `docs/design/diagnostics.md`, and updates the
diagnostic catalog/coverage tests (including the coverage script's discovery of
`defs/diagnostics-*.def`) while keeping the existing static assertions
passing. There is no separate diagnostic-reservation JSON file in the current
tree; `docs/design/diagnostics.md` is the allocation record and Phase 0
updates it rather than assuming an existing reservation table. Phase 0 can
then emit `ZOM5001`-`ZOM5006` (including `ZOM5006 OldOutsidePostcondition`),
`ZOM5012`, `ZOM5013`, `ZOM5301`-`ZOM5316`, `ZOM5405`, `ZOM5419`, `ZOM5506`,
`ZOM5507`, and `ZOM2114` without depending on a later phase; Phase 1 owns the entry-edge and SMT verifier diagnostics
`ZOM5007`-`ZOM5011`, `ZOM5101`-`ZOM5103`, and `ZOM5201`-`ZOM5219`; Phase 2 adds
the `ZOM5104`-`ZOM5106` trigger diagnostics when trigger inference lands.

All user-actionable failures are `DiagnosticFact` values projected by the
verification diagnostic projector and collected through the RFC 0047
collector/materializer; no verification provider writes to a consumer.
Verification invariants (lease mismatch, VC codec mismatch, cache corruption,
ghost residue, verifier/producer disagreement, bounds-elimination mismatch, or
a kernel rejection of a compiler-generated proof certificate) are
`CompilerIncidentDescriptor` values in a new registered
`CompilerIncidentDomain::Verification` (`0x000c`, next free after
`Diagnostics` `0x000b`), never `ZOMxxxx` diagnostics. The IR failure kind
`IrFailureKind::GhostResidue` (`0x17`) is the closed-algebra tag consumed by
that projector and maps to the `Verification` incident domain; it is not a
second user diagnostic rail. `ZOM5803 ProofKernelRejected` reports only a
user-authored proof hint or script rejected by an explicitly requested kernel
check; a generated artifact rejected by the kernel is an incident. Solver
process failure, unavailable solver/Lean toolchain, I/O failure, and
allocation failure are typed Operational Failure values without a `ZOMxxxx`
code. `ZOM5212 VerificationUnknown` is a warning diagnostic emitted for an
`unknown` obligation; exit code 2 is determined by the presence of unknown
obligations only when no error diagnostic or refuted obligation exists (see
the exit priority above), and a diagnostic error or refutation exits 1 even
when the warning is present. `ZOM9900-ZOM9999` remains unassigned.

### Command-Line And LSP Contracts

`zomc verify` accepts:

- `--only=<symbol>`: verify one canonical symbol (or unique suffix); optional
  for `--format=json`, where omitting it reports every selected symbol;
- `--format=json`: emit one deterministic JSON envelope on stdout; no human
  text or ANSI on stdout;
- `--rlimit=<steps>`: deterministic solver step budget per obligation (default
  `1000000`, minimum `1`);
- `--seed=<u64>`: deterministic Level 1 PRNG seed (default `0`), driver-wide;
- `--fuzz-iterations=<n>`: per-function Level 1 property/fuzz iteration budget
  (default `256`);
- `--lock-contracts`: validate candidate source against the trusted baseline
  `Zom.contracts.lock.json` and trusted `Zom.contracts.approvals.json`; a
  missing baseline lock without an initial-lock approval is `ZOM5301
  ContractLockMissing`, an unresolvable baseline is `ZOM5312
  LockBaselineInvalid`, an invalid approval source is `ZOM5315
  LockApprovalInvalid`, and the flag never creates or rewrites the lock;
- `--lock-base=<commit-or-ref>`: trusted baseline commit/ref used by
  `--lock-contracts` and `--update-contract-lock`; when omitted, the CLI uses
  the merge-base with the configured default branch and fails `ZOM5312` if
  none can be resolved;
- `--approval-base=<commit-or-ref>`: trusted commit/ref from which
  `Zom.contracts.approvals.json` is read by `--lock-contracts`; defaults to the
  configured default-branch ref, must be reachable from the trusted default
  branch, and never reads the candidate tree;
- `--update-contract-lock`: explicitly create or rewrite the lock from the
  trusted baseline and candidate source after the same checks; the only flag
  that writes the lock, never trusted as its own input, and never writes
  approval records;
- `--deny-admit`: reject `admit` and `#[verify(assume)]` with `ZOM5309`;
- `--kernel=lean4`: Level 4 Lean 4 export/check for the admitted fragment;
- `--backend-equivalence`: Level 4 backend-equivalence check for the admitted
  lowering slice;
- `--certificate=<path>`: supply a solver proof log, user-authored proof
  hint/script, or prior checked certificate for the Level 4 export; it must
  bind the original VC digest, theorem statement, correspondence digest,
  import/axiom whitelist, and pinned tool identity;
- `--replay=<report.json>` with `--obligation=<obligation_id>` (optional
  `--only=<symbol>`): run the isolated non-publishable replay harness for a
  report's executable witness after binding `snapshot_digest`, `target`,
  `body_digest`, and exact `checkpoint`; a stale or mismatched report is
  `usage_error`/`stale_report` (exit 3); normal compilation remains
  fail-closed;
- `--manifest=<path>`: override the `verify-manifest.json` path.

Exit codes for `zomc verify` are prioritized: `3` for usage/configuration
errors before verification; `4` for operational failures (solver/Lean
unavailable, process failure, I/O, allocation) even if some obligations
produced partial verdicts (partial reports are discarded); `1` for an internal
incident, a diagnostic error (including lock/mode diagnostics), or a refuted
obligation; `2` only when there is no incident, no diagnostic error, and no
refutation but at least one obligation is `unknown` (`ZOM5212
VerificationUnknown`, warning; fail-closed and blocking `GhostErasedMir`/
`VerifiedExecutableMir` publication); `0` when every selected obligation is
proved (or explicitly admitted and not denied) and the lock is satisfied.
Level 1 oracle failures (a failing property/fuzz input) exit `1` and report
the witness and reproduction test; a passing oracle is sampling evidence, not
a static proof. `zomc verify --replay` reports the observed return, residual,
or panic outcome and exits `0` only when replay reproduces the witness;
`usage_error` reports may omit `rlimit` and `settings` when configuration has
not yet been parsed. `zomc contract-diff <base>..<head>` exits `0` after producing
its classification report, `3` for usage errors, and `4` for operational
failures. `zomc lsp` exposes `zom/verify` with the same JSON envelope, bound
to the snapshot/document version and cancellation rules of RFC 0023; request
parameters are `uri`, `version`, optional `symbol`, and optional `rlimit`, and
the result's `settings` object is returned by the matching snapshot. Complete
rejection states and mappings are defined in the structured-result section:
`ServerNotInitialized`, `MethodNotFound`, `InvalidParams`, `ContentModified`,
`RequestCancelled`, `RequestFailed`, and `InternalError`. Stale or canceled
requests publish nothing. The current `compiler/lsp/lifecycle.h` handler
handles only `initialize`, `initialized`, `shutdown`, and `exit` and rejects
every other request with `MethodNotFound`; Phase 1 amends RFC 0023 to add
`zom/verify` to the supported method set and advertise it in the LSP
capabilities, and a server that has not advertised the capability rejects the
request with the existing RFC 0023 `MethodNotFound` error.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| Contract syntax and grammar | `compiler/syntax/**`, `compiler/lexer/**`, `compiler/parser/**`, `compiler/ast/**`, `compiler/cst/**`, `docs/spec/ZomLexer.g4`, `docs/spec/ZomParser.g4`, `docs/spec/chapters/02-lexical-structure.md`, `docs/spec/chapters/04-expressions.md`, `docs/spec/chapters/05-statements.md`, `docs/spec/chapters/17-grammar-reference.md` | `lexer-parser` |
| Contract checking, refinement, interfaces | `compiler/binder/**` (except `compiler/binder/module-*`), `compiler/checker/**`, `compiler/type/**`, `docs/spec/chapters/03-types.md`, `docs/spec/chapters/06-declarations.md`, `docs/spec/chapters/08-classes-and-structures.md`, `docs/spec/chapters/09-interfaces.md`, `docs/spec/chapters/12-generics.md` | `binder-checker` |
| Verification diagnostics | `compiler/diagnostics/**`, `docs/spec/chapters/11-error-handling.md` | `error-system` |
| Query cache, session, incidents, module binder | `compiler/identity/**`, `compiler/query/**`, `compiler/source/**`, `compiler/basic/incident/**`, `compiler/binder/module-*`, `compiler/driver/**`, `compiler/package/**`, `compiler/workspace/**`, `compiler/interface/**`, `core/Zom.toml` | `module-system` |
| HIR, MIR, LIR, backend, verification, CLI | `compiler/hir/**`, `compiler/ir/**`, `compiler/mir/**`, `compiler/verification/**`, `compiler/mono/**`, `compiler/lir/**`, `compiler/backend/**`, `compiler/target/**`, `compiler/artifact/**`, `tools/zomc/**`, `core/CMakeLists.txt`, `CMakeLists.txt`, `CMakePresets.json`, `compiler/CMakeLists.txt`, `compiler/basic/CMakeLists.txt` | `ir-backend` |
| Memory ownership, prophecy, and erasure | `compiler/ownership/**`, `libraries/zc/**`, `runtime/**` (excluding `runtime/**/task*`, `runtime/**/async*`, `runtime/**/actor*`, `runtime/**/channel*`, `runtime/**/scheduler*`), `core/src/**`, `core/README.md`, `docs/spec/chapters/14-memory-management.md` | `runtime-memory` |
| IDE and LSP facade | `compiler/ide/**`, `compiler/lsp/**`, `tools/ide/**`, `tools/lsp/**`, `editors/**`, `docs/design/tooling/**` | `tooling-lsp` |
| Specification and design docs | `docs/overview.md`, `docs/spec/**`, `docs/design/**`, `docs/plan/**`, `docs/reports/*spec-alignment*` | `spec-audit` |
| Tests, scripts, and CI | `tests/**`, `examples/**`, `.github/workflows/**`, `README.md`, `scripts/run-repo-lint.sh`, `scripts/check-*.py` | `verification` |
| Agent routing and manifest | `.codex/subagents/**`, `AGENTS.md` | `task-router` |
| RFC governance | `docs/rfc/**`, `.codex/skills/rfc/**` | `rfc` |

**Ownership and manifest changes required before implementation.** The
existing `.codex/subagents/manifest.yaml` does not yet assign
`compiler/verification/**` or `compiler/mono/**` to any owner; Phase 1 must add
both globs to `ir-backend.owns` (or register a dedicated verification
subagent). It also does not yet assign `docs/spec/chapters/05-statements.md`;
Phase 0 adds that path to `lexer-parser.owns` (it is the statement-syntax
chapter listed in this table). `.codex/subagents/**` and `AGENTS.md` are owned
by `task-router` and listed above, which is why `task-router` is in
`required-owners`. The corresponding `Repository Impact` owner set must remain
equal to `required-owners`. The cross-owner paths are split explicitly:
`compiler/binder/module-*` belongs to `module-system` while the remaining
`compiler/binder/**` belongs to `binder-checker`; `runtime/**/task*`,
`runtime/**/async*`, `runtime/**/actor*`, `runtime/**/channel*`, and
`runtime/**/scheduler*` belong to `concurrency` and are untouched by this RFC,
while the remaining `runtime/**` belongs to `runtime-memory`; `core/src/**` and
`core/README.md` belong to `runtime-memory`, `core/Zom.toml` belongs to
`module-system`, and `core/CMakeLists.txt` belongs to `ir-backend`; the CLI
path is `tools/zomc/**` (not `utils/zomc/**`). `compiler/driver/session/backend-pipeline.cc`
is owned by `module-system`; the monomorphization consumer changes in
`compiler/mono/**` are owned by `ir-backend`; the erased-MIR wrapper and
lease changes in `compiler/ownership/**` are owned by `runtime-memory`. The
`docs/spec/**` owner `spec-audit` coordinates with the chapter-specific owners
listed above; `scripts/check-*.py` and CI changes are owned by `verification`.
The protected CI configuration in `.github/workflows/**` (owned by
`verification` and protected by branch protection/owner review) pins the
trusted `--lock-base` and `--approval-base` references so a candidate cannot
weaken the baseline by editing its own workflow. The diagnostic allocation
table lives in `docs/design/diagnostics.md` (`spec-audit` owns
`docs/design/**`; `error-system` supplies the partition and coordinates the
update). No separate diagnostic-reservation file is assumed.

## Security And Safety Impact

Contracts and verification improve safety by making preconditions,
postconditions, invariants, termination, refinement, and interface behavior
machine-checkable, but they also introduce new trust surfaces that must be
bounded:

- **Soundness of verdicts.** Only `proved` may authorize omission of a runtime
  check or a contract assumption. `unknown` never authorizes a proof claim and
  is fail-closed: `ZOM5212` warning, exit code `2` only when no error
  diagnostic or refutation exists, and no `GhostErasedMir`/`VerifiedExecutableMir`
  for a verification-requested module. Refutations carry kind-appropriate
  complete evidence: executable input witnesses with ZOM literals and
  reproduction tests (empty input allowed for zero-argument callables), unsat
  cores for vacuity, or verified complete logical countermodels for
  non-replayable spec/abstract obligations; a verified non-replayable model
  stays `refuted`, and only a model that fails the independent check becomes
  `unknown_incomplete`. Every proof path also generates machine safety
  obligations (guarded division/remainder, shift, cast, bounds, definedness,
  panic, and no-overflow where exactness is claimed) that a postcondition
  proof cannot discharge; ordinary modular arithmetic is modeled unchanged.
- **Entry edges and guards.** Every call, function-value call, public/exported
  entry, cross-package entry, constructor, module initialization, and oracle
  entry with a precondition or refinement is proved, guarded at runtime, or
  rejected. Guard success must imply the canonical mathematical entry predicate
  (`ZOM5011`); modular machine arithmetic cannot establish a mathematical
  integer premise without an exact/no-overflow proof. A static-only refinement
  predicate is never guarded by an executable check and is admitted only by a
  static proof; an unproved or unguarded entry never becomes an implicit
  assumption and never authorizes bounds-check elimination.
- **Assumption ledger and eligibility.** Every `admit`, `#[verify(assume)]`,
  `unsafe`, and `extern` is listed in `verify-manifest.json` with kind, symbol,
  scope, location, fingerprint, stable `assumption_id`, canonical resolved
  proposition, proposition digest, and transitive dependency IDs; several
  distinct assumptions for one symbol are allowed. Solver, compiler, backend,
  runtime, OS, hardware, and Level 4 kernel trust are listed separately in
  `trusted_computing_base`. `--deny-admit` blocks proof-level escapes.
  `unsafe` and `extern` remain explicit TCB assumptions; they are never
  silently introduced by a lock update. An obligation proved under assumptions
  is qualified by its `assumption_ids` and cannot authorize bounds-check
  elimination; bounds elimination also requires a checked certificate, not an
  unchecked solver UNSAT.
- **Anti-vacuity, definedness, and anti-shadowing.** `ZOM5101` rejects
  unsatisfiable trusted entry facts while excluding conclusions, unproved
  constraints, own type invariants as conclusions, and loop induction
  hypotheses; `ZOM5102` rejects constant-shadowing identifier patterns in
  contract matches; `ZOM5103` rejects empty refinement domains. Every partial
  subexpression carries a definedness obligation, so an undefined term cannot
  make an implication vacuously true. An unproved premise cannot authorize
  `proved`, and proof-block local state or admitted facts cannot leak into a
  later VC.
- **Mode non-interference and erasure.** `exec` code cannot read ghost, spec,
  or proof values; ghost/spec/proof code cannot mutate exec state; ghost
  values cannot escape to exec; all proof-only constructs are erased before
  `VerifiedExecutableMir` for verified modules with an acyclic erased revision,
  one-to-many coverage binding, capability lease, independent post-erasure
  verification, and fail-closed residue detection. Level 0 modules publish
  `VerifiedExecutableMir::Level0` with an `unverified_level0` lease (no
  `GhostErasedMir` wrapper) and pass through the same structural/cleanup and
  monomorphization pipeline; the lease status prevents unverified code from
  authorizing behavioral summaries or check elimination. This prevents
  compile-time-only state from influencing runtime behavior or leaking into
  object code.
- **Contract lock integrity.** `spec_fingerprint`, canonical `spec_record`,
  and `--lock-contracts` validate the candidate against a trusted baseline lock
  from `--lock-base` and trusted approval records from `--approval-base`
  (references pinned by protected CI configuration), never against a
  candidate-rewritten lock or approval file; weakening a locked contract,
  removing `total`, adding `admit`/`unsafe`/`extern`, expanding the observable
  success/residual write set or weakening effective residual atomicity
  (`ZOM5316`), or removing/adding locked symbols without an exact
  old/new-digest approval and deterministic migration fails hard. The
  semantic diff compares postconditions in the correct direction, compares
  residual clauses on expanded effective relations, and keeps mixed/refuted/
  over-budget and one-directional unknown results distinct; approval never
  authorizes a `WEAKENED` or `UNKNOWN` result. Only explicit
  `--update-contract-lock` writes the lock, and it never writes approval
  records. The lock is unversioned canonical JSON with no hidden state.
- **Trust boundary honesty.** MIR verification is not machine-code
  verification. The SMT solver backend (unless a checked certificate is
  supplied), the compiler's own translation, the LLVM backend, the linker, the
  runtime, the operating system, and the hardware are TCB entries. Level 4
  Lean 4 checking or backend-equivalence checking reduces specific assumptions
  only for the admitted fragment explicitly run and recorded; their absence
  must not be presented as a full-stack proof. Prophecy and refinement reasoning
  is restricted to their admitted shapes and trust boundaries; returned
  mutable borrows, open-world unverified dispatch, and unsupported shapes
  report `unknown_incomplete` or a diagnostic rather than a proof.
- **External process safety.** Solver and Lean 4 adapters run as bounded
  external processes with deterministic step budgets; they do not execute user
  code from specifications, do not access the network, and do not receive
  source text beyond the canonical VC. Operational failures are sanitized and
  carry no source text or host paths; they are never cached as verdicts.
- **Diagnostics and data exposure.** Verification diagnostics follow RFC 0047:
  canonical `DiagnosticFact` values own bounded arguments and provenance keys;
  incidents contain no source text, user identifiers, paths, or addresses;
  operational failures are separate. JSON reports are local tool output and
  contain only the selected symbol's context and literal counterexamples.
- **Cache integrity.** Red-green keys bind the semantic per-function body
  digest (source locations excluded), the stable obligation site for projection,
  and every dynamically read contract/ownership/borrow/cleanup/companion/reveal
  dependency; source projection is separated from semantic verdict caching; a
  corrupted or mismatched cache entry is an incident, never silent reuse.
- **Concurrency.** This RFC adds no concurrency guarantees and does not weaken
  RFC 0061/0062 safety markers. Contracts on concurrent code compose only after
  the concurrency fact families exist; no contract may assume a memory model
  not yet verified.

## Drawbacks And Risks

- **Annotation and proof burden.** Contracts, invariants, and measures add
  source volume and require users to think about specification. Mitigation:
  Level 0 remains annotation-free; Level 2 needs no handwritten proof scripts
  for routine arithmetic/array properties; Level 3 is opt-in for hard cases;
  `--rlimit` and repair suggestions bound the effort.
- **Solver incompleteness and instability.** SMT solvers return `unknown` on
  quantifiers, nonlinear arithmetic, arrays, or large VCs, and solver upgrades
  can change results. Mitigation: deterministic `--rlimit`, pinned solver
  identity in the cache key and manifest, strict tri-state verdicts, structured
  `unknown_timeout`/`unknown_incomplete` reasons, and optional Lean 4/backend
  equivalence at Level 4.
- **Trust-boundary overconfidence.** Users may mistake a `proved` MIR result
  for machine-code correctness. Mitigation: explicit manifest assumptions,
  documentation and diagnostics that name the TCB boundary, and Level 4
  checks that are clearly marked as additional evidence.
- **AI contract gaming.** An agent could add `admit`, weaken `ensures`,
  strengthen `requires`, remove `total`, or introduce `unsafe`/`extern`.
  Mitigation: contract lock, `contract-diff`, `--deny-admit`, assumption
  ledger, vacuity/shadowing checks, and hard errors for prohibited changes.
- **Erasure and lowering bugs.** Ghost/spec/proof constructs could leak into
  executable MIR, or a bounds check could be removed without a valid fact.
  Mitigation: fail-closed `GhostErasedMir` wrapper with capability lease,
  independent verifiers, structural verification, and residue incidents.
- **Pipeline dependency risk.** The verification stage depends on RFC 0007/
  0010/0013/0048/0053 slices that are still incomplete. Mitigation: the phased
  rollout gates each phase on existing verified facts; no phase may widen a
  shape without its consumer or bypass fail-closed verifiers.
- **Maintenance cost of companion files and locks.** `.proof.zom` files and
  lock updates can drift or become stale. Mitigation: fingerprint excludes
  proofs and implementation bodies; companion binding errors are explicit;
  lock updates require explicit `--update-contract-lock`; CI gates enforce
  consistency.

## Alternatives Considered

- **External specification language or Why3/Lean-first frontend.** A separate
  DSL avoids changing ZOM syntax but creates a bilingual split, duplicates
  types/names/ownership, and drifts from executable semantics. Rejected by the
  single-language ergonomics principle; Level 4 export remains optional.
- **Attribute-only contracts (Flux-style).** Attributes are compact but hide
  contracts from the expression grammar, make cross-function/interface
  contracts and mode separation awkward, and complicate error recovery.
  Rejected in favor of native syntax with soft keywords and one parser.
- **Runtime-only assertions and fuzzing.** Runtime checks catch some bugs but
  provide no static guarantee, add overhead, and cannot justify bounds-check
  elimination. Rejected as the sole mechanism; retained as Level 1.
- **Full dependent types or an in-language proof kernel.** Maximum
  expressiveness but far beyond ZOM's ergonomics and compiler complexity budget.
  Rejected; refinement types plus SMT cover common cases, with Lean 4 export
  for hard proofs.
- **Wall-clock timeouts for solver budgets.** Non-deterministic across machines
  and agent runs, making verdicts and repair loops unstable. Rejected in favor
  of deterministic `--rlimit` solver steps; wall-clock is only an operational
  watchdog.
- **Trusting the LLVM backend and runtime without a boundary.** Simpler, but
  would misrepresent the guarantee. Rejected; the TCB is explicit and Level 4
  backend equivalence is opt-in.
- **Versioned lock/manifest/JSON schemas and compatibility shims.** Internal
  contracts are unversioned under repository policy; version fields invite
  drift. Rejected; canonical JSON with no `version`/`schema_version` fields.
- **Storing proofs in comments or doc comments.** Not machine-checked, drifts
  silently, and cannot be bound to symbols. Rejected; `.proof.zom` uses the
  same parser and explicit symbol/anchor binding.

## Compatibility And Rollout

ZOM is pre-1.0 and this RFC introduces no compatibility layer. Soft keywords
keep existing identifiers usable: `requires`, `ensures`, `invariant`,
`decreases`, `spec`, `proof`, `ghost`, `pure`, `total`, `admit`, `reveal`,
`old`, `final`, `forall`, `exists`, and `prove` remain `IDENTIFIER` tokens and
are recognized only in their new positions; `trigger` is not a keyword but a
reserved inline attribute name admitted only inside quantifier bodies. The
context-only connector `by` is never reserved and is recognized only between
`prove(...)` and its proof block. `assert` was already the hard keyword
`ASSERT`; its grammar is runtime-only (`assert(cond);` and
`assert(cond, "msg");`) and never static, while `prove` carries the static
proof assertion. `require` remains the reserved lexical keyword `REQUIRE` (a
`pathSegment` at `ZomParser.g4:1298`, not a module-declaration keyword) and is
never a soft keyword; `requires` is a distinct identifier. `final` is a soft
keyword and never collides with the hard bitwise XOR token `^`. Every contract
clause, invariant, loop clause, and refinement clause uses a braced
`ContractBlock` with comma conjunction; the LL(2) clause predicates replace any
balanced-brace lookahead. `mut` remains the declaration keyword (no compound
`let`-plus-`mut` binding form), `this` is only a receiver parameter in
member signatures/constructors/accessors, and `mutating` remains a hard
modifier required for methods that write through `this`. Existing expression
precedence, ternary branch grammar (`Expression` in the true branch and
`ConditionalExpression` in the false branch), and `where` trailing commas are
preserved. `==>` and `<==>` are new operator tokens; previously `==` followed
by `>` or `<=` followed by `>` was a syntax error in the new forms, so no
valid existing expression changes meaning. `verify` becomes a builtin
single-segment attribute with a closed argument set (`assume`, `property`,
`fuzz`, `repro`, `opaque`); previously `#[verify(...)]` was rejected by the
attribute-path policy, so no valid program changes meaning.
`#[proof::anchor(Identifier)]` requires an unquoted identifier, and the
structured `CompanionTarget` grammar carries companion targets. Executable
integer arithmetic is unchanged: ordinary `+`, `-`, and `*` remain modular per
RFC 0021 and the existing explicit division/shift/cast guards remain;
verification adds mathematical `Int`/`BitVec` models and no-overflow proof
obligations only where exactness is claimed. A spec-promotable `pure total fn`
becomes callable from contract/spec/proof contexts without changing its
executable semantics; the promotion is a verification-layer interpretation with
explicit `to_int`/`of_int` boundaries. The
lock/manifest/JSON contracts are unversioned; `--lock-contracts` uses the
trusted baseline selected by `--lock-base` and the trusted approval source
selected by `--approval-base` (defaulting to the configured default branch) and
never trusts a candidate lock or approval rewrite.

Rollout proceeds in four phases (Phase 0 through Phase 3). Each phase updates
its spec chapters, grammar oracle, AST schema, diagnostics, tests, and
generated files in one change; no phase leaves a dual code path. If a phase's
ROI stop-loss gate fails, the phase is stopped and its change is reverted or
redesigned before the next phase begins. Existing conformance snapshots are
regenerated only for intentional grammar/AST changes, and Level 0 programs must
keep their existing diagnostics and behavior.

## Documentation And Teaching Plan

- Add a normative contracts and verification chapter (`docs/spec/chapters/24-contracts-and-verification.md`)
  and update `docs/spec/chapters/order.txt`; update Chapters 02 (soft keywords
  `prove`/`final`, reserved `#[trigger]` attributes, and operators), 03
  (refinement types with alias `it` and parameter-name binding, reserved
  const-generic range alias, integer domain and spec promotion), 04
  (precedence, `ContractBlock` comma conjunction, inline triggers), 05
  (runtime `assert(cond, "msg")` versus static `prove(P)`, ghost/proof
  statements), 06 (functions, aliases, braced contracts, `pure total fn` spec
  promotion, ghost), 08 (class/struct invariants without trailing semicolon),
  09 (interface contracts, `core::spec::{Seq, Set, Map}`, `IndexedList`,
  `BoundedStack`), 11 (`ensures raises`), 12 (generic/interface verification),
  14 (prophecy with `old`/`final` and returned-`&mut` staging), 16
  (`#[verify(...)]` including `opaque`, `#[proof::anchor(Identifier)]`,
  `#[trigger]`), and 17 (grammar reference). Document `core::spec` in the core
  library specification and Chapter 06.
- Update `docs/spec/ZomLexer.g4`, `docs/spec/ZomParser.g4`, and the grammar
  oracle tests so the five-way alignment check covers every new production and
  token.
- Add `docs/design/language/contracts-and-verification.md` and
  `docs/design/ir/verification-stage.md` following the language and IR design
  note conventions; update `docs/design/diagnostics.md` for the
  `ZOM5000-ZOM5999` partition and the `Verification` incident domain.
- Update RFC 0006, 0007, 0010, 0013, 0022, 0023, 0047, 0048, and 0053
  references and trackers where this RFC extends their contracts (error roles,
  ownership prophecy, verification phase/lease, refinement facts, LSP
  `zom/verify`, diagnostic partition, IR failure algebra, bounds elimination).
- Add teaching examples under `examples/` for Level 0-4, refinement, loops,
  interfaces, ghost/proof, `.proof.zom`, lock/diff, and JSON repair. Update
  `README.md` and developer docs for `zomc verify` and `zomc contract-diff`.
- Add conformance and lit expectations for accepted/rejected grammar,
  diagnostics, AST dumps, and negative cases; update the diagnostic allocation
  in `docs/design/diagnostics.md` and coverage documentation (there is no
  separate diagnostic-reservation file in the current tree).

## Operational Readiness

- **CLI and LSP.** `zomc verify`, `zomc contract-diff`, and the `zom/verify`
  LSP request have documented flags, exit codes, stdout/stderr discipline, and
  deterministic JSON output. Human output remains on stderr when JSON is
  selected. LSP results are snapshot-bound and stale-safe.
- **Solver and kernel provisioning.** The initial SMT backend is a pinned Z3
  build and the optional Lean 4 toolchain is a pinned kernel invocation with a
  fixed identity digest, both behind closed adapters with identity digests
  recorded in cache keys, manifests, and `trusted_computing_base`. Missing
  toolchains are operational failures with actionable messages, not compiler
  crashes or `unknown_timeout`; a mismatched kernel identity is
  `ZOM5804`; a missing proof certificate is `unknown_incomplete`.
- **Determinism and performance.** Solver budgets are deterministic step
  counts; results and diagnostics are canonically ordered; query caching reuses
  unchanged VCs and results; verification is parallelizable only through
  deterministic query scheduling and never depends on worker completion order.
  Large VCs obey explicit rlimit and resource budgets.
- **Files and locks.** `Zom.contracts.lock.json`, `Zom.contracts.approvals.json`
  (trusted default-branch record), and `verify-manifest.json` are canonical,
  deterministic, unversioned JSON; writes are atomic; lock
  initialization/updates require explicit `--update-contract-lock` and still
  fail on weakened, tightened, total-removed, symbol-removed, or
  assumption-added changes; approval records are read only from the trusted
  approval ref and bind old/new fingerprints; the manifest separates source
  assumptions from TCB entries and is produced per verification request and
  compared across runs.
- **Observability.** Metrics count proved/refuted/unknown obligations, solver
  steps by theory, cache hits/misses, and unknown reasons without recording
  source text or user identifiers. Verification incidents are aggregated in
  `BoundedIncidentSet` like other compiler incidents.
- **Ownership and maintenance.** The verification subsystem has explicit
  owners in the Repository Impact table; solver adapter updates, Lean 4 export
  changes, and diagnostic allocations follow the RFC 0047 and RFC 0052 review
  thresholds.

## Acceptance Criteria

- Parser/lexer/spec alignment: all new soft keywords (`prove`, `final`),
  `require` reserved lexical keyword handling (`pathSegment`, not
  `moduleDeclaration`), `==>`/`<==>`, unified braced
  `ContractBlock` clauses (`requires`, `ensures`, `ensures (res)`, `ensures
  raises (err)`, `invariant` without a trailing semicolon, `decreases`,
  `where`), loop clauses, refinement clauses, ghost/spec/proof forms,
  `#[verify(...)]` including `opaque`, `#[proof::anchor(Identifier)]`,
  `assert(cond[, "msg"])` runtime statements, `prove(P);` / `prove(P) by { ... }`
  static statements, inline `#[trigger]`/`#[trigger(e1, e2)]` annotations, and
  structured `CompanionTarget` `.proof.zom` productions match in
  `ZomLexer.g4`, `ZomParser.g4`, Chapter 17, and the hand-written
  lexer/parser/AST; `ClassElement` and `StructElement` admit
  `CallableQualifier*` on methods; `proof fn` bodies are `ProofBlock` and only
  `ProofStatement` derives `prove`/`admit`/`reveal`/ghost assignments, while
  `assert` is rejected in proof contexts (`ZOM5013`); loop clauses require a
  `BlockStatement` body and LL(2) `invariant {`/`decreases {` predicates; the
  clause loop is LL(2) (`requires {`, `ensures {`/`(`, `ensures raises (`,
  `decreases {`) with no balanced-brace lookahead predicate, so struct and
  object literals inside a
  `ContractBlock` (`P { x: 1 }.x == 1`, `{ x: 1 }.x == 1`) parse by the
  ordinary expression grammar; `GhostDeclaration`
  is a top-level `ModuleItem`/`ImplMember`/`ProofStatement`, not an ordinary
  `Declaration`, and proof-block assignments classified as
  `GhostAssignment`/`GhostFieldWrite` (semantic classification of
  `ExpressionStatement`) have closed lexical/mutability/receiver scope rules;
  `AliasDeclaration` and interface associated-type names use
  `MemberIdentifier`; alias refinement binds `it` and parameter refinement
  binds the parameter name (using `it` in a parameter refinement is
  `ZOM5507`); the reserved const-generic `Bounded<const LO: i32, const HI:
  i32>` alias is grammar-reserved and fails closed with `ZOM5506` until the
  const-generic slice lands; the `ProofCompanionItem` grammar does not
  duplicate `GhostDeclaration`; `mut` as the declaration keyword (no compound
  binding form), receiver-only `this`, `mutating` on receiver-writing methods,
  existing ternary branch grammar, and `where` trailing commas are preserved;
  the disambiguation cases for a loop body call to an identifier spelled
  `invariant` followed by `(` versus `invariant {`, `while (p) invariant
  { P } { ... }`, `requires { P { x: 1 }.x == 1 } { ... }`, `requires { P } {
  ... }`, qualifier chains, `prove`/`assert` statements, and
  `old`/`final`/`reveal`/`admit` calls have positive and negative tests;
  `check-spec-alignment.py` passes.
- Diagnostics: Phase 0 registers `ZOM5000-ZOM5999` in
  `diagnostics-verification.def`, adds `ZOM2114` to `diagnostics-parse.def`,
  updates the catalog headers, `isAllocatedCode`, and
  `docs/design/diagnostics.md`; `ZOM5101` vacuity, `ZOM5102` pattern
  shadowing, `ZOM5103` empty refinement, `ZOM5005` final outside
  postcondition, `ZOM5012` final nesting, `ZOM5013` runtime assert in proof
  context, `ZOM5104`-`ZOM5106` quantifier trigger diagnostics, `ZOM5405`
  verify opaque target, `ZOM5419` companion target syntax, `ZOM5506`
  const-generic refinement gate, `ZOM5507` parameter refinement binder,
  `ZOM5007`-`ZOM5011` entry-edge/guard codes, `ZOM5219` definedness, `ZOM5315`
  approval, `ZOM5316` write-set expansion, `ZOM5609` loop-clause purity,
  `ZOM5707` total-dispatch cycle rejection, `ZOM5804` toolchain identity, all
  other new lock/diff/manifest/mode/companion/refinement/termination/interface
  codes, and `ZOM5212` (warning) are emitted through `DiagnosticFact`
  projectors and asserted by tests; internal failures use the `Verification`
  incident domain `0x000c`; operational failures remain separate.
- Arithmetic and definedness: executable `+`/`-`/`*` keep RFC 0021 modular
  semantics; explicit checked operations and dominating division/remainder/
  shift/cast guards are verified; no-overflow proof obligations appear only
  where exactness is claimed or a checked operation exists; width/signedness
  come from checked semantic types and the target profile; mixed-width
  conversions are explicit; `of_int` has normal/empty/panic branches; entry
  guards prove equivalence to the canonical mathematical predicate and only
  exact or proved overflow-free machine evaluation is admitted (`ZOM5011`);
  logical operator and quantifier definedness rules and clause-order
  independence are enforced; RFC 0021's explicit CFG dominating guards are
  distinguished from the current production lowering, and `checked_div`
  supplies a verifiable control-flow path; every partial subexpression carries
  a definedness obligation and an undefined term cannot make an implication
  vacuously true; a `spec fn` contract or type invariant never serves as its
  own proof/vacuity premise; proof/ghost local state and assumptions cannot
  roll back or leak into later VCs.
- Entry edges and refinement: every call, function-value/closure call,
  public/exported entry, cross-package entry, constructor, module
  initialization, and oracle entry proves, runtime-guards, or rejects the
  callee's `requires`/parameter refinement; guarded edges satisfy entry guard
  equivalence; static-only refinement predicates admit only static proof
  construction and never get synthesized guards;
  `#[verify(property|fuzz|repro)]` entries carry no contracts; oracle
  functions test Level 0 implementations.
- Levels and soundness: Level 0 programs compile unchanged and still traverse
  structural/cleanup verification and the common monomorphization pipeline;
  Level 1 runtime assertions and property/fuzz/repro oracles run
  deterministically on the admitted carrier with `solver: null` and mark
  sampling evidence distinctly; Level 2 automatic SMT verifies contracts,
  `Int`/`BitVec` conversions, machine safety and definedness obligations,
  casts, loops (including `break` versus natural exit, writable-location
  header re-introduction, indirect/borrow/iterator writes, iterator
  exhaustion, and measure non-negativity induction), shared-relation recursion
  SCCs with frozen invocation-entry measures, panic reachability, and `raises`
  dual exits without handwritten proofs; spec-promotable `pure total fn`
  bodies are callable from contracts with exact `Int` lifting and explicit
  safety boundaries while ordinary `fn` and non-total `pure fn` stay rejected;
  `core::spec::{Seq, Set, Map}` ghost collections and inline `#[trigger]`
  annotations work in contracts, with fail-closed trigger diagnostics; Level 3
  structured proofs, ghost, explicit ghost assignments/field writes,
  opacity/reveal, `prove(P);` / `prove(P) by { ... }`, exact `admit`
  targets/transitivity, and mode isolation work and are erased, while runtime
  `assert(cond, "msg");` stays in the binary and is rejected in proof contexts;
  Level 4 Lean 4 export/check or backend equivalence produces recorded evidence
  only for the admitted fragment, with certificate supply, independent
  theorem-to-VC correspondence over the retained pre-erasure
  `CanonicalVerificationInput` (never reconstructed from erased MIR) and the
  independent post-erasure/post-monomorphization
  `VerificationArtifactBinding` (both digests checked), exact per-theorem
  premise closure, and trusted axiom/import whitelist.
- Modularity and state: call sites use only published/audited summaries or
  explicit assumptions, invalidate every caller-observable place in the
  summary `may_write` set and preserve places outside only under a proved
  frame relation, verify recursion SCCs and unverified declarations correctly,
  establish and consume success/residual summaries independently, enforce
  `old`-based residual atomicity and frames, define interface abstract frames
  and mapped concrete write sets separately, bind implementation credentials at
  vtable construction/link and admit `dyn`/cross-package dispatch only through
  verified summaries, credentials, and abstract frames (with open-world
  rules), enforce the complete class/struct/error invariant encapsulation law
  (public/protected/interface/dyn/accessor/private/init/deinit/escape/mutable-
  borrow) including establishment credentials and all-exit borrow restoration,
  define the interface abstract frame independently from the signature and
  lock its success/residual defaults with `spec_fingerprint`, detect and reject
  recursive SCCs in the complete direct-plus-dispatch call graph that contain a
  `total` call edge (`ZOM5707`) unless every edge is non-increasing and every
  basic cycle contains at least one strict-decrease edge, recheck merged call graphs on dynamic target
  load, enforce Liskov on common carrier domains with side-specific effective
  preconditions and abstract-model `view` binding, admit only the documented
  prophecy shapes with symmetric `old(...)`/`final(...)` (non-returning
  `&mut` parameters end at return with `*x == final(*x)`; returned mutable
  borrows remain `ZOM5706` fail-closed in Phase 2 and are unlocked with
  returned-borrow encoding in Phase 3; return timepoint separated from caller
  future expiry; reborrow/all-exit transitions and caller-place mapping),
  enforce read-only observation permissions, and enforce refinement
  proof-carrying construction, parameter-name binding, container refinements,
  and trust boundaries.
- AI-native controls: `spec_fingerprint` with canonical `spec_record`,
  complete signature, caller-observable success/residual write-set commitments,
  effective residual failure-atomicity relation, finite recursive
  normalization, and assumption identities with canonical resolved
  propositions/proposition digests; `zomc verify --lock-contracts` validates
  against the trusted baseline from `--lock-base` and trusted approvals from
  `--approval-base` (outside the candidate tree, pinned by protected CI
  configuration), rejecting missing baseline lock without `INITIAL_LOCK`
  approval, candidate lock/approval rewrites, weakened ensures, tightened
  requires, removed `total`/`pure`, added `admit`/`#[verify(assume)]`/`unsafe`/
  `extern`, same-clause write-set expansion (`ZOM5316`), and symbol
  additions/removals without exact old/new-digest approval and deterministic
  migration; only `--update-contract-lock` writes the lock and never approvals;
  Phase 0 first-lock and Phase 1 protected contract-migration ordering is
  explicit and tested, with the restricted Phase 1 comparator in Phase 1 and
  the full general `contract-diff` workflow in Phase 2;
  `zomc contract-diff <base>..<head>` returns `UNCHANGED`,
  `STRENGTHENED`, `WEAKENED`, or `UNKNOWN` over the common carrier domain with
  side-specific effective preconditions and caller-allowed success/residual
  domains with the documented direction table (new postcondition implying old
  is strengthening), equal/mixed/refuted/over-budget rows including
  `S=unknown, W=proved` as `UNKNOWN`, `carrier_mapping_unavailable` refusal,
  near-synonym equivalence, effective result/error refinement relations
  (`Q_eff`, `E_eff`) and residual-relation comparison after default atomicity
  expansion, and deterministic priority; `.proof.zom` uses
  the real package layout (`module collections;` in `src/collections.zom`,
  companion `src/collections.proof.zom`) and binds by structured
  `CompanionTarget` paths (`demo::collections::List<T>::push(this, T)`,
  `demo::collections::drain_count::#loop_1`) with unquoted
  `#[proof::anchor(loop_1)]`, target-kind rules, isolated companion scopes,
  duplicate/ambiguous/missing/malformed diagnostics (`ZOM5408`-`ZOM5410`,
  `ZOM5416`, `ZOM5419`), canonical target-path fingerprint/lock records, and
  Phase 0 scan/invalidation; `verify-manifest.json`
  validates multiple distinct assumptions per symbol, stable IDs, resolved
  propositions/digests, separate TCB entries including solver, verification
  closure, certificate status, premise-closure digest, Level 4 request mode
  versus artifact/certificate status including `pre_erasure_vc_input_digest`
  and `artifact_binding_digest`, bounds-elimination eligibility, and
  `--deny-admit`; `admit`-derived facts and unchecked solver UNSAT never
  authorize bounds elimination; any `unknown` is fail-closed (`ZOM5212`
  warning, exit 2 only when no error/refuted obligation exists, no
  `GhostErasedMir`/`VerifiedExecutableMir`); JSON schema has no
  `version`/`schema_version`, uses mutually exclusive outcome `oneOf` branches,
  a discriminated-union counterexample with zero-argument witnesses and
  verified non-replayable countermodels, rejects `replayable: true`
  witnesses on non-refuted obligations, an isolated replay entry for ordinary
  postcondition/static-check refutations with report binding
  (`snapshot_digest`/`target`/`body_digest`/`checkpoint`), `stale_report` and
  `ineligible_witness` input errors, bidirectional public-entry and exact
  kind-specific hit conditions, and the independent
  `ReplayExecutableMirVerifier::verifyReplayOnly` lease path, separates oracle
  sampling from static proof, allows `usage_error` without `rlimit`/`settings`,
  defines usage/incident/operational/diagnostics/completed envelopes and
  precedence, exposes snapshot settings and complete LSP rejection states,
  Pending-first retries, and deterministic `--rlimit`; solver step
  unavailability is `unknown_incomplete`, and operational failures are
  uncacheable.
- Architecture: four QueryDB descriptor rows are registered and regenerated;
  keys use a semantic per-function body digest that excludes source locations
  and a stable obligation-site key for projection; all tracked
  contract/ownership/borrow/cleanup/companion/reveal dependencies are bound;
  semantic verdicts are separated from `RevisionLocal` source projection;
  `GhostErasedMir` + `VerificationCapabilityLease` carry an acyclic erased
  revision, one-to-many coverage, lineage, drop discharges, and repository
  capability; Level 0 modules publish `VerifiedExecutableMir::Level0` with an
  `unverified_level0` lease (no `GhostErasedMir` wrapper) and traverse the same
  monomorphization pipeline; pre-erasure and post-erasure verification are
  independent; cross-module staged summaries are transaction-local and commit
  atomically; monomorphization and instance mapping consume both
  `VerifiedExecutableMir` variants inside the transaction before the single
  `stagedBackend` commit, and late monomorphization/instance-mapping failure
  rolls back every staged summary/wrapper/lease/product; monomorphization
  preserves site/operand correspondence;
  `takeGhostErasedMir()` replaces `takeCheckedMir()` for verified modules;
  publication is atomic; fail-closed failures use the extended RFC 0010/0048
  failure algebra; the publication/selection/failure matrix is tested;
  prophecy uses verified ownership/loan facts within admitted shapes; `raises`
  and current RFC 0022 facts integrate without re-derivation; LIR bounds
  elimination requires exact closed facts with a checked certificate covering
  the entire premise closure and instance mapping and passes structural
  verification; Level 4 records certificate supply, fixed tool identity,
  theorem/VC correspondence, axiom/import whitelist, VC/erasure artifact
  association, request failures, and the backend-equivalence follow-up
  stop-loss rule.
- Phase gates and ownership: Phase 0 owns diagnostics registration, syntax,
  Level 1 oracles, companion lock/assumption scanning, fully resolved first-lock
  records (rejecting un-lockable constructs with `ZOM5314`), and its admitted
  slice; Phase 1 owns the fail-closed lease/erasure prerequisites (with a
  non-empty contract `VerificationSurface` and the Level 0 payload path) and
  the frozen `core/src/core/math.zom` trial plus explicit real ZOM
  container/allocator samples and measurement criteria as a prerequisite for
  the Phase 1 ROI milestone (no publishable unknown tolerance), and the
  restricted semantic comparator for the protected Phase 1 migration path;
  Phase 2 owns proofs/interfaces/prophecy (including symmetric
  `old`/`final` and spec-promotable `pure total fn` transparency), structured
  companion binding, inline triggers, `core::spec` collections, and the full
  general `contract-diff` workflow plus its AI rewrite gate; Phase 3 owns
  returned-`&mut` prophecy encoding, certified bounds elimination, and the
  pinned Lean/backend-equivalence fragment; the Repository Impact table and required manifest ownership
  updates (`compiler/verification/**`, `compiler/mono/**`,
  `docs/spec/chapters/05-statements.md`, `.codex/subagents/**`,
  cross-owner splits) are satisfied.
- Tests and gates: native ztests, lit/FileCheck conformance, negative
  diagnostics, property/fuzz oracles, counterexample replay and zero-argument
  replay through the isolated replay entry, cache/red-green determinism tests,
  lock/baseline/approval tamper and reverse-implication/near-synonym/mixed/
  budget/one-directional-over-budget/same-clause-write-set-expansion-with-changed-fingerprint/
  residual-relation diff tests, recursive-reset/indirect-write/iterator-
  exhaustion regressions, mixed Level 0/verified package, cross-module failure
  rollback, unverified-premise and instance-substitution bounds tests,
  structured companion binding/target/sibling tests, unified contract-block
  and LL(2) disambiguation tests, `assert`/`prove` split tests, parameter
  refinement and reserved const-generic gate tests, trigger and
  `core::spec` collection tests, symmetric `final` prophecy and returned-`&mut`
  staging tests, LSP settings/snapshot tests, publication matrix tests, and
  sanitizer builds pass; format, RFC,
  English-only, internal-versioning, and repo-lint gates pass; no Python
  source-text pattern tests are used as verification evidence.

## Implementation Plan

1. **Phase 0 (syntax, diagnostics partition, Level 1 oracles, contract lock).**
   - Add lexer tokens `==>`/`<==>`, soft-keyword predicates (`prove` and
     `final` included), parser/AST productions, `#[verify(...)]` validator
     (including `opaque`), `#[proof::anchor(Identifier)]` consumer,
     `BIGINT`/`ISIZE`/`USIZE` predefined-type alignment, and grammar oracle/lit
     tests. Implement the unified braced `ContractBlock` grammar for
     `requires`, `ensures`, `ensures (res)`, `ensures raises (err)`,
     `invariant` (class/struct/error members and companions, no trailing
     semicolon), `decreases`, and `where`, with LL(2) clause predicates and no
     balanced-brace lookahead predicate; implement
     the corrected member grammar (`CallableQualifier*` on
     `ClassElement`/`StructElement` methods), `ProofBlock` for `proof fn`
     bodies, loop clause block-body matching with LL(2) `invariant {` /
     `decreases {`, the runtime `assert(cond[, "msg"]);` statement and the
     static `prove(P);` / `prove(P) by { ... }` statement (parser/AST and
     parser-level `ZOM5013` rejection of `assert` in proof contexts; full proof
     checking and erasure of `prove` obligations land in Phase 2), inline
     `#[trigger]` / `#[trigger(e1, e2)]`
     annotations, alias `it` versus parameter-name refinement binding with the
     reserved const-generic `Bounded<const LO, const HI>` syntax gated by
     `ZOM5506`, the structured `CompanionTarget` `proof for` grammar, the
     deduplicated `ProofCompanionItem`, `ModuleItem`-only `GhostDeclaration`
     (not an ordinary `Declaration`), and proof-block assignment/expression
     statements parsed as `ExpressionStatement` (the semantic
     `GhostAssignment`/`GhostFieldWrite` classification and scope rules land in
     Phase 2). Align
     `AliasDeclaration` and interface associated-type names with
     `MemberIdentifier`, matching `ZomParser.g4`'s `memberIdentifier`
     productions. Enforce `mut` as the declaration keyword (no compound binding
     form), the receiver restriction (`this` only in member
     signatures/constructors/accessors), `mutating` on receiver-writing
     methods, preserved ternary branches and `where` trailing commas, and the
     mutually exclusive disambiguation tests for a loop body call to an
     identifier spelled `invariant` followed by `(` versus `invariant {`,
     `while (p) invariant { P } { ... }`, struct/object literals inside a
     contract block, qualifier chains, `assert`/`prove` statements, and
     `old`/`final`/`reveal`/`admit` calls.
   - Register the `ZOM5000-ZOM5999` diagnostics partition first: add
     `diagnostics-verification.def` to `diagnostic-ids.h`/`diagnostic-info.h`,
     add `ZOM2114` to `diagnostics-parse.def`, widen `isAllocatedCode` to
     `5000..5999`, update the allocation table in
     `docs/design/diagnostics.md`, catalog/coverage tests, and coverage
     discovery. Then enforce `ZOM5001`-`ZOM5006` (including `ZOM5006
     OldOutsidePostcondition`), `ZOM5012`, `ZOM5013`, `ZOM5316`, `ZOM5405`,
     `ZOM5419`, `ZOM5506`, `ZOM5507`, and the new
     lock/approval/mode diagnostics; no later phase is required to make a
     Phase 0 code valid. Phase 1 owns the entry-edge/guard diagnostics
     `ZOM5007`-`ZOM5011` and the verifier diagnostics `ZOM5101`-`ZOM5103` and
     `ZOM5201`-`ZOM5219`; Phase 2 adds `ZOM5104`-`ZOM5106` with trigger
     inference.
   - Implement runtime `assert(cond);` and `assert(cond, "msg");` on the RFC
     0006 panic boundary (with `ZOM5013` rejection in proof contexts),
     `#[verify(property)]`, `#[verify(fuzz)]`, `#[verify(repro)]`, the
     deterministic oracle runner with `--seed`/`--fuzz-iterations`, and
     reproduction-test emission. Phase 0 oracle tests call Level 0
     implementations (no Level 2 `clamp` dependency) and use scalar
     `i32`/`bool` carriers; fixed-array runtime bounds-check lowering for the
     `checked_index` example is an explicit Phase 0 prerequisite that must
     land before that example is claimed executable, and dynamic arrays are
     excluded.
   - Implement `spec_fingerprint` with canonical `spec_record`, complete
     signature and success/residual write-set and failure-atomicity
     commitments, finite recursive dependency normalization, stable assumption
     IDs and canonical resolved propositions/proposition digests,
     `Zom.contracts.lock.json`, `Zom.contracts.approvals.json` (trusted
     default-branch record), `--lock-base`, `--approval-base`,
     `zomc verify --lock-contracts` (trusted baseline/approval enforcement,
     missing lock `ZOM5301` or `INITIAL_LOCK` approval, invalid baseline
     `ZOM5312`, invalid approval `ZOM5315`, record/migration/approval checks
     `ZOM5313`/`ZOM5314`, write-set expansion `ZOM5316`), and
     `--update-contract-lock` (deterministic from the baseline; Phase 0
     accepts only canonically exact-unchanged entries and new entries with
     `NEW_ENTRY` approval; any existing contract fingerprint change is rejected
     until the Phase 1 restricted migration comparator is available). Phase 0 delivers the parsing, binding, canonical
     normalization, and assumption collection required for its lockable surface
     (including companion scan); if a declaration or companion item contains a
     proof/ghost/spec construct whose lockable surface or observable write set
     is not yet resolvable in Phase 0, `--lock-contracts`/`--update-contract-lock`
     must reject it with `ZOM5314 LockRecordIncomplete` rather than emit a
     partial lock. First lock therefore covers only fully resolvable records,
     and protected CI configuration pins the trusted `--lock-base` merge-base
     and `--approval-base` default-branch ref outside candidate control. The
     first lock must either include the Phase 1 frozen-target contracts already
     or leave those entries to the protected Phase 1 migration path; it never
     freezes a target that Phase 1 must change without that path. Full
     companion proof checking remains Phase 2. No SMT yet.
   - Update `.codex/subagents/manifest.yaml`: add
     `docs/spec/chapters/05-statements.md` to `lexer-parser.owns`; keep
     `.codex/subagents/**` and `AGENTS.md` under `task-router`; add
     `compiler/verification/**` and `compiler/mono/**` to `ir-backend.owns`
     before Phase 1 uses them.
   - Gate: five-way grammar alignment including the existing type-keyword
     drift, disambiguation lit tests (including generic/object literals and
     postfix chains inside a contract block), diagnostics catalog static assertions,
     Level 1 oracles catch seeded violations on Level 0 implementations, lock
     rejects seeded contract/assumption/symbol/baseline/approval-rewrite
     mutations including first-lock, new-entry, same-clause write-set expansion,
     and incomplete-record cases, and Level 0 tests remain unchanged. Stop if
     grammar cannot be aligned or lock false positives cannot be bounded.

2. **Phase 1 (automatic SMT, refinement, entry edges, old/raises, vacuity,
   JSON, QueryDB, fail-closed publication).**
   - Implement `VerifiedContractFacts`, canonical VC encoding, `Int`/`BitVec`
     conversions and width sources, machine safety and definedness obligations
     (explicit checked operations, guarded division/remainder/shift, casts,
     panic, and no-overflow where exactness is claimed; ordinary modular
     arithmetic unchanged), pinned Z3 SMT adapter with deterministic `--rlimit`
     and step accounting, tri-state verdicts, and
     `unknown_timeout`/`unknown_incomplete` reasons.
   - Move the fail-closed publication prerequisites into this phase:
     `ContractVerifier`, `GhostErasedMir` (the non-executable
     `VerificationSurface` contains Phase 1 contract/refinement/loop/entry
     metadata, which is erased; proof/ghost semantic checking is deferred to
     Phase 2 (syntax is parsed from Phase 0), so the surface is not empty), `VerificationCapabilityLease`, acyclic
     revision/coverage construction, one-to-many coverage, independent
     post-erasure verification, the new IR phase/kinds, extended
     `ExecutableMirVerifier`, monomorphization site/operand correspondence,
     atomic session publication, and replacement of `takeCheckedMir()` with
     `takeGhostErasedMir()` for verified modules while Level 0 modules keep the
     common `VerifiedExecutableMir::Level0(CheckedMir)` payload with an
     `unverified_level0` lease and enter the same monomorphization pipeline
     without a `GhostErasedMir` wrapper. A
     refuted/unknown/diagnostic/incident/operational result publishes no
     `GhostErasedMir` or `VerifiedExecutableMir` for the transaction; staged
     cross-module summaries are transaction-local and discarded on failure.
   - Implement the admitted Phase 1 slice: free functions and methods without
     interface/`dyn` contracts and without `&mut` prophecy; entry edges
     (proof/guard/reject, including public/exported, cross-package, function
     value, and oracle entries) emitting `ZOM5007`-`ZOM5011`, entry guard
     equivalence to the canonical mathematical predicate (`ZOM5011`;
     bidirectional `guard_success <==> P_math` for every public entry guard,
     with one-way sufficiency only for internal guarded edges), and executable
     CFG guard emission for
     division/remainder/shift as required by RFC 0021 (`checked_div` admission
     target); refinement aliases/parameter refinements with static-only
     predicates; `requires`, `ensures (res)`, `ensures raises (err)`, `old` on
     parameters/immutable places, loop invariants and decreases, including
     break vs natural exit, pure condition, measure induction, header
     re-introduction for every
     writable location including indirect/borrow/iterator writes),
     shared-relation recursion SCCs with frozen invocation-entry measures,
     `total`/`pure` effect checks, call-site invalidation of `may_write` and
     preservation outside it with residual atomicity for owned places, vacuity
     `ZOM5101`, pattern shadowing `ZOM5102`, bounds obligations for the
     admitted fixed-array carrier (dynamic arrays gated), and interface
     signatures/`view`/Liskov/prophecy/ghost/spec/proof/admit/companion and
     the full general `contract-diff` workflow deferred to Phase 2 (using them
     reports `unknown_incomplete` or the registered not-yet-admitted
     diagnostic).
   - Implement the **restricted Phase 1 semantic comparator** for the
     protected contract-migration path: compare an existing locked entry and a
     candidate entry over the common carrier domain and effective
     success/residual relations (`Q_eff`, `E_eff`), classify only
     `UNCHANGED`/`STRENGTHENED`, and reject `WEAKENED`, `UNKNOWN`,
     write-set/atomicity expansion, symbol removal, assumption addition, and
     complete-signature change. This single comparator is shared by both
     `zomc verify --lock-contracts` (strict CI read-only validation) and
     `zomc verify --update-contract-lock` (lock write): both use identical
     semantic classification logic, and only `--update-contract-lock` writes
     the lock file, while `--lock-contracts` read-only verifies the committed
     lock, trusted approval record, and semantic relation; the full general
     `zomc contract-diff <base>..<head>` workflow, direction/decision table,
     and all reason codes remain Phase 2 work.
   - Implement `verify-manifest.json` with the full schema: separate source
     assumptions and `trusted_computing_base` (including `solver`), resolved
     propositions/digests, verification closure, certificate status,
     premise-closure digest, Level 4 requested-mode versus artifact/certificate
     status, bounds-elimination eligibility, solver `null` for Level 1 and
     object for SMT runs, and `--deny-admit`; Phase 1 records the available
     assumption kinds (`extern`, `unsafe`, `#[verify(assume)]`), while `admit`
     semantics and companion proof checking arrive in Phase 2 (companion scan
     already landed in Phase 0).
   - Exercise the protected Phase 1 contract migration path for the frozen
     target using the restricted Phase 1 semantic comparator: adding contracts
     to exported `math.zom`/container/allocator functions is classified as
     `UNCHANGED`/`STRENGTHENED` over the common carrier domain and effective
     success/residual relations with trusted default-branch approvals and
     deterministic `--update-contract-lock` rewrite;
     weakened/unknown/write-set-expansion/assumption migrations are rejected.
     If the Phase 0 first lock already includes those contracts, verify that
     no later Phase 1 edit silently changes them. Add an end-to-end regression
     where a trusted approval record plus the lock file generated by
     `--update-contract-lock` passes strict CI `--lock-contracts` validation.
   - Add mixed-package late monomorphization failure rollback coverage: a
     transaction containing Level 0 and verification-requested modules where a
     late `MonoInstanceSetBuilder`/`MonoInstanceSetVerifier` failure must
     discard all staged summaries, `GhostErasedMir`/`VerifiedExecutableMir`
     payloads, leases, and `stagedBackend` products atomically.
   - Add replay binding tests: matching snapshot/target/body digest/checkpoint
     reproduces; stale snapshot, changed body digest, wrong checkpoint/site, or
     wrong target is `usage_error`/`stale_report` exit 3; a non-refuted
     obligation, logical/unsat witness, mistyped/incomplete witness, or
     witness violating applicability preconditions is
     `usage_error`/`ineligible_witness` exit 3; a `requires { x >= 0 }`
     postcondition with `ensures (res) { res >= 0 }` replay receiving `x = -1` is rejected as
     `ineligible_witness`; normal return alone does not reproduce a
     postcondition failure unless the same predicate is false on the same
     entry/exit state; panic obligations reject normal returns; residual
     role/error mismatch is `ReplayMismatch`; `entry_guard_equivalence`
     replay hits both directions (unsound guard accepts invalid input, or
     over-strict public guard rejects valid input) and checks the guard
     obligation's own input domain without pre-assuming `P_math`; replay uses
     the independent `ReplayExecutableMirVerifier::verifyReplayOnly` entry and
     its `ReplayOnly` result is rejected by normal lowering/publication.
   - Add iterator exhaustion regression: a probe whose `exhausted` transition
     modifies observable state must not reuse the header invariant for the
     natural-exit state; the modified post-probe exit state fails the exit
     obligation and is refuted.
   - Add `entry_guard_equivalence` positive/negative schema, CLI/LSP, and
     runtime tests: the obligation appears in the closed kind enum, report
     sample, and schema validation; public entry guards prove bidirectional
     `guard_success <==> P_math`; an internal edge may prove only the
     sufficient direction; a mismatched guard is refuted with `ZOM5011`; an
     over-strict public guard (`requires { x >= 0 }` lowered as `x > 0`, rejecting
     `x == 0`) is refuted with `ZOM5011`.
   - Exercise mixed Level 0/verified package transactions, cross-module staged
     summaries, and cross-module failure rollback; add the isolated replay
     entry for ordinary postcondition/static-check witnesses so replay observes
     concrete return/residual/panic without passing the normal fail-closed
     publication gate, and test that normal compilation still rejects the same
     module.
   - Implement `zomc verify --only --format=json` and the multi-symbol envelope
     without `--only`, the complete schema including discriminated-union
     evidence, zero-argument witnesses, verified non-replayable models, oracle
     sampling distinction, usage/incident/diagnostics/operational envelopes and
     precedence, exit priority, snapshot settings, and `zomc lsp` `zom/verify`
     with complete rejection states.
   - Add the four QueryDB descriptor rows to `query-descriptor-schema.def`,
     regenerate the inventory header, implement the semantic per-function body
     digest (source locations excluded), stable obligation-site projection
     keys, tracked dynamic reads for contracts/ownership/borrow/cleanup/
     refinement, semantic verdict caching separated from `RevisionLocal`
     projection, uncacheable operational failures, and deterministic
     from-scratch tests.
   - Gate (ROI): freeze the current-tree target to `core/src/core/math.zom`
     (six exported functions: `double`, `square`, `negate`, `add`, `sub`,
     `mul`) plus `core/src/core/ordering.zom`, `core/src/core/marker.zom`, and
     `core/src/core/prelude.zom`; `core/src/core/task.zom` is excluded from
     the sequential Phase 1 slice. The current `core` package has no ZOM
     container or allocator modules (`libraries/zc` is C++ and out of scope).
     The `math.zom` slice is an initial trial only; **reaching the Phase 1 ROI
     milestone requires real container and allocator samples in actual ZOM
     source at the frozen baseline commit** (a container with capacity/length
     bounds, index/push/pop/iteration, and an allocator with allocate/release
     and capacity-growth paths; no C++ surrogate and no synthetic Python
     fixture). If that ZOM source does not exist, Phase 1 remains trial-only
     and the ROI milestone is not claimed. The measurement standard is fixed
     before measuring: (a) every exported function in the frozen container and
     allocator samples plus `math.zom` carries `requires`/`ensures` contracts,
     with the contract-clause count per exported function recorded (median and
     maximum; math baseline threshold at most two clauses per function, and any
     container/allocator function above four clauses requires a recorded
     exception); (b) 100% of their obligations are proved at the default
     rlimit with zero `unknown`, zero `admit`/`unsafe`/`extern`/
     `#[verify(assume)]`, and zero unsound `proved` results under seeded
     mutation tests; (c) deterministic solver steps are recorded per obligation
     and in total, with at most 1,000,000 steps per obligation and 6,000,000
     total steps for the frozen target; and (d) verification wall-clock,
     compile-time overhead, and JSON/cache determinism are recorded on the
     same baseline. Stop if proof burden exceeds the ROI threshold, annotation
     cost exceeds the measurement thresholds, real container/allocator samples
     are unavailable, solver unknowns cannot be classified deterministically,
     or any unsound `proved` result appears.

3. **Phase 2 (structured proofs, ghost erasure, interfaces, companion, diff,
   prophecy).**
   - Implement `spec fn` and spec-promotable `pure total fn`
     transparency/opacity and `reveal` (including `#[verify(opaque)]` and the
     `ZOM5404`/`ZOM5405`/`ZOM5414` diagnostics), `proof fn` `ProofBlock`
     bodies, `ghost` declarations/fields/blocks, proof-block assignments
     classified as `GhostAssignment` and `GhostFieldWrite` with their
     lexical/mutability/receiver scope rules, `prove(P);` / `prove(P) by { ... }` semantic checking and
     erasure, full `ZOM5013` enforcement for runtime `assert` across proof
     fn/proof block/`prove ... by`/companion contexts (parser/AST and
     parser-level rejection land in Phase 0), `admit` with
     exact target/scope/transitive assumptions (legal only in `ProofBlock` or
     companion proof-block scope),
     local proof isolation and closed ghost-state rules, mode non-interference
     diagnostics, inline `#[trigger]`/`#[trigger(e1, e2)]` inference and
     fail-closed `ZOM5104`/`ZOM5105`/`ZOM5106` diagnostics,
     `core::spec::{Seq, Set, Map}` ghost collections with native VC encoding,
     and `.proof.zom` full proof checking with structured `CompanionTarget`
     paths (`demo::collections::List<T>::push(this, T)`,
     `demo::collections::drain_count::#loop_1`), unquoted
     `#[proof::anchor(Identifier)]`, isolated companion scopes, target/sibling
     visibility rules, discovery exclusions, and invalidation.
   - Extend `GhostErasedMir` with full ghost/proof/spec erasure, exact acyclic
     erased revision and one-to-many `VerificationCoverage`, and the complete
     `VerificationCapabilityLease`; enforce `takeGhostErasedMir()` across all
     post-verification consumers for verified modules while preserving the
     `VerifiedExecutableMir::Level0` payload/lease path for Level 0 modules,
     independent pre/post verification, and fail-closed
     residue/coverage/verifier-disagreement incidents.
   - Implement full interface `spec fn view` contracts, abstract-model binding,
     abstract frame versus mapped concrete write set, implementation
     credentials bound at vtable construction/link, generic/`dyn` modular
     verification and dispatch admission, open-world rules, Liskov
     success/residual/frame/effect variance, unified call-site `may_write`
     invalidation/preservation, invariant establishment credentials and
     all-exit borrow restoration, and ownership prophecy encoding for the
     admitted exclusive-borrow shapes with symmetric `old(...)`/`final(...)`
     (including non-returning `&mut` parameters ending at return with
     `*x == final(*x)`, reborrow, all exits, return timepoint versus caller
     future expiry, frames, read-only observations, returned-mutable-borrow
     exclusion with `ZOM5706` fail-closed, and unsupported-shape rejection).
   - Implement the full `verify-manifest.json` ledger for all four assumption
     kinds and companion assumptions, complete signature/write-set/atomicity
     lock records, and extend the Phase 1 restricted semantic comparator to the
     full general `zomc contract-diff <base>..<head>` workflow over the shared
     trusted/common carrier and caller-allowed success/residual domains with
     the documented direction/decision tables, equal/mixed/refuted/over-budget
     reasons, effective result/error refinement relations (`Q_eff`, `E_eff`),
     and effective residual-relation comparison after default atomicity
     expansion; lock semantic grading and trusted approval-record validation
     via `--update-contract-lock`/`--approval-base`, protected CI trusted-ref
     pinning, and `--deny-admit`.
   - Gate (ROI): zero ghost residue in executable MIR; `contract-diff`
     classifies the contract corpus including normal/residual/frame/effects,
     reverse implication (`res == 1` to `true` is `WEAKENED`), near-synonym
     equivalence (`x > 0` vs `0 < x` is `UNCHANGED`), same-carrier result
     refinement relaxation (`WEAKENED`, not `UNCHANGED`), one-directional
     over-budget equivalence (`S=unknown, W=proved` is `UNKNOWN`),
     same-clause write-set expansion with changed fingerprint (`ZOM5316`), residual relation
     changes with default atomicity expansion, mixed/refuted, and
     budget-exhausted cases; baseline and candidate lock changes and approval
     binding are tested; an AI locked-contract rewrite of
     `core/src/core/math.zom` (for example rewriting `double` from `x + x` to
     `x * 2` under the same locked contract) succeeds with all proofs proved,
     zero locked contract changes, zero new assumptions, and deterministic
     JSON; stop if companion/proof maintenance or diff precision fails the
     gate.
   - Add companion full structured-target/anchor binding tests using real
     package layout: `src/collections.zom` with `module collections;` and
     `src/collections.proof.zom`, structured paths
     (`demo::collections::List<T>::push(this, T)` overload selector and
     `demo::collections::drain_count::#loop_1` anchor), unquoted
     `#[proof::anchor(loop_1)]`, duplicate/ambiguous/missing/malformed targets
     (`ZOM5408`-`ZOM5410`, `ZOM5416`, `ZOM5419`), canonical target-path lock
     records, and rejection of multi-segment `module a::b;` source.
   - Add total-dispatch cycle tests (`ZOM5707`): mutually recursive `total`
     dispatch across implementations rejected at link/vtable with no published
     vtable slot/target; a mixed direct-call plus dynamic-dispatch
     measure-reset cycle rejected on the complete call graph; a shared
     well-founded relation with non-increasing edges and a strict decrease per
     basic cycle accepted; a positive regression where `A(n) -> B(n) -> A(n-1)`
     passes both the frontend static-call-graph gate and the link/vtable gate;
     a dynamic loader adding a target that introduces a
     non-decreasing cycle rejects the load (`ZOM5707`); a positive regression
     where a dynamic-load target with valid credential is merged into the
     complete call graph and passes the unified SCC termination check,
     completing the load successfully; an open-world implementation
     lacking a verified credential rejected (`ZOM5705`/`unknown_incomplete`).
   - Add contract-diff common-domain tests: parameter refinement `p > 0` to
     `p > 1` tightening (and alias `it > 0` to `it > 1`) is detected at the
     boundary value `1` rather than hidden; same-carrier result refinement
     relaxation (positive-integer result refinement to plain `i32` with the
     fixed postcondition `ensures (res) { true }`, testing only the return-type
     refinement relaxation) is `WEAKENED`, not `UNCHANGED`, and the
     analogous error refinement is included in `E_eff`; differing carrier types
     without a verified mapping return `UNKNOWN`/`carrier_mapping_unavailable`
     and refuse automatic migration; same-clause write-set expansion with
     changed fingerprint is rejected (`ZOM5316`).
   - Add Phase 2 ghost/spec mode tests: spec may read ghost values/fields but
     cannot write/mutate them; `GhostAssignment`/`GhostFieldWrite` are
     semantic classifications of assignment `ExpressionStatement` items in
     proof/ghost blocks; exec cannot read or write ghost; `assert` is rejected in proof fn/proof block/`prove ... by`/
     `.proof.zom` (`ZOM5013`) and `prove` is erased in every context; a
     spec-promotable `pure total fn` is callable from contracts/spec/proof with
     exact `Int` lifting and `reveal`/`#[verify(opaque)]` behavior, while an
     ordinary `fn`, non-total `pure fn`, or non-spec body is rejected;
     `core::spec::{Seq, Set, Map}` operations and element-level contracts for
     `IndexedList<T>`, `BoundedStack`, and `lower_bound`/`binary_search` are
     checked; trigger inference, explicit `#[trigger]`/`#[trigger(e1, e2)]`,
     missing-trigger (`ZOM5104`), cycle (`ZOM5105`), and invalid-trigger
     (`ZOM5106`) cases are fail-closed; `final` outside postconditions
     (`ZOM5005`) and illegal `final`/`old` nesting (`ZOM5012`) are rejected;
     parameter refinement binds the parameter name and `it` in a parameter
     refinement is `ZOM5507`; the reserved const-generic `Bounded` alias fails
     closed with `ZOM5506`.

4. **Phase 3 (returned-borrow prophecy, LIR bounds elimination, Level 4).**
   - Unlock returned-`&mut` prophecy encoding for the grammar-reserved
     `-> &mut T` shape: encode the callee return timepoint separately from the
     caller's future borrow-expiry timepoint, support `get_mut`-style
     postconditions (`*ret == old(this.view())[idx]`,
     `final(this.view()) == old(this.view()).update(idx, final(*ret))`), and
     remove the Phase 2 `ZOM5706 ProphecyShapeUnsupported` fail-closed
     rejection only for the verified returned-borrow shape; other unsupported
     shapes stay rejected. Add positive/negative returned-borrow prophecy tests
     and keep Phase 2 behavior covered until the unlock lands.
   - Implement `VerifiedBoundsEliminationFacts` from closed proofs whose
     assumption closure is empty and whose checked certificate covers the full
     premise closure (entry facts, invariants/definedness, callee summaries,
     and template-to-instance site/operand mapping), keyed by erased revision,
     monomorphized instance identity, function, stable site, exact expressions,
     and premise-closure digest; implement LIR consumption and
     translation-validator matching so a proven bounds fact eliminates a
     runtime check only on an exact match and verified site/operand
     correspondence. Reject seeded mismatches, unverified premise certificates,
     unchecked solver UNSAT, and unverified instance substitutions.
   - Implement `zomc verify --kernel=lean4` canonical VC/proof export and
     pinned Lean 4 kernel check for the closed Phase 1/2 fragment: sequential
     scalar, fixed-array, local, aggregate, branch, and direct-call functions
     whose Built MIR and canonical VCs already verify; require a supplied proof
     certificate (`--certificate=<path>`, solver proof log, or prior checked
     certificate), reject missing certificates as `unknown_incomplete` with
     `mode: "lean4", artifact_status: "not_produced", certificate_status:
     "unavailable", checked_vcs: []`, reject mismatched toolchain identity with
     `ZOM5804`, enforce the Lean import/axiom whitelist, retain the
     pre-erasure `CanonicalVerificationInput` and post-erasure/post-
     monomorphization `VerificationArtifactBinding` (with
     `pre_erasure_vc_input_digest` and `artifact_binding_digest`), associate
     every artifact with the exact erased revision/coverage/original VC/site
     IDs and theorem-correspondence digest, and reject dynamic arrays, closures,
     generics/`dyn`, concurrency, unsafe/FFI, floats, and unverified calls
     with `ZOM5801`/`unknown_incomplete`. Implement `--backend-equivalence`
     only after a separate follow-up RFC defines the fail-closed MIR-to-LIR/
     LLVM translation-validation relation over the admitted slices for the
     selected target (currently the admitted x86-64/AArch64 object-emission
     slice), reject unsupported shapes with `ZOM5802`, and record mismatch as
     a `Verification` incident. If that follow-up is not accepted and
     implemented, stop Phase 3 at Lean 4 kernel
     export and report backend equivalence unavailable without claiming
     machine-code verification.
   - Gate (ROI): no unchecked access without an exact certified fact whose
     certificate covers the entire premise closure; the translation validator
     rejects seeded mismatches; the Lean kernel checks the export corpus with
     supplied certificates and fixed identity, the independent
     theorem-to-original-VC correspondence verifier accepts only matching
     statements/digests and rejects seeded mismatches, and the import/axiom
     whitelist rejects unlisted axioms/imports; backend equivalence evidence
     passes the admitted slice and rejects seeded mismatches only after the
     follow-up RFC's completion criteria are met; the manifest records the
     Level 4 requested mode, artifact/certificate status, identity digest,
     artifact manifest digest, `pre_erasure_vc_input_digest`,
     `artifact_binding_digest`, checked VCs, and premise-closure digest and
     never claims machine-code verification beyond the checked fragment. Stop
     if the admitted fragment cannot be verified without unchecked assumptions,
     if Level 4 exports overclaim beyond the checked fragment, or if the
     backend-equivalence follow-up fails to meet its completion criteria.
   - Add Level 4 causal two-stage binding tests: the pre-erasure
     `CanonicalVerificationInput` contains only canonical VC/premise
     closure/source-HIR data and is bound by `pre_erasure_vc_input_digest`; the
     post-erasure/post-monomorphization `VerificationArtifactBinding` binds
     that digest to erased revision, coverage digest, and monomorphization
     mapping with `artifact_binding_digest`; `VcLeanCorrespondenceVerifier`
     checks both records and rejects a theorem with missing/extra premises,
     unlisted axioms/imports, a canonical VC mismatch, or a broken
     pre-erasure-to-post-erasure binding; each theorem's exact premise closure
     is recorded.

## Test Plan

- Build: `cmake --preset sanitizer` and `cmake --build --preset sanitizer`
  clean; `cmake --preset debug` and release configure/build where applicable.
- Unit tests: ztest coverage for lexer soft keywords/operators and reserved
  `require`, parser/AST contract productions and disambiguation (including
  generic struct literals, unnamed object literals, and postfix chains such as
  `P { x: 1 }.x == 1` inside a `ContractBlock`, LL(2) contract/loop clause
  disambiguation without balanced-brace lookahead, unified braced
  `requires`/`ensures`/`invariant`/`decreases`/`where` blocks with comma
  conjunction and trailing commas, runtime `assert(cond[, "msg"]);` versus
  static `prove(P);`/`prove(P) by { ... }` and `ZOM5013`, alias `it` versus
  parameter-name refinement binding and `ZOM5507`, reserved const-generic
  `Bounded` gate `ZOM5506`, inline `#[trigger]`/`#[trigger(e1, e2)]` and
  `ZOM5104`-`ZOM5106`, symmetric `old`/`final` and `ZOM5005`/`ZOM5012`,
  structured `CompanionTarget` paths and unquoted `#[proof::anchor(Identifier)]`
  with `ZOM5408`-`ZOM5410`/`ZOM5416`/`ZOM5419`, `#[verify(opaque)]` and
  `ZOM5405`, `AliasDeclaration`/interface associated type `MemberIdentifier`,
  proof-fn `ProofBlock` bodies, loop-clause block bodies, deduplicated
  `ProofCompanionItem`, `ModuleItem`/`ProofStatement` `GhostDeclaration`,
  proof-block assignments classified as `GhostAssignment`/`GhostFieldWrite`,
  and lexical/mutability/receiver scope rules), receiver/`mutating` rules,
  `#[verify(...)]` validation, `spec_fingerprint`/`spec_record`/complete
  signature/write-set/failure-atomicity commitments/recursive normalization/
  assumption identity/resolved propositions, trusted-baseline lock and trusted
  approval enforcement, protected-CI trusted-ref pinning, candidate-lock and
  approval tamper, first-lock and new-entry admission, Phase 0 first-lock /
  Phase 1 protected contract migration ordering, restricted Phase 1 migration
  comparator (`UNCHANGED`/`STRENGTHENED` only, shared by read-only
  `--lock-contracts` strict CI and writing `--update-contract-lock`, with an
  end-to-end approval-plus-generated-lock strict-CI regression), `contract-diff`
  direction/decision tables (reverse implication, near-synonym equivalence,
  `S=unknown, W=proved` as `UNKNOWN`, common carrier domain with side-specific
  effective preconditions, effective result/error refinement relations
  `Q_eff`/`E_eff`, same-carrier result refinement relaxation as `WEAKENED`,
  `carrier_mapping_unavailable`, mixed, refuted,
  budget-exhausted, same-clause write-set expansion with changed fingerprint,
  effective residual-relation changes),
  refinement construction/static-only predicates/trust boundaries, entry-edge
  proof/guard/reject rules and entry-guard mathematical equivalence (`ZOM5011`),
  bidirectional public-entry guard equivalence and over-strict guard
  (`requires { x >= 0 }` with `x > 0` rejecting `x == 0`) rejection,
  logical operator/quantifier definedness and clause-order independence, VC
  encoding and `Int`/`BitVec`/width/cast/`of_int` branches, modular arithmetic
  versus no-overflow obligations, definedness obligations, vacuity isolation,
  loop natural-exit versus break, iterator exhaustion, iterator exhaustion
  probe modifying observable state, header re-introduction
  of indirectly written/borrow/iterator places, recursive-reset/indirect-write/
  iterator-exhaustion regressions, pure loop conditions, measure
  non-negativity induction, recursion-group shared relations with frozen
  entry measures, `pure` versus `total`, mode non-interference, closed
  proof/ghost state, `admit` target/transitivity/no-rollback, prophecy shapes,
  symmetric `old`/`final`, and Phase 2 returned-borrow exclusion / Phase 3
  unlock, interface abstract frame/mapped concrete
  write set/implementation credential binding/dyn admission and link/vtable
  rejection, total-dispatch cycle rejection/acceptance over the complete
  direct-plus-dispatch call graph, mixed direct/dispatch measure-reset cycle
  rejection, `A(n) -> B(n) -> A(n-1)` positive frontend-and-link gate
  regression, dynamic-loader merged-graph recheck, unified `may_write`
  invalidation/preservation, invariant
  establishment credentials and all-exit borrow restoration, query cache
  semantic body digests/obligation-site projection/dynamic reads/projection
  separation/operational uncacheability, acyclic revision and lease
  fail-closure, Level 0 `VerifiedExecutableMir::Level0`/`unverified_level0`
  lease and mixed Level 0/verified transactions, cross-module staged-summary
  visibility and rollback, ghost erasure one-to-many coverage and independent
  verification, monomorphization site/operand correspondence, mixed-package
  late monomorphization failure atomic rollback, atomic
  publication, JSON schema mutually exclusive outcome `oneOf` branches
  (including `usage_error` without `rlimit`/`settings` and rejection of
  simultaneous `usage` and `incident`), discriminated-union evidence/
  zero-argument witnesses/non-replayable refuted models/oracle sampling/
  outcome precedence, isolated replay entry for ordinary postcondition/static
  check failures with stale-report binding, non-refuted/ineligible-witness
  rejection (`usage_error`/`ineligible_witness`) and applicability-precondition
  rejection, exact kind-specific hit
  conditions including both `entry_guard_equivalence` directions, and
  `ReplayOnly` lease isolation, exit priority, `--rlimit` determinism,
  manifest TCB including `solver`, certificate status, Level 4 requested-mode
  versus artifact/certificate status (including missing-certificate
  no-artifact/no-checked-VC state), pre-erasure `CanonicalVerificationInput`
  and post-erasure/post-monomorphization `VerificationArtifactBinding`
  two-stage binding and per-theorem premise closure, premise-closure digest,
  and LSP snapshot/settings/cancellation/error behavior.
- Lit tests: parser acceptance/rejection for every new production, AST dump
  checks, contract and diagnostic FileCheck expectations, precedence/
  associativity of `==>`/`<==>`, preserved ternary branches and `where`
  trailing commas, soft-keyword identifier compatibility, split module
  examples with imports, and `.proof.zom` parsing/binding/injection/visibility
  with the real package layout (`src/collections.zom` + `module collections;`,
  companion `src/collections.proof.zom`), structured target/anchor binding
  tests, rejection of multi-segment `module a::b;`, real unquoted anchor
  `#[proof::anchor(loop_1)]`, overload selector `(this, T)`, and helper-lemma
  precondition example.
- Conformance: negative diagnostic cases for every representative `ZOM5xxx`
  code including `ZOM5101`, `ZOM5007`-`ZOM5011`, `ZOM5219`, `ZOM5315`,
  `ZOM5316`, `ZOM5609`, `ZOM5707`, and `ZOM5804`, positive Level 0-4 examples,
  `ensures raises` positive/negative cases including the explicit-guard
  `checked_div` path, bidirectional public-entry guard and over-strict guard
  (`requires { x >= 0 }` lowered as `x > 0` rejecting `x == 0`) cases,
  property/fuzz/repro oracle witnesses including
  zero-argument repro and panic/raises replay, counterexample replay through
  the isolated replay entry (including ordinary postcondition and static-check
  failures that normal compilation still rejects, stale reports,
  non-refuted/ineligible-witness reports, applicability-precondition rejection
  (including `requires { x >= 0 }` with `ensures (res) { res >= 0 }` and `x = -1`),
  both `entry_guard_equivalence` directions, and `ReplayOnly` isolation) and
  non-replayable evidence cases,
  lock/diff seeded mutations including baseline rewrite, approval binding,
  first lock, new entries, same-clause write-set expansion, reverse
  implication, near-synonym equivalence, same-carrier result refinement
  relaxation, one-directional over-budget equivalence, residual
  relation changes, mixed/refuted/budget-exhausted diff cases, structured companion
  target/anchor/overload/sibling/removal cases, spec promotion and
  `core::spec` collection cases, trigger fail-closed cases,
  returned-`&mut` staging cases, bounds-elimination
  premise-closure/unverified-premise/instance-substitution cases, mixed
  Level 0/verified package and cross-module/late-monomorphization
  failure-rollback cases, total-dispatch complete-graph/mixed direct-dispatch
  cycle and dynamic-loader cases, and publication/
  selection matrix cases.
- JSON schema checks: both the report and manifest schemas are exercised with
  positive and negative samples in Python (no `rlimit`/`settings` `usage_error`
  accepted; simultaneous `usage` and `incident` rejected; first Level 4
  missing-certificate result accepted; example manifest with `solver` TCB
  accepted; bidirectional public-entry `entry_guard_equivalence` CLI/LSP sample
  accepted; missing `body_digest`/`checkpoint` or unknown `usage.kind`
  rejected; non-refuted `status: "proved"` with `replayable: true`
  `input_witness` rejected; produced Level 4 without
  `pre_erasure_vc_input_digest` or `artifact_binding_digest` rejected; Level 4
  produced with both binding digests accepted), and every Mermaid diagram is
  parsed by a Mermaid parser in the documentation verification gate.
- Native evidence: project-native ztest and lit/conformance tests exercise the
  real compiler, CLI, LSP, and linked runtime boundaries; no Python/shell/Node
  source-text or log-pattern test is accepted as behavioral coverage.
- Generated files: AST schema/oracles, grammar oracle expectations, query
  descriptor inventory, and diagnostic coverage are regenerated and checked by
  their project-native generators; no separate diagnostic-reservation file is
  assumed.
- Format: `python3 scripts/check-format.py`.
- Repository gates: `python3 scripts/check-rfc.py`,
  `python3 scripts/check-english-only.py --check`,
  `python3 scripts/check-no-internal-versioning.py --check`,
  `python3 scripts/check-diff-hygiene.py --check`, `scripts/run-repo-lint.sh`,
  `ctest --preset default -L lit`, `ctest --preset default -L unittest`, and
  the full conformance/parity suite for each phase boundary.

## Open Questions

None.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-12-22 | DRAFT | Initial draft. |
| 2026-12-26 | DRAFT | Added prior-art subsections for Aeneas, RustBelt and Iris, Tree Borrows, and checkable SMT proof certificates (Alethe and Carcara); cross-referenced RFC 0071 for backend equivalence and Level 5 certificate checking. |
| 2026-12-30 | DRAFT | Syntax ergonomics revision: unified braced `ContractBlock` clauses with comma conjunction and LL(2) disambiguation (no balanced-brace lookahead); split runtime `assert(cond[, "msg"]);` from static `prove(P)`/`prove(P) by` with `ZOM5013`; added spec promotion of `pure total fn` with `reveal`/`#[verify(opaque)]`; parameter-name refinement binding plus reserved const-generic `Bounded` gate; inline `#[trigger]` quantifier annotations and `core::spec::{Seq, Set, Map}` with updated `IndexedList`/`BoundedStack`/`binary_search` examples; symmetric `final(...)` prophecy with Phase 2 returned-`&mut` staging and Phase 3 unlock; structured `CompanionTarget` proof paths with unquoted `#[proof::anchor(Identifier)]`; updated diagnostics partition, acceptance criteria, implementation plan, and test plan. |
