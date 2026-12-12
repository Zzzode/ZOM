# Engineering Efficiency (Non-Negotiable)

> Applies globally. Engineering efficiency is a first-class, gated project
> metric, not a matter of personal pace. The wall-clock cost of landing one
> logical change must stay roughly constant as the repository and its test
> corpus grow. A workflow whose cost grows super-linearly with project size is
> a defect and must be fixed, not accepted as "the repo got bigger".

---

## 1. Risk-tiered gates, not one uniform heavy gate

The strongest available gate is not always the correct gate. Match the gate to
the blast radius.

| Change class | Required per slice | Full gate timing |
|---|---|---|
| HIR-only, shape-driven, verified zero MIR/LIR/op/codec/ABI change | Directed `ztest` red->green, scoped lit (AST/diagnostics/grammar), affected native package exit code | Full `ctest` 322 + full corpus parity only at a **batch boundary** or pre-push |
| Cross-layer or shared area (LIR, MIR, call ladder arity, ABI, codec, identity) | All of the above **plus** full `ctest` + full parity + `repo-lint` on every change, under the shared-change gate | Every change |
| Docs / non-code | `check-format.py`, `check-english-only.py`, `repo-lint` | N/A |

A **batch** is 2-3 strongly related slices that share one rail and one risk
class. Each slice keeps its own atomic Conventional Commit; the expensive
full-corpus gates run once at the batch boundary, not once per slice. The
"series closeout" language in AGENTS.md already permits this — do not turn every
slice into its own independent full closeout.

---

## 2. Test and build efficiency rules

1. **Enumerate the blast radius before any expensive gate.** Before running a
   full-corpus parity or the 322-test suite, grep every fixture and code site on
   the affected rail/spelling and run a local `run-zomc-package.py --check`
   sweep over them. A one-minute local sweep must find every source whose
   accept/drain status flips; never let a 25-minute full-parity job be the thing
   that discovers an unanticipated flip. The sweep must cover all four fixture
   channels, not just the conformance tree:
   1. conformance corpus plus the AST/diagnostics/grammar expectation dirs;
   2. driver/session `ztest` sources that pin the old drain behavior;
   3. native-run `--run-case` integration packages and their exit codes;
   4. object-emission `--case` / `--reject-case` integration packages.
   Grep the old shape's source pattern across the whole `tests/` tree; a rail
   widening flips every channel that encodes the old accept/drain verdict.
2. **The corpus has a known pathological source.**
   `interface_heritage_over_255_pos_33` is O(n^2) under ASan and takes roughly
   5.5 minutes per pass (about 11 minutes for the process+IR double pass) even
   when it is unrelated to the change. Prefer affected-directory/affected-rail
   parity during development; run the whole corpus only at the batch boundary.
   Do not pay the heritage tax on every slice.
3. **Never re-record the full corpus twice in one slice.** Record process and
   IR serially in one job using the explicit IR snapshot flag
   (`--snapshot tests/coverage/corpus-ir-parity.json`); if the fixture set is
   found incomplete after a record, restore the backup snapshots, finish the
   fixtures, and re-record once — not per correction.
4. **Serialize build and test, and keep one heavy background job at a time.**
   Rebuild first, then test; never rebuild while a test binary is executing (a
   replaced binary invalidates the run). Do not start a second ctest/parity
   while one is running.
5. **Compact at clean milestones.** When a milestone is fully closed and the
   working tree is clean, a new session/context with continuity carried by the
   memory notes is faster than an unbounded single session whose history makes
   every code lookup a re-grep.
6. **Attribute a wall only after a local twin probe.** When a probe on the new
   axis — a cross-module reference, a new type origin, an imported capability —
   drains or crashes, run the same source with the local equivalent before
   claiming the new axis caused it. A local twin that fails identically proves
   the wall belongs to a different rail, and an unchanged local twin doubles as
   the fail-closed control. Mis-attribution costs a rebuild cycle and, worse,
   puts a pre-existing gap in the delivery report as new work.

7. **Link representative consumers of a split static archive.** Enumerate
   which targets call the moved constructors and builder methods. Build
   the smallest executable that exercises each side of the cut, including
   native test fixtures that used to inherit the archive. Use those links
   before the full build to catch stale dependency edges.

