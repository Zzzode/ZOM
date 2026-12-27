# RFC 0070 Review And Implementation Tracker

## Discussion Record

RFC 0070 defines the module-scope value contract for ZOM: compile-time `const`
values, addressable immutable module `let` static data, addressable mutable
module `mut` storage, a deterministic cross-module initialization dependency
DAG executed before the named entry through a synthetic `zom.module_init`
coordinator, layered bounded constant evaluation, the RFC 0046 exit-`101`
initialization panic boundary, and the ownership, drop, concurrency, and
security boundaries for those globals. The review-readiness revision was written
on baseline `5a557de21b813a1a6e0035c4553da6f0d90bd66b`, which includes the
landed RFC 0046 abort panic renderer and exit code `101` from PR #112 (commit
`8488200d`), the RFC 0071 formal verification framework document (commit
`1fd7ac60`), and the baseline module-initializer alignment change. The current
gate-status revision is written on baseline
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117, after commit `878cd911`),
which lands the targeted RFC 0070 Layer 4 TLA+/TLC specification, harness,
assurance manifest, and CI Tier 0 and Tier 1 jobs on develop.

### Round 1 review (2026-12-26)

Round 1 was a ten-owner read-only review of the RFC 0070 draft on develop. It
returned REQUEST_CHANGES with eight findings: seven non-Layer-4 findings
(closed by this review-readiness revision) and one P0 Layer 4 finding that
remains open before any `REVIEW` to `ACCEPTED` transition:

- F70-01 (P1, blocks REVIEW, rfc): RFC 0070 lacked the required review tracker,
  `discussion` and `tracking-issue` links, synchronized RFC index status, and
  honest REVIEW transition metadata. Closed by creating this tracker, setting
  `status: REVIEW` with `discussion` and `tracking-issue` pointing here,
  keeping `approvers: []` and `decision: TBD`, appending the 2026-12-26
  `REVIEW` Status History row, and updating `docs/rfc/README.md` to `REVIEW`
  with the tracker link.
- F70-02 (P1, blocks REVIEW, rfc/runtime-memory/spec-audit): the draft was
  written on stale baseline `79c41de14a8255ff1bc7d77a7ade0d48ff19c641`, still
  described the legacy `panic(kind=...)`/`SIGABRT` runtime as current behavior,
  gated Milestone 3 exit-`101` evidence on an unlanded RFC 0046 prerequisite,
  and planned a future Chapter 11 update as if the abort panic contract were
  not documented. Closed by updating the baseline everywhere to
  `5a557de21b813a1a6e0035c4553da6f0d90bd66b`, recording that PR #112 (commit
  `8488200d`) landed the RFC 0046 abort renderer in `runtime/panic.c`
  (`kPanicBufferSize = 8192`, fixed `char buffer[kPanicBufferSize]`,
  `kPanicExitStatus = 101`, `zomExitGroup(101)`/`_exit(101)`/`_Exit(101)`) and
  aligned `runtime/panic.h:57-62` and Chapter 11 Section 11.3.2
  (`docs/spec/chapters/11-error-handling.md:115-142`), recording that the RFC
  0071 DRAFT framework is present on develop, removing all stale prerequisite
  and gating wording, and limiting the Milestone 3 Chapter 11 plan to the
  initialization call-site note over the existing text.
