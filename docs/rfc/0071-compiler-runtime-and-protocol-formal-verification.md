---
rfc: 71
title: Compiler Runtime And Protocol Formal Verification
type: testing
status: DRAFT
author: ZOM Compiler Team
review-manager: rfc
required-owners: [rfc, ir-backend, runtime-memory, concurrency, verification, task-router, spec-audit]
approvers: []
created: 2026-12-26
updated: 2026-12-27
area: testing
requires: [6, 7, 10, 17, 21, 46, 47, 52, 53, 61, 62, 63, 64, 67, 68, 69]
supersedes: []
superseded-by: []
discussion: TBD
decision: TBD
implementation: TBD
tracking-issue: TBD
---

# RFC 0071: Compiler Runtime And Protocol Formal Verification

## Summary

This RFC defines Track A of ZOM's unified assurance strategy: a staged,
fail-closed formal verification program for the ZOM compiler, runtime,
concurrency primitives, and protocol state machines. Track A complements
Track B, defined by RFC 0067, which verifies user-authored ZOM programs with
native contracts and a Level 0 through Level 4 proof ladder. Track A is
organized into five layers:

1. Layer 1: bounded model checking of the C runtime with CBMC.
2. Layer 2: stateless weak-memory model checking of concurrency primitives with
   GenMC under RC11 and IMM.
3. Layer 3: translation validation with Alive2 and a fail-closed
   MIR-to-LIR-to-LLVM contract, plus an operational MIR reference interpreter
   and type/ownership-directed differential fuzzing.
4. Layer 4: protocol state-machine model checking with TLA+/Apalache or Quint
   and runtime trace validation.
5. Layer 5: a Lean 4 ZOM Core Calculus with shared kernel identity and
   checkable Alethe/Carcara SMT proof certificates.

