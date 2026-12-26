---
paths:
  - "tests/**"
  - "examples/**"
  - "**/*test*.cc"
  - "**/*test*.zom"
---

# Testing Strategy

ZOM uses two mandatory test layers, one optional (but strongly recommended)
fuzz layer, and a staged formal verification family defined by RFC 0071.
Every non-documentation change must add coverage or explain why the existing
coverage is already sufficient.

| Layer | Tool | Purpose | Runs With |
|---|---|---|---|
| **Unit tests** | `ztest` (harness in-tree) | Low-level behavior of lexer, parser visitors, binder, zc types, utilities | `ctest --preset default -L unittest` |
| **AST / integration tests** | **LLVM lit + FileCheck** (+ regen helper) | End-to-end frontend: compile a `.zom` source and assert on AST dump / diagnostics / bindings | `ctest --preset default -L lit` |
| **Fuzz tests** | `libFuzzer` + checked-in corpora and dictionaries | Lexer, parser, diagnostic fact/provenance/collector/materializer/consumer robustness | CI regression run plus pre-landing stress run |
| **Formal verification (staged RFC 0071)** | CBMC, GenMC, Alive2, TLA+/Apalache or Quint, Lean 4 | Runtime C safety, weak-memory concurrency, lowering equivalence, protocol state machines, core calculus | Staged by RFC 0071 Stage 1 through Stage 5; CI Tier 0 and Tier 1 once each stage lands |

---

## Test Implementation Policy

- Do not write tests in Python, shell, Node.js, or another scripting
  language that assert source text, generated text, or logs through pattern
  matching. Text matching does not exercise the production compiler, runtime,
  or public behavior and is not accepted as regression coverage.
- Do not add tests for repository automation, release, CI, or utility scripts
  unless a concrete behavior and regression risk require coverage. When script
  coverage is necessary, exercise the actual command contract; do not mirror
  its implementation in a test or use source-text assertions.
- Prefer the repository's established, project-language test suites for unit
  tests and end-to-end tests: `ztest` (C++) for unit tests, and LLVM lit +
  FileCheck over real `.zom` sources for source-level end-to-end tests. A
  scripting driver is acceptable only for contracts neither suite can exercise
  directly (process invocation, exit codes, emitted artifacts, external tool
  orchestration), and such a driver must be registered under `tests/tools/`
  and wired directly into CTest with `add_test` (see the existing
  `tests/CMakeLists.txt` CLI driver cases). Source-text architecture, naming,
  spec-drift, and coverage-inventory scripts are not CTest tests; they run in
  the build-free `repo-lint` CI job via `scripts/run-repo-lint.sh`.

---

## Unit Tests (ztest)

### Naming

```
// ✓ Good — descriptive, says what behavior is being tested
ParserTest.ParseErrorDefaultExpressionOperator
LexerTest.ErrorPropagateTokenMatchesEbnf
BindingVerifierTest.ForeignModulePrivateDefinitionIsRejected

// ❌ Bad — generic or terse
TestParser.Test1
CheckCase
runLexer
```

### Coverage Contract

For any non-trivial function `Xxx` in the compiler:

- At least one test for the happy path.
- At least one test for each error / early-return branch (use `ZOMxxxx` code or
  `DiagnosticKind` enum in the assertion — never string-match English output).
- If the function branches on a flag / enum variant / kind — assert every
  combination or document in a comment why the uncovered combinations are
  unreachable (and add `ZC_UNREACHABLE()`).

---

## AST / Frontend Tests (LLVM lit + FileCheck)

Lit tests are the **source of truth** for spec ↔ implementation alignment.
Each AST conformance case has a pure source under
`tests/conformance/corpus/` and a matching lit/FileCheck
expectation under `tests/conformance/expectations/ast/`.

### Required Preamble

Every AST expectation file starts with at least:

```text
// RUN: %zomc compile --dump-ast %corpus/05-statements/example.zom 2>&1 | %FileCheck %s
```

