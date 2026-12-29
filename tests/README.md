# ZomLang Compiler Test Suite

This directory contains the compiler test suite. Tests are grouped by the
contract they verify, not by the implementation detail that happens to run
them.

## Test Families

| Path | Contract | Runner |
|---|---|---|
| `unittests/` | Component behavior for compiler libraries | ztest through CTest |
| `conformance/` | Shared language source corpus plus runner expectations | CTest, lit, ANTLR |
| `regression/` | Reproducers for fixed bugs | CTest |
| `tools/` | Test support tools such as FileCheck and lit regeneration | Python |
| `fuzzing/` | Frontend fuzz targets and checked-in seed corpora | libFuzzer regression replay |
| `formal/` (staged RFC 0071) | Implementation verification harnesses, operational MIR reference interpreter, and unversioned assurance manifest | CBMC, GenMC, Alive2, TLA+/Apalache or Quint, Lean 4 once their stage lands |

`conformance/corpus` contains the language conformance source fixtures.
Runner-specific oracle data lives under
`conformance/expectations`, and executable runner glue lives under
`conformance/runners`.

## Conformance Model

Conformance has three parts:

1. Source fixtures: pure `.zom` files under `conformance/corpus/<chapter>/`.
2. Expectations: runner-specific oracle files under `conformance/expectations/`.
3. Runners: executable CTest/lit/ANTLR integration under `conformance/runners/`.

Current oracles:

| Target | CTest label | Meaning |
|---|---|---|
| `check-conformance-grammar` | `conformance-grammar` | ANTLR `ZomLexer.g4` / `ZomParser.g4` ACCEPT/REJECT verdicts |
| `check-conformance-ast` | `conformance-ast` | Real `zomc compile --dump-ast` output checked with lit/FileCheck |
| `check-conformance-diagnostics` | `conformance-diagnostics` | Real `zomc compile --check` diagnostics checked with lit/FileCheck |
| `check-conformance-hir` | `conformance-hir` | Positive HIR and Built MIR artifacts checked with lit/FileCheck |
| `check-conformance` | `conformance` | Every registered conformance oracle |

When a fixture starts compiling successfully, delete its `diagnostics/`
expectation and add a `hir/` oracle that positively checks the emitted HIR or
Built MIR. The HIR layer can also use existing integration packages for
frontend artifact checks.

Future binder and e2e layers must consume the same corpus and add only their own
expectation files plus runner implementation.

## Formal Verification (Staged RFC 0071)

RFC 0071 Track A defines a staged formal verification family for the ZOM
implementation. These paths are proposed and do not exist on `develop` until
their stage lands. The one canonical assurance manifest path is
`tests/formal/assurance-manifest.json`; it is not mirrored at another path.

| Planned path | Layer | Contract |
|---|---|---|
| `tests/formal/cbmc/` | Layer 1 | Bounded CBMC harnesses for `runtime/` C units with `--unwinding-assertions`, `__CPROVER_cover` reachability, and seeded mutation |
| `tests/formal/genmc/` | Layer 2 | GenMC RC11 and IMM harnesses for allocator free lists, reference counts, panic spin lock, RFC 0063 atomics, futex, channels, select, and RFC 0064 work-stealing and cancellation |
| `tests/formal/alive2/` | Layer 3a | Stage 2a and Stage 2b x86-64 Alive2 `-O0` and `-O2` LLVM IR translation validation with Summary-count gating, independent function-set equality, a manifest TCB allowlist, read-only module global IR guards, and seeded semantic mutations; AArch64 validation and the RFC 0067 Level 4 digest binding remain OPEN and deferred |
| `tests/formal/differential/` | Layer 3b | Stage 2b deterministic MIR reference interpreter with Tree-Borrows-inspired aliasing and three-way differential oracle over native `-O0` and `-O2` runs, including lexical `Deinitialize` lifecycle, error union propagation, RFC 0046 panic-101 abort, and controlled read-only module globals; Stage 2c type/ownership-directed differential fuzzing lives under `tests/formal/differential/fuzzing/` with deterministic seeds, coverage contracts, mutation self-tests, minimization, minimized regressions, and manifest-admitted Alive2 checks; non-trivial user `deinit`, RFC 0070 dynamic initialization, writable globals, multi-module storage, and signed integer overflow remain OPEN and fail closed |
| `tests/formal/assurance-manifest.json` | All layers | Deterministic unversioned assurance manifest and TCB ledger |
| `docs/formal/specs/` | Layer 4 | TLA+/Apalache or Quint protocol specifications with runtime trace validation |
| `formal/lean/` | Layer 5 | Lean 4 ZOM Core Calculus with pinned kernel identity and Alethe/Carcara SMT certificates |

