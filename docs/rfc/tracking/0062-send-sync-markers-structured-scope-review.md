# RFC 0062 Review And Implementation Tracker

## Discussion Record

RFC 0062 is the safety gate for the RFC 0061 concurrency roadmap. RFC 0060
admits only non-capturing integer callables through a narrow type-shape
whitelist because no cross-task marker proof exists. The marker machinery that
must carry `Send`/`Sync` already exists and was verified during authoring:

- `core/src/core/marker.zom` defines the empty marker interfaces `Copy` and
  `Linear`, recognized by name; `Send` and `Sync` follow the same shape.
- `compiler/driver/core/marker-authority.h`
  (`VerifiedCoreStandardMarkerAuthority`) resolves named marker definition ids
  and builds a parameterized `MarkerPolicyConfiguration`.
- `compiler/checker/body/marker-proof.cc` `structural()` recursively derives a
  marker over Tuple/Object/FixedArray/enum components and already supports
  `Polarity::Negative` impls; negative marker syntax is exercised by
  `marker_impl_negative_pos_14.zom`.
- Raw pointers of both mutabilities are inside the Copy policy
  (`compiler/driver/core-distribution.cc`), which is why the RFC keeps them
  neither `Send` nor `Sync` rather than reusing a Copy proof.

The structured `scope` lifetime check depends on the RFC 0007 borrow facts,
which remain IMPLEMENTING; the RFC therefore accepts conservative rejection
over unsound admission and records this as an explicit risk.

## Review Tracker

Status: ACCEPTED (2026-11-14). Every required owner recorded `APPROVE` by
Round 3; the per-round verdicts and the disposition of every Round-1
`REQUEST-CHANGES` item are recorded below. `REQUEST-CHANGES` blocks ACCEPTED
until the finding is resolved and re-reviewed.