Optional modifiers:

| Modifier | Use when |
|---|---|
| `// RUN: ! %zomc compile --dump-ast %corpus/... 2>&1 ...` | The source is *expected* to exit non-zero (parse error, type error). |
| `// XFAIL: *` | The test currently fails and the root cause is tracked in a finding / issue. `XFAIL` without a linked bug / finding number is rejected. |
| `// REQUIRES: linux` / `// UNSUPPORTED: darwin` | Test targets platform-specific behavior. |

### FileCheck Style

| Construct | Prefer over | Why |
|---|---|---|
| `CHECK-NEXT:` | `CHECK:` on consecutive lines | Catches accidental intermediate nodes. |
| `CHECK-SAME:` | Repeating the same `CHECK:` line with `.`* | Prevents false positives on re-ordered fields. |
| `CHECK-DAG:` only when order is truly arbitrary | Use `CHECK-NOT:` + `CHECK-NEXT:` otherwise | Avoid masking node order bugs. |
| `CHECK: ZOM2011` | `CHECK: {{.*}} error` | Stable across wording changes. |

### After a Parser or Spec Change

Run:

```bash
python3 tests/tools/regen-lit.py \
  tests/conformance/corpus/path/to/test.zom
```

This rewrites FileCheck lines to match the *current* actual output. After
regeneration you **must** read the diff — regeneration is mechanical; approving
the regenerated checks is a human review step. Never land a regenerated lit test
without eyeballing the changed assertions.

### `XFAIL` Hygiene

- An `XFAIL` test must include the finding ID or issue link in the comment:
  `// XFAIL: * — covered by finding ERR-001 (?! token not lexed yet)`.
- Once the underlying bug is fixed, the `XFAIL` marker must be removed in the
  same commit. Do not accumulate permanently-xfailing tests.
- If a `XFAIL` test starts **passing** (i.e. you fixed it accidentally), that's
  still a failure — remove the `XFAIL` marker immediately.

---

## End-to-End Sanitizer Runs

- **All tests run under the `sanitizer` preset by default for CI and local dev.**
- If a sanitizer fires:
  1. Fix the root cause. Do **not** mark the test as `UNSUPPORTED: asan`.
  2. Add a regression test that reproduces the exact crash / UB.
  3. Verify that the regression test fails on `HEAD^` and passes on HEAD.

---

## Coverage

```bash
# Enable coverage at configure time
cmake --preset sanitizer -DZOM_ENABLE_COVERAGE=ON
cmake --build --preset sanitizer
ctest --preset default

# Report
make coverage
```

### Policy

- Coverage for `lexer/`, `parser/`, `ast/`, `binder/`, `checker/`, `type/`,
  `identity/`, `hir/`, `mir/`, and `ir/` must never regress below the baseline
  recorded in the most recent coverage report.
- New compiler source files without >70% line coverage are rejected on review
  unless the code is a pure FFI boundary (tested elsewhere) or infrastructure
  glue whose failure modes are inherently unreachable without mocking.

---

## Formal Verification Contract And Review Red Lines

RFC 0071 Track A defines five staged implementation-verification layers:
Layer 1 CBMC (`tests/formal/cbmc/`), Layer 2 GenMC RC11 and IMM
(`tests/formal/genmc/`), Layer 3 Alive2 and MIR-to-LIR-to-LLVM validation plus
the operational MIR reference interpreter and differential fuzzing
(`tests/formal/alive2/`, `tests/formal/differential/`), Layer 4 TLA+/Apalache
or Quint protocol specifications and trace validation (`docs/formal/specs/`),
and Layer 5 Lean 4 Core Calculus with Alethe/Carcara SMT certificates
(`formal/lean/`). RFC 0067 Track B covers user-program contracts and the
Level 0 through Level 4 ladder; RFC 0053 stays structural LIR verification
only.

