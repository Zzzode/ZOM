# RFC 0070 Module Initialization TLA+ Protocol Model

This directory contains the Stage 4 / Layer 4 protocol model for RFC 0070
module initialization mutable globals and constant evaluation. It checks the
finite state machine for deterministic module initialization, compile-time
cycle rejection, entry selection, coordinator calls, panic-101 abort behavior,
design-time golden trace replay, and the Stage B live implementation trace gate
that compiles, links, and runs real multi-module programs through
`tests/formal/rfc-0070/run-layer4.sh --live-trace <zomc>`.

This is protocol-level evidence over a finite state machine and structurally
converted traces. It is not a substitute for native compiler tests, runtime
tests, or residual TCB validation.

## Files

- `ModuleInitializationCore.tla`: parameterized state machine, safety
  properties, liveness properties, cover operators, and mutation hooks.
- `ModuleInitialization.tla`: production model module with every mutation hook
  inactive.
- `ModuleInitialization.cfg`: Tier 0 configuration.
- `ModuleInitializationTier1.cfg`: Tier 1 configuration.
- `TraceReplay.tla`: replay automaton driven by generated trace constants.
- `TraceReplay.cfg`: Tier 0 replay configuration.
- `traces/*.ndjson`: ten golden protocol traces.
- `traces/mutation/*.ndjson`: three trace mutation negatives.
- `tests/formal/rfc-0070/init-trace.c`: test-only C ABI sink linked into live
  trace programs; it is never part of the compiler runtime archive.
- `tests/formal/rfc-0070/live/*`: ten real source fixtures for the Stage B
  compile, link, run, and fault-injection scenarios.

The executable harness is `tests/formal/rfc-0070/run-layer4.sh`. The canonical
tool identity and evidence summary are in
`tests/formal/assurance-manifest.json`.

## Finite Bounds

Tier 0 is the pull-request gate:

- at most four modules;
- at most two dynamic actions per module;
- at most eight total dynamic actions;
- model depth at most 32;
- sequential progress with weak fairness.

Tier 1 is the post-merge and scheduled deeper gate:

- at most five modules;
- at most two dynamic actions per module;
- at most eight total dynamic actions;
- model depth at most 64;
- sequential progress with weak fairness.

The model uses integer module and action identifiers.  `ModuleKeyBytes` and
`OrderingKey` are finite unsigned byte sequences compared by an explicit
bytewise comparator.  The declaration comparator models `declarationSpan.byteStart`
first and then the canonical `DefinitionKey` bytes, without claiming that schema
preorder is part of the comparator.

## Modeled Contract

The model covers:

1. Dependency-aware topological execution with canonical `ModuleKey` tie-break
   and within-module source order from `byteStart` then `orderingKey`.
2. Coordinator calls in the same order as the verified initialization plan.
3. Pre-SCC import cycles (`ZOM3011`) and foreign re-export cycles
   (`ZOM3014`), including zero internal incidents and no lowering.
4. Initialization dependency cycles, including self-cycles (`ZOM4185`), before
   HIR/MIR/LIR generation.
5. Exactly-once module and action execution.
6. Valid named entry precedence and invalid named entry blocking fallback and
   `zom.module_init` emission.
7. Root-module fallback selection by source ordinal for storage-backed `let`
   and `mut` candidates and addressless `const` materialization.  The selected
   storage-backed value is loaded after initialization without repeating the
   initializer; an addressless constant is materialized directly.  The golden
   fallback trace selects `let` while the later `mut` initializer runs once.
   Additional TLC cover variants exercise `mut` selection, `const`
   materialization, and the zero-dynamic baseline single-callable fallback
   adaptation.
8. Cross-object `zom.module.init.<digest>` functions as one abstract function
   per action-bearing module, called once by the root coordinator.
9. Panic exit code 101 with only the completed initialization prefix, no later
   module, action, entry, or fallback transition.  Cleanup, `atexit`, and
   stdio-flush fields are intentionally empty protocol observations; the model
   does not execute those runtime mechanisms.
10. Termination for valid graphs and compile-time cycle rejection, with weak
    fairness on sequential progress.

## Anti-Vacuity Evidence

Standard TLC configuration files do not have a `COVER` keyword.  The harness
therefore defines each reachability cover as a zero-argument predicate and runs
TLC with `INVARIANT NotCoverX`.  A counterexample for `NotCoverX` proves that
the corresponding cover state is reachable.  The harness requires all ten covers:

- diamond completion;
- independent canonical key order;
- import cycle `ZOM3011`;
- re-export cycle `ZOM3014`;
- initialization self-cycle `ZOM4185`;
- mid-DAG panic 101;
- constant-only zero-dynamic mode;
- init-only coordinator;
- root immutable `let` fallback load while the later `mut` initializer runs
  once; additional TLC covers exercise `mut` selection and addressless `const`
  materialization;
- invalid named entry blocking fallback.