Track A discharges named trusted-computing-base (TCB) entries recorded by
Track B's `verify-manifest.json`, without inventing a second verification
language, a second compiler semantics, or versioned internal contracts. Every
layer lands behind explicit, measurable ROI and stop-loss gates. Except for the
landed RFC 0070 Layer 4 slice described below, proposed harnesses
(`tests/formal/**`, `docs/formal/**`, `formal/lean/**`), build targets, and CI
Tier 0 and Tier 1 jobs that have not landed do not exist on `develop` until
their stage lands. On current develop
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), the targeted RFC 0070
Layer 4 slice has landed under the Stage 4 early-slicing rule:
`docs/formal/specs/rfc-0070-module-initialization/`, `tests/formal/rfc-0070/`,
`tests/formal/assurance-manifest.json`, and
`.github/workflows/formal-verification.yml`. RFC 0070 is now `ACCEPTED`
(2026-12-27) with its Stage A golden-protocol Layer 4 slice landed in
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` and strengthened in
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, while its Stage B live
implementation trace replay is retained as a mandatory Milestone 3 gate; its
targeted Layer 4 specification is the first landed Stage 4 slice, while
Layers 1-3, Layer 5, and the remaining Layer 4 specifications remain staged and
unlanded.

## Motivation

ZOM currently verifies structural and type-level boundaries across the
frontend and middle end, but several safety-critical implementation contracts
still rest primarily on native unit tests, sanitizer runs, and review:

- The freestanding allocator in `runtime/freestanding-alloc.c` implements a
  lock-free Treiber stack with a 128-bit double-width compare-and-swap
  (`ZomFreeHead`, `zomCompareExchangeHead` with `lock cmpxchg16b` on x86-64
  and `ldaxp`/`stlxp` on AArch64), size-class carving, page-granularity
  `mmap` fallback, futex-based refill locking, and size-overflow handling.
  Ordinary tests exercise chosen interleavings on one architecture; they do
  not enumerate weak-memory reorderings or arbitrary arithmetic boundaries.
- `runtime/refcount.h` implements lock-free reference counting with
  acquire/release ordering, an acquire fence on the final decrement, and
  overflow, underflow, and zero-count aborts. A missing barrier or a wrapped
  count is a use-after-free or resurrection defect that a sequential test
  suite can miss.
- `runtime/panic.c` formats a bounded single-line record into an 8,192-byte
  buffer with a 7,104-byte detail cap, UTF-8 scalar-boundary truncation, CR/LF
  escaping, a process-wide spin lock, and exit code 101. Buffer arithmetic and
  the non-reentrant lock contract deserve machine-checked bounds rather than
  example-based coverage alone.
- `runtime/alloc.c` wraps the host allocator with explicit layout headers,
  alignment and overflow validation, sentinel shapes, and raw-task rejection
  through `zomTaskCurrentThreadIsRaw` and `zomTaskRejectRawAllocation`.
- RFC 0063 and RFC 0064 define atomics, `MemoryOrdering`, a futex parking
  contract, channels, `select`, a work-stealing scheduler, and cooperative
  cancellation whose correctness depends on happens-before relations, ABA
  freedom, linearizability, and cancellation-state transitions.
- RFC 0053 verifies LIR structure at the emission boundary and explicitly
  excludes behavioral equivalence and a reference interpreter. RFC 0067
  defines a backend-equivalence follow-up requirement and leaves the compiler,
  backend, runtime, operating system, and hardware as explicit TCB entries
  until a specific hop is proved.

The gap is therefore not a missing test command; it is a missing systematic
assurance case that names which implementation obligations are proved, under
which bounds and tool identities, with which anti-vacuity evidence, and which
obligations remain explicit TCB entries. This RFC closes that gap in stages
with measurable stop conditions.

## Goals

- Define a dual-track unified assurance case in which Track A layers discharge
  named TCB entries in Track B's `verify-manifest.json`, preserving RFC 0067's
  separation between source assumptions and TCB entries.
- Layer 1: verify runtime C units with bounded CBMC harnesses under
  `tests/formal/cbmc/`, requiring `--unwinding-assertions`, explicit bounds,
  `__CPROVER_cover` reachability checks, and seeded mutation negative tests.
- Layer 2: verify lock-free and synchronization primitives under GenMC RC11 and
  IMM models in `tests/formal/genmc/`, covering x86-64 and weaker ARM64 and
  RISC-V reorderings, with sound spin-loop bounding and fail-closed handling of
  unknown or exhausted exploration.
- Layer 3a: define a fail-closed MIR-to-LIR-to-LLVM contract for the admitted
  x86-64 and AArch64 object-emission slice, complemented by Alive2 `-O0`/`-O2`
  equivalence checks with zero `undef`, `poison`, or undefined behavior in
  admitted functions, an independent mismatch checker with seeded rejection,
  and artifacts bound to RFC 0067's `ErasedMirRevisionId`, `CoverageDigest`,
  `CanonicalVerificationInput` digest, `VerificationArtifactBinding` digest,
  and `verify-manifest.json` identities, satisfying RFC 0067 backend-equivalence
  criteria (a) through (d).
- Layer 3b: provide an operational MIR reference interpreter in
  `tests/formal/differential/` with Tree-Borrows-inspired aliasing, RFC 0069
  reverse drop cleanup, active tags, and RFC 0046 panic-101 exit behavior, and
  drive type/ownership-directed differential fuzzing to close RFC 0053's
  behavioral gap.
- Layer 4: define protocol specs under `docs/formal/specs/` in TLA+/Apalache or
  Quint for RFC 0070 (multi-module DAG initialization and panic-101; targeted
  specification and harness landed in PR #117), RFC 0063, RFC 0064, RFC
  0007/0069 non-lexical loan and drop lifecycle, and RFC 0017 query red-green
  memoization and cancellation, with two-stage trace validation and a
  pre-`ACCEPTED` protocol gate.
- Layer 5: define the Lean 4 ZOM Core Calculus in `formal/lean/` covering Copy
  and Linear ownership, non-lexical borrowing, reverse drop, and dual-exit
  `raises`/panic-101, sharing a pinned Lean 4 kernel and minimal axiom
  whitelist with RFC 0067 Level 4, and accept checkable Alethe/Carcara SMT
  proof certificates where a solver emits them.
- Define the change-triggered verification matrix, local and CI Tier 0 and
  Tier 1 execution model, an unversioned assurance manifest and TCB ledger, and
  four non-negotiable review red lines: anti-vacuity with mutation, explicit
  TCB and bounds, fail-closed zero skip, and no substitution with unit tests or
  log regular expressions.
- Define an ordered Stage 0 through Stage 5 plan with ROI and stop-loss gates
  that may stop at any stage boundary without a compatibility shim.

## Non-Goals

- This RFC does not verify user-authored ZOM programs or add user-facing
  contract syntax; Track B (RFC 0067) owns contracts, refinement types, proof
  obligations, ghost code, and the `ZOM5000-ZOM5999` diagnostic partition.
- This RFC does not change ZOM language semantics, ownership rules, error
  lowering, runtime ABI symbols, diagnostics, or build targets. It adds
  verification evidence and stage-gated harnesses around them.
- This RFC does not claim end-to-end machine-code correctness: LLVM, the
  linker, the C runtime linked by the host, the operating system, and hardware
  remain explicit TCB entries unless a specific admitted hop is proved and
  recorded.
- This RFC does not extend RFC 0053's structural LIR verification into a
  translation-equivalence proof; Layer 3 is the separate follow-up contract.
- This RFC does not replace unit tests, sanitizer runs, lit conformance tests,
  or existing frontend fuzzers under `tests/fuzzing/`. Those remain mandatory;
  formal harnesses strengthen specific safety and concurrency claims.
- This RFC does not require CBMC, GenMC, Alive2, TLA+/Apalache, Quint, or Lean 4
  to build or use ZOM at Level 0 through Level 3. External tools are pinned,
  optional operational dependencies behind fail-closed adapters.
- This RFC does not claim a full RustBelt-style soundness proof of the entire
  ZOM compiler or of the concurrency runtime; Layer 5 formalizes a core
  calculus and states explicit obligation bridges to Layers 1 and 2.
- This RFC does not modify `.codex/subagents/manifest.yaml`, CI workflow files,
  CMake files, C or C++ sources, or `codecov.yml` in the Stage 0 documentation
  landing; those edits belong to the owning stages and owners. The separate
  Stage 0 implementation follow-up commit (cf3778d8) owned by `verification`
  set top-level `codecov.notify.after_n_builds: 3` in `codecov.yml` and
  registered the formal-verification ownership globs in
  `.codex/subagents/manifest.yaml` as described in Operational Readiness; that
  commit is not part of this documentation landing.
- This RFC does not introduce versioned internal schemas, version fields,
  compatibility aliases, or parallel verification pipelines. Artifacts,
  manifests, and paths use unversioned names.

## Prior Art

### CompCert

CompCert is a formally verified C compiler whose semantic preservation
correctness proof is mechanized in Coq for a large realistic subset.

- Borrow: explicit semantic preservation between source and target languages,
  an explicit trusted base (parser, linker, assembler, operating system), and
  proof obligations stated over a formal operational semantics rather than
  over implementation details.
- Avoid: requiring a monolithic mechanized proof for a rapidly evolving
  compiler and language; letting a formal semantics drift from the production
  IR without trace validation and differential testing.
- Relevance: informs the layered assurance case, explicit TCB ledger, and the
  split between translation validation (Layer 3) and a smaller mechanized core
  calculus (Layer 5).
- References: <https://compcert.org/>, <https://github.com/AbsInt/CompCert>.

### Alive2 And Vellvm

Alive2 is a translation validator for specific LLVM IR optimization passes
using bounded SMT queries over refinement, modeling `undef`, `poison`, and
undefined-behavior semantics. Vellvm is a Rocq/Coq mechanized development of
LLVM IR operational semantics (VIR and interaction trees) used to prove the
soundness of compiler transformations; it is not an Alive2-style vectorization
validator.

- Borrow: from Alive2, bounded SMT translation validation of concrete
  optimization passes, explicit poison and undefined-behavior modeling,
  checking equivalence across optimization levels (`-O0` versus `-O2`), and
  reporting a counterexample or timeout instead of assuming success. From
  Vellvm, a mechanized operational semantics for LLVM IR that can serve as a
  reusable semantic base for transformation soundness proofs.
- Avoid: treating LLVM IR refinement or a mechanized semantics as a proof of
  source-level ownership semantics, runtime ABI correctness, or machine-code
  correctness; conflating Alive2's bounded SMT validation of specific passes
  with Vellvm's mechanized Rocq/Coq operational semantics; silently dropping
  unsupported instructions from a check.
- Relevance: Alive2 directly informs Layer 3a translation validation and
  fail-closed reporting for unsupported IR shapes; Vellvm informs the
  mechanized semantics and obligation bridge in Layer 5.
- References: <https://github.com/AliveToolkit/alive2>,
  <https://github.com/vellvm/vellvm>, <https://vellvm.github.io/vellvm/>.

### CBMC And AWS Kani

CBMC is a bounded model checker for C and C++ programs that explores
bounded execution paths with configurable safety checks and unwinding
assertions. AWS Kani provides bounded verification harnesses for Rust with
explicit unwind bounds and coverage properties.

- Borrow: verification harnesses written against real production C entry
  points; explicit unwinding bounds paired with `--unwinding-assertions` so a
  bound cannot silently truncate exploration; reachability properties such as
  `__CPROVER_cover` to prove harnesses are not vacuous; mutation testing of
  the verified source to prove harness sensitivity.
- Avoid: unbounded loops without unwinding assertions; harnesses that only
  prove trivially true assertions or unreachable branches; hiding memory-model
  abstractions or modeling assumptions inside a harness without recording them
  in the TCB ledger.
- Relevance: defines the Layer 1 harness contract for `runtime/*.c` and the
  `--unwinding-assertions` and `__CPROVER_cover` requirements.
- References: <https://github.com/diffblue/cbmc>,
  <https://www.cprover.org/cbmc/>,
  <https://github.com/model-checking/kani>.

### GenMC RC11/IMM And TruSt DPOR

GenMC is a stateless model checker for concurrent C/C++ programs that
enumerates executions under the RC11 and IMM weak memory models and uses
dynamic partial-order reduction, including the TruSt technique, to prune
redundant interleavings.

- Borrow: exhaustive exploration of weak-memory executions for lock-free data
  structures; explicit model selection (RC11 and IMM) instead of reasoning only
  under x86-64 TSO; bounded spin-loop exploration with explicit fairness and
  progress assumptions; linearizability, data-race-freedom, ABA-freedom, and
  use-after-free properties checked as assertions over all explored executions.
- Avoid: treating a bounded thread or step count as a complete proof; letting
  a spin loop be cut off silently; assuming that a test that passes under
  x86-64 TSO also passes under ARM64 or RISC-V reorderings.
- Relevance: defines Layer 2 model checking for the allocator free list,
  reference counting, panic spin lock, RFC 0063 atomics, futex, channels,
  select, and RFC 0064 work-stealing and cancellation.
- References: <https://github.com/MPI-SWS/genmc>,
  <https://plv.mpi-sws.org/rc11/>, <https://plv.mpi-sws.org/imm/>.

### Miri And Stacked/Tree Borrows

Miri is a Rust operational interpreter with aliasing models including Stacked
Borrows and the newer Tree Borrows model, which define when reference accesses
are permitted relative to retags and borrows.

- Borrow: an executable operational reference semantics that detects
  undefined behavior and aliasing violations; a tree-shaped borrow state
  tracking permissions through reference creation, reborrows, and accesses;
  differential testing of optimized code against the reference interpreter.
- Avoid: presenting an interpreter as a formal proof of all compiler paths;
  copying Rust's exact aliasing rules into ZOM where ZOM's ownership model
  differs; allowing the interpreter to share lowering code with the compiler
  under test, which would mask bugs.
- Relevance: inspires the Layer 3b operational MIR reference interpreter
  (independently implemented aliasing state) and the Layer 5 Core Calculus
  borrow model.
- References: <https://github.com/rust-lang/miri>,
  <https://plv.mpi-sws.org/rustbelt/stacked-borrows/>.

### TLA+ And Apalache, Quint, And Trace Validation

TLA+ is a specification language for state machines with model checkers such
as TLC and Apalache; Quint is a modern specification language with TLA+-based
semantics and tooling; trace validation checks that an implementation's
recorded event traces are accepted by a specification.

- Borrow: writing small explicit state machines for protocols before
  implementation acceptance; model-checking safety invariants and liveness
  under bounded configurations; replaying real runtime traces against the
  specification to detect drift; using Apalache's symbolic backends or Quint's
  simpler syntax as team-appropriate choices per spec.
- Avoid: specifications that become a parallel design that nobody maintains;
  checking a stale specification without trace validation; silently
  under-approximating unbounded channels or queues without documenting the
  bound.
- Relevance: defines Layer 4 protocol specs, the pre-`ACCEPTED` gate for
  concurrency, lifecycle, and module-initialization RFCs, and trace validation.
- References: <https://lamport.azurewebsites.net/tla/tla.html>,
  <https://github.com/informalsystems/apalache>,
  <https://github.com/informalsystems/quint>.

### RustBelt, Iris, And Aeneas

RustBelt uses the Iris separation logic framework to give a soundness proof
for Rust's ownership and borrowing semantics; Aeneas translates Rust programs
into a functional model in Lean 4 for verification.

- Borrow: separation-logic invariants for ownership, borrowing, and
  concurrency; explicit lifetime and aliasing obligations; functional
  semantics in Lean 4 with a small kernel and minimal axiom set; clear
  separation between the trusted kernel and generated definitions.
- Avoid: a full formalization of Rust or of a large production compiler when
  the same budget buys stronger practical coverage through translation
  validation and model checking; hiding axioms or host-language extensions.
- Relevance: informs the Layer 5 ZOM Core Calculus for Copy and Linear
  ownership, non-lexical loans, reverse drop, and the bridge to Layers 1-2.
- References: <https://plv.mpi-sws.org/rustbelt/>, <https://iris-project.org/>,
  <https://github.com/AeneasVerif/aeneas>.

### Cranelift VeriISLE

Cranelift uses ISLE rewrite rules for instruction selection, and VeriISLE is
an SMT-based verifier for ISLE instruction-selection rules, implemented in
Rust with `cvc5` and `Z3` solver backends and an ASLP ISA-semantics front end
in OCaml; it has no Lean component. The work covers lightweight, modular
WebAssembly-to-native instruction-selection verification and scaling the
verification to authoritative ISA semantics.

- Borrow: rule-level verification of lowering and instruction selection;
  encoding ISLE rules and ISA semantics into SMT queries discharged by `cvc5`
  or `Z3`; proving rewrite rules equivalent rather than proving an entire
  backend from scratch; incremental admission of verified rule sets with
  explicit coverage boundaries.
- Avoid: describing VeriISLE as a Lean-based verifier or assuming its SMT
  encoding proves unrelated lowering passes; requiring a full rewrite of the
  LLVM backend; assuming verified selection rules imply end-to-end correctness
  of the surrounding ABI and lowering pipeline.
- Relevance: informs Layer 3a's admitted lowering relation and rule-level
  verification obligations for MIR-to-LIR-to-LLVM translations; its SMT-based
  rule checking is complementary to Layer 5's Lean 4 core calculus.
- References:
  <https://github.com/bytecodealliance/wasmtime/tree/main/cranelift/isle/veri>;
  "Lightweight, Modular Verification for WebAssembly-to-Native Instruction
  Selection", ASPLOS 2024; "Scaling Instruction-Selection Verification against
  Authoritative ISA Semantics", OOPSLA 2025, DOI `10.1145/3764383`,
  <https://doi.org/10.1145/3764383>.

### Csmith, YARPGen, And Rustlantis

Csmith, YARPGen, and Rustlantis are random program generators used for
differential compiler testing. Rustlantis (ETH Zurich, OOPSLA 2024,
"Rustlantis: Randomized Differential Testing of the Rust Compiler") generates
undefined-behavior-free MIR programs with state tracking and decoy blocks and
differentially tests the Rust compiler across compilation settings.

- Borrow: type-directed and ownership-directed generation of valid
  undefined-behavior-free programs; state tracking and decoy blocks that
  exercise optimization-relevant control flow and memory state; differential
  execution across optimization levels and against an independent reference
  interpreter; deterministic seeds, automatic reduction, and a checked-in
  corpus of minimized findings.
- Avoid: relying on random generation alone without a structured oracle or
  coverage feedback; generating only shallow programs that never exercise
  edge-case ownership, drop, or panic paths; treating a timeout as a pass.
- Relevance: defines Layer 3b type/ownership-directed differential fuzzing and
  its regression corpus.
- References: <https://github.com/csmith-project/csmith>,
  <https://github.com/intel/yarpgen>,
  <https://github.com/cbeuw/rustlantis>; "Rustlantis: Randomized Differential
  Testing of the Rust Compiler", OOPSLA 2024.

## Guide-Level Explanation

A contributor sees two independent but connected verification tracks.

Track B (RFC 0067) answers: "Does this ZOM function satisfy its contracts and
refinement types?" A user writes contracts in ZOM source and receives
`proved`, `refuted`, or `unknown` verdicts, with Level 4 Lean 4 export or
backend equivalence available on demand. Its manifest,
`verify-manifest.json`, records source assumptions separately from TCB entries
such as solver, compiler, backend, runtime, operating system, hardware, and
optional Level 4 kernel identity.

Track A (this RFC) answers: "Are the implementation mechanisms below the user
program trustworthy, and which TCB entries are discharged?" A contributor who
edits the freestanding allocator runs the Layer 1 CBMC bundle; a contributor
who edits atomics, futex code, channels, or scheduler state runs the Layer 2
GenMC harnesses; a contributor who edits MIR, LIR, or LLVM lowering runs Layer
3 translation validation and differential fuzzing; a contributor proposing a
concurrency, lifecycle, or module-initialization RFC must pass Layer 4 model
checking before the RFC can move to `ACCEPTED`; a contributor changing core
ownership, borrowing, or drop semantics must evolve the Layer 5 Core Calculus
in the same change.

Staged landing is explicit. At the Stage 0 landing on `develop`,
`tests/formal/`, `docs/formal/`, `formal/lean/`, and the assurance manifest did
not exist, and no CMake target or CI job invoked CBMC, GenMC, Alive2,
TLA+/Apalache, Quint, or Lean 4. On current develop
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), the targeted RFC 0070
Layer 4 slice has landed: `docs/formal/specs/rfc-0070-module-initialization/`,
`tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, and
`.github/workflows/formal-verification.yml` (TLA+/TLC Tier 0 and Tier 1 jobs).
Layers 1-3, Layer 5, and the remaining Layer 4 RFC specifications, harnesses,
CMake targets, and CI jobs under `tests/formal/cbmc/`,
`tests/formal/genmc/`, `tests/formal/alive2/`, `tests/formal/differential/`,
`formal/lean/`, and the remaining `docs/formal/specs/` entries for RFC 0063,
RFC 0064, RFC 0007/0069, and RFC 0017 remain staged and unlanded. Each stage of
this RFC lands its harnesses, negative anti-vacuity mutation tests, toolchain
identity pinning, and CI tier wiring together; targeted Layer 4 specifications
may land early under the Stage 4 early-slicing rule to unblock an active RFC's
`ACCEPTED` gate without waiving Stages 1-3 or claiming broader Stage 4
completion. Until a stage lands, project guidance and task lists must describe
the capability as staged rather than present.

A change-triggered entry for the planned paths looks like this:

```text
tests/formal/cbmc/        Layer 1 CBMC runtime harnesses and mutation seeds
tests/formal/genmc/       Layer 2 GenMC RC11/IMM concurrency harnesses
tests/formal/alive2/      Layer 3a Alive2 and MIR-LIR-LLVM equivalence harnesses
tests/formal/differential/ Layer 3b operational MIR reference interpreter and fuzzing
tests/formal/assurance-manifest.json  unversioned assurance and TCB ledger
docs/formal/specs/        Layer 4 TLA+/Apalache or Quint specifications
formal/lean/              Layer 5 Lean 4 Core Calculus and certificate checks
```

Each path is proposed by this RFC and is created only when its stage lands, or
for a targeted Layer 4 protocol specification under the Stage 4 early-slicing
rule. File and directory names stay unversioned; stages and layers are recorded
in the assurance manifest and documentation, not as revision suffixes in
internal names.

## Reference-Level Design

### Dual-Track Unified Assurance Case

Track A and Track B share one assurance narrative but keep separate triggers,
artifacts, and verdicts. Track B produces per-obligation verdicts for user
code. Track A produces per-property evidence for implementation components.
The link between them is the TCB ledger: every Track A result names the Track B
`verify-manifest.json` TCB entry or TCB class it discharges, with exact tool
identity digests, bounds, and artifact digests.

```mermaid
flowchart TD
    subgraph TrackA["Track A - implementation assurance - RFC 0071"]
        L1["Layer 1: CBMC bounded runtime C"]
        L2["Layer 2: GenMC RC11 and IMM concurrency"]
        L3A["Layer 3a: Alive2 and MIR-LIR-LLVM contract"]
        L3B["Layer 3b: MIR reference interpreter and differential fuzzing"]
        L4["Layer 4: TLA+ Apalache or Quint protocol specs and trace validation"]
        L5["Layer 5: Lean 4 ZOM Core Calculus and Alethe/Carcara certificates"]
        AM["Unversioned assurance manifest and TCB ledger"]
    end
    subgraph TrackB["Track B - user program assurance - RFC 0067"]
        CVI["CanonicalVerificationInput and canonical VCs"]
        BIND["ErasedMirRevisionId and VerificationArtifactBinding"]
        VM["verify-manifest.json source assumptions and TCB entries"]
        L4B["Level 4 Lean 4 kernel export and backend equivalence"]
    end
    L1 --> RT["Runtime and allocator TCB entry"]
    L1 --> PANIC["Panic and ABI TCB entry"]
    L2 --> MEM["Memory-model and concurrency TCB entry"]
    L2 --> RT
    L3A --> BE["Backend-equivalence TCB entry"]
    L3A --> L4B
    L3A --> BIND
    L3B --> L3A
    L3B --> SEM["Sequential MIR semantics TCB entry"]
    L4 --> PROTO["Protocol, scheduler, and query-cache TCB entry"]
    L4 --> MEM
    L5 --> KERNEL["Pinned Lean 4 kernel TCB entry"]
    L5 --> SEM
    CVI --> BIND
    BIND --> L4B
    VM --> AM
    RT --> AM
    PANIC --> AM
    MEM --> AM
    BE --> AM
    SEM --> AM
    PROTO --> AM
    KERNEL --> AM
```

The assurance manifest is deterministic, canonical, unversioned JSON. Its one
canonical path is `tests/formal/assurance-manifest.json`, which is created when
its first harness or specification lands (contract defined in Stage 0
implementation; on current develop
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` it landed with the targeted RFC 0070
Layer 4 slice in PR #117); it is not mirrored at another path. It
contains no numeric version fields and no internal version suffixes. For each
harness or specification it records:

- layer, component, and owned source paths (for example
  `runtime/freestanding-alloc.c`);
- verification tool name and pinned tool identity digest;
- model bounds: CBMC unwinding depth and assumed object sizes, GenMC model
  (`rc11` or `imm`), thread count, step or spin bound, TLA+/Apalache or Quint
  configuration bounds, Lean 4 kernel identity digest;
- exact source revision identity and, for Layer 3a, the bound RFC 0067
  `ErasedMirRevisionId`, `CoverageDigest`, `pre_erasure_vc_input_digest`, and
  `artifact_binding_digest`;
- property verdict (`proved` within declared bounds, `refuted`, or `unknown`),
  reachability and cover evidence, and seeded mutation score;
- TCB entries or TCB classes discharged and corresponding
  `verify-manifest.json` `trusted_computing_base` identities where a Track B
  manifest records them.

A verdict marked `proved` is always bounded or model-relative and carries its
bounds and TCB. A missing toolchain, mismatched tool digest, skipped harness,
missing cover evidence, or mutation score below threshold is a failing gate,
never a silent pass. The manifest is compared across runs for determinism.

### Layer 1: CBMC Bounded Verification Of The C Runtime

Layer 1 lands under `tests/formal/cbmc/`. Each harness compiles the real
runtime source with CBMC stubs only at the declared TCB boundary (syscall
stubs, `mmap`/`munmap`, futex operations, and inline-assembly compare-exchange
contracts). Stubs have explicit `requires`/`ensures` contracts and stated
assumptions. Every harness runs with `--unwinding-assertions` and the full
safety property set (bounds, pointer safety, signed and unsigned overflow,
conversions, shifts, and division by zero). Every harness includes at least
one `__CPROVER_cover` property per non-trivial path and a seeded mutation
suite that mutates the production source and requires the harness to fail.

Required coverage:

- `runtime/freestanding-alloc.c`.
  - Prove the 128-bit CAS head contract: `ZomFreeHead` with aligned 16-byte
    pointer and tag, `zomCompareExchangeHead` mutually exclusive update, and
    tag increment making ABA impossible for a reused block in `zomPopBlock`
    and `zomPushBlock`.
  - Prove size-class arithmetic: 16-byte alignment, `kMaxSizeClass = 4096`,
    `kSizeClassCount = 256`, rounding in `zomRoundUpBlockSize`, and class
    index range for every admitted size.
  - Prove large allocation and refill mapping: `zomRefillClass` chunk
    (64 KiB) carving, `zomMapPages` length and failure abort, `mmap` length
    multiple of 4 KiB page arithmetic, `zomAllocateSmall` re-check under
    `zomRefillLock`, and the Linux futex refill lock state word.
  - Prove size-overflow and out-of-memory aborts in `zomRoundUpBlockSize`,
    `zomRoundUpPage`, and `__zom_alloc` never return null and never wrap.
  - Prove `__zom_free` pointer, size, alignment, sentinel, and page-alignment
    validation and abort paths (`zomAbortInvalidFree`) are reachable and sound
    within the modeled allocator pool.
  - Cover: non-empty small-class pop, refill path, large `mmap` path, zero-size
    sentinel, both overflow aborts, and invalid-free abort.
- `runtime/refcount.h`.
  - Prove `zomRefCountInit` rejects zero and stores nonzero counts.
  - Prove `zomRefCountRetain` aborts at `UINT64_MAX` and at zero, increments
    without loss within modeled concurrency abstraction, and never resurrects
    a zero count.
  - Prove `zomRefCountRelease` aborts at zero underflow, returns final
    decrement only when the count reaches zero, executes the acquire fence
    after the release compare-and-swap, and orders payload destruction after
    the final decrement in `zomRefCountReleaseAndFree`.
  - Cover: retain path, non-final release, final release, overflow abort,
    zero-count retain abort, and underflow abort.
- `runtime/panic.c` and `runtime/panic.h`.
  - Prove bounded formatting: `formatPanic` writes at most
    `kPanicBufferSize = 8192` bytes with one reserved newline, file output
    bounded by `kPanicFileOutputLimit = 1024`, detail input scanned up to
    `kPanicDetailInputLimit = 4096`, and detail output bounded by
    `kMaxDetailOutputBytes = 7104`.
  - Prove UTF-8 truncation integrity in `utf8ScalarLength` and
    `appendEscaped`: no partial multi-byte scalar, no read past the input
    limit or NUL terminator, CR and LF expanded atomically to two bytes, and
    malformed or truncated input stops cleanly.
  - Prove `appendUnsigned`, `appendLiteral`, and `kPanicKindTokens` indexing
    stay in range for every `ZomPanicKind` and for out-of-range kinds mapped
    to `ZOM_PANIC_RUNTIME`.
  - Prove the panic spin lock (`gPanicLock`, `panicLockAcquire`) is acquired
    once and intentionally never released; model concurrent panic calls as
    serialization through the lock followed by termination with
    `kPanicExitStatus = 101`. Document reentrant panic on the same thread as a
    declared non-goal of the lock design (non-reentrant and not
    async-signal-safe by contract).
  - Cover: normal record, maximum detail truncation at the 7,104-byte cap,
    file-name truncation at 1,024 bytes, CR/LF escaping, malformed UTF-8 stop,
    null `ZomPanicInfo` fallback, and null message fallback.
- `runtime/alloc.c` and `runtime/alloc.h`.
  - Prove alignment validation in `checkedAlignment` (zero and non-power-of-two
    rejection), size overflow rejection in `checkedSize` and
    `checkedTotalSize`, and address overflow rejection in
    `alignedUserAddress`.
  - Prove raw-task rejection: on Linux x86-64 and AArch64 targets,
    `ensureHostedThread` queries `zomTaskCurrentThreadIsRaw` and calls
    `zomTaskRejectRawAllocation` before any host allocation or free call.
  - Prove sentinel handling in `zeroSizeSentinel`, `isSentinelShape`, and
    `checkLivePointer`, header layout validation in `readValidatedHeader`
    (`ZOM_ALLOC_HEADER_MAGIC`, base, size, alignment, and derived address),
    and no-leak/no-double-free behavior for `__zom_heap_alloc`,
    `__zom_heap_alloc_zeroed`, `__zom_heap_realloc`, and `__zom_heap_dealloc`
    under the modeled `malloc`/`free` pair.
  - Cover: zero-size sentinel, nonzero allocation, realloc growth and shrink,
    realloc to zero, dealloc null/sentinel, wrong alignment, wrong header
    magic, wrong size, and raw-task rejection.
- `runtime/entry.c` and `runtime/process.c`.
  - Model `main` in `runtime/entry.c` as forwarding `argc`, `argv`, `envp` to
    the platform entry alias (`zom.module_init` on Linux, `_zom.module_init`
    on Darwin) and passing the return status to `__zom_runtime_exit`.
  - Model `__zom_runtime_exit` in `runtime/process.c` as non-returning after
    coverage flush (`ZOM_FLUSH_HOST_COVERAGE`) and host `exit(status)`, and
    prove status propagation without modification.
- `runtime/task/*` and `runtime/syscall/syscall.h`.
  - Model `runtime/task/task-linux.c` TCB layout assertions (`childTid` at
    offset 0, `result` at offset 8, `rawRecord` at offset 32, 16-byte aligned
    TCB), `kTaskMappingSize = 256 * 1024`, guard geometry, `rawTaskRegister`
    and `rawTaskUnregister` list integrity under the raw-task spin lock, and
    `__zom_task_spawn`/`__zom_task_join` handle, TID, futex wait, result read,
    and unmap sequencing with syscall stubs.
  - Model `runtime/task/trampoline-linux.S` child path as an architectural
    stub contract: entry thunk and argument frame layout, `zomRunRawTask`
    call, result write at byte 8 before exit clears TID, and no return in the
    child.
  - Model `runtime/task/task-darwin.c` spawn/join handle and result transfer
    under the pthread boundary contract.
  - Cover: register/unregister found and not-found cases, TID wait wake path,
    spawn mapping failure abort, spawn protect failure unmap and abort, join
    failure abort, and raw-task allocation rejection from a registered raw
    task.

Harness result semantics: CBMC exit status other than zero, any unwinding
assertion failure, any falsified property, any unsatisfied `__CPROVER_cover`
reachability obligation, or any surviving seeded mutant fails the gate.

### Layer 2: GenMC Weak-Memory Concurrency Verification

Layer 2 lands under `tests/formal/genmc/`. Each harness compiles the runtime
C source or a closed C model of the protocol primitive under test, with futex
calls mapped to GenMC synchronization primitives where a model needs blocking
semantics. Every harness runs under both RC11 and IMM model configurations so
that reorderings permitted on ARM64 and RISC-V, but hidden under x86-64 TSO,
are exposed. The harness declares thread count, step or spin bound, model, and
fairness assumptions in its header comment and in the assurance manifest.

Required coverage:

- Freelist compare-and-swap in `runtime/freestanding-alloc.c`: `zomPopBlock`
  and `zomPushBlock` with `zomCompareExchangeHead` on the 128-bit tagged head;
  concurrent pop/pop, push/push, pop/push; no double allocation of one block,
  no lost block, no ABA due to the tag, and no use-after-free after reuse.
- Reference-count acquire/release barrier in `runtime/refcount.h`:
  concurrent `zomRefCountRetain` and `zomRefCountRelease`; final release
  acquire fence orders payload reads and destruction after all prior writes;
  no premature free, no use-after-free, no underflow or overflow without the
  defined abort.
- Panic spin lock in `runtime/panic.c`: `panicLockAcquire` on `gPanicLock`;
  concurrent panic entry observes only one thread writing the record, and the
  winner terminates with exit code 101 while losers spin without observing a
  partially written shared state; the model treats termination as an external
  event and does not claim lock release.
- RFC 0063 primitives: `Atomic*` family operations with `MemoryOrdering`
  (`Relaxed`, `Acquire`, `Release`, `AcqRel`, `SeqCst`), compatibility checks,
  lowering of `AtomicCompareExchange` and `Fence`, futex parking contract
  (`__zom_futex_wait`, `__zom_futex_wait_until`, `__zom_futex_wake`), channel
  ring buffer with two futex generation words, closed-channel send/receive
  behavior, and `select` arm fairness and wakeup correctness.
- RFC 0064 primitives: work-stealing deque owner and stealer operations,
  steal-half and global injector interactions, per-worker MPSC inbox draining
  into the owner-only end, `CancellationToken` release-store flag and
  acquire-load observation at suspension points, waker lifetime and
  cancel/drop race, and structured scope sibling cancellation and join.

Verification rules:

- Weak-memory reorderings: every concurrency claim is checked under RC11 and
  IMM, not only x86-64 TSO. Architecture-specific tests compile and run for
  x86-64 and AArch64 targets where infrastructure is available; the weak-memory
  model check is the primary evidence and is architecture-independent within
  the stated model.
- Sound spin-loop bounding: a spin loop is bounded only with explicit progress
  assumptions and an assertion or reachability check that the awaited state is
  eventually observed under the stated scheduler model. If exploration hits a
  configured bound or timeout, the harness reports `unknown`, which fails the
  gate unless the bound is proven unreachable in the model and recorded. A
  silent truncation is a review blocker.
- Properties: data-race freedom for shared accesses, absence of ABA and
  use-after-free in the freelist and reference count, linearizability of
  alloc/free, refcount, spin lock, channel send/receive, and deque push/steal/
  pop operations with linearization points stated in the harness, and
  cancellation safety (no waker or frame use after drop).
- Anti-vacuity: each harness includes reachability assertions for contested
  interleavings and a seeded mutation suite that breaks a fence, CAS tag,
  wake order, or cancellation state transition and requires a failing result.

### Layer 3: Translation Validation And Semantic Differential Oracle

Layer 3 has two parts: Layer 3a in `tests/formal/alive2/` and Layer 3b in
`tests/formal/differential/`.

#### Layer 3a: Alive2 And The MIR-To-LIR-To-LLVM Contract

Layer 3a satisfies RFC 0067's backend-equivalence follow-up criteria for the
admitted x86-64 and AArch64 object-emission slice:

- (a) admitted relation and target profile: define the admitted MIR-to-LIR and
  LIR-to-LLVM translation relation for the sequential, scalar, aggregate,
  branch, and direct-call shapes already admitted by the production pipeline
  (`compiler/mir/**`, `compiler/lir/mir-to-lir.cc`, `compiler/lir/verify/`,
  `compiler/backend/llvm/llvm-translator.cc`), with explicit exclusions
  (dynamic arrays, closures beyond current lowering, generics or dyn shapes
  outside admitted lowering, concurrency, unsafe or FFI beyond admitted
  shapes, floats outside the admitted model, and any unverified call). An
  excluded shape is rejected or reported `ZOM5802 BackendEquivalenceUnsupported`
  and never silently omitted.
- (b) independent mismatch checker: an independent checker compares emitted
  LLVM IR and the admitted relation against the reference semantics and
  rejects seeded mismatches. The checker must not reuse the compiler's own
  translator or LIR verifier implementation to decide equivalence.
- (c) artifact association: every equivalence artifact records the exact
  RFC 0067 `ErasedMirRevisionId`, `CoverageDigest`, canonical VC digest,
  `CanonicalVerificationInput` digest (`pre_erasure_vc_input_digest`), and
  `VerificationArtifactBinding` digest (`artifact_binding_digest`), plus
  obligation-site identifiers and `spec_fingerprint`. Verification consumes
  retained RFC 0067 records and never reconstructs them from erased MIR.
- (d) manifest recording: results are recorded in `verify-manifest.json` with
  fixed tool identities (`trusted_computing_base` entries for Alive2, the LLVM
  toolchain, and the checker), target profile, admitted slice digest, and
  checked function identities.

Alive2 checks:

- For each admitted emitted function, compare LLVM IR generated at `-O0`
  against the same module at `-O2` for refinement and zero `undef`, `poison`,
  or undefined behavior in the admitted fragment, for x86-64 and AArch64
  target triples.
- Report unsupported IR shapes as unsupported rather than valid; any
  counterexample or unsupported claimed function fails closed.
- Bind Alive2 output by digest to the source revision, the emitted LLVM IR
  digest, and the RFC 0067 artifact binding records for the same function.
- Seeded mismatch tests deliberately mutate LLVM IR or the admitted mapping
  (wrong integer width, missing sign extension, wrong alignment attribute,
  wrong poison-generating operation) and require the checker to fail.
- Mismatches project through RFC 0067 (`BackendEquivalenceMismatch` incident
  on a claimed slice; `ZOM5802 BackendEquivalenceUnsupported` for unadmitted
  shapes) and never upgrade an obligation outside the admitted fragment.

#### Layer 3b: Operational MIR Reference Interpreter And Differential Fuzzing

Layer 3b closes RFC 0053's explicitly excluded behavioral gap without
turning RFC 0053 into an equivalence proof. It lands under
`tests/formal/differential/` and prepares staged differential harnesses that
reuse existing `tests/fuzzing/` corpus conventions without claiming its
frontend fuzzers are semantic oracles.

The operational MIR reference interpreter is independently implemented from
Built MIR and ownership artifacts. It models:

- Tree-Borrows-inspired aliasing state: per-allocation borrow tags forming a
  tree, access permissions adjusted on reference creation, reborrow, and
  access, and a violation that reports undefined behavior rather than
  continuing silently. The model documents how ZOM's ownership rules map to
  the tag tree and does not claim Rust's Tree Borrows rules apply unchanged.
- Reverse drop cleanup from RFC 0069: deterministic reverse canonical field
  and element order, active-variant and active-tag guards, owned `dyn` drop
  thunks and vtable drop slots, dynamic drop actions, and no cleanup in the
  abort panic path.
- RFC 0046 panic behavior: `__zom_panic` and `__zom_abort_panic` terminate
  with exit code 101, write one bounded single-line record, and perform no
  unwinding or user cleanup.
- RFC 0006 and RFC 0046 error edges: error-union return carriers, `?!` early
  return with cleanup, and `!!` forced-unwrap panic edge.
- LIR structural admission remains the responsibility of
  `compiler/lir/verify/lir-verifier.cc`; the reference interpreter consumes
  only MIR that has passed the production verification stages and never
  substitutes for structural verification.

Type- and ownership-directed differential fuzzing generates valid ZOM
programs and MIR shapes from checked facts, ownership events, and error-union
roles, biased toward moves, borrows, reborrows, drops, active-tag changes,
panic edges, and arithmetic boundaries. It runs a three-way differential
oracle: operational MIR reference interpreter versus native execution at
`-O0`, and `-O0` versus `-O2` native output, plus Layer 3a Alive2 for admitted
lowering. Findings are minimized, deterministically seeded, and added to a
checked-in corpus with a fixed seed and reproduction command. Timeouts and
unsupported shapes report `unknown` and fail the gate rather than pass.

### Layer 4: Protocol State Machine Model Checking And Trace Validation

Layer 4 lands under `docs/formal/specs/` using TLA+/Apalache or Quint per
specification, selected in the Stage 4 spike and recorded in the assurance
manifest. Every concurrency, lifecycle, memory-model, or module-initialization
RFC must pass its protocol model check before moving to `ACCEPTED`.

Under the owner-approved Stage 4 early-slicing rule, a targeted Layer 4
protocol specification may land ahead of Stages 1-3 to unblock an active RFC's
`ACCEPTED` gate, without waiving Stages 1-3 requirements or claiming broader
Stage 4 completion. On current develop
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), the targeted RFC 0070
module-initialization specification, trace harness, assurance manifest, and CI
Tier 0 and Tier 1 jobs have landed under the early-slicing rule.

Required specifications:

- RFC 0070 (now `ACCEPTED` as of 2026-12-27; targeted Stage A golden-protocol
  specification, harness, assurance manifest, and CI Tier 0 and Tier 1 jobs
  landed in PR #117 on `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` under
  `docs/formal/specs/rfc-0070-module-initialization/`, `tests/formal/rfc-0070/`,
  `tests/formal/assurance-manifest.json`, and
  `.github/workflows/formal-verification.yml`, and strengthened in
  `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`): model multi-module
  initialization dependency DAG, deterministic initialization order, cycle
  rejection, re-entrancy or partial-initialization visibility, and the
  transition to panic-101 on initialization failure. The model gated RFC 0070's
  acceptance and must be revisited if that contract changes; its Stage B
  live-implementation trace replay remains a mandatory Milestone 3 gate until
  RFC 0070 Milestone 3.
- RFC 0063: channel ring buffer producers and consumers, two futex generation
  words, blocking and closed-channel behavior, `select` arm readiness and
  fairness, and `MemoryOrdering` happens-before relations at the model level.
- RFC 0064: work-stealing scheduler with per-worker deques, steal-half,
  global injector, MPSC inbox, task migration and suspension, `Cancellation`
  token propagate/cancel/join transitions, and scope failure semantics.
- RFC 0007 and RFC 0069: non-lexical loan, move, and drop state machine, loan
  conflicts, reference provenance, reverse drop order, active enum tag
  cleanup, and panic-101 abort without cleanup.
- RFC 0017: query database red-green validation state machine, memo hit/miss,
  dependency invalidation, semantic backdating, single-flight concurrency, and
  cancellation safety.

Trace validation: the specification is checked alone for safety and stated
liveness properties under bounded configurations. Layer 4 trace validation has
two stages. Stage A (pre-implementation `ACCEPTED` design gate) permits
replaying committed golden-protocol traces (`evidence_class: "golden-protocol"`)
against the specification transitions alongside the checked specification,
bounded exhaustive model checking, anti-vacuity cover or reachability checks,
seeded protocol and trace mutation negatives, and a pinned NDJSON trace schema,
only when `live_implementation_trace: "not-emitted-before-acceptance"` is
explicitly recorded in `tests/formal/assurance-manifest.json`; unit, lit,
native, or log-matching tests never substitute for this evidence and no stage is
silently skipped. Stage B (owning implementation milestone gate) requires the
implementation to emit test-only runtime or compiler event traces conforming to
the pinned schema and pass live trace replay
(`evidence_class: "live-implementation"`) before the owning implementation
milestone closes, retiring the deferred gap. A specification that no scheduled
harness exercises, or a trace format not emitted by the implementation once its
Stage B gate applies, is an explicit gap recorded in the assurance manifest
rather than implied coverage.

### Layer 5: Lean 4 Core Calculus And Proof Certificates

Layer 5 lands under `formal/lean/` and is the deepest, conditional stage.
It formalizes a ZOM Core Calculus rather than all of the compiler, sharing the
pinned Lean 4 kernel identity, minimal import whitelist, and axiom whitelist
with RFC 0067 Level 4:

- Kernel and axioms: the pinned Lean 4 toolchain identity digest and kernel
  identity are shared with `level4.identity_digest` and recorded in the
  assurance manifest. Imports are limited to the admitted Lean core `Init`
  modules used by the fixed support library and the generated support
  library. The only permitted axioms are the standard kernel axioms declared
  by the pinned toolchain (`propext`, `Quot.sound`, and `Classical.choice`
  when the pinned kernel exposes it). Any other axiom, `sorry`, `admit`,
  `unsafe`, `implemented_by`, or `extern` is rejected. A mismatched toolchain
  identity fails closed with the same discipline as RFC 0067
  `ZOM5804 ProofToolchainIdentityMismatch`.
- Core model: Copy and Linear ownership and consumption, moves, non-lexical
  loan and region constraints, reborrows, shared and mutable aliasing,
  reverse-order drop glue with active tags and vtable drop thunks, error-union
  `raises` returns, `?!` early-return cleanup, and `!!` panic-101 abort.
  Dual-exit functions model the success path and the abort path distinctly,
  with no cleanup on the abort edge.
- Soundness obligations bridged to Layers 1 and 2: the calculus states
  ownership and aliasing invariants corresponding to runtime reference-count
  and allocator preconditions, drop-order invariants corresponding to RFC 0069
  glue, error-return invariants corresponding to the runtime ABI, and memory
  ordering or cancellation obligations corresponding to RFC 0063 and RFC 0064
  state transitions. Layers 1 and 2 supply the concrete implementation
  evidence; Layer 5 states which abstract obligations those harnesses
  discharge and which remain assumptions in the manifest.
- Rule-level translation obligations for the admitted lowering fragment:
  Core Calculus expression and statement semantics compose with the Layer 3a
  MIR-to-LIR-to-LLVM relation through stated preservation obligations.
- Checkable SMT proof certificates: where an SMT solver used with RFC 0067
  produces an Alethe proof log, a pinned Carcara checker verifies the
  certificate. A verified certificate is recorded with
  `certificate_status: "checked"` and may authorize bounds-check elimination
  under RFC 0067's rule; an unverified or absent certificate remains a
  trusted-solver TCB entry with `certificate_status: "unchecked"` and never
  authorizes bounds elimination. Certificate records include the VC digest,
  exported theorem or proof goal digest, axiom and import list, and tool
  identity, with mismatches rejected.

Layer 5 is not a prerequisite for Levels 0-3 compilation or for Layers 1-4.
If the Stage 5 ROI gate fails, Layer 5 stops after its feasibility spike and
the assurance manifest keeps the remaining compiler and ownership obligations
as explicit TCB entries.

### Change-Triggered Verification Matrix

The minimum formal evidence for a change is selected from the affected
surface. A change spanning multiple triggers runs the union of their evidence.

| Change trigger | Required Track A evidence | Owning layer |
|---|---|---|
| Any change under `runtime/**` | Layer 1 CBMC bundle for every changed runtime C unit and its direct contract peers | Layer 1 |
| Change to atomics, `MemoryOrdering`, futex, channels, `select`, scheduler, task lifecycle, or cancellation | Layer 2 GenMC harnesses under RC11 and IMM plus Layer 4 protocol model check when a protocol state transition changes | Layers 2 and 4 |
| Change to MIR, LIR, or LLVM lowering, or to admitted target or ABI lowering | Layer 3a Alive2 `-O0`/`-O2` checks and admitted-relation mismatch checks; Layer 3b differential oracle for admitted shapes | Layer 3 |
| Concurrency, lifecycle, memory-model, or module-initialization RFC before `ACCEPTED` | Layer 4 TLA+/Apalache or Quint model check and trace validation plan | Layer 4 |
| Core ownership, borrowing, linear consumption, or drop semantics change | Layer 5 Core Calculus update and obligation impact review | Layer 5 |
| Change to compiler-side panic rendering or panic-101 ABI | Layer 1 panic harness and Layer 4 panic-101 state transitions | Layers 1 and 4 |
| Phase J core library or base container work | Track B RFC 0067 native contracts at Level 1 and Level 2 plus contract lock; Track A Layer 5 only when language semantics change | Track B with Track A Layer 5 |
| Change to `codecov.yml`, CI coverage upload, or verification gates | Assurance manifest and coverage gate contract validation; no claim of unlanded tool execution | Operational |

### Local, CI Tier 0, And CI Tier 1 Execution Model

- Local: a contributor runs the same harness entry point for triggered layers
  before requesting review. Local runs produce the same canonical output as CI
  so results are comparable by digest. Local runs do not create permanent
  artifacts inside the source tree.
- CI Tier 0 (pull request, required, target 5-10 minutes total): lightweight
  proof bundles for changed layers, including Layer 1 CBMC for changed runtime
  units, Layer 2 bounded GenMC harnesses for changed concurrency primitives,
  and key Alive2 sampling for changed lowering shapes. Tier 0 runs
  anti-vacuity cover checks and mutation seeds for touched harnesses. It never
  reports a skipped harness as success.
- CI Tier 1 (post-merge and nightly): deeper bounds for Layer 1 and Layer 2,
  full Layer 3a Alive2 runs over every admitted emitted shape for x86-64 and
  AArch64, Layer 3b type/ownership-directed differential fuzzing for a fixed
  time and seed budget, full Layer 4 TLA+/Apalache or Quint and trace
  validation, and Layer 5 Lean 4 kernel and certificate checks once their
  stages land.

RFC 0070's targeted Layer 4 Tier 0 and Tier 1 jobs have landed and run on
`develop` in `.github/workflows/formal-verification.yml` (PR #117,
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee`). Tier 0 and Tier 1 jobs for
Layers 1-3, Layer 5, and the remaining Layer 4 RFC specifications remain staged
and exist on `develop` only after their owning stages land; until then, under
the Stage 4 early-slicing rule, this section is a contract for those owning
stages rather than a description of active CI.

### Review Red Lines

Every formal verification harness, specification, or claim is reviewed against
four red lines. A violation blocks review regardless of whether the harness
technically passes.

1. Anti-vacuity and mutation: every harness has explicit cover or
   reachability properties proving that its meaningful paths and error branches
   are reachable, and a seeded mutation suite proving that a defect in the
   verified source makes the harness fail. A harness with no reachability or
   mutation evidence is not verification.
2. Explicit TCB and bounds: every harness, spec, and proof states its bounds
   (CBMC unwinding and object assumptions, GenMC model, thread count, spin or
   step bound, TLA+/Quint configuration, Lean kernel identity), its modeled
   stubs, and its tool identity digest. An unbounded claim, hidden assumption,
   or unstated stub boundary is rejected.
3. Fail-closed and zero silent skip: missing tools, tool identity mismatch,
   unsupported shape, bound exhaustion, or timeout must fail the gate or
   report `unknown` with a nonzero status. A harness that silently skips,
   treats timeout as pass, or falls back to testing a stub is rejected.
4. No substitution: unit tests, sanitizer runs, lit expectations, and log
   regular expressions are not formal verification evidence. A claim of Layer
   1 through Layer 5 evidence must point to the harness, spec, certificate, or
   machine-checked proof artifact and its manifest entry.

## Repository Impact

| Area | Paths | Owner |
|---|---|---|
| RFC and decision record | `docs/rfc/`, `.codex/skills/rfc/**` | `rfc` |
| MIR, LIR, LLVM translation validation | `compiler/mir/**`, `compiler/lir/**`, `compiler/backend/**`, `compiler/target/**` | `ir-backend` |
| Runtime C, memory model, and ownership analysis | `runtime/**` (excluding `runtime/**/task*`), `compiler/ownership/**`, `libraries/zc/**` | `runtime-memory` |
| Task and concurrency primitives | `runtime/task/**`, `docs/spec/chapters/15-concurrency.md` | `concurrency` |
| Formal harnesses, specs, assurance manifest, CI, and coverage | `tests/formal/**`, `docs/formal/**`, `formal/lean/**`, `tests/unittests/**`, `tests/README.md`, `.github/workflows/**`, `codecov.yml` | `verification` |
| Agent guidance and routing | `.codex/rules/**`, `.codex/subagents/**`, `AGENTS.md` | `task-router` |
| Design and planning docs | `docs/design/remaining-work-task-list.md`, `docs/design/**` | `spec-audit` |

The owners above are review owners for this RFC; `.codex/subagents/manifest.yaml`
remains the single owner register. Stage 0 (commit cf3778d8) registered the
formal-verification ownership globs. Currently registered manifest `owns`
globs that cover this work are:

- `rfc`: `docs/rfc/**`, `.codex/skills/rfc/**`.
- `verification`: `tests/**` (which covers `tests/formal/**`,
  `tests/formal/assurance-manifest.json`, and `tests/README.md`),
  `.github/workflows/**`, `docs/formal/**`, `formal/lean/**`, and
  `codecov.yml`.
- `task-router`: `.codex/subagents/**`, `AGENTS.md`, and `.codex/rules/**`.
- `ir-backend`: `compiler/mir/**`, `compiler/lir/**`, `compiler/backend/**`,
  `compiler/target/**`.
- `runtime-memory`: `runtime/**` (excluding the task globs), `compiler/ownership/**`,
  `libraries/zc/**`.
- `concurrency`: `runtime/**/task*`, `docs/spec/chapters/15-concurrency.md`.
- `spec-audit`: `docs/design/**` (except `docs/design/tooling/**`).

`tests/formal/**` does not require a new `manifest.yaml` glob because the
registered `tests/**` glob under `verification` already covers it. On current
develop `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), the targeted RFC
0070 Layer 4 slice has landed under `docs/formal/specs/rfc-0070-module-initialization/`,
`tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, and
`.github/workflows/formal-verification.yml`. Layers 1-3, Layer 5, and the
remaining Layer 4 specifications, harnesses, CMake targets, and CI Tier 0 and
Tier 1 jobs under `tests/formal/cbmc/`, `tests/formal/genmc/`,
`tests/formal/alive2/`, `tests/formal/differential/`, `formal/lean/`, and the
remaining `docs/formal/specs/` entries remain staged and unlanded; do not claim
they exist yet. This RFC remains in `DRAFT` status.

## Security And Safety Impact

Track A directly strengthens memory safety and concurrency safety. Layer 1
checks bounds, overflow, alignment, pointer layout validation, UTF-8 truncation,
and abort paths in the C runtime that is linked into every hosted executable
and the freestanding allocator used by the concurrency runtime. Layer 2
checks weak-memory synchronization for allocator free lists, reference
counts, panic locking, atomics, futexes, channels, and scheduler primitives,
where defects manifest as use-after-free, ABA, data races, or lost wakeups.
Layer 3 checks lowering preservation and independently executes MIR semantics
including drop order and panic-101 abort behavior, reducing the risk of
miscompiled cleanup or error paths. Layer 4 checks protocol invariants before
acceptance, reducing design-level deadlocks, stale-state exposure, and query
cache coherence defects. Layer 5 machine-checks core ownership and borrow
invariants and validates certifiable SMT proof logs.

Verification toolchain supply is a security boundary. External tools are
pinned by identity digest and invoked behind fail-closed adapters. A missing
or mismatched toolchain fails verification rather than downgrading a verdict.
Proof certificates are checked independently and recorded with their identity,
imports, and axioms. The assurance manifest is deterministic, canonical, and
unversioned so reviewers can diff TCB changes.

The proposal does not weaken any existing diagnostic or fail-closed behavior.
It adds no runtime code path for Level 0-3 ordinary compilation and does not
change executable semantics. The main residual risk is not a new runtime
vulnerability but misplaced confidence if a harness is vacuous, bounded
silently, or skipped; the four review red lines and assurance manifest
mitigate that risk.

## Drawbacks And Risks

- Toolchain and maintenance cost. CBMC, GenMC, Alive2, TLA+/Apalache, Quint,
  Lean 4, and Carcara are substantial external dependencies with their own
  release cadence and learning curve. Staged ROI gates allow stopping after
  any layer without leaving a compatibility shim or half-integrated path.
- Proof drift. Runtime and lowering evolve; harnesses and specifications can
  go stale if not triggered by the change matrix. The change-triggered matrix,
  trace validation, mutation tests, and trace-to-source ownership keep drift
  loud. A stale harness fails rather than silently passing.
- Bounded results are not unbounded proofs. CBMC and GenMC results hold within
  declared sizes, thread counts, and step bounds. The assurance manifest
  records those bounds explicitly; bounded claims must not be reported as
  unconditional proofs.
- Verification overreach. Attempting full compiler mechanization or RustBelt
  scale proof for every subsystem would exceed the project's budget and slow
  evolution. Layer 5 is limited to a core calculus, and Layers 1-3 provide
  practical implementation coverage.
- CI latency and resource use. Deeper checks can consume many CPU hours.
  Tier 0 is budgeted at 5-10 minutes for changed layers; deep runs move to
  Tier 1 post-merge and nightly.
- Duplicate verification stacks. Track A must not duplicate Track B contract
  semantics or create a second diagnostic partition. It shares RFC 0067's
  manifest, kernel identity, and TCB ledger, and projects failures through
  existing incident and diagnostic rails.
- False confidence from vacuous harnesses. A harness that proves an
  unreachable branch or ignores the production function is worse than no
  harness. Cover properties, seeded mutation, and red-line review address
  this directly.
- RFC 0070 dependency. RFC 0070 is now `ACCEPTED` (2026-12-27) on `develop`
  (`docs/rfc/README.md:141`), and its targeted Layer 4 Stage A golden-protocol
  specification slice landed in `59bcf422ccb0fbb19d5c51ef379131d1187b40ee`
  (PR #117) and was strengthened in
  `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`. Layer 4's initialization
  specification depends on RFC 0070's contract; as RFC 0070 proceeds through
  Milestones 1-4 and its Stage B live-implementation trace replay gate, the
  specification and its acceptance gate must be updated in the same review
  cycle if that contract changes, and the normative wording must remain
  consistent. RFC 0071 remains in `DRAFT` status and continues not to list
  RFC 0070 in its `requires`, index entry, or metadata.

## Alternatives Considered

- Extend RFC 0053's LIR structural verifier into a behavioral equivalence
  proof. Rejected: RFC 0053 intentionally owns structural verification and
  emission-boundary failure projection. Mixing behavioral semantics into the
  structural verifier would blur its failure contract and make verifier
  changes contend with translation validation. This RFC keeps RFC 0053
  unchanged and defines Layer 3 as the separate behavioral assurance layer.
- Extend RFC 0067 Level 4 alone to cover implementation internals. Rejected:
  Track B verifies obligations derived from user source contracts and targets
  user-visible promises. Runtime C safety, weak-memory concurrency, protocol
  state machines, and lowering validation are implementation concerns that
  need their own harnesses, specifications, and change triggers even though
  they share the manifest and kernel identity.
- Full compiler correctness proof in Coq or Lean as in CompCert. Rejected:
  ZOM's IR, backend, and runtime are evolving rapidly; a monolithic mechanized
  proof would be expensive to maintain and would delay language progress.
  Translation validation and bounded model checking provide strong practical
  coverage at lower cost, while Layer 5 formalizes the stable core.
- Rely only on sanitizers and random fuzzing. Rejected: sanitizer runs and
  random fuzzing catch observed executions, not unexercised overflow
  boundaries, weak-memory reorderings, or protocol state transitions.
  Sanitizers and existing fuzzers remain mandatory and complementary, but they
  do not satisfy the Layer 1 through Layer 4 contracts.
- Portable single-tool testing such as CBMC alone. Rejected: CBMC does not
  enumerate weak-memory interleavings under RC11/IMM, does not validate LLVM
  optimization equivalence, and does not model protocol state machines at the
  abstraction level needed for RFC acceptance. Each layer uses a tool matched
  to its guarantee and records its TCB.
- Put every new harness under `tests/unittests/` or `tests/fuzzing/`.
  Rejected: formal harnesses need distinct toolchains, longer tiered run times,
  cover and mutation evidence, and a separate assurance manifest; mixing them
  into unit or fuzz suites would hide the verification contract and risk
  treating formal evidence as ordinary test coverage. A stage-gated
  `tests/formal/` family with its own README and CTest or script entry points
  keeps the boundary explicit.

## Compatibility And Rollout

This RFC is a testing and verification process change. It changes no ZOM
source syntax, compiler output, diagnostic codes, runtime ABI, or persisted
user data. Rollout is stage-gated from Stage 0 through Stage 5 with a stop-loss
gate after each stage:

- Stage 0 (documentation and contracts): delivered in two separate commits.
  The documentation and contract landing (this RFC and guidance update)
  accepts the model, updates project guidance, `tests/README.md`, the
  remaining-work task list, and RFC 0067 and RFC 0053 cross-references, and
  defines the assurance manifest contract and tool pinning policy. The
  separate Stage 0 implementation follow-up commit (cf3778d8) owned by
  `verification` set top-level `codecov.notify.after_n_builds: 3` in
  `codecov.yml` for the three upload flags `linux-sandbox`, `unittests`, and
  `backend-llvm`, and registered the formal-verification ownership globs in
  `.codex/subagents/manifest.yaml`; that commit is not part of the
  documentation landing. Stop-loss: if RFC review does not accept the staged
  model, no harness path or CI job is created.
- Stage 1 (Layer 1): add `tests/formal/cbmc/` harnesses for `runtime/` C
  units, the assurance manifest, seeded mutations, and Tier 0 and Tier 1
  wiring. Stop-loss: if runtime harnesses exceed the budgeted maintenance or
  CBMC cannot model a declared boundary without weakening soundness, stop
  after the harnesses that land and record remaining components as explicit
  TCB entries.
- Stage 2 (Layer 2): add `tests/formal/genmc/` harnesses for allocator,
  refcount, panic lock, RFC 0063, and RFC 0064 primitives with sound spin
  bounds and RC11/IMM coverage. Stop-loss: if state explosion or model gaps
  prevent sound exploration, keep the proven primitives and record the rest
  as unverified TCB entries rather than loosening bounds silently.
- Stage 3 (Layer 3): add Alive2 and admitted MIR-to-LIR-to-LLVM contract,
  then the operational MIR reference interpreter and differential fuzzing.
  Stop-loss: if the admitted relation cannot be stated without major compiler
  restructuring, stop at Layer 3a for the subset that can be admitted and
  report backend equivalence as partial in `verify-manifest.json`.
- Stage 4 (Layer 4): add TLA+/Apalache or Quint specs and two-stage trace
  validation. Under the owner-approved Stage 4 early-slicing rule, a targeted
  Layer 4 protocol specification may land ahead of Stages 1-3 to unblock an
  active RFC's `ACCEPTED` gate, without waiving Stages 1-3 or claiming broader
  Stage 4 completion. On current develop
  `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), the targeted RFC 0070
  module-initialization specification, trace harness, assurance manifest, and
  CI Tier 0 and Tier 1 jobs have landed under
  `docs/formal/specs/rfc-0070-module-initialization/`, `tests/formal/rfc-0070/`,
  `tests/formal/assurance-manifest.json`, and
  `.github/workflows/formal-verification.yml`; the remaining specifications for
  RFC 0063, RFC 0064, RFC 0007/0069, and RFC 0017 remain staged and unlanded.
  Stop-loss: if a spec cannot be maintained with the implementation cadence,
  keep the specs that gate active RFCs and mark the rest as unverified process
  gaps.
- Stage 5 (Layer 5): build the Lean 4 Core Calculus and Alethe/Carcara
  certificate path. Stop-loss: if the effort exceeds the kernel-budget or
  blocks language changes, stop after the feasibility spike and retain the
  Layer 1-4 evidence and explicit TCB ledger.

Rollback is local per stage: a stage's harness directory, manifest entries,
and CI wiring are removed together if the stage is abandoned, with no
compatibility layer. Because no runtime or compiler behavior changes, rollback
has no user-facing migration cost. Existing `tests/fuzzing/` and
`tests/unittests/` suites continue unchanged.

## Documentation And Teaching Plan

- `AGENTS.md` gains a Formal Verification Mandate that states the dual-track
  model, the change-triggered triggers, the four review red lines, toolchain
  pinning, and the honest landed-versus-staged status of `tests/formal/`,
  `docs/formal/`, and `formal/lean/`. `CLAUDE.md` remains its symbolic link.
- `.codex/rules/testing.md` adds formal verification to the test layer table,
  defines the Formal Verification Contract and review red lines, and lists
  anti-patterns there and in the anti-pattern list.
- `.codex/subagents/verification.md` and `.codex/subagents/task-router.md`
  describe routing and evidence for formal harnesses, specifications,
  assurance manifest, and anti-vacuity review. `.codex/subagents/manifest.yaml`
  is not edited by this documentation change.
- `tests/README.md` documents the stage-gated `tests/formal/` family and states
  clearly that each path and toolchain lands with its RFC 0071 stage.
- `docs/design/remaining-work-task-list.md` records the Stage 0 through
  Stage 5 Formal Verification Track with ROI and stop-loss gates and adds
  exit-criteria bullets to Phase G, H, J, and L.
- RFC 0067 gains prior-art subsections for Aeneas, RustBelt and Iris, Tree
  Borrows, and checkable SMT proof certificates (Alethe and Carcara), a Level 4
  cross-reference to this RFC and certificate checking, and a status history
  note. RFC 0053 gains cross-references to this RFC in its non-goals and
  alternatives without changing its structural scope.
- Each landed stage adds a short contributor guide next to its harnesses
  (for example `tests/formal/cbmc/README.md`) with exact commands, bounds, TCB
  assumptions, cover properties, mutation seeds, and troubleshooting. No guide
  is created before its stage lands.

## Operational Readiness

- Toolchain pinning: every external verifier is provisioned through a pinned
  identity (exact commit or release artifact plus digest) recorded in the
  assurance manifest and in any Track B `verify-manifest.json`
  `trusted_computing_base` entry. The toolchain identity is part of the cache
  key, so changed tools invalidate results. Missing tools are operational
  failures with actionable messages, never silent skips. The initial tool list
  is CBMC, GenMC, Alive2, TLA+/Apalache or Quint, Lean 4, and Carcara for
  certificates. The Stage 4 spike selected TLA+ with TLC release 1.8.0 for
  RFC 0070 and recorded its identity digest in
  `tests/formal/assurance-manifest.json`; each remaining specification records
  its selected tool identity at its own Stage 4 spike.
- Coverage upload readiness: `.github/workflows/CI.yml` uploads three flags:
  `linux-sandbox` from `check-linux-sandbox-integration`, `unittests` from
  `generate-coverage`, and `backend-llvm` from `check-backend-llvm`. Stage 0
  (commit cf3778d8) set top-level `codecov.notify.after_n_builds: 3` in
  `codecov.yml`, so Codecov waits for all three expected uploads before
  reporting status and reports missing uploads instead of posting incomplete
  status.
- Determinism: harness results, assurance manifest entries, cover evidence,
  and mutation summaries are canonically ordered and digest-bound. Repeated
  runs produce byte-identical manifests for identical inputs, tools, and
  bounds.
- Performance and budgets: Tier 0 pull-request checks are budgeted at 5-10
  minutes total for triggered layers. Deep bounded runs and full fuzzing run
  in Tier 1 post-merge and nightly. Timeouts are explicit failures or `unknown`
  verdicts with nonzero status.
- Artifact and cache hygiene: harness intermediates and solver or model outputs
  stay outside the source tree or in ignored build-local directories.
  Checked-in artifacts are limited to deterministic manifests, seeds, mutation
  descriptions, specifications, and minimized regression fixtures with
  unversioned names.
- Ownership and maintenance: each stage names its owning subagent rows in
  `Repository Impact`; tool updates, harness changes, manifest schema changes,
  and new layer triggers follow RFC 0052 review thresholds and owner review.

## Acceptance Criteria

- This RFC is reviewed, approved by the required owners, and moves through
  `REVIEW` to `ACCEPTED` with all discussion, decision, and tracking fields
  set; no blocking open question remains.
- Stage 0 documentation landing evidence (this RFC and guidance update):
  `AGENTS.md`, `.codex/rules/testing.md`, the verification and task-router
  subagent guidance, `tests/README.md`, and
  `docs/design/remaining-work-task-list.md` state the dual-track model,
  change-triggered matrix, tiers, red lines, staged status, and canonical
  assurance manifest path; RFC 0067 and RFC 0053 carry the required
  cross-references and status history; `CLAUDE.md` and `.claude` remain
  symbolic links; repository gates pass; no unlanded harness, CMake target, or
  CI job is claimed to exist; `.codex/subagents/manifest.yaml` and
  `codecov.yml` are unchanged by this landing.
- Stage 0 implementation follow-up evidence (landed as separate commit
  cf3778d8 owned by `verification`, not part of this documentation landing):
  `codecov.yml` sets top-level `codecov.notify.after_n_builds: 3` matching the
  three upload flags `linux-sandbox`, `unittests`, and `backend-llvm`, and
  `.codex/subagents/manifest.yaml` registers the formal-verification
  ownership globs (`docs/formal/**`, `formal/lean/**`, `codecov.yml` under
  `verification`; `.codex/rules/**` under `task-router`); that commit carries
  its own gate output. As of that Stage 0 commit, the `tests/formal/**`,
  `docs/formal/**`, and `formal/lean/**` directories and their harnesses, CMake
  targets, and CI jobs remained staged and uncreated; they land only with their
  owning stages. On current develop
  `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), the targeted RFC 0070
  Layer 4 slice has landed under
  `docs/formal/specs/rfc-0070-module-initialization/`, `tests/formal/rfc-0070/`,
  `tests/formal/assurance-manifest.json`, and
  `.github/workflows/formal-verification.yml`; Layers 1-3, Layer 5, and the
  remaining Layer 4 specifications remain staged and unlanded.
- Stage 1 evidence: `tests/formal/cbmc/` contains harnesses for every required
  runtime C unit in Layer 1, each with declared bounds, `--unwinding-assertions`,
  `__CPROVER_cover` reachability, a seeded mutation suite, and manifest
  entries; the gate fails on any falsified property, unsatisfied cover, or
  surviving mutant; Tier 0 and Tier 1 CI wiring exists and runs only once the
  harnesses land.
- Stage 2 evidence: `tests/formal/genmc/` contains RC11 and IMM harnesses for
  freelist CAS, reference counting, panic spin lock, RFC 0063 atomics, futex,
  channels, select, RFC 0064 work-stealing and cancellation; each states its
  spin and thread bounds and fails closed on bound exhaustion or timeout;
  ABA, use-after-free, data-race, and linearizability properties are checked;
  seeded mutation breaks fence, CAS tag, wake order, and cancellation
  transitions and fails the gate.
- Stage 3 evidence: Layer 3a defines the admitted x86-64 and AArch64
  MIR-to-LIR-to-LLVM relation, provides an independent mismatch checker with
  seeded rejection, runs Alive2 `-O0`/`-O2` equivalence with zero `undef`,
  `poison`, or undefined behavior in admitted functions, binds artifacts to
  RFC 0067 `ErasedMirRevisionId`, `CoverageDigest`,
  `pre_erasure_vc_input_digest`, `artifact_binding_digest`, and
  `verify-manifest.json` identities, and records results in `level4` and TCB
  entries, satisfying RFC 0067 criteria (a) through (d);
  Layer 3b provides the operational MIR reference interpreter with Tree-Borrows
  inspired aliasing, RFC 0069 reverse drop, and RFC 0046 panic-101 abort, and
  type/ownership-directed differential fuzzing with deterministic seeds,
  minimization, and a checked-in regression corpus, closing RFC 0053's
  behavioral gap.
- Stage 4 evidence: Layer 4 has a two-stage evidence gate. Stage A
  (`ACCEPTED` design gate) requires a checked TLA+/TLC (or Apalache/Quint)
  protocol specification under `docs/formal/specs/` with declared bounds and
  pinned tool identities, anti-vacuity cover or reachability checks, seeded
  protocol and trace mutation negatives, a pinned NDJSON trace schema, and
  golden-protocol trace replay (`evidence_class: "golden-protocol"`), while
  explicitly recording `live_implementation_trace: "not-emitted-before-acceptance"`
  in `tests/formal/assurance-manifest.json`. Stage B (owning implementation
  milestone gate) requires live trace replay
  (`evidence_class: "live-implementation"`) over test-only compiler or runtime
  traces emitted by the implementation before that milestone closes. On current
  develop `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), the targeted RFC
  0070 Layer 4 slice has landed and passed Tier 0 and Tier 1 CI:
  `docs/formal/specs/rfc-0070-module-initialization/`, `tests/formal/rfc-0070/`,
  `tests/formal/assurance-manifest.json`, and
  `.github/workflows/formal-verification.yml`, and was strengthened in
  `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`. Layers 1-3, Layer 5, and
  specifications for RFC 0063, RFC 0064, RFC 0007/0069 NLL and drop lifecycle,
  and RFC 0017 query red-green memoization and cancellation remain staged and
  unlanded, and the Stage B live-implementation trace gate for RFC 0070 remains
  a mandatory Milestone 3 gate until RFC 0070 Milestone 3; RFC 0070 is
  `ACCEPTED` (2026-12-27), and its pre-`ACCEPTED` protocol gate is documented
  in the owning RFC process and routing guidance.
- Stage 5 evidence: `formal/lean/` contains the ZOM Core Calculus covering
  Copy and Linear ownership, non-lexical borrowing, reverse drop, and dual-exit
  `raises`/panic-101; it shares the pinned Lean 4 kernel identity and minimal
  axiom and import whitelist with RFC 0067 Level 4; it states the soundness
  obligation bridge to Layers 1 and 2; and Alethe proof logs verified by a
  pinned Carcara checker are accepted as `certificate_status: "checked"`
  certificates while unverified solver answers remain explicit TCB entries.
- Operational evidence: the unversioned assurance manifest and TCB ledger
  report each harness with tool identity digest, model bounds, source
  revision, cover and mutation evidence, verdict, and TCB entries discharged;
  repeated runs are deterministic; missing tools or mismatched digests fail
  closed. Top-level `codecov.notify.after_n_builds: 3` in `codecov.yml` for
  `linux-sandbox`, `unittests`, and `backend-llvm`, together with the
  registered formal-verification ownership globs in
  `.codex/subagents/manifest.yaml`, is landed evidence of the separate Stage 0
  implementation follow-up commit (cf3778d8) owned by `verification`, not of
  this documentation landing.
- Repository hygiene evidence: all files and commit messages are ASCII-English;
  no internal version tokens appear; symlinks remain intact; no C, C++, CMake,
  CI, or manifest changes land in the documentation stage; and the six
  repository gates pass.

## Implementation Plan

1. Stage 0 documentation landing (this commit's scope): accept this RFC;
   update guidance and planning documents; add the assurance manifest
   contract and tool pinning policy; cross-link RFC 0067 and RFC 0053; leave
   `.codex/subagents/manifest.yaml`, CI, CMake, and `codecov.yml` unchanged.
   Verification: repository gates, RFC checks, documentation review, symlink
   check, and honesty check that no unlanded harness is claimed.
2. Stage 0 implementation follow-up (landed as separate commit cf3778d8 owned
   by `verification`): set top-level `codecov.notify.after_n_builds: 3` in
   `codecov.yml` for `linux-sandbox`, `unittests`, and `backend-llvm`, and
   register the ownership globs `docs/formal/**`, `formal/lean/**`, and
   `codecov.yml` under `verification` plus `.codex/rules/**` under
   `task-router` in `.codex/subagents/manifest.yaml`; the matching
   directories and harnesses are created only when their owning stages land.
   Verification: repository gates and coverage configuration checks recorded
   on that commit.
3. Stage 1: implement Layer 1 CBMC harnesses under `tests/formal/cbmc/`,
   the initial assurance manifest, seeded mutation manifests, harness READMEs,
   and Tier 0 and Tier 1 CI wiring. Add manifest ownership in the same landing
   as the first harness when new paths require it. Verification: CBMC exit
   status, cover satisfaction, mutation kills, fail-closed missing-tool test,
   manifest determinism.
4. Stage 2: implement Layer 2 GenMC harnesses under `tests/formal/genmc/` for
   allocator, refcount, panic lock, RFC 0063, and RFC 0064, with RC11 and IMM
   runs, sound spin bounds, reachability assertions, and seeded mutations.
   Verification: assertion and linearizability results, bound-exhaustion
   failure, mutation kills, manifest entries.
5. Stage 3a: implement Alive2 checks and the fail-closed admitted
   MIR-to-LIR-to-LLVM relation with the independent checker, bind artifacts to
   RFC 0067 digests, and record results in `verify-manifest.json`. Verification:
   Alive2 refinement results, seeded mismatch rejection, digest mismatch
   rejection, unsupported-shape fail-closed behavior.
6. Stage 3b: implement the operational MIR reference interpreter and
   type/ownership-directed differential fuzzer with seed and corpus tooling.
   Verification: differential oracle mismatches, panic-101 and reverse-drop
   behaviors, deterministic reproduction, corpus regression.
7. Stage 4: write and model-check TLA+/Apalache or Quint specifications for RFC
   0070, RFC 0063, RFC 0064, RFC 0007/0069, and RFC 0017, and add two-stage
   trace validation with the Stage A golden-protocol design gate and the Stage
   B live-implementation gate for the owning implementation milestone,
   documenting the pre-`ACCEPTED` protocol gate. Under the Stage 4 early-slicing rule, the
   targeted RFC 0070 Layer 4 specification, trace harness, assurance manifest,
   and CI Tier 0 and Tier 1 jobs landed in PR #117
   (`59bcf422ccb0fbb19d5c51ef379131d1187b40ee`), were strengthened in
   `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, and RFC 0070 was accepted on
   2026-12-27 under
   `docs/formal/specs/rfc-0070-module-initialization/`, `tests/formal/rfc-0070/`,
   `tests/formal/assurance-manifest.json`, and
   `.github/workflows/formal-verification.yml`; the remaining specifications
   and the Stage B live-implementation trace gate remain open. Verification:
   model-check invariants and stated liveness, cover satisfaction, trace
   acceptance and rejection tests, protocol and trace mutation kills, and
   spec-to-change trigger review.
8. Stage 5: implement the Lean 4 ZOM Core Calculus, shared kernel identity and
   axiom whitelist checks, obligation bridge to Layers 1 and 2, and
   Alethe/Carcara certificate checking. Verification: pinned kernel check,
   axiom and import rejection tests, certificate checked versus unchecked
   status, correspondence and digest checks.
9. At the end of each stage, run the stage ROI and stop-loss gate: record
   measured coverage, maintenance cost, CI duration, and remaining TCB entries
   in the assurance manifest and `docs/design/remaining-work-task-list.md`,
   then either continue to the next stage or stop without compatibility shims.

## Test Plan

This RFC changes documentation and guidance in Stage 0; every stage must
further satisfy the formal harness tests defined below before claiming its
acceptance criteria.

- Repository gates (Stage 0 and every later stage):
  - `python3 scripts/check-rfc.py`
  - `python3 scripts/check-english-only.py --self-test` and
    `python3 scripts/check-english-only.py --check`
  - `python3 scripts/check-no-internal-versioning.py --self-test` and
    `python3 scripts/check-no-internal-versioning.py --check`
  - `python3 scripts/check-diff-hygiene.py --self-test` and
    `python3 scripts/check-diff-hygiene.py --check`
  - `python3 scripts/check-format.py`
  - `bash scripts/run-repo-lint.sh`
  - `test -L CLAUDE.md && test -L .claude` for symlink preservation.
- Layer 1 tests: CBMC harness invocations for every runtime C unit with
  `--unwinding-assertions`; cover property satisfaction; seeded mutation runs
  that must fail; missing toolchain fail-closed run; deterministic assurance
  manifest comparison.
- Layer 2 tests: GenMC RC11 and IMM runs for every concurrency harness;
  assertion, reachability, and linearizability checks; bound exhaustion and
  timeout fail-closed runs; seeded mutation runs that must fail.
- Layer 3a tests: Alive2 `-O0` and `-O2` equivalence checks with zero
  `undef`, `poison`, or undefined behavior for admitted functions; seeded
  mismatch rejection; unsupported shape fail-closed reporting; RFC 0067
  artifact binding and digest mismatch rejection; manifest recording.
- Layer 3b tests: operational MIR reference interpreter unit and property
  tests for Tree-Borrows-inspired aliasing, RFC 0069 reverse drop and active
  tags, RFC 0046 panic-101 abort; differential runs comparing interpreter and
  native `-O0` and `-O2`; deterministic seeds and minimized regression corpus.
- Layer 4 tests: bounded TLA+/Apalache or Quint model-check runs per spec;
  invariant and liveness results; trace validation acceptance and seeded
  trace rejection; spec drift check for changed protocols.
- Layer 5 tests: pinned Lean 4 kernel check of the Core Calculus; import and
  axiom whitelist rejection tests; obligation bridge checks; Alethe/Carcara
  certificate verification and digest or axiom mismatch rejection; status
  reporting as `checked` versus `unchecked`.
- Existing project-native suites remain required and unchanged: `ctest
  --preset default -L unittest`, `ctest --preset default -L lit`, sanitizer
  unit and conformance jobs, and the fuzz corpus replay.
- No test in this plan substitutes source-text matching or log regular
  expressions for formal verification evidence.

## Open Questions

- Which primary tool should each remaining Layer 4 specification use: Apalache
  for symbolic TLA+ checking or Quint for specification authoring and model
  checking? RFC 0070 uses TLA+ with TLC release 1.8.0 as recorded in
  `tests/formal/assurance-manifest.json`; the Stage 4 spike records the
  decision and tool identity per remaining spec, and this is non-blocking for
  the draft.
- What exact Tier 0 time budget and Alive2 sampling count keeps pull-request
  checks within 5-10 minutes after Stage 3a lands? Measure in Stage 3a rather
  than guessing now.
- Should Layer 5 start with Copy/Linear ownership and reverse drop before
  non-lexical borrowing and dual-exit error handling, or model the dual-exit
  error edge earlier because it interacts with panic-101? Decide at the Stage 5
  feasibility spike.

## Status History

| Date | Status | Notes |
|---|---|---|
| 2026-12-26 | DRAFT | Initial draft of Track A compiler, runtime, concurrency, and protocol formal verification. |
| 2026-12-26 | DRAFT | Gate-status revision on baseline `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117): codified the owner-approved two-stage Layer 4 evidence gate and Stage 4 early-slicing rule, recorded the landed targeted RFC 0070 Layer 4 slice (`docs/formal/specs/rfc-0070-module-initialization/`, `tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, `.github/workflows/formal-verification.yml`), and kept Layers 1-3, Layer 5, and the remaining Layer 4 specifications staged and unlanded. |
| 2026-12-27 | DRAFT | Status-sync revision: aligned every RFC 0070 reference with RFC 0070's `ACCEPTED` status (2026-12-27), recording the Stage A golden-protocol Layer 4 slice landed in `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` and strengthened in `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, with Stage B live implementation trace replay retained as a mandatory Milestone 3 gate; RFC 0071 remains `DRAFT` with `approvers: []`, `decision: TBD`, and `requires` not listing RFC 0070. |