- F70-03 (P0, blocks ACCEPTED, verification/ir-backend): the draft did not
  require RFC 0071 Layer 4 protocol model checking and trace validation as a
  mandatory blocker before `ACCEPTED`. Stage A (`ACCEPTED` design gate under
  the owner-approved two-stage Layer 4 gate) is now CLOSED/SATISFIED on
  develop (`59bcf422ccb0fbb19d5c51ef379131d1187b40ee`, PR #117): 30 files
  landed across `docs/formal/specs/rfc-0070-module-initialization/`,
  `tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, and
  `.github/workflows/formal-verification.yml`, and Tier 0 and Tier 1 verified
  green in GitHub Actions with 10 required plus 3 additional variant covers,
  6/6 protocol mutations killed, 10/10 golden traces passed, and 3/3 trace
  mutations killed. Stage B (`live-implementation` trace replay) remains OPEN
  and is explicitly tracked as a Milestone 3 implementation blocker through
  `live_implementation_trace: "not-emitted-before-acceptance"` in
  `tests/formal/assurance-manifest.json`. RFC 0070 now codifies the two-stage
  gate in Acceptance Criteria, Implementation Plan item 5, Test Plan Formal
  Verification Gates, and Open Questions.
- F70-04 (P1, blocks lowering milestones, verification/ir-backend): the draft
  omitted RFC 0071 Layer 3a (Alive2 LLVM IR translation validation with zero
  `undef`/`poison`/undefined behavior) and Layer 3b (operational MIR
  reference-semantics differential oracle) from the lowering milestones, and
  did not state the Layer 1 CBMC trigger boundary. Closed by adding both
  Layer 3a and Layer 3b requirements to Milestones 2, 3, and 4 in Test Plan,
  Acceptance Criteria, and Implementation Plan with fail-closed staged
  honesty (`tests/formal/alive2/` and `tests/formal/differential/` do not exist
  yet, so a milestone records the items OPEN rather than claiming completion),
  and stating that Layer 1 CBMC applies only if a milestone changes a
  `runtime/**` C unit.
- F70-05 (P1, blocks ACCEPTED, ir-backend/module-system): the draft did not
  specify the cross-object linkage of `zom.module.init.<digest>` or the exact
  behavior when dynamic initializers exist without a valid named entry or
  fallback candidate. Closed by specifying deterministic domain-separated
  naming (lowercase hex SHA-256 of ASCII domain `"zom.module.init"`, one NUL
  byte, and canonical `ModuleKey` bytes), `external` linkage and `hidden`
  visibility for `zom.module.init.<digest>`, LIR verifier and LLVM emission
  checks, and an init-only `zom.module_init` coordinator with the existing
  `i32(i32, ptr(0), ptr(0))` ABI that runs the initialization phase and
  returns `0` when dynamic actions exist with no valid named entry, no
  eligible fallback, and no zero-argument free/static candidate, aligned with
  `runtime/entry.c:7-21` and `tools/zomc/zomc-native.cc:312,620-622`, while
  preserving invalid named-entry blocking and object-only behavior; verifier,
  LLVM, and native tests are specified.
- F70-06 (P1, blocks ACCEPTED, error-system/binder-checker/module-system): the
  draft diagnostic allocation lacked a complete mapping from codes to `.def`
  catalog, projector, and producer, did not explain `ZOM4185` and `ZOM4190`
  partition ownership, left `ZOM3011`/`ZOM3014` status and registration
  unclear, and did not name the exact const-address/borrow diagnostic. Closed
  by mapping every diagnostic the RFC allocates, reuses as a contract
  boundary, or registers: proposed `ZOM2115`, `ZOM2116`, `ZOM3011`, `ZOM3014`,
  and `ZOM4184`-`ZOM4191`, plus existing `ZOM2038`, `ZOM4009`, `ZOM4024`,
  `ZOM4028`, `ZOM4029`, `ZOM4050`, `ZOM4077`, `ZOM4081`, `ZOM4087`, `ZOM4103`,
  `ZOM4104`, `ZOM4105`, `ZOM4127`, `ZOM4134`, and `ZOM4135`, each with its
  `.def` catalog lines, projection rail, producer, and milestone status. The
  mapping records the actual checker source paths: signature-stage failures
  (`ZOM4087`, `ZOM4104`, `ZOM4105`, `ZOM4127`) use `SignatureSourceDiagnostic`
  with the direct branch of `projectSignatureSourceDiagnostics`
  (`compiler/checker/diagnostics/checker-source-diagnostic-projector.cc:777-851`,
  `static_cast<diagnostics::DiagID>` at `:838`) and have no `CHECKER_ERROR`
  entry in `compiler/checker/checker-source-diagnostics.def:4-59`;
  checked-facts body and constant-evaluation failures (`ZOM4009`, `ZOM4024`,
  `ZOM4081`) use `checked::CheckerErrorId` from that `.def` registry and
  `projectCheckedFactsSourceFailures` (`:878-913`) after
  `validArgumentSchema`/`validDiagnosticProduction` validation;
  `ZOM4028`/`ZOM4029`/`ZOM4050`/`ZOM4077`/`ZOM4103` have producers on both
  rails; `ZOM4134`/`ZOM4135` have `CheckerErrorId` entries but only a
  signature-rail producer; `OperatorDiagnostic` (`operator-kind.h:154-159`)
  mirrors `ZOM4028`/`ZOM4029`/`ZOM4081`; and the
  `projectSignatureSourceDiagnostics` `bodyProjection` branch (`:788-800`)
  fails closed on diagnostic id, primary node, or span disagreement. The
  mapping explains that `ZOM4185` and `ZOM4190` are checker-partition codes
  projected by the checker projector with module-system supplying
  typed/capability facts; marks `ZOM3011` and `ZOM3014` currently spec-only
  and pending registration in `diagnostics-module.def` and module-graph source
  projector coverage before emission; adds proposed
  `ZOM4191 ConstantAddressUnavailable` for any borrow or address-of on a
  `const` (assignment stays `ZOM4024`); and specifies the combined
  diagnostic-boundary regression test covering the full
  signature-to-checked-facts failure sequence with zero internal incidents.
- F70-07 (P2, rfc/module-system): `requires` omitted RFC 0004, RFC 0008, and
  RFC 0071. Closed by setting `requires` to ascending
  `[4, 6, 7, 8, 21, 43, 46, 56, 62, 63, 68, 69, 71]` and keeping
  `required-owners` one-to-one with the ten Repository Impact owners.
- F70-08 (P2, binder-checker): the source ordinal comparator claimed a schema
  preorder between `byteStart` and `DefinitionKey` bytes, which does not match
  the baseline HIR materialization comparator. Closed by reconciling the text
  to the actual `sortPending` comparator in
  `compiler/hir/build/hir-builder-materialize.cc:28-39` (`declarationSpan.byteStart`
  then unsigned bytewise `orderingKey`, where `orderingKey = definition.key.encode()`
  at `compiler/hir/build/hir-builder.cc:883,1073-1074`), stating that schema
  preorder is not part of the baseline comparator and is not claimed to exist,
  and requiring a comparator change plus equal-`byteStart` tests if a later
  milestone ever adds it.

The review-readiness revision closed the seven non-Layer-4 findings (F70-01,
F70-02, F70-04, F70-05, F70-06, F70-07, and F70-08). Under the owner-approved
two-stage Layer 4 gate, Stage A of F70-03 is now CLOSED/SATISFIED on develop
`59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117), while Stage B
(`live-implementation` trace replay) remains OPEN as a Milestone 3
implementation blocker. No owner approval is recorded by this revision.

### Two-stage Layer 4 gate, PR #117 landing, and PR #115 anchor closure (2026-12-26)

The owner approved a two-stage Layer 4 evidence gate and Stage 4 early slicing:

1. **Two-stage Layer 4 evidence gate.** Stage A (`ACCEPTED` design gate)
   requires a checked TLA+/TLC (or Apalache/Quint) protocol specification with
   declared bounds and pinned tool identities, anti-vacuity cover and
   reachability checks, seeded protocol and trace mutation negatives, a pinned
   NDJSON trace schema, and golden-protocol trace replay
   (`evidence_class: "golden-protocol"`), while explicitly recording
   `live_implementation_trace: "not-emitted-before-acceptance"` as a deferred
   gap in `tests/formal/assurance-manifest.json`; unit, lit, native, or
   log-matching tests never waive it and it is never silently skipped. Stage B
   (Milestone 3 implementation gate) requires Milestone 3 to emit test-only
   compiler/runtime execution traces conforming to the pinned NDJSON schema and
   pass live trace replay (`evidence_class: "live-implementation"`) against
   `TraceReplay.tla`, retiring the deferred gap before Milestone 3 can close.
2. **Stage 4 early slicing.** A targeted Layer 4 protocol specification (for
   example, RFC 0070 module initialization) may land ahead of Stages 1-3 to
   unblock an active RFC's `ACCEPTED` gate, without waiving Stages 1-3 or
   claiming broader Stage 4 completion.
3. **PR #117 landed the targeted RFC 0070 Layer 4 slice on develop.** Merge
   commit `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (after commit `878cd911`)
   landed 30 files: `docs/formal/specs/rfc-0070-module-initialization/`,
   `tests/formal/rfc-0070/`, `tests/formal/assurance-manifest.json`, and
   `.github/workflows/formal-verification.yml`. The pinned tool is TLA+ with
   TLC release 1.8.0 (`tla2tools` JAR SHA-256 recorded in the assurance
   manifest). Tier 0 and Tier 1 verified green in GitHub Actions with 10
   required plus 3 additional variant covers, 6/6 protocol mutations killed,
   10/10 golden traces passed, and 3/3 trace mutations killed. The landed
   evidence closes Stage A of F70-03; `evidence_class: "golden-protocol"` and
   `live_implementation_trace: "not-emitted-before-acceptance"` remain recorded
   in the assurance manifest, so Stage B stays a Milestone 3 implementation
   blocker.
4. **PR #115 docs-anchor fixes closed.** The three non-blocking docs-anchor
   items from PR #115 review are incorporated on `59bcf422`: the RFC 0067
   `ZOM2114 InvalidVerifyAttribute` cross-reference now cites the live lines
   `docs/rfc/0067-native-contracts-and-formal-verification.md:1258,5136-5153`;
   the `compiler/checker/inference/checked-facts-validation.cc` validation range
   is extended to `877-1198` covering `validArgumentSchema`,
   `validDiagnosticProduction`, and `validSourceFailure`; and the existing
   diagnostics summary table now includes the `ZOM4105`
   `ModuleStatementSemanticsUnavailable` row in numerical order
   (`compiler/diagnostics/defs/diagnostics-checker.def:137-138`).
5. **Next gate.** The next gate to `ACCEPTED` remains independent ten-owner
   review and decision; all ten owner rows stay `PENDING`, `approvers` stays
   empty, and `decision` stays `TBD`.

### Round 2 remediation (2026-12-27)

A second-round ten-owner read-only review of the Layer 4 evidence raised four
findings; this remediation addresses them locally on top of the double-audited
frozen commit `04cc52ca50ebe6455af9becae0ba630b935502ee` without promoting the
RFC to `ACCEPTED`:

- F70-R2-01 (P2): verified as a false positive.  `diamond-success.ndjson`
  contains 20 records, and `dropped-event.ndjson` drops the
  `module:call:4` record and is killed by TLC replay.  No trace file change was
  required.
- F70-R2-02 (P1): `ModuleInitializationCore.tla` now keeps
  `EffectiveInitEdges` and `ModuleReady` on the scheduler and transition side
  while adding normative `NormativeModuleReady`, so `DependencyOrder` quantifies
  over the un-faulted `InitEdges` graph and `CanonicalModuleTieBreak` uses
  `NormativeModuleReady`; `run-layer4.sh` maps each of the six protocol
  mutations to a targeted `Safety` conjunct (verifying membership fail closed)
  and requires TLC to report that targeted invariant violation, so
  `dependency-direction` is killed directly by `DependencyOrder`.
- F70-R2-03 (P2): the RFC 0070 Non-Goals bullet now excludes references to
  local stack values escaping into module storage while stating that borrows
  of static module storage itself (`&BINDING` and `&mut BINDING`) remain
  governed by the RFC storage-class and concurrency rules.
- F70-R2-04 (P2): `trace-to-tla.py` now cross-validates every event label
  against its structured payload fields fail closed with `path:line` errors,
  adds `--self-test` covering valid traces and negative mismatches, and is
  wired into `run-layer4.sh` before golden trace replay; the Layer 4 README
  documents the normative `InitEdges` and `NormativeModuleReady` safety
  verification, per-mutant targeted safety invariant kills, and the trace
  cross-validation boundary.  All ten golden traces still replay and all three
  trace mutations are still killed by TLC.

No owner approval is recorded by this remediation; all ten owner rows remain
`PENDING`, `approvers` stays empty, and `decision` stays `TBD`.

| Proposal SHA-256 | `67f0b1a35e98a003a177237e730a2ad7f3b1121d388ce700c22757d1df31ec41` |
|---|---|

## Review Tracker

Status: REVIEW (2026-12-26). Round 1 was a ten-owner read-only review of the
draft that returned REQUEST_CHANGES with seven non-Layer-4 findings and one P0
Layer 4 finding. The review-readiness revision closed the seven non-Layer-4
findings. Under the owner-approved two-stage Layer 4 gate, Stage A of F70-03 is
CLOSED/SATISFIED on develop `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117)
and Stage B remains OPEN as a Milestone 3 implementation blocker. The RFC
remains in `REVIEW` with `approvers: []` and `decision: TBD`; independent owner
review of the revised text is pending, and formal ten-owner review and decision
is the next gate to `ACCEPTED`. All ten required owners remain `PENDING`; no
approval is pre-filled.

| Owner | Round 1 verdict | Evidence / notes |
|---|---|---|
| rfc | PENDING | Round 1 recorded findings F70-01 and F70-07; review-readiness revision creates this tracker, synchronizes README/frontmatter/Status History, and adds `requires` [4, 8, 71]; gate-status revision records the two-stage Layer 4 gate, PR #117 landing, and PR #115 docs-anchor closure; independent owner review pending. |
| lexer-parser | PENDING | Round 1 recorded no owner approval; review-readiness revision keeps lexer escape diagnostics `ZOM2115`/`ZOM2116` mapped to `diagnostics-parse.def` and `compiler/lexer/lexer.cc`; independent owner review pending. |
| binder-checker | PENDING | Round 1 recorded findings F70-06 and F70-08; review-readiness revision maps all reused and proposed checker diagnostics to their actual `.def`/projection-rail/producer paths (including `ZOM4105` on the signature rail via `SignatureSourceDiagnostic`), reconciles the source ordinal comparator with `hir-builder-materialize.cc`, and specifies the combined diagnostic-boundary regression test; gate-status revision extends the `checked-facts-validation.cc` range to `877-1198` and adds the `ZOM4105` summary row; independent owner review pending. |
| module-system | PENDING | Round 1 recorded findings F70-05, F70-06, and F70-07; review-readiness revision defines init symbol linkage, init-only coordinator behavior, diagnostic partition ownership, and `requires`; independent owner review pending. |
| error-system | PENDING | Round 1 recorded finding F70-06; review-readiness revision adds the complete `.def`/projector/producer mapping for every reused and proposed code, corrects the `ZOM4105` signature-rail projection path (no `checker-source-diagnostics.def` entry), documents both checker projection rails and `OperatorDiagnostic`, adds `ZOM4191`, explains the `ZOM4185`/`ZOM4190` partition, and specifies the combined boundary regression test; independent owner review pending. |
| concurrency | PENDING | Round 1 recorded no owner approval; review-readiness revision keeps the Milestone 4 mutable-global task gate and RFC 0062/0063 boundaries; independent owner review pending. |
| ir-backend | PENDING | Round 1 recorded findings F70-03, F70-04, and F70-05; review-readiness revision adds Layer 3a/Layer 3b lowering gates and specifies init symbol linkage and init-only coordinator behavior; gate-status revision records Stage A of F70-03 satisfied by landed PR #117 evidence (`59bcf422`) pending owner review while Stage B remains a Milestone 3 blocker; independent owner review pending. |
| runtime-memory | PENDING | Round 1 recorded finding F70-02; review-readiness revision records the landed PR #112 panic renderer and exit code `101`, removes stale prerequisite wording, and checks the ownership/exit boundary; independent owner review pending. |
| spec-audit | PENDING | Round 1 recorded finding F70-02; review-readiness revision aligns baseline, Chapter 11 planning, and specification-update obligations with actual landed text; independent owner review pending. |
| verification | PENDING | Round 1 recorded findings F70-03 and F70-04; review-readiness revision documents the P0 Layer 4 gate, Layer 3a/Layer 3b staged gates, verifier/LLVM/native tests, and gate evidence obligations; gate-status revision records landed PR #117 Tier 0/Tier 1 evidence closing Stage A of F70-03 and Stage B live-implementation trace replay remaining a Milestone 3 blocker; independent owner review pending. |

## Decision Record

Decision remains `TBD` as of 2026-12-26. RFC 0070 advanced from `DRAFT` to
`REVIEW` after the review-readiness revision that closed the seven non-Layer-4
Round 1 findings and recorded F70-03 as a P0 `ACCEPTED` blocker. No owner
approval has been recorded; `approvers` is empty. A future `ACCEPTED` decision
requires independent owner review of all ten required owners. Under the
two-stage Layer 4 evidence gate, Stage A of F70-03 is now CLOSED/SATISFIED on
develop `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117: 30 files landed,
Tier 0 and Tier 1 verified green in GitHub Actions with 10 required plus 3
additional variant covers, 6/6 protocol mutations killed, 10/10 golden traces
passed, and 3/3 trace mutations killed); Stage B live-implementation trace
replay remains OPEN as a Milestone 3 implementation blocker through
`live_implementation_trace: "not-emitted-before-acceptance"`.

## Implementation Tracker

- Baseline `5a557de21b813a1a6e0035c4553da6f0d90bd66b` on develop includes the
  baseline module-initializer alignment change (`79c41de1`), the landed RFC
  0046 abort panic renderer and exit code `101` from PR #112 (`8488200d`), and
  the RFC 0071 formal verification framework document (`1fd7ac60`).
- Current baseline `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` on develop (PR
  #117, after commit `878cd911`) lands the targeted RFC 0070 Layer 4
  TLA+/TLC specification, harness, assurance manifest, and CI Tier 0 and
  Tier 1 jobs: 20 files under
  `docs/formal/specs/rfc-0070-module-initialization/` (model, configurations,
  `TraceReplay.tla`, README, 10 golden traces, and 3 trace-mutation files),
  8 files under `tests/formal/rfc-0070/` (6 protocol mutation modules,
  `run-layer4.sh`, and `trace-to-tla.py`),
  `tests/formal/assurance-manifest.json`, and
  `.github/workflows/formal-verification.yml` (30 files changed in total).
  The pinned tool is TLA+ with TLC release 1.8.0; the manifest records
  `evidence_class: "golden-protocol"` and
  `live_implementation_trace: "not-emitted-before-acceptance"`, 10 required
  covers plus 3 additional variant covers, 6 protocol mutations, 3 trace
  mutations, and 10 golden traces.
- RFC 0046 abort renderer baseline evidence: `runtime/panic.c` defines
  `kPanicBufferSize = 8192` (`:39`), `kPanicExitStatus = 101` (`:44`), a
  fixed stack buffer `char buffer[kPanicBufferSize]` (`:255`) rendered by
  `__zom_abort_panic` (`:254-275`) under a process-wide atomic spin lock, and
  terminates with `101` via `zomExitGroup(101)` (`:269`), `_exit(101)`
  (`:271`), or `_Exit(101)` (`:273`); `runtime/panic.h:57-62` states the
  bounded single-line and no-unwinding contract; Chapter 11 Section 11.3.2
  (`docs/spec/chapters/11-error-handling.md:115-142`) already documents the
  same record, 8,192-byte bound, and no-cleanup rule. RFC 0046 forced-cast
  lowering remains separate and is not required by RFC 0070.
- RFC 0071 framework baseline evidence: RFC 0071 is present on develop as
  `status: DRAFT` and defines Track A Layers 1-5, the change-triggered matrix,
  the four review red lines, and the staged plan. On the historical
  `5a557de2` baseline, the staged paths `tests/formal/**`, `docs/formal/**`,
  `formal/lean/**`, and `tests/formal/assurance-manifest.json` did not exist;
  on current baseline `59bcf422`, the targeted RFC 0070 Layer 4 slice has
  landed as listed above, while Layers 1-3, Layer 5 (`tests/formal/cbmc/`,
  `tests/formal/genmc/`, `tests/formal/alive2/`, `tests/formal/differential/`,
  `formal/lean/`), and the remaining Layer 4 RFC specifications remain staged
  and unlanded.
- PR #115 docs-anchor closure evidence: the RFC 0067 `ZOM2114
  InvalidVerifyAttribute` cross-reference now cites
  `docs/rfc/0067-native-contracts-and-formal-verification.md:1258,5136-5153`
  verified on `59bcf422`; the `checked-facts-validation.cc` citations in
  RFC 0070 now use `compiler/checker/inference/checked-facts-validation.cc:877-1198`
  covering `validArgumentSchema` (`877-980`), `validDiagnosticProduction`
  (`1030-1148`), and `validSourceFailure` (`1152-1198`); and the existing
  diagnostics summary table includes the `ZOM4105
  ModuleStatementSemanticsUnavailable` row in numerical order
  (`compiler/diagnostics/defs/diagnostics-checker.def:137-138`).
- Diagnostic mapping baseline evidence: `ZOM4105` is produced on the signature
  rail by `compiler/checker/facts/signature-facts-builder.cc:539-579` (`:569`)
  through `SignatureSourceDiagnostic` (`compiler/checker/facts/signature-facts.h:1241`)
  and projected by `projectSignatureSourceDiagnostics`
  (`compiler/checker/diagnostics/checker-source-diagnostic-projector.cc:777-851`,
  cast at `:838`) without a `checker-source-diagnostics.def` entry; the
  checked-facts body rail is registered by
  `compiler/checker/checker-source-diagnostics.def:4-59` and projected by
  `projectCheckedFactsSourceFailures` (`:878-913`). The combined
  diagnostic-boundary regression test is planned in the RFC Test Plan and has
  not been added because this revision is docs-only.
- RFC 0070 implementation is not started. Milestones 1-4 are planned in the
  RFC; Stage A of the Layer 4 gate is satisfied by the landed PR #117 evidence
  pending formal ten-owner review and decision, and Stage B live-implementation
  trace replay remains a Milestone 3 implementation blocker;
  `implementation` remains `TBD`.
- The review-readiness revision (PR #115) was docs-only: it changed only
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`,
  `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md`,
  and `docs/rfc/README.md`. This gate-status revision is docs-only as well: it
  changes only
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`,
  `docs/rfc/0071-compiler-runtime-and-protocol-formal-verification.md`, and
  this tracker. It modifies no source code, test, script, or CI workflow and
  does not claim that any planned Milestone has landed.
