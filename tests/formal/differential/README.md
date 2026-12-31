# Layer 3b Stage 2b MIR Differential Oracle

`tests/formal/differential/` implements the deterministic Layer 3b Stage 2b
bundle for RFC 0071 Track A, extended with single-module writable and
dynamically initialized module globals. It consumes only the public compiler and runtime
artifacts (`zomc compile --emit=mir`, `zomc compile --emit=binary -O0`, `zomc
compile --emit=binary -O2`, `zomc compile --emit=llvm-ir -O0`, `zomc compile
--emit=llvm-ir -O2`, and the built runtime assets `entry.o` and
`libruntime.a`) and adds no production C++ seam to the compiler or runtime.

## Architecture

The oracle is three-way:

1. An independent Built MIR binary decoder and operational reference machine
   read the emitted `--emit=mir` dump, decode the record framing directly from
   `compiler/mir/mir-encoding.cc`, and execute the single-module `entry() ->
   i32` program with controlled read-only, writable, and dynamically
   initialized module globals.
2. Native `-O0` execution compiles the same package with
   `zomc compile --emit=binary -O0`, links `entry.o`, the package object, and
   `libruntime.a` with `cc`, and observes the process exit code, stdout,
   stderr, and signal state.
3. Native `-O2` execution repeats the same path at `-O2`.

The runner also compiles `--emit=llvm-ir` at both optimization levels and checks
that `-O0` definitions carry no optimizer attributes while `-O2` definitions
carry optimizer attributes and that the two IR modules differ. A mismatch
between the interpreter, native `-O0`, native `-O2`, or the golden expectation
fails the harness with exit code 1. Native `-O0` and `-O2` captured stdout and
stderr are bounded by `max_output_bytes`; crossing the bound fails closed with
`status: "unknown"` and exit code 1, matching the interpreter-side output bound.

The reference model in `interpreter/` contains:

- `built_mir.py`: strict independent decoder for the length-prefixed big-endian
  Built MIR records, nested constant streams, source keys, types, places,
  rvalues, statements, and terminators. Trailing bytes, unknown tags, and
  structure violations fail closed. The MIR revision digest is recorded in the
  receipt under `mir.sha256`.
- `type_keys.py`: strict semantic type key decoder for primitives, tuples, fixed
  arrays, nominal types, unions, references, and related type frames.
- `memory.py`: abstract `AllocationId` slots (not host byte addresses), shadow
  initialization state for `StorageLive`, `Assign`, `StorageDead`, and
  `Deinitialize`, fixed-array bounds checks, ownership tracking for
  references, and a Tree-Borrows-inspired parent/child borrow tag permission
  tree with `Disabled`, `Read`, and `Write` states plus read-only global root
  tags. `GlobalModel` validates dense source ordinals, immutable `const`/`let`
  declarations, linkage/visibility agreement, local constant dependency
  targets and acyclicity, and converts scalar, aggregate, and empty-aggregate
  constants into read-only abstract allocations or addressless constants.
  Cross-module constant dependencies, reserved module initializers, writable
  globals, and multi-module inputs fail closed as unsupported.
- `machine.py`: operational evaluation of the admitted MIR subset with explicit
  step, stack-depth, allocation, and output bounds and explicit fail-closed
  handling for unsupported constructs.
- `events.py` and `coverage.py`: trace collection and anti-vacuity validation
  against per-harness required block, edge, opcode, projection, call, statement,
  rvalue, terminator, panic, step, global-load, global-address-take,
  zero-sized-global-address, global-dependency, global-kind,
  initialization-action, global-store, runtime-operation, and
  deinitialization contracts. Manifest entries or contracts that declare module
  globals must declare all five global coverage fields, and dynamic harnesses
  additionally require positive initialization-action and global-store minima
  plus required runtime operation kinds; the manifest gate and runtime share
  the same strict schema check.
- `oracle.py`: manifest contract gate, tool identity probing, three-way
  comparison, mutation engine, and receipt writer.

## Scope

Tier 0 contains 16 deterministic curated harnesses covering the core executable
subset: integer and bitwise arithmetic, shifts, comparisons, branches, while
loops with break and continue, structs, fixed arrays, nested aggregates,
enums and match, direct calls, bounded recursion, error union success
propagation, trivial user `deinit` acceptance, lexical `Deinitialize`
lifecycle, read-only module globals, non-empty local constant dependencies,
and writable and dynamically initialized module globals. Tier 1 includes all
Tier 0 harnesses plus six deeper harnesses for shared and mutable borrows,
nested tuples, multi-level error union propagation, nested control flow,
global address binary projections, and the exact RFC 0046 forced-unwrap panic
with exit code 101, empty stdout, and a single-line panic stderr record.

Normal harnesses return exit codes in `0..125` excluding `101`. Signed
arithmetic in the corpus stays in well-defined ranges. Language-level signed
integer overflow remains OPEN and is not frozen to backend wrap behavior; the
reference machine fails closed on overflow, division or remainder by zero,
negative or oversized shifts, uninitialized reads, use after `StorageDead`,
repeated `Deinitialize`, out-of-bounds fixed-array access, and borrow
conflicts. No backend wrap probe is included, and no implementation wrap
behavior is claimed as a language contract.