8. **Check generated path inventories before building moved sources.** Search
   the original path both with and without its file extension. Search for the
   basename and parent path independently where CMake or a script assembles the
   path from variables. Run the affected generators and architecture checks
   directly before compiling any dependent targets.

9. **Verify changed preconditions in Release.** Inspect debug-only assertion
   arguments for required side effects such as registration, cleanup, and
   sorting. Run the affected test targets under `-DNDEBUG` before repeating
   the full Release suite.

10. **Run source-marker gates after formatting.** Run each affected architecture
    check and its mutation tests against the formatted source before the full
    repo-lint run. Longer namespace qualifiers can wrap declarations and calls
    used by these checks.

11. **Repeat focused diagnostic checks on the final binary.** After changing
    source rejection or suppression, run the affected lit checks alongside
    the focused unit tests before starting a full suite. Check the complete
    diagnostic sequence, including notes, spans and the final error count.

---

## 3. Code-change efficiency and safety rules

These prevent both production defects and the rework that destroys throughput.

1. **Admission predicates across layers must be identical.** The HIR builder's
   capability gate and the HIR verifier's accepted-shape set must widen and
   narrow together, in one atomic change. A builder that emits a shape the
   verifier rejects does not produce a user diagnostic — it produces an
   invariant incident (internal compiler error). Never land a builder change
   without its matching verifier change.
2. **A flag's blast radius spans every shape behind it.** A single flag often
   classifies more than one surface (for example one flag covering both
   arithmetic and relational closures, or one rail covering both the
   expression-body lambda and the block-body function-expression spelling).
   Before widening a flag, enumerate every shape, operator family, and spelling
   that reads it, and confirm each intended flip; otherwise an apparently local
   slice silently changes unrelated fixtures.
3. **Find every copy of a duplicated rule before editing it.** A policy such as
   "the two operands must be distinct parameters" can live in several places
   (one builder check plus multiple verifier paths). Grep the rule, not just the
   nearest occurrence; a partial widening leaves a dead drain or an
   unreachable-then-ICE path.
4. **Prove downstream agnosticism before claiming an HIR-only slice.** Read the
   MIR/LIR lowering to confirm it does not key on the property being changed
   (operand order, operand distinctness, local reuse). When the downstream layer
   resolves each node independently or consumes already-lowered locals, the
   change is genuinely HIR-only; otherwise treat it as a cross-layer change and
   apply the heavier gate.
5. **Re-aim fail-closed sentinels at the next wall; do not delete them.** When a
   rail widening turns an object-emission `--reject-case` (or any drain-pinned
   fixture) green, replace its source with the nearest shape that still drains
   cleanly — typically the next parameter-count or nesting wall — and keep the
   registration in place. Deleting the sentinel leaves the integration layer
   with no proof that the drain still blocks artifact publication; re-aiming
   preserves the fail-closed contract at zero registration churn.

---

## 4. Mandatory per-milestone efficiency retro

After every milestone closeout (and before starting the next slice), answer in
the milestone report:

1. What was the total wall-clock of test/build gates, and what fraction was
   spent on sources unrelated to the change?
2. Did any gate discover something a local one-minute sweep should have caught?
   If yes, add the missing sweep to section 2 and record it in the case log.
3. Was the gate strength matched to the risk class per section 1, or was a heavy
   gate used for an HIR-only change?
4. Did the change touch duplicated rules or a shared flag whose full blast
   radius was not enumerated up front?
5. Is there a concrete process or code change that would make the next similar
   slice cheaper? If yes, file it here or as a tracked task immediately — do not
   merely note it.

Efficiency findings are project knowledge: append durable ones to the case log
below and keep the relevant rule in this file. Repeatedly observed costs
justify infrastructure work (scoped parity, caching, sharding) and should be
raised, not absorbed.

---

## 5. Case log (append-only, evidence first)

### 2026-11 — closure Copy-only slice series (branch rfc0058-b2)

- **E1 — O(corpus) parity tax.** Each nested/sequential/repeated-operand slice
  re-recorded all ~1134 corpus sources twice (process + IR). The unrelated
  `heritage_over_255` O(n^2) source alone cost ~11 minutes per record; a full
  parity cycle was 20-30 minutes and did not shrink as slices shrank to +8/-2
  line changes.