Six protocol mutation wrappers and three trace mutation files must each make TLC
exit non-zero.  Safety properties that constrain dependency order read the
un-faulted normative `InitEdges` graph directly: `DependencyOrder` quantifies
over `InitEdges`, and `CanonicalModuleTieBreak` uses `NormativeModuleReady`
rather than the scheduler-side `ModuleReady` over `EffectiveInitEdges`, so a
dependency-direction fault cannot satisfy safety by reversing scheduler edges.
Each protocol mutation maps in the harness to one targeted `Safety` conjunct,
and the harness fails closed when a mutation is unmapped or its targeted
conjunct is not part of `Safety`: `dependency-direction` maps to
`DependencyOrder`, `removed-cycle-gate` to `ImportCycleRejected`,
`panic-continues` to `PanicActionNeverCompletes`,
`duplicate-coordinator-call` to `ModuleCallAtMostOnce`,
`invalid-entry-uses-fallback` to `InvalidNamedBlocksFallback`, and
`fallback-reinit` to `FallbackInitializerNotRepeated`.  TLC must report the
targeted invariant violation for the mapped conjunct.  Any surviving mutant
fails the run.

## Trace Replay Boundary

`trace-to-tla.py` parses NDJSON records with a structural JSON parser,
cross-validates every event label against its structured payload fields fail
closed, and emits a TLA+ module containing the event sequence and expected
terminal metadata.  It does not search logs or source text with regular
expressions and does not infer transitions.  The first record must be `begin`
with the expected metadata; later `begin` records, malformed numeric suffixes,
mismatched payload fields, and unrecognized event labels are rejected with a
`path:line` error.  The `--self-test` mode exercises valid traces and negative
mismatches in a temporary directory outside the repository, and the harness
runs it before golden trace replay and fails closed on a non-zero exit.
`TraceReplay.tla` advances only when the next generated event is enabled by
the same transition relation used by the main model and changes the model state
(`state' # state`), so terminal stuttering cannot absorb a duplicate trailing
event. Module and action identity are carried by validated event labels;
structured NDJSON payload fields are validated against those labels rather
than replayed as separate state variables. Live `module:call` records carry
exactly `zom.module.init.<64 lowercase hex>`, and one trace may not reuse a
symbol across module identifiers or change a module symbol.

The ten committed golden NDJSON files are design-time protocol traces. The
Stage B live trace gate additionally compiles the ten fixtures under
`tests/formal/rfc-0070/live/` with the real `zomc` native backend using the
env-gated test-only trace/fault seams (`ZOM_TEST_INIT_TRACE`,
`ZOM_TEST_INIT_TRACE_RAW`, and `ZOM_TEST_INIT_FAULT_MODULE` /
`ZOM_TEST_INIT_FAULT_ACTION`), links the emitted module objects with the host
C compiler, the test sink, and the static runtime assets, and runs them. The
raw live NDJSON events are validated structurally and mapped to the model's
fixed scenario module/action identifiers while preserving the real SHA-256
symbols; the parent process observes exit status 101 and single-line RFC 0046
panic stderr before appending the `panic:exit:101` model event. Default builds
emit no trace symbols, trace calls, or fault branches. The live gate requires
all ten traces and five mutations generated from the real traces
(`drop-event`, `wrong-module-order`, `continue-after-panic`,
`duplicate-coordinator-call`, and `fallback-reinit`) to be rejected by TLC with
zero survivors.

## Trusted Computing Base

The claim is limited to the finite model and traces above.  The trusted base
includes:

- TLC and the pinned `tla2tools.jar` digest recorded in the assurance manifest;
- the JVM and its standard library;
- the finite fixtures, bound constants, and model-value abstraction;
- the structural NDJSON converter and generated TLA+ constants;
- the sequential coordinator abstraction and RFC 0046 panic-state abstraction.

The model does not execute or prove:

- the actual Rust-like compiler pipeline, HIR, MIR, LIR, or LLVM output;
- ELF/Mach-O linking, `.init_array`, `__mod_init_func`, or
  `llvm.global_ctors` behavior;
- the runtime panic renderer, syscall path, `_exit`/`_Exit` behavior, libc, or
  kernel process-group semantics;
- user destructors, `atexit`, stdio buffers, heap, TLS, OS scheduling, or
  concurrent initialization;
- the full status-conversion arithmetic and target ABI;
- the env-gated test-only compiler/runtime trace seam and
  `tests/formal/rfc-0070/init-trace.c` sink used by the Stage B live gate;
- the host C compiler, linker, libc, static runtime archive, and process exit
  status path used to build and run the live trace scenarios.

These areas are residual implementation and platform TCB and are covered by
their own compiler, runtime, linker, and integration verification layers.

## Running

```bash
bash tests/formal/rfc-0070/run-layer4.sh --tier0
bash tests/formal/rfc-0070/run-layer4.sh --tier1
bash tests/formal/rfc-0070/run-layer4.sh --live-trace build-llvm/bin/zomc
```

The harness verifies the pinned JAR SHA-256 before model checking and fails
closed when the JAR is missing, the digest differs, or TLC cannot run.  It
writes the receipt to `$ZOM_FORMAL_OUTPUT_DIR/assurance-run.json`, defaulting to
`/tmp/zom-formal-layer4/assurance-run.json`, and keeps all TLC working files
outside the Git worktree.
