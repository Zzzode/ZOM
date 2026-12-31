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

### Implementation closure update (2026-12-31)

Local frozen development on branch
`feat/rfc0070-milestone3b-dynamic-init-stageb` from baseline
`8fee9b92ae47247b992df9230ca0ce01c4636198` closes Milestones 3a and 3b and
the Layer 4 Stage B live trace gate. Milestone 3a supplies the pre-SCC import
and re-export cycle gates, initialization diagnostics, canonical plan
manifests, external immutable `let` declarations, and hosted multi-module
linking. Milestone 3b admits restricted root non-task non-export mutable module
bindings and dynamic initializers, encodes runtime initialization action lists
and global stores in HIR and Built MIR, lowers writable `GlobalData` and hidden
`zom.module.init.<digest>` functions through the verified coordinator order,
and gates the panic exit `101` path through env-gated test-only fault and trace
seams that emit nothing in default builds. Layer 4 Stage B passes real
compile, link, run, and TLC replay for all ten live scenarios and kills five
live trace mutations with zero survivors. Layer 3a now covers the single-`-O0`
writable-global module initialization harness (with the mutable-global
Alive2 TCB limitation documented) and Layer 3b models single-module writable
and dynamically initialized globals, runtime initializer operations, global
stores, and updated corpus mutations. Milestone 4 body assignments to mutable
module bindings, mutable borrows of mutable bindings, exported mutable
bindings, and remaining cross-module/cross-crate boundaries remain OPEN and
fail closed. This is a local frozen slice with no push, merge, or pull
request.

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
5. **Next gate.** At that revision, the next gate to `ACCEPTED` was independent
   ten-owner review and decision; the ten owner rows were still awaiting
   review, `approvers` remained empty, and `decision` remained `TBD`.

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

No owner approval was recorded by that remediation; at that revision the ten
owner rows were still awaiting review, `approvers` stayed empty, and `decision`
stayed `TBD`.

### Round 2 independent audit and 10/10 approval (2026-12-27)

The Round 2 ten-owner read-only review of the frozen commit
`04cc52ca50ebe6455af9becae0ba630b935502ee` returned 8/10 `APPROVE`
(`lexer-parser`, `binder-checker`, `module-system`, `error-system`,
`concurrency`, `ir-backend`, `runtime-memory`, and `spec-audit` with
non-blocking P2 `F70-R2-03`) and 2/10 `REQUEST_CHANGES` (`rfc` and
`verification` on `F70-R2-01`/`F70-R2-02`, plus non-blocking P2 `F70-R2-04`
from `verification`; `rfc` also raised tracker-claim defects on
`F70-R2-01`/`F70-R2-02`).

`F70-R2-01` was directly refuted: `diamond-success.ndjson` contains 20 lines,
while `mutation/dropped-event.ndjson` contains 19 lines and drops line 17
`module:call:4`, which is killed by TLC in CI. The frozen remediation commit
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` (Proposal SHA-256
`67f0b1a35e98a003a177237e730a2ad7f3b1121d388ce700c22757d1df31ec41`) closed
`F70-R2-02` by adding normative `InitEdges` and `NormativeModuleReady`
invariants independent of `Fault` plus Safety-member-checked targeted mutation
assertions in `run-layer4.sh`, closed `F70-R2-03` by clarifying the Non-Goals
local-value reference escape boundary, and closed `F70-R2-04` by adding
label-payload cross-validation and `--self-test` to `trace-to-tla.py`.

The independent executable adversarial audit of frozen
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` returned GO with 0 P0 / 0 P1 / 0 P2
and recorded two non-blocking P3 observations transparently for Stage B
hardening: first, `tests/formal/rfc-0070/trace-to-tla.py:104-124,132-140,157-161`
leaves several non-identity structured fields optional or loosely constrained;
second, `tests/formal/rfc-0070/trace-to-tla.py:30` uses
`INTEGER_SUFFIX = r"-?[0-9]+"`, which accepts leading zeros or `-0`. Neither
observation affects safety invariants, mutation killing, or byte-exact golden
replay.