- **E2 — uniform full ctest for tiny changes.** A two-line HIR count-gate
  relaxation still triggered the full 322-test sanitizer suite (~13-15 min),
  identical in cost to the first high-risk slice. Gate strength was decoupled
  from risk.
- **E3 — full-parity rework from unenumerated blast radius (twice).** Widening
  the one-parameter repeated-operand rail flipped not only the intended
  expression-body fixture but also a separate block-body same-operand negative;
  an earlier inner-on-right slice had the same surprise. In both cases a full
  parity run was killed, snapshots restored, fixtures completed, and the entire
  corpus re-recorded — ~25 minutes wasted each time. Root cause: the rail's full
  fixture/spelling set was not enumerated before the expensive gate.
- **C1 — builder/verifier directional asymmetry produced an ICE.** A
  symmetric builder feeding a left-only verifier turned the inner-on-right
  closure from a clean ZOM4099 drain into an invariant incident. Fixed by
  widening builder and verifier atomically and keeping the verifier as the
  backstop (section 3.1).
- **C2 — one flag, two operator families.** `parameterArithmeticClosure`
  classifies both arithmetic and relational closures, so removing its
  distinctness gate admitted `a + a` and `a < a` together; an arithmetic-only
  test plan would have left the relational diagnostics lit failing (section 3.2).
- **C3 — duplicated distinctness rule.** The "two distinct parameters" policy
  lived in one builder and two verifier locations; widening required finding all
  three, and the nested branch correctly retained its own separate guard
  (section 3.3).
- **E4 — two extra flip channels found only by the full 8-minute ctest.** The
  one-parameter repeated-operand widening was swept against the conformance
  corpus and parity snapshots only. The full gate then failed twice more: a
  session `ztest` still asserted the old `(x)=>x+x` ZOM4099 drain, and the
  object-emission `--reject-case` package `reject-closure_consumer` (the same
  shape, `g(41)`) unexpectedly emitted an object. Both were stale drain pins,
  not production defects, but each cost a full-suite cycle to discover. Root
  cause: the sweep covered one of the four fixture channels (section 2.1).
  Fix: the pre-gate sweep now enumerates all four channels; the reject package
  was re-aimed in place at the three-parameter arity wall (one ZOM4099, zero
  incidents, no artifact) per section 3.5 instead of being deleted.

### 2026-11 — RFC 0066 declaration-level intrinsic channel (branch rfc0060-task-runtime)

- **E5 — embedded architecture-gate markers drifted on a canonical codec change
  and survived to the batch boundary.** G0c added the trailing
  `Maybe<CoreIntrinsicRole> intrinsicRole` field to the canonical `OverloadHeader`,
  which rewrote two admission conditions, the golden codec vector (one extra
  none byte), and the domain SHA digest. The producer, verifier, golden
  `ztest` vectors, and generator `--check`/`--self-test` tripwires were all
  refreshed in that commit, but `scripts/check-identity-architecture.py` embeds
  its own independent copies of the admission condition text, the golden codec
  hex, the digest hex, and a self-test negative fixture built from the old
  condition shape. None of those four markers plus the fixture were updated, so
  both `--check` and `--self-test` went red on HEAD and stayed red through G0d.
  They surfaced only at the G0e cross-layer `repo-lint`, the batch-boundary
  gate. A one-minute local `python3 scripts/check-identity-architecture.py
  --check` plus `--self-test` would have caught all five in the G0c change
  itself. Fix: realigned the two admission markers, both golden hexes, and the
  negative-fixture mutation strings to the current source; both modes are green
  and the identity `ztest` binaries pass. Lesson for the next canonical-record
  field: the blast radius of an `OverloadHeader` codec edit includes the
  embedded markers in `check-identity-architecture.py`, not only the generator
  schema and the golden `ztest`s — grep the new field name across `scripts/`
  before calling the slice done.

### 2026-11 — RFC 0062 statement-position scope: parity cost decomposition

