# RFC 0070 Review And Implementation Tracker

## Discussion Record

RFC 0070 defines the module-scope value contract for ZOM: compile-time `const`
values, addressable immutable module `let` static data, addressable mutable
module `mut` storage, a deterministic cross-module initialization dependency
DAG executed before the named entry through a synthetic `zom.module_init`
coordinator, layered bounded constant evaluation, the RFC 0046 exit-`101`
initialization panic boundary, and the ownership, drop, concurrency, and
security boundaries for those globals. The review-readiness revision is written
on baseline `5a557de21b813a1a6e0035c4553da6f0d90bd66b`, which includes the
landed RFC 0046 abort panic renderer and exit code `101` from PR #112 (commit
`8488200d`), the RFC 0071 formal verification framework document (commit
`1fd7ac60`), and the baseline module-initializer alignment change.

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
  mandatory blocker before `ACCEPTED`. OPEN. RFC 0070 now requires a
  TLA+/Apalache or Quint specification under `docs/formal/specs/` proving
  cross-module DAG topological order, cycle rejection including self-cycles,
  exactly-once single execution with no re-entrancy, and exit-`101` panic
  termination with no entry call or later initializer, plus trace validation
  against concrete execution traces, in Test Plan, Acceptance Criteria,
  Implementation Plan step 5, and Open Questions. RFC 0071 is a DRAFT
  framework on develop and `docs/formal/specs/` does not exist yet; staged
  honesty applies and the gate is recorded OPEN, not done.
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

The review-readiness revision closes the seven non-Layer-4 findings (F70-01,
F70-02, F70-04, F70-05, F70-06, F70-07, and F70-08). F70-03 remains OPEN and
blocks `ACCEPTED`; no owner approval is recorded by this revision.

| Proposal SHA-256 | `a908be8fb37ff40a377506e23d1fa1c5c63e1dae5901ca4bbd4db7c7f186e8e0` |
|---|---|

## Review Tracker

Status: REVIEW (2026-12-26). Round 1 was a ten-owner read-only review of the
draft that returned REQUEST_CHANGES with seven non-Layer-4 findings and one P0
Layer 4 finding. The review-readiness revision closes the seven non-Layer-4
findings and keeps the Layer 4 finding open before `ACCEPTED`. The RFC remains
in `REVIEW` with `approvers: []` and `decision: TBD`; independent owner review
of the revised text is pending, and the P0 Layer 4 gate must pass before any
transition to `ACCEPTED`. All ten required owners remain `PENDING`; no approval
is pre-filled.

| Owner | Round 1 verdict | Evidence / notes |
|---|---|---|
| rfc | PENDING | Round 1 recorded findings F70-01 and F70-07; review-readiness revision creates this tracker, synchronizes README/frontmatter/Status History, and adds `requires` [4, 8, 71]; independent owner review pending. |
| lexer-parser | PENDING | Round 1 recorded no owner approval; review-readiness revision keeps lexer escape diagnostics `ZOM2115`/`ZOM2116` mapped to `diagnostics-parse.def` and `compiler/lexer/lexer.cc`; independent owner review pending. |
| binder-checker | PENDING | Round 1 recorded findings F70-06 and F70-08; review-readiness revision maps all reused and proposed checker diagnostics to their actual `.def`/projection-rail/producer paths (including `ZOM4105` on the signature rail via `SignatureSourceDiagnostic`), reconciles the source ordinal comparator with `hir-builder-materialize.cc`, and specifies the combined diagnostic-boundary regression test; independent owner review pending. |
| module-system | PENDING | Round 1 recorded findings F70-05, F70-06, and F70-07; review-readiness revision defines init symbol linkage, init-only coordinator behavior, diagnostic partition ownership, and `requires`; independent owner review pending. |
| error-system | PENDING | Round 1 recorded finding F70-06; review-readiness revision adds the complete `.def`/projector/producer mapping for every reused and proposed code, corrects the `ZOM4105` signature-rail projection path (no `checker-source-diagnostics.def` entry), documents both checker projection rails and `OperatorDiagnostic`, adds `ZOM4191`, explains the `ZOM4185`/`ZOM4190` partition, and specifies the combined boundary regression test; independent owner review pending. |
| concurrency | PENDING | Round 1 recorded no owner approval; review-readiness revision keeps the Milestone 4 mutable-global task gate and RFC 0062/0063 boundaries; independent owner review pending. |
| ir-backend | PENDING | Round 1 recorded findings F70-03, F70-04, and F70-05; review-readiness revision keeps the P0 Layer 4 gate open, adds Layer 3a/Layer 3b lowering gates, and specifies init symbol linkage and init-only coordinator behavior; independent owner review pending. |
| runtime-memory | PENDING | Round 1 recorded finding F70-02; review-readiness revision records the landed PR #112 panic renderer and exit code `101`, removes stale prerequisite wording, and checks the ownership/exit boundary; independent owner review pending. |
| spec-audit | PENDING | Round 1 recorded finding F70-02; review-readiness revision aligns baseline, Chapter 11 planning, and specification-update obligations with actual landed text; independent owner review pending. |
| verification | PENDING | Round 1 recorded findings F70-03 and F70-04; review-readiness revision documents the P0 Layer 4 gate, Layer 3a/Layer 3b staged gates, verifier/LLVM/native tests, and gate evidence obligations; independent owner review pending. |

## Decision Record

Decision remains `TBD` as of 2026-12-26. RFC 0070 advanced from `DRAFT` to
`REVIEW` after the review-readiness revision that closed the seven non-Layer-4
Round 1 findings and recorded F70-03 as an open P0 `ACCEPTED` blocker. No owner
approval has been recorded; `approvers` is empty. A future `ACCEPTED` decision
requires independent owner review of all ten required owners and a passing
RFC 0071 Layer 4 protocol model check and trace-validation record; this tracker
does not claim that the Layer 4 artifacts exist or have passed.

## Implementation Tracker

- Baseline `5a557de21b813a1a6e0035c4553da6f0d90bd66b` on develop includes the
  baseline module-initializer alignment change (`79c41de1`), the landed RFC
  0046 abort panic renderer and exit code `101` from PR #112 (`8488200d`), and
  the RFC 0071 formal verification framework document (`1fd7ac60`).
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
  the four review red lines, and the staged plan. The staged paths
  `tests/formal/**`, `docs/formal/**`, `formal/lean/**`, and
  `tests/formal/assurance-manifest.json` do not exist on this baseline; no
  harness, specification, or CI Tier job is claimed to exist by RFC 0070.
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
- RFC 0070 implementation is not started. Milestones 1-4 and the pre-`ACCEPTED`
  P0 Layer 4 gate are planned in the RFC; `implementation` remains `TBD`.
- This review-readiness revision is docs-only: it changes only
  `docs/rfc/0070-module-initialization-mutable-globals-and-const-eval.md`,
  `docs/rfc/tracking/0070-module-initialization-mutable-globals-and-const-eval-review.md`,
  and `docs/rfc/README.md`. It modifies no source code, test, script, or CI
  workflow and does not claim that any planned milestone has landed.