Read-only single-module module bindings are modeled through `GlobalLoad` and
`GlobalAddr`, including scalar, fixed-array aggregate, zero-sized empty
aggregate, field/index projections, read-only borrow storage, and non-empty
local constant dependency metadata validated for declared targets and
acyclicity. Single-module writable module bindings and admitted dynamic
initializer actions are modeled through writable allocations, `GlobalStore`,
and ordered initialization actions; runtime enum variants, runtime
enum-variant initializers, mutable-constant or missing-runtime declaration
shapes, forward and cross-module runtime dependencies, and multi-module input
fail closed. Non-trivial user `deinit` and dynamic drop thunks, RFC 0070
cross-module dynamic initialization, body writes to mutable module bindings,
mutable borrows of mutable bindings, exported mutable bindings, multi-module
storage, cross-module constant dependencies, generic instances, indirect and
code-pointer calls, task spawn and join, closures, raw pointer casts, extern
Cdecl calls, `SetDiscriminant`, float, char, str, and slice types fail closed
and report `status: "unknown"` with a nonzero exit code. They are registered as
OPEN boundaries rather than silently skipped. The `self-test` command verifies
that writable-static-without-runtime corruption, module initializers,
multi-module input, corrupted global declaration kinds, positional global
address projections, cross-module and forward runtime dependencies, vacuous
dynamic minima, and removed global coverage fields still fail closed as
`UnsupportedModel` or decoded structure errors, while the dynamic corpus
executes initialization actions and global stores before entry.

## Mutation Suite

The mutation suite contains structured JSON specifications executed at run
time against the real emitted Built MIR, not source-text replacements. MIR
semantic mutations patch operator tags, global declaration constant
magnitudes (including base, derived, chained dependency globals, and writable
static images), runtime initializer literal magnitudes, runtime binary
operator tags, runtime global-load targets, constant magnitudes, comparison
operators, switch and goto targets, positional projection indexes, and
global-address index-projection locals. The interpreter meta mutation set also
exercises the global-store hook. Every
mutated dump must pass both the independent decoder and the official
`tests/tools/decode-built-mir.py` renderer before it is classified as killed.
Corrupted or truncated MIR is recorded as `status: "error"` and is never counted
as a kill. Interpreter meta mutations exercise the reference machine's arithmetic,
comparison, constant, and return hooks so the oracle cannot pass tautologically.
A no-op or surviving mutation fails the run with exit code 1.

## TCB and Boundaries

The trusted computing base is Python 3 and its standard library running the
independent decoder and reference machine, the `zomc` binary built from the
repository with locked LLVM 22.1.8, the system `cc` linker, and the built
runtime assets `entry.o` and `libruntime.a`. The receipt records tool versions,
hashes, the assurance manifest SHA-256, the MIR revision digest, repository
head and dirty state, per-harness bounds, coverage observations, three-way
outcomes and durations, and per-mutation status, reason, diff, and decoder
validation evidence.

Stage 2a Alive2 translation validation remains in `tests/formal/alive2/` and is
orthogonal to this bundle. Stage 2c type- and ownership-directed differential
fuzzing, seed management, mutation self-tests, minimization, minimized
regressions, and manifest-admitted Alive2 checks are active under
`tests/formal/differential/fuzzing/` and reuse the interpreter modules here
read-only. The Stage 2c bundle provides its own README, TCB ledger entries, and
fail-closed Alive2 Summary checks; it runs in Tier 0 and in the independent
`differential-fuzz-tier1` job. The RFC 0067 Level 4 digest binding remains OPEN;
the receipt does not claim an erased-MIR digest identity, coverage digest,
pre-erasure evidence, or artifact binding. OPEN boundaries for signed integer
overflow, non-trivial user `deinit`, dynamic drop thunks, RFC 0070
cross-module dynamic initialization and body mutable writes, multi-module
storage, generics, closures, FFI, and float/char/str/slice types remain
fail-closed and are avoided by the generator; the generator remains isolated
from module globals and Stage 2c admissions keep dynamic or writable module
globals fail-closed.

## Running Locally

Build `zomc` and the runtime assets outside or inside the working tree, then
point `ZOMC_BIN` at the compiler binary. Runtime assets are resolved from
`$ZOM_RUNTIME_ASSET_DIR` when set, otherwise from `../lib/zom/runtime` relative
to the `zomc` binary. `ZOM_FORMAL_OUTPUT_DIR` must be set and must resolve
outside the repository.

```bash
export ZOMC_BIN="$PWD/build-llvm/bin/zomc"
export ZOM_FORMAL_OUTPUT_DIR="$(mktemp -d)"
tests/formal/differential/run.sh verify-manifest
tests/formal/differential/run.sh self-test
tests/formal/differential/run.sh list
tests/formal/differential/run.sh run --tier tier0 --mutation
tests/formal/differential/run.sh run --tier tier1 --mutation

tests/formal/differential/fuzzing/run.sh verify-manifest
tests/formal/differential/fuzzing/run.sh list
tests/formal/differential/fuzzing/run.sh replay
tests/formal/differential/fuzzing/run.sh run --tier tier0 --mutation
tests/formal/differential/fuzzing/run.sh run --tier tier1 --seed-count 24 --workers 8 --mutation
tests/formal/differential/fuzzing/run.sh minimize --seed 1 --mutation fuzz-mutation-meta-mul-as-add
tests/formal/differential/fuzzing/run.sh alive2-check --tier tier0
tests/formal/differential/fuzzing/run.sh alive2-check --tier tier1
```

Exit codes are `0` for a passing run, `1` for a semantic mismatch, survived
mutation, insufficient coverage, `unknown` unsupported construct, timeout, or
bound exhaustion, and `2` for usage errors, an invalid manifest, a missing
tool or runtime asset, or a missing or in-repository output directory. A
successful run writes `assurance-run.json` with contract `zom-assurance-run`
into `ZOM_FORMAL_OUTPUT_DIR`.
