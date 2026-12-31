# Layer 3b Stage 2c Type and Ownership Differential Fuzzing

`tests/formal/differential/fuzzing/` implements the deterministic Stage 2c
bundle for RFC 0071 Track A Layer 3b. It reuses the Stage 2b interpreter modules
in `tests/formal/differential/interpreter/` read-only, adds no production C++
seam, and never treats the frontend libFuzzer targets under `tests/fuzzing/` as
semantic oracles.

## Architecture

- `generator.py` builds ZOM source programs from deterministic integer seeds
  mixed with SHA-256 over a stable ASCII seed, profile, and stream tuple, so
  all 128 catalog seeds produce unique sources independently of
  `PYTHONHASHSEED` and with no time or hash randomness. Programs cover safe
  integer arithmetic, nonzero division and remainder, bitwise operators and
  safe shifts, comparisons and branches, bounded `while` loops with `break` and
  `continue`, structs, fixed arrays, tuples, enums and active tag reassignment,
  direct calls with bounded recursion, mutable and shared borrows, reborrows
  (`&mut *r`), `&mut` moves, trivial empty `deinit` and `Deinitialize` cleanup
  on early return, error-union `?!` success chains, and controlled `!!`
  panic-101 abort. Arithmetic, division, remainder, and shift construction
  calls `typed_model.range_of_i32` and `validate_nonnegative_i32`; out-of-range
  results, divisor ranges including zero, and shifts above 30 raise
  `GeneratorRangeError` fail-closed.
- `typed_model.py` defines the typed program model and conservative non-negative
  integer range analysis enforced by the generator before rendering.
- `ownership_model.py` validates every generated program's borrow, reborrow,
  move, and trivial `deinit` ordering before rendering.
- `procutil.py` runs subprocesses in a new session and kills the entire process
  group after a timeout (and for bounded native execution failures) so timed
  out children cannot leak background processes.
- `render.py` renders deterministic ASCII ZOM source.
- `seed-catalog.json` lists 128 integer seeds with profile, feature tags,
  limits, bounds, expected normal or panic category, tiers, and coverage
  contract. Four seeds are limited Tier 0 smoke seeds with at most 60 lines and
  10 functions.
- `coverage-contracts/*.json` define non-empty anti-vacuity requirements for
  blocks, edges, opcodes, projections, calls, statements including `borrow` and
  `deinitialize`, rvalues, terminators, panic events, steps, and
  deinitializations for every seed.
- `mutations/*.json` contain isolated interpreter meta mutations (`mul-as-add`
  and `comparison-invert`) applied to a copied decoded module without modifying
  Stage 2b code, plus structured emitted MIR mutations that patch real MIR
  bytes. Every mutated MIR is validated by both the independent decoder and the
  official `tests/tools/decode-built-mir.py` renderer before a kill is counted.
  Corrupted MIR and non-killing or no-op mutations fail the run.
- `regression/` holds two minimized counterexample regressions with metadata:
  `regression-mul-as-add.zom` (28 lines to 22 lines, four functions, signature
  preserved) and `regression-ownership-control.zom` (34 lines to 25 lines,
  ownership borrow, reborrow, move, deinit, and control-flow preserved). Both
  pass the official decoder, coverage contracts, three-way oracle, and linked
  mutation signature checks.
- `runner.py` executes the three-way oracle (reference MIR machine versus native
  `-O0` and native `-O2` with exact exit code, stdout, stderr, and panic-line
  equality), coverage validation, mutation suite, minimization self-test,
  regression replay, and atomic receipt writing via a validated temporary file
  in the target directory followed by `os.replace`.
- `minimize.py` implements definition, block, and statement level minimization
  that preserves the mutation signature and coverage contract. Every accepted
  candidate and the final minimized result are validated with the full real
  three-way oracle (unmutated reference MIR equals native `-O0` and native
  `-O2`), and the linked mutation must reproduce the same divergence category.
  The receipt records the divergence category and exact baseline and mutant
  outcomes before and after reduction. Standalone `run.sh minimize` and the
  `run --mutation` minimization self-test both fail closed with status
  `failed` and exit code 1 when `reduction_lines` is not positive.
- `replay.py` replays the checked-in minimized regressions through the same
  manifest, tool, decoder, coverage, three-way oracle, and mutation signature
  checks.
- `manifest_check.py` validates the canonical assurance manifest fuzz bundle,
  seed catalog (including exact per-profile `coverage_contract` equality),
  coverage contracts, mutations, regressions, and Alive2 admission whitelist and
  explicit negative-control exclusion record.
- `admission.py` implements the manifest-admitted Alive2 fourth-path check and
  records the excluded `zom.function.4` (`excluded_probe`) negative-control
  reason in its receipt.
- `pathsafe.py` validates every output path component before directory creation
  or file writes; any symbolic link component, hard-linked output file, or path
  resolving outside the output root or inside the repository fails closed with
  exit code 2 without creating directories or writing files.

## Bounds and Fail-Closed Rules