Independent re-review of `verification`, `rfc`, and `spec-audit` on
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` returned `APPROVE` for all three,
with the remaining seven owner seats unaffected by the six-file remediation
delta and the non-normative acceptance bookkeeping, completing 10/10
`APPROVE`. On 2026-12-27 the owner approved advancing RFC 0070 from `REVIEW` to
`ACCEPTED` with `approvers` covering all ten required owners and `decision`
pointing to `#decision-record`; `implementation` remains `TBD`, Milestones 1-4
remain unimplemented, and Stage B live implementation trace replay remains a
mandatory Milestone 3 blocker.

| Proposal SHA-256 | `95c93eb858a6446a042f29f00e4576cab438d0beea61b01b84b4b46385046993` |
|---|---|

## Review Tracker

Status: ACCEPTED (2026-12-27). Round 1 was a ten-owner read-only review of the
draft that returned REQUEST_CHANGES with seven non-Layer-4 findings and one P0
Layer 4 finding; the review-readiness revision closed the seven non-Layer-4
findings. Under the owner-approved two-stage Layer 4 gate, Stage A of F70-03
was closed/satisfied on develop `59bcf422ccb0fbb19d5c51ef379131d1187b40ee`
(PR #117) and strengthened in
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, while Stage B remains OPEN as a
mandatory Milestone 3 implementation blocker. Round 2 ten-owner read-only
review of frozen `04cc52ca50ebe6455af9becae0ba630b935502ee` returned 8/10
`APPROVE` and 2/10 `REQUEST_CHANGES`; the frozen remediation commit
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` closed `F70-R2-02`, `F70-R2-03`,
and `F70-R2-04` with `F70-R2-01` directly refuted. The independent executable
adversarial audit of `f9d72a52` returned GO (0 P0 / 0 P1 / 0 P2; two
non-blocking P3 observations recorded in the Discussion Record), and
independent re-review of `verification`, `rfc`, and `spec-audit` returned
`APPROVE` with the remaining seven seats unaffected, completing 10/10
`APPROVE`. On 2026-12-27 the owner approved advancing RFC 0070 to `ACCEPTED`;
`approvers` lists all ten required owners, `decision` points to
`#decision-record`, `implementation` remains `TBD`, Milestones 1-4 remain
unimplemented, and RFC 0071 remains `DRAFT`.

| Owner | Round 2 verdict | Evidence / notes |
|---|---|---|
| rfc | APPROVE | Returned `REQUEST_CHANGES` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee` for `F70-R2-01`/`F70-R2-02` tracker claims; re-verified `APPROVE` on `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` confirming governance metadata, tracker records, Proposal SHA-256 consistency, and `ACCEPTED` readiness, and approved the 2026-12-27 acceptance bookkeeping. |
| lexer-parser | APPROVE | `APPROVE` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee`; Round 1 recorded no owner approval, and the review-readiness revision keeps lexer escape diagnostics `ZOM2115`/`ZOM2116` mapped to `diagnostics-parse.def` and `compiler/lexer/lexer.cc`; unaffected by the six-file `f9d72a52` remediation delta and non-normative acceptance bookkeeping. |
| binder-checker | APPROVE | `APPROVE` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee`; Round 1 recorded findings F70-06 and F70-08, closed in the review-readiness revision by mapping all reused and proposed checker diagnostics to their actual `.def`/projection-rail/producer paths (including `ZOM4105` on the signature rail via `SignatureSourceDiagnostic`), reconciling the source ordinal comparator with `hir-builder-materialize.cc`, and specifying the combined diagnostic-boundary regression test; the gate-status revision extends the `checked-facts-validation.cc` range to `877-1198` and adds the `ZOM4105` summary row; unaffected by the six-file `f9d72a52` remediation delta and non-normative acceptance bookkeeping. |
| module-system | APPROVE | `APPROVE` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee`; Round 1 recorded findings F70-05, F70-06, and F70-07, closed in the review-readiness revision by defining init symbol linkage, init-only coordinator behavior, diagnostic partition ownership, and `requires`; unaffected by the six-file `f9d72a52` remediation delta and non-normative acceptance bookkeeping. |
| error-system | APPROVE | `APPROVE` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee`; Round 1 recorded finding F70-06, closed in the review-readiness revision by adding the complete `.def`/projector/producer mapping for every reused and proposed code, correcting the `ZOM4105` signature-rail projection path (no `checker-source-diagnostics.def` entry), documenting both checker projection rails and `OperatorDiagnostic`, adding `ZOM4191`, explaining the `ZOM4185`/`ZOM4190` partition, and specifying the combined boundary regression test; unaffected by the six-file `f9d72a52` remediation delta and non-normative acceptance bookkeeping. |
| concurrency | APPROVE | `APPROVE` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee`; Round 1 recorded no owner approval, and the review-readiness revision keeps the Milestone 4 mutable-global task gate and RFC 0062/0063 boundaries; unaffected by the six-file `f9d72a52` remediation delta and non-normative acceptance bookkeeping. |
| ir-backend | APPROVE | `APPROVE` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee`; Round 1 recorded findings F70-03, F70-04, and F70-05, closed in the review-readiness revision by adding Layer 3a/Layer 3b lowering gates and specifying init symbol linkage and init-only coordinator behavior; the gate-status revision records Stage A of F70-03 satisfied by landed PR #117 evidence (`59bcf422`) while Stage B remains a Milestone 3 blocker; unaffected by the six-file `f9d72a52` remediation delta and non-normative acceptance bookkeeping. |
| runtime-memory | APPROVE | `APPROVE` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee`; Round 1 recorded finding F70-02, closed in the review-readiness revision by recording the landed PR #112 panic renderer and exit code `101`, removing stale prerequisite wording, and checking the ownership/exit boundary; unaffected by the six-file `f9d72a52` remediation delta and non-normative acceptance bookkeeping. |
| spec-audit | APPROVE | Initially approved frozen `04cc52ca50ebe6455af9becae0ba630b935502ee` with non-blocking P2 `F70-R2-03`; re-verified `APPROVE` on `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, confirming `F70-R2-03` closed by the Non-Goals local-value reference escape clarification with no regression. |
| verification | APPROVE | Returned `REQUEST_CHANGES` on frozen `04cc52ca50ebe6455af9becae0ba630b935502ee` for `F70-R2-01`/`F70-R2-02` plus non-blocking P2 `F70-R2-04`; re-verified `APPROVE` on `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, confirming `F70-R2-01` a false positive (`diamond-success.ndjson` 20 lines vs `mutation/dropped-event.ndjson` 19 lines dropping line 17 `module:call:4`, killed by TLC), `F70-R2-02` closed via normative `InitEdges`/`NormativeModuleReady` invariants independent of `Fault` plus Safety-member-checked targeted mutation assertions in `run-layer4.sh`, and `F70-R2-04` closed via `trace-to-tla.py` label-payload cross-validation and `--self-test`, with Stage B deferred to Milestone 3. |

## Decision Record

Accepted on 2026-12-27. Round 2 ten-owner read-only review of frozen
`04cc52ca50ebe6455af9becae0ba630b935502ee` returned 8/10 `APPROVE`
(`lexer-parser`, `binder-checker`, `module-system`, `error-system`,
`concurrency`, `ir-backend`, `runtime-memory`, and `spec-audit` with
non-blocking P2 `F70-R2-03`) and 2/10 `REQUEST_CHANGES` (`rfc` and
`verification` on `F70-R2-01`/`F70-R2-02`, plus non-blocking P2 `F70-R2-04`).
`F70-R2-01` was directly refuted (`diamond-success.ndjson` 20 lines vs
`mutation/dropped-event.ndjson` 19 lines dropping line 17 `module:call:4`,
killed by TLC in CI), and the frozen remediation commit
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` (Proposal SHA-256
`67f0b1a35e98a003a177237e730a2ad7f3b1121d388ce700c22757d1df31ec41`) closed
`F70-R2-02` (normative `InitEdges`/`NormativeModuleReady` invariants
independent of `Fault` plus Safety-member-checked targeted mutation assertions
in `run-layer4.sh`), `F70-R2-03` (local-value reference escape clarification),
and `F70-R2-04` (`trace-to-tla.py` label-payload cross-validation and
`--self-test`).

The independent executable adversarial audit of frozen
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4` returned GO (0 P0 / 0 P1 / 0 P2;
two non-blocking P3 observations recorded in the Discussion Record), and the
independent re-review of `verification`, `rfc`, and `spec-audit` returned
`APPROVE` on top of the unaffected seven owner seats, completing 10/10
`APPROVE` across all ten required owners (`rfc`, `lexer-parser`,
`binder-checker`, `module-system`, `error-system`, `concurrency`, `ir-backend`,
`runtime-memory`, `spec-audit`, `verification`). Owner decision: on 2026-12-27
the owner approved advancing RFC 0070 from `REVIEW` to `ACCEPTED`.

Under the owner-approved two-stage Layer 4 evidence gate, Stage A (`ACCEPTED`
design gate) is satisfied by the landed RFC 0071 Layer 4 golden-protocol
TLA+/TLC specification, harness, assurance manifest, and CI Tier 0/Tier 1
evidence on `59bcf422ccb0fbb19d5c51ef379131d1187b40ee` (PR #117) and
strengthened in `f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`; Stage B live
implementation trace replay (`evidence_class: "live-implementation"`) is
preserved as a mandatory Milestone 3 blocker before Milestone 3 landing and RFC
`LANDED`, through `live_implementation_trace: "not-emitted-before-acceptance"`
in `tests/formal/assurance-manifest.json` (it is never waived by unit, lit,
native, or log-matching tests and never silently skipped).

This decision advances only the document status to `ACCEPTED`: `approvers`
lists all ten required owners, `decision` points to this `#decision-record`,
and `implementation` remains `TBD` because Milestones 1-4 remain unimplemented.
RFC 0071 remains `DRAFT` (`approvers: []`, `decision: TBD`, `requires` not
listing RFC 0070). Relative to the reviewed frozen
`f9d72a52c2cd4cd66ec7b5c6867021f7d88431b4`, acceptance changed only the
frontmatter, non-normative status wording in the Summary and status-narration
clauses, the single-line `Open Questions` acceptance formatting, and the
appended `Status History` row; every normative design contract and the Stage B
Milestone 3 requirement are unchanged.

## Implementation Tracker

- Current implementation status (2026-12-31): Milestones 1, 2a, and 2b have
  landed on develop through baseline
  `ca499cf31cae93fe560eeca633cf777897fbf5d4`. Milestones 3a and 3b and the
  Layer 4 Stage B live trace gate are implemented in this local frozen slice
  from baseline `8fee9b92ae47247b992df9230ca0ce01c4636198`: the pre-SCC import
  and re-export cycle gates (`ZOM3011` and `ZOM3014`), registered and projected
  initialization diagnostics (`ZOM4184`, `ZOM4185`, `ZOM4186`, `ZOM4190`), the
  layered canonical `InitializationPlan` carried through HIR and MIR with its
  initialization plan manifest, `ExternalGlobal` declarations for imported
  immutable `let` bindings, restricted root mutable initializers and runtime
  initializer actions encoded through HIR, Built MIR, LIR, and LLVM, writable
  `GlobalData`, hidden `zom.module.init.<digest>` functions and root
  coordinator ordering with compatibility specialization for zero dynamic
  actions, the env-gated test-only initialization panic and trace seams, and
  live compile/link/run/TLC replay for ten Stage B scenarios and five killed
  mutations. Layer 3a Alive2 external and single-`-O0` writable-global
  translation validation and Layer 3b differential writable/dynamic global
  coverage and mutations are extended in the same slice. Milestone 4 body
  assignments to mutable module bindings, mutable borrows of mutable bindings,
  exported mutable bindings, and remaining cross-module/cross-crate
  boundaries remain OPEN and fail closed. This status update is local to the
  frozen branch and does not push, merge, or open a pull request.
- Milestone 3a review closure evidence: user-requested primary crate roots are
  separated from provider library roots through
  `VerifiedCrateGraph::requestedRoots` and
  `CompilerSession::getRequestedCompilationRoots`; initialization capability
  classification and native binary root selection use those requested roots and
  fail closed on genuine multi-root ambiguity. Both Python Built MIR decoders
  reject corrupted initialization plan records, and the Alive2 source and
  mutated-target guards parse and allowlist every module-level global
  definition and reference. Measured non-LLVM line coverage with native C++
  tests is: `compiler/checker/body/body-checker.cc` 859/1121 (76.63%),
  `compiler/lir/lir-module-globals.cc` 375/435 (86.21%) whole and 93/121
  (76.86%) patch, `compiler/lir/verify/lir-provenance.cc` 947/1259 (75.22%),
  `compiler/driver/session/backend-pipeline.cc` 303/351 (86.32%) whole and
  10/10 (100.00%) patch, `compiler/lir/lir-module-lowerer.cc` 1237/1362
  (90.82%) whole and 19/23 (82.61%) patch, `compiler/mir/built-mir.cc`
  1073/1271 (84.42%) whole and 66/83 (79.52%) patch,
  `compiler/mir/build/recursive-mir-places.cc` 439/502 (87.45%) whole and
  12/16 (75.00%) patch, `compiler/checker/inference/checked-facts-validation.cc`
  1085/1261 (86.04%) whole and 4/4 (100.00%) patch,
  `compiler/package/crate-graph.cc` 683/765 (89.28%) whole and 10/10 (100.00%)
  patch, and `tools/zomc/zomc-native.cc` non-LLVM stub 6/8 (75.00%). All other
  changed non-LLVM production `.cc` files meet the 75% whole-file and
  patch-line floors. In the backend-LLVM lane,
  `compiler/backend/llvm/llvm-translator.cc` is 954/1121 (85.10%) whole and
  40/52 (76.92%) patch, and `tools/zomc/zomc-native.cc` is 482/732 (65.85%)
  whole and 245/300 (81.67%) patch.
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
- RFC 0070 implementation history: Milestones 1, 2a, and 2b have landed on
  develop through `ca499cf31cae93fe560eeca633cf777897fbf5d4`; Milestones 3a
  and 3b are implemented in this local frozen slice, and Milestone 4 remains
  OPEN for body assignments to mutable module bindings, mutable borrows of
  mutable bindings, exported mutable bindings, and remaining cross-module or
  cross-crate boundaries. Stage A of the Layer 4 gate is satisfied by the
  landed PR #117 evidence (`59bcf422`) and strengthened in `f9d72a52`, with
  ten-owner approval and RFC 0070 accepted on 2026-12-27. Stage B live
  trace replay is implemented and verified through the env-gated live trace
  manifest evidence with ten live scenarios and five killed mutations.
- The review-readiness revision (PR #115) was docs-only: it changed only
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`,
  `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md`,
  and `docs/rfc/README.md`. The gate-status revision was docs-only as well: it
  changed only
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`,
  `docs/rfc/0071-compiler-runtime-and-protocol-formal-verification.md`, and
  this tracker. The acceptance revision (2026-12-27) is docs-only too: it
  changes only
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`,
  this tracker, `docs/rfc/README.md`, and
  `docs/rfc/0071-compiler-runtime-and-protocol-formal-verification.md`. None of
  these revisions modifies source code, tests, scripts, or CI workflows, and
  none claims that any planned Milestone has landed.