| Owner | Surface reviewed | Verdict | Date | Evidence / findings |
|---|---|---|---|---|
| lexer-parser | `scope` keyword, grammar production, parser and AST node | REQUEST-CHANGES | 2026-11-14 | MAJOR: (1) EBNF `ScopeExpression ::= 'scope' BlockStatement` is wrong: ch17:443 BlockStatement has NO trailing expression, but the guide example and value semantics need one; use `ScopeBlock ::= '{' StatementList? Expression? '}'` mirroring SpawnBlockStatement (ch17:482) and register in ch17; (2) hard vs soft keyword for `scope` undecided while repo precedents point both ways (unsafe = contextual identifier no keyword kind; spawn/suspend = hard keyword) and the Open Question contradicts 0061:177 which pins "new scope keyword"; decide + conformance sweep. NIT: five-way list misses ch02 concurrency keyword table (02:169-173) and ch17; new SyntaxKind has gen_ast.py -> node-kind.inc boundary and FirstKeyword..LastKeyword obligations not mentioned. No ANTLR PATTERN-001 risk (keyword+{ cleanly hangs off parsePrimaryExpressionAt like match/spawn). Current-code claims TRUE except BlockStatement-value FALSE. |
| binder-checker | marker authority, structural proof, scope lifetime typing | REQUEST-CHANGES | 2026-11-14 | MAJOR: (1) "mechanical parameterized extension" is FALSE - 5 hardcoded Copy/Linear spots: CoreSemanticRole enum (core-distribution.h:34), single-entry Copy-only template guard (core-distribution.cc:305), buildMarkerPolicyConfiguration rejects non-Copy roles + cross-marker rule only maps Linear (marker-authority.cc:94,109-113) but &T:Send iff T:Sync needs Send policy referencing Sync key, sealed 2-marker authority with fixed from()/copy()/linear(), MarkerProofInput hard-extracts copy/linear (marker-proof.cc:404-410) and body-checker only proves Copy (:3074,11299); delete "no new authority type"; (2) Array/Slice/Function rows not derivable: MarkerStructuralSubject has only Tuple/Object/FixedArray/NominalStruct/NominalEnum (signature-facts.h:743-749); heap Array contains a raw pointer so structural gives !Send - needs explicit unsafe positive impl like Rust Vec, plus a new Function structural arm over CheckedCaptureFact (4 CaptureModes exist) or remove from slice 1; (3) scope "existing checker borrow facts" FALSE - LoanFact is MIR-layer (loans.h:24-31, MirEventKey/Point), CheckedFactGroup has no lifetime/borrow group; checker consuming MIR facts violates pipeline; conservative stance is safe but must say borrow captures are rejected until checker-visible region facts land, or gate at HIR/MIR verifier; (4) generic conditional marker impls (`impl<T: Send> Send for Foo<T>`) completely unrepresentable: markerImplRest has no generic/where clause (ZomParser.g4:822-828), builder passes empty generic list (signature-facts.cc:9845-9847), MarkerFact has no constraint field - must add syntax + constrained MarkerFact (reuse CanonicalConstraint::MarkerConstraint:510-514) + coherence section; (5) T:Sync iff &T:Send not machine-enforced (two independent policy entries) - construct Sync ref rule from single source + equivalence ztest. NIT: guide example `&data[0..4]` uses nonexistent range syntax (no Range node, no `..` token). Core engine (named authority, subtree proof, negative precedence, codec, produce/verify) verified sound. |
| concurrency | spawn admission replacement, scope failure propagation | REQUEST-CHANGES | 2026-11-14 | No BLOCKER. MAJOR: (1) static per-handle join emission cannot enumerate dynamic fan-out handles collected in a loop/array; need scope task registry (intrusive list, join-all on exit, runtime change) or drain dynamic spawn this slice + fail-close row; (2) failure/cancel propagation undeliverable on RFC 0060 base (integer Task, no error union, panic=abort kills process before any scope logic; token only in 0064); split contract: this slice only join-before-exit, panic=process death, cancellation deferred; (3) structural Sync soundness needs the no-interior-mutation-through-&T invariant stated (the UnsafeCell:!Sync rule) as a mandatory negative-impl gate for 0063 Sync containers. NIT: non-capturing fn pointers could be Send+Sync rather than blanket !Sync. Marker math (structural, negative precedence, T:Sync iff &T:Send, raw ptr double-negative, &mut never crosses) verified sound. |
| ir-backend | scope HIR/MIR node, verifier symmetry, join lowering | REQUEST-CHANGES | 2026-11-14 | R1 MAJOR: (1) false dichotomy "invariant backstop rather than incident" - invariant backstop IS the incident rail (IrInvariantRejected=0x02); clean user path is builder CapabilityRejected=0x01 -> ZOM4095 (ir-failure.h:119-122, hir-internal.h:92,125); rewrite to checker-publishes/builder-gates/verifier-cross-checks; (2) "verifier reconstructs exhaustive-join" needs path-sensitive dominance analysis that does not exist (lir-verifier.h:93-94 local-only); make it a checker Linear obligation with local verifier cross-check. NIT: scope node is brand-new, needs full 1:1 record/accessors/builder/verifier/dump. |
| runtime-memory | marker interaction with ownership, `&mut`/raw-pointer gate | REQUEST-CHANGES | 2026-11-14 | MAJOR: (1) "only opt-in path = unsafe wrapper positive impl" has NO expressible syntax/fact: marker impls only have Polarity::Positive/Negative (marker-proof.cc:702-709), no unsafe-marker-impl mechanism, and unsafe is an expression block unable to wrap a module-level impl. CONFLICTS with spec-audit who cites declaration-parser.cc:62-70 + unsafe_impl_pos_21.zom as accepting `unsafe impl` - MAIN AGENT MUST READ THE PARSER TO ADJUDICATE before editing. (2) Conditional generic marker impls (the `Mutex<T>: Sync iff T: Send` that 0063 needs) cannot come from structural derivation (which yields iff T:Sync for a T field); existing MarkerFact binds concrete subjects only, no bounded generic impl evidence, RFC 0056 monomorphization ongoing - 0062 must design conditional marker impls or make it an explicit blocking open question. NIT: wording "drives Copy and Linear" is false - only Copy has a policy (core-distribution.cc:305 forces size==1 role==Copy; marker-authority.cc:94 returns none for non-Copy roles); Linear rides explicit facts. Marker table itself verified sound; Send/Sync must use an EMPTY raw-pointer set, not copy the Copy template. |
| spec-audit | chapters 14/15 alignment, no unaccepted parse form | REQUEST-CHANGES | 2026-11-14 | No BLOCKER (spec dir untouched). MAJOR: (1) only RFC lacking explicit "spec never describes unaccepted parse form" per-slice gate sentence that 0063/64/65 have; (2) five-way list incomplete: scope keyword needs ch02 keyword table + ch17 EBNF + ch04, not just ch14/15; (3) CRITICAL naming clash: current spec already publishes Sendable/Shared/SuspendSafe/FfiSafe/TaskBound markers across ch03(:426-427,943-958)/ch04(:485)/ch06(:1171)/ch09(:507)/ch12(:128)/ch16(:219, incl `impl !Sendable` and `unsafe impl Sendable`, with zero implementation producers (wishful drift); RFC must add a naming-adjudication section (Send/Sync replaces Sendable/Shared, map or delete old names) and add all six chapters to impact, no two-name coexistence; (4) unsafe positive opt-in wording contradicts Alternatives; parser already accepts `unsafe impl` (declaration-parser.cc:62-70, fixture unsafe_impl_pos_21.zom, ch17:277) so spell it `unsafe impl Send for Wrapper;` and cite existing production. NIT: close the scope-keyword open question before ACCEPTED (corpus grep shows zero `scope` identifier collision). Also note core-distribution is compiler/source/ not compiler/driver/. |
| verification | marker/scope test plan, parity, fail-close matrix | REQUEST-CHANGES | 2026-11-14 | Harness choices (ztest/lit/native-run/parity) all valid, no text-assertion. MAJOR: (1) no ZOM diagnostic codes allocated for the 5 fail-close rows; (2) only 3 of 5 rejection rows have fixtures (missing referent-ends-before-scope and &mut-crossing); (3) "retained keys byte-identical" wording mismatches check-ir-parity.py which flags any add/remove/change, and existing spawn neg keys will flip; (4) unmeasurable marker-proof perf claim with no perf gate. NIT: plan CTest labels/timeout/lane. |

## Decision Record

ACCEPTED on 2026-11-14. The decision restates the verdicts already recorded in
this tracker; it adds no review that did not happen.

| Owner | Final verdict | Recorded in |
|---|---|---|
| `lexer-parser` | APPROVE | Round-2 table, unchanged by Round 3 |
| `binder-checker` | APPROVE | Round-2 table, confirmed in Round 3 |
| `concurrency` | APPROVE | Round-3 table |
| `ir-backend` | APPROVE | Round-2 table, unchanged by Round 3 |
| `runtime-memory` | APPROVE | Round-2 table, unchanged by Round 3 |
| `spec-audit` | APPROVE | Round-3 table |
| `verification` | APPROVE | Round-3 table |

The RFC frontmatter `approvers` list covers all seven required owners, so the
frontmatter `status: ACCEPTED` and this record agree. Non-blocking follow-ups
recorded by reviewers are carried below rather than silently dropped.

### Round-1 REQUEST-CHANGES disposition

Every Round-1 `REQUEST-CHANGES` item is closed by a recorded re-review. The four
items named in the implementation handoff are the first four rows.

| Owner | Round-1 blocking findings | Disposition |
|---|---|---|
| `binder-checker` | 5 MAJOR: mechanical-extension claim false (5 hard-wired sites); Array/Slice/Function not structurally derivable; scope borrow facts are MIR-layer; generic conditional marker impls unrepresentable; `T: Sync` iff `&T: Send` not machine-enforced | FIXED in the full rewrite: the RFC now enumerates the five sites (Reference-Level Design), keeps dynamic arrays and function values fail-closed until explicit impls and the capture arm land, states that borrowed capture is rejected until RFC 0007 region facts exist, and makes `Sync` derived from the single `Send` reference rule. Verified by the Round-2 `APPROVE`. |
| `concurrency` | 3 MAJOR: static join cannot enumerate dynamic fan-out; failure/cancel propagation undeliverable on RFC 0060; interior-mutability invariant missing | FIXED: Round-2 added the scope task registry, split failure propagation out (panic = process death, cancellation deferred), and added the interior-mutability invariant. The Round-2 registry finding and the Round-3 APPROVE then settled registry ownership and the Linear join-once reconciliation. |
| `spec-audit` | 4 MAJOR: missing per-slice spec gate sentence; five-way list incomplete; `Sendable`/`Shared` naming clash; unsafe positive opt-in contradicted the parser | FIXED: Round-2 rewrote the adjudication (`Send` replaces `Sendable`, `Sync` replaces `Shared`, `SuspendSafe`/`FfiSafe`/`TaskBound` removed-until-producer), completed the five-way list, and adopted `unsafe impl Send for Wrapper;` against the parser's existing acceptance. The Round-2 `SuspendSafe` remainder was closed in Round 3. |
| `verification` | 4 MAJOR: no diagnostic codes; 2 of 5 rejection fixtures missing; parity wording wrong; unmeasurable perf claim | FIXED: Round-2 allocated ZOM4137-ZOM4144 and added the missing fixtures, and Round 3 corrected the parity key enumeration to the three real retained keys and dropped the perf claim to the real benchmark row. |
| `lexer-parser` | 2 MAJOR: `ScopeExpression` EBNF wrong; hard vs soft `scope` keyword undecided | FIXED in the rewrite: the value-bearing `ScopeBlock` mirrors `SpawnBlockStatement`, and `scope` is a hard keyword with a verified zero-collision sweep. |
| `ir-backend` | 2 MAJOR: false invariant-versus-incident dichotomy; path-sensitive verifier demanded | FIXED in the rewrite: checker publishes, builder gates through `CapabilityRejected` 0x01 -> ZOM4095, verifier cross-checks locally; no path-sensitive analysis invented. |
| `runtime-memory` | 1 MAJOR: unsafe positive marker impl had no expressible syntax | FIXED after the reviewer withdrew the premise (the parser already accepts `unsafe impl`, `declaration-parser.cc`, `ZOM4091`); the RFC now spells the form and the empty raw-pointer set. |

### Checkable follow-ups

- [x] Scope AST-only exemptions removed 2026-11-24. `ZomParser.g4` gained
  `| SCOPE LBRACE statement* expression? RBRACE # exprScope` in `primaryExpr`,
  mirroring `unsafeBlockExpr`, and the five scope sources gained grammar
  expectations under `tests/conformance/expectations/grammar/15-concurrency/`
  with `covers_rule: "scope_expr"` and `expected: "ACCEPT"`. The five entries in
  `ALLOWED_AST_WITHOUT_GRAMMAR_CHECKS` and their comment are deleted, so the
  explicit AST-only count drops from 85 to 80.
  Reason (measured 2026-11-24): the blocker was the missing `ZomParser.g4`
  production, not lowering. The lexer grammar declares `SCOPE`, but `primaryExpr`
  listed no scope alternative, so the ANTLR oracle rejected every scope source
  and the grammar runner could only report `FAIL (rejected)`. The earlier wording
  of this item said the grammar entry lands with the checking slice; checking
  landed in slices 5f and 5g and the exemption was still required, which is
  what proved the blocker was the grammar and not the checker.
  Evidence, `build-sanitizer` binary unless named:
  - Grammar runner filtered to the five cases:
    `bash run_tests.sh "15-concurrency/scope"` → `SCOPE_GRAMMAR_RC=0`,
    `TOTAL: 5/5 passed, 0 failed`, each case `PASS … rule=scope_expr`.
  - Full grammar gate: `ctest --preset default -R conformance-grammar` →
    `GRAMMAR_EXIT=0`, `100% tests passed out of 1`.
  - Forward: `check-ast-coverage.py` with the exemptions removed →
    `ASTCOV_RC=0`, "1204 corpus inputs, 1208 AST expectations, 1127 grammar
    verdicts, 80 explicit AST-only checks, 4 explicit extras".
  - Reverse: deleting `scope_block_pos_11.yml` alone →
    `ASTCOV_REVERSE_RC=1`, failure set exactly
    `15-concurrency/scope_block_pos_11.check`; restoring the file →
    `ASTCOV_RESTORED_RC=0` with 80 AST-only checks again. So the grammar
    expectation is what closes each case, and no second case hid behind the
    exemptions.

### Non-blocking follow-ups carried from review

- `concurrency` Round-3 MINOR/LOW: double-join-on-view receiver semantics, step
  5/6 slice ordering, `Task` view `Send`/`Sync` across siblings, and the
  registry allocation dependency on RFC 0063 Slice 0 belong to slices 5 and 6.
- `binder-checker` Round-2 LOW: capture-arm mode sensitivity and
  conditional-impl/negative coherence conflict are stated in the RFC text and
  land with slices 3 and 4.
- `lexer-parser` Round-2 NIT: the generated `node-kind.inc` obligation for the
  new `scope` node is stated in the Test Plan and lands with slice 5.
- `ir-backend` Round-2 NIT: the `scope` node 1:1 landing (record, accessor
  array, builder, verifier, dump) is stated in the Test Plan and lands with
  slice 5.

## Round-2 Re-Review (2026-11-14, after full rewrite)

| Owner | Verdict | Round-1 closure and new findings |
|---|---|---|
| concurrency | REQUEST-CHANGES | All 3 R1 MAJOR + NIT RESOLVED (registry, failure split, interior-mutability invariant, fn markers). NEW MAJOR: scope registry contradicts RFC 0060 Linear join-once Task<T> - appending a Linear handle moves it so the named local cannot also join; registry node ownership, registered/joined entry state, exit-skip-consumed semantics, and temporary-node lifetime in loop fan-out are undefined; also unclear when ZOM4144 can fire if the registry joins all by construction. Needs the registry-owned reference + entry state machine reconciled with the precise-once fact. Static slice must not ship the registry as written. |
| runtime-memory | APPROVE | All R1 items RESOLVED; withdrew its R1 unsafe-impl premise as self-confirmed wrong (declaration-parser.cc:2417, g4:787-794, ZOM4091). Verified the five hard-wired sites and empty raw-pointer set. No new memory-safety/freestanding issue. |
| binder-checker | APPROVE | All 5 R1 MAJOR + NIT RESOLVED against source. 2 LOW (fail-closed region): capture-arm should be mode-sensitive via referenceRules (shared ref needs T:Sync, mut ref rejected); conditional-impl vs negative overlap should stay a coherence rejection error, not silent precedence. |
| lexer-parser | APPROVE | Both R1 MAJOR + NIT RESOLVED (value-bearing ScopeBlock matches ch17:482/g4:1485; hard keyword with zero collision verified; ch02/ch17 listed). NIT: add gen_ast.py -> node-kind.inc and FirstKeyword..LastKeyword obligation to implementation step 5 (0063 already states it). No new token/ambiguity. |
| ir-backend | APPROVE | Both R1 MAJOR genuinely closed; CapabilityRejected(0x01)/IrInvariantRejected(0x02) division now matches production (hir-internal.h:92 vs :134, hir-module.cc:913-916); no path-sensitive verifier invented. NIT: enumerate the scope node 1:1 landing (record struct, VerifiedHirModule accessor array per hir-module.h:666-700, dump()). Cross-RFC NIT: RFC 0060 still says "independently reconstructs" - align at its next revision (not blocking 0062). |
| spec-audit | REQUEST-CHANGES (narrow) | All 6 R1 findings RESOLVED incl full Sendable/Shared adjudication and corrected core::marker path. NEW MAJOR: SuspendSafe adjudication is dangling - 0062 says it folds into 0064 but SuspendSafe appears nowhere in 0064/0061; either define the scheduler-facing property in 0064 or mark it removed-until-producer like FfiSafe/TaskBound. |
| verification | REQUEST-CHANGES (narrow) | Codes 4137-4144 verified free after real max 4136; all 5 fail-close rows now have codes/fixtures; perf claim now points at real incremental-query bench. PARTIAL: parity "named flips" names ZERO concrete keys (real candidates spawn_priority_nocall_reject_neg_01, spawn_priority_wrong_arg_neg_02, spawn_unknown_mod_reject_neg_03). NIT: `ZOM41xx` is a FileCheck literal not a wildcard (use concrete code); per-slice DIAG+emit+lit workflow vs check-diagnostic-coverage.py; native CTest labels/timeout. |

## Round-3 Re-Review (2026-11-14, after targeted fixes)

| Owner | Verdict | Closure |
|---|---|---|
| concurrency | APPROVE | Registry/Linear reconciliation RESOLVED (registry-owned strong ref, non-owning Task view, registered/consumed state machine, reverse join skipping consumed, ZOM4144 only on escaping handles). Non-blocking MINOR/LOW: define double-join-on-view receiver semantics; step5/6 slice ordering; Task view Send/Sync across siblings; registry alloc depends on 0063 Slice 0. |
| spec-audit | APPROVE | SuspendSafe dangling adjudication RESOLVED (now removed-until-producer, no folded name). No new findings. |
| verification | APPROVE after fix | Parity key typo fixed: spawn_priority_wrong_arg_reject_neg_02 -> spawn_priority_wrong_arg_neg_02 (real file). All other R2 items closed. |
| binder-checker | APPROVE (R2 already) | Capture mode-sensitivity and coherence overlap rules confirmed. |
| lexer-parser / runtime-memory / ir-backend | APPROVE (R2) | Unchanged by R3 edits. |

## Implementation Tracker

Slices follow the RFC Implementation Plan steps. A slice is Complete only when a
repository-native test exercises the production path, and the whole RFC is
Complete only when every slice is Complete.

| Slice | Plan step | Scope | State |
|---|---|---|---|
| 1 | 1 and the policy half of 2 | `CoreSemanticRole` gains `Send`/`Sync`, the source policy template carries the `Send` policy and rejects malformed ones, `VerifiedCoreStandardMarkerAuthority` becomes a role-keyed four-marker container, the checker policy configuration derives `Sync` from `Send`, the session discovers all four names, `MarkerProofInput` validates all four, and `core::marker` plus the prelude publish the two new interfaces. | Complete; see slice 1 evidence |
| 2 | 2 | Replace the RFC 0060 integer whitelist with marker-based spawn admission behind ZOM4150-ZOM4153, including the raw-pointer and exclusive-reference rejection rows. | Blocked on the RFC 0060 non-i64 task carrier; see the slice 2 wall |
| 3 | 3 | Generic conditional marker impls: grammar widening, constrained `MarkerFact`, codec, verifier, coherence. | Pending |
| 4 | 4 | Function and closure capture rule over `CheckedCaptureFact`, mode-sensitive. | Pending; function values stay fail-closed until it lands |
| 5 | 5 | `scope` keyword, value-bearing `ScopeBlock`, join obligation fact, builder gate, local verifier cross-check, static-handle slice with ZOM4154-ZOM4157. | Syntax Complete (slice 5a), checking Complete (slice 5e), join obligation Complete (slice 5i); value-position lowering Complete (slice 5n); statement-position lowering Complete (slice 5p); the scope registry remains open |
| 6 | 6 | Scope task registry and dynamic fan-out. | Pending; depends on RFC 0063 Slice 0 per the Round-3 review |
| 7 | 7 | Spec vocabulary rewrite across chapters 03/04/06/09/12/16 plus the 16 conformance corpus fixtures that still spell `Sendable`/`Shared`/`std::marker::*`. | Pending; measured below |

Slice 1 deliberately does not emit a new diagnostic code: no path rejects a
value yet, because spawn admission still runs the RFC 0060 whitelist. The
ZOM4150-ZOM4153 block lands with slice 2, in the same change that emits it.

### D-450 selection measurement (2026-11-23)

The next target was selected from the RFCs that are `ACCEPTED` with no
implementation, using source measures rather than tracker prose:

| Candidate | Measure at this revision | Verdict |
|---|---|---|
| RFC 0062 | `git show HEAD:core/src/core/marker.zom` has 2 marker interfaces and `git log -S 'export interface Send' -- core/src/core/marker.zom` is empty; `CoreSemanticRole` has 2 roles; `VerifiedCoreStandardMarkerAuthority::from` takes exactly one `copy` and one `linear` pair. The RFC is also the named prerequisite for slice 5c. | Selected |
| RFC 0045 | `grep -rli 'debugadapter\|\bDAP\b' compiler utils tests` returns 0 files. The symbols are absent, but the RFC introduces an entire debug-adapter product surface rather than a compile-path slice. | Not selected: scope |
| RFC 0049 | `grep -rln 'MatchExpression' compiler/hir compiler/mir compiler/lir` returns 0 files, while `ExhaustivenessFact` exists only in checker inference. Exhaustive match lowering has no producer at any IR layer. | Not selected: no bounded first slice |
| RFC 0050 | `grep -rln 'CrossStageRevision' compiler` returns 0 files. | Not selected: identity-scope cutover with no consumer to exercise |
| RFC 0048 | Five `compiler/hir/build/lower-expr-*.cc` producers plus the recursive builder already exist. | Not selected: largely implemented, no absent symbol to add |

### Vocabulary migration measurement

`grep -rn 'Sendable\|SuspendSafe\|FfiSafe\|TaskBound\|\bShared\b'
docs/spec/chapters/` reports 36 occurrences across chapters 03, 04, 06, 09,
12, and 16, and `grep -rn 'Sendable' tests/conformance/corpus/` reports 16
fixture lines whose AST expectations pin the old names. Slice 7 rewrites both
sides in one change; shipping the chapters alone would leave the two-name
coexistence the RFC forbids, so the rewrite is not split across slices.

### Slice 1 evidence (2026-11-24)

Production files changed:

- `compiler/source/core-distribution.{h,cc}`: `CoreSemanticRole` carries `Send`
  and `Sync`; the initial template carries `Copy` and `Send` and validates both
  shapes; the standard template rejects a Copy-only template, a `Send` policy
  that admits raw pointers, a `Send` policy whose reference rule names any role
  other than `Sync`, and a `Send` policy with no reference rule.
- `compiler/driver/core/marker-authority.{h,cc}`: `CoreStandardMarkerBinding`
  and a role-keyed `VerifiedCoreStandardMarkerAuthority::from` over exactly four
  distinct roles; `buildMarkerPolicyConfiguration` resolves every template role
  and derives the `Sync` policy from the `Send` policy with the marker identity
  swapped.
- `compiler/driver/session/compiler-session.cc`: the core bootstrap discovers
  all four names and seals them; every standard marker's owning module joins the
  authorized prelude set.
- `compiler/checker/body/{marker-proof.cc,body-checker.cc}`,
  `compiler/mir/built-mir.cc`,
  `compiler/ownership/overlay/ownership-event-overlay.cc`: the proof input
  validates all four sealed identities and the existing call sites ask for the
  `Copy` role by name.
- `core/src/core/marker.zom`, `core/src/core/prelude.zom`: `Send` and `Sync`
  interfaces plus the prelude re-export.

Fixture and distribution updates required by the two new core interfaces:

- `core/SHA256SUMS` is regenerated; only `src/core/marker.zom` and
  `src/core/prelude.zom` change digests, and the `core-source-install-layout`
  integration test verifies the installed bytes against that manifest.
- Two tests pin the number of staged core definitions:
  `query-binding-active-definition-authority-session-test` (3 -> 5, four marker
  interfaces plus the user definition) and `compiler-session-package-test`
  (2 -> 4, the four marker interfaces). Both now state why the count is what it
  is instead of leaving a bare number.

Native evidence:

- `core-core-distribution-test`, 5 cases: template shape and canonical
  round-trip, plus the four rejection branches. Log
  `/tmp/zom-w6/0062-t-core-dist.log`.
- `body-marker-proof-test`, 17 cases, two new: Send/Sync structural proof over
  primitives, tuples, nominal structs, shared references, raw pointers, and
  exclusive references; and the equivalence that `&T: Send` and `&T: Sync` hold
  exactly when `T: Sync`. The fixture now builds its policy through the
  production `buildMarkerPolicyConfiguration`, so the tests exercise the same
  configuration the session publishes.

Behavior: `impl Send for T {}` / `impl Sync for T {}` are now recorded against
real core marker definitions, structural derivation answers for the documented
matrix, and the RFC 0060 spawn whitelist is unchanged, so no acceptance decision
moves in this slice.

Measured module-graph behavior: a prelude carrying two separate re-export
clauses for the same base path (`export core::marker::{Copy, Linear};` followed
by `export core::marker::{Send, Sync};`) fails module-graph input staging with
an internal `QueryContractViolation` incident instead of a diagnostic; the
prelude now uses a single clause. This is a module-graph deduplication question
owned by `module-system`, recorded here because it was found on this path.

### Slice 1 gate evidence (2026-11-24)

- Build: `cmake --build --preset sanitizer` -> `BUILD_RC=0`, log
  `/tmp/zom-w6/0062-build15.log`.
- Full test gate: `ctest --preset default --output-on-failure` -> `CTEST_RC=0`,
  326 of 326 passed in 1251.18 s, log `/tmp/zom-w6/0062-ctest7.log`.
- Repository lint: `scripts/run-repo-lint.sh` -> `REPOLINT_RC=0`, log
  `/tmp/zom-w6/0062-repolint2.log`.
- Corpus parity, IR channel:
  `python3 scripts/check-ir-parity.py --check --ir --zomc
  build-sanitizer/bin/zomc --snapshot tests/coverage/corpus-ir-parity.json
  --jobs 16` -> `PARITY_RC=0` (1199 sources byte-parallel), log
  `/tmp/zom-w6/0062-parity-ir3.log`.
- Corpus parity, default snapshot: refreshed from the same recording and
  compared key by key against the previous recording instead of by a second
  full run. The confirmation run was started at 06:17 and produced no output
  for 45 minutes, so it was stopped; it would only compare the recording with
  itself. The evidence for this snapshot is the recorded comparison below.

Two gate findings were fixed rather than waived:

- `core-source-install-layout` failed on `Digest mismatch for
  src/core/marker.zom`. `core/SHA256SUMS` is a checked-in manifest of the
  installed core bytes, so it was regenerated; only `src/core/marker.zom` and
  `src/core/prelude.zom` change digests, and the test passes again.
- `check-compiler-session-architecture.py` rejected the new authority accessors
  for using a raw invariant assertion in `compiler/driver/core/`. The accessors
  now index by a closed `switch` over the four roles, so no assertion macro is
  needed and the session-architecture gate passes.

Parity snapshot refresh: the checked-in IR snapshot was recorded on 2026-11-18
and predated ten `task_*` corpus fixtures added by earlier RFC 0060 slices; the
default process snapshot was recorded on 2026-11-22 and predated six of them.
Both are re-recorded on this revision. Key-level comparison of the old and new
recordings: 1189 keys retained, 10 added, 0 removed, 0 `exitCode` changes, 0
process-output hash changes, and 217 `hirSha256`/`mirSha256` changes. The IR
hashes move because `core::marker` now declares four interfaces instead of two,
which shifts the definition slots that HIR and MIR records embed; the
accept/reject decision and the rendered diagnostics of every retained corpus
source are byte-identical.

### Slice 5a: scope syntax landed (2026-11-24)

The parser now accepts `scope { StatementList? Expression? }` and publishes a
`ScopeExpression` node carrying a `BlockStmt` body. The keyword was appended to
the end of the keyword run instead of being sorted into it, because every
existing kind keeps its numeric value that way and the canonical tree bytes and
the identities derived from them stay stable. The node id is `0x09D`, inside the
generated Expression range `0x280-0x2bf`; an id outside that range is rejected
by `verifySchema` as `InvalidAstSchema` because the generated `isExprKind`
predicate is a numeric range check.

Five-way alignment: `ZomLexer.g4` gains `SCOPE`, chapter 02 lists `scope` in the
concurrency keyword table, chapter 17 gains `ScopeExpression` and `ScopeBlock`,
and chapter 15.7 states exactly what is implemented: the parser accepts the
form, and type checking, the join obligation, IR lowering, and runtime scope
semantics are not implemented yet, so a scope reaches the checker's
unsupported-expression drain and is rejected with `ZOM4098`.

Evidence: `conformance-ast` case
`15-concurrency/scope_block_pos_11.check` passes (parses to
`ScopeExpression -> BlockStmt`); `conformance-grammar` passes with no scope
entry, because that runner requires full-frontend acceptance and a positive
grammar entry therefore lands with the checker slice. `zomc compile --check` on
a scope sample reports `ZOM4098`, not an internal error.

Diagnostic allocation corrected: the RFC table originally allocated
`ZOM4137-ZOM4144`, but this branch already uses `4137-4139` for RFC 0066
intrinsic errors and `4140-4149` for RFC 0066 task join/spawn notes
(`compiler/diagnostics/defs/diagnostics-checker.def`). The eight codes now live
at `ZOM4150-ZOM4157`, are defined in the checker catalog, and are reserved in
`tests/coverage/diagnostic-reservations.json` until their emitting slices land.
`check-diagnostic-coverage.py --check` reports 261 defined, 224 emitted, and 37
reserved.

### Parity feedback loop (2026-11-24)

Parity runs against a local non-sanitizer `zomc` so the feedback loop does not
pay the ASan/UBSan slowdown. `cmake --preset debug` does not produce one on this
host: the preset inherits no compiler, CMake selects `/usr/bin/c++` (GCC 12.2),
and that compiler is rejected by the project's own version guard. The working
recipe mirrors the `sanitizer` preset with sanitizers off and an explicit
clang plus the LLVM backend the sanitizer build enables:

```bash
cmake -S . -B build-parity -G Ninja \
  -DCMAKE_CXX_COMPILER=/usr/bin/clang++ -DCMAKE_C_COMPILER=/usr/bin/clang \
  -DCMAKE_BUILD_TYPE=Debug \
  -DZOM_ENABLE_ADDRESS_SANITIZER=OFF -DZOM_ENABLE_UNDEFINED_SANITIZER=OFF \
  -DZOM_ENABLE_PERFORMANCE_TESTS=OFF \
  -DLLVM_DIR=$HOME/toolchains/llvm22/lib/cmake/llvm -DZOM_ENABLE_LLVM_BACKEND=ON \
  -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=/home/linuxbrew/.linuxbrew/bin/ld"
cmake --build build-parity --target zomc -j 16
```

The binary is `build-parity/bin/zomc` (clang, no `-fsanitize`), and the parity
command names both the binary and the snapshot explicitly:

```bash
python3 -I scripts/check-ir-parity.py --check --ir \
  --zomc build-parity/bin/zomc \
  --snapshot tests/coverage/corpus-ir-parity.json --jobs 16
```

Measured on one corpus source through the package harness, the sanitizer binary
takes 19.9 s and the non-sanitizer binary takes 4.4 s, so the loop is about
4.5x shorter per source.

### Slice 2 measured wall (2026-11-24)

Marker-based spawn admission cannot replace the RFC 0060 integer whitelist
before the task carrier widens past i64. The pre-pass
`rejectTaskIntrinsicWhitelistViolations` (`compiler/checker/body/body-checker.cc`)
admits a spawn only when the entry signature is exactly one i64 parameter to an
i64 result, and the ordinary argument conformance runs before any task fact, so
every value that crosses a task boundary today is i64 and provably `Send`.
`ZOM4152` and `ZOM4153` are therefore unreachable by construction:
`tests/conformance/corpus/04-expressions/task_spawn_raw_pointer_arg_neg_75.zom`
is an argument-type mismatch (`ZOM4009`), never a task admission rejection.
Removing the i64 requirement without a non-i64 carrier emits `ZOM4150`-`ZOM4153`
correctly but hands HIR a value shape it cannot lower, which is the
checker-widening-before-lowering failure mode this repository has already paid
for. Slice 2 is blocked on the RFC 0060 carrier widening, not on marker work.

### Slice 5b measured wall (2026-11-24)

Probes against the non-sanitizer binary localize what the scope slice still
needs. None of the three shapes below reaches HIR today:

| Probe | Result | Blocking layer |
|---|---|---|
| `fn main() { scope { let x = 1; }; }` | `ZOM4098` at the `scope` keyword | HIR builder: expression statements have no lowering for `ScopeExpression` |
| `fn main() { let v = scope { let x = 1; x }; }` | `ZOM4098` at the trailing `x` | HIR builder: a block's trailing expression has no lowering |
| `fn main() { { let x = 1; } }` | `ZOM4099` at the function | HIR builder: a bare nested block statement has no shape |

A bare nested block already drains generically, so the scope slice is not a
small arm on an existing block path: it needs a body shape that carries a nested
statement block, and the value form additionally needs a block trailing
expression. `ZOM4157` is also not a simple "handle was never joined" check: per
RFC 0062 section "The scope expression" the scope exit joins every registered
child, so the code fires only when a handle escapes the scope without entering
the registry, which requires the registry from slice 6 plus the HIR join set
cross-checked by the verifier. The slice therefore stays blocked on the registry
slice rather than on the keyword, which is why the syntax landed first.

### Slice 5a parity refresh (2026-11-24)

Adding `ScopeExpression` to `compiler/ast/schema.yml` is an identity change for
every module, not only for scope sources: `ParsedModuleReceipt::compute`
(`compiler/binder/graph/parsed-module.h`) hashes the parser schema digest and the
AST schema dump, so the `parsed` receipt of every module moves and the HIR and
MIR dumps that embed it move with it. The refresh is therefore expected, and the
evidence separates the identity movement from a behaviour change: comparing the
previous snapshot with the newly recorded one over the 1199 retained keys shows
zero `exitCode` changes and zero process-channel `sha256` changes, exactly the
217 accepted sources changing `hirSha256` and `mirSha256` (the same 217 records
that carry IR fields), the 982 rejected sources keeping their record unchanged,
and one added key, `15-concurrency/scope_block_pos_11.zom`.

Recording used the non-sanitizer binary named above (858 s, 1200 sources); the
committed snapshot is `tests/coverage/corpus-ir-parity.json`.

### Slice 5c checker wall (2026-11-24)

The checker treats a `scope` body as opaque, so no scope obligation can fire
before statement typing reaches the block. Three probes against the
non-sanitizer binary show the same cause from three directions:

| Probe | Result |
|---|---|
| `scope { let x: i64 = true; }` | only the HIR drain `ZOM4098`; no `ZOM4009` |
| `scope { let task = spawn compute(true); }` with a non-i64 entry | only `ZOM4098`; the RFC 0060 whitelist never runs |
| `scope { let task = spawn compute(21); }` | only `ZOM4098`; no join-once obligation |

The mechanism is location-specific. `isExpression`
(`compiler/checker/body/body-checker.cc`) enumerates the expression kinds that
produce node requirements and does not list `ScopeExpression`, so the body
produces no requirements: no node types, no `Spawn` requirement, and therefore
no join-once handle (that analysis keys on the typed handle local). The same
absence explains why the join obligation cannot be re-derived structurally: the
whitelist itself is driven by the `Spawn` requirement group, and duplicating its
admission logic in a new AST walk would put a second admission rail beside the
one the IR contract requires the builder to consume.

A prototype of the scope-child analysis was implemented, built, and probed
during this slice; it stayed inert for exactly this reason, and it was reverted
rather than landed as unreachable code.

Two paths forward, both feature-sized:

- **Option A: type scope bodies in the checker.** Add `ScopeExpression` to the
  expression classification, walk the body block as a nested statement scope,
  and thread the block's value (the trailing expression, or unit). Every
  existing checker mechanism then applies inside the scope unchanged: the
  whitelist, the join-once handle tracking, and the marker proofs, so `ZOM4157`
  becomes enforceable with RFC semantics and the rest of slices 2 and 4 unblock.
  Cost is the nested-statement typing mechanism, which lives only in
  `body-checker.cc` and needs its own test ladder; it changes no existing
  source because no corpus source contains `scope`.
- **Option B: keep scope bodies opaque.** `ZOM4157` stays reserved, slice 5
  stays blocked, and the syntax landed in slice 5a remains parse-only. No new
  mechanism, no drift, but the RFC's join obligation stays unimplemented.

### Slice 5a repo gates (2026-11-24)

The syntax slice landed before its repo gates ran, and the first full
`run-repo-lint.sh` pass after it reported two gaps: the lexer architecture check
required a static-token round-trip case for `ScopeKeyword` in
`tests/unittests/compiler/lexer/lexer-inventory-test.cc`, and the parser
coverage check required production entries for `ScopeBlock` and
`ScopeExpression` in `compiler/parser/parser-coverage.yml`. Both are fixed in
`3731ccbe`; the inventory case passes and the parser coverage check now reports
248 syntactic productions.

Cross-build verification: the refreshed snapshot, recorded by the
non-sanitizer binary, reproduces byte-parallel under the sanitizer binary that
`tests/coverage` gates use (`PARITY_RC=0`, 1200 sources, 3486 s; the wall clock
includes concurrent local builds that shared the host).

A one-line experiment confirmed that expression-kind membership is not the only
gate: adding `ScopeExpression` to `isExpression`, rebuilding, and re-running the
three probes changed nothing. The requirement pipeline still publishes no
`NodeType` or `Spawn` requirement for anything inside a scope body, so the
checker pre-passes never see a scope child. The experiment was reverted; the
missing piece is descent plus statement typing, not a membership entry.

The AST coverage gate needs one explicit exemption for the same reason: the
grammar runner requires full-frontend acceptance, and every scope source stops
at the HIR drain. The exemption is reversible and was reverse-verified on
2026-11-24 by deleting the entry and re-running the gate:

```bash
python3 -I tests/conformance/tools/check-ast-coverage.py   # entry removed
# AST conformance coverage check failed.
# AST checks without grammar expectation or explicit allowlist (1):
#   - 15-concurrency/scope_block_pos_11.check      (exit 1)
```

Exactly one case fails, so the exemption covers nothing else. With the entry
restored the gate reports 1200 corpus inputs, 1204 AST expectations, 1122
grammar verdicts, 81 explicit AST-only checks, and 4 explicit extras. The
removal checklist item lives under "Checkable follow-ups".

The short-circuit is sharper than "no requirements inside the body": in a body
that contains a `scope`, no other checker diagnostic is reported at all. A
source with `let bad: i64 = true;` on the statement before an empty `scope`
reports only `ZOM4098` for the scope, while the same source with an empty bare
block reports `ZOM4009` for the mismatch and nothing else. So the presence of a
scope suppresses the entire body analysis of that function, which is why the
whitelist, the join-once obligation, and ordinary type errors are all silent
together. The first concrete step of Option A is therefore to trace where
`UnsupportedExpressionStatement` is raised before the body pass and make that
path admit a scope whose body the checker types; only then can the scope
obligation be emitted.

### Gate evidence (2026-11-24)

Every number below comes from a run whose log and exit code were kept.

| Gate | Command | Result |
|---|---|---|
| Build | `cmake --build --preset sanitizer -j 16` | `BUILD_RC=0` |
| Full suite | `ctest --preset default` | `CTEST_EXIT=0`, 326/326 passed, 1399 s |
| Repo lint | `bash scripts/run-repo-lint.sh` | `REPOLINT_RC=0`, 42 checks |
| Parity record | `check-ir-parity.py --record --ir --zomc build-parity/bin/zomc --snapshot <new>` | 1200 sources, 858 s |
| Parity cross-build | `check-ir-parity.py --check --ir --zomc build-sanitizer/bin/zomc --snapshot tests/coverage/corpus-ir-parity.json` | `PARITY_RC=0`, 1200 sources byte-parallel, 3486 s |
| Diagnostics | `check-diagnostic-coverage.py --check` | 261 defined, 224 emitted, 37 reserved |
| Format | `check-format.py --path <changed file>` | clean |
| English-only | `check-english-only.py --check` | clean |
| AST coverage | `check-ast-coverage.py` plus the reverse verification above | clean, exemption exact |

The first full suite run reported 283/284 with `conformance-ast-coverage` as the
single failure; that gate is the AST-only exemption recorded above, and the
second full run after the fix passed all 326 tests.

### Slice 5d: scope suppresses checker diagnostics module-wide (2026-11-24)

Directed probes for the Option A vertical slice, all run through
`python3 -I tests/tools/run-zomc-package.py --zomc build-parity/bin/zomc compile --check <file>`:

| Source | Diagnostics |
|---|---|
| `fn a() { let bad: i64 = true; }` and `fn b() { scope { }; }` | `ZOM4098` for the scope only (exit 1) |
| same, `b` uses a bare block `{ }` | `ZOM4009` for `bad` (exit 1) |
| same, `a` calls an undefined function | `ZOM3001` for the call (binder stops first) |
| `let bad: i64 = true;` before an empty `scope` in one function | `ZOM4098` only |

So a single `scope` anywhere in the module suppresses every checker source
diagnostic for that module while the checker itself reports success: the
pipeline reaches HIR, which then drains `ZOM4098`. A binder-stage error still
reports because the pipeline stops at bind. Replacing the scope with a bare
block does not suppress anything, so the suppression is specific to
`ScopeExpression` and not to "any unsupported statement".

Next steps for the vertical slice, in order:

1. Determine what `BodyChecker::check` returns for the two-function probe. The
   three candidate outcomes have different fixes: `CheckedFactsCandidate` means
   the checker really skipped the body work, a source rejection means the
   diagnostics were dropped downstream, and an invariant rejection means the
   module reported success on a failed fact gate.
2. If the checker skipped the body work, find the module-wide gate that trips on
   `ScopeExpression`. The annotation conformance loop runs over
   `ownerLocalBindings()` and is not scope-aware, so the gate is upstream of it:
   either the production-site classification or the requirement inventory.
3. Only then add scope body typing: classify `ScopeExpression` as a production,
   type its block as a nested statement scope, and take the value from the
   trailing expression or unit.

The suppression has a code location. The annotated-local conformance loop
(`compiler/checker/body/body-checker.cc`, the loop that compares
`ownerLocalInitializerDeclaredType` against the initializer's node type) emits
the mismatch only through `ZC_IF_SOME(initializerSite, initializerProductionSite)`
and silently `continue`s when the initializer has no production site:

```cpp
const auto initializerProductionSite =
    productionSite(input.requirements.impl->productionSiteValues.asPtr(), initializer);
ZC_IF_SOME(owner, ...) { ZC_IF_SOME(ownerOrdinal, ...) {
  ZC_IF_SOME(initializerSite, initializerProductionSite) {
    return attachRecoveryLedger(rejectTypeMismatch(initializerSite, ownerOrdinal, ...));
  }}}
```

So the module reports success because the diagnostic is dropped at a silent
skip, not because the type comparison failed. A `scope` anywhere in the module
makes the initializer lack a production site; a bare block does not. The next
change is therefore to find why the production-site set loses entries when a
`ScopeExpression` is present, restore them, and then give `ScopeExpression` its
own production so its block is typed as a nested statement scope.

### Slice 5e: scope body analysis landed (2026-11-24)

Root cause: `SurfaceAdmissionBuilder::admit` (`compiler/ownership/admission/`)
runs before the checker over each bound module and rejects the *whole module*
with `SurfaceSyntaxKind::ExpressionStatement` -> `ZOM4098` when any expression
statement is unadmitted. A `ScopeExpression` was unadmitted both as a statement
and as the trailing expression of its own block, so every diagnostic for that
module was suppressed at the surface gate, not lost by the checker.

The fix admits a `scope` expression statement and skips the interior of the
scope in the surface walk, exactly like the existing unsafe-block skip: the
block is a nested statement scope whose trailing expression is its value, the
checker types it, and lowering stays a later slice.

Probe commands, exit codes, and diagnostic sets (all run as
`python3 -I tests/tools/run-zomc-package.py --zomc build-parity/bin/zomc compile --check <file>`;
the harness mirrors the compiler exit status):

| Probe | Before | After |
|---|---|---|
| `let v = scope { let bad: i64 = true; bad };` | `ZOM4098`, rc=1 | `ZOM4009 Type mismatch: expected i64, got bool`, rc=1 |
| type error in `a`, empty `scope` in `b` | `ZOM4098`, rc=1 | `ZOM4009`, rc=1 |
| type error in `a`, bare block in `b` | `ZOM4009`, rc=1 | `ZOM4009`, rc=1 (unchanged) |
| type error in `a`, no block in `b` | `ZOM4009`, rc=1 | `ZOM4009`, rc=1 (unchanged) |
| non-i64 spawn entry inside a scope | `ZOM4098`, rc=1 | `ZOM4095` + `ZOM4148`, rc=1 |
| unjoined child inside a scope | `ZOM4098`, rc=1 | `ZOM4095` + `ZOM4148`, rc=1 |
| valid scope `15-concurrency/scope_block_pos_11.zom` | `ZOM4098`, rc=1 | `ZOM4099`, rc=1 |
| non-i64 spawn entry outside any scope | `ZOM4095` + `ZOM4147` | unchanged |

Two consequences for the remaining slices. First, the checker now reaches the
scope body, so the child-join obligation and the spawn whitelist are live again
inside a scope; the join-once pre-pass already reports `ZOM4148` there, and the
dedicated `ZOM4157` still waits on the registry semantics. Second, the valid
scope's capability drain moved from `ZOM4098` (surface) to `ZOM4099` (HIR), so
chapter 15.7 and the slice 5b note that name `ZOM4098` were corrected.

Parity impact, recorded here because the snapshot is refreshed at slice
closure: the corpus gains `15-concurrency/scope_body_type_mismatch_neg_14.zom`
(one new key, a diagnostics expectation asserting `ZOM4009`), and the process
channel of `15-concurrency/scope_block_pos_11.zom` changes from `ZOM4098` to
`ZOM4099` because a body with no checker error now reaches the HIR drain. Every
other key keeps its recorded channel; no source without `scope` changes
behaviour.
### Slice 5f: scope body typed with a unit value (2026-11-24)

A scope body is now a nested statement scope. `ScopeExpression` joins the
expression classification, is classified as its own value production
(`BodyProductionKind::ScopeValue`), and carries a `NodeType` requirement, so the
checker types the block's statements and reports ordinary diagnostics inside it.

Step 1 value rule: the scope value is unit. The tail-expression value is the next
step and is deliberately not implemented here.

The situs of the earlier internal compiler error is the production-site stage
loop. Its fallback branch hands every site whose type is not yet produced to the
scalar-literal emitter, and that emitter rejects a node kind it does not handle
with a Body-stage `MissingRequiredFact` invariant (incident
`5e7b22d0356dcf86536294f234ff085e`). Producing the scope's unit type inside that
same loop, in a dedicated `ScopeValue` branch, keeps the emitter away from the
scope node and removes the incident. Producing it afterwards, in a separate
reverse-order loop, is what failed: the stage loop had already reached the site.

Probes, run as
`python3 -I tests/tools/run-zomc-package.py --zomc <binary> compile --check <file>`,
with `build-parity/bin/zomc` and `build-sanitizer/bin/zomc` agreeing:

| Probe | Before | After |
|---|---|---|
| `15-concurrency/scope_block_pos_11.zom` | incident | `ZOM4099`, rc=1 |
| `let v: bool = scope { let x: i64 = 1; x };` | incident | `ZOM4009`, expected bool, got unit, rc=1 |
| `let v: i64 = scope { let x: i64 = 1; };` | incident | `ZOM4009`, expected i64, got unit, rc=1 |
| `15-concurrency/scope_body_type_mismatch_neg_14.zom` | `ZOM4009` | unchanged |
| `let v = scope { let bad: i64 = true; bad };` | `ZOM4009` | unchanged |

Regression: the directed subset
`ctest --preset default -R "ownership|surface|conformance-ast|conformance-grammar|conformance-diagnostics"`
passes 37/37 (`DIRECTED_EXIT=0`) on the sanitizer tree.

Next step for the value rule: replace the unit branch with the block's trailing
expression type (unit when the block has no trailing expression), and add a case
`let v: bool = scope { let x: i64 = 1; x };` that must report `ZOM4009` with
`expected bool, got i64`.

### Slice 5g: scope value from the trailing expression (2026-11-24)

The value rule is now the block's trailing expression type, with unit when the
block has no trailing expression. The tail site is a child of the scope, so its
fact does not exist yet when the production-site stage loop reaches the scope
site; the `ScopeValue` branch therefore resolves the tail type directly, from the
fact map first and from the owner-local annotation for an identifier tail. The
scalar-literal emitter is never consulted for a scope node, which keeps the
producer-side decision established in slice 5f.

Probes, run as
`python3 -I tests/tools/run-zomc-package.py --zomc <binary> compile --check <file>`
with `build-parity/bin/zomc` and `build-sanitizer/bin/zomc` agreeing:

| Probe | Result |
|---|---|
| `let v: i64 = scope { let x: i64 = 1; x };` | `ZOM4099` only, no type error, rc=1 |
| `let v: bool = scope { let x: i64 = 1; x };` | `ZOM4009`, expected bool, got i64, rc=1 |
| `15-concurrency/scope_block_pos_11.zom` | `ZOM4099`, no incident, rc=1 |
| `15-concurrency/scope_body_type_mismatch_neg_14.zom` | `ZOM4009`, unchanged |

Regression: the directed subset
`ctest --preset default -R "ownership|surface|conformance-ast|conformance-grammar|conformance-diagnostics"`
passes 37/37 (`DIRECTED_EXIT=0`), and `run-repo-lint.sh` reports 42 checks passed
(`REPOLINT_RC=0`).

Coverage: the corpus gains `15-concurrency/scope_value_annotation_neg_16.zom`,
which asserts `ZOM4009` with `expected bool, got i64` at the scope, with an AST
expectation and the matching AST-only exemption.

Next step: the child-join obligation, which needs checker-visible scope regions
per the RFC, and then IR lowering.

### Slice 5h: grammar accepts the scope form (2026-11-24)

The ANTLR oracle is the last place that rejected scope. `ZomLexer.g4` already
declares `SCOPE`, and chapters 15 and 17 already state
`ScopeExpression ::= 'scope' ScopeBlock`, but `primaryExpr` in `ZomParser.g4`
had no scope alternative, so the grammar runner reported every scope source as
`FAIL (rejected)`. The production is now
`| SCOPE LBRACE statement* expression? RBRACE # exprScope`, placed next to
`# exprSpawn` and shaped like `unsafeBlockExpr`, whose body shape is identical.

Grammar evidence, `build-sanitizer` binary:

| Command | Result |
|---|---|
| `bash run_tests.sh "15-concurrency/scope"` | `SCOPE_GRAMMAR_RC=0`, `TOTAL: 5/5 passed, 0 failed`, each case `PASS … rule=scope_expr` |
| `ctest --preset default -R conformance-grammar` | `GRAMMAR_EXIT=0`, `100% tests passed out of 1` |
| `check-ast-coverage.py` after removing the five exemptions | `ASTCOV_RC=0`, 1204 corpus inputs, 1208 AST expectations, 1127 grammar verdicts, 80 AST-only checks |
| Reverse: one grammar expectation deleted | `ASTCOV_REVERSE_RC=1`, failure set exactly `15-concurrency/scope_block_pos_11.check`; restored → `ASTCOV_RESTORED_RC=0` |

The five entries and their comment are gone from
`ALLOWED_AST_WITHOUT_GRAMMAR_CHECKS`, so the AST coverage gate now holds every
scope case to both runners. `ZomParser.g4` is consumed only by the ANTLR oracle;
the production parser is hand-written, so this change does not move the IR
channel and needs no parity refresh.

### Slice 5i: child-join obligation (2026-11-24)

A handle spawned inside a scope block must be joined inside that block. The
obligation is lexical: `enclosingScope` walks the AST parent chain from the
handle's spawn site to the nearest enclosing `ScopeExpression`, and the joins are
counted in that scope's subtree that are not under a control ancestor. The count
must be exactly one. A second pass walks the whole body for `IdentExpr`
references to the binding and marks the first reference that either sits outside
the scope or sits under a `return`, struct literal, object literal, assignment,
or call. A
short straight-line join count and an escaping reference both report
`ZOM4157 ScopeChildNotJoined` — at the handle for the count, at the escaping
reference for the escape. No checker region is consulted; regions are needed only
for the borrowed-capture rows that wait on RFC 0007.

The count rule is deliberately stricter than the RFC end state. RFC 0062 §5 makes
`ZOM4157` fire when a handle escapes the scope without entering the registry,
because scope exit joins whatever is still registered. No registry exists yet —
slice 6 waits on RFC 0063 Slice 0 — so nothing can join an unjoined child at
exit, and the checker rejects the unjoined child instead of accepting it. When
the registry lands, the count rule relaxes to the escape-only rule and the
negative fixture flips to a positive one.

Probes, `run-zomc-package.py --zomc build-sanitizer/bin/zomc compile --check`,
with `build-parity/bin/zomc` agreeing:

| Probe | Result |
|---|---|
| `scope_child_not_joined_neg_17.zom` | one `ZOM4157` at 12:13, rc=1 |
| `scope_child_joined_pos_18.zom` | no `ZOM4157`; `ZOM4099` only, rc=1 |

The pair is asserted by conformance fixtures with diagnostics expectations and
now, after slice 5h, grammar expectations as well.

### Slice 5j: ZOM4152 and ZOM4153 reachability (2026-11-24)

Both codes are structurally unreachable on the current spawn carrier, and each
for a different reason. The probes below pass a forbidden value into a spawn
entry whose signature is the only shape the whitelist admits, `i64 -> i64`:

| Probe | Result |
|---|---|
| `fn entry(ptr: *const i64)` then `spawn compute(ptr)` in a scope | `ZOM4009` expected i64, got `*const i64`, at the call; no `ZOM4152` |
| `let value: i64 = 1;` then `spawn compute(&mut value)` in a scope | `ZOM4099` capability drain at the call; no `ZOM4153` |

`ZOM4152 CrossTaskRawPointerForbidden` is unreachable because the argument
carrier types every spawn argument as `i64`: a raw pointer is rejected by the
ordinary argument type check `ZOM4009` before any crossing predicate runs.
`ZOM4153 CrossTaskExclusiveReferenceForbidden` is unreachable for the same
typing reason plus a lowering reason: `&mut` in a spawn argument has no
expression carrier, so the body drains with `ZOM4099` first.

Trigger condition for both: a spawn argument carrier that is not `i64` — a
general argument lowering, and for `&mut` also the RFC 0007 region facts that
give a borrow a carrier. When either lands, the crossing check needs its own
producer and a negative fixture in the same slice. The whitelist semantics stay
unchanged until then; widening it to make these codes reachable would be the
implementation driving the admission rule instead of the reverse.

Consequence for the reserved block: only `ZOM4157` is emitted, and the other
seven codes stay reserved. Their reverse-verification condition is
`check-diagnostic-coverage.py` reporting them as reserved with an emitting slice
named here.

### Slice 5k: D-476 code-conflict ruling (2026-11-24)

RFC 0062 assigned `ZOM4150-ZOM4157` and RFC 0064 independently assigned
`ZOM4153-ZOM4160` plus `ZOM4170` to async/await, so `ZOM4154`, `ZOM4155`,
`ZOM4156`, and `ZOM4157` each had two headline sentences. D-476 rules the
registry authoritative: a landed code keeps its number and an unlanded plan is
renumbered. `ZOM4157 ScopeChildNotJoined` is landed, emitted, and asserted, so
RFC 0064's unlanded block moved to the free range above every current claim:
`ZOM4153`->`ZOM4174`, `ZOM4154`->`ZOM4175`, `ZOM4155`->`ZOM4176`,
`ZOM4156`->`ZOM4177`, `ZOM4157`->`ZOM4178`, `ZOM4158`->`ZOM4179`,
`ZOM4159`->`ZOM4180`, `ZOM4160`->`ZOM4181`, `ZOM4170`->`ZOM4182`. RFC 0064
records the reason in its status history, and RFC 0062's status history now
states the allocation as it actually is instead of the earlier sentence that
called the block both occupied and the destination.

No landed semantic changed: the only emitted code in the block is `ZOM4157`, and
its meaning, message, and fixtures are untouched. RFC 0065 claims
`ZOM4161-ZOM4168`, `ZOM4171`, `ZOM4172`, and `ZOM4173`, and RFC 0063 claims
`ZOM4169`, so the new block starts at `ZOM4174`. The first attempt used
`ZOM4173-ZOM4181`, which collided with `ZOM4173 ThreadDirectedSignalUnsupported`;
a whole-tree scan of every `ZOM41xx` claim caught it before the gate run, and the
block shifted by one.

### Slice 5l: IR parity snapshot refreshed (2026-11-24)

The snapshot was last recorded at 1200 keys in slice 5a. Slices 5f, 5g, and 5i
added four corpus sources, and `diff_snapshots` treats a source present in the
build but absent from the snapshot as `added in new build`, so the parity gate
was failing for a reason unrelated to compiler output. The refresh is therefore
required, and the delta separates the corpus growth from any behaviour change.

Recording, `python3 -I scripts/check-ir-parity.py --record --ir
--zomc build-parity/bin/zomc --snapshot tests/coverage/corpus-ir-parity.json
--jobs 16`: `PARITY_RECORD_RC=0`, 1204 sources.

Delta against the previous snapshot, compared key by key offline:

| Class | Count |
|---|---|
| Added keys | 4 (`scope_body_type_mismatch_neg_14`, `scope_value_annotation_neg_16`, `scope_child_not_joined_neg_17`, `scope_child_joined_pos_18`) |
| Removed keys | 0 |
| Retained keys with a changed `exitCode` | 0 |
| Retained keys with a changed `hirSha256` or `mirSha256` | 0 |
| Retained keys with a changed process `sha256` | 1, `15-concurrency/scope_block_pos_11.zom` |

The one changed retained key is the intended effect of slice 5d: that source
moved from the surface rejection `ZOM4098` to the HIR capability drain
`ZOM4099`, with `exitCode` still 1 and no IR channel because the module is
rejected before IR publication. Slice 5d predicted exactly this and nothing
else.

Cross-build verification, `python3 -I scripts/check-ir-parity.py --check --ir
--zomc build-sanitizer/bin/zomc --snapshot tests/coverage/corpus-ir-parity.json
--jobs 16`: `PARITY_FINAL_RC=0`, "corpus parity check passed (1204 sources
byte-parallel)", 3600 s wall clock. The run happened twice, once before and once
after the `ZOM4183` registration of slice 5m, and both times the sanitizer build
reproduced the recorded snapshot byte for byte, which is the evidence that
adding an unemitted registry row changes no emitted output.

Two sources dominate the wall clock on both runs:
`09-interfaces/interface_heritage_over_255_pos_33.zom` takes about ten minutes
per sanitizer build. That is the known quadratic heritage cost, not a hang.

### Slice 5m: ZOM4099 name conflict resolved as ZOM4183 (2026-11-24)

An audit of every `ZOM4xxx` allocation in `docs/rfc/*.md`, using
`ZOM(4\d{3})\s+([A-Z][A-Za-z]{6,})` and counting only assignment-shaped
occurrences, found 136 occurrences and one remaining conflict after the D-476
renumbering: `ZOM4099` was written as both `FunctionBodySemanticsUnavailable`
(the registry and the compiler) and `CopyImplConflictsWithLogicalDrop` (RFC 0005
line 1327, RFC 0015 lines 1212 and 1240, RFC 0024 line 439).

Per D-476 the registry wins, and a landed code keeps its number. `ZOM4099` is
landed and emitted with the function-body meaning, so the planned
`Copy`/deinitializer rejection moved to the first number above every existing
claim. RFC 0065 claims `ZOM4161-ZOM4168`, `ZOM4171`, `ZOM4172`, and `ZOM4173`,
RFC 0063 claims `ZOM4169`, and RFC 0064 now claims `ZOM4174-ZOM4182`, so the
allocation is `ZOM4183`.

Changes:

- `compiler/diagnostics/defs/diagnostics-checker.def` registers
  `DIAG(4183, CopyImplConflictsWithLogicalDrop, kError, "A type with a
  deinitializer cannot implement Copy", 0)` with a comment stating why the
  number is what it is and a `Tracking:` line pointing at the RFC 0024 record.
- `tests/coverage/diagnostic-reservations.json` reserves the name, so the
  coverage gate counts it as reserved rather than emitted.
- RFC 0005, RFC 0015, and RFC 0024 replace every occurrence, not only the
  name-adjacent ones: 23 bare-code references in RFC 0015 and RFC 0024 also
  meant this rule. Two sentences that justified the number as "following the
  `ZOM4096-ZOM4098` range" were rewritten, because that justification is now
  false.
- Each RFC's status history records that `ZOM4099` is actually
  `FunctionBodySemanticsUnavailable`, and RFC 0015's history states that its
  earlier row's `ZOM4099` referred to this same rule.

The diagnostic contract is unchanged: severity error, `Signature` stage,
`SignatureClassification` producer, the same message, zero arguments, no notes,
`None` recovery, the same primary node and span, and the same suppression order
relative to `ZOM4091`, `ZOM4092`, and marker conflicts.

Gates after the change, on the rebuilt `sanitizer` and parity builds:

| Gate | Result |
|---|---|
| `check-diagnostic-coverage.py --check` | 262 defined, 225 emitted, 37 tracked reservations |
| `check-checker-architecture.py --check` | single canonical production rail |
| `check-english-only.py --check` | passed, 6264 candidates |
| `check-format.py` | all changed files formatted correctly |
| `run-repo-lint.sh` | `REPOLINT_RC=0`, 42 checks |
| Full suite | `ctest --preset default -j 12` → 326/326, `CTEST_EXIT=0`, 1629.68 s |
| Directed subset | 37/37, `DIRECTED_EXIT=0`, 882.73 s |
| Parity cross-build | `PARITY_FINAL_RC=0`, 1204 sources byte-parallel |
| RFC audit re-run | 0 conflicts |

`ZOM4099` still prints "this function body uses a construct the compiler cannot
generate code for yet" under both builds, and no source emits `ZOM4183` until
its emitting slice lands.

### Slice 5n: scope value lowers and executes (2026-11-24)

Until this slice, no HIR body shape claimed a `ScopeExpression`, so every scope
source that passed the checker drained at the capability boundary with
`ZOM4099`. The drain was not scope-specific masking of a lowering that already
existed; it was the absence of any lowering.

The value-position form now lowers. `sequentialLocalShape` admits a binding whose
initializer is a `ScopeExpression` when the scope body is one or more
`let <ident>: <ty> = <scalar literal>;` statements followed by a trailing scalar
literal or an identifier naming one of those bindings
(`scopeValueBindings` in `compiler/hir/hir-shape.cc`). The body's bindings are
spliced into the enclosing binding stream ahead of the binding the scope
initializes, each keeping its own declarator, pattern, and binder identity, and
the scope's value node becomes that binding's initializer: a `LocalReference`
for an identifier value and a `Literal` for a literal value. The scope therefore
reaches HIR, MIR, and LIR as the desugared statement chain the shape already
supports, and introduces no runtime effect.

Two properties the splice must not break, both measured:

- Shadowing stays lexical. HIR locals are keyed by binder `OwnerLocalBindingId`,
  not by name, so an inner binding that shadows an enclosing one gets its own
  slot, and a later reference to the enclosing name still resolves to that name.
  `fn entry() -> i32 { let x: i32 = 1; let v = scope { let x: i32 = 2; x }; return x; }`
  exits 1, so the outer `x` survives the splice with the inner value's slot
  separate.
- Name resolution inside the shape is unambiguous. The shape resolves the
  trailing identifier by name, so a second inner binding carrying the same name
  is treated as unclaimed rather than selecting a binding the binder resolves
  differently. The binder rejects two same-block bindings with one name
  (`ZOM3028`), so this guard is defensive; measured on
  `let x: i32 = 1; let x: i32 = 2; x` the binder reports `ZOM3028` and the shape
  never runs.

Acceptance evidence, `build-sanitizer` binary. The baseline column is the same
probe run against the `hir-shape.cc` of `HEAD` (`git show
HEAD:compiler/hir/hir-shape.cc`, rebuilt, then the working-tree file restored
and rebuilt), so before and after are the same sources and the same commands:

| Probe | Baseline (`HEAD`) | After |
|---|---|---|
| identifier-value scope, `zomc run` | no program was produced: exit `1` with `ZOM4099` before linking | the program ran and the process exited `1`, the value the scope produced |
| identifier-value scope, `compile --check` | exit `1`, `ZOM4099` | exit `0`, no diagnostic |
| literal-value scope, `zomc run` | exit `1`, `ZOM4099` before linking | exit `7` |
| literal-value scope, `compile --check` | exit `1`, `ZOM4099` | exit `0`, no diagnostic |

| Command | Result |
|---|---|
| `zomc run --manifest-path tests/integration/core-library/scope-value-consumer/Zom.toml --package scope_value_consumer --bin scope_value_consumer` | exit `1`, the value the scope produced |
| the same package with the scope body's binding literal changed to `7` and then `0` | exit `7` and exit `0`, so the exit status tracks the scope value |
| `zomc run` on the literal-value corpus source | exit `7` |
| `python3 tests/tools/run-zomc-package.py --zomc build-sanitizer/bin/zomc compile --check tests/conformance/corpus/15-concurrency/scope_block_pos_11.zom` | exit `0`, no diagnostic |
| the same command on `scope_literal_value_pos_12.zom` | exit `0`, no diagnostic |
| the same command on `scope_value_unsupported_neg_19.zom` | exit `1`, `ZOM4099`, no incident |
| the same command on `scope_child_joined_pos_18.zom` | exit `1`, `ZOM4099` (statement-position scope stays fail-closed) |
| `lit -v tests/conformance/expectations/diagnostics/15-concurrency` | 7/7 |
| `lit -v tests/conformance/expectations/ast/15-concurrency` | 29/29 |
| `bash run_tests.sh 15-concurrency` | `ALL PASSED`, all seven scope sources `PASS … rule=scope_expr` |
| `ctest --preset default -j 12` | 326/326, `CTEST_EXIT=0` |
| `run-repo-lint.sh` | `REPOLINT_RC=0`, all checks passed |

The parity snapshot is re-recorded because the corpus gained two sources and one
source changed behaviour. Recording, `python3 -I scripts/check-ir-parity.py
--record --ir --zomc build-parity/bin/zomc --snapshot
tests/coverage/corpus-ir-parity.json --jobs 16`: `PARITY_RECORD_RC=0`, 1206
sources. Delta against the previous snapshot, compared key by key offline:

| Class | Count |
|---|---|
| Added keys | 2 (`scope_literal_value_pos_12`, `scope_value_unsupported_neg_19`) |
| Removed keys | 0 |
| Retained keys with a changed `exitCode` | 1, `15-concurrency/scope_block_pos_11.zom`, `1` to `0` |
| Retained keys with a changed IR `sha256` | 0 |

The single changed key is the intended effect: that source now compiles cleanly
instead of draining `ZOM4099`, and no other corpus source moved.

Cross-build verification, `python3 -I scripts/check-ir-parity.py --check --ir
--zomc build-sanitizer/bin/zomc --snapshot tests/coverage/corpus-ir-parity.json
--jobs 16`: `PARITY_FINAL_RC=0`, "corpus parity check passed (1206 sources
byte-parallel)".

The negative set is unchanged: an escaping handle and an unjoined child still
report `ZOM4157`, and `scope_body_type_mismatch_neg_14` and
`scope_value_annotation_neg_16` still report `ZOM4009`.

New coverage:

- `tests/integration/core-library/scope-value-consumer/` runs natively with an
  asserted exit code and is registered in `native-run-cli`.
- `scope_block_pos_11.zom` becomes a value-position scope in a runnable entry
  instead of a unit-returning `main`; its AST expectation was regenerated and a
  diagnostics expectation now pins a clean `--check`.
- `scope_literal_value_pos_12.zom` covers the literal value arm.
- `scope_value_unsupported_neg_19.zom` pins the capability boundary: a block
  whose binding initializer is itself a local reference is rejected with
  `ZOM4099` and never lowered as a plain block.

Remaining capability gaps, all measured fail-closed:

- A scope in statement position (`scope { let task = spawn …; task.join(); };`)
  has no lowering, so `scope_child_joined_pos_18.zom` still drains `ZOM4099`.
- The dynamic fan-out registry, the scope-exit child join, and capture transfer
  are blocked on the RFC 0063 Slice 0 dynamic task registry, per the Round-3
  review.
- A block outside the admitted shape fails closed: a computed trailing value, a
  binding initializer that is not a scalar literal, a nested scope, or no
  leading binding.
- A checker observation worth recording: a scope whose trailing expression is a
  binary (`scope { let x: i32 = 1; x + 1 }`) is typed `unit`, so the enclosing
  binding reports `ZOM4009` rather than reaching the capability boundary. That
  is a checker typing gap for a trailing computed expression, independent of
  lowering.

### Slice 5o: scope value covers computed and call-initialized bodies (2026-11-24)

Slice 5n admitted one body shape: leading `let` statements initialized by a
scalar literal and a trailing literal or identifier. Two widenings landed here,
and the checker gap that slice 5n recorded is closed.

**HIR shape.** `scopeValueBindings` no longer hard-codes the literal kind: each
leading binding is classified as a scalar literal or as a direct call to an
identifier, and the block's trailing expression is spliced in as the initializer
of the binding the scope initializes, so the existing classification chain
admits every initializer form the body slice already lowers (literal,
identifier, primitive binary, cast, conditional, match). The chain's reference
scan is now bounded by the binding stream length rather than the statement
index, because a scope body contributes several bindings at one statement.

**Checker.** The scope's value type is resolved by one helper,
`scopeValueType` in `compiler/checker/body/body-checker.cc`, used by the
`ScopeValue` production and by `ownerLocalReferenceType` for a local whose
initializer is a scope. The tail's own site runs after the scope, so a missing
fact resolves structurally through the same leaves the reference and binary
productions use (identifier reference, one-level unannotated binary), and the
scope's value no longer falls back to unit when the tail has a type. A block
with no trailing expression still produces unit. `expectedLiteralType` reaches
the same helper through `ownerLocalReferenceType`, so a literal beside a
scope-initialized local is anchored to the local's type instead of defaulting to
`i32`. `dependsOnDirectCallLocalInitializer` now follows an identifier chain the
way the cast predicate does, so a copy of a call-initialized local depends on
the same later stage.

Acceptance evidence, `build-sanitizer` binary. The baseline column is the same
probe against the `HEAD` sources of both changed files (rebuilt, then the
working-tree files restored and rebuilt):

| Probe | Baseline (`HEAD`) | After |
|---|---|---|
| `compile --check`, `scope { let x: i64 = 2; x + 1 }` | exit `1`, `ZOM4009` | exit `0`, no diagnostic |
| `zomc run`, same source | no program produced | exit `3` |
| `compile --check`, `scope { let x: i64 = produce(); x + 1 }` | exit `1`, `ZOM4009` | exit `0`, no diagnostic |
| `zomc run`, same source | no program produced | exit `6` |
| `compile --check`, scope-valued local consumed by a later binary (`let w = v + 1`) | exit `1`, `ZOM4099` | exit `0`, no diagnostic |
| `zomc run`, same source | no program produced | exit `4` |
| `compile --check`, statement-position scope | exit `1`, `ZOM4099` | exit `1`, `ZOM4099`, no incident |
| `compile --check`, nested scope | exit `1`, `ZOM4099` | exit `1`, `ZOM4099`, no incident |

Checker gap from slice 5n, closed: `scope { let x: i32 = 1; x + 1 }` no longer
types the scope as unit. The scope-value type is the trailing expression's type,
resolved structurally when the tail's fact is not yet produced, and the
enclosing binding therefore checks against `i32` instead of `unit`. The baseline
rows above are that gap: both computed-value probes reported `ZOM4009` before
the change and the later-binary probe drained earlier still.

Call-initialized bodies, measured boundary: the exact form
`scope { let x: i64 = f(); x }` stays at `ZOM4099`. The blocker is not the scope
lowering: the body slice admits a called value only as the first statement of
its call-then-arithmetic shape, and a plain copy of a called local drains
identically without any scope. Measured control,
`fn f() -> i64 { return 5; } fn entry() -> i64 { let x: i64 = f(); let v = x; return v; }`,
`compile --check` exits `1` with `ZOM4099` at the reference. The admitted
call-initialized scope body therefore puts the call under the block's computed
trailing value, which is what `scope_call_initializer_pos_21.zom` and the
`scope-call-initializer-consumer` fixture exercise.

New coverage:

- `scope_computed_value_pos_20.zom` and `scope_call_initializer_pos_21.zom`
  conformance positives, with regenerated AST expectations and clean-`--check`
  diagnostics expectations.
- `scope_statement_position_neg_22.zom` and `scope_nested_neg_23.zom` negatives
  pinning the fail-closed boundary of both forms.
- `scope-computed-value-consumer` and `scope-call-initializer-consumer` native
  run cases registered in `native-run-cli` with asserted exit codes.

Directed evidence: `lit -v .../expectations/ast/15-concurrency` 33/33,
`lit -v .../expectations/diagnostics/15-concurrency` 11/11, and
`bash run_tests.sh 15-concurrency` `ALL PASSED` with all eleven scope sources
`PASS ... rule=scope_expr`. Milestone gates: `ctest --preset default -j 12`
326/326 with `CTEST_EXIT=0` and `run-repo-lint.sh` `REPOLINT_RC=0`.

Parity: the snapshot is re-recorded because the corpus gained four sources and
one source's comment moved its diagnostic lines. Recording, `--record --ir
--zomc build-parity/bin/zomc --snapshot tests/coverage/corpus-ir-parity.json
--jobs 16`: `PARITY_RECORD_RC=0`, 1210 sources; delta compared key by key
offline is four added keys, no removed keys, no retained key with a changed exit
code, and one retained key with a changed process digest
(`scope_value_unsupported_neg_19.zom`, exit `1` before and after).
Cross-build verification, `--check --ir --zomc build-sanitizer/bin/zomc`:
`PARITY_FINAL_RC=0`, "corpus parity check passed (1210 sources byte-parallel)".

Remaining gaps, unchanged in kind: statement-position scope and nested scope are
rejected at the capability boundary rather than lowered; the dynamic fan-out
registry, the scope-exit child join, and capture transfer remain blocked on the
RFC 0063 Slice 0 dynamic task registry; and a scope body whose only use of a
called value is a copy stays outside the call slice described above.

### Slice 5p: statement-position scope lowers and executes (2026-11-25)

Slice 5n lowered a scope only in value position. Slice 5p lowers the effect-only
statement form: a `scope { ... };` statement contributes no value, so its block's
statements are spliced into the enclosing body in source order, with bindings
joining the enclosing binding stream and writes to enclosing mutable locals
emitted where they stand.

Shape rules, all in `hir-shape.cc`:

- `expandedStatementList` walks the body's statement list and replaces each
  statement-position `scope` statement with its block's statements, recursing
  into nested statement-position scopes (depth cap 32).
- A statement-position block is admitted when it does not end in a bare value
  expression. A trailing value would have to be dropped, and the body slice has
  no drop for it; a trailing assignment is a statement, so it is admitted.
- The expansion lifts the single-trailing-write bound for spliced bodies only. A
  raw body keeps the bound of the single-local write arm that claims it, so
  plain bodies keep exactly the classification they had before.
- `SequentialLocalShape::statementScopeExpanded` marks a spliced body. Such a
  body routes to the sequential rail unconditionally, because every other
  classifier reads the raw statement list, where the scope statement stands in
  for the statements it contributes. A spliced body that does not route drains
  at the capability boundary, so it is never misread as a plain block, and a
  spliced body inside an unsafe block stays drained because the recursive
  unsafe-body rail has no statement-scope coverage.

Checker: `scopeValueType` treats a block whose trailing statement is an
assignment as producing `unit`. The block's value is discarded, so the
assignment's own type never becomes the scope's type. Before the change the
assignment node carried a required node-type fact that no production site
produced, and a body whose statement scope ends in a write drained as an
internal incident (`5e7b22d0`).

MIR: two legacy rails in `built-mir.cc` reported an internal incident for valid
source. The single-local write rail assumed the local bound by the first
statement is the returned local; the four-or-more-statement fallback reported
`InvalidFact` for any body no rail claimed. Both are source-shape conditions, so
the first declines the rail and the second drains as
`UnsupportedSourceConstruct` (ZOM4099). A multi-binding body with writes
(`let x: i64 = 2; let v: i64 = x + 1; mut acc: i64 = 3; acc = 7; return acc;`)
reported incident `9ae682fa` before the change and reports ZOM4099 after it. The
same incident reproduces on the unmodified `HEAD` binary with that scope-free
control, so it predates this slice.

| Probe | Baseline (`HEAD`) | After |
|---|---|---|
| `zomc run`, `mut acc: i64 = 0; scope { let step: i64 = 6; acc = step; }; return acc;` | no program produced, `ZOM4099` | exit `6` |
| `zomc run`, nested statement scopes writing `acc` from `b`, then from `a` | no program produced, `ZOM4099` | exit `4` |
| `zomc run`, value-position scope feeding a statement-position write | no program produced, `ZOM4099` | exit `3` |
| `compile --check`, `mut acc: i64 = 0; scope { acc = 6; }; return acc;` | exit `1`, `ZOM4099` | exit `0`, no diagnostic |
| `compile --check`, statement scope with an empty block | exit `1`, `ZOM4099` | exit `0`, no diagnostic |
| `compile --check`, statement scope whose block ends in a bare value | exit `1`, `ZOM4099` | exit `1`, `ZOM4099`, no incident |
| `compile --check`, statement scope inside an unsafe block | exit `1`, `ZOM4099` | exit `1`, `ZOM4099`, no incident |
| `compile --check`, `let x: i64 = 2; let v: i64 = x + 1; mut acc: i64 = 3; acc = 7; return acc;` | exit `1`, internal incident `9ae682fa` | exit `1`, `ZOM4099`, no incident |

New coverage:

- `scope_statement_effect_pos_24.zom`, `scope_statement_nested_pos_25.zom`, and
  `scope_mixed_position_pos_26.zom` conformance positives with regenerated AST
  expectations, clean-`--check` diagnostics expectations, and grammar verdicts.
- `scope_statement_position_neg_22.zom` stays a negative: the source shape is a
  statement-position block ending in a bare value, which the slice rejects
  because a dropped value has no lowering. Its comment and diagnostics
  expectation now state that reason instead of "no lowered form yet".
- `scope-statement-effect-consumer`, `scope-nested-statement-consumer`, and
  `scope-mixed-position-consumer` native run cases registered in
  `native-run-cli` with asserted exit codes `6`, `4`, and `3`.

Directed evidence: `bash run_tests.sh 15-concurrency` `ALL PASSED`,
`lit -v -j 8 --timeout=90 .../expectations/ast/15-concurrency` 36/36, and the
same invocation over `.../expectations/diagnostics/15-concurrency` 14/14. The
`--timeout=90` flag is required: it is what the CTest registration
(`conformance-diagnostics`) passes, and one `zomc compile --check` under the
sanitizer build costs roughly 18 s per corpus case on this host, so a bare
`lit` run falls back to the config's `maxIndividualTestTime = 20` and times out
on whichever cases happen to contend. That marginality is a property of the
ad-hoc invocation and of the host, not of these cases.

Milestone gates: `ctest --preset default -j 12` 326/326 with `CTEST_EXIT=0`
(log `/tmp/w6-scope-lowering/m7/ctest-full.log`), `python3
scripts/check-format.py` clean, and `python3 scripts/check-english-only.py
--check` passed.

Parity: the snapshot is re-recorded because the corpus gained three sources and
one source's comment moved. Recording, `--record --ir --zomc
build-parity/bin/zomc --snapshot tests/coverage/corpus-ir-parity.json --jobs
16`: `PARITY_RECORD_RC=0`, 1213 sources; delta compared key by key offline is
three added keys
(`scope_mixed_position_pos_26.zom`, `scope_statement_effect_pos_24.zom`,
`scope_statement_nested_pos_25.zom`), no removed keys, no retained key with a
changed exit code, and one retained key with a changed source digest only
(`scope_statement_position_neg_22.zom`, whose comment was rewritten).

Remaining gaps: a nested scope in value position, a statement-position block
that ends in a bare value, and a statement-position scope inside an unsafe block
stay rejected at the capability boundary; the dynamic fan-out registry, the
scope-exit child join, and capture transfer remain blocked on the RFC 0063
Slice 0 dynamic task registry; and a scope body whose only use of a called value
is a copy stays outside the call slice described above.