Every generated seed and regression runs with `max_steps=10000`,
`max_stack_depth=64`, `max_allocations=1024`, `max_output_bytes=4096`, a
compile timeout, and a run timeout. Global Tier 0 and Tier 1 wall clock budgets
fail closed with exit code 1 when exhausted; a run never truncates work and
reports pass. Unexpected compile failures, MIR decode failures, official
decoder rejection, unsupported-model results, bound exhaustion, timeouts,
coverage shortages, global budget exhaustion, three-way mismatches, survived or
errored mutations, zero-reduction minimization failures, and minimization
failures all return a nonzero exit code. A zero-reduction standalone
minimization writes status `failed` and returns exit code 1.
Unsupported-model and bound-exhaustion outcomes are recorded as `unknown` and
still fail the run.

Generated programs actively avoid OPEN boundaries and unsupported shapes:
signed integer overflow policy, non-trivial user `deinit` and dynamic drop
thunks, RFC 0070 cross-module dynamic initialization and body mutable writes,
dynamic or writable module globals in generated units, multi-module storage,
generic instances, closures, FFI, float, char, str, and slice types. The
Stage 2c generator remains isolated from module globals and keeps dynamic
mutable globals fail-closed: generated units contain no module globals or
module initializers, and unexpected unsupported-model or bound-exhaustion
results still report `unknown` and fail the run.

## Alive2 Fourth Path Admission

`alive2-check --tier tier0|tier1` compiles the manifest admission source at
`-O0` and `-O2`, verifies the exact full module function set against manifest
`entries` plus explicit `excluded_functions`, checks the
`x86_64-unknown-linux-gnu` target triple, enforces per-function size limits,
and verifies the external symbol allowlist (`llvm.` intrinsic prefixes and
`__zom_panic`). It filters out excluded functions and builds separate filtered
IR modules containing only the exact admitted function set; the unfiltered
module is never passed to Alive2. The filtered module must have matching
signatures across optimization levels and only allowlisted external symbols.
Alive2 Summary counts and output are parsed strictly: a nonzero incorrect,
failed-to-prove, or Alive2 error count, any independent `Timeout` or
`timed out` message (case-insensitive), any `ERROR:` line, missing or ambiguous
Summary markers or counts, a function-set mismatch, or `correct == 0` fails even
when `alive-tv` exits zero. Multiple target triple declarations and external
symbol references outside the allowlist are rejected during IR parsing.

## TCB

The trusted computing base is Python 3 and its standard library, the
deterministic generator and ownership model, the `zomc` binary built with locked
LLVM 22.1.8, the system `cc` linker, the built runtime assets `entry.o` and
`libruntime.a`, the independent Built MIR decoder and reference machine, the
official `decode-built-mir.py` renderer, and the manifest-pinned Alive2
`alive-tv` binary for the admission check. Receipts record tool hashes, manifest
hash, repository head and dirty state, per-unit bounds, coverage observations,
three-way outcomes, mutation validation evidence, minimization reductions, and
Alive2 summary counts.

## Running

Set `ZOMC_BIN`, `ZOM_RUNTIME_ASSET_DIR`, and `ZOM_FORMAL_OUTPUT_DIR` for the
oracle, mutation, and replay commands. `ZOM_FORMAL_OUTPUT_DIR` must resolve via
`realpath` strictly outside the repository; in-repository paths or symlinks
escaping into the repository exit 2 without creating the target directory. Any
pre-existing symbolic link or hard-linked file at or below the output root,
including output subdirectories and receipt or log files, also exits 2 before
creating or writing anything. `alive2-check` additionally requires `ALIVE_TV_BIN`.

```bash
export ZOMC_BIN=/path/to/build-llvm/bin/zomc
export ZOM_RUNTIME_ASSET_DIR=/path/to/build-llvm/lib/zom/runtime
export ZOM_FORMAL_OUTPUT_DIR="$(mktemp -d)"
export ALIVE_TV_BIN=/path/to/alive-tv

tests/formal/differential/fuzzing/run.sh verify-manifest
tests/formal/differential/fuzzing/run.sh list
tests/formal/differential/fuzzing/run.sh replay
tests/formal/differential/fuzzing/run.sh run --tier tier0 --mutation
tests/formal/differential/fuzzing/run.sh run --tier tier1 --seed-count 24 --workers 8 --mutation
tests/formal/differential/fuzzing/run.sh minimize --seed 1 --mutation fuzz-mutation-meta-mul-as-add
tests/formal/differential/fuzzing/run.sh alive2-check --tier tier0
tests/formal/differential/fuzzing/run.sh alive2-check --tier tier1
```

Tier 0 runs all checked-in minimized regressions, the four limited smoke seeds,
the full mutation suite, and the deterministic minimization self-test. Tier 1
defaults to 32 seeds for push runs and 128 seeds for schedule runs, with
`--seed-count`, `--wall-budget-seconds`, and `--workers` overrides. Exit codes
are 0 for pass, 1 for any oracle, coverage, mutation, minimization, Alive2,
budget, or consistency failure, and 2 for usage, manifest, missing or invalid
tool or environment, or invalid output directory errors.