These paths, their CMake targets, the unversioned assurance manifest
(canonical path `tests/formal/assurance-manifest.json`), and the
CI Tier 0 (pull request, 5-10 minute lightweight bundles and key Alive2
sampling) and Tier 1 (post-merge and nightly deep runs) jobs do not exist on
`develop` until their RFC 0071 stage lands. Do not describe a staged harness,
target, or job as current until it lands. Stage 0 (commit cf3778d8) registered
the ownership globs (`docs/formal/**`, `formal/lean/**`, `codecov.yml` for
`verification`; `.codex/rules/**` for `task-router`) in
`.codex/subagents/manifest.yaml`; `tests/formal/**` remains covered by the
registered `tests/**` glob. Those directories, formal harnesses, CMake targets,
and CI jobs remain staged and uncreated until their owning RFC 0071 stages
land.

Change triggers:

- `runtime/**` requires the Layer 1 CBMC bundle for changed C units.
- Atomics, memory orderings, futex, channels, `select`, scheduler, task
  lifecycle, or cancellation require Layer 2 GenMC under RC11 and IMM, plus
  Layer 4 when a protocol state transition changes.
- MIR, LIR, or LLVM lowering requires Layer 3a Alive2 and admitted
  MIR-to-LIR-to-LLVM validation plus the Layer 3b differential oracle.
- Concurrency, lifecycle, memory-model, or module-initialization RFCs require
  Layer 4 protocol model checking before `ACCEPTED`.
- Core ownership, borrowing, linear consumption, or drop semantics require a
  Layer 5 Core Calculus update.
- Phase J core library and base containers require RFC 0067 Level 1 and Level 2
  contracts plus the contract lock.

Review red lines (block on violation):

1. **Anti-vacuity and mutation:** every harness has explicit cover or
   reachability properties and a seeded mutation suite that makes the harness
   fail when the verified source is defective.
2. **Explicit TCB and bounds:** every harness, spec, or proof records
   unwinding depth, object assumptions, thread count, memory model, spin or
   step bound, kernel identity, and tool identity digest, and declares its
   modeled stubs.
3. **Fail-closed and zero silent skip:** missing tools, identity mismatches,
   unsupported shapes, timeouts, and bound exhaustion fail or report `unknown`
   with nonzero status. No silent skip or timeout-as-pass.
4. **No substitution:** unit tests, sanitizer runs, lit expectations, and log
   regular expressions are not formal verification evidence.

---

## Test Anti-Patterns (Block on Review)

1. ❌ Tests that assert only on human-readable diagnostic text. Assert on the
   `ZOMxxxx` code or internal incident descriptor first; text is optional.
2. ❌ A test whose only assertion is `EXPECT_TRUE(true);` to make coverage green.
3. ❌ `Thread.sleep(1000)` or wall-clock waits to "let things happen." Use proper
   synchronization primitives or explicit poll loops with bounded timeout.
4. ❌ Flaky tests that are not triaged within 48 hours. If a test is flaky and
   we cannot immediately fix it, **delete the test** per Principle 4 rather
   than let it silently train the team to ignore failures.
5. ❌ Commenting out a failing assertion "to make CI green." Either fix the
   assertion or delete the whole test. No half-alive tests.
6. ❌ Treating `ZOM9900-ZOM9999` as user diagnostics. Those values are
   unassigned; compiler invariants use the internal incident rail.
7. ❌ Presenting a passing bounded harness, model check, or interpreter run as
   unconditional proof without its declared bounds, modeled stubs, tool
   identity digest, and TCB entries.
8. ❌ A formal harness with no cover or reachability evidence, no seeded
   mutation negative test, or a silently skipped tool when the verifier is
   missing.
9. ❌ Claiming `tests/formal/**`, `docs/formal/**`, `formal/lean/**`, CMake
   targets, or CI Tier 0 and Tier 1 jobs exist before their RFC 0071 stage
   lands, or substituting unit tests or log regular expressions for formal
   verification evidence.