Every landed harness records its tool identity digest, model bounds, cover or
reachability properties, mutation seeds, and TCB entries in the assurance
manifest. Stage 2a and Stage 2b landed the x86-64 Layer 3a Alive2 harnesses
under `tests/formal/alive2/`, including read-only module global lowering with
IR `undef`, `poison`, constructor-section, and source-symbol guards; AArch64
translation validation and the RFC 0067 Level 4 digest binding remain deferred
and OPEN, and no erased-MIR digest identity, coverage digest, pre-erasure
evidence, or artifact binding is claimed. Stage 2b landed the Layer 3b
deterministic MIR differential oracle under `tests/formal/differential/`:
20 curated harnesses (14 Tier 0 and 6 additional Tier 1 cases), an independent
Built MIR decoder, the reference machine with controlled read-only module
globals, a three-way interpreter and native `-O0`/`-O2` oracle, and structured
MIR and interpreter meta mutations validated by both the independent decoder
and `tests/tools/decode-built-mir.py`. Non-trivial user `deinit`, RFC 0070
dynamic initialization, writable globals, multi-module storage, and
language-level signed integer overflow remain OPEN and fail closed as
`unknown`. Stage 2c
type- and ownership-directed differential fuzzing, seed management, mutation
self-tests, automatic minimization, and manifest-admitted Alive2 checks landed
under `tests/formal/differential/fuzzing/` with 128 deterministic integer seeds
(four limited Tier 0 smoke seeds), checked-in coverage contracts, isolated
interpreter meta mutations plus emitted MIR mutations validated by the official
`decode-built-mir.py`, and two minimized regressions. Stage 2c commands are
`tests/formal/differential/fuzzing/run.sh verify-manifest`, `list`, `replay`,
`run --tier tier0 --mutation`, `run --tier tier1 --seed-count N --workers W
--mutation`, `minimize --seed S --mutation ID`, and `alive2-check --tier
tier0|tier1`; Tier 1 runs in the independent `differential-fuzz-tier1` job.
Non-trivial user `deinit`, RFC 0070 dynamic initialization, writable globals,
multi-module storage, and language-level signed integer overflow remain OPEN
and fail closed as `unknown`. Missing tools, identity mismatches, unsupported
shapes, timeouts, budget exhaustion, and bound exhaustion fail closed or report
`unknown` with nonzero status. Unit
tests, sanitizer runs, lit expectations, and log regular expressions are not
formal verification evidence. Execute the harness entry points documented in
each stage's `tests/formal/<layer>/README.md` once that stage lands.

## Running Tests

```bash
cmake --preset sanitizer
cmake --build --preset sanitizer -j
ctest --preset default --output-on-failure
```

Focused runs:

```bash
ctest --preset default -L unittest --output-on-failure
ctest --preset default -L conformance --output-on-failure
ctest --preset default -L conformance-ast --output-on-failure
ctest --preset default -L conformance-grammar --output-on-failure
ctest --preset default -L conformance-hir --output-on-failure
ctest --preset default -L lit --output-on-failure
```

CMake convenience targets:

```bash
cmake --build --preset sanitizer --target check-unit
cmake --build --preset sanitizer --target check-conformance
cmake --build --preset sanitizer --target check-conformance-ast
cmake --build --preset sanitizer --target check-conformance-grammar
cmake --build --preset sanitizer --target check-conformance-hir
cmake --build --preset sanitizer --target check-regression
```

## Adding Unit Tests

Add focused ztest files under the owning component directory:

```text
tests/unittests/compiler/<component>/<name>-test.cc
```

Use `ZC_TEST`, `ZC_EXPECT`, and `ZC_ASSERT`. Keep unit tests close to the
library boundary they exercise.

## Adding AST/FileCheck Conformance

Add the source fixture under the deepest applicable spec chapter directory:

```text
tests/conformance/corpus/<chapter>/<feature>.zom
```

Add the matching expectation file at the same relative path:

```text
tests/conformance/expectations/ast/<chapter>/<feature>.check
```

The `.check` file owns lit directives and FileCheck patterns:

```text
// RUN: %zomc compile --dump-ast %corpus/05-statements/example.zom | %FileCheck %s
// CHECK: "node": "SourceFile"
```

For expected failures, assert non-zero exit and prefer diagnostic codes over
English wording:

```text
// RUN: ! %zomc compile --dump-ast %corpus/05-statements/broken.zom 2>&1 | %FileCheck %s
// CHECK: ZOM
```

After parser, binder, AST dump, or diagnostic changes, regenerate only the
affected expectation unless the AST format changed globally:

```bash
python3 tests/tools/regen-lit.py \
  tests/conformance/corpus/<chapter>/<feature>.zom
```

Read the regenerated diff before accepting it.

## Adding Grammar Conformance

Add the source fixture under `conformance/corpus/<chapter>/`. Add the matching
grammar expectation under `conformance/expectations/grammar/<chapter>/` with the
same relative path and a `.yml` suffix:

```yaml
section: "Section and short description"
covers_rule: "ruleName"
expected: "ACCEPT"
notes: []
```

Grammar expectations only assert the ANTLR oracle's ACCEPT/REJECT verdict.
Public `ZOMxxxx` diagnostics are compiler behavior and belong in AST/FileCheck
expectations.

Run grammar conformance directly:

```bash
bash tests/conformance/runners/grammar/run_tests.sh
bash tests/conformance/runners/grammar/run_tests.sh 04-expressions
```

ANTLR build output is written to the build tree by CTest or to
`build/conformance-grammar` when run directly.

## Support Tools

| Tool | Purpose |
|---|---|
| `tools/filecheck.py` | FileCheck-compatible AST, diagnostic, and artifact pattern matching |
| `tools/check-conformance-expectations.py` | Diagnostic and artifact expectation hygiene |
| `tools/decode-built-mir.py` | Semantic Built MIR rendering for single-source artifact oracles |
| `tools/regen-lit.py` | Regenerates AST `.check` expectations from current `zomc --dump-ast` output |