- **E6 — the parity bill is a fixed per-invocation checker cost, not one heavy
  source.** A `--record` + `--check` pair over 1213 corpus sources cost 14 min
  51 s on the non-sanitizer build and 69 min 6 s on the sanitizer build (84 min
  total). Measured stage costs on the sanitizer build, `compile` invocations
  through the package runner:

  | Source | `--dump-ast` | `--check` | `--dump-hir` | `--dump-mir` | `--dump-dispatch` |
  |---|---|---|---|---|---|
  | `15-concurrency/scope_block_pos_11` (10 lines, clean) | 0.37 s | 15.4 s | 15.1 s | 15.2 s | 15.3 s |
  | `09-interfaces/interface_heritage_over_255_pos_33` (257 lines) | 1.0 s | 941 s | 830 s | 855 s | 813 s |

  `zomc --version` is 77 ms, so the roughly 15 s every clean module pays is
  post-parse binder/checker work that does not scale with the source: the
  smallest clean positive costs the same as any other clean positive. The
  parity tool runs up to three full invocations per source (`--check`, plus
  `--dump-hir` and `--dump-mir` for clean sources), so 1213 sources x 3 x 15 s
  / 16 workers is about 57 min of the 69 min; JSON comparison is milliseconds
  and the process pool absorbs the scheduling wait. The heritage source adds
  44 min of single-core time (about 4% of the pool's CPU) but sets the tail
  because one worker holds it for three consecutive passes. Fixing the 15 s
  fixed cost — or letting one process serve several dumps — buys back the
  whole curve; another per-source skip rule buys back almost nothing.

### 2026-11 — fixed compile cost attribution (15 s per corpus case)

Bounded investigation, no production code changed. Builds: `build-parity`
(Debug, no sanitizers) and `build-sanitizer`. Inputs: one-module packages with
`fn entry() -> i64 { return 0; }`. All numbers are wall clock of one
`zomc compile` invocation through `tests/tools/run-zomc-package.py`.

**Stage table, 10-line module.** `--dump-ast` stops after parsing; the phase
shares come from `perf record -F 199 -g` on the full `--check` run, translated
by the measured wall clock.

| Stage | parity build | sanitizer build |
|---|---|---|
| whole invocation | 3.28 s | 15.3 s |
| parse (`--dump-ast`) | 0.13 s (4%) | 0.37 s (2%) |
| `parseSources` phase (parse + canonical parsed-source encode/hash/receipt) | 0.41 s (13%) | 1.9 s |
| `bindSources` phase | 2.23 s (70%) | 10.4 s |
| `checkSources` phase | 0.41 s (13%) | 1.9 s |

Inside `bindSources`, the inclusive shares of the whole process are
`VerifyBoundModule::provide` 64%, `MaterializeModuleSkeleton::provide` 32%,
`MaterializeOwnerBody::provide` 24%, `ModuleBindingAllocationPlanQuery::provide`
12%, `BindModuleSkeleton::provide` 11%. The work under those frames is
canonical identity: `ModuleKey::encode` 18%, `CrateKey::encode` 18%,
`admit` 17%, `encodeByteString` 15%, `sha256` 15% (self `compress` 7%),
`CompilationConfigKey::encode` 13%, `normalizeNfc` 13%,
`CanonicalTargetSpecificationKey::encode` 11%, plus decode 10-13% and
`CanonicalParsedModule`/`CanonicalParsedSource`/`CheckerIdentityAuthority`
clones 9-10%. Self time is dominated by SHA-256 compression and byte-vector
construction for the canonical buffers. The sanitizer build is 4.5x the parity
build on the same work.

**Scaling in top-level declaration count** (one module, N empty interfaces plus
the same 3-line function, parity build):

| decls | 0 | 5 | 10 | 25 | 50 | 100 | 200 | 400 |
|---|---|---|---|---|---|---|---|---|
| wall | 3.28 s | 3.52 s | 3.98 s | 5.68 s | 10.7 s | 28.0 s | 93.9 s | 356 s |

The curve fits `t ≈ 3.3 s + 2.3 ms x n^2` within 8% at every point, i.e. a
fixed intercept plus a quadratic term in declaration count. At n=100 the shares
move to `CrateKey::encode` 31%, `ModuleKey::encode` 22%,
`NamedDefinitionInventory::decodeCanonical` 18%, `encodeByteString` 17%,
`sha256` 16%, `NamedItemProvenanceQuery::provide` 14%: per-declaration demands
re-encode and re-decode a key that itself contains the whole module inventory.

**Hypothesis test: "every module re-binds and re-checks the prelude."**
Falsified. Adding `import core::prelude::{Copy, Linear};` to the 3-line module
costs 3.43 s and `import core::task::{Task};` costs 3.38 s, against 3.36 s with
no import at all: binding additional core modules is not measurable, and the
profile contains no query for another module. The cost is a function of the
declaration count of the module being compiled, not of the crates it imports.

**Root cause.** Every query demand on the incremental layer recomputes
canonical identity for the same inputs: it normalizes names (NFC), encodes
`CrateKey`/`ModuleKey`/`CompilationConfigKey`/`CanonicalTargetSpecificationKey`,
hashes the buffer, decodes the stored value, and clones the result. The number
of demands scales with the declaration count of the module, and each encoded
key grows with that same count, which is the quadratic term.

**Candidate fixes** (all touch protected surfaces; none implemented):

1. One process serves the parity sweep's three dumps per source. Change surface:
   a CLI/driver mode that emits check + HIR + MIR from one invocation.
   Effect: removes two of three invocations per clean source, cutting the
   69-minute cross-check pass to roughly a third. Risk: the emitted bytes must
   stay identical; the dumps must stay read-only after checking.
2. Memoize canonical key encoding/hashing per (key, revision) inside the query
   layer. Change surface: identity/query internals, the widest option.
   Effect: attacks `CrateKey`/`ModuleKey`/`CompilationConfigKey`/target-spec encodes,
   18-31% at every size, and the quadratic term. Risk: cache invalidation on
   revision change and determinism of the memoized bytes.
3. Memoize NFC normalization per identifier text, or skip it for ASCII names.
   Change surface: identity internals; small. Effect: 8-13% of both sizes.
   Risk: low, provided the memo key is the exact text and the result is a value.
4. Share one decoded `NamedDefinitionInventory` per module revision instead of
   decoding per declaration. Change surface: binder/query internals.
   Effect: 18% at n=100. Risk: medium; the decoded view must be immutable.

Evidence logs: `/tmp/w6-scope-lowering/m7/perf.data` (n=0),
`perf100.data` (n=100), `scale.log`, `perf-heritage.log`, `perf-dispatch.log`,
`imp0.log`/`imp1.log`/`imp2.log`.

### 2026-11 — canonical identity encode caching and NFC ASCII fast path

Approved fix 2 + 3 of the attribution above, landed as one change. No key
composition, dump content, or diagnostic changed; only the identity/query
encode path.

**What changed.**

1. `CrateKey` and `ModuleKey` cache their canonical bytes: `encodedBytes()`
   encodes once per key object and returns the cached buffer, and `encode()`
   returns an owning copy of it. A key is immutable and its encoding is a pure
   function of its fields, so a changed revision is a different key object and
   can never observe a stale entry. The `sameModule`/`belongsTo` helpers compare
   `encodedBytes()` instead of materializing a fresh owning copy per comparison.
2. `normalizeNfcImpl` answers pure-ASCII input directly. Every ASCII code point
   is a starter with combining class zero and no canonical decomposition, so
   NFC is the identity on ASCII and the decomposition, reordering, and
   composition passes are skipped. That is where the 8-13% `normalizeNfc` share
   went: the hot inputs are target component names such as `x86_64`, `linux`,
   and `gnu`, re-normalized about a hundred thousand times per compile.

**Encode calls, 3-line module, temporary counters (saved patch, not
committed).** `ModuleKey::encode()` 107,271 to 19,654; `ModuleKey::encode()`
nested 123,498 to 36,346; `CrateKey::encode()` nested 170,327 to 80,433;
`CrateKey::encode()` 13,129 to 10,224. `normalizeNfc` stays at about 115,000
calls but each is now an ASCII scan.

**Byte identity.** The fixed canonical codec vector tests for `CrateKey`,
`ModuleKey`, and `SourceFileKey` assert exact encoded bytes and pass unchanged.
The temporary counter dump also printed the SHA-256 of the first 40 encoded
`CrateKey`/`ModuleKey` byte arrays per site: the distinct set is nine keys with
identical digests and identical lengths before and after
(`/tmp/w6-scope-lowering/m7/kd-before-set.txt` vs `kd-after-set.txt`).
Full-corpus `check-ir-parity.py --check --ir --zomc build-sanitizer/bin/zomc`
against the pre-change snapshot is recorded with the change.

**Scaling, eight points, same fixtures, parity build.**

| decls | 0 | 5 | 10 | 25 | 50 | 100 | 200 | 400 |
|---|---|---|---|---|---|---|---|---|
| before | 3.28 s | 3.52 s | 3.98 s | 5.68 s | 10.7 s | 28.0 s | 93.9 s | 356 s |
| after | 2.69 s | 2.65 s | 2.95 s | 4.31 s | 8.06 s | 21.1 s | 71.3 s | 268 s |

Fitting `t = a + b n + c n^2` over the 0/200/400 points: the intercept falls
from 3.28 s to 2.69 s, the quadratic coefficient from 2.15 ms to 1.60 ms, and
the linear coefficient is unchanged (23 ms per declaration). The shape stays
quadratic: the change removes repeated encoding of the same key *object*, while
the verification path still rebuilds keys per declaration, so each new object
still pays one encode. Ratios are unchanged (`t(100)/t(25)` is 4.9 before and
after), which is why a time-ratio guard cannot catch a constant-factor
regression of this work.

Sanitizer build, 3-line module: 15.4 s to 10.9 s.

**Invalidation evidence.** `key/source-key-test.cc` and `key/crate-key-test.cc`
pin the contract: a repeat request returns the same buffer; an owning `encode()`
copy does not alias the cache, so mutating the copy leaves the cached bytes
intact; a clone re-encodes to the same bytes from a different buffer; and a
different key keeps its own bytes while the first key's cache is unchanged.

**Not done.** Fix 4 (one decoded `NamedDefinitionInventory` per module
revision) is untouched. The residual quadratic term is the per-declaration
verification that rebuilds keys, so the next measurement should decide between
sharing the decoded inventory and making the comparison structural instead of
byte-based.

**Regression guard (landed).** A time-ratio assertion cannot catch a
constant-factor regression here, so the guard is count-based and library-only.
`compiler/identity/encode-statistics.h` exposes `noteCanonicalEncodeMiss()`,
`canonicalEncodeMissCount()`, and `resetCanonicalEncodeMissCount()`; the whole
surface exists only in builds without `NDEBUG`, and a release object file
contains no symbol for it. It is test-only: no production path reads the
counter, and there is no CLI flag, so no external contract carries it. The
`CrateKey` and `ModuleKey` `encodedBytes()` miss branches record one miss each.
`session-compiler-session-test` compiles a fixed thirteen-declaration fixture in
process and asserts the miss count stays under twice the measured baseline:
19,935 misses measured on 2026-11-25 (about 1,533 per declaration), bound
39,870. The factor of two is headroom for unrelated pipeline changes that shift
the fixed part of the count slightly; it is small enough that a per-declaration
re-encoding regression crosses it long before it shows up as recovered latency.
Value-level invariants (same buffer on repeat, no aliasing from the owning copy,
clone/other-key independence) stay in the key unit tests.

**Closure and reopening condition.** n=400 costs 268 s; the real corpus module
peak is 14 top-level declarations (p99 = 7, median 1), so at this stage the
residual is acceptable. The quadratic coefficient (1.60 ms per declaration
squared) and the intercept (2.69 s) are pinned by the guard bound above. Reopen
this work when a real module enters the 100-or-more-declaration range, or when
the debug encode-miss counter grows substantially for real sources.

### 2026-11 — cross-module enum discriminants

**Gate cost.** Seven incremental sanitizer builds (the fact-struct header change
rebuilt ~190 targets each time, roughly 3 minutes per build), two full `ctest`
runs at 326 tests / 18.1 minutes each, one failing parity check, one parity
record, and one parity re-check at 1214 sources each. The two `ctest` runs were
the mid-change and final passes of the same tree; only the final one counts as
evidence.

**E6 — incident descriptors by debugger, not by brute force.** The standalone
fingerprint decoder did not finish a single lookup within 120 seconds. A gdb
breakpoint on `BoundedIncidentSet::add` printing `domainValue`, `phaseValue`,
`kindValue`, and `producerValue` resolves one incident in well under a minute and
does not depend on a side script staying in sync with the registry. Use the
breakpoint first; treat the brute-force decoder as a fallback.

**E7 — a contract header change is a wide rebuild.** `signature-facts.h` is
included across the checker and driver, so every edit to the new
`EnumVariantDiscriminant` record rebuilt the graph. Four rebuilds were spent on
the same end state because consumer edits and the contract edit were interleaved.
Batch the contract edit with all consumer edits, then rebuild once, then probe.

**C5 — two "cross-module walls" were pre-existing local walls.** An unread
enum-typed binding as a function's only local, and a match whose scrutinee is a
local expression, both fail identically for a local enum and for an imported one.
Each was first read as a cross-module capability gap, and each cost a probe,
a fixture rewrite, and a rebuild cycle. The local-twin probe (rule 2.6) settles
the attribution in one run.

**D5 — duplicated imported-definition collection.** The requester's imported
definition list was built twice inside `checkSources` with identical dedup loops,
and the checked-facts verifier authorized only the lookup surface. Both sites now
call one helper over the lookup and support surfaces, so a later change to either
surface cannot leave the producer and the verifier disagreeing.

### 2026-12 - Replacing internal IR verification with structure checks

The initial focused Wave 2A sweep covered task, scope, array, and generic
sources. The first full process comparison then exposed two mutating-receiver
capability drains and a shared-receiver self-call whose behavior had been
enforced in the HIR verifier. The lowering builder now owns the two source
capability decisions, and the structure check resolves a self-call through the
enclosing function's receiver.

For replacement of a verifier with source-capability exits, enumerate its
capability rejection sites before deletion and add the corresponding accepting
and rejecting fixtures to the focused sweep. Exercise each matched production
entry point before the full corpus comparison. Use the complete corpus once the
focused cases match the baseline.


### 2026-12 - Isolating immutable package requests

The module graph and Checker now link the immutable package request archive.
The first integration links found two classes of stale transitive dependency.
The module discovery test builds source trees through the full package archive.
The IDE and binding fixtures construct verified package requests through the
immutable request archive. The request constructor belongs with the immutable
records. The source-tree builder stays with package construction, and its
native test links that archive explicitly.

The focused gate for this split includes the module discovery, binding query
adapter, and semantic snapshot facade test executables. Their actual links
exercise the production target edges and the fixture's explicit dependency.

### 2026-12 - Layering the compiler directories

The first sanitizer build reached an extensionless query descriptor owner that
still named the old module-graph input directory. The compiler includes were
already updated, but the schema generator rejected the owner mismatch. A direct
generator run and a search for the extensionless path found the remaining
production and test descriptors in seconds. Run this preflight before starting
the full cross-module build.

### 2026-12 - Consolidating the tool directories

The install-layout test assembled the debugger source path from a fixed
`tools/` prefix and a debugger-specific relative path. A search for the
complete old path missed that caller. The local install-layout run exposed it
and verified the corrected source path with its existing byte checks.

### 2026-12 - Enabling the Release test gate

The first local Release CTest run took 160 seconds and surfaced ten test
failures. Debug-only assertions had hidden required query registration and
canonical manifest sorting under `-DNDEBUG`. The 14-target rerun took six
seconds and narrowed the remaining failures to canonical ordering and a
macOS capability-pipe payload check. Build the touched targets and repeat the
focused Release run after each correction, then run the full gate on the
complete change.

### 2026-12 - Aligning compiler namespace ownership

The focused architecture checks passed before formatting. Clang-format then
wrapped the borrow-evidence lookup declaration, binding query registration,
and module discovery request. Full repo-lint runs reported failures across
three gates and their mutation tests, with the first run taking seven minutes.
Repeating the focused checks after formatting catches changes to these source
markers before repo-lint.

### 2026-12 - Linear consumption on a loop backedge

The focused ownership tests passed after a change to rejected call results.
The first full Release run took 264 seconds and found a missing diagnostic
pair in `linear_twice_loop.check`. The call succeeds on the first iteration.
A later rejected call must preserve the first result's obligation at
`continue`. The focused sweep now pairs the unit regression with the lit
checks for `05-statements/linear_` in both diagnostics and HIR.
